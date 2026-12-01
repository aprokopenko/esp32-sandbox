#pragma once
#include <stdint.h>

// Statistics for one report period. Pure logic: no Arduino, no FreeRTOS, so it can be tested on the PC.
// Time comes from the caller (t_ms of the events), never from millis().

namespace app {

// The REPORT payload values (PROTOCOL.md, REPORT 0x01), without radio framing.
struct PresenceReport {
  bool seenInPeriod;     // somebody was present at least once in the period
  uint16_t distMinCm;    // only from frames with presence
  uint16_t distMaxCm;
  uint8_t presencePct;   // part of the period with presence, 0..100
  uint16_t periodS;
};

class PresenceStats {
public:
  // Starts the first period. Nobody present until the first frame says otherwise.
  void begin(uint32_t nowMs);

  // One sensor frame. Presence time grows between frames: the state of a frame lasts until the next frame.
  void feed(uint32_t tMs, bool present, uint16_t distCm);

  // Somebody was present at least once in the current period (so far).
  bool seenInPeriod() const { return _seenInPeriod; }
  // Somebody is present now (state of the last frame). The next period starts with it.
  bool presentNow() const { return _presentNow; }

  // Closes the period at endMs, gives its values, starts the next period at endMs.
  // The last frame state goes on into the next period.
  PresenceReport finish(uint32_t endMs);

private:
  uint32_t _startMs = 0;      // start of the current period
  uint32_t _lastMs = 0;       // last frame (or period start)
  uint32_t _presentMs = 0;    // presence time in the current period
  bool _presentNow = false;   // state of the last frame
  bool _seenInPeriod = false; // presence at least once in the current period
  uint16_t _distMin = UINT16_MAX;
  uint16_t _distMax = 0;

  void resetPeriod(uint32_t startMs);  // values only, not _presentNow
};

}  // namespace app
