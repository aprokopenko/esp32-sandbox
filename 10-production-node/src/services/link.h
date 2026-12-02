#pragma once
#include <stdint.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include "version.h"  // BUILD_DEV
#include "event.h"
#include "drivers/radio/radio.h"
#include "drivers/storage/blob_store.h"
#include "proto/packet.h"

namespace services {

// What happened to one frame. Goes to app in TxFailed (TxDone = Ok).
enum class LinkTxRc : uint8_t {
  Ok,
  ChannelBusy,  // CAD busy CAD_TRIES times: skipped
  Timeout,      // no "TX done" in time: radio init again
  RadioError,   // the driver failed (or no radio after POST)
};

// One message in txq. The payload is encoded already, SRC / SEQ / CRC are added by the link task.
struct TxMsg {
  proto::MsgType type;
  uint8_t len;
  uint8_t payload[proto::MAX_PAYLOAD];
};

// The radio link (PROTOCOL.md, sections 1, 5, 7). Owns the radio and SEQ.
// Own task: waits on txq. For each message: SEQ+1 -> frame -> CAD (+ back-off) -> TX ->
// wait for DIO0 (2 x time on air) -> sleep(). Result to app as TxDone / TxFailed.
// ALERT goes 3 times with the same SEQ, with a random pause 1..3 s. The task waits in the pauses
// (up to ~6 s): frames that come meanwhile wait in the queue. ALERTs are rare, so this is OK.
//
// SEQ goes on after a reboot. It is reserved in blocks of SEQ_BLOCK: NVS keeps the first SEQ that is
// not reserved yet ("link"/"seq"). At start: SEQ = stored value, save stored + SEQ_BLOCK. When SEQ reaches
// the end of the block: save the next block. So one NVS write per SEQ_BLOCK frames + one per boot.
// After a reboot SEQ jumps forward (up to SEQ_BLOCK): the receiver sees a gap + a new HEALTH = reboot.
// A failed save: WARN, sending goes on (the next boot may repeat some SEQ values).
//
// Order in setup(): nvs.begin() -> radio.begin() (RADIO_INIT_TRIES; a failed radio is ok) ->
// Link link(radio, nvs, src) -> setEvents() -> begin().
class Link {
public:
  // src: device id, from the caller (main now, BootInfo later). Link does not know where it comes from.
  Link(drivers::Radio &radio, drivers::BlobStore &store, uint16_t src);

  // TxDone / TxFailed to app. No queue: nobody is told.
  void setEvents(QueueHandle_t events);

  // Loads SEQ and reserves the first block, txq + task, setIrqTask() on the radio.
  bool begin();

  // Called from app. Never block: false = txq full, the message is dropped (WARN).
  bool sendReport(const proto::ReportPayload &p);
  bool sendHealth(const proto::HealthPayload &p);
  // The same code again within ALERT_MIN_INTERVAL_MS: dropped, returns false (DEBUG).
  bool sendAlert(proto::AlertCode code, uint32_t arg);

  // From app on ConfigChanged. The link task applies it before the next TX (the radio is used only by that task).
  void setTxPower(int8_t dbm);

  // Since start. Written by the link task only.
  uint32_t sentCount() const { return _sent; }
  uint32_t failedCount() const { return _failed; }

private:
  static constexpr uint32_t TASK_STACK = 4096;  // TODO: measure
  static constexpr uint8_t TASK_PRIO = 5;
  static constexpr uint8_t TASK_CORE = 1;
  static constexpr uint8_t TX_QUEUE_LEN = 8;
  // Max wait on txq: feed the TWDT when nothing is sent.
  static constexpr uint32_t TASK_WAIT_MS = 1000;

  // SEQ in NVS
  static constexpr const char *NS = "link";
  static constexpr const char *KEY = "seq";
  static constexpr uint16_t SEQ_BLOCK = 256;  // ~43 min of REPORTs every 10 s per NVS write

  // CAD: busy -> random pause, then again.
  static constexpr uint8_t CAD_TRIES = 3;
  static constexpr uint32_t CAD_BACKOFF_MIN_MS = 50;
  static constexpr uint32_t CAD_BACKOFF_MAX_MS = 200;

  // TX done timeout = factor x time on air + margin (ISR -> task switch, SPI).
  static constexpr uint32_t TX_TIMEOUT_FACTOR = 2;
  static constexpr uint32_t TX_TIMEOUT_MARGIN_MS = 10;

  // Tx power: "nothing to apply" (app has not set it yet) / "not known" (after a radio re-init).
  static constexpr int8_t TX_POWER_UNSET = INT8_MIN;

  // ALERT
  static constexpr uint8_t ALERT_SENDS = 3;             // the first one + 2 repeats
  static constexpr uint32_t ALERT_GAP_MIN_MS = 1000;
  static constexpr uint32_t ALERT_GAP_MAX_MS = 3000;
  static constexpr uint32_t ALERT_MIN_INTERVAL_MS = 60000;  // per code

  drivers::Radio &_radio;
  drivers::BlobStore &_store;
  const uint16_t _src;
  QueueHandle_t _events = nullptr;
  QueueHandle_t _txQueue = nullptr;
  TaskHandle_t _task = nullptr;

  // Link task only
  uint16_t _seq = 0;                // SEQ of the next new frame
  uint16_t _seqEnd = 0;             // first SEQ not reserved (= the value in NVS); u16 wraps, compare with ==
  int8_t _txPowerApplied = TX_POWER_UNSET;  // after begin() the radio has phy.txPowerDbm, Link does not know it
  uint32_t _sent = 0;
  uint32_t _failed = 0;

  // Written by app, read by the link task
  volatile int8_t _txPowerWanted = TX_POWER_UNSET;

  // App task only (sendAlert). 0 = never sent.
  uint32_t _lastAlertMs[proto::ALERT_CODE_MAX + 1] = {};

  bool enqueue(proto::MsgType type, const uint8_t *payload, uint8_t len);

  void loadSeq();                       // begin(): NotFound -> 0; then reserveSeq()
  void reserveSeq();                    // _seqEnd = _seq + SEQ_BLOCK, save it
  uint16_t nextSeq();                   // _seq++; at _seqEnd -> reserveSeq() first
  void applyTxPower();                  // before TX: _txPowerWanted != _txPowerApplied -> radio; also after a re-init

  static void taskEntry(void *arg);
  void task();                          // TWDT add; loop: queue (max TASK_WAIT_MS) -> handle, feed TWDT
  void handle(const TxMsg &msg);        // SEQ+1, build, transmit (ALERT: ALERT_SENDS times, same SEQ)

  // applyTxPower() -> CAD with back-off -> clear notify -> startTransmit -> wait notify ->
  // finishTransmit -> sleep. Timeout -> radio begin() again. Dev: frame as hex to the log.
  LinkTxRc transmit(const uint8_t *frame, size_t len);

  void fire(EventType_t type, int32_t val);  // to app, never blocks
#if BUILD_DEV
  // One log line, hex without spaces: a 27 B frame = 54 chars, fits into Log::TEXT_LEN.
  static void logHex(const uint8_t *frame, size_t len);
#endif
};

}  // namespace services
