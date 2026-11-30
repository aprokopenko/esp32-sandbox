#include <Arduino.h>
#include "config.h"
#include "version.h"
#include "core/log.h"
#include "services/console.h"

static constexpr const char* TAG = "main";

void setup() {
  Serial.setTxBufferSize(1024);
  Serial.begin(115200);

  Serial.printf("\n============ SETUP BEGIN ===========\n");

  // TODO: replace with BootInfo later.
  log_i("FW %s (%s) FROM %s", FW_VERSION, GIT_HASH, BUILD_TIME);

  core::Log::begin(Serial, (core::LogLevel)LOG_DEFAULT_LEVEL);

  static services::Console ctrl(Serial);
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
