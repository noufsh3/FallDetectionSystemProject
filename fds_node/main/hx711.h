// hx711.h - up to 4 HX711 chips sharing one SCK line (channel A, gain 128), ESP-IDF.
// Chips that are not connected are detected and left out (DT stays high: pull-up).
#pragma once
#include <stdint.h>

#include "driver/gpio.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

class HX711Group {
 public:
  static const int N = 4;

  void begin(const gpio_num_t dt[N], gpio_num_t sck) {
    sck_ = sck;
    gpio_config_t o = {};
    o.pin_bit_mask = 1ULL << sck;
    o.mode = GPIO_MODE_OUTPUT;
    gpio_config(&o);
    gpio_set_level(sck_, 0);
    for (int i = 0; i < N; i++) {
      dt_[i] = dt[i];
      gpio_config_t c = {};
      c.pin_bit_mask = 1ULL << dt[i];
      c.mode = GPIO_MODE_INPUT;
      c.pull_up_en = GPIO_PULLUP_ENABLE;
      gpio_config(&c);
    }
    startMs_ = ms();
  }

  // True when every connected chip has a new sample (10 per second). The clock is
  // shared, so they must all be read together. Waits 1.5 s at first to find the chips.
  bool ready() {
    uint32_t t = ms();
    bool any = false, all = true;
    for (int i = 0; i < N; i++) {
      bool low = gpio_get_level(dt_[i]) == 0;  // DT low = sample ready
      if (low) { lowMs_[i] = t; seen_[i] = true; }
      present_[i] = seen_[i] && t - lowMs_[i] < 1000;
      if (present_[i]) { any = true; all = all && low; }
    }
    return any && all && t - startMs_ > 1500;
  }

  bool present(int i) const { return present_[i]; }
  bool everSeen(int i) const { return seen_[i]; }

  // Call only right after ready() returned true. Fills out[] for the present chips.
  void read(int32_t out[N]) {
    uint32_t v[N] = {};
    // SCK must not stay high > 60 us or the HX711 powers down: no interruptions.
    portENTER_CRITICAL(&mux_);
    for (int b = 0; b < 24; b++) {
      gpio_set_level(sck_, 1);
      esp_rom_delay_us(1);
      for (int i = 0; i < N; i++) v[i] = (v[i] << 1) | (uint32_t)gpio_get_level(dt_[i]);
      gpio_set_level(sck_, 0);
      esp_rom_delay_us(1);
    }
    // 25th pulse selects channel A, gain 128 for the next conversion
    gpio_set_level(sck_, 1);
    esp_rom_delay_us(1);
    gpio_set_level(sck_, 0);
    esp_rom_delay_us(1);
    portEXIT_CRITICAL(&mux_);
    for (int i = 0; i < N; i++) {
      if (!present_[i]) continue;
      if (v[i] & 0x800000) v[i] |= 0xFF000000;  // sign-extend 24 -> 32 bit
      out[i] = (int32_t)v[i];
    }
  }

 private:
  static uint32_t ms() { return (uint32_t)(esp_timer_get_time() / 1000); }
  gpio_num_t dt_[N] = {GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC};
  gpio_num_t sck_ = GPIO_NUM_NC;
  uint32_t lowMs_[N] = {}, startMs_ = 0;
  bool seen_[N] = {}, present_[N] = {};
  portMUX_TYPE mux_ = portMUX_INITIALIZER_UNLOCKED;
};
