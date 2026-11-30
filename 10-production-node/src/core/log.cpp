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
  uint32_t reportedDropped = 0;  // the _dropped value we already told about

  for (;;) {
    while (_printed != _head) {
      // copy printed object under lock and increment _printed
      vPortEnterCritical(&_lock);
      Record &slot = _ring[_printed % RING_SIZE]; // alias
      r = slot;
      _printed++;
      uint32_t dropped = _dropped;  // read together with the record: the gap is right before it
      vPortExitCritical(&_lock);

      if (dropped != reportedDropped) {
        printDropped(dropped - reportedDropped, dropped);
        reportedDropped = dropped;
      }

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

// Not in the ring: printed at the place of the gap, so it is not in a later dump.
void Log::printDropped(uint32_t lost, uint32_t total) {
  _serial->printf("[%10lu][%s][log]: %lu records dropped (total %lu)\n",
                  millis(), levelName(LogLevel::Warn), lost, total);
}

void Log::readSlot(uint32_t pos, Record &out) {
  vPortEnterCritical(&_lock);
  out = _ring[pos % RING_SIZE];
  vPortExitCritical(&_lock);
}

void Log::printDump(uint16_t n) {
  Record r;

  vPortEnterCritical(&_lock);
  uint32_t head = _head;
  vPortExitCritical(&_lock);

  // positions head-available .. head-1 hold valid records
  uint32_t available = std::min<uint32_t>(head, RING_SIZE);
  if (n == 0) {
    n = RING_SIZE;
  }

  // 1. walk back from the newest record until n log records (not console answers) are found
  uint32_t start = head;
  uint16_t found = 0;
  while (found < n && head - start < available) {
    start--;
    readSlot(start, r);
    if (r.lvl != LogLevel::Out) {
      found++;
    }
  }

  // 2. print them oldest first
  _serial->printf("===== log dump: last %u records =====\n", found);
  for (uint32_t pos = start; pos != head; pos++) {
    readSlot(pos, r);
    if (r.lvl == LogLevel::Out) {
      continue;  // skip console answers
    }
    printRecord(r);
  }
  _serial->printf("===== log dump: end =====\n");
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
