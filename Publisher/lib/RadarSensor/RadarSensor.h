#ifndef RADARSENSOR_H
#define RADARSENSOR_H

#include <Arduino.h>

typedef struct RadarTarget {
  float distance;  // mm
  float angle;     // grados
  float speed;     // cm/s
  int16_t x;       // mm
  int16_t y;       // mm
  bool detected;
} RadarTarget;

class RadarSensor {
  public:
    RadarSensor(int8_t rxPin, int8_t txPin, HardwareSerial &serialPort = Serial2);
    void begin(unsigned long baud = 256000);
    bool update();
    RadarTarget getTarget();

  private:
    HardwareSerial* radarSerial;
    int8_t _rxPin;
    int8_t _txPin;
    RadarTarget target;
    bool parseData(const uint8_t *buffer, size_t len);
};

#endif
