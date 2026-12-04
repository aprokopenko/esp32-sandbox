#include "link.h"
#include <Arduino.h>
#include <esp_random.h>
#include <esp_task_wdt.h>
#include "core/log.h"

namespace services {

namespace {
  constexpr const char *TAG = "link";

  const char *typeName(proto::MsgType t) {
    switch (t) {
      case proto::MsgType::Report: return "REPORT";
      case proto::MsgType::Health: return "HEALTH";
      case proto::MsgType::Alert: return "ALERT";
    }
    return "?";
  }

  uint32_t randomMs(uint32_t minMs, uint32_t maxMs) {
    return minMs + esp_random() % (maxMs - minMs + 1);
  }
}  // namespace

Link::Link(drivers::Radio &radio, drivers::BlobStore &store, uint16_t src)
  : _radio(radio), _store(store), _src(src) {}

void Link::setEvents(QueueHandle_t events) {
  _events = events;
}

bool Link::begin() {
  loadSeq();

  _txQueue = xQueueCreate(TX_QUEUE_LEN, sizeof(TxMsg));
  if (!_txQueue) {
    LOG_E(TAG, "begin(): unable to create txq");
    return false;
  }

  BaseType_t status = xTaskCreatePinnedToCore(taskEntry, "link", TASK_STACK, this, TASK_PRIO, &_task, TASK_CORE);
  if (status != pdPASS) {
    LOG_E(TAG, "begin(): unable to create the task");
    return false;
  }
  _radio.setIrqTask(_task);

  LOG_I(TAG, "src 0x%04X, seq from %u", _src, _seq);
  return true;
}

// ---------- API (app task) ----------

bool Link::sendReport(const proto::ReportPayload &p) {
  uint8_t buf[proto::MAX_PAYLOAD];
  return enqueue(proto::MsgType::Report, buf, proto::encode(p, buf));
}

bool Link::sendHealth(const proto::HealthPayload &p) {
  uint8_t buf[proto::MAX_PAYLOAD];
  return enqueue(proto::MsgType::Health, buf, proto::encode(p, buf));
}

bool Link::sendAlert(proto::AlertCode code, uint32_t arg) {
  uint8_t c = static_cast<uint8_t>(code);
  if (c == 0 || c > proto::ALERT_CODE_MAX) {
    LOG_E(TAG, "sendAlert(): bad code %u", c);
    return false;
  }

  uint32_t now = millis();
  if (_lastAlertMs[c] != 0 && now - _lastAlertMs[c] < ALERT_MIN_INTERVAL_MS) {
    LOG_D(TAG, "alert %u dropped: rate limit", c);
    return false;
  }

  uint8_t buf[proto::MAX_PAYLOAD];
  if (!enqueue(proto::MsgType::Alert, buf, proto::encode(proto::AlertPayload{code, arg}, buf))) {
    return false;
  }
  _lastAlertMs[c] = now;
  return true;
}

void Link::setTxPower(int8_t dbm) {
  _txPowerWanted = dbm;
}

bool Link::enqueue(proto::MsgType type, const uint8_t *payload, uint8_t len) {
  if (!_txQueue) {
    return false;
  }

  TxMsg msg = {type, len, {}};
  memcpy(msg.payload, payload, len);
  if (xQueueSend(_txQueue, &msg, 0) != pdTRUE) {
    LOG_W(TAG, "txq full: %s dropped", typeName(type));
    return false;
  }
  return true;
}

// ---------- SEQ ----------

void Link::loadSeq() {
  uint16_t stored = 0;
  size_t len = sizeof(stored);
  drivers::BlobOpRc rc = _store.getBlob(NS, KEY, &stored, len);

  if (rc == drivers::BlobOpRc::Ok && len == sizeof(stored)) {
    _seq = stored;
  } else if (rc == drivers::BlobOpRc::NotFound) {
    _seq = 0;  // first start
  } else {
    LOG_W(TAG, "seq not read (rc %u, len %u): from 0", (unsigned)rc, (unsigned)len);
    _seq = 0;
  }
  reserveSeq();
}

void Link::reserveSeq() {
  _seqEnd = _seq + SEQ_BLOCK;  // u16: wraps
  if (_store.setBlob(NS, KEY, &_seqEnd, sizeof(_seqEnd)) != drivers::BlobOpRc::Ok) {
    // Go on: a lost save only means some SEQ values may repeat after the next reboot.
    LOG_W(TAG, "seq block not saved");
  } else {
    LOG_D(TAG, "seq reserved up to %u", _seqEnd);
  }
}

uint16_t Link::nextSeq() {
  if (_seq == _seqEnd) {
    reserveSeq();
  }
  return _seq++;
}

// ---------- link task ----------

void Link::taskEntry(void *arg) {
  static_cast<Link *>(arg)->task();
}

void Link::task() {
  esp_task_wdt_add(nullptr);

  TxMsg msg;
  for (;;) {
    if (xQueueReceive(_txQueue, &msg, pdMS_TO_TICKS(TASK_WAIT_MS)) == pdTRUE) {
      handle(msg);
    }
    esp_task_wdt_reset();
  }
}

void Link::handle(const TxMsg &msg) {
  uint16_t seq = nextSeq();
  uint8_t frame[proto::MAX_FRAME];
  size_t len = proto::buildFrame(msg.type, _src, seq, msg.payload, msg.len, frame, sizeof(frame));
  if (len == 0) {
    LOG_E(TAG, "%s: frame does not fit (%u B payload)", typeName(msg.type), msg.len);
    return;
  }

  // ALERT: the same frame (same SEQ) ALERT_SENDS times, also after a failed send: the repeats are the retry.
  // Blocks the task for up to ~6 s; other frames wait in the queue.
  uint8_t sends = (msg.type == proto::MsgType::Alert) ? ALERT_SENDS : 1;
  for (uint8_t i = 0; i < sends; i++) {
    if (i > 0) {
      vTaskDelay(pdMS_TO_TICKS(randomMs(ALERT_GAP_MIN_MS, ALERT_GAP_MAX_MS)));
      esp_task_wdt_reset();
    }

    LOG_D(TAG, "tx %s seq %u, %u B (%u/%u)", typeName(msg.type), seq, (unsigned)len, i + 1, sends);
    LinkTxRc rc = transmit(frame, len);
    if (rc == LinkTxRc::Ok) {
      fire(EventType_t::TxDone, ((int32_t)msg.type << 16) | seq);
    } else {
      fire(EventType_t::TxFailed, ((int32_t)msg.type << 16) | (uint8_t)rc);
    }
  }
}

void Link::applyTxPower() {
  int8_t wanted = _txPowerWanted;
  if (wanted == TX_POWER_UNSET || wanted == _txPowerApplied) {
    return;
  }
  if (_radio.setTxPower(wanted) == drivers::RadioOpRc::Ok) {
    _txPowerApplied = wanted;
    LOG_I(TAG, "tx power %d dBm", wanted);
  }
}

LinkTxRc Link::transmit(const uint8_t *frame, size_t len) {
  applyTxPower();

  // Listen before talk.
  for (uint8_t i = 1;; i++) {
    drivers::RadioOpRc r = _radio.scanChannel();
    if (r == drivers::RadioOpRc::Ok) {
      break;
    }
    if (r != drivers::RadioOpRc::ChannelBusy) {
      _failed++;
      return LinkTxRc::RadioError;
    }
    if (i >= CAD_TRIES) {
      LOG_W(TAG, "channel busy %u times: frame skipped", CAD_TRIES);
      _radio.sleep();
      _failed++;
      return LinkTxRc::ChannelBusy;
    }
    vTaskDelay(pdMS_TO_TICKS(randomMs(CAD_BACKOFF_MIN_MS, CAD_BACKOFF_MAX_MS)));
  }

#if BUILD_DEV
  logHex(frame, len);
#endif

  ulTaskNotifyTake(pdTRUE, 0);  // drop the stale notify from "CAD done"
  if (_radio.startTransmit(frame, len) != drivers::RadioOpRc::Ok) {
    _radio.sleep();
    _failed++;
    return LinkTxRc::RadioError;
  }

  uint32_t timeoutMs = TX_TIMEOUT_FACTOR * _radio.timeOnAirUs(len) / 1000 + TX_TIMEOUT_MARGIN_MS;
  bool done = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(timeoutMs)) > 0;
  _radio.finishTransmit();

