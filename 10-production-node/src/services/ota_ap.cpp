#include "ota_ap.h"
#include <Arduino.h>
#include <WiFi.h>
#include "core/log.h"
#include "version.h"

namespace services {

using services::OtaRc;

namespace {
  constexpr const char *TAG = "ota";

  // 0.0.0.0, broadcast, multicast: not an address for the AP itself.
  bool isHostIp(const IPAddress &ip) {
    uint32_t raw = (uint32_t)ip;
    uint8_t first = raw & 0xFF;  // IPAddress keeps the first octet in the low byte
    return raw != 0 && raw != 0xFFFFFFFF && !(first >= 224 && first <= 239);
  }

  void wifiOff() {
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_OFF);
  }
}  // namespace

// No JS: a plain form. Without enctype the browser sends the file name only.
const char OtaAp::PAGE[] = "<html><head><title>OTA Firmware Upload</title>\
<meta name='viewport' content='width=device-width,initial-scale=1'>\
<style>\
body{font:18px sans-serif;max-width:420px;margin:40px auto;padding:0 16px;text-align:center}\
input{display:block;width:100%;margin:12px 0;font-size:18px}\
</style></head><body> \
<p align='left'>Select firmware .ota file and submit to start the update.</p> \
<p align='left'>Current firmware version is:<br> <b>{FW_VERSION}</b></p> \
<form method='POST' action='/update' enctype='multipart/form-data'>\
  <input type='file' name='fw' accept='.ota' required>\
  <input type='submit' value='Submit'> \
</form></body></html>";

OtaAp::OtaAp(Ota &ota, uint16_t devId) : _ota(ota), _server(HTTP_PORT) {
  // The same id as SRC in the radio frames.
  snprintf(_ssid, sizeof(_ssid), "PRS-%04X-OTA", devId);
}

void OtaAp::setEvents(QueueHandle_t events) {
  _events = events;
}

OtaApStartRc OtaAp::start(IPAddress ip) {
  if (_task) {
    _lastActivityMs = millis();  // the timeout starts again
    return OtaApStartRc::AlreadyOn;
  }

  if (!isHostIp(ip)) {
    return OtaApStartRc::BadIp;
  }

  WiFi.mode(WIFI_AP);
  if (!WiFi.softAP(_ssid)) {
    LOG_E(TAG, "softAP failed");
    wifiOff();
    return OtaApStartRc::WifiError;
  }
  if (!WiFi.softAPConfig(ip, ip, IPAddress(255, 255, 255, 0))) {
    LOG_E(TAG, "softAPConfig failed");
    wifiOff();
    return OtaApStartRc::WifiError;
  }

  initServer();

  // small reset
  _stopReq = false;
  _uploadRc = OtaRc::NotStarted;
  _lastActivityMs = millis();

  BaseType_t rc = xTaskCreatePinnedToCore(
    taskEntry,
    "ota_ap",
    TASK_STACK,
    this,
    TASK_PRIO,
    &_task,
    TASK_CORE
  );

  if (rc != pdPASS) {
    LOG_E(TAG, "unable to create the ota_ap task");
    _task = nullptr;
    wifiOff();
    return OtaApStartRc::TaskError;
  }

  LOG_I(TAG, "AP %s at %s, off after %lu min idle", _ssid, ip.toString().c_str(),
        (unsigned long)(IDLE_TIMEOUT_MS / 60000));
  return OtaApStartRc::Ok;
}

void OtaAp::stop() {
  _stopReq = true;
}

void OtaAp::taskEntry(void *arg) {
  static_cast<OtaAp *>(arg)->task();
}

// Not in the TWDT: esp_ota_* calls and slow clients block for seconds.
void OtaAp::task() {
  _server.begin();

  for (;;) {
    _server.handleClient();  // a running upload stays inside this call until the file ends

    if (_stopReq) break;

    if (!_ota.active() && (millis() - _lastActivityMs) > IDLE_TIMEOUT_MS) {
      LOG_I(TAG, "AP idle, off");
      break;
    }

    vTaskDelay(pdMS_TO_TICKS(LOOP_DELAY_MS));  // the idle task is in the TWDT
  }

  shutdown();

  _task = nullptr;  // before vTaskDelete: running() is false from now
  vTaskDelete(nullptr);
}

void OtaAp::shutdown() {
  _ota.abort();  // an upload left half done; does nothing when none runs
  _server.stop();
  wifiOff();
  LOG_I(TAG, "AP off");
}

// on() adds a handler on each call: the routes are registered once, begin() runs on each start.
void OtaAp::initServer() {
  if (_serverInitialized) {
    return;
  }

  _server.on("/", HTTP_GET, [this]() { handlePage(); });
  _server.on("/update", HTTP_POST, [this]() { handleUploadDone(); }, [this]() { handleUploadChunk(); });

  _server.enableDelay(false);
  _serverInitialized = true;
}

void OtaAp::handlePage() {
  _lastActivityMs = millis();

  String out(PAGE);
  out.replace("{FW_VERSION}", FW_VERSION);

  _server.send(200, "text/html", out);
}

// Ota logs its own errors (with the reason): no second log line for the same error here.
void OtaAp::handleUploadChunk() {
  _lastActivityMs = millis();

  HTTPUpload &up = _server.upload();

  // START and ABORTED before the "failed already" check: they reset the state of the last upload.
  switch (up.status) {
    case UPLOAD_FILE_START:
      LOG_I(TAG, "upload %s", up.filename.c_str());
      _uploadRc = _stopReq ? OtaRc::Busy : _ota.begin();  // stopping: the boot slot may be switched
      return;

    case UPLOAD_FILE_ABORTED:
      LOG_E(TAG, "upload aborted: client gone");
      _ota.abort();
      _uploadRc = OtaRc::NotStarted;  // handleUploadDone() is not called after this
      return;

    default:
      break;
  }

  // After an error the browser still sends the rest: ignore it, the answer comes at the end.
  if (_uploadRc != OtaRc::Ok) {
    return;
  }

  if (up.status == UPLOAD_FILE_WRITE) {
    _uploadRc = _ota.write(up.buf, up.currentSize);
  } else if (up.status == UPLOAD_FILE_END) {
    // No write here: the last bytes came in the WRITE call just before (currentSize still has them).
    _uploadRc = _ota.end();
  }
}

void OtaAp::handleUploadDone() {
  OtaRc rc = _uploadRc;
  _uploadRc = OtaRc::NotStarted;  // the next upload starts clean

  if (rc == OtaRc::NotStarted) {
    _server.send(400, "text/plain", "Firmware file is required.");
    return;
  }
  if (rc != OtaRc::Ok) {
    _server.send(400, "text/plain", Ota::rcName(rc));
    return;
  }

  _server.send(200, "text/plain", "OK, rebooting");
  _stopReq = true;  // no new upload into the switched slot
  post(EventType_t::OtaDone, (int32_t)_ota.header().git);  // after send(): app reboots
}

void OtaAp::post(EventType_t type, int32_t val) {
  // No OtaDone = no reboot: the new slot is set already, a reboot by hand starts it.
  if (!_events) {
    LOG_E(TAG, "no event queue, reboot by hand");
    return;
  }

  Event e = {type, millis(), val};
  if (xQueueSend(_events, &e, 0) != pdTRUE) {
    LOG_E(TAG, "event queue full, reboot by hand");
  }
}

}  // namespace services
