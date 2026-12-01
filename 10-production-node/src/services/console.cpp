#include "console.h"
#include <Arduino.h>
#include <esp_system.h>
#include <esp_timer.h>
#include "core/log.h"
#include "version.h"

namespace services {

using core::Log;

namespace {
  constexpr const char *TAG = "console";
  constexpr uint8_t MAX_ARGS = 4;

  // Cuts spaces at both ends in place. Returns the new start of the line.
  char *trim(char *s) {
    while (*s == ' ' || *s == '\t') {
      s++;
    }

    char *end = s + strlen(s);
    while (end > s && (end[-1] == ' ' || end[-1] == '\t')) {
      end--;
    }
    *end = '\0';

    return s;
  }

  // True when `line` starts with the whole word(s) `name`: "help", "help 1", not "helpme".
  bool matches(const char *line, const char *name, size_t nameLen) {
    if (strncmp(line, name, nameLen) != 0) {
      return false;
    }

    char next = line[nameLen];
    return next == '\0' || next == ' ' || next == '\t';
  }

  enum class ParseError {
    None,
    InvalidArg,
    OutOfRange,
  };

  uint8_t parseArgs(char* str, char* argv[], const uint8_t maxArgs, ParseError& err) {
    char *token = nullptr;
    char *save = nullptr;
    uint8_t argc = 0;
    err = ParseError::None;

    while((token = strtok_r(str, " \t", &save))) {
      if (argc == maxArgs) {
        err = ParseError::OutOfRange;
        return argc;
      }

      argv[argc++] = token;
      str = nullptr;
    }

    return argc;
  }

  int32_t parseLong(const char* str, ParseError& err) {
    err = ParseError::None;
    char *end = nullptr;
    errno = 0;
    int32_t val = strtol(str, &end, 10);

    if (end == str || *end != '\0' ) {
      err = ParseError::InvalidArg;
    }
    if (errno == ERANGE) {
      err = ParseError::OutOfRange;
    }

    return val;
  }

}  // namespace

// Longer names first, so "log dump" is not taken as "log".
const Console::Command Console::COMMANDS[] = {
  {"help", &Console::cmdHelp, "this list"},
  {"version", &Console::cmdVersion, "firmware, hash, build, uptime, reset reason"},
  {"log dump", &Console::cmdLogDump, "log dump [n]: last n log lines"},
  {"sensor calib", &Console::cmdSensorCalib, "auto threshold: nobody in the room for 2 min"},
#if BUILD_DEV
  {"log level", &Console::cmdLogLevel, "log level <0..5>: runtime log level (dev)"},
  {"sensor raw", &Console::cmdSensorRaw, "sensor raw [on|off]: log every frame (dev)"},
#endif
};
const uint16_t Console::COMMANDS_COUNT = sizeof(COMMANDS) / sizeof(COMMANDS[0]);

Console::Console(Stream &io) : _io(io) {}

void Console::begin(uint8_t taskPriority, uint8_t taskCore) {
  BaseType_t status = xTaskCreatePinnedToCore(
    taskEntry,
    "cli_handler",
    TASK_STACK,
    this,
    taskPriority,
    &_task,
    taskCore
  );
  if (status != pdPASS) {
    LOG_E(TAG, "Unable to create CLI handler task. CLI won't be launched!");
    return;
  }
}

void Console::setSensor(drivers::PresenceSensor &sensor) {
  _sensor = &sensor;
}

void Console::notifyRx() {
  if (!_task) {
    // do nothing in case task is not started
    return;
  }

  xTaskNotifyGive(_task);
}

void Console::taskEntry(void *arg) {
  static_cast<Console *>(arg)->task();
}

void Console::task() {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    while(_io.available()) {
      bool completed = feed(_io.read());

      if (completed) {
        dispatch(_line);
        reset();
      }
    }
  }
}

bool Console::feed(char c) {
  bool isEol = c == '\r' || c == '\n';

  if (isEol) {
    if (_overflow) {
      // end of the too long line: answer once, start a new line
      _overflow = false;
      Log::out("ERR line too long, max %u chars", LINE_LEN - 1);
      reset();
      return false;
    }

    if (_len > 0) {
      _line[_len] = '\0';
      return true;
    }

    return false;
  }

  if (_overflow) {
    return false;  // drop the rest of the too long line
  }

  if (_len == LINE_LEN - 1) {
    _overflow = true;
    return false;
  }

  _line[_len++] = c;

  return false;
}

void Console::reset() {
  _line[0] = '\0';
  _len = 0;
}

