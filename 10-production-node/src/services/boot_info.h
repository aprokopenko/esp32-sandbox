#pragma once
#include <stdint.h>
#include <esp_system.h>  // esp_reset_reason_t
#include "drivers/storage/blob_store.h"

namespace services {

// Facts about this boot and this device: reset reason, boot counter, device id, firmware hash.
// Read once in begin(), then read-only: safe to read from any task.
// Its NVS keys are not touched by `config reset`.
class BootInfo {
public:
  explicit BootInfo(drivers::BlobStore &store);

  // In setup() right after nvs.begin(), before Link (it needs devId()).
  // A failed save of the counter: WARN, the counter in RAM still counts this boot.
  // dev_id: from NVS; not there -> 2 low bytes of the MAC, saved. So the id stays the same
  // also when the board is changed and the NVS is copied, and it can be set by hand.
  // WARN in the log when the reset reason is a crash.
  void begin();

  esp_reset_reason_t resetReason() const { return _resetReason; }
  uint16_t bootCount() const { return _bootCount; }
  uint16_t devId() const { return _devId; }

  // "poweron", "panic", "task_wdt", ... For the log and `version`.
  static const char *reasonName(esp_reset_reason_t reason);
  // Panic, interrupt / task / other WDT, brownout.
  static bool isCrash(esp_reset_reason_t reason);

  // GIT_HASH (up to 8 hex chars) as a number, for HEALTH fw_git. Not hex -> 0.
  static uint32_t fwGit();
  // From esp_timer (64 bit), no wrap as with millis().
  static uint32_t uptimeS();

private:
  static constexpr const char *NS_BOOT = "boot";
  static constexpr const char *KEY_COUNT = "boot_count";
  static constexpr const char *NS_IDENT = "ident";
  static constexpr const char *KEY_DEV_ID = "dev_id";

  drivers::BlobStore &_store;
  esp_reset_reason_t _resetReason = ESP_RST_UNKNOWN;
  uint16_t _bootCount = 0;
  uint16_t _devId = 0;

  void countBoot();
  void loadDevId();
};

}  // namespace services
