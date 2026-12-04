#include "ota_package.h"
#include <string.h>

namespace proto {

namespace {

  uint32_t getU32le(const uint8_t *p) {
    uint32_t v = 0;

    for (uint8_t i = 0; i < 4; i++) {
      v |= ((uint32_t) p[i]) << (8 * i);
    }

    return v;
  }

} //namespace

// The version is checked before the other fields: another version can have another layout.
// buf[7] (reserved) is not checked: a later HDR_VER 1 writer may use it.
OtaHdrRc decodeOtaHeader(const uint8_t *buf, OtaHeader &out) {
  if (memcmp(buf, OTA_MAGIC, sizeof(OTA_MAGIC)) != 0) {
    return OtaHdrRc::BadMagic;
  }

  out.hdrVersion = buf[6];
  if (out.hdrVersion != OTA_HDR_VERSION) {
    return OtaHdrRc::BadVersion;
  }

  size_t pos = 8;
  memcpy(out.hwId, buf + pos, OTA_HW_ID_LEN);
  out.hwId[OTA_HW_ID_LEN] = '\0';
  pos += OTA_HW_ID_LEN;

  memcpy(out.fwVer, buf + pos, OTA_FW_VER_LEN);
  out.fwVer[OTA_FW_VER_LEN] = '\0';
  pos += OTA_FW_VER_LEN;

  out.git = getU32le(buf + pos);
  pos += 4;

  out.size = getU32le(buf + pos);
  pos += 4;

  memcpy(out.sha256, buf + pos, OTA_SHA_LEN);

  return OtaHdrRc::Ok;
}

}  // namespace proto
