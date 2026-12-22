// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Geelen Audio contributors
//
// USB Audio Class playback producer. Host PCM → StreamBuffer → usb_pump
// (Core 1 prio 12) → resample to 44.1 kHz → AudioEngine::feedPCM.
//
// UAC is implemented with espressif/usb_device_uac (TinyUSB). esp_tinyusb
// does not expose the AUDIO class; mixing it with usb_device_uac is
// unsupported. Console in USB mode stays on UART; flash via ROM download
// (hold BOOT) or UART. Other S3 modes keep USB-Serial-JTAG.

#include "idf_usb_audio.h"

#if HAL_HAS_USB_AUDIO

#include "audio_engine.h"
#include "idf_audio_arbitrator.h"
#include "idf_config_manager.h"
#include "idf_events.h"
#include "idf_identity.h"
#include "idf_logs.h"
#include "idf_voice_feedback.h"
#include "idf_volume.h"

#include "usb_device_uac.h"

#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "driver/usb_serial_jtag.h"
#include "soc/soc.h"
#ifdef CONFIG_SOC_USB_SERIAL_JTAG_SUPPORTED
#include "soc/usb_serial_jtag_reg.h"
#endif

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/stream_buffer.h"
#include "freertos/idf_additions.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <cstdlib>

namespace geelen_idf {

namespace {

constexpr const char* TAG = "usb-audio";

#ifndef CONFIG_UAC_SAMPLE_RATE
#define CONFIG_UAC_SAMPLE_RATE 48000
#endif

constexpr size_t kPcmSbBytes = 24 * 1024;
constexpr uint32_t kHostRateHz = (uint32_t)CONFIG_UAC_SAMPLE_RATE;
constexpr uint32_t kIdleStopUs = 250000;

geelen::AudioEngine* s_engine = nullptr;
ConfigManager* s_cfg = nullptr;
StreamBufferHandle_t s_pcm_sb = nullptr;
StaticStreamBuffer_t s_pcm_sb_struct{};
uint8_t* s_pcm_sb_storage = nullptr;

// Kept off pumpTask's stack so the task fits comfortably inside 4096 B DRAM.
uint8_t s_pump_rx[1024];
int16_t s_resample_win[(256 + 1) * 2];
int16_t s_resample_out[280 * 2];
uint8_t s_dump_buf[256];

std::atomic<bool> s_up{false};
std::atomic<bool> s_streaming{false};
std::atomic<bool> s_streaming_evt_pending{false};
std::atomic<uint64_t> s_last_pcm_us{0};
std::atomic<bool> s_pcm_flush{false};
std::atomic<uint32_t> s_sb_drops{0};

uint32_t s_pos_q16 = 0;
int16_t s_carry_frame[2] = {0, 0};
bool s_have_carry = false;
int32_t s_drift_ppm = 0;
// Integral clock-drift trim (ppm, Q8 fractional ppm) so host/I2S crystal offset
// cannot cause steady-state droop past the 5 ms low-water mark.
int32_t s_drift_int_q8 = 0;

// HID Consumer Control host volume/mute/media sync (runs off audio/encoder path via esp_timer).
constexpr uint16_t kHidUsageNone      = 0x0000;
constexpr uint16_t kHidUsageNextTrack = 0x00B5;
constexpr uint16_t kHidUsageMute      = 0x00E2;
constexpr uint16_t kHidUsageVolUp     = 0x00E9;
constexpr uint16_t kHidUsageVolDn     = 0x00EA;

portMUX_TYPE s_hid_mux = portMUX_INITIALIZER_UNLOCKED;
uint8_t s_host_vol_pct = 100;
bool s_host_muted = false;
uint8_t s_target_vol_pct = 100;
bool s_target_muted = false;
bool s_hid_sync_requested = false;
bool s_hid_next_pending = false;
bool s_hid_key_pressed = false;
int16_t s_hid_vol_delta = 0;
uint8_t s_hid_mute_toggles = 0;
uint8_t s_hid_mute_attempts = 0;
uint8_t s_hid_stall_steps = 0;
uint8_t s_hid_next_retries = 0;
uint8_t s_hid_last_host_vol = 100;
uint8_t s_hid_steps_budget = 0;
int64_t s_hid_sync_until_us = 0;
int64_t s_hid_mute_cooldown_us = 0;
esp_timer_handle_t s_hid_timer = nullptr;

void hidSyncTimerCb(void* /*arg*/) {
  if (!s_hid_timer) return;
  const int64_t now = esp_timer_get_time();

  bool pressed = false;
  taskENTER_CRITICAL(&s_hid_mux);
  pressed = s_hid_key_pressed;
  taskEXIT_CRITICAL(&s_hid_mux);

  if (pressed) {
    if (uac_device_hid_consumer_report(kHidUsageNone)) {
      bool keep_running = false;
      taskENTER_CRITICAL(&s_hid_mux);
      s_hid_key_pressed = false;
      if (s_hid_sync_requested || s_hid_vol_delta != 0) {
        s_hid_sync_until_us = now + 200000;
      }
      keep_running = s_up.load(std::memory_order_relaxed) &&
                     (s_hid_next_pending || s_hid_mute_toggles > 0 || s_hid_vol_delta != 0 ||
                      (s_hid_sync_requested && s_hid_steps_budget > 0));
      taskEXIT_CRITICAL(&s_hid_mux);
      if (keep_running) {
        esp_timer_start_once(s_hid_timer, 16000);
      }
      return;
    }
    bool retry = false;
    taskENTER_CRITICAL(&s_hid_mux);
    if (s_up.load(std::memory_order_relaxed) &&
        (s_hid_next_pending || s_hid_mute_toggles > 0 || s_hid_vol_delta != 0 || s_hid_steps_budget > 0)) {
      if (s_hid_sync_requested && s_hid_steps_budget > 0) s_hid_steps_budget--;
      retry = true;
    } else {
      s_hid_key_pressed = false;
      s_hid_sync_requested = false;
      s_hid_next_pending = false;
      s_hid_vol_delta = 0;
      s_hid_mute_toggles = 0;
    }
    taskEXIT_CRITICAL(&s_hid_mux);
    if (retry) {
      esp_timer_start_once(s_hid_timer, 16000);
    }
    return;
  }

  uint16_t usage = kHidUsageNone;
  uint32_t next_delay_us = 0;
  bool stalled_vol = false;
  bool sending_next = false;
  bool sending_rel = false;

  taskENTER_CRITICAL(&s_hid_mux);
  if (!s_up.load(std::memory_order_relaxed)) {
    s_hid_sync_requested = false;
    s_hid_next_pending = false;
    s_hid_vol_delta = 0;
    s_hid_mute_toggles = 0;
  } else if (s_hid_next_pending) {
    usage = kHidUsageNextTrack;
    sending_next = true;
  } else if (s_hid_mute_toggles > 0) {
    if (now >= s_hid_mute_cooldown_us) {
      usage = kHidUsageMute;
      s_hid_mute_toggles--;
      s_hid_mute_cooldown_us = now + 150000;
      sending_rel = true;
    } else {
      next_delay_us = 30000;
    }
  } else if (s_hid_vol_delta > 0) {
    usage = kHidUsageVolUp;
    s_hid_vol_delta--;
    sending_rel = true;
  } else if (s_hid_vol_delta < 0) {
    usage = kHidUsageVolDn;
    s_hid_vol_delta++;
    sending_rel = true;
  } else if (!s_hid_sync_requested || s_hid_steps_budget == 0) {
    s_hid_sync_requested = false;
  } else if (s_target_muted) {
    if (!s_host_muted && now >= s_hid_mute_cooldown_us && s_hid_mute_attempts < 2) {
      usage = kHidUsageMute;
      s_hid_mute_attempts++;
      s_hid_mute_cooldown_us = now + 150000;
    } else if (!s_host_muted && s_hid_mute_attempts < 2) {
      next_delay_us = 30000;
    } else {
      s_hid_sync_requested = false;
    }
  } else {
    if (s_host_muted) {
      if (now >= s_hid_mute_cooldown_us && s_hid_mute_attempts < 2) {
        usage = kHidUsageMute;
        s_hid_mute_attempts++;
        s_hid_mute_cooldown_us = now + 150000;
      } else if (s_hid_mute_attempts < 2) {
        next_delay_us = 30000;
      } else {
        s_hid_sync_requested = false;
      }
    } else {
      const int diff = static_cast<int>(s_target_vol_pct) - static_cast<int>(s_host_vol_pct);
      const bool need_up = (s_target_vol_pct == 100 && s_host_vol_pct < 100) || diff >= 2;
      const bool need_dn = (s_target_vol_pct == 0 && s_host_vol_pct > 0) || diff <= -2;
      if (need_up || need_dn) {
        if (s_hid_stall_steps >= 4) {
          s_hid_sync_requested = false;
        } else {
          usage = need_up ? kHidUsageVolUp : kHidUsageVolDn;
          stalled_vol = true;
        }
      } else {
        s_hid_sync_requested = false;
      }
    }
  }
  taskEXIT_CRITICAL(&s_hid_mux);

  if (usage != kHidUsageNone) {
    if (uac_device_hid_consumer_report(usage)) {
      taskENTER_CRITICAL(&s_hid_mux);
      s_hid_key_pressed = true;
      if (sending_next) {
        s_hid_next_pending = false;
        s_hid_next_retries = 0;
      } else if (!sending_rel) {
        if (s_hid_steps_budget > 0) s_hid_steps_budget--;
        if (stalled_vol) s_hid_stall_steps++;
        s_hid_sync_until_us = esp_timer_get_time() + 250000;
      } else if (s_hid_vol_delta != 0) {
        s_hid_sync_until_us = esp_timer_get_time() + 200000;
      }
      taskEXIT_CRITICAL(&s_hid_mux);
      esp_timer_start_once(s_hid_timer, 10000);
    } else {
      bool retry = false;
      taskENTER_CRITICAL(&s_hid_mux);
      if (sending_next) {
        if (s_up.load(std::memory_order_relaxed) && s_hid_next_retries < 6) {
          s_hid_next_retries++;
          retry = true;
        } else {
          s_hid_next_pending = false;
        }
      } else if (!sending_rel) {
        if (s_up.load(std::memory_order_relaxed) && s_hid_steps_budget > 0) {
          s_hid_steps_budget--;
          s_hid_stall_steps++;
          retry = (s_hid_stall_steps < 6);
        }
        if (!retry) s_hid_sync_requested = false;
      }
      taskEXIT_CRITICAL(&s_hid_mux);
      if (retry) {
        esp_timer_start_once(s_hid_timer, 20000);
      }
    }
  } else if (next_delay_us > 0) {
    esp_timer_start_once(s_hid_timer, next_delay_us);
  }
}

extern "C" void on_volume_changed() __attribute__((weak));

void releaseUsbSerialJtag() {
#ifdef CONFIG_SOC_USB_SERIAL_JTAG_SUPPORTED
  (void)usb_serial_jtag_driver_uninstall();
#if defined(USB_SERIAL_JTAG_CONF0_REG) && defined(USB_SERIAL_JTAG_USB_PAD_ENABLE)
  CLEAR_PERI_REG_MASK(USB_SERIAL_JTAG_CONF0_REG, USB_SERIAL_JTAG_USB_PAD_ENABLE);
#endif
  ESP_LOGI(TAG, "released USB-Serial-JTAG pad for TinyUSB OTG");
#endif
}

esp_err_t uacOutputCb(uint8_t* buf, size_t len, void* /*ctx*/) {
  if (!buf || len == 0 || !s_pcm_sb) return ESP_OK;

  s_last_pcm_us.store((uint64_t)esp_timer_get_time(), std::memory_order_relaxed);
  bool was = s_streaming.exchange(true, std::memory_order_relaxed);
  if (!was) s_streaming_evt_pending.store(true, std::memory_order_release);

  if (voiceFeedbackActive() ||
      (arbitrator().isActive() && !arbitrator().canFeed(ArbOwner::Usb))) {
    return ESP_OK;
  }

  const size_t want = len & ~(size_t)3;
  if (want == 0) return ESP_OK;

  if (xPortInIsrContext()) {
    BaseType_t hpw = pdFALSE;
    const size_t space = xStreamBufferSpacesAvailable(s_pcm_sb) & ~(size_t)3;
    const size_t n = want < space ? want : space;
    if (n > 0) {
      (void)xStreamBufferSendFromISR(s_pcm_sb, buf, n, &hpw);
    }
    if (n < want) s_sb_drops.fetch_add(1, std::memory_order_relaxed);
    if (hpw == pdTRUE) portYIELD_FROM_ISR();
  } else {
    const size_t space = xStreamBufferSpacesAvailable(s_pcm_sb) & ~(size_t)3;
    const size_t n = want < space ? want : space;
    if (n > 0) {
      (void)xStreamBufferSend(s_pcm_sb, buf, n, 0);
    }
    if (n < want) s_sb_drops.fetch_add(1, std::memory_order_relaxed);
  }
  return ESP_OK;
}

void uacMuteCb(uint32_t mute, void* /*ctx*/) {
  if (!s_cfg) return;
  const bool m = (mute != 0);
  const int64_t now = esp_timer_get_time();
  uint8_t host_pct = 100;
  bool suppress = false;
  taskENTER_CRITICAL(&s_hid_mux);
  s_host_muted = m;
  host_pct = s_host_vol_pct;
  if (m == s_target_muted) s_hid_mute_attempts = 0;
  suppress = s_hid_sync_requested || (s_hid_vol_delta != 0) || (now < s_hid_sync_until_us);
  taskEXIT_CRITICAL(&s_hid_mux);
  if (suppress) return;
  const bool active = (!arbitrator().isActive() || arbitrator().canFeed(ArbOwner::Usb));
  volumeOnProtocolRemote(VolProto::Usb, host_pct, m, active);
}

void uacVolumeCb(uint32_t volume, void* /*ctx*/) {
  if (!s_cfg) return;
  uint8_t pct = 100;
  if (volume <= 100) pct = (uint8_t)volume;
  else if (volume > 200) pct = 0;
  const int64_t now = esp_timer_get_time();
  bool host_muted = false;
  bool suppress = false;
  taskENTER_CRITICAL(&s_hid_mux);
  s_host_vol_pct = pct;
  if (pct != s_hid_last_host_vol) {
    s_hid_stall_steps = 0;
    s_hid_last_host_vol = pct;
  }
  host_muted = s_host_muted;
  suppress = s_hid_sync_requested || (s_hid_vol_delta != 0) || (now < s_hid_sync_until_us);
  taskEXIT_CRITICAL(&s_hid_mux);
  if (suppress) return;
  const bool active = (!arbitrator().isActive() || arbitrator().canFeed(ArbOwner::Usb));
  volumeOnProtocolRemote(VolProto::Usb, pct, host_muted, active);
}

void resetResample() {
  s_pos_q16 = 0;
  s_have_carry = false;
  s_drift_ppm = 0;
  s_drift_int_q8 = 0;
}

void drainSb() {
  if (!s_pcm_sb) return;
  while (xStreamBufferBytesAvailable(s_pcm_sb) > 0) {
    (void)xStreamBufferReceive(s_pcm_sb, s_dump_buf, sizeof(s_dump_buf), 0);
  }
}

void resampleAndFeed(const uint8_t* data, uint32_t len) {
  if (!s_engine || !data || len < 4) return;
  if (voiceFeedbackActive()) return;
  const uint32_t epoch = s_engine->feedEpoch();
  if (arbitrator().isActive() && !arbitrator().canFeed(ArbOwner::Usb)) return;

  const int16_t* in = reinterpret_cast<const int16_t*>(data);
  const size_t in_frames = (len / sizeof(int16_t)) / 2;
  if (in_frames < 1) return;

  const size_t fill = s_engine->bufferedFrames();
  // Target ~50.0 ms steady-state ring fill above 17.4 ms I2S DMA (~67.4 ms total USB latency)
  // while keeping ~47 ms margin above the 3 ms (132-frame) low-water threshold so transient
  // Windows/Core-0 jitter does not trigger rebuffer storms.
  constexpr size_t kUsbTargetFrames = 2205;
  const int32_t err = s_engine->isOutputActive()
                          ? ((int32_t)fill - (int32_t)kUsbTargetFrames)
                          : 0;

  // PI clock-drift tracker around kUsbTargetFrames (zero added latency).
  // Integrates weighted by input frames only inside ±250 frames of target so
  // startup prefill or EQ/CPU bursts never wind up the integrator.
  // Keep learned crystal-offset trim across transient rebuffers; resetResample()
  // clears it on EV_USB_STOPPED (250 ms idle), flush, and arbitration leave.
  if (s_engine->isOutputActive()) {
    if (err >= -250 && err <= 250) {
      // Ki ≈ 0.5 ppm / (frame * s) at 48 kHz: delta_q8 = (err * in_frames * 128) / 48000.
      const int64_t inc_q8 = ((int64_t)err * (int64_t)in_frames * 128LL) / (int64_t)kHostRateHz;
      s_drift_int_q8 += (int32_t)inc_q8;
      constexpr int32_t kIntMaxQ8 = 2000 * 256;
      if (s_drift_int_q8 > kIntMaxQ8) s_drift_int_q8 = kIntMaxQ8;
      if (s_drift_int_q8 < -kIntMaxQ8) s_drift_int_q8 = -kIntMaxQ8;
    }
  }
  const int32_t int_ppm = s_drift_int_q8 / 256;

  // Pace USB host clock smoothly via async feedback EP (-2000..+2000 ppm).
  int32_t fb_ppm = -((err * 2000) / 1024) - int_ppm;
  if (fb_ppm > 2000) fb_ppm = 2000;
  if (fb_ppm < -2000) fb_ppm = -2000;
  uac_device_set_feedback_ppm(fb_ppm);

  // Direct 1:1 passthrough when host matches 44.1 kHz and fill is within +-1800 frames (~40ms).
  // Fall back to software drift correction if host ignores async feedback or rate differs.
  if (kHostRateHz == (uint32_t)geelen::SAMPLE_RATE && err >= -1800 && err <= 1800 &&
      !s_have_carry && int_ppm == 0) {
    s_pos_q16 = 0;
    s_drift_ppm = 0;
    s_engine->feedPCMIfEpoch(data, in_frames * 4, epoch);
    return;
  }

  // Software PI drift compensation (±2000 ppm max = ±3.5 cents, imperceptible)
  // backs up async feedback so host/I2S drift cannot drain past low_water=5 ms.
  int32_t ppm = (s_engine->isOutputActive() ? (err * 6 + int_ppm) : 0);
  if (ppm > 2000) ppm = 2000;
  if (ppm < -2000) ppm = -2000;
  s_drift_ppm = ppm;

  size_t w_frames = 0;
  size_t consumed = 0;
  while (consumed < in_frames) {
    w_frames = 0;
    if (s_have_carry) {
      s_resample_win[0] = s_carry_frame[0];
      s_resample_win[1] = s_carry_frame[1];
      w_frames = 1;
    }
    const size_t room = 256 - w_frames;
    const size_t take = (in_frames - consumed) < room ? (in_frames - consumed) : room;
    memcpy(s_resample_win + w_frames * 2, in + consumed * 2, take * 2 * sizeof(int16_t));
    w_frames += take;
    consumed += take;
    if (w_frames < 2) {
      s_carry_frame[0] = s_resample_win[0];
      s_carry_frame[1] = s_resample_win[1];
      s_have_carry = true;
      return;
    }

    const uint32_t step = (uint32_t)((((uint64_t)kHostRateHz << 16) * (uint64_t)(1000000LL + s_drift_ppm)) /
                                     ((uint64_t)geelen::SAMPLE_RATE * 1000000ULL));
    const uint32_t end_q16 = (uint32_t)((w_frames - 1) << 16);

    size_t out_frames = 0;
    while (s_pos_q16 < end_q16 && out_frames < 280) {
      const uint32_t idx = s_pos_q16 >> 16;
      const uint32_t frac = s_pos_q16 & 0xFFFF;
      const uint32_t inv = 0x10000 - frac;
      const int16_t* f0 = &s_resample_win[idx * 2];
      const int16_t* f1 = &s_resample_win[(idx + 1) * 2];
      for (int ch = 0; ch < 2; ch++) {
        int32_t v = (int32_t)((f0[ch] * (int32_t)inv + f1[ch] * (int32_t)frac) >> 16);
        s_resample_out[out_frames * 2 + ch] = (int16_t)v;
      }
      ++out_frames;
      s_pos_q16 += step;
    }

    s_carry_frame[0] = s_resample_win[(w_frames - 1) * 2];
    s_carry_frame[1] = s_resample_win[(w_frames - 1) * 2 + 1];
    s_have_carry = true;
    if (s_pos_q16 >= end_q16) s_pos_q16 -= end_q16;

    if (out_frames > 0) {
      if (arbitrator().isActive() && !arbitrator().canFeed(ArbOwner::Usb)) return;
      s_engine->feedPCMIfEpoch(reinterpret_cast<const uint8_t*>(s_resample_out),
                               out_frames * 2 * sizeof(int16_t), epoch);
    }
  }
}

void pumpTask(void* /*arg*/) {
  size_t prefix = 0;
  ESP_LOGI(TAG, "usb_pump up (core 1, prio 16, host %u Hz -> %u Hz)",
           (unsigned)kHostRateHz, (unsigned)geelen::SAMPLE_RATE);
  for (;;) {
    if (s_streaming_evt_pending.exchange(false, std::memory_order_acquire)) {
      ESP_LOGI(TAG, "USB audio streaming started");
      eventPost(EV_USB_STREAMING, nullptr, 0);
    }

    if (arbitrator().isActive() && !arbitrator().canFeed(ArbOwner::Usb)) {
      drainSb();
      prefix = 0;
      resetResample();
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }

    if (s_pcm_flush.exchange(false, std::memory_order_relaxed)) {
      drainSb();
      prefix = 0;
      resetResample();
    }

    const uint64_t now = (uint64_t)esp_timer_get_time();
    const uint64_t last = s_last_pcm_us.load(std::memory_order_relaxed);
    if (s_streaming.load(std::memory_order_relaxed) && last != 0 &&
        (now - last) > kIdleStopUs) {
      if (s_streaming.exchange(false, std::memory_order_relaxed)) {
        eventPost(EV_USB_STOPPED, nullptr, 0);
        // Drain stale tail immediately so a soon-after stream start cannot get
        // flushed mid-startup by a deferred flag.
        drainSb();
        prefix = 0;
        resetResample();
        if (s_engine && !s_engine->isOutputActive() && !voiceFeedbackActive() &&
            (!arbitrator().isActive() || arbitrator().canFeed(ArbOwner::Usb))) {
          s_engine->flush();
        }
      }
    }

    const size_t n = xStreamBufferReceive(s_pcm_sb, s_pump_rx + prefix, sizeof(s_pump_rx) - prefix,
                                          pdMS_TO_TICKS(20));
    const uint32_t drops = s_sb_drops.exchange(0, std::memory_order_relaxed);
    if (drops > 0) {
      ESP_LOGW(TAG, "pcm StreamBuffer overflow drops=%lu", (unsigned long)drops);
    }
    const size_t total = prefix + n;
    const size_t aligned = total & ~(size_t)3;
    if (aligned >= 4) {
      resampleAndFeed(s_pump_rx, (uint32_t)aligned);
    }
    prefix = total - aligned;
    if (prefix > 0 && aligned > 0) memmove(s_pump_rx, s_pump_rx + aligned, prefix);
  }
}

}  // namespace

bool usbAudioBegin(geelen::AudioEngine* engine, ConfigManager* cfg, const char* device_name) {
  if (s_up.load(std::memory_order_relaxed)) return true;
  if (!engine) return false;
  s_engine = engine;
  s_cfg = cfg;
  const char* prod_name = (device_name && device_name[0]) ? device_name : kDefaultDeviceName;
  char host[HOSTNAME_MAX] = {0};
  if (s_cfg) s_cfg->getHostname(host, sizeof(host));
  if (!host[0] && !identityCopyHostname(host, sizeof(host))) {
    snprintf(host, sizeof(host), "%s", kFallbackHost);
  }
  uint8_t mac[6] = {0};
  (void)esp_read_mac(mac, ESP_MAC_WIFI_STA);
  // Derive USB iSerialNumber deterministically from board MAC + configured hostname + friendly name
  // so Windows re-reads iProduct when renamed while keeping the same endpoint across reboots.
  uint64_t fnv = 14695981039346656037ULL;
  auto hash_bytes = [&](const void* ptr, size_t n) {
    const uint8_t* p = (const uint8_t*)ptr;
    for (size_t i = 0; i < n; ++i) {
      fnv ^= p[i];
      fnv *= 1099511628211ULL;
    }
  };
  hash_bytes(mac, sizeof(mac));
  hash_bytes("|", 1);
  hash_bytes(host, strlen(host));
  hash_bytes("|", 1);
  hash_bytes(prod_name, strlen(prod_name));
  char serial_hex[20] = {0};
  snprintf(serial_hex, sizeof(serial_hex), "%016llX", (unsigned long long)fnv);
  uac_device_set_identity(prod_name, serial_hex);

  releaseUsbSerialJtag();

  if (!s_pcm_sb) {
    if (!s_pcm_sb_storage) {
      s_pcm_sb_storage = (uint8_t*)heap_caps_malloc(kPcmSbBytes, MALLOC_CAP_SPIRAM);
    }
    if (!s_pcm_sb_storage) {
      ESP_LOGE(TAG, "StreamBuffer storage alloc failed");
      return false;
    }
    s_pcm_sb = xStreamBufferCreateStatic(kPcmSbBytes, 192, s_pcm_sb_storage, &s_pcm_sb_struct);
    if (!s_pcm_sb) {
      ESP_LOGE(TAG, "StreamBuffer create failed");
      return false;
    }
  }

  // USB mode uses 6 * 128 = 768-frame DMA (~17.4 ms); 70 ms prefill (~3087 frames) lands
  // near ~2319 frames after DMA prime (~67.4 ms total latency, ~47 ms margin above 3 ms low-water).
  s_engine->setPrefillConfig(70, 3);

  if (xTaskCreatePinnedToCore(pumpTask, "usb_pump", 4096, nullptr, 16, nullptr, 1) != pdPASS) {
    ESP_LOGE(TAG, "usb_pump task create failed");
    return false;
  }

  uac_device_config_t uac_cfg = {};
  uac_cfg.skip_tinyusb_init = false;
  uac_cfg.output_cb = uacOutputCb;
  uac_cfg.input_cb = nullptr;
  uac_cfg.set_mute_cb = uacMuteCb;
  uac_cfg.set_volume_cb = uacVolumeCb;
  uac_cfg.cb_ctx = nullptr;

  esp_err_t err = uac_device_init(&uac_cfg);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "uac_device_init failed: %s", esp_err_to_name(err));
    return false;
  }

  esp_timer_create_args_t targs{};
  targs.callback = &hidSyncTimerCb;
  targs.name = "usb-hid-vol";
  targs.skip_unhandled_events = true;
  if (esp_timer_create(&targs, &s_hid_timer) != ESP_OK) {
    s_hid_timer = nullptr;
  }

  s_up.store(true, std::memory_order_relaxed);
  eventPost(EV_USB_MOUNTED, nullptr, 0);
  ESP_LOGI(TAG, "UAC speaker up (%u Hz 16-bit stereo, identity '%s', serial '%s')",
           (unsigned)kHostRateHz, prod_name, serial_hex);
  return true;
}

