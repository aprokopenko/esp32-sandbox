#pragma once
#include <stdint.h>
#include <Stream.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>
#include "version.h"  // BUILD_DEV
#include "event.h"
#include "config_store.h"
#include "boot_info.h"

namespace services {

// Reads lines from a Stream, finds the command in the table, calls its handler.
// A handler never touches the device state: it calls a thread-safe service or sends a Cmd event to app.
// Every command answers through core::Log::out(), never writes to the Stream directly.
class Console {
public:
  // io: input only. Answers go through the log (one writer to Serial).
  explicit Console(Stream &io);

  void begin(uint8_t taskPriority = 2, uint8_t taskCore = 1);

  // "Bytes came". main.cpp calls it from Serial.onReceive(), a test calls it by hand.
  void notifyRx();

  // Queue to app. Commands that need app answer "ERR no app" until it is set. Call before begin().
  void setEvents(QueueHandle_t events);

  // config commands answer "ERR no config" until it is set. Call before begin().
  void setConfig(ConfigStore &config);

  // `version` shows reset reason name, boot count and dev id when it is set. Call before begin().
  // Read-only facts, like FW_VERSION: no state, so no Cmd event for it.
  void setBootInfo(const BootInfo &bootInfo);

private:
  static constexpr uint16_t LINE_LEN = 96;
  static constexpr uint32_t TASK_STACK = 4096;

  using Handler = void (Console::*)(uint8_t argc, char* argv[]);

  struct Command {
    const char *name;  // can have a space: "log dump"
    Handler handler;
    const char *help;
  };

  // One table for all objects, in flash.
  static const Command COMMANDS[];
  static const uint16_t COMMANDS_COUNT;

  Stream &_io;
  QueueHandle_t _events = nullptr;
  ConfigStore *_config = nullptr;  // a pointer: optional, set after the constructor
  const BootInfo *_bootInfo = nullptr;
  TaskHandle_t _task = nullptr;
  char _line[LINE_LEN] = {};
  uint16_t _len = 0;
  bool _overflow = false;    // line too long: drop bytes until the end of the line

  static void taskEntry(void *arg);
  void task();
  bool feed(char c);         // true when a full line is in _line
  void reset();
  void dispatch(char *line);
  // false: no queue or the queue is full (answers ERR itself). Otherwise app gives the answer.
  bool sendEvent(EventType_t type, int32_t val);
  bool sendCmd(CmdId id, uint16_t arg = 0);

  // Handlers. Usage text: the help column in COMMANDS[].
  void cmdHelp(uint8_t argc, char* argv[]);
  void cmdVersion(uint8_t argc, char* argv[]);
  void cmdLogDump(uint8_t argc, char* argv[]);
  void cmdSensorCalib(uint8_t argc, char* argv[]); // dev and prod: needed at every new place
  void cmdConfigGet(uint8_t argc, char* argv[]);
  void cmdConfigSet(uint8_t argc, char* argv[]);
  void cmdConfigReset(uint8_t argc, char* argv[]);
  void cmdSelfTest(uint8_t argc, char* argv[]);
  void cmdOtaAp(uint8_t argc, char* argv[]);  // dev and prod: the field update path
#if BUILD_DEV
  void cmdPostFail(uint8_t argc, char* argv[]);
  void cmdSensorRaw(uint8_t argc, char* argv[]);
  void cmdConfigVer(uint8_t argc, char* argv[]);
  void cmdConfigStress(uint8_t argc, char* argv[]);
#endif
};

}  // namespace services
