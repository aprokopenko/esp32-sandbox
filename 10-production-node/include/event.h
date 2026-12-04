#pragma once
#include <stdint.h>

// One queue for all events to app.

enum class EventType_t {
  SensorFrame,  // val = present << 16 | dist_cm
  SensorCalib,  // val = CalibState << 8 | progress
  ReportTimer,  // val = 0
  CheckTimer,   // val = 0
  Cmd,          // val = CmdId << 16 | arg
  ConfigChanged,  // val = index in ConfigStore::FIELDS, or ConfigStore::CFG_ALL after reset
  TxDone,       // val = proto::MsgType << 16 | seq
  TxFailed,     // val = proto::MsgType << 16 | services::LinkTxRc
  OtaApStart,   // val = IPv4 address (uint32_t(IPAddress)): too big for a Cmd arg
  OtaDone,      // val = git of the new image; the boot slot is switched, app reboots
  OtaVerifyTimer,  // val = 0
};

// Commands from the console. app executes them and answers with Log::out().
enum class CmdId : uint8_t {
  SensorCalib,  // arg: not used (scan time is an app setting)
  SensorRaw,    // arg: CMD_ARG_QUERY = show, 0 = off, 1 = on
  SelfTest,     // arg: not used. selfTest.quickCheck() + HEALTH (+ ALERT POST_FAIL)
  PostFail,     // dev, arg: bit 0..3. selfTest.forceFail(bit), then as SelfTest
};

constexpr uint16_t CMD_ARG_QUERY = 0xFFFF;

struct Event {
  EventType_t type;
  uint32_t t_ms;  // monotonic time
  int32_t val;
};