void usbAudioSetHostVolumePct(uint8_t pct, bool muted) {
  if (!s_hid_timer || !s_up.load(std::memory_order_relaxed)) return;
  if (pct > VOLUME_MAX) pct = VOLUME_MAX;
  const int64_t now = esp_timer_get_time();

  bool need_start = false;
  taskENTER_CRITICAL(&s_hid_mux);
  s_target_vol_pct = pct;
  s_target_muted = muted;
  s_hid_vol_delta = 0;
  s_hid_mute_toggles = 0;
  s_hid_mute_attempts = 0;
  s_hid_stall_steps = 0;
  s_hid_last_host_vol = s_host_vol_pct;
  s_hid_steps_budget = 64;
  s_hid_sync_until_us = now + 250000;
  const int diff = static_cast<int>(pct) - static_cast<int>(s_host_vol_pct);
  const bool need_vol = !muted && !s_host_muted &&
                        ((pct == 100 && s_host_vol_pct < 100) ||
                         (pct == 0 && s_host_vol_pct > 0) ||
                         diff >= 2 || diff <= -2);
  const bool need_mute = (muted != s_host_muted);
  if (need_mute || need_vol) {
    s_hid_sync_requested = true;
    need_start = true;
  } else {
    s_hid_sync_requested = false;
  }
  taskEXIT_CRITICAL(&s_hid_mux);

  if (need_start && !esp_timer_is_active(s_hid_timer)) {
    esp_timer_start_once(s_hid_timer, 1000);
  }
}

