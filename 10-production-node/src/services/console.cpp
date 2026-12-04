#include "console.h"
#include <Arduino.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <IPAddress.h>
#include "config.h"  // OTA_AP_DEFAULT_IP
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
  {"config get", &Console::cmdConfigGet, "all settings with limits"},
  {"config set", &Console::cmdConfigSet, "config set <name> <value>"},
  {"config reset", &Console::cmdConfigReset, "defaults of this firmware"},
  {"self-test", &Console::cmdSelfTest, "power + sensor again, HEALTH"},
  {"ota ap", &Console::cmdOtaAp, "ota ap [ip]: Wi-Fi AP + upload page, 5 min"},
#if BUILD_DEV
  {"post fail", &Console::cmdPostFail, "post fail <0..3>: bit fails until reboot (dev)"},
  {"sensor raw", &Console::cmdSensorRaw, "sensor raw [on|off]: log every frame (dev)"},
  {"config ver", &Console::cmdConfigVer, "config ver <n>: cfg_version in NVS (dev)"},
  {"config stress", &Console::cmdConfigStress, "config stress [n]: n saves, test 5A (dev)"},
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

void Console::setEvents(QueueHandle_t events) {
  _events = events;
}

void Console::setConfig(ConfigStore &config) {
  _config = &config;
}

void Console::setBootInfo(const BootInfo &bootInfo) {
  _bootInfo = &bootInfo;
}

bool Console::sendCmd(CmdId id, uint16_t arg) {
  return sendEvent(EventType_t::Cmd, ((int32_t)id << 16) | arg);
}

bool Console::sendEvent(EventType_t type, int32_t val) {
  if (!_events) {
    Log::out("ERR app not initialized");
    return false;
  }

  Event e = {type, millis(), val};
  if (xQueueSend(_events, &e, 0) != pdTRUE) {
    Log::out("ERR app busy, try again");
    return false;
  }

  return true;  // app gives the answer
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
  uint32_t up = BootInfo::uptimeS();

  Log::out("fw      %s", FW_VERSION);
  Log::out("git     %s", GIT_HASH);
  Log::out("build   %s %s", BUILD_TIME, BUILD_ENV);
  Log::out("uptime  %lud %02lu:%02lu:%02lu", up / 86400, up / 3600 % 24, up / 60 % 60, up % 60);
  if (_bootInfo) {
    Log::out("reset   %s (%d)", BootInfo::reasonName(_bootInfo->resetReason()), (int)_bootInfo->resetReason());
    Log::out("boot    %u", _bootInfo->bootCount());
    Log::out("dev id  0x%04X", _bootInfo->devId());
    if (_bootInfo->otaState() == OtaBootState::RolledBack) {
      Log::out("ota     rolled back (failed %08lx)", (unsigned long)_bootInfo->otaFailedGit());
    } else {
      Log::out("ota     %s", Ota::bootStateName(_bootInfo->otaState()));
    }
  }
  Log::out("log     level %u, dropped %lu", (unsigned)Log::level(), Log::dropped());
  if (_config) {
    Log::out("config  v%u (stored v%u)", CFG_VERSION, _config->storedVersion());
  }
}

void Console::cmdSelfTest(uint8_t argc, char* argv[]) {
  if (argc > 0) {
    Log::out("ERR usage: self-test");
    return;
  }

  sendCmd(CmdId::SelfTest);
}

void Console::cmdOtaAp(uint8_t argc, char* argv[]) {
  if (argc > 1) {
    Log::out("ERR usage: ota ap [ip]");
    return;
  }

  IPAddress ip;
  if (!ip.fromString(argc == 1 ? argv[0] : OTA_AP_DEFAULT_IP)) {
    Log::out("ERR ip: %s is not an IPv4 address", argv[0]);
    return;
  }

  // The rest (broadcast, multicast) is checked by OtaAp: it owns the rules for its network.
  uint32_t raw = (uint32_t)ip;
  if (raw == 0) {
    Log::out("ERR ip: 0.0.0.0 is not allowed");
    return;
  }

  sendEvent(EventType_t::OtaApStart, (int32_t)raw);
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
  if (argc > 0) {
    Log::out("ERR usage: sensor calib");
    return;
  }

  sendCmd(CmdId::SensorCalib);
}

