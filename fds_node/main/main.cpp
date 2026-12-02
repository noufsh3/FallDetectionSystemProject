// main.cpp - ESP32-S3 fall-detection node (ESP-IDF 5.x / 6.x)
//
//   RD-03D radar (UART1, GPIO16/15)  ─┐
//   4 x 50 kg load cells + HX711     ─┼─> fds::Core (tracking, couch reference,
//     under the couch (GPIO4/5)       │    jerk, fall detection)  ──MQTT──> broker
//                                     │                                     ├─> WPF dashboard
//                                     │                                     └─> broker monitor
//                                     └─> publisher dashboard: http://<node IP>/
// All settings are in config.h.
//
// MQTT topics (ROOM = ROOM_NUMBER):
//   fds/room/ROOM/people  live positions in digital-twin metres, 5 Hz        (QoS 0)
//   fds/room/ROOM/status  room status for the dashboard, retained           (QoS 1)
//   fds/room/ROOM/event   fall / left_bed / in_bed / ... events             (QoS 1)
//   fds/room/ROOM/online  "1" / "0" (last will), retained
//   fds/room/ROOM/node    node health: IP, Wi-Fi, radar/scale health, retained
//   fds/room/ROOM/cmd     commands to the node (see handleCommand)
//   fds/room/ROOM/reply   answers to commands
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/uart.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mqtt_client.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "config.h"
#include "fds_core.h"
#include "hx711.h"
#include "publisher_page.h"
#include "rd03d.h"

static const char *TAG = "fds";
static const char *FW_VERSION = "fds_node 1.1";

static const uart_port_t RADAR_UART = UART_NUM_1;
static const int RADAR_BAUD = 256000;

// ---------------------------------------------------------------- state ------
static fds::Core core;
static rd03d::Parser parser;
static HX711Group scale;

static esp_mqtt_client_handle_t mqtt = nullptr;
static volatile bool mqttConnected = false;
static volatile bool onlinePending = false;  // publish "online = 1" from the main loop
static QueueHandle_t cmdQueue = nullptr;     // incoming commands (MQTT or the web page)
struct Cmd { char text[64]; };

// Published topics, indexed so the publisher dashboard can count each one.
enum TopicId { TP_PEOPLE, TP_STATUS, TP_EVENT, TP_ONLINE, TP_NODE, TP_REPLY, TP_RAW, TP_COUNT };
static const char *const TOPIC_SUFFIX[TP_COUNT] = {"people", "status", "event", "online", "node", "reply", "raw"};
static char topicName[TP_COUNT][48];
static char T_CMD[48];

// scale
static int32_t tareRaw = 0;
static float countsPerKg = SCALE_COUNTS_PER_KG;
static int32_t rawHist[5];
static int rawCount = 0;
static int32_t rawMedian = 0;
static int32_t rawLast = 0;                    // sum of the connected HX711 chips
static int32_t cellRaw[HX711Group::N] = {};    // each cell: 1 top left, 2 top right, 3 bottom right, 4 bottom left
static uint32_t cellMs[HX711Group::N] = {};
static bool scaleSeen = false;
static uint32_t scaleLastMs = 0;

// radar health (for the dashboards)
static rd03d::Frame lastRadar = {};
static uint32_t lastRadarMs = 0;
// raw UART diagnostics: tells "nothing arrives" (power / wiring) apart from "bytes but no frames"
static uint32_t uartBytes = 0;
static uint8_t lastBytes[16];
static int lastBytesHead = 0;

static void hexOfLastBytes(char *out, size_t cap) {
  size_t len = 0;
  int n = uartBytes < sizeof lastBytes ? (int)uartBytes : (int)sizeof lastBytes;
  for (int k = 0; k < n && len + 4 < cap; k++)
    len += snprintf(out + len, cap - len, "%s%02X", k ? " " : "",
                    lastBytes[(lastBytesHead - n + k + (int)sizeof lastBytes) % (int)sizeof lastBytes]);
  out[len] = 0;
}
static float radarFps = 0;

// Wi-Fi / MQTT health (written from the event handlers, read in the main loop)
static volatile bool wifiUp = false;
static char ipStr[16] = "";
static volatile uint32_t wifiDrops = 0;
static volatile int lastDisconnectReason = 0;
static int wifiRssi = 0;
static volatile uint32_t mqttConnects = 0, mqttDrops = 0;
static char mqttError[64] = "";

static uint32_t nowMs() { return (uint32_t)(esp_timer_get_time() / 1000); }

// ------------------------------------------------- publish statistics --------
// Everything the node tries to send, for the publisher dashboard.
struct TopicStats {
  uint32_t sent, dropped, failed, bytes, lastMs;
  char last[360];  // last payload (truncated)
};
static TopicStats tstats[TP_COUNT];
enum SendResult : uint8_t { SENT = 0, OFFLINE = 1, FAILED = 2 };
struct SentEntry { uint32_t ms; uint8_t topic; uint16_t bytes; uint8_t result; };
static const int SENT_LOG = 16;
static SentEntry sentLog[SENT_LOG];
static int sentHead = 0, sentCount = 0;