void usbAudioStepHidVolume(int clicks) {
  if (!s_hid_timer || !s_up.load(std::memory_order_relaxed) || clicks == 0) return;
  const int64_t now = esp_timer_get_time();
  taskENTER_CRITICAL(&s_hid_mux);
  s_hid_sync_requested = false;
  int next = (int)s_hid_vol_delta + clicks;
  if (next > 50) next = 50;
  if (next < -50) next = -50;
  s_hid_vol_delta = (int16_t)next;
  if (abs(next) > 1) {
    s_hid_sync_until_us = now + 200000;
  } else {
    s_hid_sync_until_us = 0;
  }
  taskEXIT_CRITICAL(&s_hid_mux);
  if (!esp_timer_is_active(s_hid_timer)) {
    esp_timer_start_once(s_hid_timer, 1000);
  }
}

void usbAudioToggleHidMute() {
  if (!s_hid_timer || !s_up.load(std::memory_order_relaxed)) return;
  taskENTER_CRITICAL(&s_hid_mux);
  s_hid_sync_requested = false;
  if (s_hid_mute_toggles < 4) s_hid_mute_toggles++;
  taskEXIT_CRITICAL(&s_hid_mux);
  if (!esp_timer_is_active(s_hid_timer)) {
    esp_timer_start_once(s_hid_timer, 1000);
  }
}

