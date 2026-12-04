#include "ota.h"
#include <string.h>
#include <algorithm>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "core/log.h"
#include "config.h"
#include "boot_info.h"  // BootInfo::fwGit()

namespace services {

using proto::OtaHdrRc;

namespace {
  constexpr const char *TAG = "ota";
  // Before a reboot from here: the log task prints the last lines.
  constexpr uint32_t LOG_FLUSH_MS = 100;
}  // namespace

Ota::Ota(drivers::BlobStore &store) : _store(store) {}

// ---------------- update side ----------------

OtaRc Ota::begin() {
  if (_active) {
    return OtaRc::Busy;
  }

  // No flash and no SHA yet: they start in startImage(), after the header is checked.
  _hdr = {};
  _hdrLen = 0;
  _written = 0;
  _nextLog = LOG_STEP;
  _part = nullptr;
  _flashOpen = false;

  _active = true;

  return OtaRc::Ok;
}

OtaRc Ota::write(const uint8_t *data, size_t len) {
  if (!_active) {
    return OtaRc::NotStarted;
  }

  // A chunk can hold the end of the header and the start of the image: both in one call.
  if (_hdrLen < proto::OTA_HEADER_SIZE) {
    size_t n = takeHeader(data, len);

    if (_hdrLen == proto::OTA_HEADER_SIZE) {
      OtaRc rc = startImage();
      data += n;
      len -= n;

      if (len > 0 && rc == OtaRc::Ok) {
        rc = writeImage(data, len);
      }

      return rc;
    }
  }

  if (!_flashOpen) {
    return OtaRc::Ok;  // the header is not complete yet
  }

  return writeImage(data, len);
}

OtaRc Ota::end() {
  if (!_active) {
    return OtaRc::NotStarted;
  }
  if (!_flashOpen || _written < _hdr.size) {
    return fail(OtaRc::Truncated);
  }

  uint8_t sha[proto::OTA_SHA_LEN];
  mbedtls_sha256_finish(&_sha, sha);
  if (memcmp(sha, _hdr.sha256, sizeof(sha)) != 0) {
    return fail(OtaRc::ShaMismatch);
  }
  mbedtls_sha256_free(&_sha);

  // esp_ota_end() frees the handle also when it fails: no esp_ota_abort() after it.
  _flashOpen = false;
  esp_err_t err = esp_ota_end(_handle);
  if (err != ESP_OK) {
    LOG_E(TAG, "image check failed: %s", esp_err_to_name(err));
    return fail(OtaRc::FlashError);
  }

  // The record goes before the switch: a lost record must not hide a rollback.
  if (_store.setBlob(NS, KEY_PENDING, &_hdr.git, sizeof(_hdr.git)) != drivers::BlobOpRc::Ok) {
    return fail(OtaRc::StoreError);
  }

  err = esp_ota_set_boot_partition(_part);
  if (err != ESP_OK) {
    LOG_E(TAG, "boot slot not switched: %s", esp_err_to_name(err));
    _store.erase(NS, KEY_PENDING);
    return fail(OtaRc::FlashError);
  }

  LOG_I(TAG, "update ok: %s git %08lx, %lu bytes", _hdr.fwVer, (unsigned long)_hdr.git,
        (unsigned long)_hdr.size);
  _active = false;

  return OtaRc::Ok;
}

void Ota::abort() {
  if (!_active) {
    return;
  }

  LOG_W(TAG, "update aborted at %lu / %lu bytes", (unsigned long)_written, (unsigned long)_hdr.size);
  release();
}

const char *Ota::rcName(OtaRc rc) {
  switch (rc) {
    case OtaRc::Ok: return "ok";
    case OtaRc::Busy: return "busy";
    case OtaRc::NotStarted: return "not started";
    case OtaRc::BadMagic: return "not a firmware.ota file";
    case OtaRc::BadVersion: return "unknown package version";
    case OtaRc::WrongHw: return "firmware for another board";
    case OtaRc::TooBig: return "image too big";
    case OtaRc::TooLong: return "more bytes than the header says";
    case OtaRc::Truncated: return "file not complete";
    case OtaRc::ShaMismatch: return "sha256 mismatch";
    case OtaRc::FlashError: return "flash error";
    case OtaRc::StoreError: return "nvs error";
  }
  return "?";
}

size_t Ota::takeHeader(const uint8_t *data, size_t len) {
  size_t n = std::min(len, proto::OTA_HEADER_SIZE - _hdrLen);
  memcpy(_hdrBuf + _hdrLen, data, n);
  _hdrLen += n;

  return n;
}

// Every check before the flash is touched.
OtaRc Ota::startImage() {
  switch (proto::decodeOtaHeader(_hdrBuf, _hdr)) {
    case OtaHdrRc::Ok:
      break;
    case OtaHdrRc::BadMagic:
      return fail(OtaRc::BadMagic);
    case OtaHdrRc::BadVersion:
    default:
      return fail(OtaRc::BadVersion);
  }

  if (strcmp(_hdr.hwId, OTA_HW_ID) != 0) {
    LOG_E(TAG, "image for %s, this board is %s", _hdr.hwId, OTA_HW_ID);
    return fail(OtaRc::WrongHw);
  }

  _part = esp_ota_get_next_update_partition(nullptr);
  if (!_part) {
    LOG_E(TAG, "no free app slot: wrong partition table");
    return fail(OtaRc::FlashError);
  }
  if (_hdr.size == 0 || _hdr.size > _part->size) {
    return fail(OtaRc::TooBig);
  }

  LOG_I(TAG, "image %s git %08lx, %lu bytes -> %s", _hdr.fwVer, (unsigned long)_hdr.git,
        (unsigned long)_hdr.size, _part->label);

  // Sequential: erases sector by sector while writing, not ~1 MB at once (seconds of blocking).
  esp_err_t err = esp_ota_begin(_part, OTA_WITH_SEQUENTIAL_WRITES, &_handle);
  if (err != ESP_OK) {
    LOG_E(TAG, "esp_ota_begin: %s", esp_err_to_name(err));
    return fail(OtaRc::FlashError);
  }

  _flashOpen = true;

  mbedtls_sha256_init(&_sha);
  mbedtls_sha256_starts(&_sha, 0);  // 0 = SHA-256

  return OtaRc::Ok;
}

OtaRc Ota::writeImage(const uint8_t *data, size_t len) {
  // Before the write: no extra bytes in the slot.
  if (_written + len > _hdr.size) {
    return fail(OtaRc::TooLong);
  }

  // The first call checks the image magic byte (0xE9): a non-ESP image fails here.
  esp_err_t err = esp_ota_write(_handle, data, len);
  if (err != ESP_OK) {
    LOG_E(TAG, "esp_ota_write: %s", esp_err_to_name(err));
    return fail(OtaRc::FlashError);
  }

  mbedtls_sha256_update(&_sha, data, len);

  _written += len;
  if (_written >= _nextLog) {
    LOG_I(TAG, "written %lu / %lu KB", (unsigned long)(_written / 1024), (unsigned long)(_hdr.size / 1024));
    _nextLog += LOG_STEP;
  }

  return OtaRc::Ok;
}

void Ota::release() {
  // The flash and the SHA are open together (startImage()).
  if (_flashOpen) {
    esp_ota_abort(_handle);
    mbedtls_sha256_free(&_sha);
    _flashOpen = false;
  }

  _active = false;
}

// The running image and the boot slot stay as they were: the half-written slot is never booted.
OtaRc Ota::fail(OtaRc rc) {
  release();
  LOG_E(TAG, "update failed: %s", rcName(rc));

  return rc;
}

// ---------------- boot side ----------------

OtaBootState Ota::checkBoot() {
  const esp_partition_t *run = esp_ota_get_running_partition();
  esp_ota_img_states_t st;
  // A USB-flashed image: the call fails or the state is UNDEFINED / VALID.
  if (esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
    _bootState = OtaBootState::Verifying;
    return _bootState;
  }

  uint32_t git = 0;
  size_t len = sizeof(git);
  drivers::BlobOpRc rc = _store.getBlob(NS, KEY_PENDING, &git, len);
  if (rc == drivers::BlobOpRc::NotFound) {
    _bootState = OtaBootState::Normal;
    return _bootState;
  }

  if (rc != drivers::BlobOpRc::Ok || len != sizeof(git)) {
    LOG_W(TAG, "ota_pending not read (rc %u), cleared", (unsigned)rc);
    _bootState = OtaBootState::Normal;
  } else if (esp_ota_get_last_invalid_partition() != nullptr) {
    _bootState = OtaBootState::RolledBack;
    _failedGit = git;
  } else {
    _bootState = OtaBootState::Normal;  // a lost clear after confirm(), or a USB flash
  }

  if (_store.erase(NS, KEY_PENDING) != drivers::BlobOpRc::Ok) {
    LOG_W(TAG, "ota_pending not cleared: the next boot sees it again");
  }

  return _bootState;
}

const char *Ota::bootStateName(OtaBootState state) {
  switch (state) {
    case OtaBootState::Normal: return "normal";
    case OtaBootState::Verifying: return "verifying";
    case OtaBootState::Confirmed: return "confirmed";
    case OtaBootState::RolledBack: return "rolled back";
  }
  return "?";
}

bool Ota::confirm() {
  if (_bootState != OtaBootState::Verifying) {
    return true;  // a USB image or confirmed already: nothing to do
  }

  esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
  if (err != ESP_OK) {
    LOG_E(TAG, "mark valid: %s", esp_err_to_name(err));
    return false;
  }

  // A failed clear is ok: checkBoot() clears it next boot (no invalid slot).
  if (_store.erase(NS, KEY_PENDING) != drivers::BlobOpRc::Ok) {
    LOG_W(TAG, "ota_pending not cleared");
  }

  _bootState = OtaBootState::Confirmed;
  LOG_I(TAG, "new image confirmed");
  return true;
}

void Ota::rollback() {
  LOG_E(TAG, "new image not confirmed: rollback, reboot");
  vTaskDelay(pdMS_TO_TICKS(LOG_FLUSH_MS));

  // Does not return when the other slot is valid.
  esp_err_t err = esp_ota_mark_app_invalid_rollback_and_reboot();

  LOG_E(TAG, "no image to go back to (%s), reboot", esp_err_to_name(err));
  vTaskDelay(pdMS_TO_TICKS(LOG_FLUSH_MS));
  esp_restart();
}

}  // namespace services
