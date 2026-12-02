#include "self_test.h"
#include "core/log.h"

namespace services {

namespace {
  constexpr const char *TAG = "post";
}  // namespace

const SelfTest::Check SelfTest::CHECKS[] = {
  {"power", proto::POST_POWER, true, &SelfTest::checkPower},
  {"nvs", proto::POST_NVS, false, &SelfTest::checkNvs},
  {"sensor", proto::POST_SENSOR, true, &SelfTest::checkSensor},
  {"radio", proto::POST_RADIO, false, &SelfTest::checkRadio},
};
const uint8_t SelfTest::CHECKS_COUNT = sizeof(CHECKS) / sizeof(CHECKS[0]);

SelfTest::SelfTest(drivers::Battery &battery, drivers::PresenceSensor &sensor, drivers::Radio &radio,
                   uint8_t radioVersion)
  : _battery(battery), _sensor(sensor), _radio(radio), _radioVersion(radioVersion) {}

uint16_t SelfTest::scan() {
  return run(false);
}

uint16_t SelfTest::quickCheck() {
  return run(true);
}

bool SelfTest::configDefaults() const {
  return _cfgRc == ConfigLoadRc::Defaults || _cfgRc == ConfigLoadRc::StoreError;
}

#if BUILD_DEV
void SelfTest::forceFail(uint8_t bit) {
  _forced |= (uint16_t)(1u << bit);
  LOG_W(TAG, "bit %u forced to fail until reboot", bit);
}
#endif

uint16_t SelfTest::run(bool quickOnly) {
  for (uint8_t i = 0; i < CHECKS_COUNT; i++) {
    if (!quickOnly || CHECKS[i].quick) {
      runCheck(CHECKS[i]);
    }
  }

#if BUILD_DEV
  _mask |= _forced;
#endif

  if (_mask == 0) {
    LOG_I(TAG, "%s: all OK", quickOnly ? "quick" : "scan");
  } else {
    LOG_E(TAG, "%s: post_mask 0x%04X", quickOnly ? "quick" : "scan", _mask);
  }
  return _mask;
}

void SelfTest::runCheck(const Check &c) {
  if ((this->*c.fn)()) {
    _mask &= ~c.bit;
    LOG_D(TAG, "%s OK", c.name);
  } else {
    _mask |= c.bit;
    // The check itself wrote the details (value, rc) as ERROR.
  }
}

bool SelfTest::checkPower() {
  drivers::BatteryLevel b = _battery.read();
  if (b.mv == 0) {
    LOG_D(TAG, "power: no battery (USB)");
    return true;
  }
  if (b.pct < BAT_MIN_PCT) {
    LOG_E(TAG, "power FAIL: %u %% (%u mV)", b.pct, b.mv);
    return false;
  }
  LOG_D(TAG, "power: %u %% (%u mV)", b.pct, b.mv);
  return true;
}

bool SelfTest::checkNvs() {
  if (_cfgRc == ConfigLoadRc::Ok || _cfgRc == ConfigLoadRc::Migrated) {
    return true;
  }
  LOG_E(TAG, "nvs FAIL: config load rc %u", (unsigned)_cfgRc);
  return false;
}

bool SelfTest::checkSensor() {
  if (_sensor.ping()) {
    return true;
  }
  LOG_E(TAG, "sensor FAIL: no answer to ping");
  return false;
}

bool SelfTest::checkRadio() {
  uint8_t v = _radio.chipVersion();
  if (v == _radioVersion) {
    return true;
  }
  LOG_E(TAG, "radio FAIL: version 0x%02X, want 0x%02X", v, _radioVersion);
  return false;
}

}  // namespace services
