// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Geelen Audio contributors

#include "idf_led.h"

#include "hal/led.h"
#include "idf_a2dp_sink.h"
#include "idf_config_manager.h"
#include "idf_events.h"
#include "idf_state_stream.h"
#include "idf_volume.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace geelen_idf {

namespace {

constexpr const char* TAG = "led";
constexpr uint32_t kPulsePeriodTicks = 50;   // 50 × 40 ms ≈ 2.0 s
constexpr TickType_t kPulseTick = pdMS_TO_TICKS(40);
constexpr uint32_t kAnimTickMs = 30;
constexpr uint32_t kBreathPeriodTicks = 80;  // 80 × 30 ms ≈ 2.4 s
constexpr uint16_t kRainbowHueStep = 6;      // 1536 / 6 * 30 ms ≈ 7.7 s full cycle

enum class Phase : uint8_t { Boot = 0, Wifi = 1, Pairing = 2, User = 3 };

std::atomic<Phase> s_phase{Phase::Boot};
std::atomic<bool> s_wifi_up{false};
std::atomic<bool> s_a2dp_connected{false};
std::atomic<bool> s_user_takeover{false};
std::atomic<bool> s_user_dirty{false};
std::atomic<int64_t> s_vol_until_us{0};
std::atomic<uint8_t> s_vol_pct{0};
std::atomic<bool> s_vol_muted{false};
TaskHandle_t s_led_task = nullptr;
ConfigManager* s_cfg = nullptr;

constexpr int64_t kVolOverlayUs = 2000000;

bool s_last_cleared = true;
uint8_t s_last_r = 0;
uint8_t s_last_g = 0;
uint8_t s_last_b = 0;

void hw_set_rgb(uint8_t r, uint8_t g, uint8_t b, bool force) {
  if (r == 0 && g == 0 && b == 0) {
    if (!s_last_cleared || force) {
      geelen_hal::ledClear();
      s_last_cleared = true;
      s_last_r = 0;
      s_last_g = 0;
      s_last_b = 0;
    }
    return;
  }
  if (!force && !s_last_cleared && r == s_last_r && g == s_last_g && b == s_last_b) {
    return;
  }
  geelen_hal::ledSetRgb(r, g, b);
  s_last_cleared = false;
  s_last_r = r;
  s_last_g = g;
  s_last_b = b;
}

void draw_volume_bar() {
  const uint16_t n = geelen_hal::ledPixelCount();
  if (n == 0) return;
  const bool muted = s_vol_muted.load(std::memory_order_relaxed);
  const uint8_t pct = muted ? 0 : s_vol_pct.load(std::memory_order_relaxed);
  const uint32_t scaled = (uint32_t)pct * (uint32_t)n;
  const uint16_t full = (uint16_t)(scaled / 100u);
  const uint8_t frac = (uint8_t)(scaled % 100u);
  for (uint16_t i = 0; i < n; ++i) {
    uint8_t w = 0;
    if (i < full) w = 255;
    else if (i == full) w = (uint8_t)((255u * (uint16_t)frac) / 100u);
    geelen_hal::ledSetPixel(i, w, w, w);
  }
  geelen_hal::ledRefresh();
  s_last_cleared = false;
}

bool volume_overlay_active() {
  const int64_t until = s_vol_until_us.load(std::memory_order_relaxed);
  if (until <= 0) return false;
  return esp_timer_get_time() < until;
}

// 0 at t=0, 255 at half period, 0 at period. HAL then scales by max duty.
uint8_t pulse_u8(uint32_t t) {
  const float ph = (t % kPulsePeriodTicks) / (float)kPulsePeriodTicks;
  const float s = 0.5f - 0.5f * cosf(ph * 6.2831853f);
  return (uint8_t)(s * 255.f);
}

float breath_scale(uint32_t t) {
  const float ph = (t % kBreathPeriodTicks) / (float)kBreathPeriodTicks;
  const float wave = 0.5f - 0.5f * cosf(ph * 6.2831853f);
  return 0.06f + 0.94f * wave;
}

LedRgb hue_to_rgb(uint16_t hue1536) {
  const uint16_t h = hue1536 % 1536u;
  const uint8_t region = (uint8_t)(h >> 8);
  const uint8_t rem = (uint8_t)(h & 0xFFu);
  switch (region) {
    case 0:  return {255, rem, 0};
    case 1:  return {(uint8_t)(255 - rem), 255, 0};
    case 2:  return {0, 255, rem};
    case 3:  return {0, (uint8_t)(255 - rem), 255};
    case 4:  return {rem, 0, 255};
    default: return {255, 0, (uint8_t)(255 - rem)};
  }
}

void apply_steering_frame(uint32_t anim_tick, uint16_t rainbow_hue, bool force) {
  if (!s_cfg) {
    hw_set_rgb(0, 0, 0, force);
    return;
  }
  const LedColorMode mode = s_cfg->getLedColorMode();
  const LedPattern pat = s_cfg->getLedPattern();
  const uint8_t bri = s_cfg->getLedBrightness();
  if (mode == LedColorMode::Off || bri == 0) {
    hw_set_rgb(0, 0, 0, force);
    return;
  }

  LedRgb base{255, 255, 255};
  switch (mode) {
    case LedColorMode::Solid:
      base = {s_cfg->getLedR(), s_cfg->getLedG(), s_cfg->getLedB()};
      break;
    case LedColorMode::Protocol:
      base = s_cfg->getLedProtoColor(ledActiveProtoSlot(s_cfg));
      break;
    case LedColorMode::Rainbow:
      base = hue_to_rgb(rainbow_hue);
      break;
    case LedColorMode::Off:
    default:
      base = {0, 0, 0};
      break;
  }

  const float pat_k = (pat == LedPattern::Breathing) ? breath_scale(anim_tick) : 1.0f;
  const float total_k = ((float)bri / 100.0f) * pat_k;
  auto scale_ch = [total_k](uint8_t c) -> uint8_t {
    const long v = lroundf((float)c * total_k);
    if (v <= 0) return 0;
    if (v >= 255) return 255;
    return (uint8_t)v;
  };
  hw_set_rgb(scale_ch(base.r), scale_ch(base.g), scale_ch(base.b), force);
}

bool want_bt_pairing() {
  if (!s_cfg) return false;
  if (s_cfg->getAudioSource() != AudioSource::Bluetooth) return false;
  return a2dpIsDiscoverable();
}

void set_phase(Phase p) {
  if (s_phase.load(std::memory_order_relaxed) == p) return;
  s_phase.store(p, std::memory_order_relaxed);
  stateStreamMarkDirty();
}

void on_wifi_up(void*, esp_event_base_t, int32_t, void*) {
  s_wifi_up.store(true, std::memory_order_relaxed);
  if (s_led_task) xTaskNotifyGive(s_led_task);
}

void on_a2dp_connected(void*, esp_event_base_t, int32_t, void*) {
  s_a2dp_connected.store(true, std::memory_order_relaxed);
  if (s_led_task) xTaskNotifyGive(s_led_task);
}

void on_a2dp_disconnected(void*, esp_event_base_t, int32_t, void*) {
  s_a2dp_connected.store(false, std::memory_order_relaxed);
  if (s_led_task) xTaskNotifyGive(s_led_task);
}

void led_task(void*) {
  uint32_t pulse_t = 0;
  uint32_t anim_t = 0;
  uint16_t rainbow_hue = 0;
  bool green_done = false;
  bool overlay_was = false;
  for (;;) {
    Phase p = s_phase.load(std::memory_order_relaxed);
    const bool overlay = volume_overlay_active() && p != Phase::Boot &&
                         !(p == Phase::Wifi && !green_done);
    if (overlay) {
      overlay_was = true;
      draw_volume_bar();
      vTaskDelay(kPulseTick);
      continue;
    }
    if (overlay_was) {
      overlay_was = false;
      s_user_dirty.store(true, std::memory_order_relaxed);
    }

    if (s_user_takeover.load(std::memory_order_relaxed) && p != Phase::User) {
      set_phase(Phase::User);
      p = Phase::User;
      s_user_dirty.store(true, std::memory_order_relaxed);
    }

    switch (p) {
      case Phase::Boot: {
        const uint8_t v = pulse_u8(pulse_t++);
        geelen_hal::ledSetRgb(v, 0, 0);
        s_last_cleared = false;
        vTaskDelay(kPulseTick);
        if (s_wifi_up.load(std::memory_order_relaxed)) {
          pulse_t = 0;
          set_phase(Phase::Wifi);
        }
        break;
      }
      case Phase::Wifi:
        if (!green_done) {
          const uint8_t v = pulse_u8(pulse_t++);
          geelen_hal::ledSetRgb(0, v, 0);
          s_last_cleared = false;
          vTaskDelay(kPulseTick);
          if (pulse_t >= kPulsePeriodTicks) {
            green_done = true;
            hw_set_rgb(0, 0, 0, true);
          }
          break;
        }
        if (want_bt_pairing()) {
          pulse_t = 0;
          set_phase(Phase::Pairing);
        } else {
          set_phase(Phase::User);
          s_user_dirty.store(true, std::memory_order_relaxed);
        }
        break;
      case Phase::Pairing:
        if (s_a2dp_connected.load(std::memory_order_relaxed) || !want_bt_pairing()) {
          set_phase(Phase::User);
          s_user_dirty.store(true, std::memory_order_relaxed);
          break;
        }
        {
          const uint8_t v = pulse_u8(pulse_t++);
          geelen_hal::ledSetRgb(0, 0, v);
          s_last_cleared = false;
          vTaskDelay(kPulseTick);
        }
        break;
      case Phase::User: {
        if (!s_user_takeover.load(std::memory_order_relaxed) && want_bt_pairing()) {
          pulse_t = 0;
          set_phase(Phase::Pairing);
          break;
        }
        const bool dirty = s_user_dirty.exchange(false, std::memory_order_relaxed);
        apply_steering_frame(anim_t, rainbow_hue, dirty);

        const LedColorMode mode = s_cfg ? s_cfg->getLedColorMode() : LedColorMode::Off;
        const LedPattern pat = s_cfg ? s_cfg->getLedPattern() : LedPattern::Static;
        const uint8_t bri = s_cfg ? s_cfg->getLedBrightness() : 0;
        const bool animated = (mode != LedColorMode::Off && bri > 0) &&
                              (mode == LedColorMode::Rainbow || pat == LedPattern::Breathing);
        if (animated) {
          anim_t++;
          if (mode == LedColorMode::Rainbow) {
            rainbow_hue = (uint16_t)((rainbow_hue + kRainbowHueStep) % 1536u);
          }
          ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(kAnimTickMs));
        } else {
          anim_t = 0;
          ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
        }
        break;
      }
    }
  }
}

}  // namespace

