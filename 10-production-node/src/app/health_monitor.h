#pragma once
#include <stdint.h>
#include <freertos/FreeRTOS.h>
#include <freertos/timers.h>
#include "version.h"  // BUILD_DEV
#include "drivers/power/battery.h"
#include "services/boot_info.h"
#include "services/self_test.h"
#include "services/link.h"
#include "event_bus.h"

namespace app {

struct HealthSettings {
  uint16_t checkPeriodS;
  uint16_t healthPeriodMin;
  uint8_t sensorLostS;
};

// Node health: POST and fault masks, sensor monitoring, HEALTH and the ALERTs about faults.
// Owns the check timer (always on).
// App task only (all methods), except the timer callback, which only posts CheckTimer.
//
// Alerts it sends: SENSOR_LOST / SENSOR_OK (once per change), POST_FAIL (critical POST bit).
class HealthMonitor {
public:
  HealthMonitor(drivers::Battery &battery, services::SelfTest &selfTest, const services::BootInfo &bootInfo,
                services::Link &link, EventBus &bus);

  // Creates the timer (stopped). false: no timer.
  bool begin(const HealthSettings &s);

  // At the app task start: HEALTH with the POST result, timer on.
  // The sensor gets a full sensorLostS from now, not from 0.
  // Update state from BootInfo: Verifying -> FAULT_OTA_PENDING in this HEALTH.
  void start(uint32_t nowMs);

  // The new image is confirmed: FAULT_OTA_PENDING is cleared (seen in the next HEALTH).
  void otaConfirmed();

  // POST mask of the last run (boot or `self-test`).
  uint16_t postMask() const { return _postMask; }
  // Faults now (proto::FAULT_*).
  uint16_t faultMask() const { return _faultMask; }

  void setSettings(const HealthSettings &s);
  // A saved config change: the config in flash is valid now, FAULT_CFG_DEFAULTS is cleared.
  void configSaved();

  // A frame or a calibration progress frame.
  void onSensorAlive(uint32_t tMs);

  void onTimer(uint32_t tMs);

  // Also from App on ReportTimer: while somebody is present the delay is <= report period.
  void checkSensor(uint32_t nowMs);

  void onTxDone();
  void onTxFailed(services::LinkTxRc rc);  // ChannelBusy is not a fault

  // Returns the mask for the console answer.
  uint16_t selfTest(uint32_t nowMs);
#if BUILD_DEV
  uint16_t postFail(uint8_t bit, uint32_t nowMs);
#endif

private:
  drivers::Battery &_battery;
  services::SelfTest &_selfTest;
  const services::BootInfo &_bootInfo;
  services::Link &_link;
  EventBus &_bus;
  TimerHandle_t _timer = nullptr;
  HealthSettings _settings = {};

  uint32_t _lastFrameMs = 0;
  bool _sensorLost = false;
  uint32_t _lostAtMs = 0;        // last frame before the loss: SENSOR_OK arg
  uint16_t _postMask = 0;
  uint16_t _faultMask = 0;       // proto::FAULT_*
  uint32_t _lastHealthMs = 0;
  uint32_t _txDone = 0;
  uint32_t _txFailed = 0;

  static void timerCb(TimerHandle_t timer);  // timer task: only post

  void sensorOk(uint32_t nowMs);
  // The same path at start and after `self-test` / `post fail`.
  void reportPost(uint16_t mask, uint32_t nowMs);
  void sendHealth(uint32_t nowMs);
};

}  // namespace app
