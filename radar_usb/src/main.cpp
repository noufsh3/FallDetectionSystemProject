// RadarSensor.h, ONE target, no Wi-Fi.
// Sends X,Y,Speed over USB (mm, cm/s). The six zeros are the two unused targets the PC page expects.
#include <Arduino.h>
#include <RadarSensor.h>

RadarSensor radar(16, 15, Serial1);  // RX, TX pins to sensor TX, RX pins

void setup() {
  Serial.begin(115200);
  radar.begin(256000);
}

void loop() {
  static int modeSent = 0;  // ask for one target at 1 s and again at 4 s, in case the radar missed it
  if ((modeSent == 0 && millis() > 1000) || (modeSent == 1 && millis() > 4000)) {
    radar.setMultiTarget(false);
    modeSent++;
  }
  if (radar.update()) {
    RadarTarget tgt = radar.getTarget();
    Serial.printf("%d,%d,%.0f,0,0,0,0,0,0\n", tgt.x, tgt.y, tgt.speed);
  }
}
