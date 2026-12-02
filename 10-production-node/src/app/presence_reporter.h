#pragma once
#include <stdint.h>
#include <freertos/FreeRTOS.h>
#include <freertos/timers.h>
#include "services/link.h"
#include "event_bus.h"
#include "presence_stats.h"

namespace app {

// Presence periods and REPORT frames (IMPLEMENTATION.md, "Timers": report).
// Owns the report timer and PresenceStats. The timer runs only while somebody is present,
// and one more period after: no presence, no timer.
// App task only (all methods), except the timer callback, which only posts ReportTimer.
class PresenceReporter {
public:
  PresenceReporter(services::Link &link, EventBus &bus);

  // Creates the timer (stopped), starts the first period. false: no timer.
  bool begin(uint16_t periodS, uint32_t nowMs);

  // From App on ConfigChanged. xTimerChangePeriod() also starts a stopped timer:
  // stop it again when no period runs. A running period gets the new length from now.
  void setPeriod(uint16_t periodS);

  // SensorFrame. Ignored while paused. First presence -> new period, timer on.
  void onFrame(uint32_t tMs, bool present, uint16_t distCm);

  // ReportTimer: finish the period, REPORT if somebody was seen, timer off after a full empty period.
  void onTimer(uint32_t tMs);

  // Calibration: the module sends no presence frames. pause() stops the period and the timer;
  // resume() starts a clean period. Both are safe to call twice.
  void pause();
  void resume(uint32_t nowMs);
  bool paused() const { return _paused; }

private:
  services::Link &_link;
  EventBus &_bus;
  TimerHandle_t _timer = nullptr;
  PresenceStats _stats;
  bool _active = false;   // the timer runs
  bool _paused = false;

  static void timerCb(TimerHandle_t timer);  // timer task: only post

  void start(uint32_t nowMs);   // first presence: new period, timer on
  void stop();                  // timer off
  // PresenceReport -> proto::ReportPayload -> _link.sendReport(). Log line (INFO).
  void send(const PresenceReport &r);
};

}  // namespace app