// ------------------------------------------------------- saved settings ------
struct Saved {
  uint32_t magic;
  int32_t tare;
  float countsPerKg;
  float offX, offZ;
  int32_t maxPeople;
};
static const uint32_t SAVED_MAGIC = 0xFD5A0002;

static void saveSettings() {
  nvs_handle_t h;
  if (nvs_open("fds", NVS_READWRITE, &h) != ESP_OK) return;
  Saved s = {SAVED_MAGIC, tareRaw, countsPerKg, core.offset().x, core.offset().z, core.maxPeople()};
  nvs_set_blob(h, "cfg", &s, sizeof s);
  nvs_commit(h);
  nvs_close(h);
  ESP_LOGI(TAG, "settings saved (tare %ld, %.1f counts/kg, offset %.3f,%.3f, people %d)", (long)tareRaw,
           countsPerKg, s.offX, s.offZ, (int)s.maxPeople);
}

// Radar position, kept apart from the other settings so older saved data stays valid.
struct SavedPose { uint32_t magic; float x, z, yaw; int32_t flip; };
static const uint32_t POSE_MAGIC = 0xFD5A0101;

static void savePose() {
  nvs_handle_t h;
  if (nvs_open("fds", NVS_READWRITE, &h) != ESP_OK) return;
  SavedPose s = {POSE_MAGIC, core.radarPos().x, core.radarPos().z, core.radarYaw(), core.radarFlip() ? 1 : 0};
  nvs_set_blob(h, "pose", &s, sizeof s);
  nvs_commit(h);
  nvs_close(h);
}

static void loadPose() {
  nvs_handle_t h;
  if (nvs_open("fds", NVS_READONLY, &h) != ESP_OK) return;
  SavedPose s;
  size_t len = sizeof s;
  if (nvs_get_blob(h, "pose", &s, &len) == ESP_OK && len == sizeof s && s.magic == POSE_MAGIC)
    core.setRadarPose(s.x, s.z, s.yaw, s.flip != 0);
  nvs_close(h);
}

static void loadSettings() {
  loadPose();
  nvs_handle_t h;
  if (nvs_open("fds", NVS_READONLY, &h) != ESP_OK) return;
  Saved s;
  size_t len = sizeof s;
  if (nvs_get_blob(h, "cfg", &s, &len) == ESP_OK && len == sizeof s && s.magic == SAVED_MAGIC) {
    tareRaw = s.tare;
    countsPerKg = s.countsPerKg;
    core.setOffset({s.offX, s.offZ});
    core.setMaxPeople(s.maxPeople);
    ESP_LOGI(TAG, "settings loaded (tare %ld, %.1f counts/kg, offset %.3f,%.3f, people %d)", (long)tareRaw,
             countsPerKg, s.offX, s.offZ, (int)s.maxPeople);
  }
  nvs_close(h);
}