void Console::dispatch(char *line) {
  line = trim(line);
  if (*line == '\0') {
    return;  // only spaces
  }

  LOG_T(TAG, "Command get: %s", line);

  for (size_t i = 0; i < COMMANDS_COUNT; i++) {
    const Command &cmd = COMMANDS[i];
    size_t nameLen = strlen(cmd.name);

    if (matches(line, cmd.name, nameLen)) {
      // the rest after the name; already trimmed at the end, so only the start
      char *args = trim(line + nameLen);
      char *argv[MAX_ARGS];
      ParseError err = ParseError::None;

      uint8_t argc = parseArgs(args, argv, MAX_ARGS, err);
      if (err != ParseError::None) {
        Log::out("ERR Invalid arguments passed for command. Correct usage is:");
        Log::out("%s", cmd.help);
        return;
      }

      (this->*cmd.handler)(argc, argv);
      return;
    }
  }

  Log::out("ERR unknown command, try \"help\"");
}

void Console::cmdHelp(uint8_t argc, char* argv[]) {
  Log::out("Available commands:");
  // one line per command; a line must fit Log::TEXT_LEN
  for (size_t i = 0; i < COMMANDS_COUNT; i++) {
    Log::out("  %-12s %s", COMMANDS[i].name, COMMANDS[i].help);
  }
}

void Console::cmdVersion(uint8_t argc, char* argv[]) {
  // esp_timer is 64 bit, so no wrap after 49 days as with millis()
  uint32_t up = (uint32_t)(esp_timer_get_time() / 1000000ULL);
  esp_reset_reason_t reason = esp_reset_reason();

  Log::out("fw      %s", FW_VERSION);
  Log::out("git     %s", GIT_HASH);
  Log::out("build   %s %s", BUILD_TIME, BUILD_ENV);
  Log::out("uptime  %lud %02lu:%02lu:%02lu", up / 86400, up / 3600 % 24, up / 60 % 60, up % 60);
  Log::out("reset   %d", (int)reason);  // esp_reset_reason_t; name comes with BootInfo (stage 6)
  Log::out("log     level %u, dropped %lu", (unsigned)Log::level(), Log::dropped());
  // later: hw, serial, reboots (stage 6), cfg version (stage 4), proto version (stage 5)
}

void Console::cmdLogDump(uint8_t argc, char* argv[]) {
  int32_t n = 0;
  if (argc > 0) {
    ParseError err = ParseError::None;
    n = parseLong(argv[0], err);
    if (err != ParseError::None
      || argc > 1
      || n < 0
      || n > Log::RING_SIZE
    ) {
      Log::out("ERR range: n must be 0..%u.", Log::RING_SIZE);
      return;
    }
  }

  Log::dump(n);
}

void Console::cmdSensorCalib(uint8_t argc, char* argv[]) {
  if (!_sensor) {
    Log::out("ERR no sensor");
    return;
  }
  if (argc > 0) {
    Log::out("ERR usage: sensor calib");
    return;
  }
  if (_sensor->calibrating()) {
    Log::out("ERR calibration is running");
    return;
  }

  // TODO (app): send a Cmd event; app calls calibrate() and re-applies params on Done.
  // Direct call is safe here: the console task is not the sensor task.
  if (!_sensor->calibrate(SENSOR_CALIB_SCAN_S)) {
    Log::out("ERR sensor did not start calibration, see log");
    return;
  }

  Log::out("OK calibration started, leave the room for %u s", SENSOR_CALIB_SCAN_S);
}

#if BUILD_DEV
void Console::cmdLogLevel(uint8_t argc, char* argv[]) {
  if (argc == 0) {
    Log::out("Log level: %u", (uint8_t)Log::level());
    return;
  }

  ParseError err = ParseError::None;
  int32_t n = parseLong(argv[0], err);
  if (err != ParseError::None
    || argc > 1
    || n < 1
    || n > 5
  ) {
    Log::out("ERR level: n must be 1..5.");
    return;
  }

  Log::setLevel(static_cast<core::LogLevel>(n));
  Log::out("OK Level set.");
}

void Console::cmdSensorRaw(uint8_t argc, char* argv[]) {
  // TODO (app): send a Cmd event; app calls setRawLog(). Then Console has no sensor at all.
  if (!_sensor) {
    Log::out("ERR no sensor");
    return;
  }

  if (argc == 0) {
    Log::out("sensor raw %s", _sensor->rawLog() ? "on" : "off");
    return;
  }

  bool on = false;
  if (argc == 1 && strcmp(argv[0], "on") == 0) {
    on = true;
  } else if (argc == 1 && strcmp(argv[0], "off") == 0) {
    on = false;
  } else {
    Log::out("ERR usage: sensor raw [on|off]");
    return;
  }

  bool was = _sensor->rawLog();
  _sensor->setRawLog(on);
  // raw lines are DEBUG: they need log level >= 4
  Log::out("OK sensor raw %s -> %s", was ? "on" : "off", on ? "on" : "off");
}
#endif

}  // namespace services
