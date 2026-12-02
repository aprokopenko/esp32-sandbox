#pragma once
#include <stdint.h>
#include "version.h"  // BUILD_DEV
#include "drivers/power/battery.h"
#include "drivers/presence/presence_sensor.h"
#include "drivers/radio/radio.h"
#include "proto/packet.h"  // POST_* bits
#include "config_store.h"

namespace services {

// POST. A table, not a chain of ifs: a new check is one row.
// The result is a bit mask (proto::POST_*), 0 = all OK. A failed block never stops the start-up:
// it sets its bit and writes an ERROR line ("post" tag).
//
//   bit  block   check                                          quick
//   0    power   no battery (USB), or level >= BAT_MIN_PCT        yes
//   1    nvs     config load result is Ok or Migrated            no (load() runs once)
//   2    sensor  ping(): enable config -> ACK -> end config      yes
//   3    radio   chipVersion() == the expected value              no (the radio belongs to the link task)
//
// scan(): all rows, once at boot. quickCheck(): only the "quick" rows, the others keep their bit.
// The radio state at runtime is fault_mask bit 1 (TX errors), not POST.
//
// Not thread safe: scan() in setup(), everything else in the app task only.
class SelfTest {
public:
  // radioVersion: the value the radio chip must return (SX1276: 0x12). The driver interface
  // does not know which chip it is, main.cpp does.
  SelfTest(drivers::Battery &battery, drivers::PresenceSensor &sensor, drivers::Radio &radio,
           uint8_t radioVersion);

  // From config.load(), before scan().
  void setConfigResult(ConfigLoadRc rc) { _cfgRc = rc; }

  // In setup(): after radio.begin() and sensor.begin(), BEFORE link.begin() (then the link task
  // owns the radio).
  uint16_t scan();

  uint16_t quickCheck();

  uint16_t mask() const { return _mask; }

  // The bits that are worth an ALERT POST_FAIL (sensor, radio). Power and nvs are only flags.
  static constexpr uint16_t CRITICAL = proto::POST_SENSOR | proto::POST_RADIO;

  // Config defaults in use: the nvs row failed with Defaults or StoreError.
  bool configDefaults() const;

#if BUILD_DEV
  // This bit stays set in every result until a reboot, also for rows that quickCheck() does not run.
  void forceFail(uint8_t bit);
#endif

private:
  static constexpr uint8_t BAT_MIN_PCT = 5;  // below: the node will stop soon

  struct Check {
    const char *name;
    uint16_t bit;               // proto::POST_*
    bool quick;                 // quickCheck() runs it
    bool (SelfTest::*fn)();     // true = OK; logs the details (value, rc) on fail
  };
  static const Check CHECKS[];
  static const uint8_t CHECKS_COUNT;

  drivers::Battery &_battery;
  drivers::PresenceSensor &_sensor;
  drivers::Radio &_radio;
  const uint8_t _radioVersion;
  ConfigLoadRc _cfgRc = ConfigLoadRc::StoreError;  // not set = not read
  uint16_t _mask = 0;
#if BUILD_DEV
  uint16_t _forced = 0;
#endif

  void runCheck(const Check &c);
  uint16_t run(bool quickOnly);

  bool checkPower();
  bool checkNvs();
  bool checkSensor();
  bool checkRadio();
};

}  // namespace services
