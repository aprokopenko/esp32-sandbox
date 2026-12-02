#pragma once
#include <stdint.h>
#include <stddef.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace drivers {

enum class RadioOpRc : uint8_t {
  Ok,
  ChannelBusy,  // scanChannel() only: somebody sends on the channel
  NotReady,     // begin() failed or was not called
  Error,        // chip / SPI error (the implementation logs the details)
};

// Packet radio, TX only. Knows nothing about frames, SEQ or retries: that is Link.
// Modulation settings (frequency, ...) are not part of this interface: the implementation gets them
// in its constructor and keeps them until a reboot.
// Not thread safe: one task (link) owns it after setup().
class Radio {
public:
  virtual ~Radio() = default;

  // Init with the modulation settings, then sleep(). Can be called again to re-init after a TX timeout.
  virtual bool begin() = 0;

  // Chip version register. 0 = no answer. For POST (stage 6).
  virtual uint8_t chipVersion() = 0;

  virtual RadioOpRc setTxPower(int8_t dbm) = 0;

  // Listen before talk. Blocks for a short time (LoRa CAD: ~1 ms at SF7/BW250). Ok = channel free.
  virtual RadioOpRc scanChannel() = 0;

  // Starts TX and returns at once. "TX done" comes as a task notify to the task from setIrqTask().
  virtual RadioOpRc startTransmit(const uint8_t *data, size_t len) = 0;
  // After TX done or a timeout: clears the IRQ flags, radio to standby.
  virtual RadioOpRc finishTransmit() = 0;

  virtual RadioOpRc sleep() = 0;

  // Time on air of a packet of len bytes with the settings in use.
  virtual uint32_t timeOnAirUs(size_t len) = 0;

  // The task that gets xTaskNotifyGive() on "TX done". Set before begin().
  // A notify can also come after scanChannel(): clear it before startTransmit().
  virtual void setIrqTask(TaskHandle_t task) = 0;
};

}  // namespace drivers
