// A/B test: what changes the radar's output? Same reading code in every phase.
#include <Arduino.h>
#include <WiFi.h>

HardwareSerial Radar(1);
static uint32_t frames, present, bytesIn;

static void pump(uint32_t ms) {
  static uint8_t f[30];
  static int n = 0;
  static const uint8_t H[4] = {0xAA, 0xFF, 0x03, 0x00};
  uint32_t t0 = millis();
  while (millis() - t0 < ms) {
    while (Radar.available()) {
      uint8_t b = Radar.read();
      bytesIn++;
      if (n < 4) {
        if (b == H[n] || (n == 0 && b == 0xAD)) f[n++] = b;
        else { n = (b == 0xAA || b == 0xAD) ? 1 : 0; f[0] = b; }
      } else f[n++] = b;
      if (n == 30) {
        n = 0;
        if (f[28] != 0x55 || f[29] != 0xCC) continue;
        frames++;
        for (int i = 0; i < 3; i++) {
          int p = 4 + i * 8;
          if (f[p] | f[p + 1] | f[p + 2] | f[p + 3]) { present++; break; }
        }
      }
    }
    delay(1);
  }
}

static void phase(const char *name, uint32_t s = 15) {
  frames = present = bytesIn = 0;
  for (uint32_t i = 0; i < s; i++) {
    pump(1000);
    if (WiFi.getMode() != WIFI_OFF && WiFi.scanComplete() != WIFI_SCAN_RUNNING) {
      WiFi.scanDelete();
      WiFi.scanNetworks(true);
    }
  }
  Serial.printf("PHASE %-28s %.1f frames/s, with a target %lu/%lu, bytes %lu (in frames %lu)\n", name, frames / (float)s,
                (unsigned long)present, (unsigned long)frames, (unsigned long)bytesIn, (unsigned long)frames * 30);
}

static void mode(uint8_t code) {
  const uint8_t c[12] = {0xFD, 0xFC, 0xFB, 0xFA, 0x02, 0x00, code, 0x00, 0x04, 0x03, 0x02, 0x01};
  Radar.write(c, 12);
  Radar.flush();
}

void setup() {
  Serial.begin(115200);
  WiFi.mode(WIFI_OFF);
  Radar.begin(256000, SERIAL_8N1, 16, 15);
  delay(2000);
}

void loop() {
  phase("1 plain, as left");
  mode(0x80); pump(500);
  phase("2 single-person command");
  mode(0x90); pump(500);
  phase("3 multi-person command");
  mode(0x80); pump(500);
  phase("4 single-person again");
  WiFi.mode(WIFI_STA);
  phase("5 single + Wi-Fi radio on");
  WiFi.scanDelete();
  WiFi.mode(WIFI_OFF);
  phase("6 single, Wi-Fi off");
  Serial.println("ROUND DONE");
}
