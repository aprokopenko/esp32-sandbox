#pragma once
#include <stdint.h>
#include <functional>

namespace drivers {

// One report from the sensor. Presence only: the module does not tell motion from static.
struct SensorFrame {
  uint32_t t_ms;     // monotonic time when the frame was parsed
  bool present;      // module state 2/3 = true, 0/1 = false
  uint16_t dist_cm;  // nearest target, updated ~every 2 s (distance rate 0.5 Hz)
};

// Settings that are written into the sensor.
struct SensorParams {
  uint8_t maxGate;   // farthest gate, 1..16 (~0.7 m per gate)
  uint8_t delayS;    // unmanned delay, 10..120 s
  uint8_t rateDhz;   // status report rate, 5..80 (0.1 Hz). Distance rate is not changed
};

// Module firmware version. All 0 = not read yet.
struct SensorVersion {
  uint16_t major;
  uint16_t minor;
  uint16_t patch;
};

// Auto threshold progress.
enum class CalibState : uint8_t {
  Running,  // a progress frame came
  Done,     // progress 100
  Failed,   // no progress for 10 s, or no 100 after scan time + 30 s
};

struct CalibStatus {
  uint32_t t_ms;
  CalibState state;
  uint8_t progress;  // 0..100 %
};

// Both callbacks are called from the sensor task. Must be short: copy the data and return.
// Never call a sensor command from a callback: the command waits for an ACK from the same task (deadlock).
using SensorFrameCallback_t = std::function<void(const SensorFrame &frame)>;
using CalibCallback_t = std::function<void(const CalibStatus &status)>;

class PresenceSensor {
public:
  virtual ~PresenceSensor() = default;

  // Starts the UART and the task, reads the firmware version, sets minimal output mode.
  // Does not write params: the caller decides (settings sync).
  virtual bool begin() = 0;
  // Writes params, reads them back. true only when the read-back values are equal.
  virtual bool apply(const SensorParams &params) = 0;
  // Starts auto threshold. true = the module took the command. The result comes through onCalib().
  virtual bool calibrate(uint16_t scanS) = 0;
  virtual bool calibrating() const = 0;
  // The module answers: enable config -> ACK -> end config. Note: the module restarts detection after it.
  virtual bool ping() = 0;

  // Set before begin(): the task reads the callbacks without a lock.
  virtual void onFrame(SensorFrameCallback_t cb) = 0;
  virtual void onCalib(CalibCallback_t cb) = 0;

  // Level of the OUT pin: true = somebody.
  virtual bool presence() const = 0;
  virtual const SensorVersion &firmwareVersion() const = 0;

  // Dev: log every frame from the sensor (`sensor raw on|off`).
  virtual void setRawLog(bool on) = 0;
  virtual bool rawLog() const = 0;
};

}  // namespace drivers
