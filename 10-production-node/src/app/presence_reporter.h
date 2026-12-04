#pragma once
#include <stdint.h>
#include <freertos/FreeRTOS.h>
#include <freertos/timers.h>
#include "services/link.h"
#include "event_bus.h"
#include "presence_stats.h"

namespace app {

// Presence periods and REPORT frames.
// Owns the report timer and PresenceStats. The timer runs only while somebody is present,
// and one more period after: no presence, no timer.
// App task only (all methods), except the timer callback, which only posts ReportTimer.
class PresenceReporter {
public:
  PresenceReporter(services::Link &link, EventBus &bus);

  // false: no timer.
  bool begin(uint16_t periodS, uint32_t nowMs);

  // A running period gets the new length from now.
  void setPeriod(uint16_t periodS);

  // Ignored while paused.
  void onFrame(uint32_t tMs, bool present, uint16_t distCm);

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

  void start(uint32_t nowMs);
  void stop();
  void send(const PresenceReport &r);
};

}  // namespace app
