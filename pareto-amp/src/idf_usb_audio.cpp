// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Geelen Audio contributors
//
// USB Audio Class playback producer. Host PCM → StreamBuffer → usb_pump
// (Core 1 prio 16) → resample to 44.1 kHz → AudioEngine::feedPCM.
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
#include "esp_system.h"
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
std::atomic<bool> s_mounted{false};
std::atomic<bool> s_streaming{false};
std::atomic<bool> s_streaming_evt_pending{false};
std::atomic<uint64_t> s_last_pcm_us{0};
std::atomic<bool> s_pcm_flush{false};
std::atomic<uint32_t> s_sb_drops{0};

uint32_t s_pos_q16 = 0;
int16_t s_carry_frame[2] = {0, 0};
bool s_have_carry = false;
int32_t s_drift_ppm = 0;
// Low-pass filtered ring error (frames, Q8) removes the 344 Hz 128-frame DMA-pop sawtooth.
int32_t s_err_filt_q8 = 0;
// Integral clock-drift trim (ppm, Q8 fractional ppm) so host/I2S crystal offset
// cannot cause steady-state droop past the low-water mark.
int32_t s_drift_int_q8 = 0;

// Lightweight lock-free USB RX diagnostics (logged once/sec only when audio_stats_log is ON).
std::atomic<uint32_t> s_rx_pkts{0};
std::atomic<uint32_t> s_rx_bytes{0};
std::atomic<uint32_t> s_rx_gap_max_us{0};
std::atomic<uint32_t> s_rx_sz_min{0xFFFFFFFFU};
std::atomic<uint32_t> s_rx_sz_max{0};
uint64_t s_rx_prev_us = 0;
uint64_t s_last_usb_stats_us = 0;
uint32_t s_active_frames = 0;
size_t s_stat_fill_min = SIZE_MAX;
size_t s_stat_fill_max = 0;
uint32_t s_stat_sb_drops = 0;
uint64_t s_last_overflow_log_us = 0;

// HID Consumer Control host volume/mute/media sync (runs off audio/encoder path via esp_timer).
constexpr uint16_t kHidUsageNone      = 0x0000;
constexpr uint16_t kHidUsageNextTrack = 0x00B5;
constexpr uint16_t kHidUsagePrevTrack = 0x00B6;
constexpr uint16_t kHidUsageStop      = 0x00B7;
constexpr uint16_t kHidUsagePlayPause = 0x00CD;
constexpr uint16_t kHidUsageMute      = 0x00E2;
constexpr uint16_t kHidUsageVolUp     = 0x00E9;
constexpr uint16_t kHidUsageVolDn     = 0x00EA;

