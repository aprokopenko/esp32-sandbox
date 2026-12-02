#include "event_bus.h"

namespace app {

bool EventBus::begin(uint8_t length) {
  _queue = xQueueCreate(length, sizeof(Event));
  return _queue != nullptr;
}

void EventBus::post(EventType_t type, uint32_t tMs, int32_t val) {
  Event e = {type, tMs, val};
  if (xQueueSend(_queue, &e, 0) != pdTRUE) {
    // No log here: other tasks. App logs the count.
    // Not atomic: two producers at the same moment can lose one count. OK for a diagnostic counter.
    _dropped = _dropped + 1;
  }
}

}  // namespace app
