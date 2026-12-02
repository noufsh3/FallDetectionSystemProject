#include <Arduino.h>
#include <math.h>

#define RX_PIN 16
#define TX_PIN 17

HardwareSerial Radar(1);

uint8_t frame[30];
const uint8_t header[] = {0xAA, 0xFF, 0x03, 0x00};

int indexFrame = 0;
unsigned long lastFrame = 0;
unsigned long lastPrint = 0;

int decodeValue(uint8_t low, uint8_t high) {
    uint16_t raw = low | (high << 8);
    int value = raw & 0x7FFF;
    return (raw & 0x8000) ? value : -value;
}

void setup() {
    Serial.begin(115200);
    Radar.begin(256000, SERIAL_8N1, RX_PIN, TX_PIN);

    delay(2000);
    Serial.println("Radar Started");
}

void loop() {
    while (Radar.available()) {
        uint8_t b = Radar.read();

        if (indexFrame < 4) {
            if (b == header[indexFrame]) {
                frame[indexFrame++] = b;
            } else {
                indexFrame = (b == 0xAA) ? 1 : 0;
                frame[0] = b;
            }
        } else {
            frame[indexFrame++] = b;
        }

        if (indexFrame == 30) {
            indexFrame = 0;

            if (frame[28] != 0x55 || frame[29] != 0xCC)
                continue;

            lastFrame = millis();

            if (millis() - lastPrint < 1000)
                continue;

            lastPrint = millis();
            int count = 0;

            Serial.println("------------------------");

            for (int i = 0; i < 3; i++) {
                int p = 4 + i * 8;

                int x = decodeValue(frame[p], frame[p+1]);
                int y = decodeValue(frame[p+2], frame[p+3]);
                int speed = decodeValue(frame[p+4], frame[p+5]);

                if (x == 0 && y == 0)
                    continue;

                count++;

                float distance = sqrtf(
                    (float)x*x + (float)y*y
                ) / 1000.0;

                Serial.printf("Target %d\n", i+1);
                Serial.printf("X: %d mm\n", x);
                Serial.printf("Y: %d mm\n", y);
                Serial.printf("Distance: %.2f m\n", distance);
                Serial.printf("Speed: %d cm/s\n", speed);
            }

            Serial.printf("Targets detected: %d\n", count);

            if (count == 0)
                Serial.println("No person detected");
        }
    }

    if (millis() - lastFrame > 3000 &&
        millis() - lastPrint > 1000) {
        Serial.println("No valid radar data received");
        lastPrint = millis();
    }
}
