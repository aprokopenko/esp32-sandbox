#pragma once
#include <stdint.h>
#include <stddef.h>
#include <esp_ota_ops.h>
#include <mbedtls/sha256.h>
#include "drivers/storage/blob_store.h"
#include "proto/ota_package.h"

namespace services {

// Result of one update call. The transport logs it and shows it on the page.
enum class OtaRc : uint8_t {
  Ok,
  Busy,          // begin(): an update is running already
  NotStarted,    // write() / end() without begin()
  BadMagic,      // not a firmware.ota
  BadVersion,    // unknown HDR_VER
  WrongHw,       // HW_ID is for another board
  TooBig,        // SIZE > the free slot
  TooLong,       // more bytes than header + SIZE
  Truncated,     // end(): fewer bytes than header + SIZE
  ShaMismatch,   // the image is broken: the boot slot is not changed
  FlashError,    // an esp_ota_* call failed (the log has the esp_err_t)
  StoreError,    // ota_pending not saved: the boot slot is not changed
};

// What this boot is, for the update. From checkBoot().
enum class OtaBootState : uint8_t {
  Normal,      // no update in progress
  Verifying,   // a new image, PENDING_VERIFY: confirm() in time, or rollback()
  RolledBack,  // the old image after a failed update: failedGit() has the hash
};

// Firmware update. Takes a byte stream (firmware.ota) and does not know where it comes from.
// Update side: begin() / write() ... / end(), all from one task (the transport).
//   - The first OTA_HEADER_SIZE bytes are the header: checked before the flash is touched.
//   - Then esp_ota_begin() on the free slot; every image byte goes to esp_ota_write() and SHA-256.
//   - end(): size and SHA-256 match, esp_ota_end() OK -> save ota_pending -> esp_ota_set_boot_partition()
//     (a failed switch clears the record again).
//     The caller reboots (app on OtaDone).
//   - Any fail: esp_ota_abort(), the running image and the boot slot stay as they were.
// Boot side: checkBoot() from BootInfo::begin(), confirm() / rollback() from app.
//
// "Verifying" comes from the slot state alone (PENDING_VERIFY). NVS is needed only for a rollback:
// the invalid slot stays invalid until the next update, so without a record every boot would
// report it again, and the slot does not hold our git hash (esp_app_desc_t has the core version).
// NVS `boot/ota_pending` = git of the new image (u32). Written by the old image before the switch,
// so an image that crashes before checkBoot() is caught too, and a power loss does not lose it.
// Cleared by confirm() or by checkBoot(). Only this class reads and writes it.
class Ota {
public:
  explicit Ota(drivers::BlobStore &store);

  // ---- update side (transport task) ----

  // New stream. Nothing is written yet.
  OtaRc begin();
  // Any chunk size. After a non-Ok the update is aborted: next calls return NotStarted.
  OtaRc write(const uint8_t *data, size_t len);
  // All bytes are in: check, finish, switch the boot slot.
  OtaRc end();
  // Transport lost (client gone, AP timeout). Safe to call in any state.
  void abort();

  bool active() const { return _active; }
  // Image bytes written so far / expected (0 until the header is in). For progress logs.
  uint32_t written() const { return _written; }
  uint32_t imageSize() const { return _hdrLen == proto::OTA_HEADER_SIZE ? _hdr.size : 0; }
  // Valid after the header is in (for the log on OtaDone: version and git of the new image).
  const proto::OtaHeader &header() const { return _hdr; }

  static const char *rcName(OtaRc rc);

  // ---- boot side ----

  // From BootInfo::begin() (it logs the result). Once per boot.
  //   running slot PENDING_VERIFY                          -> Verifying (the record is not needed)
  //   record + esp_ota_get_last_invalid_partition() != null -> RolledBack, failedGit = record, clear
  //   record, no invalid slot                              -> Normal, clear (a lost clear, or a USB
  //                                                           flash: boot_app0.bin wipes otadata)
  //   no record                                            -> Normal
  // Logs only store errors.
  OtaBootState checkBoot();
  // The state at boot: confirm() does not change it (app knows it confirmed).
  OtaBootState bootState() const { return _bootState; }
  uint32_t failedGit() const { return _failedGit; }
  static const char *bootStateName(OtaBootState state);

  // From app when the new image works: esp_ota_mark_app_valid_cancel_rollback(), clear ota_pending.
  // Not Verifying: does nothing, true.
  bool confirm();
  // From app on the verify deadline. Does not return: marks this image invalid and reboots.
  [[noreturn]] void rollback();

private:
  static constexpr const char *NS = "boot";
  static constexpr const char *KEY_PENDING = "ota_pending";
  // Progress log step (INFO).
  static constexpr uint32_t LOG_STEP = 128 * 1024;

  drivers::BlobStore &_store;

  // update state: transport task only
  bool _active = false;
  uint8_t _hdrBuf[proto::OTA_HEADER_SIZE] = {};
  size_t _hdrLen = 0;
  proto::OtaHeader _hdr = {};
  const esp_partition_t *_part = nullptr;
  esp_ota_handle_t _handle = 0;
  bool _flashOpen = false;  // esp_ota_begin() done: end() or abort() must follow
  mbedtls_sha256_context _sha;
  uint32_t _written = 0;
  uint32_t _nextLog = 0;

  // boot state: written in checkBoot() (setup), then read-only
  OtaBootState _bootState = OtaBootState::Normal;
  uint32_t _failedGit = 0;

  // Header bytes from data into _hdrBuf. Returns how many bytes of data it took.
  size_t takeHeader(const uint8_t *data, size_t len);
  // Header complete: decode, HW_ID, SIZE vs slot, esp_ota_begin(), SHA start.
  OtaRc startImage();
  OtaRc writeImage(const uint8_t *data, size_t len);
  // Free the flash handle and SHA, back to "not active". No log: abort() and fail() log their own way.
  void release();
  // release() + ERROR with the reason. Returns rc.
  OtaRc fail(OtaRc rc);
};

}  // namespace services
