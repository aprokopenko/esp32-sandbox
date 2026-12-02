#pragma once
#include <stdint.h>
#include <SPI.h>
#include <RadioLib.h>
#include "radio.h"

namespace drivers {

// LoRa modulation settings. Copied in the constructor, never changed at runtime:
// a new value = save it, reboot (not planned yet; now the values come from config.h).
// Never changed over the radio: the link is one way, a wrong remote change cannot be undone.
// Note: SF / BW change the time on air. Check the duty cycle (PROTOCOL.md, section 7) before a change.
// Fixed in begin(), not here: explicit header, LoRa CRC on.
struct LoraPhy {
  float freqMhz;
  float bwKhz;
  uint8_t sf;
  uint8_t cr;         // 5 = 4/5
  uint8_t syncWord;
  uint16_t preamble;
  int8_t txPowerDbm;  // start value; Link sets tx_power_dbm from the config later
};

struct Sx1276Pins {
  uint8_t sck;
  uint8_t miso;
  uint8_t mosi;
  uint8_t cs;
  uint8_t dio0;  // TX done / CAD done
  uint8_t rst;
};

// SX1276 through RadioLib on a TTGO LoRa32 v2.1.
// No own task: every call runs in the caller task (link). Only the DIO0 interrupt is async.
// Note: DIO0 also rises on "CAD done": scanChannel() leaves a stale notify (see Radio::setIrqTask()).
// Only one instance: the RadioLib ISR callback has no context argument, so it goes through _instance.
class Sx1276Radio : public Radio {
public:
  static constexpr uint8_t CHIP_VERSION = 0x12;  // RegVersion of SX1276/77/78/79 (POST)

  Sx1276Radio(SPIClass &spi, const Sx1276Pins &pins, const LoraPhy &phy);

  // SPI.begin() with our pins (first call only), chip.begin() with _phy, sync word, CRC on,
  // setPacketSentAction(onDio0), sleep(). Logs the RadioLib error code on fail.
  bool begin() override;
  uint8_t chipVersion() override;  // register 0x42 (RegVersion)
  RadioOpRc setTxPower(int8_t dbm) override;
  // Not RadioLib scanChannel(): it waits for DIO0 without a timeout and reads "busy" from DIO1 (not wired).
  // Here: startChannelScan() -> wait DIO0 up to CAD_TIMEOUT_MS -> busy flag from the IRQ register.
  RadioOpRc scanChannel() override;
  RadioOpRc startTransmit(const uint8_t *data, size_t len) override;
  RadioOpRc finishTransmit() override;
  RadioOpRc sleep() override;
  uint32_t timeOnAirUs(size_t len) override;
  void setIrqTask(TaskHandle_t task) override;

private:
  static constexpr uint32_t CAD_TIMEOUT_MS = 20;  // CAD takes ~1 ms at SF7/BW250

  SPIClass &_spi;
  const Sx1276Pins _pins;
  const LoraPhy _phy;
  Module _module;
  SX1276 _chip;
  volatile TaskHandle_t _irqTask = nullptr;
  bool _ready = false;     // false: every call returns NotReady
  bool _spiStarted = false;

  static Sx1276Radio *_instance;
  static void IRAM_ATTR onDio0();  // vTaskNotifyGiveFromISR(_instance->_irqTask)

  static RadioOpRc rc(int16_t radioLibState);  // RADIOLIB_ERR_NONE -> Ok, ... ; logs others
};

}  // namespace drivers
