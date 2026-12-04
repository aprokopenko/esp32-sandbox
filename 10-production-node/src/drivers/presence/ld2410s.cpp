#include "ld2410s.h"
#include <Arduino.h>
#include <string.h>
#include <esp_task_wdt.h>
#include "core/log.h"

namespace drivers {

namespace {
  constexpr const char *TAG = "ld2410s";
  constexpr uint8_t CMD_HEAD[4] = {0xFD, 0xFC, 0xFB, 0xFA};
  constexpr uint8_t CMD_TAIL[4] = {0x04, 0x03, 0x02, 0x01};
  constexpr uint8_t CALIB_NONE = 0xFF;  // _calibProgress: no progress frame yet

  void put16(uint8_t *p, uint16_t v) {
    p[0] = v & 0xFF;
    p[1] = v >> 8;
  }

  void put32(uint8_t *p, uint32_t v) {
    for (uint8_t i = 0; i < 4; i++) {
      p[i] = (v >> (8 * i)) & 0xFF;
    }
  }

  uint16_t get16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
  }

  uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
  }

  // Holds the command mutex for one scope.
  class Lock {
  public:
    explicit Lock(SemaphoreHandle_t m) : _m(m) { xSemaphoreTake(_m, portMAX_DELAY); }
    ~Lock() { xSemaphoreGive(_m); }
  private:
    SemaphoreHandle_t _m;
  };
}  // namespace

Ld2410s::Ld2410s(HardwareSerial &uart, uint8_t rxPin, uint8_t txPin, uint8_t outPin)
  : _uart(uart), _rxPin(rxPin), _txPin(txPin), _outPin(outPin) {}

bool Ld2410s::begin() {
  _cmdLock = xSemaphoreCreateMutex();
  _ackReady = xSemaphoreCreateBinary();
  if (!_cmdLock || !_ackReady) {
    LOG_E(TAG, "no memory for semaphores");
    return false;
  }

  pinMode(_outPin, INPUT);
  _uart.begin(BAUD, SERIAL_8N1, _rxPin, _txPin);

  BaseType_t status = xTaskCreatePinnedToCore(taskEntry, "sensor", TASK_STACK, this, TASK_PRIO, &_task, TASK_CORE);
  if (status != pdPASS) {
    LOG_E(TAG, "Unable to create sensor handler task.");
    return false;
  }

  // Runs in the UART event task: only wake our task.
  _uart.onReceive([this]() { xTaskNotifyGive(_task); });

  bool ok = false;
  {
    Lock lock(_cmdLock);
    ok = enterConfig() && readVersion() && setMinimalMode();
    exitConfig();  // also after a failure
  }

  if (!ok) {
    LOG_E(TAG, "No answer from the sensor module");
    return false;
  }

  LOG_I(TAG, "LD2410S fw v%u.%u.%u", _fw.major, _fw.minor, _fw.patch);

  return true;
}

bool Ld2410s::apply(const SensorParams &params) {
  if (!_cmdLock) {
    return false;
  }

  SensorParams back = {};
  bool ok = false;
  {
    Lock lock(_cmdLock);
    ok = enterConfig() && writeParams(params) && readParams(back);
    exitConfig();
  }

  if (!ok) {
    LOG_E(TAG, "apply(): no answer");
    return false;
  }

  if (back.maxGate != params.maxGate || back.delayS != params.delayS || back.rateDhz != params.rateDhz) {
    LOG_E(TAG, "apply(): read %u/%u/%u, expected %u/%u/%u", back.maxGate, back.delayS, back.rateDhz,
          params.maxGate, params.delayS, params.rateDhz);
    return false;
  }

  LOG_I(TAG, "apply(): gate %u, delay %u s, rate %u dHz", params.maxGate, params.delayS, params.rateDhz);
  return true;
}

