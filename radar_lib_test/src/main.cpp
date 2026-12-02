// Radar only, using RadarSensor.h. Listens on GPIO16, then GPIO15, 8 s each,
// so it finds the radar even if TX and RX are swapped. It never drives the pins.
#include <Arduino.h>
#include <RadarSensor.h>
RadarSensor radarA(16, -1, Serial1), radarB(15, -1, Serial1);
static void listenOn(RadarSensor &r, int pin) {
  Serial1.end();
  r.begin(256000);
  uint32_t frames = 0, t0 = millis(), shown = 0;
  while (millis() - t0 < 8000) {
    if (r.update()) {
      frames++;
      RadarTarget t = r.getTarget();
      if (millis() - shown > 300) {
        shown = millis();
        Serial.printf("GPIO%d target=%d x=%d y=%d mm dist=%.0f mm speed=%.0f cm/s\n", pin, t.detected, t.x, t.y, t.distance, t.speed);
      }
    }
    delay(2);
  }
  Serial.printf("RESULT RadarSensor.h on GPIO%d: %lu valid frames in 8 s\n", pin, (unsigned long)frames);
}
void setup() { Serial.begin(115200); }
void loop() { listenOn(radarA, 16); listenOn(radarB, 15); }