// ---------------------------------------------------------------- radar ------
static void radarInit() {
  uart_config_t c = {};
  c.baud_rate = RADAR_BAUD;
  c.data_bits = UART_DATA_8_BITS;
  c.parity = UART_PARITY_DISABLE;
  c.stop_bits = UART_STOP_BITS_1;
  c.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
  c.source_clk = UART_SCLK_DEFAULT;
  ESP_ERROR_CHECK(uart_driver_install(RADAR_UART, 4096, 0, 0, nullptr, 0));
  ESP_ERROR_CHECK(uart_param_config(RADAR_UART, &c));
  ESP_ERROR_CHECK(uart_set_pin(RADAR_UART, RADAR_TX_PIN, RADAR_RX_PIN, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
}

static void sendRadarMode() {
  uint8_t cmd[12];
  rd03d::buildModeCommand(core.wantsMultiMode(), cmd);
  uart_write_bytes(RADAR_UART, (const char *)cmd, sizeof cmd);
  ESP_LOGI(TAG, "radar -> %s-target mode (max people %d)", core.wantsMultiMode() ? "multi" : "single",
           core.maxPeople());
}

// ---------------------------------------------------------------- scale ------
static int32_t median5(const int32_t *v, int n) {
  int32_t s[5];
  memcpy(s, v, n * sizeof(int32_t));
  for (int i = 1; i < n; i++)
    for (int j = i; j > 0 && s[j - 1] > s[j]; j--) {
      int32_t t = s[j]; s[j] = s[j - 1]; s[j - 1] = t;
    }
  return s[n / 2];
}

static void pollScale(uint32_t now) {
  if (!scale.ready()) return;
  scale.read(cellRaw);
  int32_t raw = 0;
  bool missing = false;
  for (int i = 0; i < HX711Group::N; i++) {
    if (scale.present(i)) { cellMs[i] = now; raw += cellRaw[i]; }
    else if (scale.everSeen(i)) missing = true;
  }
  if (missing) return;  // a chip dropped out: the sum would jump and look like a weight change
  rawLast = raw;
  scaleLastMs = now;
  rawHist[rawCount % 5] = raw;
  rawCount++;
  rawMedian = median5(rawHist, rawCount < 5 ? rawCount : 5);  // removes single spikes
  if (!scaleSeen) {
    scaleSeen = true;
    ESP_LOGI(TAG, "HX711 found (raw %ld)", (long)raw);
  }
  core.onWeight((rawMedian - tareRaw) / countsPerKg, now);
}

// ----------------------------------------------------------------- mqtt ------
static void publish(TopicId id, const char *data, int len, int qos, bool retain) {
  if (len <= 0) len = strlen(data);
  TopicStats &s = tstats[id];
  uint8_t result = SENT;
  if (!mqtt || !mqttConnected) {
    s.dropped++;
    result = OFFLINE;
  } else if (esp_mqtt_client_publish(mqtt, topicName[id], data, len, qos, retain ? 1 : 0) < 0) {
    s.failed++;
    result = FAILED;
  } else {
    s.sent++;
    s.bytes += len;
  }
  s.lastMs = nowMs();
  int n = len < (int)sizeof(s.last) - 1 ? len : (int)sizeof(s.last) - 1;
  memcpy(s.last, data, n);
  s.last[n] = 0;
  // the 5 Hz people stream would flood the log: only log it when it fails
  if (id != TP_PEOPLE || result != SENT) {
    sentLog[sentHead] = {s.lastMs, (uint8_t)id, (uint16_t)len, result};
    sentHead = (sentHead + 1) % SENT_LOG;
    if (sentCount < SENT_LOG) sentCount++;
  }
}
static void reply(const char *text) {
  ESP_LOGI(TAG, "%s", text);
  publish(TP_REPLY, text, 0, 1, false);
}

static void onMqtt(void *, esp_event_base_t, int32_t id, void *data) {
  auto *e = (esp_mqtt_event_handle_t)data;
  switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
      mqttConnected = true;
      mqttConnects = mqttConnects + 1;
      mqttError[0] = 0;
      ESP_LOGI(TAG, "MQTT connected to %s", MQTT_BROKER_URI);
      esp_mqtt_client_subscribe(mqtt, T_CMD, 1);
      onlinePending = true;  // sent from the main loop so it is counted like every other message
      break;
    case MQTT_EVENT_DISCONNECTED:
      if (mqttConnected) mqttDrops = mqttDrops + 1;
      mqttConnected = false;
      ESP_LOGW(TAG, "MQTT disconnected (retrying)");
      break;
    case MQTT_EVENT_ERROR:
      if (e->error_handle) {
        if (e->error_handle->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED)
          snprintf(mqttError, sizeof mqttError, "broker refused the connection (code %d)",
                   (int)e->error_handle->connect_return_code);
        else if (e->error_handle->error_type == MQTT_ERROR_TYPE_TCP_TRANSPORT)
          snprintf(mqttError, sizeof mqttError, "cannot reach the broker (socket errno %d)",
                   e->error_handle->esp_transport_sock_errno);
        else
          snprintf(mqttError, sizeof mqttError, "MQTT error type %d", (int)e->error_handle->error_type);
        ESP_LOGW(TAG, "%s", mqttError);
      }
      break;
    case MQTT_EVENT_DATA: {
      Cmd c = {};
      int n = e->data_len < (int)sizeof(c.text) - 1 ? e->data_len : (int)sizeof(c.text) - 1;
      memcpy(c.text, e->data, n);
      xQueueSend(cmdQueue, &c, 0);  // handled in the main loop (fds::Core is single-threaded)
      break;
    }
    default:
      break;
  }
}

static void mqttStart() {
  static char clientId[32];
  snprintf(clientId, sizeof clientId, "fds-room-%d", ROOM_NUMBER);
  esp_mqtt_client_config_t m = {};
  m.broker.address.uri = MQTT_BROKER_URI;
  m.credentials.client_id = clientId;
  if (strlen(MQTT_USERNAME)) {
    m.credentials.username = MQTT_USERNAME;
    m.credentials.authentication.password = MQTT_PASSWORD;
  }
  m.session.last_will.topic = topicName[TP_ONLINE];
  m.session.last_will.msg = "0";
  m.session.last_will.msg_len = 1;
  m.session.last_will.qos = 1;
  m.session.last_will.retain = 1;
  m.session.keepalive = 15;
  m.buffer.size = 2048;
  mqtt = esp_mqtt_client_init(&m);
  esp_mqtt_client_register_event(mqtt, (esp_mqtt_event_id_t)ESP_EVENT_ANY_ID, onMqtt, nullptr);
  esp_mqtt_client_start(mqtt);  // keeps reconnecting by itself
}

// ----------------------------------------------------------------- wifi ------
static void onWifi(void *, esp_event_base_t base, int32_t id, void *data) {
  if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
    esp_wifi_connect();
  } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
    auto *ev = (wifi_event_sta_disconnected_t *)data;
    if (wifiUp) wifiDrops = wifiDrops + 1;
    wifiUp = false;
    lastDisconnectReason = ev ? ev->reason : 0;
    ESP_LOGW(TAG, "WiFi lost (reason %d), reconnecting...", lastDisconnectReason);
    esp_wifi_connect();
  } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
    auto *ev = (ip_event_got_ip_t *)data;
    snprintf(ipStr, sizeof ipStr, IPSTR, IP2STR(&ev->ip_info.ip));
    wifiUp = true;
    ESP_LOGI(TAG, "WiFi connected, IP %s  ->  publisher dashboard: http://%s/", ipStr, ipStr);
  }
}

