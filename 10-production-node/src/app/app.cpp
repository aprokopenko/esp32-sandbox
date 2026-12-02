#include "app.h"
#include <Arduino.h>
#include <esp_task_wdt.h>
#include "core/log.h"

namespace app {

using core::Log;
using drivers::CalibState;

using drivers::SensorParams;

namespace {
  constexpr const char *TAG = "app";

  bool sameParams(const SensorParams &a, const SensorParams &b) {
    return a.maxGate == b.maxGate && a.delayS == b.delayS && a.rateDhz == b.rateDhz;
  }
}  // namespace

App::App(drivers::PresenceSensor &sensor, services::ConfigStore &config, services::SensorSetup &sensorSetup,
         services::Link &link, QueueHandle_t events)
  : _sensor(sensor), _config(config), _sensorSetup(sensorSetup), _link(link), _events(events) {
  // Both run in the sensor task: only copy into the queue.
  _sensor.onFrame([this](const drivers::SensorFrame &f) {
    post(EventType_t::SensorFrame, f.t_ms, ((int32_t)f.present << 16) | f.dist_cm);
  });
  _sensor.onCalib([this](const drivers::CalibStatus &s) {
    post(EventType_t::SensorCalib, s.t_ms, ((int32_t)s.state << 8) | s.progress);
  });
}

bool App::begin() {
  _settings = settingsFrom(_config.get());
  _link.setTxPower(_settings.txPowerDbm);  // applied by the link task before the first TX

  // Auto reload; started only on presence.
  _reportTimer = xTimerCreate("report", pdMS_TO_TICKS((uint32_t)_settings.reportPeriodS * 1000),
                              pdTRUE, this, reportTimerCb);
  if (!_reportTimer) {
    LOG_E(TAG, "begin(): unable to create the report timer");
    return false;
  }

  BaseType_t status = xTaskCreatePinnedToCore(taskEntry, "app", TASK_STACK, this, TASK_PRIO, &_task, TASK_CORE);
  if (status != pdPASS) {
    LOG_E(TAG, "begin(): unable to create the task");
    return false;
  }

  return true;
}

void App::post(EventType_t type, uint32_t tMs, int32_t val) {
  Event e = {type, tMs, val};
  if (xQueueSend(_events, &e, 0) != pdTRUE) {
    // No log here: it runs in other tasks, app logs the count.
    // Not atomic: two producers at the same moment can lose one count. OK for a diagnostic counter.
    _dropped = _dropped + 1;
  }
}

void App::reportTimerCb(TimerHandle_t timer) {
  // Timer service task: no blocking, no long work.
  App *self = static_cast<App *>(pvTimerGetTimerID(timer));
  self->post(EventType_t::ReportTimer, millis(), 0);
}

void App::taskEntry(void *arg) {
  static_cast<App *>(arg)->task();
}

void App::task() {
  esp_task_wdt_add(nullptr);

  _state.stats.begin(millis());
  _sensorSetup.apply(_settings.sensor);  // logs itself; stage 6: result to the POST mask

  uint32_t lastDropped = 0;
  Event e;
  for (;;) {
    if (xQueueReceive(_events, &e, pdMS_TO_TICKS(QUEUE_WAIT_MS)) == pdTRUE) {
      process(e);
    }
    esp_task_wdt_reset();

    uint32_t dropped = _dropped;
    if (dropped != lastDropped) {
      LOG_W(TAG, "task(): queue full: %lu events dropped", dropped - lastDropped);
      lastDropped = dropped;
    }
  }
}

void App::process(const Event &e) {
  switch (e.type) {
    case EventType_t::SensorFrame:
      onSensorFrame(e);
      break;
    case EventType_t::SensorCalib:
      onSensorCalib(e);
      break;
    case EventType_t::ReportTimer:
      onReportTimer(e);
      break;
    case EventType_t::Cmd:
      onCmd(e);
      break;
    case EventType_t::ConfigChanged:
      onConfigChanged(e);
      break;
    case EventType_t::TxDone:
      onTxDone(e);
      break;
    case EventType_t::TxFailed:
      onTxFailed(e);
      break;
    default:
      LOG_W(TAG, "process(): unknown event %d", (int)e.type);
      break;
  }
}

void App::onSensorFrame(const Event &e) {
  _state.lastFrameMs = e.t_ms;
  if (_state.calibrating) {
    return;
  }

  bool present = (e.val >> 16) & 0x1;
  uint16_t dist = e.val & 0xFFFF;

  if (present != _state.stats.presentNow()) {
    LOG_D(TAG, "presence %s, dist %u cm", present ? "yes" : "no", dist);
  }

  if (present && !_state.reportActive) {
    startReport(e.t_ms);  // before feed: the new period starts with this frame
  }
  _state.stats.feed(e.t_ms, present, dist);
}

void App::onSensorCalib(const Event &e) {
  _state.lastFrameMs = e.t_ms;  // progress frames: the sensor is alive

  CalibState state = static_cast<CalibState>((e.val >> 8) & 0xFF);
  switch (state) {
    case CalibState::Running:
      _state.calibrating = true;
      break;

    case CalibState::Done:
      _state.calibrating = false;
      LOG_I(TAG, "calibration done, write params again");
      _sensorSetup.calibrationDone(_settings.sensor);  // auto threshold sets minimal mode
      break;

    case CalibState::Failed:
      _state.calibrating = false;
      LOG_E(TAG, "calibration failed at %u %%", (unsigned)(e.val & 0xFF));
      break;
  }
}

void App::onReportTimer(const Event &e) {
  PresenceReport r = _state.stats.finish(e.t_ms);

  if (r.seenInPeriod && !_state.calibrating) {
    sendReport(r);
  }

  if (!r.seenInPeriod && !_state.stats.presentNow()) {
    stopReport();  // a full period without presence
  }

  // stage 6: frame older than sensorLostS -> SENSOR_LOST
}

void App::onCmd(const Event &e) {
  CmdId id = static_cast<CmdId>((e.val >> 16) & 0xFF);
  uint16_t arg = e.val & 0xFFFF;

  switch (id) {
    case CmdId::SensorCalib:
      if (_state.calibrating || _sensor.calibrating()) {
        Log::out("ERR calibration is running");
        return;
      }
      if (!_sensor.calibrate(_settings.calibScanS)) {
        Log::out("ERR sensor did not start calibration, see log");
        return;
      }
      // No presence frames until Done: stop the period, start clean after.
      stopReport();
      _state.stats.begin(millis());
      _state.calibrating = true;
      Log::out("OK calibration started, leave the room for %u s", _settings.calibScanS);
      break;

    case CmdId::SensorRaw: {
      bool was = _sensor.rawLog();
      if (arg == CMD_ARG_QUERY) {
        Log::out("sensor raw %s", was ? "on" : "off");
        return;
      }
      bool on = arg != 0;
      _sensor.setRawLog(on);
      // raw lines are DEBUG: they need log level >= 4
      Log::out("OK sensor raw %s -> %s", was ? "on" : "off", on ? "on" : "off");
      break;
    }

    default:
      Log::out("ERR unknown cmd %u", (unsigned)id);
      break;
  }
}

void App::onConfigChanged(const Event &e) {
  // val (field index) is only for the log: compare all settings, apply what changed.
  AppSettings next = settingsFrom(_config.get());
  AppSettings prev = _settings;
  _settings = next;

  if (next.reportPeriodS != prev.reportPeriodS) {
    // xTimerChangePeriod() also starts a stopped timer: stop it again when no period runs.
    // A running period gets the new length from now; its stats keep their own start time.
    if (xTimerChangePeriod(_reportTimer, pdMS_TO_TICKS((uint32_t)next.reportPeriodS * 1000), 0) != pdPASS) {
      LOG_E(TAG, "report timer: change period failed");
    } else if (!_state.reportActive) {
      xTimerStop(_reportTimer, 0);
    }
    LOG_I(TAG, "report period %u -> %u s", prev.reportPeriodS, next.reportPeriodS);
  }

  if (!sameParams(next.sensor, prev.sensor)) {
    _sensorSetup.apply(next.sensor);
  }

  if (next.txPowerDbm != prev.txPowerDbm) {
    _link.setTxPower(next.txPowerDbm);  // the link task logs when it is applied
  }

  LOG_D(TAG, "config changed (field %ld)", (long)e.val);
}

void App::onTxDone(const Event &e) {
  _state.txDone++;
  LOG_T(TAG, "tx done: type %u seq %u", (unsigned)((e.val >> 16) & 0xFF), (unsigned)(e.val & 0xFFFF));
}

void App::onTxFailed(const Event &e) {
  _state.txFailed++;
  // stage 6: faultMask radio bit
  LOG_W(TAG, "tx failed: type %u rc %u (%lu failed)", (unsigned)((e.val >> 16) & 0xFF),
        (unsigned)(e.val & 0xFF), (unsigned long)_state.txFailed);
}

AppSettings App::settingsFrom(const services::Config &cfg) {
  AppSettings s;  // fields not in the config keep the defaults
  s.reportPeriodS = cfg.reportPeriodS;
  s.txPowerDbm = (int8_t)cfg.txPowerDbm;
  return s;
}

void App::startReport(uint32_t nowMs) {
  _state.stats.finish(nowMs);  // drop the time before: nobody was there
  if (xTimerStart(_reportTimer, 0) != pdPASS) {
    LOG_E(TAG, "report timer: start failed");
    return;
  }
  _state.reportActive = true;
  LOG_D(TAG, "report timer on");
}

void App::stopReport() {
  if (!_state.reportActive) {
    return;
  }
  xTimerStop(_reportTimer, 0);
  _state.reportActive = false;
  LOG_D(TAG, "report timer off");
}

void App::sendReport(const PresenceReport &r) {
  LOG_I(TAG, "REPORT min %u max %u cm, %u %%, %u s", r.distMinCm, r.distMaxCm, r.presencePct, r.periodS);

  proto::ReportPayload p = {};
  p.flags = 0;  // phase 1: continuous values
  p.distMinCm = r.distMinCm;
  p.distMaxCm = r.distMaxCm;
  p.presencePct = r.presencePct;
  p.periodS = r.periodS;
  _link.sendReport(p);  // false = txq full, Link logs it
}

}  // namespace app
