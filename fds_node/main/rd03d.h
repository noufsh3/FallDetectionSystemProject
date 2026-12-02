// rd03d.h - decoder for the Ai-Thinker RD-03D 24 GHz radar (plain C++, no SDK calls).
//
// Frame (30 bytes, ~10 per second at 256000 baud):
//   AA FF 03 00 | target1 (8) | target2 (8) | target3 (8) | 55 CC
// Target: x int16, y int16, speed int16, resolution uint16 (little endian).
// Signed fields use bit 15 as the sign: 1 = positive, 0 = negative.
// x = lateral mm, y = forward mm, speed = radial cm/s.
// Layout follows the ESPHome rd03d driver. Some modules send 0xAD as the first
// header byte; both are accepted.
#pragma once
#include <math.h>
#include <stdint.h>

namespace rd03d {

static const uint8_t HEADER_LEN = 4;
static const uint8_t TARGET_LEN = 8;
static const uint8_t MAX_TARGETS = 3;
static const uint8_t FRAME_LEN = HEADER_LEN + MAX_TARGETS * TARGET_LEN + 2;  // 30

struct Target {
  bool present;
  int16_t x_mm, y_mm, speed_cms;
  uint16_t resolution_mm;
  bool speed_valid;
};

struct Frame {
  Target t[MAX_TARGETS];
  uint8_t count;
};

inline int16_t decodeSigned(uint8_t lo, uint8_t hi) {
  int16_t mag = (int16_t)(((hi & 0x7F) << 8) | lo);
  return (hi & 0x80) ? mag : (int16_t)(-mag);
}

inline void decodeFrame(const uint8_t *b, Frame &f) {
  f.count = 0;
  for (uint8_t i = 0; i < MAX_TARGETS; i++) {
    const uint8_t *p = b + HEADER_LEN + i * TARGET_LEN;
    Target &t = f.t[i];
    t.x_mm = decodeSigned(p[0], p[1]);
    t.y_mm = decodeSigned(p[2], p[3]);
    t.speed_cms = decodeSigned(p[4], p[5]);
    t.resolution_mm = (uint16_t)((p[7] << 8) | p[6]);
    t.present = (t.x_mm != 0 || t.y_mm != 0);
    // |248| / |256| cm/s = "no valid Doppler reading" (same filter as ESPHome)
    int16_t s = t.speed_cms < 0 ? (int16_t)(-t.speed_cms) : t.speed_cms;
    t.speed_valid = (s != 248 && s != 256);
    if (t.present) f.count++;
  }
}

// Byte-at-a-time stream parser; resynchronises on the header after noise.
class Parser {
 public:
  bool feed(uint8_t b, Frame &out) {
    if (pos_ == 0) {
      if (b == 0xAA || b == 0xAD) buf_[pos_++] = b;
      return false;
    }
    if (pos_ < HEADER_LEN) {
      static const uint8_t H[HEADER_LEN] = {0x00, 0xFF, 0x03, 0x00};
      if (b == H[pos_]) {
        buf_[pos_++] = b;
      } else if (b == 0xAA || b == 0xAD) {
        buf_[0] = b;
        pos_ = 1;
      } else {
        pos_ = 0;
      }
      return false;
    }
    buf_[pos_++] = b;
    if (pos_ < FRAME_LEN) return false;
    pos_ = 0;
    if (buf_[FRAME_LEN - 2] == 0x55 && buf_[FRAME_LEN - 1] == 0xCC) {
      decodeFrame(buf_, out);
      good_++;
      return true;
    }
    bad_++;
    return false;
  }
  uint32_t goodFrames() const { return good_; }
  uint32_t badFrames() const { return bad_; }

 private:
  uint8_t buf_[FRAME_LEN];
  uint8_t pos_ = 0;
  uint32_t good_ = 0, bad_ = 0;
};

// 12-byte command: multi = true -> multi-target (up to 3), false -> single target.
inline void buildModeCommand(bool multi, uint8_t out[12]) {
  const uint8_t c[12] = {0xFD, 0xFC, 0xFB, 0xFA, 0x02, 0x00,
                         (uint8_t)(multi ? 0x90 : 0x80), 0x00,
                         0x04, 0x03, 0x02, 0x01};
  for (int i = 0; i < 12; i++) out[i] = c[i];
}

// Build a frame (used by the host tests and handy for debugging).
inline void encodeSigned(int16_t v, uint8_t &lo, uint8_t &hi) {
  uint16_t mag = (uint16_t)(v < 0 ? -v : v) & 0x7FFF;
  lo = mag & 0xFF;
  hi = (uint8_t)((mag >> 8) | (v >= 0 ? 0x80 : 0x00));
}
inline void encodeFrame(const Target t[MAX_TARGETS], uint8_t out[FRAME_LEN]) {
  out[0] = 0xAA; out[1] = 0xFF; out[2] = 0x03; out[3] = 0x00;
  for (int i = 0; i < MAX_TARGETS; i++) {
    uint8_t *p = out + HEADER_LEN + i * TARGET_LEN;
    if (!t[i].present) { for (int k = 0; k < TARGET_LEN; k++) p[k] = 0; continue; }
    encodeSigned(t[i].x_mm, p[0], p[1]);
    encodeSigned(t[i].y_mm, p[2], p[3]);
    encodeSigned(t[i].speed_cms, p[4], p[5]);
    p[6] = t[i].resolution_mm & 0xFF; p[7] = t[i].resolution_mm >> 8;
  }
  out[FRAME_LEN - 2] = 0x55; out[FRAME_LEN - 1] = 0xCC;
}

}  // namespace rd03d