static void wifiStart() {
  ESP_ERROR_CHECK(esp_netif_init());
  ESP_ERROR_CHECK(esp_event_loop_create_default());
  esp_netif_create_default_wifi_sta();
  wifi_init_config_t ic = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&ic));
  ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, onWifi, nullptr));
  ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, onWifi, nullptr));
  wifi_config_t wc = {};
  strncpy((char *)wc.sta.ssid, WIFI_SSID, sizeof(wc.sta.ssid) - 1);
  strncpy((char *)wc.sta.password, WIFI_PASSWORD, sizeof(wc.sta.password) - 1);
  ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
  ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
  // Wi-Fi bursts slow the radar down (weak 5 V), so let the radio sleep between messages.
  ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_MIN_MODEM));
  ESP_ERROR_CHECK(esp_wifi_start());
  ESP_ERROR_CHECK(esp_wifi_set_max_tx_power(WIFI_TX_POWER_QDBM));
}

// ------------------------------------------------------------- commands ------
// Send as plain text to fds/room/ROOM/cmd (or use the buttons on the publisher dashboard):
//   people 1|2|3    how many people to track (saved)
//   tare            couch EMPTY: set the zero point (saved)
//   cal 20.0        put a known weight (kg) on the couch, then send this (saved)
//   ack             nurse acknowledged the fall: clear FallRisk
//   reset_offset    forget the couch calibration offset
//   status          publish the status now
//   reboot
static bool forceStatus = false;

static void handleCommand(char *s) {
  for (char *p = s; *p; p++) *p = (char)tolower((unsigned char)*p);
  while (*s == ' ') s++;
  for (int n = strlen(s); n > 0 && isspace((unsigned char)s[n - 1]); n--) s[n - 1] = 0;
  char msg[128];
  if (!strncmp(s, "people", 6)) {
    int n = atoi(s + 6);
    if (n < 1 || n > 3) { reply("error: use  people 1, people 2 or people 3"); return; }
    core.setMaxPeople(n);
    sendRadarMode();
    saveSettings();
    snprintf(msg, sizeof msg, "ok: tracking up to %d %s", n, n == 1 ? "person" : "people");
    reply(msg);
  } else if (!strncmp(s, "radar", 5)) {
    // radar <x> <z> <facing degrees> [flip 0/1]   or   radar default
    float x, z, yaw;
    int flip = core.radarFlip() ? 1 : 0;
    bool ok = !strcmp(s, "radar default")
                  ? core.setRadarPose(RADAR_POS_X, RADAR_POS_Z, RADAR_YAW_DEG, RADAR_FLIP_X)
                  : sscanf(s + 5, "%f %f %f %d", &x, &z, &yaw, &flip) >= 3 && core.setRadarPose(x, z, yaw, flip != 0);
    if (!ok) { reply("error: use  radar <x> <z> <facing degrees> [0 or 1]  with a place inside the room"); return; }
    core.resetOffset();  // learned for the old place
    savePose();
    saveSettings();
    forceStatus = true;
    snprintf(msg, sizeof msg, "ok: radar at x %.2f, z %.2f, facing %.0f%s", core.radarPos().x, core.radarPos().z,
             core.radarYaw(), core.radarFlip() ? ", left/right swapped" : "");
    reply(msg);
  } else if (!strcmp(s, "tare")) {
    tareRaw = rawMedian;
    saveSettings();
    snprintf(msg, sizeof msg, "ok: couch zero set (raw %ld). The couch must be empty.", (long)tareRaw);
    reply(msg);
  } else if (!strncmp(s, "cal", 3)) {
    float kg = strtof(s + 3, nullptr);
    float cpk = kg > 0 ? (rawMedian - tareRaw) / kg : 0;
    if (kg <= 0 || (cpk > -50 && cpk < 50)) {
      reply("error: tare first, put a known weight on the couch, then send  cal <kg>  (e.g. cal 20)");
      return;
    }
    countsPerKg = cpk;  // a negative value is fine: it just means A+/A- are swapped
    saveSettings();
    snprintf(msg, sizeof msg, "ok: %.1f counts per kg", countsPerKg);
    reply(msg);
  } else if (!strcmp(s, "ack")) {
    core.ackFall();
    forceStatus = true;
    reply("ok: fall acknowledged");
  } else if (!strcmp(s, "reset_offset")) {
    core.resetOffset();
    saveSettings();
    reply("ok: couch calibration offset cleared");
  } else if (!strcmp(s, "status")) {
    forceStatus = true;
  } else if (!strcmp(s, "reboot")) {
    reply("ok: rebooting");
    vTaskDelay(pdMS_TO_TICKS(300));
    esp_restart();
  } else {
    snprintf(msg, sizeof msg, "error: unknown command '%.40s'", s);
    reply(msg);
  }
}

