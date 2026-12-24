// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Geelen Audio contributors
//
// Native AirPlay receiver bridge:
// - ESP32-S3: AirPlay 2 (rbouteiller/airplay-esp32 via components_s3/airplay2)
// - Legacy ESP32: AirPlay 1 (RAOP)

#include "idf_airplay.h"

#if HAL_HAS_AIRPLAY && CONFIG_IDF_TARGET_ESP32S3

#include "audio_engine.h"
#include "hal/dac.h"
#include "idf_audio_arbitrator.h"
#include "idf_config_manager.h"
#include "idf_events.h"
#include "idf_identity.h"
#include "idf_led.h"
#include "idf_logs.h"
#include "idf_mdns.h"
#include "idf_voice_feedback.h"
#include "idf_volume.h"

#include "pareto_ap2_api.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace geelen_idf {

namespace {

constexpr const char* TAG = "airplay";
constexpr uint32_t kAirplayRingSteadyMs = 65;
constexpr uint32_t kAirplayLowWaterMs = 40;
constexpr uint32_t kI2sDmaLatencyMs = (16U * 512U * 1000U) / geelen::SAMPLE_RATE;
constexpr size_t kBlockFrames = 352;
constexpr size_t kResampSrcMax = 512;

geelen::AudioEngine* s_engine = nullptr;
ConfigManager* s_cfg = nullptr;
SemaphoreHandle_t s_wake_sem = nullptr;
TaskHandle_t s_task = nullptr;

std::atomic<bool> s_running{false};
std::atomic<bool> s_enabled{true};
std::atomic<bool> s_wifi_up{false};
std::atomic<bool> s_mdns_published{false};
std::atomic<bool> s_ap2_inited{false};
std::atomic<bool> s_rtsp_running{false};
std::atomic<bool> s_session_active{false};
std::atomic<bool> s_ap_connected{false};
std::atomic<bool> s_ap_playing{false};
std::atomic<bool> s_ap_vol_inited{false};
std::atomic<bool> s_pushing_local_vol{false};
std::atomic<bool> s_abort_pending{false};
std::atomic<int64_t> s_idle_since_us{0};
std::atomic<int> s_source_rate{geelen::SAMPLE_RATE};

static void arm_idle_timer_if_unset() {
  int64_t expected = 0;
  s_idle_since_us.compare_exchange_strong(expected, esp_timer_get_time(),
                                          std::memory_order_acq_rel);
}

static void clear_idle_timer() {
  s_idle_since_us.store(0, std::memory_order_release);
}

static bool pcm_has_signal(const int16_t* pcm, size_t frames) {
  if (!pcm || frames == 0) return false;
  for (size_t i = 0; i < frames * 2; ++i) {
    if (pcm[i] > 2 || pcm[i] < -2) return true;
  }
  return false;
}

int16_t* s_src_pcm = nullptr;
int16_t* s_out_pcm = nullptr;
uint32_t s_resamp_phase = 0;
int16_t s_resamp_prev[2] = {0, 0};
bool s_resamp_has_prev = false;

static void wake_task() {
  if (s_wake_sem) {
    xSemaphoreGive(s_wake_sem);
  }
}

static uint32_t currentDmaMs() {
  return s_engine ? s_engine->dmaLatencyMs() : kI2sDmaLatencyMs;
}

static uint32_t airplayPrefillMs() {
  return currentDmaMs() + kAirplayRingSteadyMs;
}

static uint32_t targetRingMs() {
  return kAirplayRingSteadyMs;
}

static void reset_resampler() {
  s_resamp_phase = 0;
  s_resamp_prev[0] = 0;
  s_resamp_prev[1] = 0;
  s_resamp_has_prev = false;
}

static void cb_get_device_name(char* out, size_t len) {
  if (!out || len == 0) return;
  if (!identityCopyDeviceName(out, len) || !out[0]) {
    snprintf(out, len, "Pareto Amp");
  }
}

static void cb_get_hostname(char* out, size_t len) {
  if (!out || len == 0) return;
  out[0] = '\0';
  if (s_cfg) s_cfg->getHostname(out, len);
  if (!out[0] && !identityCopyHostname(out, len)) {
    snprintf(out, len, "geelen-audio");
  }
}

static float pct_to_ap2_db(uint8_t pct, bool muted) {
  if (muted) return -144.0f;
  if (pct == 0) return -30.0f;
  return -30.0f + ((float)pct / 100.0f) * 30.0f;
}

static float cb_get_volume_db() {
  if (s_ap_vol_inited.load(std::memory_order_acquire)) {
    return pct_to_ap2_db(volumeGetProtoPct(VolProto::AirPlay),
                         volumeGetProtoMuted(VolProto::AirPlay));
  }
  return pct_to_ap2_db(volumeResolveInitialPct(VolProto::AirPlay), false);
}

static uint8_t map_ap2_db_to_pct(float volume_db) {
  if (volume_db <= -30.0f) return 0;
  if (volume_db >= 0.0f) return 100;
  long pct = lroundf(((volume_db + 30.0f) / 30.0f) * 100.0f);
  if (pct < 1) pct = 1;
  if (pct > 100) pct = 100;
  return (uint8_t)pct;
}

static void cb_set_volume_db(float volume_db) {
  if (!s_engine) return;
  if (s_pushing_local_vol.load(std::memory_order_acquire)) return;
  // AirPlay RTSP SET_PARAMETER carries only volume_db (no separate mute flag),
  // and clients such as AirMusic/RAOP send -144 dB for 0% volume. Keep
  // client volume updates unmuted so 0% stays connected; explicit mute is
  // controlled locally via encoder/Web UI.
  const bool muted = false;
  const uint8_t pct = map_ap2_db_to_pct(volume_db);
  s_ap_vol_inited.store(true, std::memory_order_release);
  const bool is_active = (!arbitrator().isActive() || arbitrator().canFeed(ArbOwner::AirPlay));
  volumeOnProtocolRemote(VolProto::AirPlay, pct, muted, is_active);
  if (logsGetKnobEnabled()) {
    ESP_LOGI(TAG, "AirPlay volume: db=%.2f -> %u%% (muted=%d)", volume_db, (unsigned)pct, (int)muted);
  }
}

static void cb_on_activity(bool active) {
  if (active) {
    if (!s_enabled.load(std::memory_order_acquire)) {
      s_abort_pending.store(true, std::memory_order_release);
      wake_task();
      return;
    }
    if (arbitrator().isActive() && !arbitrator().requestOwnership(ArbOwner::AirPlay)) {
      ESP_LOGW(TAG, "AirPlay 2 session rejected (auto-switch disabled)");
      s_abort_pending.store(true, std::memory_order_release);
      wake_task();
      return;
    }
    s_ap_connected.store(true, std::memory_order_release);
    s_session_active.store(true, std::memory_order_release);
    s_ap_playing.store(true, std::memory_order_release);
    clear_idle_timer();
    const bool first_init = !s_ap_vol_inited.exchange(true, std::memory_order_acq_rel);
    volumeOnProtocolSessionStart(VolProto::AirPlay, first_init);
    if (s_engine && !arbitrator().isActive()) {
      s_engine->setPrefillConfig(airplayPrefillMs(), kAirplayLowWaterMs);
      if (!voiceFeedbackActive()) s_engine->flush();
    }
    ESP_LOGI(TAG, "AirPlay 2 session active (prefill=%ums dma=%ums)",
             (unsigned)airplayPrefillMs(), (unsigned)currentDmaMs());
    wake_task();
  } else {
    s_ap_connected.store(false, std::memory_order_release);
    s_ap_playing.store(false, std::memory_order_release);
    clear_idle_timer();
    s_ap_vol_inited.store(false, std::memory_order_release);
    if (s_session_active.exchange(false, std::memory_order_acq_rel)) {
      if (arbitrator().isActive()) {
        arbitrator().releaseOwnership(ArbOwner::AirPlay);
      } else if (s_engine) {
        s_engine->flush();
      }
    }
    ESP_LOGI(TAG, "AirPlay 2 session ended");
    wake_task();
  }
}

static void cb_on_playback_event(pareto_ap2_event_t evt, const char* title,
                                 const char* artist, const char* album) {
  switch (evt) {
    case PARETO_AP2_EVT_CONNECTED:
      s_ap_connected.store(true, std::memory_order_release);
      if (!s_ap_playing.load(std::memory_order_acquire)) {
        arm_idle_timer_if_unset();
      }
      ESP_LOGI(TAG, "AirPlay 2 client connected");
      wake_task();
      break;
    case PARETO_AP2_EVT_PLAYING:
      if (!s_enabled.load(std::memory_order_acquire)) {
        s_abort_pending.store(true, std::memory_order_release);
        wake_task();
        return;
      }
      if (!s_session_active.load(std::memory_order_acquire)) {
        if (arbitrator().isActive() && !arbitrator().requestOwnership(ArbOwner::AirPlay)) {
          s_abort_pending.store(true, std::memory_order_release);
          wake_task();
          return;
        }
        s_session_active.store(true, std::memory_order_release);
        const bool first_init = !s_ap_vol_inited.exchange(true, std::memory_order_acq_rel);
        volumeOnProtocolSessionStart(VolProto::AirPlay, first_init);
      } else {
        const bool first_init = !s_ap_vol_inited.exchange(true, std::memory_order_acq_rel);
        volumeOnProtocolSessionStart(VolProto::AirPlay, first_init);
      }
      s_ap_connected.store(true, std::memory_order_release);
      s_ap_playing.store(true, std::memory_order_release);
      clear_idle_timer();
      wake_task();
      break;
    case PARETO_AP2_EVT_PAUSED:
      s_ap_playing.store(false, std::memory_order_release);
      arm_idle_timer_if_unset();
      if (s_engine && (!arbitrator().isActive() || arbitrator().canFeed(ArbOwner::AirPlay))) {
        s_engine->flush();
      }
      wake_task();
      break;
    case PARETO_AP2_EVT_DISCONNECTED:
      s_ap_connected.store(false, std::memory_order_release);
      s_ap_playing.store(false, std::memory_order_release);
      clear_idle_timer();
      s_ap_vol_inited.store(false, std::memory_order_release);
      if (s_session_active.exchange(false, std::memory_order_acq_rel)) {
        if (arbitrator().isActive()) {
          arbitrator().releaseOwnership(ArbOwner::AirPlay);
        } else if (s_engine) {
          s_engine->flush();
        }
      }
      wake_task();
      break;
    case PARETO_AP2_EVT_METADATA:
      ESP_LOGI(TAG, "track: %s - %s (%s)",
               artist ? artist : "", title ? title : "", album ? album : "");
      break;
  }
}

static void cb_on_flush() {
  if (s_engine && (!arbitrator().isActive() || arbitrator().canFeed(ArbOwner::AirPlay))) {
    s_engine->flush();
  }
  reset_resampler();
}

static void cb_on_source_rate(int sample_rate) {
  const int rate = sample_rate > 0 ? sample_rate : geelen::SAMPLE_RATE;
  s_source_rate.store(rate, std::memory_order_release);
  reset_resampler();
  ESP_LOGI(TAG, "AirPlay 2 source sample rate=%d Hz", rate);
}

static bool cb_get_pipeline_us(int64_t* now_us, uint32_t* pipeline_us) {
  if (!now_us || !pipeline_us) return false;
  *now_us = esp_timer_get_time();
  const size_t ring_frames = s_engine ? s_engine->bufferedFrames() : 0;
  const uint32_t dma_ms = currentDmaMs();
  *pipeline_us =
      (uint32_t)(((uint64_t)ring_frames * 1000000ULL) / (uint64_t)geelen::SAMPLE_RATE) +
      dma_ms * 1000U;
  return true;
}

static uint32_t cb_get_hardware_latency_us() {
  return (targetRingMs() + currentDmaMs()) * 1000U;
}

static void pump_one_block(int16_t* src_pcm, int16_t* out_pcm) {
  const int src_rate = s_source_rate.load(std::memory_order_acquire);
  if (src_rate == geelen::SAMPLE_RATE) {
    size_t got = pareto_ap2_read_pcm(out_pcm, kBlockFrames);
    if (got > 0 && pcm_has_signal(out_pcm, got)) {
      clear_idle_timer();
    } else {
      arm_idle_timer_if_unset();
    }
    if (got == 0) {
      got = kBlockFrames;
      memset(out_pcm, 0, got * 2 * sizeof(int16_t));
    }
    s_engine->feedPCM(reinterpret_cast<const uint8_t*>(out_pcm),
                      got * 2 * sizeof(int16_t));
    return;
  }

  // Linear Q16.16 resampler from `src_rate` (e.g. 48 kHz) to 44.1 kHz.
  const uint32_t step =
      (uint32_t)(((uint64_t)src_rate << 16) / (uint64_t)geelen::SAMPLE_RATE);
  size_t req_src = (size_t)(((uint64_t)kBlockFrames * (uint64_t)src_rate) /
                            (uint64_t)geelen::SAMPLE_RATE) + 2;
  if (req_src > kResampSrcMax) req_src = kResampSrcMax;

  size_t got = pareto_ap2_read_pcm(src_pcm, req_src);
  if (got > 0 && pcm_has_signal(src_pcm, got)) {
    clear_idle_timer();
  } else {
    arm_idle_timer_if_unset();
  }
  if (got == 0) {
    got = req_src;
    memset(src_pcm, 0, got * 2 * sizeof(int16_t));
  }

  size_t out_frames = 0;
  uint32_t pos = s_resamp_phase;
  while (out_frames < kBlockFrames) {
    const uint32_t idx = pos >> 16;
    const uint32_t frac = pos & 0xFFFFU;
    if (idx + 1 >= got) {
      break;
    }
    const int16_t* p0 = (idx == 0 && s_resamp_has_prev) ? s_resamp_prev : &src_pcm[idx * 2];
    const int16_t* p1 = &src_pcm[(idx + 1) * 2];
    out_pcm[out_frames * 2] =
        (int16_t)(p0[0] + (((int32_t)(p1[0] - p0[0]) * (int32_t)frac) >> 16));
    out_pcm[out_frames * 2 + 1] =
        (int16_t)(p0[1] + (((int32_t)(p1[1] - p0[1]) * (int32_t)frac) >> 16));
    out_frames++;
    pos += step;
  }

  if (got > 0) {
    s_resamp_prev[0] = src_pcm[(got - 1) * 2];
    s_resamp_prev[1] = src_pcm[(got - 1) * 2 + 1];
    s_resamp_has_prev = true;
  }
  s_resamp_phase = pos & 0xFFFFU;
  if (out_frames > 0) {
    s_engine->feedPCM(reinterpret_cast<const uint8_t*>(out_pcm),
                      out_frames * 2 * sizeof(int16_t));
  }
}

static void airplay_task(void*) {
  while (s_running.load(std::memory_order_acquire)) {
    if (s_abort_pending.exchange(false, std::memory_order_acq_rel)) {
      pareto_ap2_end_session();
    }

    const uint16_t idle_limit_s = s_cfg ? s_cfg->getAirplayIdleSec() : 0;
    const bool idle_state =
        s_session_active.load(std::memory_order_acquire) ||
        s_ap_connected.load(std::memory_order_acquire);
    if (idle_limit_s > 0 && idle_state) {
      if (!s_ap_playing.load(std::memory_order_acquire)) {
        arm_idle_timer_if_unset();
      }
      const int64_t idle_since = s_idle_since_us.load(std::memory_order_acquire);
      if (idle_since > 0 &&
          (esp_timer_get_time() - idle_since) >= (int64_t)idle_limit_s * 1000000LL) {
        ESP_LOGI(TAG, "AirPlay 2 idle for %u s with no track — disconnecting session",
                 (unsigned)idle_limit_s);
        clear_idle_timer();
        pareto_ap2_end_session();
        continue;
      }
    } else if (!idle_state) {
      clear_idle_timer();
    }

    const bool want_listen = s_enabled.load(std::memory_order_acquire) &&
                             s_wifi_up.load(std::memory_order_acquire) && mdnsIsUp();

    if (want_listen && !s_ap2_inited.load(std::memory_order_acquire)) {
      esp_err_t err = pareto_ap2_init();
      if (err == ESP_OK) {
        pareto_ap2_publish_mdns();
        s_mdns_published.store(true, std::memory_order_release);
        if (pareto_ap2_start_rtsp() == ESP_OK) {
          s_rtsp_running.store(true, std::memory_order_release);
        }
        s_ap2_inited.store(true, std::memory_order_release);
        ESP_LOGI(TAG, "AirPlay 2 ready (_airplay._tcp + _raop._tcp on port 7000)");
      } else {
        ESP_LOGE(TAG, "pareto_ap2_init failed: %s", esp_err_to_name(err));
        vTaskDelay(pdMS_TO_TICKS(1000));
        continue;
      }
    } else if (want_listen && !s_rtsp_running.load(std::memory_order_acquire)) {
      if (!s_mdns_published.load(std::memory_order_acquire)) {
        pareto_ap2_publish_mdns();
        s_mdns_published.store(true, std::memory_order_release);
      }
      if (pareto_ap2_start_rtsp() == ESP_OK) {
        s_rtsp_running.store(true, std::memory_order_release);
        ESP_LOGI(TAG, "AirPlay 2 RTSP resumed on port 7000");
      }
    } else if (!want_listen && (s_rtsp_running.load(std::memory_order_acquire) ||
                                s_mdns_published.load(std::memory_order_acquire))) {
      if (s_rtsp_running.exchange(false, std::memory_order_acq_rel)) {
        pareto_ap2_stop_rtsp();
        ESP_LOGI(TAG, "AirPlay 2 RTSP stopped");
      }
      if (s_mdns_published.exchange(false, std::memory_order_acq_rel) && mdnsIsUp()) {
        pareto_ap2_remove_mdns();
      }
      s_ap_playing.store(false, std::memory_order_release);
      s_session_active.store(false, std::memory_order_release);
    }

    const bool can_feed =
        s_session_active.load(std::memory_order_acquire) &&
        s_ap_playing.load(std::memory_order_acquire) && s_engine &&
        !voiceFeedbackActive() &&
        (!arbitrator().isActive() || arbitrator().canFeed(ArbOwner::AirPlay));

    if (!can_feed) {
      xSemaphoreTake(s_wake_sem, pdMS_TO_TICKS(20));
      continue;
    }

    const bool out_active = s_engine->isOutputActive();
    const uint32_t goal_ms =
        out_active ? targetRingMs() : (s_engine->prefillMs() + 15U);
    const size_t target_frames =
        (size_t)geelen::SAMPLE_RATE * (size_t)goal_ms / 1000U;
    const int max_blocks = out_active ? 4 : 32;
    size_t fill = s_engine->bufferedFrames();
    int blocks = 0;
    while (fill < target_frames && blocks < max_blocks &&
           s_ap_playing.load(std::memory_order_acquire) &&
           (!arbitrator().isActive() || arbitrator().canFeed(ArbOwner::AirPlay))) {
      pump_one_block(s_src_pcm, s_out_pcm);
      fill = s_engine->bufferedFrames();
      blocks++;
    }

    xSemaphoreTake(s_wake_sem, pdMS_TO_TICKS(10));
  }

  if (s_rtsp_running.exchange(false, std::memory_order_acq_rel)) {
    pareto_ap2_stop_rtsp();
  }
  s_task = nullptr;
  vTaskDelete(nullptr);
}

static void on_wifi_up(void*, esp_event_base_t, int32_t, void*) {
  s_wifi_up.store(true, std::memory_order_release);
  wake_task();
}

static void on_wifi_down(void*, esp_event_base_t, int32_t, void*) {
  s_wifi_up.store(false, std::memory_order_release);
  s_mdns_published.store(false, std::memory_order_release);
  wake_task();
}

}  // namespace