  if (!done) {
    LOG_E(TAG, "no TX done in %lu ms: radio init again", (unsigned long)timeoutMs);
    _failed++;
    _radio.begin();                    // ends in sleep
    _txPowerApplied = TX_POWER_UNSET;  // begin() set phy.txPowerDbm: apply ours again before the next TX
    return LinkTxRc::Timeout;
  }

  _radio.sleep();
  _sent++;
  return LinkTxRc::Ok;
}

void Link::fire(EventType_t type, int32_t val) {
  if (!_events) {
    return;
  }
  Event e = {type, millis(), val};
  xQueueSend(_events, &e, 0);  // full queue: app logs its own drops; a lost TxDone is only a counter
}

#if BUILD_DEV
void Link::logHex(const uint8_t *frame, size_t len) {
  static const char HEX_DIGITS[] = "0123456789ABCDEF";
  char text[proto::MAX_FRAME * 2 + 1];
  size_t n = 0;
  for (size_t i = 0; i < len && i < proto::MAX_FRAME; i++) {
    text[n++] = HEX_DIGITS[frame[i] >> 4];
    text[n++] = HEX_DIGITS[frame[i] & 0x0F];
  }
  text[n] = '\0';
  LOG_I(TAG, "hex %s", text);
}
#endif

}  // namespace services
