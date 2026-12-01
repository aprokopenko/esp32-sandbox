#pragma once
#include <stdint.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <freertos/timers.h>
#include "event.h"
#include "drivers/presence_sensor.h"
#include "presence_stats.h"

namespace app {

// Settings app needs. Stage 4: they come from ConfigStore, ConfigChanged updates them.
struct AppSettings {
  uint16_t reportPeriodS = 10;
  uint8_t sensorLostS = 5;          // stage 6: SENSOR_LOST
  uint16_t calibScanS = 120;
  drivers::SensorParams sensor = {8, 10, 20};
};

// Everything that changes at runtime. Only the app task reads and writes it.
struct DeviceState {
  PresenceStats stats;
  uint32_t lastFrameMs = 0;         // sensor monitoring (stage 6)
  bool reportActive = false;        // report timer runs
  bool calibrating = false;         // no REPORT while the module does auto threshold
};

// The only owner of DeviceState. Own task: waits on the event queue, one event at a time.
// Order in setup():
//   1. App app(sensor, events)  -- sets the sensor callbacks; before sensor.begin()
//   2. sensor.begin()
//   3. app.begin(settings)       -- timer + task; the task applies the sensor params first
class App {
public:
  App(drivers::PresenceSensor &sensor, QueueHandle_t events);

  bool begin(const AppSettings &settings);

  // Drops since start: the queue was full (app too slow or stuck).
  uint32_t dropped() const { return _dropped; }

private:
  static constexpr uint32_t TASK_STACK = 4096;  // TODO: measure
  static constexpr uint8_t TASK_PRIO = 3;
  static constexpr uint8_t TASK_CORE = 1;
  // Max wait on the queue: the task must feed the TWDT also when no events come (sensor silent).
  static constexpr uint32_t QUEUE_WAIT_MS = 1000;

  drivers::PresenceSensor &_sensor;
  QueueHandle_t _events;
  TaskHandle_t _task = nullptr;
  TimerHandle_t _reportTimer = nullptr;
  AppSettings _settings;
  DeviceState _state;
  volatile uint32_t _dropped = 0;    // written by producers (other tasks)

  // Producers: from the sensor task (callbacks) and the timer task. Never block.
  void post(EventType_t type, uint32_t tMs, int32_t val);
  static void reportTimerCb(TimerHandle_t timer);

  static void taskEntry(void *arg);
  void task();                       // TWDT add; apply sensor params; loop: queue (QUEUE_WAIT_MS) -> process, feed TWDT
  void process(const Event &e);

  void onSensorFrame(const Event &e);
  void onSensorCalib(const Event &e);
  void onReportTimer(const Event &e);
  void onCmd(const Event &e);

  void startReport(uint32_t nowMs);  // first presence: new period, timer on
  void stopReport();                 // a full period without presence: timer off
  void sendReport(const PresenceReport &r);  // stage 3: log line; stage 5: Link
  void applySensor();                // stage 4: only when different from NVS sens/applied
};

}  // namespace app
