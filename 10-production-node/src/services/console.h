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
// A handler never touches the device state: it calls a service or (later) sends a Cmd event to app.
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
  void task();               // waits on a notify, reads bytes, builds lines
  bool feed(char c);         // true when a full line is in _line
  void reset();         // true when a full line is in _line
  void dispatch(char *line); // finds the command, (this->*cmd.handler)(args)
  // Cmd event to app. false: no queue or the queue is full (answer ERR). app gives the real answer.
  bool sendCmd(CmdId id, uint16_t arg = 0);

  // Handlers
  void cmdHelp(uint8_t argc, char* argv[]);
  void cmdVersion(uint8_t argc, char* argv[]);
  void cmdLogDump(uint8_t argc, char* argv[]);
  void cmdSensorCalib(uint8_t argc, char* argv[]); // dev and prod: needed at every new place
  void cmdConfigGet(uint8_t argc, char* argv[]);   // one line per field: name value (min..max, default d)
  void cmdConfigSet(uint8_t argc, char* argv[]);   // config set <name> <value> → OK old -> new | ERR <reason>
  void cmdConfigReset(uint8_t argc, char* argv[]);
  void cmdSelfTest(uint8_t argc, char* argv[]);    // Cmd SelfTest -> app answers with the mask
#if BUILD_DEV
  void cmdPostFail(uint8_t argc, char* argv[]);     // post fail <bit 0..3> -> Cmd PostFail, app answers
  void cmdLogLevel(uint8_t argc, char* argv[]);  // until `config set log_level` (config v2, stage 7)
  void cmdSensorRaw(uint8_t argc, char* argv[]); // sensor raw [on|off]
  void cmdConfigVer(uint8_t argc, char* argv[]);    // config ver <n>
  void cmdConfigStress(uint8_t argc, char* argv[]); // config stress [n]
#endif
};

}  // namespace services
