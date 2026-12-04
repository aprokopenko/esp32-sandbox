#include "ota_verifier.h"
#include <Arduino.h>
#include "config.h"  // OTA_VERIFY_MS
#include "core/log.h"
#include "proto/packet.h"        // FAULT_*
#include "services/self_test.h"  // SelfTest::CRITICAL

namespace app {

namespace {
  constexpr const char *TAG = "ota";
  // Faults that mean "the new image does not work". Not FAULT_CFG_DEFAULTS (a config matter)
  // and not FAULT_OTA_PENDING (that is this check itself).
  constexpr uint16_t BLOCKING_FAULTS = proto::FAULT_SENSOR_LOST | proto::FAULT_RADIO;
}  // namespace

OtaVerifier::OtaVerifier(services::Ota &ota, EventBus &bus) : _ota(ota), _bus(bus) {}

bool OtaVerifier::begin() {
  if (_ota.bootState() != services::OtaBootState::Verifying) {
    return true;  // nothing to verify: no timer
  }

  _timer = xTimerCreate("ota_verify", pdMS_TO_TICKS(OTA_VERIFY_MS), pdTRUE, this, timerCb);
  if (!_timer) {
    LOG_E(TAG, "begin(): unable to create the timer");
    return false;
  }
  return true;
}

void OtaVerifier::start(uint16_t postMask) {
  if (!_timer) {
    return;
  }

  _pending = true;
  _postOk = (postMask & services::SelfTest::CRITICAL) == 0;
  if (!_postOk) {
    LOG_E(TAG, "POST critical fail 0x%04X: rollback in %lu s", postMask, (unsigned long)(OTA_VERIFY_MS / 1000));
  }

  if (xTimerStart(_timer, 0) != pdPASS) {
    // No window end: the image would stay PENDING_VERIFY until a reboot. Not safe: roll back now.
    LOG_E(TAG, "verify timer start failed");
    _ota.rollback();
  }
}

void OtaVerifier::onSensorFrame() {
  if (_pending && !_gotFrame) {
    _gotFrame = true;
    LOG_D(TAG, "verify: sensor frame");
  }
}

void OtaVerifier::onTxDone() {
  if (_pending && !_gotTxDone) {
    _gotTxDone = true;
    LOG_D(TAG, "verify: tx done");
  }
}

bool OtaVerifier::onTimer(uint16_t faultMask) {
  if (!_pending) {
    return false;
  }

  uint16_t faults = faultMask & BLOCKING_FAULTS;
  if (!(_postOk && _gotFrame && _gotTxDone) || faults != 0) {
    LOG_E(TAG, "verify failed: post %s, frame %s, tx %s, faults 0x%04X", _postOk ? "ok" : "fail",
          _gotFrame ? "ok" : "none", _gotTxDone ? "ok" : "none", faults);
    _ota.rollback();
  }

  if (!_ota.confirm()) {
    return false;  // logged by Ota; the timer comes again and tries once more
  }

  _pending = false;
  xTimerStop(_timer, 0);
  return true;
}

void OtaVerifier::timerCb(TimerHandle_t timer) {
  OtaVerifier *self = static_cast<OtaVerifier *>(pvTimerGetTimerID(timer));
  self->_bus.post(EventType_t::OtaVerifyTimer, millis(), 0);
}

}  // namespace app