// ------------------------------------------------- JSON building helper ------
struct Out {
  char *b;
  size_t cap, len;
  void f(const char *fmt, ...) __attribute__((format(printf, 2, 3))) {
    if (len >= cap) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b + len, cap - len, fmt, ap);
    va_end(ap);
    if (n > 0) len = (len + n < cap) ? len + n : cap - 1;
  }
  // a JSON string value, escaped
  void str(const char *s) {
    f("\"");
    for (; *s && len + 8 < cap; s++) {
      unsigned char c = (unsigned char)*s;
      if (c == '"' || c == '\\') { b[len++] = '\\'; b[len++] = (char)c; }
      else if (c < 0x20) len += snprintf(b + len, cap - len, "\\u%04x", c);
      else b[len++] = (char)c;
    }
    b[len] = 0;
    f("\"");
  }
};

// Node health, published retained on .../node and shown on all three dashboards.
static int nodeJson(char *buf, size_t cap, uint32_t now) {
  Out o{buf, cap, 0};
  bool radarOk = now - lastRadarMs < 2000;
  bool scaleOk = scaleSeen && now - scaleLastMs < 2000;
  o.f("{\"room\":%d,\"fw\":", ROOM_NUMBER);
  o.str(FW_VERSION);
  o.f(",\"ip\":\"%s\",\"dashboard\":\"http://%s/\",\"rssi\":%d,\"uptime_s\":%lu,\"heap\":%lu,"
      "\"radar_ok\":%s,\"radar_fps\":%.1f,\"hx711_ok\":%s,\"max_people\":%d}",
      ipStr, ipStr, wifiRssi, (unsigned long)(now / 1000), (unsigned long)esp_get_free_heap_size(),
      radarOk ? "true" : "false", radarFps, scaleOk ? "true" : "false", core.maxPeople());
  return (int)o.len;
}

// --------------------------------------------- publisher dashboard (HTTP) ----
// The main loop rebuilds a JSON snapshot every DASHBOARD_REFRESH_MS; the web server
// (its own task) only copies it, so fds::Core is never touched from two tasks.
static const size_t SNAP_CAP = 8192;
static char snapBuild[SNAP_CAP];
static char snapShared[SNAP_CAP];
static size_t snapLen = 0;
static SemaphoreHandle_t snapMutex = nullptr;

