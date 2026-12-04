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

  bool sameHealth(const HealthSettings &a, const HealthSettings &b) {
    return a.checkPeriodS == b.checkPeriodS && a.healthPeriodMin == b.healthPeriodMin &&
           a.sensorLostS == b.sensorLostS;
  }
}  // namespace

App::App(drivers::PresenceSensor &sensor, services::ConfigStore &config, services::SensorSetup &sensorSetup,
         services::Link &link, services::OtaAp &otaAp, PresenceReporter &reporter, HealthMonitor &health,
         OtaVerifier &verifier, EventBus &bus)
  : _sensor(sensor), _config(config), _sensorSetup(sensorSetup), _link(link), _otaAp(otaAp),
    _reporter(reporter), _health(health), _verifier(verifier), _bus(bus) {
  // Both run in the sensor task: only copy into the queue.
  _sensor.onFrame([this](const drivers::SensorFrame &f) {
    _bus.post(EventType_t::SensorFrame, f.t_ms, ((int32_t)f.present << 16) | f.dist_cm);
  });
  _sensor.onCalib([this](const drivers::CalibStatus &s) {
    _bus.post(EventType_t::SensorCalib, s.t_ms, ((int32_t)s.state << 8) | s.progress);
  });
}

bool App::begin() {
  _settings = settingsFrom(_config.get());
  Log::setLevel(static_cast<core::LogLevel>(_settings.logLevel));
  _link.setTxPower(_settings.txPowerDbm);  // applied by the link task before the first TX

  if (!_reporter.begin(_settings.reportPeriodS, millis())) {
    return false;
  }
  if (!_health.begin(healthFrom(_settings))) {
    return false;
  }
  if (!_verifier.begin()) {
    return false;
  }

  BaseType_t status = xTaskCreatePinnedToCore(taskEntry, "app", TASK_STACK, this, TASK_PRIO, &_task, TASK_CORE);
  if (status != pdPASS) {
    LOG_E(TAG, "begin(): unable to create the task");
    return false;
  }
  return true;
}

void App::taskEntry(void *arg) {
  static_cast<App *>(arg)->task();
}

void App::task() {
  esp_task_wdt_add(nullptr);

  _sensorSetup.apply(_settings.sensor);  // logs itself
  _health.start(millis());
  _verifier.start(_health.postMask());

  uint32_t lastDropped = 0;
  Event e;
  for (;;) {
    if (xQueueReceive(_bus.queue(), &e, pdMS_TO_TICKS(QUEUE_WAIT_MS)) == pdTRUE) {
      process(e);
    }
    esp_task_wdt_reset();

    uint32_t dropped = _bus.dropped();
    if (dropped != lastDropped) {
      LOG_W(TAG, "queue full: %lu events dropped", (unsigned long)(dropped - lastDropped));
      lastDropped = dropped;
    }
  }
}

void App::process(const Event &e) {
  switch (e.type) {
    case EventType_t::SensorFrame:
      _health.onSensorAlive(e.t_ms);
      _reporter.onFrame(e.t_ms, (e.val >> 16) & 0x1, e.val & 0xFFFF);
      if (_verifier.onSensorFrame()) {
        _health.otaConfirmed();
      }
      break;

    case EventType_t::SensorCalib:
      _health.onSensorAlive(e.t_ms);  // progress frames: the sensor is alive
      onSensorCalib(e);
      break;

    case EventType_t::ReportTimer:
      _reporter.onTimer(e.t_ms);
      _health.checkSensor(e.t_ms);  // while somebody is present: delay <= report period
      break;

    case EventType_t::CheckTimer:
      _health.onTimer(e.t_ms);
      break;

    case EventType_t::Cmd:
      onCmd(e);
      break;

    case EventType_t::ConfigChanged:
      onConfigChanged(e);
      break;

    case EventType_t::TxDone:
      _health.onTxDone();
      LOG_T(TAG, "tx done: type %u seq %u", (unsigned)((e.val >> 16) & 0xFF), (unsigned)(e.val & 0xFFFF));
      if (_verifier.onTxDone()) {
        _health.otaConfirmed();
      }
      break;

    case EventType_t::TxFailed:
      _health.onTxFailed(static_cast<services::LinkTxRc>(e.val & 0xFF));
      break;

    case EventType_t::OtaApStart:
      onOtaApStart(e);
      break;

    case EventType_t::OtaDone:
      onOtaDone(e);
      break;

    case EventType_t::OtaVerifyTimer:
      _verifier.onTimer();
      break;

    default:
      LOG_W(TAG, "process(): unknown event %d", (int)e.type);
      break;
  }
}

