#include <Arduino.h>
#include "config.h"
#include "version.h"
#include "core/log.h"

void setup() {
  Serial.setTxBufferSize(1024);
  Serial.begin(115200);

  log_i("\n============ SETUP BEGIN ===========\n");

  log_i("FW %s (%s) FROM %s", FW_VERSION, GIT_HASH, BUILD_TIME);

  core::Log::begin(Serial, (core::LogLevel)LOG_COMPILE_LEVEL);

  LOG_I("main", "hello %s", "world");
  LOG_D("main", "some debug msg");

  // TODO: your setup
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, HIGH);

  log_i("\n============ SETUP COMPLETED ===========\n");
  vTaskDelete(nullptr);
}

void loop() {}
