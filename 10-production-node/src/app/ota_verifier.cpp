#include "ota_verifier.h"
#include <Arduino.h>
#include "config.h"  // OTA_VERIFY_MS
#include "core/log.h"
#include "services/self_test.h"  // SelfTest::CRITICAL

namespace app {

namespace {
  constexpr const char *TAG = "ota";
}  // namespace

OtaVerifier::OtaVerifier(services::Ota &ota, EventBus &bus) : _ota(ota), _bus(bus) {}

bool OtaVerifier::begin() {
  if (_ota.bootState() != services::OtaBootState::Verifying) {
    return true;  // nothing to verify: no timer
  }

  // Auto reload: a timer event dropped on a full queue comes again one period later.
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
    LOG_E(TAG, "POST critical fail 0x%04X: no confirm, rollback in %lu s", postMask,
          (unsigned long)(OTA_VERIFY_MS / 1000));
  }

  if (xTimerStart(_timer, 0) != pdPASS) {
    // No deadline: the image stays PENDING_VERIFY until it confirms or reboots (then the bootloader
    // rolls back). Not safe to just go on: roll back now.
    LOG_E(TAG, "verify timer start failed");
    _ota.rollback();
  }
}

bool OtaVerifier::onSensorFrame() {
  if (!_pending || _gotFrame) {
    return false;
  }
  _gotFrame = true;
  LOG_D(TAG, "verify: sensor frame");
  return tryConfirm();
}

bool OtaVerifier::onTxDone() {
  if (!_pending || _gotTxDone) {
    return false;
  }
  _gotTxDone = true;
  LOG_D(TAG, "verify: tx done");
  return tryConfirm();
}

void OtaVerifier::onTimer() {
  if (!_pending) {
    return;  // confirmed just before the timer event was handled
  }
  LOG_E(TAG, "not confirmed in time: post %s, frame %s, tx %s", _postOk ? "ok" : "fail",
        _gotFrame ? "ok" : "none", _gotTxDone ? "ok" : "none");
  _ota.rollback();
}

void OtaVerifier::timerCb(TimerHandle_t timer) {
  OtaVerifier *self = static_cast<OtaVerifier *>(pvTimerGetTimerID(timer));
  self->_bus.post(EventType_t::OtaVerifyTimer, millis(), 0);
}

bool OtaVerifier::tryConfirm() {
  if (!(_postOk && _gotFrame && _gotTxDone)) {
    return false;
  }
  if (!_ota.confirm()) {
    return false;  // logged by Ota; the timer rolls back
  }

  _pending = false;
  xTimerStop(_timer, 0);
  return true;
}

}  // namespace app