void ledBegin(ConfigManager* cfg) {
  s_cfg = cfg;
  if (!geelen_hal::ledPresent()) {
    ESP_LOGI(TAG, "no WS2812 on this build");
    return;
  }
  if (!geelen_hal::ledInit()) return;

  eventRegister(EV_WIFI_UP, &on_wifi_up, nullptr);
  eventRegister(EV_A2DP_CONNECTED, &on_a2dp_connected, nullptr);
  eventRegister(EV_A2DP_DISCONNECTED, &on_a2dp_disconnected, nullptr);

#if CONFIG_IDF_TARGET_ESP32
  xTaskCreatePinnedToCoreWithCaps(&led_task, "led", 3072, nullptr, 3, &s_led_task,
                                  0, MALLOC_CAP_SPIRAM);
#else
  xTaskCreatePinnedToCore(&led_task, "led", 3072, nullptr, 3, &s_led_task, 0);
#endif
  ESP_LOGI(TAG, "animator up (core 0, prio 3, count=%u)",
           (unsigned)geelen_hal::ledPixelCount());
}

const char* ledPhaseName() {
  switch (s_phase.load(std::memory_order_relaxed)) {
    case Phase::Boot:     return "boot";
    case Phase::Wifi:     return "wifi";
    case Phase::Pairing:  return "pairing";
    case Phase::User:     return "user";
  }
  return "boot";
}