bool Ld2410s::calibrate(uint16_t scanS) {
  if (!_cmdLock) {
    return false;
  }
  if (_calib) {
    LOG_W(TAG, "calibrate(): already running");
    return false;
  }

  // Before the command: the first progress frame can come right after end config.
  _calibStartMs = millis();
  _calibLastMs = _calibStartMs;
  _calibScanMs = (uint32_t)scanS * 1000;
  _calibProgress = CALIB_NONE;
  _calib = true;

  uint8_t value[6];
  put16(value, CALIB_TRIGGER_FACTOR);
  put16(value + 2, CALIB_HOLD_FACTOR);
  put16(value + 4, scanS);

  bool ok = false;
  bool out = false;
  {
    Lock lock(_cmdLock);
    ok = enterConfig() && configCommand(CMD_AUTO_THRESHOLD, value, sizeof(value));
    out = exitConfig();  // at once: without it no progress frames come and the module gets stuck
  }

  if (!ok || !out) {
    _calib = false;
    LOG_E(TAG, "calibrate(): not started (cmd %d, end %d)", ok, out);
    return false;
  }

  LOG_I(TAG, "calibrate(): started, scan %u s", scanS);
  return true;
}

bool Ld2410s::calibrating() const {
  return _calib;
}

bool Ld2410s::ping() {
  if (!_cmdLock) {
    return false;
  }

  Lock lock(_cmdLock);
  bool in = enterConfig();
  bool out = exitConfig();
  return in && out;
}

void Ld2410s::onFrame(SensorFrameCallback_t cb) {
  _frameCb = cb;
}

void Ld2410s::onCalib(CalibCallback_t cb) {
  _calibCb = cb;
}

bool Ld2410s::presence() const {
  return digitalRead(_outPin) == HIGH;
}

const SensorVersion &Ld2410s::firmwareVersion() const {
  return _fw;
}

void Ld2410s::setRawLog(bool on) {
  _raw = on;
}

bool Ld2410s::rawLog() const {
  return _raw;
}

void Ld2410s::taskEntry(void *arg) {
  static_cast<Ld2410s *>(arg)->task();
}

void Ld2410s::task() {
  esp_task_wdt_add(nullptr);

  for (;;) {
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(TASK_WAIT_MS));
    esp_task_wdt_reset();

    while (_uart.available() > 0) {
      int c = _uart.read();
      if (c < 0) {
        break;
      }
      if (_parser.feed((uint8_t)c)) {
        handleFrame(_parser.frame());
      }
    }

    if (_calib) {
      checkCalibTimeout();
    }
  }
}

void Ld2410s::handleFrame(const Ld2410sFrame &f) {
  if (_raw) {
    logRaw(f);
  }

  switch (f.type) {
    case Ld2410sFrameType::Minimal:
    case Ld2410sFrameType::Standard: {
      uint8_t state = 0;
      uint16_t dist = 0;
      if (Ld2410sParser::decodeReport(f, state, dist) && _frameCb) {
        _frameCb(SensorFrame{millis(), state >= 2, dist});
      }
      break;
    }

    case Ld2410sFrameType::Threshold: {
      uint16_t progress = 0;
      if (_calib && Ld2410sParser::decodeProgress(f, progress)) {
        handleProgress(progress > 100 ? 100 : (uint8_t)progress);
      }
      break;
    }

    case Ld2410sFrameType::Ack: {
      uint16_t cmd = 0;
      uint16_t status = 0;
      const uint8_t *value = nullptr;
      uint16_t len = 0;
      if (!Ld2410sParser::decodeAck(f, cmd, status, value, len)) {
        break;
      }

      uint16_t wait = _waitCmd;
      if (wait == 0 || (cmd != wait && cmd != ACK_ENABLE_CONFIG)) {
        LOG_D(TAG, "handleFrame(): ack %04X status %u: nobody waits", cmd, status);
        break;
      }

      _ackCmd = cmd;
      _ackStatus = status;
      _ackLen = len > MAX_ACK_VALUE ? MAX_ACK_VALUE : len;
      memcpy(_ackValue, value, _ackLen);
      _waitCmd = 0;
      xSemaphoreGive(_ackReady);
      break;
    }

    default:
      break;
  }
}

