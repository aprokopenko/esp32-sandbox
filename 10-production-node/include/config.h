#pragma once
#include <stdint.h>

// ttgo lora
constexpr uint8_t LED_PIN = 25;
constexpr uint8_t UART1_RX_PIN = 36;
constexpr uint8_t UART1_TX_PIN = 14;
constexpr uint8_t SENS_ISR_PIN = 34;


constexpr uint8_t SCK_PIN = 5;
constexpr uint8_t MISO_PIN = 19;
constexpr uint8_t MOSI_PIN = 27;
constexpr uint8_t CS0_PIN = 18;
constexpr uint8_t DIO0_PIN = 26;
constexpr uint8_t NRST_PIN = 23;

// System
constexpr uint32_t WATCHDOG_TIMEOUT_MS = 5000;  // > the longest blocking call in a watched task (sensor apply ~2.5 s)
constexpr uint8_t EVENT_QUEUE_LEN = 16;          // sensor frames come at 2 Hz
