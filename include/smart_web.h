#pragma once

#include <Arduino.h>
#include "esp_http_server.h"
#include "stream_server.h"

static httpd_handle_t statusHttpd = nullptr;
static SemaphoreHandle_t lcdMutex = nullptr;
static String lcdLine1 = "NORMAL | ARM:OFF";
static String lcdLine2 = "System Ready";
static bool lcdAlarm = false;

inline void updateLcdStatus(const String& l1, const String& l2, bool alarmOn = false) {
    if (!lcdMutex) lcdMutex = xSemaphoreCreateMutex();
    if (lcdMutex && xSemaphoreTake(lcdMutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        lcdLine1 = l1;
        lcdLine2 = l2;
        lcdAlarm = alarmOn;
        xSemaphoreGive(lcdMutex);
    }
}

static esp_err_t smartIndexHandler(httpd_req_t* req) {
    static const char* html = R"rawliteral(
<!DOCTYPE html>
<html>
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>ESP32 Smart Security</title>
<style>
  body { font-family: monospace; background: #111; color: #eee; text-align: center; margin: 20px; }
  .lcd { display: inline-block; background: #1b3b1a; color: #9eff96; border: 4px solid #444;
         border-radius: 6px; padding: 12px 18px; margin: 12px auto; text-align: left;
         font-size: 20px; line-height: 1.5; min-width: 280px; box-shadow: 0 0 12px #000; }
  .lcd.alarm { background: #4a1212; color: #ffb3b3; border-color: #a33; }
  img { max-width: 100%; border: 2px solid #444; border-radius: 6px; margin-top: 10px; }
</style>
</head>
<body>
  <h2>ESP32-S3 Smart Security</h2>
  <div id="lcd" class="lcd">
    <div id="l1">NORMAL | ARM:OFF</div>
    <div id="l2">System Ready</div>
  </div>
  <div><img id="cam" /></div>
<script>
const cam = document.getElementById('cam');
const streamUrl = () => 'http://' + location.hostname + ':81/stream?t=' + Date.now();
cam.src = streamUrl();
cam.onerror = () => setTimeout(() => { cam.src = streamUrl(); }, 2000);

let wasOffline = false;
setInterval(async () => {
  try {
    const r = await fetch('/status');
    const d = await r.json();
    document.getElementById('l1').textContent = d.line1;
    document.getElementById('l2').textContent = d.line2;
    document.getElementById('lcd').className = d.alarm ? 'lcd alarm' : 'lcd';
    if (wasOffline) {
      wasOffline = false;
      cam.src = streamUrl();
    }
  } catch (e) {
    wasOffline = true;
  }
}, 1000);
</script>
</body>
</html>
)rawliteral";
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, html, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t statusHandler(httpd_req_t* req) {
    String l1 = "NORMAL | ARM:OFF", l2 = "System Ready";
    bool al = false;
    if (lcdMutex && xSemaphoreTake(lcdMutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        l1 = lcdLine1;
        l2 = lcdLine2;
        al = lcdAlarm;
        xSemaphoreGive(lcdMutex);
    }
    String json = "{\"line1\":\"" + l1 + "\",\"line2\":\"" + l2 + "\",\"alarm\":" + (al ? "true" : "false") + "}";
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, json.c_str(), json.length());
}

inline void startSmartWebServer() {
    httpd_config_t webCfg = HTTPD_DEFAULT_CONFIG();
    webCfg.server_port = 80;
    webCfg.ctrl_port = 32768;
    if (httpd_start(&statusHttpd, &webCfg) == ESP_OK) {
        httpd_uri_t indexUri = { .uri = "/", .method = HTTP_GET, .handler = smartIndexHandler, .user_ctx = nullptr };
        httpd_register_uri_handler(statusHttpd, &indexUri);

        httpd_uri_t statusUri = { .uri = "/status", .method = HTTP_GET, .handler = statusHandler, .user_ctx = nullptr };
        httpd_register_uri_handler(statusHttpd, &statusUri);
    }

    httpd_config_t streamCfg = HTTPD_DEFAULT_CONFIG();
    streamCfg.server_port = 81;
    streamCfg.ctrl_port = 32769;
    if (httpd_start(&streamHttpd, &streamCfg) == ESP_OK) {
        httpd_uri_t streamUri = { .uri = "/stream", .method = HTTP_GET, .handler = streamHandler, .user_ctx = nullptr };
        httpd_register_uri_handler(streamHttpd, &streamUri);
    }
}