void ledTakeoverUser() {
  s_user_takeover.store(true, std::memory_order_relaxed);
  s_user_dirty.store(true, std::memory_order_relaxed);
  set_phase(Phase::User);
  if (s_led_task) xTaskNotifyGive(s_led_task);
}

void ledNotifyStateChanged() {
  s_user_dirty.store(true, std::memory_order_relaxed);
  if (s_led_task) xTaskNotifyGive(s_led_task);
}

void ledShowVolume(uint8_t pct, bool muted) {
  if (geelen_hal::ledPixelCount() <= 1) return;
  if (pct > 100) pct = 100;
  s_vol_pct.store(pct, std::memory_order_relaxed);
  s_vol_muted.store(muted, std::memory_order_relaxed);
  if (s_phase.load(std::memory_order_relaxed) == Phase::Boot) return;
  s_vol_until_us.store(esp_timer_get_time() + kVolOverlayUs, std::memory_order_relaxed);
}

LedProtoSlot ledActiveProtoSlot(const ConfigManager* /*cfg*/) {
  if (volumeIsLiveMuted()) return LedProtoSlot::Muted;
  switch (volumeActiveProto()) {
    case VolProto::Spotify:    return LedProtoSlot::Spotify;
    case VolProto::AirPlay:    return LedProtoSlot::AirPlay;
    case VolProto::DLNA:       return LedProtoSlot::Dlna;
    case VolProto::Usb:        return LedProtoSlot::Usb;
    case VolProto::Snapclient:
    default:                   return LedProtoSlot::Snapclient;
  }
}

