#include "sx1276_radio.h"
#include <Arduino.h>
#include "core/log.h"

namespace drivers {

namespace {
  constexpr const char *TAG = "sx1276";
}  // namespace

Sx1276Radio *Sx1276Radio::_instance = nullptr;

Sx1276Radio::Sx1276Radio(SPIClass &spi, const Sx1276Pins &pins, const LoraPhy &phy)
  : _spi(spi), _pins(pins), _phy(phy),
    _module(pins.cs, pins.dio0, pins.rst, RADIOLIB_NC, spi),
    _chip(&_module)
{
  _instance = this;
}

bool Sx1276Radio::begin() {
  _ready = false;

  if (!_spiStarted) {
    // Before RadioLib: its spiBegin() calls spi.begin() without pins, which does nothing on a started bus.
    _spi.begin(_pins.sck, _pins.miso, _pins.mosi, _pins.cs);
    _spiStarted = true;
  }

  ConfigLoRa_t config;
  config.frequency       = _phy.freqMhz;
  config.bandwidth       = _phy.bwKhz;
  config.spreadingFactor = _phy.sf;
  config.codingRate      = _phy.cr;
  config.syncWord        = _phy.syncWord;
  config.power           = _phy.txPowerDbm;
  config.preambleLength  = _phy.preamble;

  int16_t state = _chip.begin(config);
  if (state != RADIOLIB_ERR_NONE) {
    LOG_E(TAG, "begin failed: %d", state);
    return false;
  }

  // CRC is on after begin(); the header is explicit by default, set it anyway: the frame has no length field.
  state = _chip.explicitHeader();
  if (state != RADIOLIB_ERR_NONE) {
    LOG_E(TAG, "explicit header failed: %d", state);
    return false;
  }

  _chip.setPacketSentAction(onDio0);

  state = _chip.sleep();
  if (state != RADIOLIB_ERR_NONE) {
    LOG_E(TAG, "sleep failed: %d", state);
    return false;
  }

  _ready = true;
  LOG_I(TAG, "ready: %.1f MHz, BW %.0f kHz, SF%u, CR 4/%u, sync 0x%02X, %d dBm",
        _phy.freqMhz, _phy.bwKhz, _phy.sf, _phy.cr, _phy.syncWord, _phy.txPowerDbm);
  return true;
}

uint8_t Sx1276Radio::chipVersion() {
  if (!_spiStarted) {
    return 0;
  }
  int16_t v = _chip.getChipVersion();
  return (v < 0) ? 0 : (uint8_t)v;
}

RadioOpRc Sx1276Radio::setTxPower(int8_t dbm) {
  if (!_ready) {
    return RadioOpRc::NotReady;
  }
  return rc(_chip.setOutputPower(dbm));
}

RadioOpRc Sx1276Radio::scanChannel() {
  if (!_ready) {
    return RadioOpRc::NotReady;
  }

  RadioOpRc r = rc(_chip.startChannelScan());
  if (r != RadioOpRc::Ok) {
    return r;
  }

  // DIO0 = "CAD done". The ISR also fires (stale notify for the TX wait, see Radio::setIrqTask()).
  uint32_t start = millis();
  while (!digitalRead(_pins.dio0)) {
    if (millis() - start > CAD_TIMEOUT_MS) {
      LOG_E(TAG, "CAD timeout");
      _chip.standby();
      return RadioOpRc::Error;
    }
    vTaskDelay(1);
  }

  int16_t result = _chip.getChannelScanResult();
  _chip.standby();
  return (result == RADIOLIB_PREAMBLE_DETECTED) ? RadioOpRc::ChannelBusy : RadioOpRc::Ok;
}

RadioOpRc Sx1276Radio::startTransmit(const uint8_t *data, size_t len) {
  if (!_ready) {
    return RadioOpRc::NotReady;
  }
  return rc(_chip.startTransmit(data, len));
}

RadioOpRc Sx1276Radio::finishTransmit() {
  if (!_ready) {
    return RadioOpRc::NotReady;
  }
  return rc(_chip.finishTransmit());
}

RadioOpRc Sx1276Radio::sleep() {
  if (!_ready) {
    return RadioOpRc::NotReady;
  }
  return rc(_chip.sleep());
}

uint32_t Sx1276Radio::timeOnAirUs(size_t len) {
  // Pure calculation from the PHY registers: valid also before the first TX.
  return _ready ? (uint32_t)_chip.getTimeOnAir(len) : 0;
}

void Sx1276Radio::setIrqTask(TaskHandle_t task) {
  _irqTask = task;
}

void IRAM_ATTR Sx1276Radio::onDio0() {
  Sx1276Radio *self = _instance;
  if (!self || !self->_irqTask) {
    return;
  }
  BaseType_t woken = pdFALSE;
  vTaskNotifyGiveFromISR(self->_irqTask, &woken);
  portYIELD_FROM_ISR(woken);
}

RadioOpRc Sx1276Radio::rc(int16_t radioLibState) {
  if (radioLibState == RADIOLIB_ERR_NONE) {
    return RadioOpRc::Ok;
  }
  LOG_E(TAG, "RadioLib error %d", radioLibState);
  return RadioOpRc::Error;
}

}  // namespace drivers