void Console::cmdConfigGet(uint8_t argc, char* argv[]) {
  if (!_config) {
    Log::out("ERR no config");
    return;
  }

  Config cfg = _config->get();  // one copy: all lines from the same moment
  for (uint8_t i = 0; i < ConfigStore::FIELDS_COUNT; i++) {
    const ConfigField &f = ConfigStore::FIELDS[i];
    Log::out("%-18s %ld (%ld..%ld, def %ld)", f.name, (long)ConfigStore::value(cfg, f),
             (long)f.min, (long)f.max, (long)f.def);
  }
}

void Console::cmdConfigSet(uint8_t argc, char* argv[]) {
  if (!_config) {
    Log::out("ERR no config");
    return;
  }
  if (argc != 2) {
    Log::out("ERR usage: config set <name> <value>");
    return;
  }

  int32_t oldVal = 0;
  int32_t newVal = 0;
  ConfigSetRc rc = _config->set(argv[0], argv[1], oldVal, newVal);
  const ConfigField *f = ConfigStore::find(argv[0]);

  switch (rc) {
    case ConfigSetRc::Ok:
      // app applies it after the ConfigChanged event, and logs it
      Log::out("OK %s %ld -> %ld (saved)", argv[0], (long)oldVal, (long)newVal);
      break;
    case ConfigSetRc::Same:
      Log::out("OK %s already %ld", argv[0], (long)newVal);
      break;
    case ConfigSetRc::Unknown:
      Log::out("ERR unknown setting %s, see config get", argv[0]);
      break;
    case ConfigSetRc::NotNumber:
      Log::out("ERR value: %s is not a number", argv[1]);
      break;
    case ConfigSetRc::Range:
      Log::out("ERR range: %s must be %ld..%ld", argv[0], (long)f->min, (long)f->max);
      break;
    case ConfigSetRc::StoreError:
      Log::out("ERR save failed, old value kept");
      break;
  }
}

void Console::cmdConfigReset(uint8_t argc, char* argv[]) {
  if (!_config) {
    Log::out("ERR no config");
    return;
  }
  if (argc > 0) {
    Log::out("ERR usage: config reset");
    return;
  }

  if (_config->reset()) {
    Log::out("OK defaults saved");
  } else {
    Log::out("ERR save failed, old values kept");
  }
}

#if BUILD_DEV
void Console::cmdSensorRaw(uint8_t argc, char* argv[]) {
  uint16_t arg = 0;
  if (argc == 0) {
    arg = CMD_ARG_QUERY;
  } else if (argc == 1 && strcmp(argv[0], "on") == 0) {
    arg = 1;
  } else if (argc == 1 && strcmp(argv[0], "off") == 0) {
    arg = 0;
  } else {
    Log::out("ERR usage: sensor raw [on|off]");
    return;
  }

  sendCmd(CmdId::SensorRaw, arg);
}

void Console::cmdPostFail(uint8_t argc, char* argv[]) {
  ParseError err = ParseError::None;
  int32_t bit = argc == 1 ? parseLong(argv[0], err) : -1;
  if (argc != 1 || err != ParseError::None || bit < 0 || bit > 3) {
    Log::out("ERR usage: post fail <0..3>");
    return;
  }

  sendCmd(CmdId::PostFail, (uint16_t)bit);
}

void Console::cmdConfigVer(uint8_t argc, char* argv[]) {
  if (!_config) {
    Log::out("ERR no config");
    return;
  }

  ParseError err = ParseError::None;
  int32_t n = argc == 1 ? parseLong(argv[0], err) : 0;
  if (argc != 1 || err != ParseError::None || n < 1 || n > 0xFFFF) {
    Log::out("ERR usage: config ver <1..65535>");
    return;
  }

  if (_config->writeVersion((uint16_t)n)) {
    Log::out("OK cfg_version %ld written, reboot to load", (long)n);
  } else {
    Log::out("ERR save failed");
  }
}

void Console::cmdConfigStress(uint8_t argc, char* argv[]) {
  constexpr int32_t STRESS_DEFAULT = 500;
  constexpr int32_t STRESS_MAX = 10000;

  if (!_config) {
    Log::out("ERR no config");
    return;
  }

  int32_t n = STRESS_DEFAULT;
  if (argc > 0) {
    ParseError err = ParseError::None;
    n = parseLong(argv[0], err);
    if (argc > 1 || err != ParseError::None || n < 1 || n > STRESS_MAX) {
      Log::out("ERR usage: config stress [1..%ld]", (long)STRESS_MAX);
      return;
    }
  }

  // The console does not answer other commands until the loop ends.
  Log::out("OK %ld saves, cut the power now", (long)n);
  _config->stress((uint16_t)n);
  Log::out("OK stress done, config get to check");
}
#endif

}  // namespace services
