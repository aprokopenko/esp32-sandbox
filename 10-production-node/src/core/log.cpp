#include "log.h"
#include <Arduino.h>
#include <algorithm>

namespace core {

void Log::begin(Print &serial, LogLevel runtimeLevel, uint8_t taskPriority, uint8_t taskCore) {
  _serial = &serial;
  _level = runtimeLevel;

  BaseType_t status = xTaskCreatePinnedToCore(
    taskEntry,
    "log_printer",
    TASK_STACK,
    nullptr, // args
    taskPriority,
    &_task,
    taskCore
  );

  if (status != pdPASS) {
    log_e("Unable to create main Log printer task. Terminating!");
    abort();
  }
}

void Log::setLevel(LogLevel lvl) {
  _level = lvl;
}

LogLevel Log::level() {
  return _level;
}

void Log::write(LogLevel lvl, const char *tag, const char *fmt, ...) {
  va_list args;
  va_start(args, fmt);
  vwrite(lvl, tag, fmt, args);
  va_end(args);
}

void Log::vwrite(LogLevel lvl, const char *tag, const char *fmt, va_list args) {
  if (xPortInIsrContext()) return;   // no logging from an ISR

  // runtime log filter, Out never filtered
  if (lvl > _level && lvl != LogLevel::Out) {
    return;
  }

  // format text
  Record r = Record{
    .t_ms = millis(),
    .lvl = lvl,
  };
  strlcpy(r.tag, tag, sizeof(r.tag));
  vsnprintf(r.text, sizeof(r.text), fmt, args);

  // under lock write new ring element
  vPortEnterCritical(&_lock);
  if (_head - _printed >= RING_SIZE) {
    _dropped++;
    _printed++;
  }

  // create new entry
  _ring[_head % RING_SIZE] = r;

  _head++;
  vPortExitCritical(&_lock);

  if (_task) {
    xTaskNotifyGive(_task);
  }
}

void Log::out(const char *fmt, ...) {
  va_list args;
  va_start(args, fmt);
  vwrite(LogLevel::Out, "", fmt, args);
  va_end(args);
}

void Log::dump(uint16_t n) {
  _dumpRequest = (int32_t) n;

  if (_task) {
    xTaskNotifyGive(_task);
  }
}

uint32_t Log::dropped() {
  return _dropped;
}

void Log::taskEntry(void *arg) {
  task();
}

void Log::task() {
  Record r;

  for (;;) {
    while (_printed != _head) {
      // copy printed object under lock and increment _printed
      vPortEnterCritical(&_lock);
      Record &slot = _ring[_printed % RING_SIZE]; // alias
      r = slot;
      _printed++;
      vPortExitCritical(&_lock);

      printRecord(r);
    }

    if (_dumpRequest >= 0) {
      printDump(_dumpRequest);
      _dumpRequest = -1;
    }

    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
  }
}

void Log::printRecord(const Record &r) {
  if (r.lvl == LogLevel::Out) {
    _serial->write(r.text);
    _serial->write("\n");
    return;
  }

  _serial->printf("[%10lu][%s][%s]: %s\n", r.t_ms, levelName(r.lvl), r.tag, r.text);
}

void Log::printDump(uint16_t n) {
  Record r;
  uint32_t head = _head;

  if (n == 0) {
    n = RING_SIZE;
  }
  n = (uint16_t) std::min((uint32_t)n, head > RING_SIZE ? RING_SIZE : head);

  _serial->printf("\n===== LOG: Dump last %u records =====\n", n);

  for (uint16_t i = n; i > 0; i--) {
    size_t index = (head - i) % RING_SIZE;
    vPortEnterCritical(&_lock);
    r = _ring[index];
    vPortExitCritical(&_lock);

    if (r.lvl == LogLevel::Out) {
      // skip console answers
      continue;
    }

    printRecord(r);
  }
}

const char *Log::levelName(LogLevel lvl) {
  switch (lvl) {
    case LogLevel::Error:
      return "E";
    case LogLevel::Warn:
      return "W";
    case LogLevel::Info:
      return "I";
    case LogLevel::Debug:
      return "D";
    case LogLevel::Trace:
      return "T";

    default:
      return "?";
  }
}

}  // namespace core
