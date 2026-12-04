#include "health_monitor.h"
#include <Arduino.h>
#include "core/log.h"

namespace app {

namespace {
  constexpr const char *TAG = "health";
}  // namespace

HealthMonitor::HealthMonitor(drivers::Battery &battery, services::SelfTest &selfTest,
                             const services::BootInfo &bootInfo, services::Link &link, EventBus &bus)
  : _battery(battery), _selfTest(selfTest), _bootInfo(bootInfo), _link(link), _bus(bus) {}

bool HealthMonitor::begin(const HealthSettings &s) {
  _settings = s;
  // Auto reload; always on, started in start().
  _timer = xTimerCreate("check", pdMS_TO_TICKS((uint32_t)s.checkPeriodS * 1000), pdTRUE, this, timerCb);
  if (!_timer) {
    LOG_E(TAG, "begin(): unable to create the timer");
    return false;
  }
  return true;
}

void HealthMonitor::start(uint32_t nowMs) {
  _lastFrameMs = nowMs;  // a full sensorLostS from now
  if (_selfTest.configDefaults()) {
    _faultMask |= proto::FAULT_CFG_DEFAULTS;
  }
  if (_bootInfo.otaState() == services::OtaBootState::Verifying) {
    _faultMask |= proto::FAULT_OTA_PENDING;
  }
  reportPost(_selfTest.mask(), nowMs);

  if (xTimerStart(_timer, 0) != pdPASS) {
    LOG_E(TAG, "timer start failed");
  }
}

void HealthMonitor::setSettings(const HealthSettings &s) {
  if (s.checkPeriodS != _settings.checkPeriodS) {
    // Always on: the restart from now is ok.
    if (xTimerChangePeriod(_timer, pdMS_TO_TICKS((uint32_t)s.checkPeriodS * 1000), 0) != pdPASS) {
      LOG_E(TAG, "change period failed");
    }
    LOG_I(TAG, "check period %u -> %u s", _settings.checkPeriodS, s.checkPeriodS);
  }
  _settings = s;  // health period and sensorLostS: the next check uses them
}

void HealthMonitor::otaConfirmed() {
  _faultMask &= ~proto::FAULT_OTA_PENDING;
}

void HealthMonitor::configSaved() {
  _faultMask &= ~proto::FAULT_CFG_DEFAULTS;
}

void HealthMonitor::onSensorAlive(uint32_t tMs) {
  _lastFrameMs = tMs;
  if (_sensorLost) {
    sensorOk(tMs);
  }
}

void HealthMonitor::onTimer(uint32_t tMs) {
  checkSensor(tMs);

  uint32_t healthMs = (uint32_t)_settings.healthPeriodMin * 60000;
  if (tMs - _lastHealthMs >= healthMs) {
    sendHealth(tMs);
  }
}

void HealthMonitor::checkSensor(uint32_t nowMs) {
  if (_sensorLost) {
    return;  // sent once, waiting for frames
  }
  uint32_t silentMs = nowMs - _lastFrameMs;
  if (silentMs <= (uint32_t)_settings.sensorLostS * 1000) {
    return;
  }

  _sensorLost = true;
  _lostAtMs = _lastFrameMs;
  _faultMask |= proto::FAULT_SENSOR_LOST;
  LOG_E(TAG, "SENSOR_LOST: no frames for %lu s", (unsigned long)(silentMs / 1000));
  _link.sendAlert(proto::AlertCode::SensorLost, silentMs / 1000);
}

void HealthMonitor::onTxDone() {
  _txDone++;
  if (_faultMask & proto::FAULT_RADIO) {
    _faultMask &= ~proto::FAULT_RADIO;
    LOG_I(TAG, "radio OK again");
  }
}

void HealthMonitor::onTxFailed(services::LinkTxRc rc) {
  _txFailed++;
  if (rc == services::LinkTxRc::Timeout || rc == services::LinkTxRc::RadioError) {
    _faultMask |= proto::FAULT_RADIO;  // ChannelBusy: somebody else sends, not our fault
  }
  LOG_W(TAG, "tx failed: rc %u (%lu failed, %lu done)", (unsigned)rc, (unsigned long)_txFailed,
        (unsigned long)_txDone);
}

uint16_t HealthMonitor::selfTest(uint32_t nowMs) {
  // ping blocks for ~1..2 s (config gap): app waits, the queue holds the frames.
  uint16_t mask = _selfTest.quickCheck();
  reportPost(mask, nowMs);
  return mask;
}

#if BUILD_DEV
uint16_t HealthMonitor::postFail(uint8_t bit, uint32_t nowMs) {
  _selfTest.forceFail(bit);
  return selfTest(nowMs);
}
#endif

void HealthMonitor::timerCb(TimerHandle_t timer) {
  // Timer service task: no blocking, no long work.
  HealthMonitor *self = static_cast<HealthMonitor *>(pvTimerGetTimerID(timer));
  self->_bus.post(EventType_t::CheckTimer, millis(), 0);
}

void HealthMonitor::sensorOk(uint32_t nowMs) {
  uint32_t lostS = (nowMs - _lostAtMs) / 1000;
  _sensorLost = false;
  _faultMask &= ~proto::FAULT_SENSOR_LOST;
  LOG_I(TAG, "SENSOR_OK: lost for %lu s", (unsigned long)lostS);
  _link.sendAlert(proto::AlertCode::SensorOk, lostS);
}

void HealthMonitor::reportPost(uint16_t mask, uint32_t nowMs) {
  _postMask = mask;
  sendHealth(nowMs);
  if (mask & services::SelfTest::CRITICAL) {
    _link.sendAlert(proto::AlertCode::PostFail, mask);  // the same code within 60 s: Link drops it
  }
}

void HealthMonitor::sendHealth(uint32_t nowMs) {
  drivers::BatteryLevel bat = _battery.read();

  proto::HealthPayload p = {};
  p.fwGit = services::BootInfo::fwGit();
  p.uptimeS = services::BootInfo::uptimeS();
  p.bootCount = _bootInfo.bootCount();
  p.resetReason = (uint8_t)_bootInfo.resetReason();
  p.postMask = _postMask;
  p.faultMask = _faultMask;
  p.vbatMv = bat.mv;
  p.cfgVersion = (uint8_t)services::CFG_VERSION;

  LOG_I(TAG, "HEALTH post 0x%04X fault 0x%04X bat %u mV %u %%", p.postMask, p.faultMask, bat.mv, bat.pct);
  _link.sendHealth(p);
  _lastHealthMs = nowMs;
}

}  // namespace app
