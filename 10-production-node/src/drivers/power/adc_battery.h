#pragma once
#include "battery.h"

namespace drivers {

// Battery on an ADC pin through a resistor divider (TTGO LoRa32 v2.1: GPIO 35, 100k/100k).
// analogReadMilliVolts(): the core uses the eFuse ADC calibration, so no own curve here.
//
// "No battery": without a cell the charger output (TP4054) is not a stable voltage.
// TODO: measure on the board (USB only / battery only / both) and write the rule here,
// the same way as the sensor bench test in stage 2. Until then: below NO_BATTERY_MV = no battery.
// Seen (stage 6): USB only, no battery -> 4140..4282 mV, two reads 1 ms apart differ by ~140 mV.
// So "no battery" is not detected now: it shows as a full battery. Accepted for now.
class AdcBattery : public Battery {
public:
  // divider: Vbat / Vpin (2 for 100k/100k).
  AdcBattery(uint8_t pin, uint8_t divider);

  bool begin() override;           // one read: the pin becomes an ADC channel (default 11 dB, up to ~3.1 V)
  BatteryLevel read() override;    // SAMPLES reads, mean x divider; < NO_BATTERY_MV -> {0, 0}

  // mV -> % by CURVE, linear between the points; below the first point 0, above the last 100.
  // Pure function: can be tested on the PC.
  static uint8_t levelPct(uint16_t mv);

private:
  static constexpr uint8_t SAMPLES = 8;
  static constexpr uint16_t NO_BATTERY_MV = 2500;  // first guess, see the TODO above

  // Li-ion at a small load, rough points. TODO: check against a real discharge.
  struct CurvePoint {
    uint16_t mv;
    uint8_t pct;
  };
  static constexpr CurvePoint CURVE[] = {
    {3300, 0}, {3600, 10}, {3700, 30}, {3800, 50}, {3900, 65}, {4000, 80}, {4100, 92}, {4200, 100},
  };

  const uint8_t _pin;
  const uint8_t _divider;
};

}  // namespace drivers
