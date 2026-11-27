#include <Arduino.h>
#include "config.h"

void setup() {
  // TODO: your setup
  pinMode(LED_PIN, OUTPUT);
  digitalWrite(LED_PIN, HIGH);
}

void loop() {
  // TODO: your loop
  vTaskDelay(portMAX_DELAY);
}
