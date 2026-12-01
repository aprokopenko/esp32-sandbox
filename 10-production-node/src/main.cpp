#include <Arduino.h>
#include "config.h"
#include "version.h"
#include "core/log.h"
#include "drivers/ld2410s.h"
#include "services/console.h"

static constexpr const char* TAG = "main";

// TODO (stage 4): from ConfigStore, write only when different from NVS sens/applied.
static constexpr drivers::SensorParams SENSOR_PARAMS = {
  8,   // sensor_max_gate
  10,  // sensor_delay_s
  20,  // sensor_rate_dhz (2 Hz)
};

void setup() {
  Serial.setTxBufferSize(1024);
  Serial.begin(115200);

  Serial.printf("\n============ SETUP BEGIN ===========\n");

  // TODO: replace with BootInfo later.
  log_i("FW %s (%s) FROM %s", FW_VERSION, GIT_HASH, BUILD_TIME);

  core::Log::begin(Serial, (core::LogLevel)LOG_DEFAULT_LEVEL);

  static drivers::Ld2410s sensor(Serial1, UART1_RX_PIN, UART1_TX_PIN, SENS_ISR_PIN);
  // TODO (app): both callbacks send events to the app queue.
  sensor.onFrame([](const drivers::SensorFrame &f) {
    // stage 2 check: log only presence changes
    static int8_t last = -1;
    if (last != (int8_t)f.present) {
      last = (int8_t)f.present;
      LOG_D(TAG, "presence %s, dist %u cm", f.present ? "yes" : "no", f.dist_cm);
    }
  });
  if (sensor.begin()) {
    sensor.apply(SENSOR_PARAMS);  // TODO (app): after calib Done too
  }

  static services::Console ctrl(Serial);
  ctrl.setSensor(sensor);
  ctrl.begin();
  Serial.onReceive([]() {
    ctrl.notifyRx();
  });

  // Led to highlight boot completed
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, HIGH);

  LOG_I(TAG, "============ SETUP COMPLETED ===========");
  vTaskDelete(nullptr);
}

void loop() {}
