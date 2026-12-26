// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Geelen Audio contributors

#include "idf_spotify.h"

#if HAL_HAS_SPOTIFY

#include "audio_engine.h"
#include "cspot_private.h"
#include "hal/dac.h"
#include "idf_audio_arbitrator.h"
#include "idf_config_manager.h"
#include "idf_events.h"
#include "idf_led.h"
#include "idf_logs.h"
#include "idf_mdns.h"
#include "idf_voice_feedback.h"
#include "idf_volume.h"

#include "esp_log.h"
#include "esp_timer.h"

#include <atomic>
#include <cstdarg>
#include <cstdint>

namespace geelen_idf {

namespace {

constexpr const char* TAG = "spotify";
constexpr uint32_t kSpotifyPrefillMs = 300;
constexpr uint32_t kSpotifyLowWaterMs = 60;
constexpr size_t kSpotifyHighWaterFrames = (geelen::SAMPLE_RATE * 9) / 5;  // 1800 ms (covers ~1.1 s TLS track handover)

geelen::AudioEngine* s_engine = nullptr;
ConfigManager* s_cfg = nullptr;
struct cspot_s* s_cspot = nullptr;

std::atomic<bool> s_running{false};
std::atomic<bool> s_enabled{true};
std::atomic<bool> s_session_active{false};
std::atomic<bool> s_paused{false};
std::atomic<bool> s_track_started_seen{false};
esp_timer_handle_t s_idle_timer = nullptr;
std::atomic<bool> s_idle_armed{false};

void clear_spotify_idle() {
  s_idle_armed.store(false, std::memory_order_release);
  if (s_idle_timer) (void)esp_timer_stop(s_idle_timer);
}

void arm_spotify_idle() {
  if (!arbitrator().isActive() || !s_cfg) return;
  const uint16_t idle_s = s_cfg->getSpotifyIdleSec();
  if (idle_s == 0) {
    clear_spotify_idle();
    return;
  }
  s_idle_armed.store(true, std::memory_order_release);
  if (s_idle_timer) {
    (void)esp_timer_stop(s_idle_timer);
    esp_timer_start_once(s_idle_timer, (uint64_t)idle_s * 1000000ULL);
  }
}

void on_spotify_idle_timer(void*) {
  if (s_idle_armed.load(std::memory_order_acquire)) {
    eventPost(EV_SPOTIFY_IDLE_TIMEOUT, nullptr, 0);
  }
}

void on_spotify_idle_timeout_event(void*, esp_event_base_t, int32_t, void*) {
  if (!s_idle_armed.exchange(false, std::memory_order_acq_rel)) return;
  if (!arbitrator().isActive() || !arbitrator().canFeed(ArbOwner::Spotify)) return;
  if (!s_paused.load(std::memory_order_acquire)) return;
  const uint16_t idle_s = s_cfg ? s_cfg->getSpotifyIdleSec() : 1;
  ESP_LOGI(TAG, "Spotify idle for %u s with no track — disconnecting", (unsigned)idle_s);
  s_session_active.store(false, std::memory_order_release);
  s_paused.store(false, std::memory_order_release);
  arbitrator().releaseOwnership(ArbOwner::Spotify);
}

bool spotify_cmd_cb(cspot_event_t event, ...) {
  va_list args;
  va_start(args, event);
  bool ok = true;

  switch (event) {
    case CSPOT_BUSY:
      ok = s_enabled.load(std::memory_order_acquire) &&
           (!arbitrator().isActive() || arbitrator().isEnabled());
      break;

    case CSPOT_START: {
      (void)va_arg(args, int);  // sample_rate (44100 Hz)
      if (arbitrator().isActive() && !arbitrator().requestOwnership(ArbOwner::Spotify)) {
        ESP_LOGW(TAG, "CSPOT_START rejected (auto-switch disabled)");
        ok = false;
        break;
      }
      const bool new_session = !s_session_active.exchange(true, std::memory_order_acq_rel);
      clear_spotify_idle();
      s_paused.store(false, std::memory_order_release);
      s_track_started_seen.store(false, std::memory_order_release);
      if (s_engine && !arbitrator().isActive()) {
        s_engine->setPrefillConfig(kSpotifyPrefillMs, kSpotifyLowWaterMs);
        if (!voiceFeedbackActive()) s_engine->flush();
      }
      volumeOnProtocolSessionStart(VolProto::Spotify, new_session);
      ESP_LOGI(TAG, "CSPOT_START (44100 Hz, prefill=%ums, new=%d)",
               (unsigned)kSpotifyPrefillMs, (int)new_session);
      break;
    }

    case CSPOT_PLAY:
      if (arbitrator().isActive() && !arbitrator().canFeed(ArbOwner::Spotify)) {
        if (!arbitrator().requestOwnership(ArbOwner::Spotify)) {
          ESP_LOGW(TAG, "CSPOT_PLAY rejected (auto-switch disabled)");
          ok = false;
          break;
        }
      }
      clear_spotify_idle();
      s_paused.store(false, std::memory_order_release);
      s_session_active.store(true, std::memory_order_release);
      ESP_LOGI(TAG, "CSPOT_PLAY");
      break;

    case CSPOT_PAUSE:
    case CSPOT_STOP:
      s_paused.store(true, std::memory_order_release);
      if (s_engine && (!arbitrator().isActive() || arbitrator().canFeed(ArbOwner::Spotify)) &&
          !voiceFeedbackActive()) {
        s_engine->flush();
      }
      if (arbitrator().isActive()) {
        if (arbitrator().canFeed(ArbOwner::Spotify)) {
          arm_spotify_idle();
        }
      } else {
        s_session_active.store(false, std::memory_order_release);
      }
      ESP_LOGI(TAG, "%s", event == CSPOT_STOP ? "CSPOT_STOP" : "CSPOT_PAUSE");
      break;

    case CSPOT_DISC:
      clear_spotify_idle();
      s_paused.store(false, std::memory_order_release);
      if (s_session_active.exchange(false, std::memory_order_acq_rel)) {
        if (arbitrator().isActive()) {
          arbitrator().releaseOwnership(ArbOwner::Spotify);
        } else if (s_engine && !voiceFeedbackActive()) {
          s_engine->flush();
        }
      }
      ESP_LOGI(TAG, "CSPOT_DISC");
      break;

    case CSPOT_FLUSH:
      s_track_started_seen.store(false, std::memory_order_release);
      if (s_engine && (!arbitrator().isActive() || arbitrator().canFeed(ArbOwner::Spotify)) &&
          !voiceFeedbackActive()) {
        s_engine->flush();
      }
      ESP_LOGI(TAG, "CSPOT_FLUSH");
      break;

    case CSPOT_SEEK: {
      int pos_ms = va_arg(args, int);
      s_track_started_seen.store(false, std::memory_order_release);
      if (s_engine && (!arbitrator().isActive() || arbitrator().canFeed(ArbOwner::Spotify)) &&
          !voiceFeedbackActive()) {
        s_engine->flush();
      }
      ESP_LOGI(TAG, "CSPOT_SEEK -> %d ms", pos_ms);
      break;
    }

    case CSPOT_VOLUME: {
      int vol16 = va_arg(args, int);
      if (vol16 < 0) vol16 = 0;
      if (vol16 > 65535) vol16 = 65535;
      uint8_t pct = (uint8_t)((vol16 * 100 + 32767) / 65535);
      const bool is_active = (!arbitrator().isActive() || arbitrator().canFeed(ArbOwner::Spotify));
      volumeOnProtocolRemote(VolProto::Spotify, pct, false, is_active);
      if (logsGetKnobEnabled()) {
        ESP_LOGI(TAG, "CSPOT_VOLUME: %d -> %u%%", vol16, (unsigned)pct);
      }
      break;
    }

    case CSPOT_TRACK_INFO: {
      int duration = va_arg(args, int);
      int offset = va_arg(args, int);
      const char* artist = va_arg(args, const char*);
      const char* album = va_arg(args, const char*);
      const char* title = va_arg(args, const char*);
      (void)va_arg(args, const char*);  // imageUrl
      ESP_LOGI(TAG, "track: %s - %s (%s) [%d/%d ms]",
               artist ? artist : "", title ? title : "", album ? album : "",
               offset, duration);
      break;
    }

    case CSPOT_QUERY_STARTED: {
      uint32_t* started = va_arg(args, uint32_t*);
      if (started) {
        *started = (s_track_started_seen.load(std::memory_order_acquire) &&
                    s_engine && s_engine->isOutputActive()) ? 1U : 0U;
      }
      break;
    }

    case CSPOT_QUERY_REMAINING: {
      uint32_t* remains = va_arg(args, uint32_t*);
      if (remains) {
        *remains = s_engine
                       ? (uint32_t)((s_engine->bufferedFrames() * 1000ULL) / geelen::SAMPLE_RATE)
                       : 0U;
      }
      break;
    }

    default:
      break;
  }

  va_end(args);
  return ok;
}

uint32_t spotify_data_cb(const uint8_t* data, size_t len) {
  if (!data || len == 0) return 0;
  if (!s_enabled.load(std::memory_order_acquire) || !s_engine) return (uint32_t)len;
  if (arbitrator().isActive() && !arbitrator().canFeed(ArbOwner::Spotify)) {
    return (uint32_t)len;
  }
  if (s_paused.load(std::memory_order_acquire) || voiceFeedbackActive()) {
    return 0;
  }
  if (s_engine->bufferedFrames() >= kSpotifyHighWaterFrames) {
    return 0;
  }
  s_engine->feedPCM(data, len);
  s_track_started_seen.store(true, std::memory_order_release);
  return (uint32_t)len;
}

void on_wifi_up(void*, esp_event_base_t, int32_t, void*) {
  if (s_cspot) {
    cspot_set_mdns_enabled(s_cspot, s_enabled.load(std::memory_order_acquire));
  }
}

void on_wifi_down(void*, esp_event_base_t, int32_t, void*) {
  if (s_cspot) {
    cspot_set_mdns_enabled(s_cspot, false);
  }
}

}  // namespace

bool spotifyStart(geelen::AudioEngine* engine, ConfigManager* cfg) {
  if (!engine || !cfg) return false;
  if (s_running.load(std::memory_order_acquire)) return true;

  s_engine = engine;
  s_cfg = cfg;
  if (!arbitrator().isActive()) {
    s_engine->setPrefillConfig(kSpotifyPrefillMs, kSpotifyLowWaterMs);
    s_enabled.store(true, std::memory_order_release);
  } else {
    s_enabled.store(arbitrator().isEnabled(), std::memory_order_release);
  }

  char name[DEV_NAME_MAX] = {0};
  cfg->getDeviceName(name, sizeof(name));

  const uint8_t l = cfg->getVolumeL();
  const uint8_t r = cfg->getVolumeR();
  const uint8_t vol_pct = l > r ? l : r;
  const int vol16 = (int)((vol_pct * 65535U) / 100U);

  cspot_config_t scfg{};
  scfg.device_name = name[0] ? name : "ParetoAmp";
  scfg.http_port = 80;
  scfg.bitrate = 160;
  scfg.initial_volume = vol16;
  scfg.zeroconf = true;
  scfg.cmd_cb = &spotify_cmd_cb;
  scfg.data_cb = &spotify_data_cb;

  s_cspot = cspot_create(&scfg);
  if (!s_cspot) {
    ESP_LOGE(TAG, "cspot_create failed");
    return false;
  }

  cspot_set_enabled(s_cspot, s_enabled.load(std::memory_order_acquire));
  s_running.store(true, std::memory_order_release);

  if (!s_idle_timer) {
    esp_timer_create_args_t targs{};
    targs.callback = &on_spotify_idle_timer;
    targs.name = "spot-idle";
    esp_timer_create(&targs, &s_idle_timer);
  }
  eventRegister(EV_SPOTIFY_IDLE_TIMEOUT, &on_spotify_idle_timeout_event, nullptr);
  eventRegister(EV_WIFI_UP, &on_wifi_up, nullptr);
  eventRegister(EV_WIFI_DOWN, &on_wifi_down, nullptr);
  eventRegister(EV_WIFI_AP_FALLBACK, &on_wifi_down, nullptr);

  if (mdnsIsUp()) {
    cspot_set_mdns_enabled(s_cspot, s_enabled.load(std::memory_order_acquire));
  }

  ESP_LOGI(TAG, "Spotify Connect receiver armed (name=\"%s\" enabled=%d)",
           scfg.device_name, (int)s_enabled.load(std::memory_order_relaxed));
  return true;
}

void spotifyApplyIdentity() {
  if (s_cspot && s_cfg) {
    char name[DEV_NAME_MAX] = {0};
    s_cfg->getDeviceName(name, sizeof(name));
    if (name[0]) cspot_set_device_name(s_cspot, name);
  }
}

void spotifyStop() {
  clear_spotify_idle();
  s_enabled.store(false, std::memory_order_release);
  s_session_active.store(false, std::memory_order_release);
  if (s_cspot) {
    cspot_set_mdns_enabled(s_cspot, false);
    cspot_set_enabled(s_cspot, false);
  }
  s_running.store(false, std::memory_order_release);
}

bool spotifyIsRunning() {
  return s_running.load(std::memory_order_acquire);
}

void spotifySetEnabled(bool enabled) {
  s_enabled.store(enabled, std::memory_order_release);
  if (!enabled) {
    clear_spotify_idle();
    s_session_active.store(false, std::memory_order_release);
    s_paused.store(false, std::memory_order_release);
  }
  if (s_cspot) {
    cspot_set_enabled(s_cspot, enabled);
    if (mdnsIsUp()) {
      cspot_set_mdns_enabled(s_cspot, enabled);
    }
  }
}

void spotifyStopSession() {
  clear_spotify_idle();
  s_session_active.store(false, std::memory_order_release);
  s_paused.store(false, std::memory_order_release);
  if (s_cspot) cspot_stop_session(s_cspot);
}

void spotifyOnIdleSettingChanged() {
  if (s_paused.load(std::memory_order_acquire) &&
      arbitrator().isActive() && arbitrator().canFeed(ArbOwner::Spotify)) {
    arm_spotify_idle();
  }
}

void spotifySetRemoteVolumePct(uint8_t pct) {
  if (!s_cspot) return;
  if (pct > 100) pct = 100;
  const int vol16 = (int)(((uint32_t)pct * 65535U + 50U) / 100U);
  cspot_set_volume(s_cspot, vol16);
}

bool spotifyIsActive() {
  return s_running.load(std::memory_order_acquire) &&
         s_enabled.load(std::memory_order_acquire) &&
         s_session_active.load(std::memory_order_acquire) &&
         (!arbitrator().isActive() || arbitrator().canFeed(ArbOwner::Spotify));
}

bool spotifyNextTrack() {
  if (!s_cspot || !spotifyIsActive()) return false;
  if (logsGetKnobEnabled()) {
    ESP_LOGI(TAG, "next track requested via encoder");
  }
  return cspot_cmd(s_cspot, CSPOT_NEXT, nullptr);
}

bool spotifyPrevTrack() {
  if (!s_cspot || !spotifyIsActive()) return false;
  if (logsGetKnobEnabled()) {
    ESP_LOGI(TAG, "previous track requested via encoder");
  }
  return cspot_cmd(s_cspot, CSPOT_PREV, nullptr);
}

bool spotifyPlayPause() {
  if (!s_cspot || !spotifyIsActive()) return false;
  if (logsGetKnobEnabled()) {
    ESP_LOGI(TAG, "play/pause requested via encoder");
  }
  return cspot_cmd(s_cspot, CSPOT_TOGGLE, nullptr);
}

bool spotifyStopPlayback() {
  if (!s_cspot || !spotifyIsActive()) return false;
  if (logsGetKnobEnabled()) {
    ESP_LOGI(TAG, "stop requested via button");
  }
  return cspot_cmd(s_cspot, CSPOT_STOP, nullptr);
}

bool spotifyRegisterHttpHandlers(httpd_handle_t server) {
  if (!server) return false;
  httpd_uri_t get_uri{
      .uri = "/spotify_info",
      .method = HTTP_GET,
      .handler = &cspot_handle_http_get,
      .user_ctx = nullptr,
  };
  httpd_uri_t post_uri{
      .uri = "/spotify_info",
      .method = HTTP_POST,
      .handler = &cspot_handle_http_post,
      .user_ctx = nullptr,
  };
  esp_err_t r1 = httpd_register_uri_handler(server, &get_uri);
  esp_err_t r2 = httpd_register_uri_handler(server, &post_uri);
  if (r1 != ESP_OK || r2 != ESP_OK) {
    ESP_LOGE(TAG, "failed to register /spotify_info handlers (get=%s post=%s)",
             esp_err_to_name(r1), esp_err_to_name(r2));
    return false;
  }
  return true;
}

}  // namespace geelen_idf

#endif  // HAL_HAS_SPOTIFY
