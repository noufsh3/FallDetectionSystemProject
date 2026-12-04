
#include <Arduino.h>
#include <WiFi.h>
#include <PubSubClient.h>

const char* WIFI_SSID = "xxxx";
const char* WIFI_PASSWORD = "xxx";

const char* MQTT_SERVER = "xxxx";

const uint16_t MQTT_PORT = 1883;

WiFiClient wifiClient;
PubSubClient mqttClient(wifiClient);

void mqttPublisherTask(void* parameter) {

    mqttClient.setServer(MQTT_SERVER, MQTT_PORT);
    mqttClient.setKeepAlive(60);
    mqttClient.setSocketTimeout(3);

    while (true) {

        // 1. Check Wi-Fi
        if (WiFi.status() != WL_CONNECTED) {

            Serial.println("[WiFi] Disconnected. Connecting...");

            WiFi.disconnect();
            WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

            for (int i = 0; i < 20; i++) {
                if (WiFi.status() == WL_CONNECTED)
                    break;

                Serial.print(".");
                vTaskDelay(pdMS_TO_TICKS(500));
            }

            if (WiFi.status() != WL_CONNECTED) {
                Serial.println("\n[WiFi] Connection failed!");
                vTaskDelay(pdMS_TO_TICKS(2000));
                continue;
            }
        }

        Serial.print("[WiFi] Connected. IP: ");
        Serial.println(WiFi.localIP());

        // 2. Check MQTT connection
        if (!mqttClient.connected()) {

            Serial.print("[MQTT] Connecting to ");
            Serial.print(MQTT_SERVER);
            Serial.print(":");
            Serial.println(MQTT_PORT);

            if (mqttClient.connect("ESP32_TrafficLight")) {
                Serial.println("[MQTT] Connected successfully!");
            } else {
                Serial.print("[MQTT] Connection failed. State: ");
                Serial.println(mqttClient.state());

                vTaskDelay(pdMS_TO_TICKS(2000));
                continue;
            }
        }

        // 3. Process MQTT traffic
        mqttClient.loop();

        // 4. Publish test messages

        // People
        bool resultA = mqttClient.publish(
            "fds/room/1000/people",
            "{\"id\":3,\"x\":1.23,\"z\":2.43,\"speed\":0.0,\"state\":\"still\"}"
        );

        // Status
        bool resultB = mqttClient.publish(
            "fds/room/1000/status",
            "{\"CurrentBedStatus\":\"LeftBed\",\"attention\":false,\"couch_kg\":-2.0}"
        );

        // Event
        bool resultC = mqttClient.publish(
            "fds/room/1000/event",
            "{\"type\":\"fall\",\"Details\":\"why it was detected\",\"EventStatus\":\"Active\"}"
        );

        // Node
        bool resultD = mqttClient.publish(
            "fds/room/1000/node",
            "{\"ip\":\"192.168.8.22\",\"radar_ok\":true,\"hx711_ok\":true}"
        );

        // Online
        bool resultE = mqttClient.publish(
            "fds/room/1000/online",
            "1"
        );

        // Reply
        bool resultF = mqttClient.publish(
            "fds/room/1000/reply",
            "ok: fall acknowledged"
        );

        Serial.print("[MQTT] Publish room 1000: ");
        Serial.println(resultA ? "SUCCESS" : "FAILED");

        Serial.print("[MQTT] Publish Status: ");
        Serial.println(resultB ? "SUCCESS" : "FAILED");

        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}

void setup() {
    Serial.begin(115200);
    delay(1500);

    Serial.println("\n=== ESP32 MQTT DEBUG ===");

    WiFi.mode(WIFI_STA);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

    xTaskCreate(
        mqttPublisherTask,
        "MQTT Publisher",
        4096,
        NULL,
        1,
        NULL
    );
}

void loop() {}
