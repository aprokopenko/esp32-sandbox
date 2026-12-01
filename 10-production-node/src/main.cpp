#include <Arduino.h>
#include "config.h"
#include "version.h"
#include "event.h"
#include "watchdog.h"
#include "core/log.h"
#include "drivers/ld2410s.h"
#include "drivers/nvs_store.h"
#include "services/config_store.h"
#include "services/sensor_setup.h"
#include "services/console.h"
#include "app/app.h"

static constexpr const char* TAG = "main";

void setup() {
  Serial.setTxBufferSize(1024);
  Serial.begin(115200);

  Serial.printf("\n============ SETUP BEGIN ===========\n");

  // TODO: replace with BootInfo later.
  log_i("FW %s (%s) FROM %s", FW_VERSION, GIT_HASH, BUILD_TIME);

  core::Log::begin(Serial, (core::LogLevel)LOG_DEFAULT_LEVEL);

  // Config before any task reads it.
  static drivers::NvsStore nvs;
  if (!nvs.begin()) {
    LOG_E(TAG, "nvs not ready, config from defaults");  // stage 6: POST nvs bit
  }
  static services::ConfigStore config(nvs);
  config.load();  // logs itself; stage 6: the result goes to the POST mask

  // Before any watched task starts.
  watchdog::begin();

  QueueHandle_t events = xQueueCreate(EVENT_QUEUE_LEN, sizeof(Event));
  if (!events) {
    LOG_E(TAG, "unable to create the event queue");
    abort();
  }

  static drivers::Ld2410s sensor(Serial1, UART1_RX_PIN, UART1_TX_PIN, SENS_ISR_PIN);
  static services::SensorSetup sensorSetup(sensor, nvs);
  static app::App app(sensor, config, sensorSetup, events);  // sensor callbacks -> events; before sensor.begin()
  sensor.begin();                                            // stage 6: result goes to the POST mask

  config.setEvents(events);
  if (!app.begin()) {
    abort();
  }

  static services::Console ctrl(Serial);
  ctrl.setEvents(events);
  ctrl.setConfig(config);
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