void App::onSensorCalib(const Event &e) {
  CalibState state = static_cast<CalibState>((e.val >> 8) & 0xFF);
  switch (state) {
    case CalibState::Running:
      _reporter.pause();
      break;

    case CalibState::Done:
      LOG_I(TAG, "calibration done, write params again");
      _sensorSetup.calibrationDone(_settings.sensor);  // auto threshold sets minimal mode
      _reporter.resume(millis());
      break;

    case CalibState::Failed:
      LOG_E(TAG, "calibration failed at %u %%", (unsigned)(e.val & 0xFF));
      _reporter.resume(millis());
      break;
  }
}

void App::onCmd(const Event &e) {
  CmdId id = static_cast<CmdId>((e.val >> 16) & 0xFF);
  uint16_t arg = e.val & 0xFFFF;

  switch (id) {
    case CmdId::SensorCalib:
      if (_reporter.paused() || _sensor.calibrating()) {
        Log::out("ERR calibration is running");
        return;
      }
      if (!_sensor.calibrate(_settings.calibScanS)) {
        Log::out("ERR sensor did not start calibration, see log");
        return;
      }
      _reporter.pause();  // no presence frames until Done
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

    case CmdId::SelfTest:
      Log::out("OK post_mask 0x%04X", _health.selfTest(millis()));
      break;

#if BUILD_DEV
    case CmdId::PostFail:
      if (arg > 3) {
        Log::out("ERR bit 0..3");
        return;
      }
      Log::out("OK post_mask 0x%04X", _health.postFail((uint8_t)arg, millis()));
      break;
#endif

    default:
      Log::out("ERR unknown cmd %u", (unsigned)id);
      break;
  }
}

void App::onOtaApStart(const Event &e) {
  if (_verifier.pending()) {
    Log::out("ERR new image not confirmed yet, try again in a minute");
    return;
  }

  IPAddress ip((uint32_t)e.val);
  switch (_otaAp.start(ip)) {
    case services::OtaApStartRc::Ok:
      Log::out("OK AP %s, open http://%s", _otaAp.ssid(), ip.toString().c_str());
      break;
    case services::OtaApStartRc::AlreadyOn:
      Log::out("OK AP %s already on, timeout restarted", _otaAp.ssid());
      break;
    case services::OtaApStartRc::BadIp:
      Log::out("ERR ip: %s is not a host address", ip.toString().c_str());
      break;
    case services::OtaApStartRc::WifiError:
      Log::out("ERR Wi-Fi AP did not start, see log");
      break;
    case services::OtaApStartRc::TaskError:
      Log::out("ERR no memory for the AP task");
      break;
  }
}

void App::onOtaDone(const Event &e) {
  LOG_I(TAG, "update done: image %08lx, reboot", (unsigned long)(uint32_t)e.val);
  vTaskDelay(pdMS_TO_TICKS(OTA_REBOOT_DELAY_MS));
  esp_restart();
}

void App::onConfigChanged(const Event &e) {
  // val (field index) is only for the log: compare all settings, apply what changed.
  AppSettings next = settingsFrom(_config.get());
  AppSettings prev = _settings;
  _settings = next;

  if (next.reportPeriodS != prev.reportPeriodS) {
    _reporter.setPeriod(next.reportPeriodS);
  }

  HealthSettings h = healthFrom(next);
  if (!sameHealth(h, healthFrom(prev))) {
    _health.setSettings(h);
  }
  _health.configSaved();  // a saved change: the config in flash is valid now

  if (!sameParams(next.sensor, prev.sensor)) {
    _sensorSetup.apply(next.sensor);
  }

  if (next.txPowerDbm != prev.txPowerDbm) {
    _link.setTxPower(next.txPowerDbm);  // the link task logs when it is applied
  }

  if (next.logLevel != prev.logLevel) {
    Log::setLevel(static_cast<core::LogLevel>(next.logLevel));
    LOG_I(TAG, "log level %u -> %u", prev.logLevel, next.logLevel);
  }

  LOG_D(TAG, "config changed (field %ld)", (long)e.val);
}

AppSettings App::settingsFrom(const services::Config &cfg) {
  AppSettings s;  // calibScanS keeps its default
  s.reportPeriodS = cfg.reportPeriodS;
  s.checkPeriodS = cfg.checkPeriodS;
  s.healthPeriodMin = cfg.healthPeriodMin;
  s.sensorLostS = cfg.sensorLostS;
  s.txPowerDbm = (int8_t)cfg.txPowerDbm;
  s.logLevel = cfg.logLevel;
  s.sensor = {cfg.sensorMaxGate, cfg.sensorDelayS, cfg.sensorRateDhz};
  return s;
}

HealthSettings App::healthFrom(const AppSettings &s) {
  return {s.checkPeriodS, s.healthPeriodMin, s.sensorLostS};
}

}  // namespace app
