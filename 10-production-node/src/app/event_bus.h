#pragma once
#include <stdint.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include "event.h"

namespace app {

// The app event queue: owns it, counts drops. Shared by App and its modules.
// post() is for producers in other tasks (sensor callbacks, timer callbacks): never blocks.
// Services outside app (Console, ConfigStore, Link) get the raw queue() and send to it.
// Later: receive with a callback here (one receiver: the app task), App only handles events.
class EventBus {
public:
  // Creates the queue. In setup(), before anybody posts or asks for queue(). false: no memory.
  bool begin(uint8_t length);

  // For services that send Event themselves. nullptr before begin().
  QueueHandle_t queue() const { return _queue; }

  // Never blocks. Queue full -> the event is dropped and counted.
  void post(EventType_t type, uint32_t tMs, int32_t val);

  // Drops since start: the queue was full (app too slow or stuck).
  uint32_t dropped() const { return _dropped; }

private:
  QueueHandle_t _queue = nullptr;
  volatile uint32_t _dropped = 0;
};

}  // namespace app
