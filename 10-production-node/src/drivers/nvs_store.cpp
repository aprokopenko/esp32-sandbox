#include "nvs_store.h"
#include <nvs.h>
#include <nvs_flash.h>
#include "core/log.h"

namespace drivers {

namespace {
  constexpr const char *TAG = "nvs";

  // Closes the handle at the end of the scope, on every return path.
  class Handle {
  public:
    Handle(const char *ns, nvs_open_mode_t mode) { _err = nvs_open(ns, mode, &_h); }
    ~Handle() {
      if (_err == ESP_OK) {
        nvs_close(_h);
      }
    }
    esp_err_t err() const { return _err; }
    nvs_handle_t get() const { return _h; }

  private:
    nvs_handle_t _h = 0;
    esp_err_t _err;
  };

  BlobOpRc fail(const char *op, const char *ns, const char *key, esp_err_t err) {
    LOG_E(TAG, "%s %s/%s: %s", op, ns, key, esp_err_to_name(err));
    return BlobOpRc::Error;
  }
}  // namespace

bool NvsStore::begin() {
  esp_err_t err = nvs_flash_init();
  if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    // The partition is full of old pages or has another format: nothing to keep.
    LOG_W(TAG, "begin(): %s, erase the partition", esp_err_to_name(err));
    err = nvs_flash_erase();
    if (err == ESP_OK) {
      err = nvs_flash_init();
    }
  }

  if (err != ESP_OK) {
    LOG_E(TAG, "begin(): %s", esp_err_to_name(err));
    return false;
  }

  _ready = true;
  return true;
}

BlobOpRc NvsStore::getBlob(const char *ns, const char *key, void *buf, size_t &len) {
  if (!_ready) {
    return BlobOpRc::Error;
  }

  Handle h(ns, NVS_READONLY);
  if (h.err() == ESP_ERR_NVS_NOT_FOUND) {
    return BlobOpRc::NotFound;  // the namespace is created on the first write
  }
  if (h.err() != ESP_OK) {
    return fail("open", ns, key, h.err());
  }

  // Size first: a too small buffer gives an error, but the API does not promise to return the size with it.
  size_t stored = 0;
  esp_err_t err = nvs_get_blob(h.get(), key, nullptr, &stored);
  if (err == ESP_ERR_NVS_NOT_FOUND) {
    return BlobOpRc::NotFound;
  }
  if (err != ESP_OK) {
    return fail("size", ns, key, err);
  }
  if (stored > len) {
    len = stored;
    return BlobOpRc::TooBig;
  }

  err = nvs_get_blob(h.get(), key, buf, &stored);
  if (err != ESP_OK) {
    return fail("get", ns, key, err);
  }

  len = stored;
  return BlobOpRc::Ok;
}

BlobOpRc NvsStore::setBlob(const char *ns, const char *key, const void *buf, size_t len) {
  if (!_ready) {
    return BlobOpRc::Error;
  }

  Handle h(ns, NVS_READWRITE);
  if (h.err() != ESP_OK) {
    return fail("open", ns, key, h.err());
  }

  // NVS writes the new entry first and erases the old one after: a power cut leaves one of them.
  esp_err_t err = nvs_set_blob(h.get(), key, buf, len);
  if (err != ESP_OK) {
    return fail("set", ns, key, err);
  }

  err = nvs_commit(h.get());
  if (err != ESP_OK) {
    return fail("commit", ns, key, err);
  }

  return BlobOpRc::Ok;
}

BlobOpRc NvsStore::erase(const char *ns, const char *key) {
  if (!_ready) {
    return BlobOpRc::Error;
  }

  Handle h(ns, NVS_READWRITE);
  if (h.err() != ESP_OK) {
    return fail("open", ns, key, h.err());
  }

  esp_err_t err = nvs_erase_key(h.get(), key);
  if (err == ESP_ERR_NVS_NOT_FOUND) {
    return BlobOpRc::Ok;  // already gone
  }
  if (err != ESP_OK) {
    return fail("erase", ns, key, err);
  }

  err = nvs_commit(h.get());
  if (err != ESP_OK) {
    return fail("commit", ns, key, err);
  }

  return BlobOpRc::Ok;
}

}  // namespace drivers
