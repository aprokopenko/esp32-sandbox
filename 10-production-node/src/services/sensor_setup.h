#pragma once
#include <stdint.h>
#include "drivers/presence/presence_sensor.h"
#include "drivers/storage/blob_store.h"

namespace services {

enum class SensorApplyRc : uint8_t {
  Ok,           // params written to the module and read back; record saved
  InSync,       // the module already has these params: nothing written
  ApplyFailed,  // the module did not take the params (or read-back differs): record not changed
  StoreError,   // the module took the params, but the record was not saved: next start writes again
};

// Brings the module to the wanted params with as few writes to its flash as possible.
// Keeps a record of what was written last time: BlobStore namespace "sens", key "applied".
// What params are wanted is not decided here: they come from the config (app passes them).
// Not thread safe, and the calls block for seconds (sensor commands): call only from the app task.
// `config reset` does not touch the record: the next apply() compares and writes what changed.
class SensorSetup {
public:
  SensorSetup(drivers::PresenceSensor &sensor, drivers::BlobStore &store);

  // Writes when the params differ from the record, or there is no record, or the module
  // firmware is another one. force: write anyway.
  SensorApplyRc apply(const drivers::SensorParams &next, bool force = false);

  // Auto threshold Done: it resets the module mode, so all params are written again (force),
  // and the record gets calibrated = true.
  SensorApplyRc calibrationDone(const drivers::SensorParams &next);

  // Auto threshold was done at least once with this module (from the record). For HEALTH / POST later.
  bool calibrated();

private:
  static constexpr const char *NS = "sens";
  static constexpr const char *KEY = "applied";

  // The flash format: fields only at the end. A record of another size is treated as no record.
  struct Record {
    drivers::SensorParams params;
    uint16_t fwMajor;
    uint16_t fwMinor;
    uint16_t fwPatch;
    uint8_t calibrated;  // 0 / 1; not bool: fixed size in flash
  };

  drivers::PresenceSensor &_sensor;
  drivers::BlobStore &_store;

  bool load(Record &out);         // false: no record, a wrong size or a read error
  bool save(const Record &rec);
  SensorApplyRc write(const drivers::SensorParams &next, bool force, bool calibrated);
};

}  // namespace services
