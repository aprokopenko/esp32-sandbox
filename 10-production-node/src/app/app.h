#pragma once
#include <stdint.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "event.h"
#include "drivers/presence/presence_sensor.h"
#include "services/config_store.h"
#include "services/sensor_setup.h"
#include "services/link.h"
#include "services/ota_ap.h"
#include "event_bus.h"
#include "presence_reporter.h"
#include "health_monitor.h"
#include "ota_verifier.h"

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
//   OtaVerifier       confirm or roll back a new image, verify timer
// App itself keeps: settings (ConfigChanged -> each module), commands, sensor params and calibration,
// the OTA AP start and the reboot after an update.
// All modules run in this task: they own their state, no locks. They do not know each other:
// every link between them is in process().
// app decides WHEN the sensor params are written; SensorSetup decides IF a write is needed.
class App {
public:
  // Sets the sensor callbacks: build it before sensor.begin().
  App(drivers::PresenceSensor &sensor, services::ConfigStore &config, services::SensorSetup &sensorSetup,
      services::Link &link, services::OtaAp &otaAp, PresenceReporter &reporter, HealthMonitor &health,
      OtaVerifier &verifier, EventBus &bus);

  // After link.begin() and selfTest.scan(): the task sends HEALTH with the POST result at once.
  bool begin();

private:
  static constexpr uint32_t TASK_STACK = 4096;  // TODO: measure
  static constexpr uint8_t TASK_PRIO = 3;
  static constexpr uint8_t TASK_CORE = 1;
  // Max wait on the queue: the task must feed the TWDT also when no events come (sensor silent).
  static constexpr uint32_t QUEUE_WAIT_MS = 1000;
  // Before the reboot after an update: the log task prints, the browser gets the answer.
  static constexpr uint32_t OTA_REBOOT_DELAY_MS = 500;

  drivers::PresenceSensor &_sensor;
  services::ConfigStore &_config;
  services::SensorSetup &_sensorSetup;
  services::Link &_link;
  services::OtaAp &_otaAp;
  PresenceReporter &_reporter;
  HealthMonitor &_health;
  OtaVerifier &_verifier;
  EventBus &_bus;
  TaskHandle_t _task = nullptr;
  AppSettings _settings;

  static void taskEntry(void *arg);
  void task();
  void process(const Event &e);

  void onSensorCalib(const Event &e);
  void onCmd(const Event &e);
  // Not while a new image waits for its confirm: the other slot is the way back.
  void onOtaApStart(const Event &e);
  // The boot slot is switched: a short pause for the log and the HTTP answer, then reboot.
  void onOtaDone(const Event &e);
  // Compares all settings with the old ones: the event does not say which field changed after a reset.
  void onConfigChanged(const Event &e);

  static AppSettings settingsFrom(const services::Config &cfg);
  static HealthSettings healthFrom(const AppSettings &s);
};

}  // namespace app
