#pragma once
#include <stdint.h>
#include <stddef.h>

// firmware.ota = header + firmware.bin. bin/make_ota.py makes it: keep both in sync.
// Pure logic, as packet.h: no Arduino, no ESP-IDF. Little-endian, decoded field by field.
//
//  off  size  field
//   0    6    MAGIC    "PRSOTA"
//   6    1    HDR_VER  1
//   7    1    reserved
//   8   16    HW_ID    zero padded, no '\0' when full
//  24   16    FW_VER   zero padded, no '\0' when full
//  40    4    GIT      first 8 hex chars of the git hash, u32 LE
//  44    4    SIZE     image size, u32 LE
//  48   32    SHA256   of the image
//  80    …    IMAGE

namespace proto {

constexpr uint8_t OTA_MAGIC[6] = {'P', 'R', 'S', 'O', 'T', 'A'};
constexpr uint8_t OTA_HDR_VERSION = 1;
constexpr size_t OTA_HW_ID_LEN = 16;
constexpr size_t OTA_FW_VER_LEN = 16;
constexpr size_t OTA_SHA_LEN = 32;
constexpr size_t OTA_HEADER_SIZE = 80;

struct OtaHeader {
  uint8_t hdrVersion;
  char hwId[OTA_HW_ID_LEN + 1];    // + '\0': the field can be full
  char fwVer[OTA_FW_VER_LEN + 1];
  uint32_t git;
  uint32_t size;
  uint8_t sha256[OTA_SHA_LEN];
};

enum class OtaHdrRc : uint8_t {
  Ok,
  BadMagic,    // not a firmware.ota (a bare .bin, another file)
  BadVersion,  // a header format this firmware does not know
};

// buf: OTA_HEADER_SIZE bytes. Checks only the format (MAGIC, HDR_VER).
// What must fit this device (HW_ID, SIZE vs the slot) is checked by the caller.
OtaHdrRc decodeOtaHeader(const uint8_t *buf, OtaHeader &out);

}  // namespace proto
