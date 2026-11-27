#include <Arduino.h>
#include "config.h"
#include "version.h"

void setup() {
  Serial.begin(115200);

  log_i("\n============ SETUP BEGIN ===========\n");

  log_i("FW %s (%s) FROM %s", FW_VERSION, GIT_HASH, BUILD_TIME);

  // TODO: your setup
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, HIGH);

  log_i("\n============ SETUP COMPLETED ===========\n");
  vTaskDelete(nullptr);
}

void loop() {}
