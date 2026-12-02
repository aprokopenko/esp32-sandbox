#pragma once
#include <stdint.h>
#include <stddef.h>

// Radio frame format, see PROTOCOL.md. Pure logic: no Arduino, no FreeRTOS, so it can be tested on the PC
// and checked against bin/decode.py.
// All multi-byte fields are little-endian. Payloads are encoded field by field, never by memcpy of a struct:
// the struct layout (padding, byte order) is not the wire format.
//
//   ┌───────┬─────┬──────┬─────┬─────┬──────────────┬─────┐
//   │ MAGIC │ VER │ TYPE │ SRC │ SEQ │ PAYLOAD (N)  │ CRC │
//   └───────┴─────┴──────┴─────┴─────┴──────────────┴─────┘
//      1      1     1      2     2       0..N          2

namespace proto {

constexpr uint8_t MAGIC = 0x50;  // 'P'
constexpr uint8_t VERSION = 1;

constexpr size_t HEADER_SIZE = 7;  // MAGIC VER TYPE SRC SEQ
constexpr size_t CRC_SIZE = 2;

constexpr size_t REPORT_SIZE = 8;
constexpr size_t HEALTH_SIZE = 18;
constexpr size_t ALERT_SIZE = 5;
constexpr size_t MAX_PAYLOAD = HEALTH_SIZE;
constexpr size_t MAX_FRAME = HEADER_SIZE + MAX_PAYLOAD + CRC_SIZE;  // 27

enum class MsgType : uint8_t {
  Report = 0x01,
  Health = 0x02,
  Alert = 0x03,
};

enum class AlertCode : uint8_t {
  SensorLost = 0x01,   // arg: s since the last sensor frame
  SensorOk = 0x02,     // arg: s the sensor was lost
  PostFail = 0x03,     // arg: post_mask
  OtaRollback = 0x04,  // arg: fw_git of the image that was rolled back
};
constexpr uint8_t ALERT_CODE_MAX = 0x04;  // size of per-code tables: ALERT_CODE_MAX + 1

// REPORT flags
constexpr uint8_t REPORT_FLAG_SAMPLED = 1 << 2;  // phase 2: values sampled between sleeps

// HEALTH post_mask: self-test blocks (PROTOCOL.md, "Bit masks"). 0 = all OK.
constexpr uint16_t POST_POWER = 1 << 0;   // battery voltage out of range
constexpr uint16_t POST_NVS = 1 << 1;     // config not read, defaults in use
constexpr uint16_t POST_SENSOR = 1 << 2;  // no answer from the sensor
constexpr uint16_t POST_RADIO = 1 << 3;   // radio chip version is wrong

// HEALTH fault_mask: faults now. 0 = no faults.
constexpr uint16_t FAULT_SENSOR_LOST = 1 << 0;   // no sensor frames for sensor_lost_s
constexpr uint16_t FAULT_RADIO = 1 << 1;         // the last TX failed (timeout / driver error)
constexpr uint16_t FAULT_CFG_DEFAULTS = 1 << 2;  // config defaults in use
constexpr uint16_t FAULT_OTA_PENDING = 1 << 3;   // stage 8: new firmware not confirmed yet

struct ReportPayload {
  uint8_t flags;
  uint16_t distMinCm;
  uint16_t distMaxCm;
  uint8_t presencePct;  // 0..100
  uint16_t periodS;
};

struct HealthPayload {
  uint32_t fwGit;        // first 8 hex chars of the git hash
  uint32_t uptimeS;
  uint16_t bootCount;
  uint8_t resetReason;   // esp_reset_reason_t
  uint16_t postMask;
  uint16_t faultMask;
  uint16_t vbatMv;       // 0 = no battery
  uint8_t cfgVersion;
};

struct AlertPayload {
  AlertCode code;
  uint32_t arg;
};

// Write the payload into out (room for *_SIZE bytes). Return the bytes written.
size_t encode(const ReportPayload &p, uint8_t *out);
size_t encode(const HealthPayload &p, uint8_t *out);
size_t encode(const AlertPayload &p, uint8_t *out);

// Header + payload + CRC into out. Returns the frame size, 0 when it does not fit into outSize.
size_t buildFrame(MsgType type, uint16_t src, uint16_t seq, const uint8_t *payload, size_t payloadLen,
                  uint8_t *out, size_t outSize);

// CRC-16/CCITT-FALSE: poly 0x1021, init 0xFFFF, no reflection, no final XOR. "123456789" -> 0x29B1.
uint16_t crc16(const uint8_t *data, size_t len);

// MAGIC, VER and CRC are right. The node never receives: for tests (and a receiver written in C++).
bool checkFrame(const uint8_t *frame, size_t len);

}  // namespace proto
