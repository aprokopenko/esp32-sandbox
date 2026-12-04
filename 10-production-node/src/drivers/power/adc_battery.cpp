#include "adc_battery.h"
#include <Arduino.h>

namespace drivers {

AdcBattery::AdcBattery(uint8_t pin, uint8_t divider) : _pin(pin), _divider(divider) {}

bool AdcBattery::begin() {
  // Arduino core 3.x: the pin becomes an ADC channel only on the first analogRead*(), so
  // analogSetPinAttenuation() before it fails ("Pin is not configured as analog channel").
  // The default attenuation is 11 dB already. One read here: the pin is set up and the
  // calibration handle is made now, not inside the first POST.
  analogReadMilliVolts(_pin);
  return true;
}

BatteryLevel AdcBattery::read() {
  uint32_t sum = 0;
  for (uint8_t i = 0; i < SAMPLES; i++) {
    sum += analogReadMilliVolts(_pin);
  }
  uint16_t mv = (uint16_t)(sum / SAMPLES * _divider);

  if (mv < NO_BATTERY_MV) {
    return {0, 0};
  }
  return {mv, levelPct(mv)};
}

uint8_t AdcBattery::levelPct(uint16_t mv) {
  constexpr size_t n = sizeof(CURVE) / sizeof(CURVE[0]);

  if (mv <= CURVE[0].mv) {
    return CURVE[0].pct;
  }
  for (size_t i = 1; i < n; i++) {
    if (mv <= CURVE[i].mv) {
      const CurvePoint &a = CURVE[i - 1];
      const CurvePoint &b = CURVE[i];
      return (uint8_t)(a.pct + (uint32_t)(mv - a.mv) * (b.pct - a.pct) / (b.mv - a.mv));
    }
  }
  return CURVE[n - 1].pct;
}

}  // namespace drivers