void Ld2410s::handleProgress(uint8_t progress) {
  _calibLastMs = millis();

  if (_calibProgress == CALIB_NONE || progress / 10 != _calibProgress / 10) {
    LOG_I(TAG, "handleProgress(): %u %%", progress);
  }
  _calibProgress = progress;

  CalibState state = CalibState::Running;
  if (progress >= 100) {
    _calib = false;
    state = CalibState::Done;
    LOG_I(TAG, "handleProgress(): done in %lu s", (_calibLastMs - _calibStartMs) / 1000);
  }

  if (_calibCb) {
    _calibCb(CalibStatus{_calibLastMs, state, progress});
  }
}

void Ld2410s::checkCalibTimeout() {
  uint32_t now = millis();
  const char *why = nullptr;

  if (now - _calibLastMs > CALIB_NO_PROGRESS_MS) {
    why = "no progress";
  } else if (now - _calibStartMs > _calibScanMs + CALIB_EXTRA_MS) {
    why = "no 100 % in time";
  } else {
    return;
  }

  _calib = false;
  uint8_t progress = _calibProgress == CALIB_NONE ? 0 : _calibProgress;
  LOG_E(TAG, "checkCalibTimeout(): failed at %u %%, %s", progress, why);

  if (_calibCb) {
    _calibCb(CalibStatus{now, CalibState::Failed, progress});
  }
}

void Ld2410s::logRaw(const Ld2410sFrame &f) {
  switch (f.type) {
    case Ld2410sFrameType::Minimal:
    case Ld2410sFrameType::Standard: {
      uint8_t state = 0;
      uint16_t dist = 0;
      if (Ld2410sParser::decodeReport(f, state, dist)) {
        LOG_D(TAG, "raw: %s state %u dist %u",
              f.type == Ld2410sFrameType::Minimal ? "min" : "std", state, dist);
      }
      break;
    }

    case Ld2410sFrameType::Threshold: {
      uint16_t progress = 0;
      if (Ld2410sParser::decodeProgress(f, progress)) {
        LOG_D(TAG, "raw: progress %u", progress);
      }
      break;
    }

    case Ld2410sFrameType::Ack: {
      uint16_t cmd = 0;
      uint16_t status = 0;
      const uint8_t *value = nullptr;
      uint16_t len = 0;
      if (Ld2410sParser::decodeAck(f, cmd, status, value, len)) {
        LOG_D(TAG, "raw: ack %04X status %u len %u", cmd, status, len);
      }
      break;
    }

    default:
      break;
  }
}

void Ld2410s::sendFrame(uint16_t cmd, const uint8_t *value, uint16_t valueLen) {
  if (valueLen > MAX_CMD_VALUE) {
    LOG_E(TAG, "sendFrame(): cmd [%04X] value too long", cmd);
    return;
  }

  uint8_t buf[4 + 2 + 2 + MAX_CMD_VALUE + 4];
  uint16_t n = 0;

  memcpy(buf, CMD_HEAD, 4);
  n += 4;
  put16(buf + n, 2 + valueLen);
  n += 2;
  put16(buf + n, cmd);
  n += 2;
  if (valueLen > 0) {
    memcpy(buf + n, value, valueLen);
    n += valueLen;
  }
  memcpy(buf + n, CMD_TAIL, 4);
  n += 4;

  _uart.write(buf, n);
}