static void buildSnapshot(uint32_t now, char *peopleBuf) {
  Out o{snapBuild, SNAP_CAP, 0};
  o.f("{\"now\":%lu,\"room\":%d,\"floor\":%d,\"fw\":", (unsigned long)now, ROOM_NUMBER, FLOOR_NUMBER);
  o.str(FW_VERSION);
  o.f(",\"heap\":%lu,", (unsigned long)esp_get_free_heap_size());
  // Wi-Fi
  o.f("\"wifi\":{\"connected\":%s,\"ssid\":", wifiUp ? "true" : "false");
  o.str(WIFI_SSID);
  o.f(",\"ip\":\"%s\",\"rssi\":%d,\"drops\":%lu,\"last_reason\":%d},", ipStr, wifiRssi,
      (unsigned long)wifiDrops, lastDisconnectReason);
  // broker connection
  o.f("\"mqtt\":{\"connected\":%s,\"uri\":", mqttConnected ? "true" : "false");
  o.str(MQTT_BROKER_URI);
  o.f(",\"client_id\":\"fds-room-%d\",\"connects\":%lu,\"drops\":%lu,\"error\":", ROOM_NUMBER,
      (unsigned long)mqttConnects, (unsigned long)mqttDrops);
  o.str(mqttError);
  o.f(",\"subscribed\":\"%s\"},", T_CMD);
  // radar (raw, as it arrives from the RD-03D)
  char lastHex[56];
  hexOfLastBytes(lastHex, sizeof lastHex);
  o.f("\"radar\":{\"bytes\":%lu,\"last_hex\":\"%s\",", (unsigned long)uartBytes, lastHex);
  o.f("\"fps\":%.1f,\"good\":%lu,\"bad\":%lu,\"age_ms\":%lu,\"multi\":%s,\"targets\":[", radarFps,
      (unsigned long)parser.goodFrames(), (unsigned long)parser.badFrames(),
      (unsigned long)(lastRadarMs ? now - lastRadarMs : 0xFFFFFFFFu), core.wantsMultiMode() ? "true" : "false");
  for (int i = 0; i < rd03d::MAX_TARGETS; i++) {
    const rd03d::Target &t = lastRadar.t[i];
    o.f("%s{\"present\":%s,\"x\":%d,\"y\":%d,\"v\":%d,\"res\":%u}", i ? "," : "", t.present ? "true" : "false",
        t.x_mm, t.y_mm, t.speed_cms, (unsigned)t.resolution_mm);
  }
  o.f("],\"hidden_machine\":%d,\"hidden_frozen\":%d,\"pose\":{\"x\":%.3f,\"z\":%.3f,\"yaw\":%.1f,\"flip_x\":%d}},", core.machineTargets(), core.frozenTargets(),
      core.radarPos().x, core.radarPos().z, core.radarYaw(), core.radarFlip() ? 1 : 0);
  // scale (raw)
  o.f("\"scale\":{\"seen\":%s,\"age_ms\":%lu,\"raw\":%ld,\"median\":%ld,\"tare\":%ld,\"counts_per_kg\":%.1f,"
      "\"kg\":%.2f,\"occupied\":%s,\"cells\":[",
      scaleSeen ? "true" : "false", (unsigned long)(scaleLastMs ? now - scaleLastMs : 0xFFFFFFFFu), (long)rawLast,
      (long)rawMedian, (long)tareRaw, countsPerKg, core.couchKg(), core.couchOccupied() ? "true" : "false");
  for (int i = 0; i < HX711Group::N; i++)
    o.f("%s{\"connected\":%s,\"raw\":%ld}", i ? "," : "",
        cellMs[i] && now - cellMs[i] < 2000 ? "true" : "false", (long)cellRaw[i]);
  o.f("]},");
  // processed result (exactly what goes out on .../people)
  o.f("\"room_status\":\"%s\",\"attention\":%s,\"people\":%s,", fds::roomStatusName(core.roomStatus()),
      core.attention() ? "true" : "false", peopleBuf);
  // what has been sent, per topic
  o.f("\"topics\":[");
  for (int i = 0; i < TP_COUNT; i++) {
    const TopicStats &s = tstats[i];
    o.f("%s{\"topic\":\"%s\",\"sent\":%lu,\"offline\":%lu,\"failed\":%lu,\"bytes\":%lu,\"age_ms\":%lu,\"last\":",
        i ? "," : "", topicName[i], (unsigned long)s.sent, (unsigned long)s.dropped, (unsigned long)s.failed,
        (unsigned long)s.bytes, (unsigned long)(s.lastMs ? now - s.lastMs : 0xFFFFFFFFu));
    o.str(s.last);
    o.f("}");
  }
  o.f("],\"log\":[");
  for (int k = 0; k < sentCount; k++) {
    const SentEntry &e = sentLog[(sentHead - 1 - k + SENT_LOG) % SENT_LOG];
    o.f("%s{\"ago_ms\":%lu,\"topic\":\"%s\",\"bytes\":%u,\"result\":%u}", k ? "," : "",
        (unsigned long)(now - e.ms), TOPIC_SUFFIX[e.topic], (unsigned)e.bytes, (unsigned)e.result);
  }
  o.f("]}");

  if (xSemaphoreTake(snapMutex, 0) == pdTRUE) {  // never block the sensor loop on the web server
    memcpy(snapShared, snapBuild, o.len + 1);
    snapLen = o.len;
    xSemaphoreGive(snapMutex);
  }
}

