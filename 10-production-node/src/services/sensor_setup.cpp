#include "sensor_setup.h"
#include "core/log.h"

namespace services {

using drivers::BlobOpRc;
using drivers::SensorParams;

namespace {
  constexpr const char *TAG = "sensset";

  bool sameParams(const SensorParams &a, const SensorParams &b) {
    return a.maxGate == b.maxGate && a.delayS == b.delayS && a.rateDhz == b.rateDhz;
  }
}  // namespace

SensorSetup::SensorSetup(drivers::PresenceSensor &sensor, drivers::BlobStore &store)
  : _sensor(sensor), _store(store) {}

SensorApplyRc SensorSetup::apply(const SensorParams &next, bool force) {
  return write(next, force, false);
}

SensorApplyRc SensorSetup::calibrationDone(const SensorParams &next) {
  return write(next, true, true);
}

bool SensorSetup::calibrated() {
  Record rec = {};
  return load(rec) && rec.calibrated;
}

SensorApplyRc SensorSetup::write(const SensorParams &next, bool force, bool calibrated) {
  const drivers::SensorVersion &fw = _sensor.firmwareVersion();

  Record rec = {};
  bool have = load(rec);
  bool inSync = have
             && sameParams(rec.params, next)
             && rec.fwMajor == fw.major && rec.fwMinor == fw.minor && rec.fwPatch == fw.patch;

  if (inSync && !force) {
    LOG_I(TAG, "params in sync, not written");
    return SensorApplyRc::InSync;
  }

  if (!_sensor.apply(next)) {
    LOG_E(TAG, "params not applied");
    return SensorApplyRc::ApplyFailed;  // record not changed: the next apply() tries again
  }

  if (!have) {
    rec = {};  // load() may have left a part of a wrong-size record
  }
  rec.params = next;
  rec.fwMajor = fw.major;
  rec.fwMinor = fw.minor;
  rec.fwPatch = fw.patch;
  if (calibrated) {
    rec.calibrated = 1;  // never cleared here: a new module comes with a new firmware or a new calib
  }

  LOG_I(TAG, "params written: gate %u, delay %u s, rate %u dHz",
        next.maxGate, next.delayS, next.rateDhz);

  return save(rec) ? SensorApplyRc::Ok : SensorApplyRc::StoreError;
}

bool SensorSetup::load(Record &out) {
  size_t len = sizeof(out);
  BlobOpRc rc = _store.getBlob(NS, KEY, &out, len);
  if (rc == BlobOpRc::NotFound) {
    return false;
  }
  if (rc != BlobOpRc::Ok || len != sizeof(out)) {
    // Another layout (older firmware) or a read error: write everything again.
    LOG_W(TAG, "no valid record (rc %u, %u bytes)", (unsigned)rc, (unsigned)len);
    return false;
  }
  return true;
}

bool SensorSetup::save(const Record &rec) {
  if (_store.setBlob(NS, KEY, &rec, sizeof(rec)) != BlobOpRc::Ok) {
    LOG_E(TAG, "record not saved");
    return false;
  }
  return true;
}

}  // namespace services
