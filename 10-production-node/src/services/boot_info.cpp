#include "boot_info.h"
#include <esp_mac.h>
#include <esp_timer.h>
#include "config.h"  // OTA_VERIFY_MS
#include "core/log.h"
#include "version.h"

namespace services {

namespace {
  constexpr const char *TAG = "boot";
}  // namespace

BootInfo::BootInfo(drivers::BlobStore &store, Ota &ota) : _store(store), _ota(ota) {}

void BootInfo::begin() {
  _resetReason = esp_reset_reason();
  countBoot();
  loadDevId();
  OtaBootState ota = _ota.checkBoot();

  if (isCrash(_resetReason)) {
    LOG_W(TAG, "reset %s (%d), boot %u, dev 0x%04X", reasonName(_resetReason), (int)_resetReason,
          _bootCount, _devId);
  } else {
    LOG_I(TAG, "reset %s, boot %u, dev 0x%04X", reasonName(_resetReason), _bootCount, _devId);
  }

  // A second line: the first one is near Log::TEXT_LEN already.
  switch (ota) {
    case OtaBootState::Normal:
    case OtaBootState::Confirmed:  // not at boot: only confirm() sets it
      break;
    case OtaBootState::Verifying:
      LOG_W(TAG, "new image: confirm or rollback in %lu s", (unsigned long)(OTA_VERIFY_MS / 1000));
      break;
    case OtaBootState::RolledBack:
      LOG_E(TAG, "update rolled back: image %08lx failed", (unsigned long)_ota.failedGit());
      break;
  }
}

void BootInfo::countBoot() {
  uint16_t stored = 0;
  size_t len = sizeof(stored);
  drivers::BlobOpRc rc = _store.getBlob(NS_BOOT, KEY_COUNT, &stored, len);

  if (rc == drivers::BlobOpRc::Ok && len == sizeof(stored)) {
    _bootCount = stored;
  } else if (rc != drivers::BlobOpRc::NotFound) {
    LOG_W(TAG, "boot count not read (rc %u): from 0", (unsigned)rc);
  }

  _bootCount++;  // u16: wraps after 65535 boots, ok for a counter
  if (_store.setBlob(NS_BOOT, KEY_COUNT, &_bootCount, sizeof(_bootCount)) != drivers::BlobOpRc::Ok) {
    LOG_W(TAG, "boot count not saved");
  }
}

void BootInfo::loadDevId() {
  uint16_t stored = 0;
  size_t len = sizeof(stored);
  drivers::BlobOpRc rc = _store.getBlob(NS_IDENT, KEY_DEV_ID, &stored, len);

  if (rc == drivers::BlobOpRc::Ok && len == sizeof(stored)) {
    _devId = stored;
    return;
  }
  if (rc != drivers::BlobOpRc::NotFound) {
    LOG_W(TAG, "dev id not read (rc %u): from the MAC", (unsigned)rc);
  }

  uint8_t mac[6] = {};
  esp_efuse_mac_get_default(mac);
  _devId = (uint16_t)(mac[4] << 8 | mac[5]);

  if (_store.setBlob(NS_IDENT, KEY_DEV_ID, &_devId, sizeof(_devId)) != drivers::BlobOpRc::Ok) {
    LOG_W(TAG, "dev id not saved");
  } else {
    LOG_I(TAG, "dev id 0x%04X from the MAC, saved", _devId);
  }
}

const char *BootInfo::reasonName(esp_reset_reason_t reason) {
  switch (reason) {
    case ESP_RST_POWERON: return "poweron";
    case ESP_RST_EXT: return "ext";
    case ESP_RST_SW: return "sw";
    case ESP_RST_PANIC: return "panic";
    case ESP_RST_INT_WDT: return "int_wdt";
    case ESP_RST_TASK_WDT: return "task_wdt";
    case ESP_RST_WDT: return "wdt";
    case ESP_RST_DEEPSLEEP: return "deepsleep";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_SDIO: return "sdio";
    default: return "unknown";
  }
}

bool BootInfo::isCrash(esp_reset_reason_t reason) {
  switch (reason) {
    case ESP_RST_PANIC:
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:
    case ESP_RST_BROWNOUT:
      return true;
    default:
      return false;
  }
}

uint32_t BootInfo::fwGit() {
  uint32_t v = 0;
  const char *s = GIT_HASH;
  for (uint8_t i = 0; i < 8 && s[i]; i++) {
    char c = s[i];
    uint8_t d;
    if (c >= '0' && c <= '9') {
      d = c - '0';
    } else if (c >= 'a' && c <= 'f') {
      d = c - 'a' + 10;
    } else if (c >= 'A' && c <= 'F') {
      d = c - 'A' + 10;
    } else {
      return 0;  // "unknown" or another text: not a hash
    }
    v = (v << 4) | d;
  }
  return v;
}

uint32_t BootInfo::uptimeS() {
  return (uint32_t)(esp_timer_get_time() / 1000000ULL);
}

}  // namespace services
