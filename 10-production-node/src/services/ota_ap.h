#pragma once
#include <stdint.h>
#include <IPAddress.h>
#include <WebServer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include "event.h"
#include "ota.h"

namespace services {

enum class OtaApStartRc : uint8_t {
  Ok,
  AlreadyOn,   // the AP runs already (the timeout starts again)
  BadIp,       // 0.0.0.0, broadcast, multicast
  WifiError,   // softAP / softAPConfig failed
  TaskError,   // no memory for the task
};

// OTA transport: Wi-Fi SoftAP "PRS-<dev id>-OTA" (no password) + web server with one page.
// GET  /        the upload page (a string in flash)
// POST /update  multipart/form-data, one file field: streamed into Ota chunk by chunk, never whole in RAM
// Own task while the AP is on: handleClient() + a short delay. Not in the TWDT: esp_ota_begin()
// and flash writes block for a long time.
// Ends the AP after IDLE_TIMEOUT_MS without a request, or after a good upload (before the reboot).
// Success goes to app as OtaDone (val = new git): app reboots.
// A failed upload is only logged here (ERROR + the reason) and answered on the page: no event,
// no ALERT. Whoever started `ota ap` is at the serial console. The AP stays on for a new try.
class OtaAp {
public:
  OtaAp(Ota &ota, uint16_t devId);

  // OtaDone to app. Call before start().
  void setEvents(QueueHandle_t events);

  // From app (OtaApStart). Starts Wi-Fi in this call (a few 100 ms), then the task.
  OtaApStartRc start(IPAddress ip);
  // From app. The task stops the server and Wi-Fi and ends itself.
  void stop();
  bool running() const { return _task != nullptr; }

  // "PRS-1A2B-OTA". Valid after the constructor.
  const char *ssid() const { return _ssid; }

private:
  static constexpr uint32_t TASK_STACK = 6144;  // TODO: measure
  static constexpr uint8_t TASK_PRIO = 2;
  static constexpr uint8_t TASK_CORE = 1;
  static constexpr uint32_t LOOP_DELAY_MS = 2;
  static constexpr uint32_t IDLE_TIMEOUT_MS = 5 * 60 * 1000;
  static constexpr uint16_t HTTP_PORT = 80;

  static const char PAGE[];  // the HTML, in flash

  Ota &_ota;
  WebServer _server;
  QueueHandle_t _events = nullptr;
  TaskHandle_t _task = nullptr;
  char _ssid[16] = {};
  volatile bool _stopReq = false;
  bool _serverInitialized = false;
  uint32_t _lastActivityMs = 0;
  // Result of the upload now, from the chunk callback to the "request done" handler.
  OtaRc _uploadRc = OtaRc::NotStarted;

  static void taskEntry(void *arg);
  void task();
  // A half upload aborted, the server and Wi-Fi off. In the task only.
  void shutdown();

  void initServer();

  // Web handlers: they run inside handleClient(), so in this task.
  void handlePage();
  // Called by WebServer for every part of the file: START, WRITE (<= HTTP_UPLOAD_BUFLEN bytes), END / ABORTED.
  void handleUploadChunk();
  // Called once after the whole request (also when the upload failed): the answer, OtaDone on success.
  // Not called after ABORTED: handleUploadChunk() logs that case itself.
  void handleUploadDone();

  void post(EventType_t type, int32_t val);
};

}  // namespace services
