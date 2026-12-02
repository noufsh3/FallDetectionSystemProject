#include <Arduino.h>
#include <HX711.h>
#include <PubSubClient.h>
#include <RadarSensor.h>
#include <WiFi.h>

#if __has_include("secrets.h")
#include "secrets.h"
#else
#include "secrets.example.h"
#warning "Copy include/secrets.example.h to include/secrets.h and configure it locally."
#endif

#ifndef WIFI_SSID
#define WIFI_SSID ""
#endif

#ifndef WIFI_PASSWORD
#define WIFI_PASSWORD ""
#endif

#ifndef MQTT_HOST
#define MQTT_HOST "127.0.0.1"
#endif

#ifndef MQTT_PORT
#define MQTT_PORT 1883
#endif

#ifndef MQTT_USERNAME
#define MQTT_USERNAME ""
#endif

#ifndef MQTT_PASSWORD
#define MQTT_PASSWORD ""
#endif

#ifndef BED_ID
#define BED_ID "1000"
#endif

namespace {

constexpr int Hx711DataPin = 4;
constexpr int Hx711ClockPin = 5;
constexpr int RadarRxPin = 16;  // radar TX connects here
constexpr int RadarTxPin = 15;  // radar RX connects here
constexpr uint32_t RadarBaudRate = 256000;
constexpr uint32_t RadarReportIntervalMs = 5000;
constexpr uint32_t WeightPublishIntervalMs = 1000;
constexpr uint32_t ReconnectIntervalMs = 5000;

RadarSensor radar(RadarRxPin, RadarTxPin, Serial1);
HX711 scale;
WiFiClient networkClient;
PubSubClient mqttClient(networkClient);

char weightTopic[96];
char radarTopic[96];
char mqttClientId[48];

uint32_t nextWifiAttemptAt = 0;
uint32_t nextMqttAttemptAt = 0;
uint32_t nextWeightAt = 0;
uint32_t radarSequence = 0;
uint32_t weightSequence = 0;
uint32_t radarFrames = 0;
uint32_t nextRadarReportAt = 0;
bool weightPending = false;
int32_t latestWeightRaw = 0;

bool timeReached(uint32_t now, uint32_t deadline) {
    return static_cast<int32_t>(now - deadline) >= 0;
}

void startWifiConnection() {
    if (WIFI_SSID[0] == '\0' || strcmp(WIFI_SSID, "YOUR_WIFI_NAME") == 0) {
        Serial.println("[WiFi] Set WIFI_SSID and WIFI_PASSWORD in include/secrets.h.");
        nextWifiAttemptAt = millis() + ReconnectIntervalMs;
        return;
    }

    Serial.printf("[WiFi] Connecting to %s\n", WIFI_SSID);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    nextWifiAttemptAt = millis() + ReconnectIntervalMs;
}

void maintainConnections() {
    const uint32_t now = millis();

    if (WiFi.status() != WL_CONNECTED) {
        if (timeReached(now, nextWifiAttemptAt)) {
            startWifiConnection();
        }
        return;
    }

    if (mqttClient.connected()) {
        mqttClient.loop();
        return;
    }

    if (!timeReached(now, nextMqttAttemptAt)) {
        return;
    }
    nextMqttAttemptAt = now + ReconnectIntervalMs;

    const bool connected = MQTT_USERNAME[0] == '\0'
        ? mqttClient.connect(mqttClientId)
        : mqttClient.connect(mqttClientId, MQTT_USERNAME, MQTT_PASSWORD);

    if (connected) {
        Serial.printf("[MQTT] Connected to %s:%u\n", MQTT_HOST, MQTT_PORT);
    } else {
        Serial.printf("[MQTT] Connection failed (state %d); retrying.\n", mqttClient.state());
    }
}

void readWeight() {
    const uint32_t now = millis();
    if (!timeReached(now, nextWeightAt) || !scale.is_ready()) {
        return;
    }
    nextWeightAt = now + WeightPublishIntervalMs;

    latestWeightRaw = static_cast<int32_t>(scale.read());
    weightPending = true;
}

void publishWeight() {
    if (!weightPending || !mqttClient.connected()) {
        return;
    }

    char payload[128];
    const int length = snprintf(
        payload,
        sizeof(payload),
        "{\"sequence\":%lu,\"weight_counts\":%ld,\"unit\":\"raw_counts\"}",
        static_cast<unsigned long>(weightSequence),
        static_cast<long>(latestWeightRaw));

    if (length <= 0 || static_cast<size_t>(length) >= sizeof(payload)) {
        Serial.println("[MQTT] Weight payload formatting failed.");
        return;
    }

    if (mqttClient.publish(weightTopic, payload, false)) {
        ++weightSequence;
        weightPending = false;
    } else {
        Serial.println("[MQTT] Failed to publish weight reading.");
    }
}

void publishRadarTarget() {
    const uint32_t now = millis();
    if (timeReached(now, nextRadarReportAt)) {
        nextRadarReportAt = now + RadarReportIntervalMs;
        Serial.printf("[Radar] RadarSensor.h: %lu valid frames in the last 5 s (RX=GPIO%d)\n",
            static_cast<unsigned long>(radarFrames), RadarRxPin);
        radarFrames = 0;
    }

    if (!radar.update()) {
        return;
    }
    ++radarFrames;
    const RadarTarget target = radar.getTarget();

    if (target.detected) {
        Serial.printf("[Radar] x=%d y=%d mm, distance=%.0f mm, angle=%.1f deg, speed=%.0f cm/s\n",
            target.x, target.y, target.distance, target.angle, target.speed);
    }

    if (!mqttClient.connected()) {
        return;
    }

    char payload[192];
    const int length = snprintf(
        payload,
        sizeof(payload),
        "{\"sequence\":%lu,\"detected\":%s,\"x_mm\":%d,\"y_mm\":%d,"
        "\"distance_mm\":%.0f,\"angle_deg\":%.1f,\"speed_cms\":%.0f}",
        static_cast<unsigned long>(radarSequence),
        target.detected ? "true" : "false",
        target.x,
        target.y,
        target.distance,
        target.angle,
        target.speed);

    if (length <= 0 || static_cast<size_t>(length) >= sizeof(payload)) {
        Serial.println("[MQTT] Radar payload formatting failed.");
        return;
    }

    if (mqttClient.publish(radarTopic, payload, false)) {
        ++radarSequence;
    } else {
        Serial.println("[MQTT] Failed to publish radar target.");
    }
}

} // namespace

void setup() {
    Serial.begin(115200);
    delay(200);

    snprintf(weightTopic, sizeof(weightTopic), "hospital/bed/%s/weight/raw", BED_ID);
    snprintf(radarTopic, sizeof(radarTopic), "hospital/bed/%s/radar/target", BED_ID);
    snprintf(mqttClientId, sizeof(mqttClientId), "fall-publisher-%s-%04X",
        BED_ID, static_cast<unsigned int>(ESP.getEfuseMac() & 0xFFFF));

    scale.begin(Hx711DataPin, Hx711ClockPin);
    radar.begin(RadarBaudRate);

    WiFi.mode(WIFI_STA);
    mqttClient.setServer(MQTT_HOST, MQTT_PORT);
    if (!mqttClient.setBufferSize(512)) {
        Serial.println("[MQTT] Could not allocate the MQTT packet buffer.");
    }

    startWifiConnection();
    Serial.println("[System] Publisher ready; HX711 values are uncalibrated raw counts.");
}

void loop() {
    maintainConnections();
    readWeight();
    publishWeight();
    publishRadarTarget();
    delay(1);
}
