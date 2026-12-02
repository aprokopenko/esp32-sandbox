#pragma once
#include <stdint.h>
#include <stddef.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include "version.h"  // BUILD_DEV
#include "drivers/storage/blob_store.h"

namespace services {

// Version of the Config layout. +1 when a field is added (only at the end).
constexpr uint16_t CFG_VERSION = 2;

// The user settings. Stored as one blob in NVS (namespace "cfg", key "cfg").
// Rules:
//   - fields are only added at the end; rename or reorder only together with a migrate step;
//   - fixed-width types only, the layout is the flash format;
//   - defaults come from FIELDS[], never from this struct.
//   - a new field may land in the padding of the old struct (logLevel sits in the v1 pad byte):
//     load() gives every field newer than the stored version its default, never the bytes from flash.
struct Config {
  // v1
  uint16_t reportPeriodS;    // report_period_s    10..3600
  uint16_t checkPeriodS;     // check_period_s     60..600
  uint16_t healthPeriodMin;  // health_period_min  1..1440
  uint8_t txPowerDbm;        // tx_power_dbm       2..14
  // v2
  uint8_t logLevel;          // log_level          0..5
  uint8_t sensorLostS;       // sensor_lost_s      2..60
  uint8_t sensorMaxGate;     // sensor_max_gate    1..16
  uint8_t sensorDelayS;      // sensor_delay_s     10..120
  uint8_t sensorRateDhz;     // sensor_rate_dhz    5..80
};

// One row of the limits table. config get, config set, defaults() and validate() all use it.
struct ConfigField {
  const char *name;  // console name: "report_period_s"
  uint16_t offset;   // offsetof(Config, ...)
  uint8_t size;      // 1, 2 or 4 bytes, unsigned
  uint8_t ver;       // cfg_version that added the field
  int32_t min;
  int32_t max;
  int32_t def;
};

// What load() found. For the log and the POST nvs bit (stage 6).
enum class ConfigLoadRc : uint8_t {
  Ok,        // blob read, same version, all fields valid
  Migrated,  // older cfg_version: migrated and saved
  Fixed,     // some fields out of range: replaced with defaults (WARN per field), saved
  Defaults,  // no blob (first start) or bad header: defaults saved
  StoreError,  // read or save failed: defaults in RAM only
};

enum class ConfigSetRc : uint8_t {
  Ok,
  Same,        // new value == old value: nothing written, no event
  Unknown,     // no field with this name
  NotNumber,   // value is not a decimal integer
  Range,       // out of min..max
  StoreError,  // save failed: the old value stays, in RAM and in flash
};

// Owns the config: RAM copy + NVS blob. Thread safe: console task writes, app task reads.
// Blob: [cfg_version u16][size u16][Config ...]
// After a successful set()/reset() it posts ConfigChanged to app (val = field index, or CFG_ALL).
// The RAM copy changes only after the blob is saved: RAM and flash never disagree.
class ConfigStore {
public:
  static constexpr int32_t CFG_ALL = -1;  // ConfigChanged val after reset()

  explicit ConfigStore(drivers::BlobStore &store);

  // In setup(), before any task reads the config. Steps: defaults → copy min(size) bytes →
  // migrate from the stored version → validate → save if anything changed.
  // A stored version newer than CFG_VERSION (rollback to old firmware): the fields we know are kept.
  ConfigLoadRc load();

  // Queue to app for ConfigChanged. No queue: changes are saved, but nobody is told.
  void setEvents(QueueHandle_t events);

  // A copy, under the lock.
  Config get() const;

  // Console: config set <name> <value>. oldVal / newVal are filled for Ok and Same.
  ConfigSetRc set(const char *name, const char *text, int32_t &oldVal, int32_t &newVal);

  // Defaults of this firmware, saved. Other namespaces (ident, boot, sens) are not touched.
  bool reset();

  // The limits table, for config get.
  static const ConfigField FIELDS[];
  static const uint8_t FIELDS_COUNT;
  static int32_t value(const Config &cfg, const ConfigField &f);
  static const ConfigField *find(const char *name);  // nullptr: no such field

  // The cfg_version in flash after load() (before migration), for `version` and the log.
  uint16_t storedVersion() const { return _storedVersion; }

#if BUILD_DEV
  // config ver <n>: writes the blob with another cfg_version, RAM is not changed. Reboot to test a migration.
  bool writeVersion(uint16_t ver);
  // config stress <n>: n saves, report_period_s 30 and 60 one after the other, a log line per save.
  // Test 5A: cut the power while it runs. Blocks the caller for the whole time.
  void stress(uint16_t count);
#endif

private:
  static constexpr const char *NS = "cfg";
  static constexpr const char *KEY = "cfg";

  struct Header {
    uint16_t version;
    uint16_t size;  // sizeof(Config) of the firmware that saved it
  };

  drivers::BlobStore &_store;
  QueueHandle_t _events = nullptr;
  SemaphoreHandle_t _lock = nullptr;
  Config _cfg = {};                     // defaults() in load()
  uint16_t _storedVersion = 0;

  static Config defaults();
  static void setValue(Config &cfg, const ConfigField &f, int32_t v);
  static uint16_t sizeOfVersion(uint16_t ver);  // payload size of an older cfg_version (end of its last field)
  // Out of range → default + WARN. Returns the number of fixed fields.
  static uint8_t validate(Config &cfg);
  // migrate_N(): from version N to N+1. Empty while fields are only added.
  static void migrate(Config &cfg, uint16_t fromVersion);

  bool save(const Config &cfg);         // header + cfg as one blob, one setBlob()
  void notify(int32_t fieldIdx);        // ConfigChanged to app, never blocks
};

}  // namespace services
