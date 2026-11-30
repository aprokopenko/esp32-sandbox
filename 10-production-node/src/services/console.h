#pragma once
#include <stdint.h>
#include <Stream.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "version.h"  // BUILD_DEV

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
  TaskHandle_t _task = nullptr;
  char _line[LINE_LEN] = {};
  uint16_t _len = 0;
  bool _overflow = false;    // line too long: drop bytes until the end of the line

  static void taskEntry(void *arg);
  void task();               // waits on a notify, reads bytes, builds lines
  bool feed(char c);         // true when a full line is in _line
  void reset();         // true when a full line is in _line
  void dispatch(char *line); // finds the command, (this->*cmd.handler)(args)

  // Handlers
  void cmdHelp(uint8_t argc, char* argv[]);
  void cmdVersion(uint8_t argc, char* argv[]);
  void cmdLogDump(uint8_t argc, char* argv[]);
#if BUILD_DEV
  void cmdLogLevel(uint8_t argc, char* argv[]);  // until `config set log_level` (stage 4)
#endif
};

}  // namespace services
