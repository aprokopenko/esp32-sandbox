#pragma once
#include <stdint.h>
#include <freertos/FreeRTOS.h>
#include <freertos/timers.h>
#include "services/ota.h"
#include "event_bus.h"

namespace app {

// A new image after an update must run OTA_VERIFY_MS without problems, or it is rolled back.
// Works only when the boot state is Verifying; otherwise every call does nothing.
// During the window it only collects facts: POST critical blocks OK (at boot), a sensor frame, a TxDone.
// The decision is at the end of the window (the verify timer):
//   all facts in and no sensor / radio fault now -> ota.confirm();
//   else -> ota.rollback() (reboot).
// A crash or a hang (TWDT) in the window reboots the pending image: the bootloader rolls back.
// A power loss in the window rolls back too: the price of the minimal run time.
// Timer: auto reload, so an event dropped on a full queue comes again one period later.
// App task only (all methods), except the timer callback, which only posts OtaVerifyTimer.
class OtaVerifier {
public:
  OtaVerifier(services::Ota &ota, EventBus &bus);

  // Creates the timer when the image is Verifying. false: no timer (no memory).
  bool begin();

  // At the app task start, with the POST mask of this boot. Starts the timer.
  void start(uint16_t postMask);

  // Waiting for the decision. While true, a new update must not start: the other slot is the way back.
  bool pending() const { return _pending; }

  void onSensorFrame();
  void onTxDone();

  // The end of the window. faultMask: HealthMonitor's faults now.
  // true: confirmed now (app clears FAULT_OTA_PENDING). A rollback does not return.
  bool onTimer(uint16_t faultMask);

private:
  services::Ota &_ota;
  EventBus &_bus;
  TimerHandle_t _timer = nullptr;
  bool _pending = false;
  bool _postOk = false;
  bool _gotFrame = false;
  bool _gotTxDone = false;

  static void timerCb(TimerHandle_t timer);  // timer task: only post
};

}  // namespace app
