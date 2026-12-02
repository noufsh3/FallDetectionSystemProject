#include "RadarSensor.h"
#include <math.h>

RadarSensor::RadarSensor(int8_t rxPin, int8_t txPin, HardwareSerial &serialPort)
  : radarSerial(&serialPort), _rxPin(rxPin), _txPin(txPin)
{
  target = {0.0, 0.0, 0.0, 0, 0, false};
  for (auto &t : targets) t = target;
}

void RadarSensor::begin(unsigned long baud) {
  radarSerial->begin(baud, SERIAL_8N1, _rxPin, _txPin);
}

bool RadarSensor::update() {
  static uint8_t buffer[30];
  static size_t index = 0;
  static enum {WAIT_AA, WAIT_FF, WAIT_03, WAIT_00, RECEIVE_FRAME} state = WAIT_AA;

  bool data_updated = false;

  while (radarSerial->available()) {
    uint8_t byteIn = radarSerial->read();

    switch(state) {
      case WAIT_AA:
        if (byteIn == 0xAA || byteIn == 0xAD) state = WAIT_FF;
        break;

      case WAIT_FF:
        if (byteIn == 0xFF) state = WAIT_03;
        else state = WAIT_AA;
        break;

      case WAIT_03:
        if (byteIn == 0x03) state = WAIT_00;
        else state = WAIT_AA;
        break;

      case WAIT_00:
        if (byteIn == 0x00) {
          index = 0;
          state = RECEIVE_FRAME;
        } else {
          state = WAIT_AA;
        }
        break;

      case RECEIVE_FRAME:
        buffer[index++] = byteIn;

        if (index >= 26) {
          if (buffer[24] == 0x55 && buffer[25] == 0xCC) {
            data_updated = parseData(buffer, 24);
          }
          state = WAIT_AA;
          index = 0;
        }
        break;
    }
  }

  return data_updated;
}

bool RadarSensor::parseData(const uint8_t *buf, size_t len) {
  if (len != 24) return false;

  for (int i = 0; i < 3; i++) {
    const uint8_t *p = buf + i * 8;
    uint16_t raw_x = p[0] | (p[1] << 8);
    uint16_t raw_y = p[2] | (p[3] << 8);
    uint16_t raw_speed = p[4] | (p[5] << 8);
    RadarTarget &t = targets[i];
    t.x = ((raw_x & 0x8000) ? 1 : -1) * (raw_x & 0x7FFF);
    t.y = ((raw_y & 0x8000) ? 1 : -1) * (raw_y & 0x7FFF);
    t.speed = ((raw_speed & 0x8000) ? 1 : -1) * (raw_speed & 0x7FFF);
    t.detected = t.x != 0 || t.y != 0;
    t.distance = t.detected ? sqrtf((float)t.x * t.x + (float)t.y * t.y) : 0.0f;
    t.angle = t.detected ? atan2f((float)t.x, (float)t.y) * 180.0f / PI : 0.0f;
  }
  target = targets[0];

  return true;
}

RadarTarget RadarSensor::getTarget() {
  return target;
}

RadarTarget RadarSensor::getTarget(uint8_t i) {
  return targets[i < 3 ? i : 0];
}

void RadarSensor::setMultiTarget(bool on) {
  const uint8_t c[12] = {0xFD, 0xFC, 0xFB, 0xFA, 0x02, 0x00, (uint8_t)(on ? 0x90 : 0x80), 0x00, 0x04, 0x03, 0x02, 0x01};
  radarSerial->write(c, sizeof c);
}
