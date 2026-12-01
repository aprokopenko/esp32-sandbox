#pragma once
#include <stdint.h>
#include <HardwareSerial.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include "presence_sensor.h"
#include "ld2410s_parser.h"

namespace drivers {

// HLK-LD2410S on a UART + OUT pin.
// Own task: blocks on a notify from uart.onReceive(), feeds the parser, gives report frames to the callback
// and ACK frames to the waiting command().
// Commands are called from other tasks (setup, app, console). They block the caller until the ACK or a timeout.
class Ld2410s : public PresenceSensor {
public:
  Ld2410s(HardwareSerial &uart, uint8_t rxPin, uint8_t txPin, uint8_t outPin);

  // Order: UART + task first (ACKs come through the task), then version + minimal mode in one config session.
  bool begin() override;
  bool apply(const SensorParams &params) override;
  bool calibrate(uint16_t scanS) override;
  bool calibrating() const override;
  bool ping() override;
  void onFrame(SensorFrameCallback_t cb) override;
  void onCalib(CalibCallback_t cb) override;
  bool presence() const override;
  const SensorVersion &firmwareVersion() const override;
  void setRawLog(bool on) override;
  bool rawLog() const override;

private:
  static constexpr uint32_t BAUD = 115200;
  static constexpr uint32_t TASK_STACK = 4096;  // TODO: measure
  static constexpr uint8_t TASK_PRIO = 4;
  static constexpr uint8_t TASK_CORE = 1;
  // Seen: all ACKs in 5..110 ms. Must stay well below the 3 s config mode window.
  static constexpr uint32_t ACK_TIMEOUT_MS = 500;
  // Min time from end config (or power-on) to the next enable config. With a shorter gap the module
  // ACKs enable config, but answers the next command only after it gets one more frame. 1000 ms: tested.
  static constexpr uint32_t CONFIG_GAP_MS = 1000;
  static constexpr uint16_t MAX_CMD_VALUE = 32;  // bytes of value in one command frame
  static constexpr uint16_t MAX_ACK_VALUE = 32;  // bytes of value kept from one ACK

  // Auto threshold
  static constexpr uint16_t CALIB_TRIGGER_FACTOR = 2;
  static constexpr uint16_t CALIB_HOLD_FACTOR = 1;
  static constexpr uint32_t CALIB_NO_PROGRESS_MS = 10000;  // no progress frame -> Failed
  static constexpr uint32_t CALIB_EXTRA_MS = 30000;        // scan time + this, not 100% -> Failed
  // Max wait for bytes: the task feeds the TWDT and checks calib timeouts also when the module is silent.
  static constexpr uint32_t TASK_WAIT_MS = 1000;

  // Command words (protocol V1.00). All of them work only in config mode, except enable config.
  static constexpr uint16_t CMD_READ_VERSION = 0x0000;
  static constexpr uint16_t CMD_AUTO_THRESHOLD = 0x0009; // trigger u16, hold u16, scan s u16
  static constexpr uint16_t CMD_WRITE_PARAMS = 0x0070;   // (param u16 + value u32) x N
  static constexpr uint16_t CMD_READ_PARAMS = 0x0071;    // param u16 x N -> value u32 x N
  static constexpr uint16_t CMD_OUTPUT_MODE = 0x007A;    // 6 bytes: 00 00 00 00 00 00 minimal
  static constexpr uint16_t CMD_END_CONFIG = 0x00FE;
  static constexpr uint16_t CMD_ENABLE_CONFIG = 0x00FF;  // value 0x0001
  static constexpr uint16_t ACK_FLAG = 0x0100;           // ACK cmd = cmd | ACK_FLAG
  // ACK of enable config. As the answer to another command it means "not in config mode, not done".
  static constexpr uint16_t ACK_ENABLE_CONFIG = CMD_ENABLE_CONFIG | ACK_FLAG;

