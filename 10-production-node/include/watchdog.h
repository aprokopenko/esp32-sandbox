#pragma once
#include <esp_task_wdt.h>
#include <esp_err.h>
#include "config.h"

// Task watchdog (TWDT), the same as in 09-watchdog.
// A task that must be watched calls esp_task_wdt_add(nullptr) at its start
// and esp_task_wdt_reset() in its loop, at least every WATCHDOG_TIMEOUT_MS.
// Watched in phase 1: app, sensor, link (see IMPLEMENTATION.md, Tasks).

namespace watchdog {

inline void begin() {
  static esp_task_wdt_config_t cfg = {
    .timeout_ms = WATCHDOG_TIMEOUT_MS,
    .idle_core_mask = (1 << 0) | (1 << 1),
    .trigger_panic = true,
  };

  if (esp_task_wdt_status(nullptr) == ESP_ERR_INVALID_STATE) {
    // not running yet
    ESP_ERROR_CHECK(esp_task_wdt_init(&cfg));
  } else {
    ESP_ERROR_CHECK(esp_task_wdt_reconfigure(&cfg));
  }
}

}  // namespace watchdog
