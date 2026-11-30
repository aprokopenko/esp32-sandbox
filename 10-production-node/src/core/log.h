#pragma once
#include <stdint.h>
#include <stdarg.h>
#include <Print.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

// Compile-time cut: records above this level are not compiled at all.
// dev: 5 (TRACE), prod: 3 (INFO). Set with -D LOG_COMPILE_LEVEL in platformio.ini.
#ifndef LOG_COMPILE_LEVEL
#define LOG_COMPILE_LEVEL 5
#endif

namespace core {

enum class LogLevel : uint8_t {
  Off = 0,
  Error = 1,
  Warn = 2,
  Info = 3,
  Debug = 4,
  Trace = 5,
  Out = 6,  // console answer: never filtered, no level prefix
};

// All members are static: one log for the whole firmware, the macros below call it from any task.
class Log {
public:
  static constexpr uint16_t TEXT_LEN = 64;
  static constexpr uint16_t RING_SIZE = 64;  // records

  struct Record {
    uint32_t t_ms;
    LogLevel lvl;
    char tag[16];          // "sens", "link", ... + '\0'
    char text[TEXT_LEN];
  };

  // ring, log task.
  static void begin(Print& serial, LogLevel runtimeLevel, uint8_t taskPriority = 1, uint8_t taskCore = 1);

  static void setLevel(LogLevel lvl);
  static LogLevel level();

  // Formats at the call, puts one record into the ring, wakes the log task. Not from an ISR.
  static void write(LogLevel lvl, const char *tag, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
  static void vwrite(LogLevel lvl, const char *tag, const char *fmt, va_list args);

  // Console answer: same stream, no level filter.
  static void out(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

  // Asks the log task to print the last n records again (n = 0: all in the ring).
  static void dump(uint16_t n);

  // Records lost because the ring was full before the log task printed them.
  static uint32_t dropped();

private:
  static constexpr uint32_t TASK_STACK = 8192; // TODO: adjust

  static inline Record _ring[RING_SIZE];
  static inline Print *_serial = nullptr;
  static inline uint32_t _head = 0;      // next logged record position (counts up forever, index = _head % RING_SIZE)
  static inline uint32_t _printed = 0;   // next record to print
  static inline uint32_t _dropped = 0;
  static inline LogLevel _level = LogLevel::Info;
  static inline portMUX_TYPE _lock = portMUX_INITIALIZER_UNLOCKED;  // short critical section around _head / _printed
  static inline TaskHandle_t _task = nullptr;
  static inline volatile int32_t _dumpRequest = -1;

  static void taskEntry(void *arg);
  static void task();                          // waits on a notify, prints new records
  static void printRecord(const Record &r);    // the only place that writes to Serial
  static void printDump(uint16_t n);
  static void printDropped(uint32_t lost, uint32_t total);
  static void readSlot(uint32_t pos, Record &out);  // copy of _ring[pos % RING_SIZE] under lock
  static const char *levelName(LogLevel lvl);
};

}  // namespace core

#define LOG_E(tag, fmt, ...) core::Log::write(core::LogLevel::Error, tag, fmt, ##__VA_ARGS__)
#define LOG_W(tag, fmt, ...) core::Log::write(core::LogLevel::Warn, tag, fmt, ##__VA_ARGS__)

#if LOG_COMPILE_LEVEL >= 3
#define LOG_I(tag, fmt, ...) core::Log::write(core::LogLevel::Info, tag, fmt, ##__VA_ARGS__)
#else
#define LOG_I(tag, fmt, ...) do {} while (0)
#endif

#if LOG_COMPILE_LEVEL >= 4
#define LOG_D(tag, fmt, ...) core::Log::write(core::LogLevel::Debug, tag, fmt, ##__VA_ARGS__)
#else
#define LOG_D(tag, fmt, ...) do {} while (0)
#endif

#if LOG_COMPILE_LEVEL >= 5
#define LOG_T(tag, fmt, ...) core::Log::write(core::LogLevel::Trace, tag, fmt, ##__VA_ARGS__)
#else
#define LOG_T(tag, fmt, ...) do {} while (0)
#endif
