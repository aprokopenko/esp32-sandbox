#include <Arduino.h>
#include <SPI.h>
#include "config.h"
#include "version.h"
#include "event.h"
#include "watchdog.h"
#include "core/log.h"
#include "drivers/presence/ld2410s.h"
#include "drivers/storage/nvs_store.h"
#include "drivers/radio/sx1276_radio.h"
#include "drivers/power/adc_battery.h"
#include "services/ota.h"
#include "services/boot_info.h"
#include "services/config_store.h"
#include "services/sensor_setup.h"
#include "services/self_test.h"
#include "services/link.h"
#include "services/console.h"
#include "app/app.h"

// Arduino core hook (weak in esp32-hal-misc.c). Without it initArduino() marks a PENDING_VERIFY
// image valid at once, and rollback never happens. OtaVerifier confirms the image instead.
// extern "C": the weak one is a C symbol; a C++ name would not replace it (and gets dropped unused).
extern "C" bool verifyRollbackLater() { return true; }

static constexpr const char* TAG = "main";

void setup() {
  Serial.setTxBufferSize(1024);
  Serial.begin(115200);

  Serial.printf("\n============ SETUP BEGIN ===========\n");

  core::Log::begin(Serial, (core::LogLevel)LOG_DEFAULT_LEVEL);
  LOG_I(TAG, "FW %s (%s) %s", FW_VERSION, GIT_HASH, BUILD_TIME);

  // NVS first: boot info and config live there.
  static drivers::NvsStore nvs;
  if (!nvs.begin()) {
    LOG_E(TAG, "nvs not ready, config from defaults");  // config.load() -> StoreError -> POST nvs bit
  }
  static services::Ota ota(nvs);
  static services::BootInfo bootInfo(nvs, ota);  // ota.checkBoot() inside
  bootInfo.begin();

  // Config before any task reads it.
  static services::ConfigStore config(nvs);
  services::ConfigLoadRc cfgRc = config.load();  // logs itself

  // Before any watched task starts.
  watchdog::begin();

  static app::EventBus bus;
  if (!bus.begin(EVENT_QUEUE_LEN)) {
    LOG_E(TAG, "unable to create the event queue");
    abort();
  }

  // Radio: a failed radio is not fatal, the node runs without it (POST radio bit).
  static drivers::Sx1276Radio radio(SPI,
                                    {SCK_PIN, MISO_PIN, MOSI_PIN, CS0_PIN, DIO0_PIN, NRST_PIN},
                                    {LORA_FREQ_MHZ, LORA_BW_KHZ, LORA_SF, LORA_CR, LORA_SYNC_WORD,
                                     LORA_PREAMBLE, LORA_TX_POWER_DBM});
  bool radioOk = false;
  for (uint8_t i = 0; i < RADIO_INIT_TRIES && !radioOk; i++) {
    radioOk = radio.begin();
    if (!radioOk) {
      delay(100);
    }
  }
  if (!radioOk) {
    LOG_E(TAG, "radio not ready after %u tries: no radio", RADIO_INIT_TRIES);
  }

  static drivers::AdcBattery battery(VBAT_PIN, 2);
  battery.begin();

  // Link object only: its task starts after the POST (then it owns the radio).
  static services::Link link(radio, nvs, bootInfo.devId());
  link.setEvents(bus.queue());

  static drivers::Ld2410s sensor(Serial1, UART1_RX_PIN, UART1_TX_PIN, SENS_ISR_PIN);
  static services::SensorSetup sensorSetup(sensor, nvs);
  static services::SelfTest selfTest(battery, sensor, radio, drivers::Sx1276Radio::CHIP_VERSION);

  static app::PresenceReporter reporter(link, bus);
  static app::HealthMonitor health(battery, selfTest, bootInfo, link, bus);
  static app::OtaVerifier verifier(ota, bus);
  static services::OtaAp otaAp(ota, bootInfo.devId());
  otaAp.setEvents(bus.queue());
  // Sensor callbacks -> bus; before sensor.begin()
  static app::App app(sensor, config, sensorSetup, link, otaAp, reporter, health, verifier, bus);
  if (!sensor.begin()) {
    LOG_E(TAG, "sensor begin failed");  // the POST sensor row tells the same with a ping
  }

  selfTest.setConfigResult(cfgRc);
  selfTest.scan();  // logs itself; app reads mask() at start

  if (!link.begin()) {
    abort();
  }

  config.setEvents(bus.queue());
  if (!app.begin()) {
    abort();
  }

  static services::Console ctrl(Serial);
  ctrl.setEvents(bus.queue());
  ctrl.setConfig(config);
  ctrl.setBootInfo(bootInfo);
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