portMUX_TYPE s_hid_mux = portMUX_INITIALIZER_UNLOCKED;
uint8_t s_host_vol_pct = 100;
bool s_host_muted = false;
uint8_t s_target_vol_pct = 100;
bool s_target_muted = false;
bool s_hid_sync_requested = false;
uint16_t s_hid_media_usage = kHidUsageNone;
bool s_hid_key_pressed = false;
int16_t s_hid_vol_delta = 0;
uint8_t s_hid_mute_toggles = 0;
uint8_t s_hid_mute_attempts = 0;
uint8_t s_hid_stall_steps = 0;
uint8_t s_hid_media_retries = 0;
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
                     (s_hid_media_usage != kHidUsageNone || s_hid_mute_toggles > 0 || s_hid_vol_delta != 0 ||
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
        (s_hid_media_usage != kHidUsageNone || s_hid_mute_toggles > 0 || s_hid_vol_delta != 0 || s_hid_steps_budget > 0)) {
      if (s_hid_sync_requested && s_hid_steps_budget > 0) s_hid_steps_budget--;
      retry = true;
    } else {
      s_hid_key_pressed = false;
      s_hid_sync_requested = false;
      s_hid_media_usage = kHidUsageNone;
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
    s_hid_media_usage = kHidUsageNone;
    s_hid_vol_delta = 0;
    s_hid_mute_toggles = 0;
  } else if (s_hid_media_usage != kHidUsageNone) {
    usage = s_hid_media_usage;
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
        s_hid_media_usage = kHidUsageNone;
        s_hid_media_retries = 0;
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
        if (s_up.load(std::memory_order_relaxed) && s_hid_media_retries < 6) {
          s_hid_media_retries++;
          retry = true;
        } else {
          s_hid_media_usage = kHidUsageNone;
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

void restoreUsbSerialJtag() {
#ifdef CONFIG_SOC_USB_SERIAL_JTAG_SUPPORTED
  // esp_restart() does not reset USB PHY / pad state. Re-enable the pad and
  // driver so /dev/ttyACM0 comes back without a cable reseat.
#if defined(USB_SERIAL_JTAG_CONF0_REG) && defined(USB_SERIAL_JTAG_USB_PAD_ENABLE)
  SET_PERI_REG_MASK(USB_SERIAL_JTAG_CONF0_REG, USB_SERIAL_JTAG_USB_PAD_ENABLE);
#endif
  if (!usb_serial_jtag_is_driver_installed()) {
    usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    const esp_err_t err = usb_serial_jtag_driver_install(&cfg);
    if (err != ESP_OK) {
      ESP_LOGW(TAG, "USB-Serial-JTAG driver restore failed: %s", esp_err_to_name(err));
    }
  }
  ESP_LOGI(TAG, "restored USB-Serial-JTAG pad");
#endif
}

void onUsbMountChanged(bool mounted) {
  const bool was = s_mounted.exchange(mounted, std::memory_order_acq_rel);
  if (mounted && !was) {
    eventPost(EV_USB_MOUNTED, nullptr, 0);
    ESP_LOGI(TAG, "USB host enumerated the UAC gadget");
  } else if (!mounted && was) {
    s_pcm_flush.store(true, std::memory_order_release);
    s_streaming.store(false, std::memory_order_relaxed);
    ESP_LOGI(TAG, "USB host unmounted the UAC gadget");
  }
}

void usbShutdownRestore(void) {
  usbAudioEnd();
}

esp_err_t uacOutputCb(uint8_t* buf, size_t len, void* /*ctx*/) {
  if (!buf || len == 0 || !s_pcm_sb) return ESP_OK;

  const uint64_t now_us = (uint64_t)esp_timer_get_time();
  s_last_pcm_us.store(now_us, std::memory_order_release);
  bool was = s_streaming.exchange(true, std::memory_order_relaxed);
  if (!was) {
    s_streaming_evt_pending.store(true, std::memory_order_release);
    s_rx_prev_us = now_us;
  } else {
    const uint64_t prev = s_rx_prev_us;
    s_rx_prev_us = now_us;
    if (prev != 0 && now_us >= prev) {
      const uint64_t gap = now_us - prev;
      const uint32_t gap32 = (gap > 0xFFFFFFFFULL) ? 0xFFFFFFFFU : (uint32_t)gap;
      uint32_t cur_max = s_rx_gap_max_us.load(std::memory_order_relaxed);
      while (gap32 > cur_max &&
             !s_rx_gap_max_us.compare_exchange_weak(cur_max, gap32, std::memory_order_relaxed)) {
      }
    }
  }
  s_rx_pkts.fetch_add(1, std::memory_order_relaxed);
  s_rx_bytes.fetch_add((uint32_t)len, std::memory_order_relaxed);
  const uint32_t len32 = (uint32_t)len;
  uint32_t cur_min = s_rx_sz_min.load(std::memory_order_relaxed);
  while (len32 < cur_min &&
         !s_rx_sz_min.compare_exchange_weak(cur_min, len32, std::memory_order_relaxed)) {
  }
  uint32_t cur_sz_max = s_rx_sz_max.load(std::memory_order_relaxed);
  while (len32 > cur_sz_max &&
         !s_rx_sz_max.compare_exchange_weak(cur_sz_max, len32, std::memory_order_relaxed)) {
  }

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

void resetResample(bool keep_int = false) {
  s_pos_q16 = 0;
  s_have_carry = false;
  s_err_filt_q8 = 0;
  s_active_frames = 0;
  if (!keep_int) {
    s_drift_ppm = 0;
    s_drift_int_q8 = 0;
  } else {
    s_drift_ppm = s_drift_int_q8 / 256;
  }
}

void resetUsbStats(uint64_t now_us) {
  s_rx_pkts.store(0, std::memory_order_relaxed);
  s_rx_bytes.store(0, std::memory_order_relaxed);
  s_rx_gap_max_us.store(0, std::memory_order_relaxed);
  s_rx_sz_min.store(0xFFFFFFFFU, std::memory_order_relaxed);
  s_rx_sz_max.store(0, std::memory_order_relaxed);
  s_stat_fill_min = SIZE_MAX;
  s_stat_fill_max = 0;
  s_stat_sb_drops = 0;
  s_last_usb_stats_us = now_us;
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
  const bool active = s_engine->isOutputActive();
  if (active) {
    if (fill < s_stat_fill_min) s_stat_fill_min = fill;
    if (fill > s_stat_fill_max) s_stat_fill_max = fill;
  }

  // Target ~50.0 ms steady-state ring fill above 17.4 ms I2S DMA (~67.4 ms total USB latency)
  // while keeping ~47 ms margin above the 3 ms (132-frame) low-water threshold so transient
  // Windows/Core-0 jitter does not trigger rebuffer storms.
  constexpr size_t kUsbTargetFrames = 2205;
  const int32_t err = active ? ((int32_t)fill - (int32_t)kUsbTargetFrames) : 0;

  // Filtered PI clock-drift tracker around kUsbTargetFrames (zero added latency).
  // Hold at learned crystal trim (int_ppm) during the first 500 ms after start so
  // DMA prime never winds up the integrator or slams the resample ratio on resume.
  // Inside the normal safe band (±800 frames = ±18 ms), cap P-term at ±120 ppm;
  // only engage stronger correction if fill actually drifts far from target.
  int32_t err_filt = 0;
  bool settled = false;
  if (active) {
    if (s_active_frames < kHostRateHz) s_active_frames += (uint32_t)in_frames;
    settled = (s_active_frames >= (kHostRateHz / 2));  // 500 ms
    const int32_t raw_err_q8 = err * 256;
    int32_t alpha_q8 = (int32_t)(((int64_t)in_frames * 256LL) / 3840LL);
    if (alpha_q8 < 1) alpha_q8 = 1;
    if (alpha_q8 > 64) alpha_q8 = 64;
    s_err_filt_q8 += (int32_t)(((int64_t)(raw_err_q8 - s_err_filt_q8) * alpha_q8) >> 8);
    err_filt = s_err_filt_q8 / 256;
    if (settled && err_filt >= -250 && err_filt <= 250) {
      // Ki ≈ 0.0625 ppm / (frame * s) at 48 kHz: delta_q8 = (err_filt * in_frames * 16) / 48000.
      const int64_t inc_q8 = ((int64_t)err_filt * (int64_t)in_frames * 16LL) / (int64_t)kHostRateHz;
      s_drift_int_q8 += (int32_t)inc_q8;
      constexpr int32_t kIntMaxQ8 = 2000 * 256;
      if (s_drift_int_q8 > kIntMaxQ8) s_drift_int_q8 = kIntMaxQ8;
      if (s_drift_int_q8 < -kIntMaxQ8) s_drift_int_q8 = -kIntMaxQ8;
    }
  } else {
    s_active_frames = 0;
    s_err_filt_q8 = 0;
  }
  const int32_t int_ppm = s_drift_int_q8 / 256;

  // Pace USB host clock smoothly via async feedback EP (-2000..+2000 ppm).
  int32_t fb_ppm = -((err_filt * 2000) / 1024) - int_ppm;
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

  // Software PI drift compensation (±2000 ppm emergency cap, gentle ±120 ppm P-term
  // inside ±800 frames around target) with smooth slew-rate limit (~0.5 ppm/ms).
  int32_t p_ppm = 0;
  if (settled) {
    if (err_filt > 800 || err_filt < -800) {
      p_ppm = err_filt * 2;
    } else {
      p_ppm = err_filt / 2;
      if (p_ppm > 120) p_ppm = 120;
      if (p_ppm < -120) p_ppm = -120;
    }
  }
  int32_t ppm_target = int_ppm + p_ppm;
  if (ppm_target > 2000) ppm_target = 2000;
  if (ppm_target < -2000) ppm_target = -2000;
  if (!active || !settled) {
    s_drift_ppm = int_ppm;
  } else {
    int32_t max_delta = (int32_t)((in_frames + 47) / 96);
    if (max_delta < 1) max_delta = 1;
    const int32_t delta = ppm_target - s_drift_ppm;
    if (delta > max_delta) s_drift_ppm += max_delta;
    else if (delta < -max_delta) s_drift_ppm -= max_delta;
    else s_drift_ppm = ppm_target;
  }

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
      resetUsbStats((uint64_t)esp_timer_get_time());
      eventPost(EV_USB_STREAMING, nullptr, 0);
    }

    if (arbitrator().isActive() && !arbitrator().canFeed(ArbOwner::Usb)) {
      drainSb();
      prefix = 0;
      resetResample(/*keep_int=*/false);
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }

    if (s_pcm_flush.exchange(false, std::memory_order_relaxed)) {
      drainSb();
      prefix = 0;
      resetResample(/*keep_int=*/false);
    }

    // Read `last` BEFORE `now` and guard `now > last` so a concurrent Core 0
    // uacOutputCb timestamp update can never underflow uint64_t (now - last)
    // and trigger a false EV_USB_STOPPED + drainSb() mid-playback!
    const uint64_t last = s_last_pcm_us.load(std::memory_order_acquire);
    const uint64_t now = (uint64_t)esp_timer_get_time();
    if (s_streaming.load(std::memory_order_relaxed) && last != 0 &&
        now > last && (now - last) > kIdleStopUs &&
        xStreamBufferBytesAvailable(s_pcm_sb) == 0) {
      if (s_streaming.exchange(false, std::memory_order_relaxed)) {
        // Drain any stale tail only if host truly stopped (re-check timestamp).
        const uint64_t last2 = s_last_pcm_us.load(std::memory_order_acquire);
        if (last2 == last) {
          eventPost(EV_USB_STOPPED, nullptr, 0);
          drainSb();
          prefix = 0;
          resetResample(/*keep_int=*/true);
          resetUsbStats(now);
          if (s_engine && !s_engine->isOutputActive() && !voiceFeedbackActive() &&
              (!arbitrator().isActive() || arbitrator().canFeed(ArbOwner::Usb))) {
            s_engine->flush();
          }
        } else {
          // A fresh packet arrived right across the exchange — keep streaming!
          s_streaming.store(true, std::memory_order_relaxed);
        }
      }
    }

    const size_t n = xStreamBufferReceive(s_pcm_sb, s_pump_rx + prefix, sizeof(s_pump_rx) - prefix,
                                          pdMS_TO_TICKS(20));
    const uint32_t drops = s_sb_drops.exchange(0, std::memory_order_relaxed);
    if (drops > 0) {
      s_stat_sb_drops += drops;
      const uint64_t t_drop = (uint64_t)esp_timer_get_time();
      if (s_last_overflow_log_us == 0 || (t_drop - s_last_overflow_log_us) >= 1000000ULL) {
        s_last_overflow_log_us = t_drop;
        ESP_LOGW(TAG, "pcm StreamBuffer overflow drops=%lu", (unsigned long)drops);
      }
    }
    const size_t total = prefix + n;
    const size_t aligned = total & ~(size_t)3;
    if (aligned >= 4) {
      resampleAndFeed(s_pump_rx, (uint32_t)aligned);
    }
    prefix = total - aligned;
    if (prefix > 0 && aligned > 0) memmove(s_pump_rx, s_pump_rx + aligned, prefix);

    if (s_streaming.load(std::memory_order_relaxed) && s_engine && s_engine->statsLogEnabled()) {
      const uint64_t t_now = (uint64_t)esp_timer_get_time();
      if (s_last_usb_stats_us == 0) {
        s_last_usb_stats_us = t_now;
      } else if ((t_now - s_last_usb_stats_us) >= 1000000ULL) {
        s_last_usb_stats_us = t_now;
        const uint32_t pkts = s_rx_pkts.exchange(0, std::memory_order_relaxed);
        const uint32_t bytes = s_rx_bytes.exchange(0, std::memory_order_relaxed);
        const uint32_t gap_us = s_rx_gap_max_us.exchange(0, std::memory_order_relaxed);
        const uint32_t sz_min_raw = s_rx_sz_min.exchange(0xFFFFFFFFU, std::memory_order_relaxed);
        const uint32_t sz_min = (sz_min_raw == 0xFFFFFFFFU) ? 0 : sz_min_raw;
        const uint32_t sz_max = s_rx_sz_max.exchange(0, std::memory_order_relaxed);
        const uint32_t sb_d = s_stat_sb_drops;
        s_stat_sb_drops = 0;
        const size_t fmin = (s_stat_fill_min == SIZE_MAX) ? 0 : s_stat_fill_min;
        const size_t fmax = s_stat_fill_max;
        s_stat_fill_min = SIZE_MAX;
        s_stat_fill_max = 0;
        ESP_LOGI(TAG, "[USB] pkts=%lu bytes=%lu sz=%lu..%lu gap_max=%.1fms sb_drop=%lu fill=%u..%u ppm=%+ld int=%+ld",
                 (unsigned long)pkts, (unsigned long)bytes, (unsigned long)sz_min, (unsigned long)sz_max,
                 (double)gap_us / 1000.0, (unsigned long)sb_d, (unsigned)fmin, (unsigned)fmax,
                 (long)s_drift_ppm, (long)(s_drift_int_q8 / 256));
      }
    }
  }
}

}  // namespace

