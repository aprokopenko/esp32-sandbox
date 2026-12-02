#include "presence_reporter.h"
#include <Arduino.h>
#include "core/log.h"

namespace app {

namespace {
  constexpr const char *TAG = "report";
}  // namespace

PresenceReporter::PresenceReporter(services::Link &link, EventBus &bus) : _link(link), _bus(bus) {}

bool PresenceReporter::begin(uint16_t periodS, uint32_t nowMs) {
  // Auto reload; started only on presence.
  _timer = xTimerCreate("report", pdMS_TO_TICKS((uint32_t)periodS * 1000), pdTRUE, this, timerCb);
  if (!_timer) {
    LOG_E(TAG, "begin(): unable to create the timer");
    return false;
  }
  _stats.begin(nowMs);
  return true;
}

void PresenceReporter::setPeriod(uint16_t periodS) {
  // xTimerChangePeriod() also starts a stopped timer: stop it again when no period runs.
  // A running period gets the new length from now; its stats keep their own start time.
  if (xTimerChangePeriod(_timer, pdMS_TO_TICKS((uint32_t)periodS * 1000), 0) != pdPASS) {
    LOG_E(TAG, "change period failed");
  } else if (!_active) {
    xTimerStop(_timer, 0);
  }
  LOG_I(TAG, "period %u s", periodS);
}

void PresenceReporter::onFrame(uint32_t tMs, bool present, uint16_t distCm) {
  if (_paused) {
    return;
  }

  if (present != _stats.presentNow()) {
    LOG_D(TAG, "presence %s, dist %u cm", present ? "yes" : "no", distCm);
  }

  if (present && !_active) {
    start(tMs);  // before feed: the new period starts with this frame
  }
  _stats.feed(tMs, present, distCm);
}

void PresenceReporter::onTimer(uint32_t tMs) {
  if (!_active || _paused) {
    return;  // an event that was already in the queue when the timer stopped
  }

  PresenceReport r = _stats.finish(tMs);
  if (r.seenInPeriod) {
    send(r);
  }

  if (!r.seenInPeriod && !_stats.presentNow()) {
    stop();  // a full period without presence
  }
}

void PresenceReporter::pause() {
  stop();
  _paused = true;
}

void PresenceReporter::resume(uint32_t nowMs) {
  if (!_paused) {
    return;
  }
  _paused = false;
  _stats.begin(nowMs);  // a clean period: no frames came while paused
}

void PresenceReporter::timerCb(TimerHandle_t timer) {
  // Timer service task: no blocking, no long work.
  PresenceReporter *self = static_cast<PresenceReporter *>(pvTimerGetTimerID(timer));
  self->_bus.post(EventType_t::ReportTimer, millis(), 0);
}

void PresenceReporter::start(uint32_t nowMs) {
  _stats.finish(nowMs);  // drop the time before: nobody was there
  if (xTimerStart(_timer, 0) != pdPASS) {
    LOG_E(TAG, "timer start failed");
    return;
  }
  _active = true;
  LOG_D(TAG, "timer on");
}

void PresenceReporter::stop() {
  if (!_active) {
    return;
  }
  xTimerStop(_timer, 0);
  _active = false;
  LOG_D(TAG, "timer off");
}

void PresenceReporter::send(const PresenceReport &r) {
  LOG_I(TAG, "REPORT min %u max %u cm, %u %%, %u s", r.distMinCm, r.distMaxCm, r.presencePct, r.periodS);

  proto::ReportPayload p = {};
  p.flags = 0;  // continuous values, not sampled
  p.distMinCm = r.distMinCm;
  p.distMaxCm = r.distMaxCm;
  p.presencePct = r.presencePct;
  p.periodS = r.periodS;
  _link.sendReport(p);  // false = txq full, Link logs it
}

}  // namespace app
