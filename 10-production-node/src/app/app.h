#pragma once
#include <stdint.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <freertos/timers.h>
#include "event.h"
#include "drivers/presence_sensor.h"
#include "services/config_store.h"
#include "services/sensor_setup.h"
#include "presence_stats.h"

namespace app {

// Settings app needs, made from services::Config by settingsFrom().
// Fields not in Config v1 keep these defaults until Config v2 (stage 7).
struct AppSettings {
  uint16_t reportPeriodS = 10;
  uint8_t sensorLostS = 5;          // stage 6: SENSOR_LOST; config v2
  uint16_t calibScanS = 120;        // not a config field
  drivers::SensorParams sensor = {8, 10, 20};  // config v2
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
//   1. nvs.begin(), config.load()
//   2. App app(sensor, config, sensorSetup, events)  -- sets the sensor callbacks; before sensor.begin()
//   3. sensor.begin()
//   4. config.setEvents(events)
//   5. app.begin()                -- settings from config, timer + task; the task syncs the sensor params first
// app decides WHEN the sensor params are written; SensorSetup decides IF a write is needed.
class App {
public:
  App(drivers::PresenceSensor &sensor, services::ConfigStore &config, services::SensorSetup &sensorSetup,
      QueueHandle_t events);

  bool begin();

  // Drops since start: the queue was full (app too slow or stuck).
  uint32_t dropped() const { return _dropped; }

private:
  static constexpr uint32_t TASK_STACK = 4096;  // TODO: measure
  static constexpr uint8_t TASK_PRIO = 3;
  static constexpr uint8_t TASK_CORE = 1;
  // Max wait on the queue: the task must feed the TWDT also when no events come (sensor silent).
  static constexpr uint32_t QUEUE_WAIT_MS = 1000;

  drivers::PresenceSensor &_sensor;
  services::ConfigStore &_config;
  services::SensorSetup &_sensorSetup;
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
  // New settings from config. Report period → xTimerChangePeriod() (note: it also starts
  // a stopped timer, so stop it again when !reportActive). Sensor params → _sensorSetup.apply().
  void onConfigChanged(const Event &e);

  static AppSettings settingsFrom(const services::Config &cfg);

  void startReport(uint32_t nowMs);  // first presence: new period, timer on
  void stopReport();                 // a full period without presence: timer off
  void sendReport(const PresenceReport &r);  // stage 3: log line; stage 5: Link
};

}  // namespace app
