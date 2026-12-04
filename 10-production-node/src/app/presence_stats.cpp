#include "presence_stats.h"

namespace app {

void PresenceStats::begin(uint32_t nowMs) {
  _presentNow = false;
  resetPeriod(nowMs);
}

void PresenceStats::feed(uint32_t tMs, bool present, uint16_t distCm) {
  // the old state lasted from the last frame until now
  if (_presentNow) {
    _presentMs += tMs - _lastMs;
  }
  _lastMs = tMs;
  _presentNow = present;

  if (!present) {
    return;
  }

  _seenInPeriod = true;
  if (distCm == 0) {
    return;  // no target distance in this frame
  }
  if (distCm < _distMin) {
    _distMin = distCm;
  }
  if (distCm > _distMax) {
    _distMax = distCm;
  }
}

PresenceReport PresenceStats::finish(uint32_t endMs) {
  // close the tail: the last state lasted until the period end
  if (_presentNow) {
    _presentMs += endMs - _lastMs;
  }

  uint32_t periodMs = endMs - _startMs;
  bool hasDist = _distMax > 0;

  PresenceReport r = {};
  r.seenInPeriod = _seenInPeriod;
  r.distMinCm = hasDist ? _distMin : 0;
  r.distMaxCm = hasDist ? _distMax : 0;
  if (periodMs > 0) {
    uint32_t pct = (uint64_t)_presentMs * 100 / periodMs;
    r.presencePct = pct > 100 ? 100 : (uint8_t)pct;
  }
  r.periodS = (uint16_t)((periodMs + 500) / 1000);

  resetPeriod(endMs);
  return r;
}

void PresenceStats::resetPeriod(uint32_t startMs) {
  _startMs = startMs;
  _lastMs = startMs;
  _presentMs = 0;
  _seenInPeriod = _presentNow;  // somebody still there: the new period has presence from its start
  _distMin = UINT16_MAX;
  _distMax = 0;
}

}  // namespace app
