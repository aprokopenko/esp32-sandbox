#pragma once
#include <stdint.h>

namespace drivers {

// One reading. mv = 0: no battery (USB power only), pct is 0 then.
struct BatteryLevel {
  uint16_t mv;   // voltage of the cell (HEALTH vbat_mv)
  uint8_t pct;   // 0..100, from the Li-ion discharge curve (not linear)
};

// Battery voltage and charge level. Knows nothing about limits for POST: that is SelfTest.
// Not thread safe: setup() (POST) and the app task (HEALTH, self-test) use it, never at the same time.
class Battery {
public:
  virtual ~Battery() = default;

  virtual bool begin() = 0;

  // mV and % from the same samples. Blocks for a few ms.
  virtual BatteryLevel read() = 0;
};

}  // namespace drivers
