#include <Arduino.h>
#include "config.h"
#include "version.h"
#include "event.h"
#include "watchdog.h"
#include "core/log.h"
#include "drivers/presence/ld2410s.h"
#include "drivers/storage/nvs_store.h"
#include "drivers/radio/sx1276_radio.h"
#include "services/link.h"
#include <SPI.h>
#include <esp_mac.h>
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

  // Radio: a failed radio is not fatal, the node runs without it (stage 6: POST radio bit).
  static drivers::Sx1276Radio radio(SPI,
                                    {SCK_PIN, MISO_PIN, MOSI_PIN, CS0_PIN, DIO0_PIN, NRST_PIN},
                                    {LORA_FREQ_MHZ, LORA_BW_KHZ, LORA_SF, LORA_CR, LORA_SYNC_WORD,
                                     LORA_PREAMBLE, LORA_TX_POWER_DBM});
  bool radioOk = false;
  for (uint8_t i = 0; i < RADIO_INIT_TRIES && !radioOk; i++) {
    radioOk = radio.begin();
    if(!radioOk) {
      delay(100);
    }
  }
  if (!radioOk) {
    LOG_E(TAG, "radio not ready after %u tries: no radio", RADIO_INIT_TRIES);
  }

  // Device id: 2 low bytes of the MAC (TODO: NVS "ident" first, in BootInfo).
  uint8_t mac[6] = {};
  esp_efuse_mac_get_default(mac);
  uint16_t src = (uint16_t)(mac[4] << 8 | mac[5]);

  static services::Link link(radio, nvs, src);
  link.setEvents(events);
  if (!link.begin()) {
    abort();
  }

  static drivers::Ld2410s sensor(Serial1, UART1_RX_PIN, UART1_TX_PIN, SENS_ISR_PIN);
  static services::SensorSetup sensorSetup(sensor, nvs);
  static app::App app(sensor, config, sensorSetup, link, events);  // sensor callbacks -> events; before sensor.begin()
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
