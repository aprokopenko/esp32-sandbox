#pragma once
#include <stdint.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "event.h"
#include "drivers/presence/presence_sensor.h"
#include "services/config_store.h"
#include "services/sensor_setup.h"
#include "services/link.h"
#include "event_bus.h"
#include "presence_reporter.h"
#include "health_monitor.h"

namespace app {

// Settings app needs, made from services::Config by settingsFrom().
// The values here are only placeholders: every field except calibScanS comes from the config.
struct AppSettings {
  uint16_t reportPeriodS = 10;
  uint16_t checkPeriodS = 60;
  uint16_t healthPeriodMin = 15;
  uint8_t sensorLostS = 5;
  uint16_t calibScanS = 120;        // not a config field
  int8_t txPowerDbm = 14;
  uint8_t logLevel = 3;
  drivers::SensorParams sensor = {8, 10, 20};
};

// The event loop. Own task: waits on the queue, one event at a time, and routes it to the modules:
//   PresenceReporter  presence periods, report timer, REPORT
//   HealthMonitor     POST / fault masks, sensor monitoring, check timer, HEALTH, ALERTs
// App itself keeps: settings (ConfigChanged -> each module), commands, sensor params and calibration.
// All modules run in this task: they own their state, no locks. They do not know each other:
// every link between them is in process().
//
// Order in setup():
//   1. nvs.begin(), bootInfo.begin(), config.load() -> rc
//   2. bus.begin(EVENT_QUEUE_LEN)
//   3. radio.begin() (RADIO_INIT_TRIES), battery.begin()
//   4. Link link(radio, nvs, bootInfo.devId()), link.setEvents(bus.queue())   -- no begin() yet
//   5. PresenceReporter reporter(link, bus); HealthMonitor health(..., bus)
//   6. App app(sensor, config, sensorSetup, link, reporter, health, bus) -- sensor callbacks; before sensor.begin()
//   7. sensor.begin()
//   8. selfTest.setConfigResult(rc), selfTest.scan()   -- the radio is still free here
//   9. link.begin()                -- from now on the link task owns the radio
//  10. config.setEvents(bus.queue())
//  11. app.begin()                -- settings from config, modules begin(), task.
//                                     The task at start: sensor params sync, health.start().
// app decides WHEN the sensor params are written; SensorSetup decides IF a write is needed.
class App {
public:
  App(drivers::PresenceSensor &sensor, services::ConfigStore &config, services::SensorSetup &sensorSetup,
      services::Link &link, PresenceReporter &reporter, HealthMonitor &health, EventBus &bus);

  bool begin();

private:
  static constexpr uint32_t TASK_STACK = 4096;  // TODO: measure
  static constexpr uint8_t TASK_PRIO = 3;
  static constexpr uint8_t TASK_CORE = 1;
  // Max wait on the queue: the task must feed the TWDT also when no events come (sensor silent).
  static constexpr uint32_t QUEUE_WAIT_MS = 1000;

  drivers::PresenceSensor &_sensor;
  services::ConfigStore &_config;
  services::SensorSetup &_sensorSetup;
  services::Link &_link;
  PresenceReporter &_reporter;
  HealthMonitor &_health;
  EventBus &_bus;
  TaskHandle_t _task = nullptr;
  AppSettings _settings;

  static void taskEntry(void *arg);
  // TWDT add; sensor params sync; health.start(); loop: queue (QUEUE_WAIT_MS) -> process, feed TWDT,
  // log new drops.
  void task();
  void process(const Event &e);      // the routing table: a switch, a few calls per event

  // Running -> reporter.pause(); Done -> sensorSetup.calibrationDone(), reporter.resume();
  // Failed -> ERROR line, reporter.resume().
  void onSensorCalib(const Event &e);
  // SensorCalib / SensorRaw: here. SelfTest / PostFail: health, answer with the mask.
  void onCmd(const Event &e);
  // Compare all settings, give each module its part: report period -> reporter,
  // HealthSettings -> health (+ configSaved()), sensor params -> sensorSetup, tx power -> link,
  // log level -> Log.
  void onConfigChanged(const Event &e);

  static AppSettings settingsFrom(const services::Config &cfg);
  static HealthSettings healthFrom(const AppSettings &s);
};

}  // namespace app
