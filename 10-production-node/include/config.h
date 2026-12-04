#pragma once
#include <stdint.h>

// ttgo lora
constexpr uint8_t LED_PIN = 25;
constexpr uint8_t UART1_RX_PIN = 36;
constexpr uint8_t UART1_TX_PIN = 14;
constexpr uint8_t SENS_ISR_PIN = 34;
constexpr uint8_t VBAT_PIN = 35;             // battery through a 100k/100k divider (TTGO LoRa32 v2.1)

constexpr uint8_t SCK_PIN = 5;
constexpr uint8_t MISO_PIN = 19;
constexpr uint8_t MOSI_PIN = 27;
constexpr uint8_t CS0_PIN = 18;
constexpr uint8_t DIO0_PIN = 26;
constexpr uint8_t NRST_PIN = 23;

// LoRa PHY. Fixed until a reboot. Never changed over the radio: the link is one way.
// If you change SF/BW, check the duty cycle again.
constexpr float LORA_FREQ_MHZ = 868.3f;      // EU sub-band 868.0..868.6, 1 % duty cycle
constexpr float LORA_BW_KHZ = 250.0f;
constexpr uint8_t LORA_SF = 7;
constexpr uint8_t LORA_CR = 5;               // 4/5
constexpr uint8_t LORA_SYNC_WORD = 0x22;     // private network
constexpr uint16_t LORA_PREAMBLE = 8;
constexpr int8_t LORA_TX_POWER_DBM = 14;     // until the config is applied (tx_power_dbm)
constexpr uint8_t RADIO_INIT_TRIES = 3;      // then the node runs without radio

// System
constexpr uint32_t WATCHDOG_TIMEOUT_MS = 5000;  // > the longest blocking call in a watched task (sensor apply ~2.5 s)
constexpr uint8_t EVENT_QUEUE_LEN = 16;          // sensor frames come at 2 Hz

// OTA
constexpr const char *OTA_HW_ID = "TTGO-LORA32-V21";
constexpr const char *OTA_AP_DEFAULT_IP = "192.168.4.1";
constexpr uint32_t OTA_VERIFY_MS = 60000;        // a new image must run this long without problems, else rollback
