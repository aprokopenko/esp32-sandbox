#pragma once
#include <stdint.h>
#include <freertos/FreeRTOS.h>
#include <freertos/timers.h>
#include "services/ota.h"
#include "event_bus.h"

namespace app {

// A new image after an update must prove it works, or it is rolled back.
// Works only when the boot state is Verifying; otherwise every call does nothing.
// Confirms when all three came: POST critical blocks OK (at boot), a sensor frame, a TxDone.
// Owns the verify timer (OTA_VERIFY_MS, auto reload, stopped on confirm):
// still not confirmed -> ota.rollback() (reboot).
// A POST critical fail never confirms: the timer rolls back, even if the old image has the same fault.
// App task only (all methods), except the timer callback, which only posts OtaVerifyTimer.
class OtaVerifier {
public:
  OtaVerifier(services::Ota &ota, EventBus &bus);

  // Creates the timer when the image is Verifying. false: no timer (no memory).
  bool begin();

  // At the app task start, with the POST mask of this boot. Starts the timer.
  void start(uint16_t postMask);

  // Waiting for the confirm. While true, a new update must not start: the other slot is the way back.
  bool pending() const { return _pending; }

  // Return true when this call confirmed the image (app clears FAULT_OTA_PENDING).
  bool onSensorFrame();
  bool onTxDone();

  // The deadline. Still pending: does not return (rollback + reboot).
  void onTimer();

private:
  services::Ota &_ota;
  EventBus &_bus;
  TimerHandle_t _timer = nullptr;
  bool _pending = false;
  bool _postOk = false;
  bool _gotFrame = false;
  bool _gotTxDone = false;

  static void timerCb(TimerHandle_t timer);  // timer task: only post

  // All three in -> ota.confirm(), timer off. true when confirmed now.
  bool tryConfirm();
};

}  // namespace app
