#pragma once
#include "blob_store.h"

namespace drivers {

// BlobStore on ESP-IDF NVS (partition "nvs").
// Each call opens the namespace, does one operation (set + commit) and closes it: no handle stays open.
// NVS gives the atomic write and the thread safety that BlobStore asks for.
class NvsStore : public BlobStore {
public:
  // nvs_flash_init(). NO_FREE_PAGES / NEW_VERSION_FOUND → erase the partition and init again (WARN).
  // The Arduino core may have called init already, that is ok. Call in setup() before any user.
  bool begin();

  BlobOpRc getBlob(const char *ns, const char *key, void *buf, size_t &len) override;
  BlobOpRc setBlob(const char *ns, const char *key, const void *buf, size_t len) override;
  BlobOpRc erase(const char *ns, const char *key) override;

private:
  bool _ready = false;  // false: every call returns Error
};

}  // namespace drivers