bool usbAudioIsHostMuted() {
  bool m = false;
  taskENTER_CRITICAL(&s_hid_mux);
  m = s_host_muted;
  taskEXIT_CRITICAL(&s_hid_mux);
  return m;
}

void usbAudioSetKnobLogsEnabled(bool enabled) {
  uac_device_set_knob_logs_enabled(enabled);
}

bool usbAudioIsActive() {
  return s_up.load(std::memory_order_acquire) &&
         (!arbitrator().isActive() || arbitrator().canFeed(ArbOwner::Usb));
}

bool usbAudioNextTrack() {
  if (!s_hid_timer || !usbAudioIsActive()) return false;
  taskENTER_CRITICAL(&s_hid_mux);
  s_hid_next_pending = true;
  s_hid_next_retries = 0;
  taskEXIT_CRITICAL(&s_hid_mux);

  if (logsGetKnobEnabled()) {
    ESP_LOGI(TAG, "next track requested via encoder (HID Scan Next Track)");
  }
  if (!esp_timer_is_active(s_hid_timer)) {
    esp_timer_start_once(s_hid_timer, 1000);
  }
  return true;
}

bool usbAudioMounted() { return s_up.load(std::memory_order_relaxed); }
bool usbAudioStreaming() { return s_streaming.load(std::memory_order_relaxed); }
uint32_t usbAudioHostRateHz() { return kHostRateHz; }

}  // namespace geelen_idf

#endif  // HAL_HAS_USB_AUDIO