void applyUsbIdentity(const char* device_name) {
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
}

bool usbAudioBegin(geelen::AudioEngine* engine, ConfigManager* cfg, const char* device_name) {
  if (s_up.load(std::memory_order_relaxed)) return true;
  if (!engine) return false;
  s_engine = engine;
  s_cfg = cfg;
  applyUsbIdentity(device_name);

  uac_device_set_mount_cb(&onUsbMountChanged);
  releaseUsbSerialJtag();

  if (!s_pcm_sb) {
    if (!s_pcm_sb_storage) {
      s_pcm_sb_storage = (uint8_t*)heap_caps_malloc(kPcmSbBytes, MALLOC_CAP_SPIRAM);
    }
    if (!s_pcm_sb_storage) {
      ESP_LOGE(TAG, "StreamBuffer storage alloc failed");
      restoreUsbSerialJtag();
      return false;
    }
    s_pcm_sb = xStreamBufferCreateStatic(kPcmSbBytes, 192, s_pcm_sb_storage, &s_pcm_sb_struct);
    if (!s_pcm_sb) {
      ESP_LOGE(TAG, "StreamBuffer create failed");
      restoreUsbSerialJtag();
      return false;
    }
  }

  // USB mode uses 6 * 128 = 768-frame DMA (~17.4 ms); 62 ms prefill (~2734 frames) + 0..10 ms
  // FreeRTOS tick wake lands centered near target 2205 frames (~67 ms total latency, ~47 ms margin).
  s_engine->setPrefillConfig(62, 3);

  if (xTaskCreatePinnedToCore(pumpTask, "usb_pump", 4096, nullptr, 16, nullptr, 1) != pdPASS) {
    ESP_LOGE(TAG, "usb_pump task create failed");
    restoreUsbSerialJtag();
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
    (void)uac_device_deinit();
    restoreUsbSerialJtag();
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
  s_mounted.store(uac_device_mounted(), std::memory_order_relaxed);
  if (s_mounted.load(std::memory_order_relaxed)) {
    eventPost(EV_USB_MOUNTED, nullptr, 0);
  }
  static bool s_shutdown_registered = false;
  if (!s_shutdown_registered) {
    if (esp_register_shutdown_handler(&usbShutdownRestore) == ESP_OK) {
      s_shutdown_registered = true;
    } else {
      ESP_LOGW(TAG, "failed to register USB shutdown restore handler");
    }
  }
  char name_now[DEV_NAME_MAX] = {0};
  if (s_cfg) s_cfg->getDeviceName(name_now, sizeof(name_now));
  ESP_LOGI(TAG, "UAC speaker stack up (%u Hz 16-bit stereo, identity '%s'); waiting for host mount",
           (unsigned)kHostRateHz, name_now[0] ? name_now : kDefaultDeviceName);
  return true;
}

void usbAudioEnd() {
  if (!s_up.load(std::memory_order_relaxed) && !s_mounted.load(std::memory_order_relaxed)) {
    restoreUsbSerialJtag();
    return;
  }
  s_up.store(false, std::memory_order_relaxed);
  s_mounted.store(false, std::memory_order_relaxed);
  s_streaming.store(false, std::memory_order_relaxed);
  s_pcm_flush.store(true, std::memory_order_release);
  if (s_hid_timer) {
    (void)esp_timer_stop(s_hid_timer);
  }
  uac_device_set_mount_cb(nullptr);
  (void)uac_device_deinit();
  restoreUsbSerialJtag();
}

void usbAudioRefreshIdentity() {
  if (!s_up.load(std::memory_order_relaxed) || !s_cfg) return;
  char name[DEV_NAME_MAX] = {0};
  s_cfg->getDeviceName(name, sizeof(name));
  applyUsbIdentity(name[0] ? name : kDefaultDeviceName);
  ESP_LOGI(TAG, "refreshed UAC identity strings to '%s'", name[0] ? name : kDefaultDeviceName);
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

bool queueHidMediaUsage(uint16_t usage, const char* label) {
  if (!s_hid_timer || !usbAudioIsActive()) return false;
  taskENTER_CRITICAL(&s_hid_mux);
  s_hid_media_usage = usage;
  s_hid_media_retries = 0;
  taskEXIT_CRITICAL(&s_hid_mux);

  if (logsGetKnobEnabled()) {
    ESP_LOGI(TAG, "%s requested via encoder (HID 0x%04X)", label, (unsigned)usage);
  }
  if (!esp_timer_is_active(s_hid_timer)) {
    esp_timer_start_once(s_hid_timer, 1000);
  }
  return true;
}

bool usbAudioNextTrack() {
  return queueHidMediaUsage(kHidUsageNextTrack, "next track");
}

bool usbAudioPrevTrack() {
  return queueHidMediaUsage(kHidUsagePrevTrack, "previous track");
}

bool usbAudioPlayPause() {
  return queueHidMediaUsage(kHidUsagePlayPause, "play/pause");
}

bool usbAudioStop() {
  return queueHidMediaUsage(kHidUsageStop, "stop");
}

bool usbAudioMounted() { return s_mounted.load(std::memory_order_relaxed); }
bool usbAudioStreaming() { return s_streaming.load(std::memory_order_relaxed); }
uint32_t usbAudioHostRateHz() { return kHostRateHz; }

}  // namespace geelen_idf

#endif  // HAL_HAS_USB_AUDIO