Ld2410s::AckResult Ld2410s::command(uint16_t cmd, const uint8_t *value, uint16_t valueLen,
                                    uint32_t timeoutMs) {
  xSemaphoreTake(_ackReady, 0);  // drop a give from a late ACK
  _waitCmd = cmd | ACK_FLAG;
  uint32_t t0 = millis();
  sendFrame(cmd, value, valueLen);

  if (xSemaphoreTake(_ackReady, pdMS_TO_TICKS(timeoutMs)) != pdTRUE) {
    _waitCmd = 0;
    LOG_W(TAG, "command(): cmd [%04X]: no ACK in %lu ms", cmd, timeoutMs);
    return AckResult::Timeout;
  }

  LOG_D(TAG, "command(): cmd [%04X]: ack %04X in %lu ms", cmd, _ackCmd, millis() - t0);

  if (_ackCmd == ACK_ENABLE_CONFIG && cmd != CMD_ENABLE_CONFIG) {
    return AckResult::NotInConfig;
  }

  if (_ackStatus != 0) {
    LOG_W(TAG, "command(): cmd [%04X]: status %u", cmd, _ackStatus);
    return AckResult::Failed;
  }

  return AckResult::Ok;
}

bool Ld2410s::configCommand(uint16_t cmd, const uint8_t *value, uint16_t valueLen, uint32_t timeoutMs) {
  AckResult r = command(cmd, value, valueLen, timeoutMs);

  if (r == AckResult::NotInConfig) {
    LOG_W(TAG, "configCommand(): cmd [%04X]: config mode closed, repeat", cmd);
    if (!enterConfig()) {
      return false;
    }
    r = command(cmd, value, valueLen, timeoutMs);
  }

  return r == AckResult::Ok;
}

bool Ld2410s::enterConfig() {
  uint32_t since = millis() - _lastExitMs;
  if (since < CONFIG_GAP_MS) {
    LOG_D(TAG, "enterConfig(): wait %lu ms after end config", CONFIG_GAP_MS - since);
    vTaskDelay(pdMS_TO_TICKS(CONFIG_GAP_MS - since));
  }

  const uint8_t value[2] = {0x01, 0x00};
  return command(CMD_ENABLE_CONFIG, value, sizeof(value)) == AckResult::Ok;
}

bool Ld2410s::exitConfig() {
  AckResult r = command(CMD_END_CONFIG);
  _lastExitMs = millis();  // also on a failure: the module may be out anyway
  return r == AckResult::Ok || r == AckResult::NotInConfig;
}

bool Ld2410s::readVersion() {
  if (!configCommand(CMD_READ_VERSION) || _ackLen < 6) {
    return false;
  }

  // The real module: unknown u32, then major, minor, patch. Take the last 6 bytes.
  const uint8_t *v = _ackValue + _ackLen - 6;
  _fw.major = get16(v);
  _fw.minor = get16(v + 2);
  _fw.patch = get16(v + 4);
  return true;
}

bool Ld2410s::setMinimalMode() {
  const uint8_t value[6] = {};
  return configCommand(CMD_OUTPUT_MODE, value, sizeof(value));
}

bool Ld2410s::writeParams(const SensorParams &params) {
  uint8_t value[18];
  put16(value, PARAM_MAX_GATE);
  put32(value + 2, params.maxGate);
  put16(value + 6, PARAM_DELAY);
  put32(value + 8, params.delayS);
  put16(value + 12, PARAM_STATUS_RATE);
  put32(value + 14, params.rateDhz);
  return configCommand(CMD_WRITE_PARAMS, value, sizeof(value));
}

bool Ld2410s::readParams(SensorParams &out) {
  uint8_t value[6];
  put16(value, PARAM_MAX_GATE);
  put16(value + 2, PARAM_DELAY);
  put16(value + 4, PARAM_STATUS_RATE);

  if (!configCommand(CMD_READ_PARAMS, value, sizeof(value)) || _ackLen < 12) {
    return false;
  }

  // value u32 per asked param, in the same order
  out.maxGate = (uint8_t)get32(_ackValue);
  out.delayS = (uint8_t)get32(_ackValue + 4);
  out.rateDhz = (uint8_t)get32(_ackValue + 8);
  return true;
}

}  // namespace drivers