static esp_err_t pageHandler(httpd_req_t *r) {
  httpd_resp_set_type(r, "text/html; charset=utf-8");
  return httpd_resp_send(r, PUBLISHER_PAGE, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t stateHandler(httpd_req_t *r) {
  char *copy = (char *)malloc(SNAP_CAP);
  if (!copy) return httpd_resp_send_500(r);
  size_t n = 0;
  if (xSemaphoreTake(snapMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
    n = snapLen;
    memcpy(copy, snapShared, n);
    xSemaphoreGive(snapMutex);
  }
  httpd_resp_set_type(r, "application/json");
  httpd_resp_set_hdr(r, "Cache-Control", "no-store");
  esp_err_t err = n ? httpd_resp_send(r, copy, n) : httpd_resp_sendstr(r, "{}");
  free(copy);
  return err;
}

// POST /api/cmd with the command as the body (same commands as MQTT .../cmd).
static esp_err_t cmdHandler(httpd_req_t *r) {
  Cmd c = {};
  int len = r->content_len < sizeof(c.text) - 1 ? (int)r->content_len : (int)sizeof(c.text) - 1;
  int got = len > 0 ? httpd_req_recv(r, c.text, len) : 0;
  if (got <= 0) return httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "empty command");
  c.text[got] = 0;
  xQueueSend(cmdQueue, &c, 0);
  return httpd_resp_sendstr(r, "queued");
}

static void dashboardStart() {
#if PUBLISHER_DASHBOARD
  httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
  cfg.stack_size = 6144;
  cfg.lru_purge_enable = true;
  httpd_handle_t server = nullptr;
  if (httpd_start(&server, &cfg) != ESP_OK) {
    ESP_LOGE(TAG, "publisher dashboard: web server did not start");
    return;
  }
  httpd_uri_t page = {};
  page.uri = "/";
  page.method = HTTP_GET;
  page.handler = pageHandler;
  httpd_register_uri_handler(server, &page);
  httpd_uri_t state = {};
  state.uri = "/api/state";
  state.method = HTTP_GET;
  state.handler = stateHandler;
  httpd_register_uri_handler(server, &state);
  httpd_uri_t cmd = {};
  cmd.uri = "/api/cmd";
  cmd.method = HTTP_POST;
  cmd.handler = cmdHandler;
  httpd_register_uri_handler(server, &cmd);
  ESP_LOGI(TAG, "publisher dashboard on port 80");
#endif
}

// ------------------------------------------------------------ main loop ------
static void appTask(void *) {
  static char buf[1536];
  static char peopleBuf[1536];
  uint8_t rx[128];
  rd03d::Frame frame;
  uint32_t lastPeople = 0, lastStatus = 0, lastFrame = 0, lastWarn = 0, lastSave = 0;
  uint32_t lastNode = 0, lastSnap = 0, lastRssi = 0, fpsWindowStart = 0, fpsFrames = 0;
  int lastRoomStatus = -1, lastPeopleCount = -1;
  bool lastAttention = false;
  uint32_t bootMs = nowMs();
  bool modeSent = false, modeResent = false;

  for (;;) {
    uint32_t now = nowMs();

    // radar mode once it has powered up (and once more, in case it missed it)
    if (!modeSent && now - bootMs > 1000) { sendRadarMode(); modeSent = true; }
    if (!modeResent && now - bootMs > 4000) { sendRadarMode(); modeResent = true; }

    // 1) radar bytes -> frames -> tracker
    int n = uart_read_bytes(RADAR_UART, rx, sizeof rx, pdMS_TO_TICKS(10));
    for (int i = 0; i < n; i++) {
      uartBytes++;
      lastBytes[lastBytesHead] = rx[i];
      lastBytesHead = (lastBytesHead + 1) % (int)sizeof lastBytes;
      if (!parser.feed(rx[i], frame)) continue;
      now = nowMs();
      lastFrame = now;
      lastRadar = frame;
      lastRadarMs = now;
      fpsFrames++;
      core.onRadarFrame(frame, now);
#if PUBLISH_RAW
      int len = snprintf(buf, sizeof buf, "{\"t\":%lu,\"targets\":[", (unsigned long)now);
      bool first = true;
      for (int k = 0; k < rd03d::MAX_TARGETS; k++)
        if (frame.t[k].present) {
          len += snprintf(buf + len, sizeof buf - len, "%s{\"x\":%d,\"y\":%d,\"v\":%d}", first ? "" : ",",
                          frame.t[k].x_mm, frame.t[k].y_mm, frame.t[k].speed_cms);
          first = false;
        }
      len += snprintf(buf + len, sizeof buf - len, "]}");
      publish(TP_RAW, buf, len, 0, false);
#endif
    }
    now = nowMs();
    if (now - fpsWindowStart >= 1000) {
      radarFps = fpsFrames * 1000.0f / (float)(now - fpsWindowStart);
      fpsFrames = 0;
      fpsWindowStart = now;
    }
    if (now - lastFrame > 3000 && now - lastWarn > 5000) {
      lastWarn = now;
      static uint32_t bytesAtLastWarn = 0;
      uint32_t newBytes = uartBytes - bytesAtLastWarn;
      bytesAtLastWarn = uartBytes;
      if (newBytes == 0) {
        ESP_LOGW(TAG, "no radar frames: NOT A SINGLE BYTE from the RD-03D on GPIO%d (total %lu). "
                 "Power (5V/GND), a loose wire, or radar TX not on GPIO%d.",
                 RADAR_RX_PIN, (unsigned long)uartBytes, RADAR_RX_PIN);
      } else {
        char hex[56];
        hexOfLastBytes(hex, sizeof hex);
        ESP_LOGW(TAG, "no radar frames, but %lu bytes arrived (good %lu, bad %lu), last: %s. "
                 "Wiring works: wrong baud rate or a different output format.",
                 (unsigned long)newBytes, (unsigned long)parser.goodFrames(), (unsigned long)parser.badFrames(), hex);
      }
    }

    // 2) couch weight
    pollScale(now);
    if (!scaleSeen && now - bootMs > 3000 && now - lastWarn > 5000) {
      lastWarn = now;
      ESP_LOGW(TAG, "HX711 not answering: check VCC (3V3), GND, DT=GPIO%d, SCK=GPIO%d", HX711_DT_CELL1,
               HX711_SCK_PIN);
    }

    // 3) timers (fall confirmation, lost people)
    core.tick(now);

    // 4) commands
    Cmd c;
    while (xQueueReceive(cmdQueue, &c, 0) == pdTRUE) handleCommand(c.text);

    // 5) events
    fds::Event e;
    while (core.popEvent(e)) {
      int len = fds::Core::eventJson(e, buf, sizeof buf, now);
      ESP_LOGI(TAG, "EVENT %s", buf);
      publish(TP_EVENT, buf, len, 1, false);
    }

    // 6) live positions
    if (now - lastPeople >= PEOPLE_PUBLISH_MS) {
      lastPeople = now;
      int len = core.peopleJson(peopleBuf, sizeof peopleBuf, now);
      publish(TP_PEOPLE, peopleBuf, len, 0, false);
    }

    // 7) room status: on change, on request, and as a heartbeat
    int rs = (int)core.roomStatus();
    int pc = 0;
    for (int k = 0; k < fds::MAX_TRACKS; k++) pc += core.tracks()[k].active ? 1 : 0;
    if (rs != lastRoomStatus || core.attention() != lastAttention || pc != lastPeopleCount || forceStatus ||
        now - lastStatus >= STATUS_PUBLISH_MS) {
      lastRoomStatus = rs;
      lastAttention = core.attention();
      lastPeopleCount = pc;
      lastStatus = now;
      forceStatus = false;
      int len = core.statusJson(buf, sizeof buf, now);
      publish(TP_STATUS, buf, len, 1, true);
    }

    // 8) online flag (after each broker connection) and node health
    if (onlinePending && mqttConnected) {
      onlinePending = false;
      publish(TP_ONLINE, "1", 1, 1, true);
      lastNode = 0;  // send the node health right away too
    }
    if (now - lastRssi >= 2000) {
      lastRssi = now;
      wifi_ap_record_t ap;
      wifiRssi = (wifiUp && esp_wifi_sta_get_ap_info(&ap) == ESP_OK) ? ap.rssi : 0;
    }
    if (lastNode == 0 || now - lastNode >= NODE_INFO_MS) {
      lastNode = now;
      int len = nodeJson(buf, sizeof buf, now);
      publish(TP_NODE, buf, len, 1, true);
    }

    // 9) keep the learned couch offset across reboots (at most once a minute)
    if (now - lastSave > 60000 && core.takeOffsetDirty()) {
      lastSave = now;
      saveSettings();
    }

    // 10) publisher dashboard snapshot
#if PUBLISHER_DASHBOARD
    if (now - lastSnap >= DASHBOARD_REFRESH_MS) {
      lastSnap = now;
      core.peopleJson(peopleBuf, sizeof peopleBuf, now);
      buildSnapshot(now, peopleBuf);
    }
#endif
  }
}

extern "C" void app_main(void) {
  esp_err_t err = nvs_flash_init();
  if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_ERROR_CHECK(nvs_flash_erase());
    err = nvs_flash_init();
  }
  ESP_ERROR_CHECK(err);

  for (int i = 0; i < TP_COUNT; i++)
    snprintf(topicName[i], sizeof topicName[i], "fds/room/%d/%s", ROOM_NUMBER, TOPIC_SUFFIX[i]);
  snprintf(T_CMD, sizeof T_CMD, "fds/room/%d/cmd", ROOM_NUMBER);

  loadSettings();  // overrides MAX_PEOPLE etc. with what was set over MQTT, if anything
  radarInit();
  const gpio_num_t cellPins[HX711Group::N] = {(gpio_num_t)HX711_DT_CELL1, (gpio_num_t)HX711_DT_CELL2,
                                              (gpio_num_t)HX711_DT_CELL3, (gpio_num_t)HX711_DT_CELL4};
  scale.begin(cellPins, (gpio_num_t)HX711_SCK_PIN);
  if (TARE_ON_BOOT) {
    int got = 0;
    int64_t sum = 0;
    for (int i = 0; i < 400 && got < 10; i++) {  // up to 4 s
      if (scale.ready()) {
        scale.read(cellRaw);
        for (int k = 0; k < HX711Group::N; k++)
          if (scale.present(k)) sum += cellRaw[k];
        got++;
      }
      vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (got) tareRaw = (int32_t)(sum / got);
    ESP_LOGI(TAG, "tared at boot: raw %ld", (long)tareRaw);
  }

  cmdQueue = xQueueCreate(8, sizeof(Cmd));
  snapMutex = xSemaphoreCreateMutex();
  wifiStart();
  mqttStart();
  dashboardStart();
  ESP_LOGI(TAG, "room %d, tracking up to %d people, radar at (%.2f, %.2f) facing %.0f deg", ROOM_NUMBER,
           core.maxPeople(), core.radarPos().x, core.radarPos().z, core.radarYaw());
  xTaskCreatePinnedToCore(appTask, "fds", 8192, nullptr, 5, nullptr, 1);
}