LedRgb ledResolveActiveColor(const ConfigManager* cfg) {
  if (!cfg) return {0, 0, 0};
  switch (cfg->getLedColorMode()) {
    case LedColorMode::Solid:
      return {cfg->getLedR(), cfg->getLedG(), cfg->getLedB()};
    case LedColorMode::Protocol:
      return cfg->getLedProtoColor(ledActiveProtoSlot(cfg));
    case LedColorMode::Rainbow:
      return {255, 0, 128};
    case LedColorMode::Off:
    default:
      return {0, 0, 0};
  }
}

const char* ledProtoSlotName(LedProtoSlot slot) {
  switch (slot) {
    case LedProtoSlot::Spotify:    return "spotify";
    case LedProtoSlot::AirPlay:    return "airplay";
    case LedProtoSlot::Dlna:       return "dlna";
    case LedProtoSlot::Snapclient: return "snapclient";
    case LedProtoSlot::Usb:        return "usb";
    case LedProtoSlot::Muted:      return "muted";
    default:                       return "snapclient";
  }
}

bool ledProtoSlotFromName(const char* name, LedProtoSlot* out) {
  if (!name || !out) return false;
  if (std::strcmp(name, "spotify") == 0)    { *out = LedProtoSlot::Spotify; return true; }
  if (std::strcmp(name, "airplay") == 0)    { *out = LedProtoSlot::AirPlay; return true; }
  if (std::strcmp(name, "dlna") == 0)       { *out = LedProtoSlot::Dlna; return true; }
  if (std::strcmp(name, "snapclient") == 0) { *out = LedProtoSlot::Snapclient; return true; }
  if (std::strcmp(name, "usb") == 0)        { *out = LedProtoSlot::Usb; return true; }
  if (std::strcmp(name, "muted") == 0)      { *out = LedProtoSlot::Muted; return true; }
  return false;
}

const char* ledColorModeName(LedColorMode mode) {
  switch (mode) {
    case LedColorMode::Off:      return "off";
    case LedColorMode::Solid:    return "solid";
    case LedColorMode::Protocol: return "protocol";
    case LedColorMode::Rainbow:  return "rainbow";
    default:                     return "off";
  }
}

bool ledColorModeFromName(const char* name, LedColorMode* out) {
  if (!name || !out) return false;
  if (std::strcmp(name, "off") == 0)             { *out = LedColorMode::Off; return true; }
  if (std::strcmp(name, "solid") == 0)           { *out = LedColorMode::Solid; return true; }
  if (std::strcmp(name, "protocol") == 0 ||
      std::strcmp(name, "protocol_mapped") == 0) { *out = LedColorMode::Protocol; return true; }
  if (std::strcmp(name, "rainbow") == 0 ||
      std::strcmp(name, "rainbow_cycle") == 0)   { *out = LedColorMode::Rainbow; return true; }
  return false;
}

const char* ledPatternName(LedPattern pat) {
  switch (pat) {
    case LedPattern::Breathing: return "breathing";
    case LedPattern::Static:
    default:                    return "static";
  }
}

bool ledPatternFromName(const char* name, LedPattern* out) {
  if (!name || !out) return false;
  if (std::strcmp(name, "static") == 0)    { *out = LedPattern::Static; return true; }
  if (std::strcmp(name, "breathing") == 0) { *out = LedPattern::Breathing; return true; }
  return false;
}

}  // namespace geelen_idf
