#include "config_store.h"
#include <Arduino.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "core/log.h"
#include "event.h"

namespace services {

using drivers::BlobOpRc;

namespace {
  constexpr const char *TAG = "cfg";

  // Read buffer: room for a blob from a newer firmware with more fields (rollback case).
  constexpr size_t BLOB_MAX = 128;

  // How long notify() waits for a place in the queue. Called from the console task, never from app.
  constexpr uint32_t NOTIFY_WAIT_MS = 100;

#if BUILD_DEV
  constexpr uint32_t STRESS_PAUSE_MS = 10;  // lets the log task print, so the ring does not overflow
#endif

  // Locks a FreeRTOS mutex for the scope.
  class Guard {
  public:
    explicit Guard(SemaphoreHandle_t m) : _m(m) { xSemaphoreTake(_m, portMAX_DELAY); }
    ~Guard() { xSemaphoreGive(_m); }

  private:
    SemaphoreHandle_t _m;
  };
}  // namespace

// One line per field. offsetof / sizeof come from the struct, so the table can not point to a wrong place.
#define CFG_FIELD(member, name, ver, min, max, def) \
  {name, offsetof(Config, member), sizeof(Config::member), ver, min, max, def}

const ConfigField ConfigStore::FIELDS[] = {
  CFG_FIELD(reportPeriodS,   "report_period_s",   1, 10, 3600, 10),
  CFG_FIELD(checkPeriodS,    "check_period_s",    1, 60, 600,  60),
  CFG_FIELD(healthPeriodMin, "health_period_min", 1, 1,  1440, 15),
  CFG_FIELD(txPowerDbm,      "tx_power_dbm",      1, 2,  14,   14),
  CFG_FIELD(logLevel,        "log_level",         2, 0,  5,    LOG_DEFAULT_LEVEL),  // dev 4, prod 2
  CFG_FIELD(sensorLostS,     "sensor_lost_s",     2, 2,  60,   5),
  CFG_FIELD(sensorMaxGate,   "sensor_max_gate",   2, 1,  16,   8),
  CFG_FIELD(sensorDelayS,    "sensor_delay_s",    2, 10, 120,  10),
  CFG_FIELD(sensorRateDhz,   "sensor_rate_dhz",   2, 5,  80,   20),
};
const uint8_t ConfigStore::FIELDS_COUNT = sizeof(FIELDS) / sizeof(FIELDS[0]);

#undef CFG_FIELD

static_assert(sizeof(uint16_t) * 2 + sizeof(Config) <= BLOB_MAX, "BLOB_MAX too small for Config");

ConfigStore::ConfigStore(drivers::BlobStore &store) : _store(store) {
  // Works before the scheduler starts. No log here: a static object may be built before Log::begin().
  _lock = xSemaphoreCreateMutex();
}

ConfigLoadRc ConfigStore::load() {
  Config cfg = defaults();
  ConfigLoadRc rc = ConfigLoadRc::Ok;
  bool needSave = false;

  uint8_t buf[BLOB_MAX];
  size_t len = sizeof(buf);
  BlobOpRc opRc = _store.getBlob(NS, KEY, buf, len);

  Header hdr = {0, 0};
  if (opRc == BlobOpRc::Ok && len >= sizeof(Header)) {
    memcpy(&hdr, buf, sizeof(hdr));
  }
  _storedVersion = hdr.version;

  if (opRc == BlobOpRc::Error) {
    // Do not save: the old blob may be fine, a write could make it worse.
    LOG_E(TAG, "load(): read failed, defaults in RAM only");
    rc = ConfigLoadRc::StoreError;
  } else if (opRc == BlobOpRc::NotFound) {
    LOG_I(TAG, "no config yet, defaults");
    rc = ConfigLoadRc::Defaults;
    needSave = true;
  } else if (opRc == BlobOpRc::TooBig || len < sizeof(Header)
             || hdr.version == 0 || hdr.size != len - sizeof(Header)) {
    LOG_W(TAG, "bad config blob (%u bytes, v%u, size %u), defaults",
          (unsigned)len, hdr.version, hdr.size);
    rc = ConfigLoadRc::Defaults;
    needSave = true;
  } else {
    // Old fields in place, new fields keep the defaults from the code.
    size_t n = hdr.size < sizeof(Config) ? hdr.size : sizeof(Config);
    memcpy(&cfg, buf + sizeof(Header), n);
    // The copy can cover a new field too: it may sit in the padding of the old struct.
    for (uint8_t i = 0; i < FIELDS_COUNT; i++) {
      if (FIELDS[i].ver > hdr.version) {
        setValue(cfg, FIELDS[i], FIELDS[i].def);
      }
    }

    if (hdr.version < CFG_VERSION) {
      for (uint16_t v = hdr.version; v < CFG_VERSION; v++) {
        migrate(cfg, v);
      }
      LOG_I(TAG, "cfg migrated %u -> %u", hdr.version, CFG_VERSION);
      rc = ConfigLoadRc::Migrated;
    } else if (hdr.version > CFG_VERSION) {
      // Rollback to an older firmware: fields we do not know are dropped at the next save.
      LOG_W(TAG, "cfg v%u is newer than firmware v%u, unknown fields dropped", hdr.version, CFG_VERSION);
    }

    needSave = hdr.version != CFG_VERSION || hdr.size != sizeof(Config);

    uint8_t fixed = validate(cfg);
    if (fixed > 0) {
      rc = ConfigLoadRc::Fixed;
      needSave = true;
    }
  }

  if (needSave && !save(cfg)) {
    rc = ConfigLoadRc::StoreError;
  }

  {
    Guard g(_lock);
    _cfg = cfg;
  }

  LOG_I(TAG, "loaded: v%u (stored v%u), rc %u", CFG_VERSION, _storedVersion, (unsigned)rc);
  return rc;
}

void ConfigStore::setEvents(QueueHandle_t events) {
  _events = events;
}

Config ConfigStore::get() const {
  Guard g(_lock);
  return _cfg;
}

// `text`, not `value`: value() is a member function.
ConfigSetRc ConfigStore::set(const char *name, const char *text, int32_t &oldVal, int32_t &newVal) {
  const ConfigField *f = find(name);
  if (!f) {
    return ConfigSetRc::Unknown;
  }

  char *end = nullptr;
  errno = 0;
  long v = strtol(text, &end, 10);
  if (end == text || *end != '\0') {
    return ConfigSetRc::NotNumber;
  }
  if (errno == ERANGE || v < f->min || v > f->max) {
    return ConfigSetRc::Range;
  }

  {
    Guard g(_lock);
    oldVal = value(_cfg, *f);
    newVal = (int32_t)v;
    if (oldVal == newVal) {
      return ConfigSetRc::Same;  // no flash write, no event
    }

    // Change a copy; RAM gets it only after the blob is saved.
    Config next = _cfg;
    setValue(next, *f, newVal);
    if (!save(next)) {
      return ConfigSetRc::StoreError;
    }
    _cfg = next;
  }

  LOG_I(TAG, "%s %ld -> %ld", f->name, (long)oldVal, (long)newVal);
  notify(f - FIELDS);
  return ConfigSetRc::Ok;
}

bool ConfigStore::reset() {
  {
    Guard g(_lock);
    Config d = defaults();
    if (!save(d)) {
      return false;
    }
    _cfg = d;
  }

  LOG_I(TAG, "reset to defaults");
  notify(CFG_ALL);
  return true;
}

int32_t ConfigStore::value(const Config &cfg, const ConfigField &f) {
  const uint8_t *p = reinterpret_cast<const uint8_t *>(&cfg) + f.offset;
  switch (f.size) {
    case 1: {
      uint8_t v;
      memcpy(&v, p, 1);
      return v;
    }
    case 2: {
      uint16_t v;
      memcpy(&v, p, 2);
      return v;
    }
    case 4: {
      uint32_t v;
      memcpy(&v, p, 4);
      return (int32_t)v;
    }
    default:
      return 0;
  }
}

void ConfigStore::setValue(Config &cfg, const ConfigField &f, int32_t v) {
  uint8_t *p = reinterpret_cast<uint8_t *>(&cfg) + f.offset;
  switch (f.size) {
    case 1: {
      uint8_t x = (uint8_t)v;
      memcpy(p, &x, 1);
      break;
    }
    case 2: {
      uint16_t x = (uint16_t)v;
      memcpy(p, &x, 2);
      break;
    }
    case 4: {
      uint32_t x = (uint32_t)v;
      memcpy(p, &x, 4);
      break;
    }
    default:
      break;
  }
}

const ConfigField *ConfigStore::find(const char *name) {
  for (uint8_t i = 0; i < FIELDS_COUNT; i++) {
    if (strcmp(FIELDS[i].name, name) == 0) {
      return &FIELDS[i];
    }
  }
  return nullptr;
}

Config ConfigStore::defaults() {
  Config cfg = {};
  for (uint8_t i = 0; i < FIELDS_COUNT; i++) {
    setValue(cfg, FIELDS[i], FIELDS[i].def);
  }
  return cfg;
}

uint16_t ConfigStore::sizeOfVersion(uint16_t ver) {
  uint16_t size = 0;
  for (uint8_t i = 0; i < FIELDS_COUNT; i++) {
    const ConfigField &f = FIELDS[i];
    uint16_t end = f.offset + f.size;
    if (f.ver <= ver && end > size) {
      size = end;
    }
  }
  return size;
}

uint8_t ConfigStore::validate(Config &cfg) {
  uint8_t fixed = 0;
  for (uint8_t i = 0; i < FIELDS_COUNT; i++) {
    const ConfigField &f = FIELDS[i];
    int32_t v = value(cfg, f);
    if (v < f.min || v > f.max) {
      LOG_W(TAG, "%s %ld out of %ld..%ld, default %ld", f.name, (long)v, (long)f.min, (long)f.max, (long)f.def);
      setValue(cfg, f, f.def);
      fixed++;
    }
  }
  return fixed;
}

void ConfigStore::migrate(Config &cfg, uint16_t fromVersion) {
  (void)cfg;
  switch (fromVersion) {
    // case 1: migrate_1_2(cfg); break;  -- only when a field changes meaning or place
    default:
      break;  // only new fields at the end: defaults already in place
  }
}

bool ConfigStore::save(const Config &cfg) {
  uint8_t buf[sizeof(Header) + sizeof(Config)];
  Header hdr = {CFG_VERSION, (uint16_t)sizeof(Config)};
  memcpy(buf, &hdr, sizeof(hdr));
  memcpy(buf + sizeof(hdr), &cfg, sizeof(cfg));

  if (_store.setBlob(NS, KEY, buf, sizeof(buf)) != BlobOpRc::Ok) {
    LOG_E(TAG, "save failed");
    return false;
  }
  return true;
}

void ConfigStore::notify(int32_t fieldIdx) {
  if (!_events) {
    return;
  }

  Event e = {EventType_t::ConfigChanged, millis(), fieldIdx};
  if (xQueueSend(_events, &e, pdMS_TO_TICKS(NOTIFY_WAIT_MS)) != pdTRUE) {
    // Saved, but app still runs with the old value until the next change or reboot.
    LOG_W(TAG, "notify(): queue full, app not told");
  }
}

#if BUILD_DEV
bool ConfigStore::writeVersion(uint16_t ver) {
  // An older version gets the payload size of that version, as the old firmware wrote it.
  uint16_t size = (ver >= 1 && ver < CFG_VERSION) ? sizeOfVersion(ver) : sizeof(Config);

  uint8_t buf[sizeof(Header) + sizeof(Config)];
  Header hdr = {ver, size};
  memcpy(buf, &hdr, sizeof(hdr));
  {
    Guard g(_lock);
    memcpy(buf + sizeof(hdr), &_cfg, size);
  }

  if (_store.setBlob(NS, KEY, buf, sizeof(Header) + size) != BlobOpRc::Ok) {
    return false;
  }
  LOG_I(TAG, "cfg_version %u written (payload %u bytes), reboot to load", ver, size);
  return true;
}

void ConfigStore::stress(uint16_t count) {
  const ConfigField *f = find("report_period_s");
  uint32_t failed = 0;

  for (uint16_t i = 0; i < count; i++) {
    int32_t v = (i % 2) ? 60 : 30;
    bool ok;
    {
      Guard g(_lock);
      Config next = _cfg;
      setValue(next, *f, v);
      ok = save(next);
      if (ok) {
        _cfg = next;
      }
    }

    if (!ok) {
      failed++;
    }
    LOG_I(TAG, "stress %u/%u: report_period_s %ld %s", i + 1, count, (long)v, ok ? "saved" : "FAILED");
    vTaskDelay(pdMS_TO_TICKS(STRESS_PAUSE_MS));
  }

  LOG_I(TAG, "stress done, %lu failed", failed);
  notify(f - FIELDS);
}
#endif

}  // namespace services
