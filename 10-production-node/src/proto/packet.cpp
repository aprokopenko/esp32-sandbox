#include "packet.h"

namespace proto {

namespace {
  // Little-endian writers. Return the next write position.
  uint8_t *put8(uint8_t *p, uint8_t v) {
    *p = v;
    return p + 1;
  }

  uint8_t *put16(uint8_t *p, uint16_t v) {
    p[0] = v & 0xFF;
    p[1] = v >> 8;
    return p + 2;
  }

  uint8_t *put32(uint8_t *p, uint32_t v) {
    for (uint8_t i = 0; i < 4; i++) {
      p[i] = (v >> (8 * i)) & 0xFF;
    }
    return p + 4;
  }
}  // namespace

size_t encode(const ReportPayload &p, uint8_t *out) {
  uint8_t *w = out;
  w = put8(w, p.flags);
  w = put16(w, p.distMinCm);
  w = put16(w, p.distMaxCm);
  w = put8(w, p.presencePct);
  w = put16(w, p.periodS);
  return w - out;  // REPORT_SIZE
}

size_t encode(const HealthPayload &p, uint8_t *out) {
  uint8_t *w = out;
  w = put32(w, p.fwGit);
  w = put32(w, p.uptimeS);
  w = put16(w, p.bootCount);
  w = put8(w, p.resetReason);
  w = put16(w, p.postMask);
  w = put16(w, p.faultMask);
  w = put16(w, p.vbatMv);
  w = put8(w, p.cfgVersion);
  return w - out;  // HEALTH_SIZE
}

size_t encode(const AlertPayload &p, uint8_t *out) {
  uint8_t *w = out;
  w = put8(w, static_cast<uint8_t>(p.code));
  w = put32(w, p.arg);
  return w - out;  // ALERT_SIZE
}

size_t buildFrame(MsgType type, uint16_t src, uint16_t seq, const uint8_t *payload, size_t payloadLen,
                  uint8_t *out, size_t outSize) {
  size_t size = HEADER_SIZE + payloadLen + CRC_SIZE;
  if (size > outSize || payloadLen > MAX_PAYLOAD) {
    return 0;
  }

  uint8_t *w = out;
  w = put8(w, MAGIC);
  w = put8(w, VERSION);
  w = put8(w, static_cast<uint8_t>(type));
  w = put16(w, src);
  w = put16(w, seq);
  for (size_t i = 0; i < payloadLen; i++) {
    *w++ = payload[i];
  }
  put16(w, crc16(out, HEADER_SIZE + payloadLen));
  return size;
}

uint16_t crc16(const uint8_t *data, size_t len) {
  uint16_t crc = 0xFFFF;
  for (size_t i = 0; i < len; i++) {
    crc ^= (uint16_t)data[i] << 8;
    for (uint8_t bit = 0; bit < 8; bit++) {
      crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
  }
  return crc;
}

bool checkFrame(const uint8_t *frame, size_t len) {
  if (len < HEADER_SIZE + CRC_SIZE || frame[0] != MAGIC || frame[1] != VERSION) {
    return false;
  }
  size_t body = len - CRC_SIZE;
  uint16_t got = frame[body] | (frame[body + 1] << 8);
  return got == crc16(frame, body);
}

}  // namespace proto