bool airplayStart(geelen::AudioEngine* engine, ConfigManager* cfg) {
  if (!engine || !cfg) return false;
  if (s_running.load(std::memory_order_acquire)) return true;

  s_engine = engine;
  s_cfg = cfg;
  if (!arbitrator().isActive()) {
    s_engine->setPrefillConfig(airplayPrefillMs(), kAirplayLowWaterMs);
    s_enabled.store(true, std::memory_order_release);
  } else {
    const bool mix_ap = !s_cfg || s_cfg->getArbMixAirPlay();
    s_enabled.store(arbitrator().isEnabled() && mix_ap, std::memory_order_release);
  }

  if (!s_wake_sem) s_wake_sem = xSemaphoreCreateBinary();
  if (!s_wake_sem) return false;
  if (!s_src_pcm) {
    s_src_pcm = (int16_t*)heap_caps_malloc(kResampSrcMax * 2 * sizeof(int16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  }
  if (!s_out_pcm) {
    s_out_pcm = (int16_t*)heap_caps_malloc(kBlockFrames * 2 * sizeof(int16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  }
  if (!s_src_pcm || !s_out_pcm) return false;

  pareto_ap2_callbacks_t cb{};
  cb.get_device_name = &cb_get_device_name;
  cb.get_hostname = &cb_get_hostname;
  cb.get_volume_db = &cb_get_volume_db;
  cb.set_volume_db = &cb_set_volume_db;
  cb.on_activity = &cb_on_activity;
  cb.on_playback_event = &cb_on_playback_event;
  cb.on_flush = &cb_on_flush;
  cb.on_source_rate = &cb_on_source_rate;
  cb.get_pipeline_us = &cb_get_pipeline_us;
  cb.get_hardware_latency_us = &cb_get_hardware_latency_us;
  pareto_ap2_set_callbacks(&cb);

  reset_resampler();
  s_session_active.store(false, std::memory_order_release);
  s_ap_playing.store(false, std::memory_order_release);
  s_abort_pending.store(false, std::memory_order_release);
  s_running.store(true, std::memory_order_release);

  eventRegister(EV_WIFI_UP, &on_wifi_up, nullptr);
  eventRegister(EV_WIFI_DOWN, &on_wifi_down, nullptr);
  eventRegister(EV_WIFI_AP_FALLBACK, &on_wifi_down, nullptr);

  esp_netif_ip_info_t ip_info{};
  esp_netif_t* netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  if (netif && esp_netif_get_ip_info(netif, &ip_info) == ESP_OK && ip_info.ip.addr != 0) {
    s_wifi_up.store(true, std::memory_order_release);
  }

  // Pinned to Core 1 at priority 9 (AUDIO_PLAYBACK_TASK_PRIORITY: above receivers 5..8, below audio_task 20).
  if (xTaskCreatePinnedToCore(airplay_task, "airplay", 8192, nullptr, 9, &s_task, 1) != pdPASS) {
    ESP_LOGE(TAG, "failed to create airplay2 task");
    s_running.store(false, std::memory_order_release);
    return false;
  }

  ESP_LOGI(TAG, "AirPlay 2 receiver armed (enabled=%d, Core 1 prio 9, stack 8192 B DRAM)",
           (int)s_enabled.load(std::memory_order_relaxed));
  return true;
}

void airplayStop() {
  s_running.store(false, std::memory_order_release);
  wake_task();
}

bool airplayIsRunning() {
  return s_running.load(std::memory_order_acquire);
}

void airplaySetEnabled(bool enabled) {
  s_enabled.store(enabled, std::memory_order_release);
  if (!enabled) {
    s_ap_playing.store(false, std::memory_order_release);
    s_session_active.store(false, std::memory_order_release);
    s_ap_vol_inited.store(false, std::memory_order_release);
    s_abort_pending.store(true, std::memory_order_release);
  }
  wake_task();
}

void airplayStopSession() {
  s_ap_playing.store(false, std::memory_order_release);
  s_session_active.store(false, std::memory_order_release);
  s_ap_vol_inited.store(false, std::memory_order_release);
  s_abort_pending.store(true, std::memory_order_release);
  wake_task();
}

void airplaySetRemoteVolumePct(uint8_t pct, bool muted) {
  if (pct > 100) pct = 100;
  s_pushing_local_vol.store(true, std::memory_order_release);
  pareto_ap2_set_volume_db(pct_to_ap2_db(pct, muted));
  s_pushing_local_vol.store(false, std::memory_order_release);
}

}  // namespace geelen_idf

#elif HAL_HAS_AIRPLAY

#include "audio_engine.h"
#include "hal/dac.h"
#include "idf_audio_arbitrator.h"
#include "idf_config_manager.h"
#include "idf_events.h"
#include "idf_identity.h"
#include "idf_led.h"
#include "idf_logs.h"
#include "idf_mdns.h"
#include "idf_voice_feedback.h"
#include "idf_volume.h"

#include "raop.h"

#include "esp_heap_caps.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace geelen_idf {

namespace {

constexpr const char* TAG = "airplay";

// AirPlay uses a shorter AudioEngine prefill than Snapclient's 750 ms default
// while still exceeding the 185 ms I2S DMA ring (16 * 512 frames) + low-water
// threshold so the initial DMA prime never triggers an immediate rebuffer loop.
constexpr uint32_t kAirplayPrefillMs = 240;
constexpr uint32_t kAirplayLowWaterMs = 40;
// Must match init_i2s() in idf_main.cpp: 16 * 512 frames @ 44.1 kHz (~185.8 ms).
constexpr uint32_t kI2sDmaLatencyMs = (16U * 512U * 1000U) / geelen::SAMPLE_RATE;

// PSRAM RTP reorder backing buffer passed to rtp_init via RAOP_SETUP:
// 384 frames * 1408 bytes (352 stereo s16 samples) = ~528 KiB (~3.07 s),
// exceeding rtp.c's BUFFER_FRAMES_MIN (375) in one contiguous PSRAM allocation.
constexpr size_t kRtpSlotBytes = 352 * 4;
constexpr size_t kRtpSlotCount = 384;
constexpr size_t kRtpBackingBytes = kRtpSlotCount * kRtpSlotBytes;

// PSRAM staging ring between rtp_thread's non-blocking data callback and our
// Core 1 feeder task that enforces NTP/RTP playtime gating.
constexpr size_t kStageMaxBytes = 1408;
constexpr size_t kStageSlots = 256;

struct StageSlot {
  uint32_t playtime_ms;
  uint16_t len_bytes;
  uint8_t pcm[kStageMaxBytes];
};

geelen::AudioEngine* s_engine = nullptr;
ConfigManager* s_cfg = nullptr;

static inline uint32_t airplayDmaLatencyMs() {
  return s_engine ? s_engine->dmaLatencyMs() : kI2sDmaLatencyMs;
}
static inline uint32_t airplayTotalLatencyMs() {
  return kAirplayPrefillMs + airplayDmaLatencyMs();
}

struct raop_ctx_s* s_raop = nullptr;
uint8_t* s_rtp_backing = nullptr;

StageSlot* s_stage = nullptr;
SemaphoreHandle_t s_stage_mutex = nullptr;
SemaphoreHandle_t s_stage_sem = nullptr;
size_t s_stage_head = 0;
size_t s_stage_tail = 0;
size_t s_stage_count = 0;

TaskHandle_t s_task = nullptr;
std::atomic<bool> s_running{false};
std::atomic<bool> s_enabled{true};
std::atomic<bool> s_wifi_up{false};
std::atomic<bool> s_session_active{false};
std::atomic<bool> s_sync_gate_armed{true};
std::atomic<uint32_t> s_flush_gen{0};

uint32_t now_ms() {
  return (uint32_t)(esp_timer_get_time() / 1000ULL);
}

void stage_clear() {
  if (!s_stage_mutex) return;
  xSemaphoreTake(s_stage_mutex, portMAX_DELAY);
  s_stage_head = 0;
  s_stage_tail = 0;
  s_stage_count = 0;
  xSemaphoreGive(s_stage_mutex);
}

void stage_push(const uint8_t* data, size_t len, uint32_t playtime_ms) {
  if (!s_stage || !s_stage_mutex || !data || len == 0 || len > kStageMaxBytes) return;

  xSemaphoreTake(s_stage_mutex, portMAX_DELAY);
  if (s_stage_count >= kStageSlots) {
    s_stage_tail = (s_stage_tail + 1) % kStageSlots;
    s_stage_count--;
  }
  StageSlot& slot = s_stage[s_stage_head];
  slot.playtime_ms = playtime_ms;
  slot.len_bytes = (uint16_t)len;
  memcpy(slot.pcm, data, len);
  s_stage_head = (s_stage_head + 1) % kStageSlots;
  s_stage_count++;
  xSemaphoreGive(s_stage_mutex);

  if (s_stage_sem) xSemaphoreGive(s_stage_sem);
}

bool stage_peek(StageSlot* out) {
  if (!s_stage || !s_stage_mutex || !out) return false;
  xSemaphoreTake(s_stage_mutex, portMAX_DELAY);
  if (s_stage_count == 0) {
    xSemaphoreGive(s_stage_mutex);
    return false;
  }
  *out = s_stage[s_stage_tail];
  xSemaphoreGive(s_stage_mutex);
  return true;
}

void stage_pop() {
  if (!s_stage_mutex) return;
  xSemaphoreTake(s_stage_mutex, portMAX_DELAY);
  if (s_stage_count > 0) {
    s_stage_tail = (s_stage_tail + 1) % kStageSlots;
    s_stage_count--;
  }
  xSemaphoreGive(s_stage_mutex);
}

uint8_t map_raop_db_to_pct(double db) {
  if (db >= 0.0) return 100;
  if (db < -30.0) db = -30.0;
  double lin = pow(10.0, db / 20.0) * 100.0;
  long pct = lround(lin);
  if (pct < 1) pct = 1;
  if (pct > 100) pct = 100;
  return (uint8_t)pct;
}

bool on_raop_cmd(raop_event_t event, ...) {
  va_list args;
  va_start(args, event);
  bool ok = true;

  switch (event) {
    case RAOP_SETUP: {
      if (arbitrator().isActive() && !arbitrator().requestOwnership(ArbOwner::AirPlay)) {
        ESP_LOGW(TAG, "RAOP_SETUP rejected (auto-switch disabled)");
        ok = false;
        break;
      }
      uint8_t** buf = va_arg(args, uint8_t**);
      size_t* size = va_arg(args, size_t*);
      if (buf && size && s_rtp_backing) {
        *buf = s_rtp_backing;
        *size = kRtpBackingBytes;
      }
      stage_clear();
      s_flush_gen.fetch_add(1, std::memory_order_release);
      s_sync_gate_armed.store(true, std::memory_order_release);
      s_session_active.store(true, std::memory_order_release);
      if (s_engine && !arbitrator().isActive()) {
        s_engine->setPrefillConfig(kAirplayPrefillMs, kAirplayLowWaterMs);
        if (!voiceFeedbackActive()) s_engine->flush();
      }
      ESP_LOGI(TAG, "RAOP_SETUP (prefill=%ums dma=%ums)",
               (unsigned)kAirplayPrefillMs, (unsigned)airplayDmaLatencyMs());
      break;
    }

    case RAOP_STREAM:
      if (arbitrator().isActive() && !arbitrator().requestOwnership(ArbOwner::AirPlay)) {
        ESP_LOGW(TAG, "RAOP_STREAM rejected (auto-switch disabled)");
        ok = false;
        break;
      }
      s_session_active.store(true, std::memory_order_release);
      s_sync_gate_armed.store(true, std::memory_order_release);
      ESP_LOGI(TAG, "RAOP_STREAM");
      break;

    case RAOP_FLUSH:
      stage_clear();
      s_flush_gen.fetch_add(1, std::memory_order_release);
      s_sync_gate_armed.store(true, std::memory_order_release);
      if (s_engine) s_engine->flush();
      ESP_LOGI(TAG, "RAOP_FLUSH -> flushed AudioEngine");
      break;

    case RAOP_STOP:
      stage_clear();
      s_flush_gen.fetch_add(1, std::memory_order_release);
      s_sync_gate_armed.store(true, std::memory_order_release);
      if (s_session_active.exchange(false, std::memory_order_acq_rel)) {
        if (arbitrator().isActive()) {
          arbitrator().releaseOwnership(ArbOwner::AirPlay);
        } else if (s_engine) {
          s_engine->flush();
        }
      }
      ESP_LOGI(TAG, "RAOP_STOP");
      break;

    case RAOP_STALLED:
      stage_clear();
      s_flush_gen.fetch_add(1, std::memory_order_release);
      s_sync_gate_armed.store(true, std::memory_order_release);
      if (s_raop) raop_abort(s_raop);
      if (s_session_active.exchange(false, std::memory_order_acq_rel)) {
        if (arbitrator().isActive()) {
          arbitrator().releaseOwnership(ArbOwner::AirPlay);
        } else if (s_engine) {
          s_engine->flush();
        }
      }
      ESP_LOGW(TAG, "RAOP_STALLED -> aborted session");
      break;

    case RAOP_VOLUME: {
      double db = va_arg(args, double);
      if (s_engine && (!arbitrator().isActive() || arbitrator().canFeed(ArbOwner::AirPlay))) {
        if (db <= -144.0) {
          s_engine->setMuted(true);
          if (geelen_hal::dacHasHwVolume()) geelen_hal::dacSetVolume(0);
          ledShowVolume(0, true);
          if (logsGetKnobEnabled()) {
            ESP_LOGI(TAG, "RAOP_VOLUME: muted (db=%.2f)", db);
          }
        } else {
          uint8_t pct = map_raop_db_to_pct(db);
          s_engine->setMuted(false);
          if (geelen_hal::dacHasHwVolume()) {
            s_engine->setVolumeLR(100, 100);
            geelen_hal::dacSetVolume(pct);
          } else {
            s_engine->setVolume(pct);
          }
          ledShowVolume(pct, false);
          if (logsGetKnobEnabled()) {
            ESP_LOGI(TAG, "RAOP_VOLUME: db=%.2f -> %u%%", db, (unsigned)pct);
          }
        }
      }
      break;
    }

    case RAOP_METADATA: {
      const char* artist = va_arg(args, const char*);
      const char* album = va_arg(args, const char*);
      const char* title = va_arg(args, const char*);
      ESP_LOGI(TAG, "track: %s - %s (%s)",
               artist ? artist : "", title ? title : "", album ? album : "");
      break;
    }

    default:
      break;
  }

  va_end(args);
  return ok;
}

void on_raop_data(const uint8_t* data, size_t len, uint32_t playtime_ms) {
  if (!s_running.load(std::memory_order_relaxed)) return;
  if (arbitrator().isActive() && !arbitrator().canFeed(ArbOwner::AirPlay)) return;
  stage_push(data, len, playtime_ms);
}

void start_raop_if_ready() {
  if (s_raop || !s_enabled.load(std::memory_order_acquire) ||
      !s_wifi_up.load(std::memory_order_acquire) || !mdnsIsUp()) {
    return;
  }

  esp_netif_ip_info_t ip_info{};
  esp_netif_t* netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  if (!netif || esp_netif_get_ip_info(netif, &ip_info) != ESP_OK || ip_info.ip.addr == 0) {
    return;
  }

  uint8_t mac[6] = {0};
  esp_read_mac(mac, ESP_MAC_WIFI_STA);

  char host[HOSTNAME_MAX] = {0};
  if (s_cfg) s_cfg->getHostname(host, sizeof(host));
  if (!host[0] && !identityCopyHostname(host, sizeof(host))) {
    snprintf(host, sizeof(host), "pareto-amp");
  }

  s_raop = raop_create(ip_info.ip.addr, host, mac, 11025, &on_raop_cmd, &on_raop_data);
  if (s_raop) {
    ESP_LOGI(TAG, "AirPlay 1 ready (%02X%02X%02X%02X%02X%02X@%s on port 5000)",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], host);
  } else {
    ESP_LOGE(TAG, "raop_create failed");
  }
}

void stop_raop() {
  s_session_active.store(false, std::memory_order_release);
  if (s_raop) {
    raop_delete(s_raop);
    s_raop = nullptr;
  }
  stage_clear();
  if (s_engine && (!arbitrator().isActive() || arbitrator().canFeed(ArbOwner::AirPlay))) {
    s_engine->flush();
  }
}

void airplay_task(void*) {
  StageSlot slot{};
  const size_t max_ring_frames =
      (size_t)geelen::SAMPLE_RATE * 320U / 1000U;

  while (s_running.load(std::memory_order_acquire)) {
    const bool should_listen =
        s_enabled.load(std::memory_order_acquire) &&
        s_wifi_up.load(std::memory_order_acquire) && mdnsIsUp();
    if (!s_raop && should_listen) {
      start_raop_if_ready();
    } else if (s_raop && !should_listen) {
      stop_raop();
    }

    if (!stage_peek(&slot)) {
      if (s_stage_sem) {
        xSemaphoreTake(s_stage_sem, pdMS_TO_TICKS(100));
      } else {
        vTaskDelay(pdMS_TO_TICKS(20));
      }
      continue;
    }

    if (arbitrator().isActive() && !arbitrator().canFeed(ArbOwner::AirPlay)) {
      stage_pop();
      continue;
    }

    if (voiceFeedbackActive()) {
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }

    const uint32_t gen = s_flush_gen.load(std::memory_order_acquire);
    const uint32_t now = now_ms();
    const uint32_t total_lat_ms = airplayTotalLatencyMs();
    const uint32_t target_feed = slot.playtime_ms - total_lat_ms;
    const int32_t wait_ms = (int32_t)(target_feed - now);

    if (s_sync_gate_armed.load(std::memory_order_acquire)) {
      if (wait_ms > 5) {
        uint32_t sleep_ms = (uint32_t)wait_ms;
        if (sleep_ms > 20U) sleep_ms = 20U;
        const TickType_t ticks = pdMS_TO_TICKS(sleep_ms);
        vTaskDelay(ticks > 0 ? ticks : 1);
        continue;
      }
      if ((int32_t)(now - target_feed) > 50) {
        stage_pop();
        continue;
      }
      s_sync_gate_armed.store(false, std::memory_order_release);
      ESP_LOGI(TAG, "sync gate released (playtime=%lu now=%lu total_lat=%lu ms)",
               (unsigned long)slot.playtime_ms, (unsigned long)now,
               (unsigned long)total_lat_ms);
    } else {
      if ((int32_t)(now - slot.playtime_ms) > 40) {
        stage_pop();
        continue;
      }
      if (wait_ms > 320 ||
          (s_engine && s_engine->bufferedFrames() >= max_ring_frames)) {
        const TickType_t ticks = pdMS_TO_TICKS(10);
        vTaskDelay(ticks > 0 ? ticks : 1);
        continue;
      }
    }

    if (gen != s_flush_gen.load(std::memory_order_acquire)) {
      continue;
    }

    if (s_engine && arbitrator().canFeed(ArbOwner::AirPlay)) {
      s_engine->feedPCM(slot.pcm, slot.len_bytes);
    }
    stage_pop();
  }

  stop_raop();
  s_task = nullptr;
  vTaskDelete(nullptr);
}

void on_wifi_up(void*, esp_event_base_t, int32_t, void*) {
  s_wifi_up.store(true, std::memory_order_release);
  if (s_stage_sem) xSemaphoreGive(s_stage_sem);
}

void on_wifi_down(void*, esp_event_base_t, int32_t, void*) {
  s_wifi_up.store(false, std::memory_order_release);
  if (s_stage_sem) xSemaphoreGive(s_stage_sem);
}

}  // namespace

bool airplayStart(geelen::AudioEngine* engine, ConfigManager* cfg) {
  if (!engine || !cfg) return false;
  if (s_running.load(std::memory_order_acquire)) return true;

  s_engine = engine;
  s_cfg = cfg;
  if (!arbitrator().isActive()) {
    s_engine->setPrefillConfig(kAirplayPrefillMs, kAirplayLowWaterMs);
    s_enabled.store(true, std::memory_order_release);
  } else {
    s_enabled.store(arbitrator().isEnabled(), std::memory_order_release);
  }

  if (!s_rtp_backing) {
    s_rtp_backing = (uint8_t*)heap_caps_malloc(kRtpBackingBytes, MALLOC_CAP_SPIRAM);
    if (!s_rtp_backing) {
      ESP_LOGE(TAG, "failed to allocate %u bytes PSRAM RTP buffer", (unsigned)kRtpBackingBytes);
      return false;
    }
  }
  if (!s_stage) {
    s_stage = (StageSlot*)heap_caps_calloc(kStageSlots, sizeof(StageSlot), MALLOC_CAP_SPIRAM);
    if (!s_stage) {
      ESP_LOGE(TAG, "failed to allocate PSRAM playout stage ring");
      return false;
    }
  }
  if (!s_stage_mutex) s_stage_mutex = xSemaphoreCreateMutex();
  if (!s_stage_sem) s_stage_sem = xSemaphoreCreateBinary();
  if (!s_stage_mutex || !s_stage_sem) return false;

  stage_clear();
  s_sync_gate_armed.store(true, std::memory_order_release);
  s_session_active.store(false, std::memory_order_release);
  s_running.store(true, std::memory_order_release);

  eventRegister(EV_WIFI_UP, &on_wifi_up, nullptr);
  eventRegister(EV_WIFI_DOWN, &on_wifi_down, nullptr);
  eventRegister(EV_WIFI_AP_FALLBACK, &on_wifi_down, nullptr);

  esp_netif_ip_info_t ip_info{};
  esp_netif_t* netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  if (netif && esp_netif_get_ip_info(netif, &ip_info) == ESP_OK && ip_info.ip.addr != 0) {
    s_wifi_up.store(true, std::memory_order_release);
  }

  // Pinned to Core 1 at priority 5 (below audio_task at 20), 6144-byte internal DRAM stack.
  if (xTaskCreatePinnedToCore(airplay_task, "airplay", 6144, nullptr, 5, &s_task, 1) != pdPASS) {
    ESP_LOGE(TAG, "failed to create airplay task");
    s_running.store(false, std::memory_order_release);
    return false;
  }

  ESP_LOGI(TAG, "AirPlay 1 receiver armed (enabled=%d, Core 1 prio 5, stack 6144 B DRAM, PSRAM buffers)",
           (int)s_enabled.load(std::memory_order_relaxed));
  return true;
}

void airplayStop() {
  s_running.store(false, std::memory_order_release);
  if (s_stage_sem) xSemaphoreGive(s_stage_sem);
}

bool airplayIsRunning() {
  return s_running.load(std::memory_order_acquire);
}

void airplaySetEnabled(bool enabled) {
  s_enabled.store(enabled, std::memory_order_release);
  if (!enabled) {
    s_session_active.store(false, std::memory_order_release);
    stage_clear();
    s_flush_gen.fetch_add(1, std::memory_order_release);
    s_sync_gate_armed.store(true, std::memory_order_release);
    if (s_raop) raop_abort(s_raop);
  }
  if (s_stage_sem) xSemaphoreGive(s_stage_sem);
}

void airplayStopSession() {
  s_session_active.store(false, std::memory_order_release);
  stage_clear();
  s_flush_gen.fetch_add(1, std::memory_order_release);
  s_sync_gate_armed.store(true, std::memory_order_release);
  if (s_raop) raop_abort(s_raop);
  if (s_stage_sem) xSemaphoreGive(s_stage_sem);
}

void airplaySetRemoteVolumePct(uint8_t, bool) {}

}  // namespace geelen_idf

#endif  // HAL_HAS_AIRPLAY