  // General params for CMD_WRITE_PARAMS / CMD_READ_PARAMS
  static constexpr uint16_t PARAM_STATUS_RATE = 0x02;  // 0.1 Hz
  static constexpr uint16_t PARAM_MAX_GATE = 0x05;
  static constexpr uint16_t PARAM_DELAY = 0x06;        // s

  enum class AckResult : uint8_t {
    Ok,
    Timeout,      // no ACK in time
    Failed,       // ACK with status != 0
    NotInConfig,  // ACK 0x01FF for another command: config mode was closed
  };

  HardwareSerial &_uart;
  const uint8_t _rxPin;
  const uint8_t _txPin;
  const uint8_t _outPin;

  Ld2410sParser _parser;               // used only by the sensor task
  TaskHandle_t _task = nullptr;
  SensorFrameCallback_t _frameCb;
  CalibCallback_t _calibCb;
  volatile bool _raw = false;          // dev: log every frame
  SensorVersion _fw = {};

  // Command / ACK handshake between the caller task and the sensor task
  SemaphoreHandle_t _cmdLock = nullptr;   // mutex: one command at a time
  SemaphoreHandle_t _ackReady = nullptr;  // binary: the sensor task gives it when an ACK for _waitCmd came
  volatile uint16_t _waitCmd = 0;         // cmd | ACK_FLAG we wait for; 0 = nobody waits
  uint16_t _ackCmd = 0;                   // cmd word of the ACK that came (_waitCmd or ACK_ENABLE_CONFIG)
  uint16_t _ackStatus = 0;
  uint8_t _ackValue[MAX_ACK_VALUE] = {};
  uint16_t _ackLen = 0;
  uint32_t _lastExitMs = 0;               // last end config; 0 = power-on (the module can start with the ESP)

  // Auto threshold. Written by calibrate() before the module starts, then only by the sensor task.
  volatile bool _calib = false;
  uint32_t _calibStartMs = 0;
  uint32_t _calibLastMs = 0;              // last progress frame
  uint32_t _calibScanMs = 0;
  uint8_t _calibProgress = 0;

  static void taskEntry(void *arg);
  // Watched by the TWDT. A silent module is SENSOR_LOST (app), not a watchdog reboot: the wait has a timeout.
  void task();                                  // waits on a notify (or TASK_WAIT_MS), reads bytes, feeds the parser
  void handleFrame(const Ld2410sFrame &f);      // report -> _frameCb; progress -> calib; ACK -> _ack*, give _ackReady
  void handleProgress(uint8_t progress);        // log every 10 %, _calibCb, Done at 100
  void checkCalibTimeout();                     // Failed on no progress / no 100 in time
  void logRaw(const Ld2410sFrame &f);           // dev: one log line per frame

  // Low level. All below must hold _cmdLock.
  void sendFrame(uint16_t cmd, const uint8_t *value, uint16_t valueLen);
  // sendFrame + wait for the ACK. The ACK value stays in _ackValue / _ackLen until the next command.
  AckResult command(uint16_t cmd, const uint8_t *value = nullptr, uint16_t valueLen = 0,
                    uint32_t timeoutMs = ACK_TIMEOUT_MS);
  // command() inside a config session: on NotInConfig -> enterConfig() and repeat once.
  bool configCommand(uint16_t cmd, const uint8_t *value = nullptr, uint16_t valueLen = 0,
                     uint32_t timeoutMs = ACK_TIMEOUT_MS);

  bool enterConfig();
  bool exitConfig();                            // NotInConfig is OK here: the module is already out
  bool readVersion();                           // fills _fw from the last 6 bytes of the ACK value
  bool setMinimalMode();
  bool writeParams(const SensorParams &params); // one CMD_WRITE_PARAMS with 3 params (18 bytes)
  bool readParams(SensorParams &out);           // one CMD_READ_PARAMS for the same 3 params
};

}  // namespace drivers
