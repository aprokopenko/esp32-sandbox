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

// Node health: POST and fault masks, sensor monitoring, HEALTH and the ALERTs about faults
// (IMPLEMENTATION.md, "Sensor monitoring", "Self-test"). Owns the check timer (always on).
// App task only (all methods), except the timer callback, which only posts CheckTimer.
//
// Alerts it sends: SENSOR_LOST / SENSOR_OK (once per change), POST_FAIL (critical POST bit).
class HealthMonitor {
public:
  HealthMonitor(drivers::Battery &battery, services::SelfTest &selfTest, const services::BootInfo &bootInfo,
                services::Link &link, EventBus &bus);

  // Creates the timer (stopped). false: no timer.
  bool begin(const HealthSettings &s);

  // App task start: lastFrame = now (a full sensorLostS from now), FAULT_CFG_DEFAULTS from SelfTest,
  // POST result -> HEALTH (+ ALERT), timer on.
  void start(uint32_t nowMs);

  // From App on ConfigChanged. Check period -> timer (always on, restart from now is ok).
  // A saved config change also clears FAULT_CFG_DEFAULTS: the config in flash is valid now.
  void setSettings(const HealthSettings &s);
  void configSaved();

  // SensorFrame or SensorCalib: the sensor is alive. Was lost -> SENSOR_OK.
  void onSensorAlive(uint32_t tMs);

  // CheckTimer: checkSensor(); HEALTH when healthPeriodMin is due.
  void onTimer(uint32_t tMs);

  // Also from App on ReportTimer: while somebody is present the delay is <= report period.
  // No frame for sensorLostS -> FAULT_SENSOR_LOST, ERROR line, ALERT SENSOR_LOST (once).
  void checkSensor(uint32_t nowMs);

  void onTxDone();                         // counter; clears FAULT_RADIO
  void onTxFailed(services::LinkTxRc rc);  // counter; Timeout / RadioError -> FAULT_RADIO

  // `self-test`: quickCheck() -> HEALTH (+ ALERT). Returns the mask for the console answer.
  uint16_t selfTest(uint32_t nowMs);
#if BUILD_DEV
  // `post fail <bit>`: forceFail(bit), then as selfTest().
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

  // Frames again: clear the bit, INFO line, ALERT SENSOR_OK (arg: s it was lost).
  void sensorOk(uint32_t nowMs);
  // postMask = mask, HEALTH, ALERT POST_FAIL when (mask & SelfTest::CRITICAL).
  void reportPost(uint16_t mask, uint32_t nowMs);
  // HealthPayload from BootInfo, masks, battery.read().mv, CFG_VERSION -> _link.sendHealth().
  void sendHealth(uint32_t nowMs);
};

}  // namespace app
