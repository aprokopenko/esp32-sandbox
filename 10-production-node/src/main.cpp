#include <Arduino.h>
#include "config.h"
#include "version.h"
#include "event.h"
#include "watchdog.h"
#include "core/log.h"
#include "drivers/ld2410s.h"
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

  // Before any watched task starts.
  watchdog::begin();

  QueueHandle_t events = xQueueCreate(EVENT_QUEUE_LEN, sizeof(Event));
  if (!events) {
    LOG_E(TAG, "unable to create the event queue");
    abort();
  }

  static drivers::Ld2410s sensor(Serial1, UART1_RX_PIN, UART1_TX_PIN, SENS_ISR_PIN);
  static app::App app(sensor, events);  // sensor callbacks -> events; before sensor.begin()
  sensor.begin();                       // stage 6: result goes to the POST mask

  // TODO (stage 4): from ConfigStore.
  static const app::AppSettings settings;
  if (!app.begin(settings)) {
    abort();
  }

  static services::Console ctrl(Serial);
  ctrl.setEvents(events);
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
