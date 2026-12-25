// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Geelen Audio contributors

#include "idf_audio_arbitrator.h"

#if CONFIG_IDF_TARGET_ESP32S3 || CONFIG_IDF_TARGET_ESP32

#include "audio_engine.h"
#include "idf_config_manager.h"
#include "idf_events.h"
#include "idf_led.h"
#include "idf_state_stream.h"
#include "idf_voice_feedback.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include <atomic>
#include <cstdio>

namespace geelen_idf {

namespace {

constexpr const char* TAG = "arb";
constexpr uint32_t kDefaultGraceMs = 4000;
constexpr uint32_t kAirplayRingSteadyMs = 65;
constexpr uint32_t kAirplayLowWaterMs = 40;
constexpr uint32_t kSpotifyPrefillMs = 300;
constexpr uint32_t kSpotifyLowWaterMs = 60;
// USB mode uses 6 * 128 = 768-frame I2S DMA (~17.4 ms); 62 ms prefill (~2734 frames) + 0..10 ms
// FreeRTOS tick wake lands centered near target 2205 frames (~67 ms total latency, ~47 ms margin).
constexpr uint32_t kUsbPrefillMs = 62;
constexpr uint32_t kUsbLowWaterMs = 3;

geelen::AudioEngine* s_engine = nullptr;
ConfigManager* s_cfg = nullptr;
ArbHooks s_hooks{};
SemaphoreHandle_t s_mutex = nullptr;
esp_timer_handle_t s_grace_timer = nullptr;

std::atomic<bool> s_active{false};
std::atomic<bool> s_enabled{true};
std::atomic<bool> s_mix_airplay{true};
std::atomic<bool> s_mix_dlna{true};
std::atomic<bool> s_mix_spotify{true};
std::atomic<bool> s_mix_snap{true};
std::atomic<ArbOwner> s_default_owner{ArbOwner::Snapclient};
std::atomic<ArbOwner> s_owner{ArbOwner::Snapclient};
std::atomic<ArbState> s_state{ArbState::Snapclient};
ArbOwner s_last_non_default = ArbOwner::Snapclient;
uint32_t s_grace_epoch = 0;
bool s_mute_grace = false;

uint32_t currentGraceMs() {
  uint32_t ms = s_cfg ? s_cfg->getArbGraceMs() : kDefaultGraceMs;
  if (ms < 1000u) ms = 1000u;
  if (ms > 1200000u) ms = 1200000u;
  return ms;
}

uint64_t currentGraceUs() {
  return (uint64_t)currentGraceMs() * 1000ULL;
}

const char* ownerDisplayName(ArbOwner o) {
  switch (o) {
    case ArbOwner::AirPlay:    return "AirPlay";
    case ArbOwner::DLNA:       return "DLNA";
    case ArbOwner::Spotify:    return "Spotify";
    case ArbOwner::Usb:        return "Usb";
    case ArbOwner::Snapclient:
    default:                   return "Snapclient";
  }
}

void formatGraceSec(char* out, size_t cap, uint32_t ms) {
  if (ms >= 60000u && (ms % 1000u) == 0u) {
    const uint32_t sec = ms / 1000u;
    const uint32_t m = sec / 60u;
    const uint32_t r = sec % 60u;
    if (r == 0u) snprintf(out, cap, "%um", (unsigned)m);
    else snprintf(out, cap, "%um%us", (unsigned)m, (unsigned)r);
  } else if ((ms % 1000u) == 0u) {
    snprintf(out, cap, "%us", (unsigned)(ms / 1000u));
  } else {
    snprintf(out, cap, "%.1fs", ms / 1000.0);
  }
}

ArbState stateForOwner(ArbOwner o) {
  switch (o) {
    case ArbOwner::Snapclient: return ArbState::Snapclient;
    case ArbOwner::AirPlay:    return ArbState::AirPlay;
    case ArbOwner::DLNA:       return ArbState::DLNA;
    case ArbOwner::Spotify:    return ArbState::Spotify;
    case ArbOwner::Usb:        return ArbState::Usb;
  }
  return ArbState::Snapclient;
}

bool isDirectCast(ArbState st) {
  return st == ArbState::AirPlay || st == ArbState::DLNA || st == ArbState::Spotify;
}

void applyPrefillForOwner(ArbOwner owner) {
  if (!s_engine) return;
  if (owner == ArbOwner::AirPlay) {
    s_engine->setPrefillConfig(s_engine->dmaLatencyMs() + kAirplayRingSteadyMs, kAirplayLowWaterMs);
  } else if (owner == ArbOwner::Spotify) {
    s_engine->setPrefillConfig(kSpotifyPrefillMs, kSpotifyLowWaterMs);
  } else if (owner == ArbOwner::Usb) {
    s_engine->setPrefillConfig(kUsbPrefillMs, kUsbLowWaterMs);
  } else {
    s_engine->setPrefillConfig(geelen::AUDIO_PREFILL_MS, geelen::AUDIO_LOW_WATER_MS);
  }
}

bool isProtocolAllowed(ArbOwner o, ArbOwner def) {
  if (o == def) return true;
  if (!s_enabled.load(std::memory_order_acquire)) return false;
  switch (o) {
    case ArbOwner::AirPlay:    return s_mix_airplay.load(std::memory_order_acquire);
    case ArbOwner::DLNA:       return s_mix_dlna.load(std::memory_order_acquire);
    case ArbOwner::Spotify:    return s_mix_spotify.load(std::memory_order_acquire);
    case ArbOwner::Snapclient: return s_mix_snap.load(std::memory_order_acquire);
    case ArbOwner::Usb:        return def == ArbOwner::Usb;
  }
  return false;
}

void stopSessionForOwner(ArbOwner owner) {
  if (owner == ArbOwner::AirPlay && s_hooks.stop_airplay_session) {
    s_hooks.stop_airplay_session();
  } else if (owner == ArbOwner::DLNA && s_hooks.stop_dlna_playback) {
    s_hooks.stop_dlna_playback();
  } else if (owner == ArbOwner::Spotify && s_hooks.stop_spotify_session) {
    s_hooks.stop_spotify_session();
  }
}

void log_heap(const char* action) {
  const size_t dram = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  const size_t psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
  ESP_LOGI(TAG, "%s (state=%s enabled=%d dram=%u B psram=%u B)",
           action, arbitrator().stateName(), (int)s_enabled.load(std::memory_order_relaxed),
           (unsigned)dram, (unsigned)psram);
}

void on_grace_timer(void*) {
  uint32_t epoch = 0;
  if (s_mutex && xSemaphoreTake(s_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
    epoch = s_grace_epoch;
    xSemaphoreGive(s_mutex);
  }
  eventPost(EV_ARB_GRACE_EXPIRED, &epoch, sizeof(epoch));
}

inline void notify_arb_state_changed() {
  stateStreamMarkDirty();
  ledNotifyStateChanged();
}

void on_grace_expired_event(void*, esp_event_base_t, int32_t, void* event_data) {
  if (!s_active.load(std::memory_order_acquire) || !s_mutex) return;
  const uint32_t evt_epoch = event_data ? *static_cast<const uint32_t*>(event_data) : 0;

  ArbOwner prev = ArbOwner::Snapclient;
  ArbOwner def = ArbOwner::Snapclient;
  xSemaphoreTake(s_mutex, portMAX_DELAY);
  if (s_state.load(std::memory_order_relaxed) != ArbState::GraceWait ||
      evt_epoch != s_grace_epoch) {
    xSemaphoreGive(s_mutex);
    return;
  }
  prev = s_last_non_default;
  def = s_default_owner.load(std::memory_order_relaxed);
  s_mute_grace = false;
  s_owner.store(def, std::memory_order_release);
  s_state.store(stateForOwner(def), std::memory_order_release);
  xSemaphoreGive(s_mutex);

  stopSessionForOwner(prev);

  if (s_hooks.restore_local_volume) {
    s_hooks.restore_local_volume();
  }
  if (def == ArbOwner::Snapclient && s_hooks.on_snapclient_resumed) {
    s_hooks.on_snapclient_resumed();
  }
  if (s_engine) {
    applyPrefillForOwner(def);
    if (!voiceFeedbackActive()) s_engine->flush();
  }

  char gs[16];
  formatGraceSec(gs, sizeof(gs), currentGraceMs());
  char msg[64];
  snprintf(msg, sizeof(msg), "%s mute wait expired -> %s", gs, ownerDisplayName(def));
  log_heap(msg);
  notify_arb_state_changed();
}

}  // namespace

void AudioArbitrator::init(geelen::AudioEngine* engine, ConfigManager* cfg,
                           const ArbHooks& hooks, ArbOwner default_owner) {
  s_engine = engine;
  s_cfg = cfg;
  s_hooks = hooks;
  if (!s_mutex) s_mutex = xSemaphoreCreateMutex();
  if (!s_grace_timer) {
    esp_timer_create_args_t targs{};
    targs.callback = &on_grace_timer;
    targs.name = "arb-grace";
    esp_timer_create(&targs, &s_grace_timer);
  }
  eventRegister(EV_ARB_GRACE_EXPIRED, &on_grace_expired_event, nullptr);

  const bool en = (default_owner == ArbOwner::Usb)
                      ? (cfg ? cfg->getUsbAutoSwitchEnabled() : true)
                      : (cfg ? cfg->getAutoSwitchEnabled() : true);
  s_enabled.store(en, std::memory_order_release);
  s_mix_airplay.store(cfg ? cfg->getArbMixAirPlay() : true, std::memory_order_release);
  s_mix_dlna.store(cfg ? cfg->getArbMixDlna() : true, std::memory_order_release);
  s_mix_spotify.store(cfg ? cfg->getArbMixSpotify() : true, std::memory_order_release);
  s_mix_snap.store(cfg ? cfg->getArbMixSnap() : true, std::memory_order_release);
  s_default_owner.store(default_owner, std::memory_order_release);
  s_owner.store(default_owner, std::memory_order_release);
  s_state.store(stateForOwner(default_owner), std::memory_order_release);
  s_last_non_default = default_owner;
  s_grace_epoch = 0;
  s_mute_grace = false;
  if (s_engine) {
    applyPrefillForOwner(default_owner);
  }
  s_active.store(true, std::memory_order_release);
  if (s_hooks.set_airplay_enabled) {
    s_hooks.set_airplay_enabled(en && s_mix_airplay.load(std::memory_order_acquire));
  }
  if (s_hooks.set_dlna_enabled) {
    s_hooks.set_dlna_enabled(en && s_mix_dlna.load(std::memory_order_acquire));
  }
  if (s_hooks.set_spotify_enabled) {
    s_hooks.set_spotify_enabled(en && s_mix_spotify.load(std::memory_order_acquire));
  }
  log_heap("arbitrator initialized");
}

bool AudioArbitrator::isActive() const {
  return s_active.load(std::memory_order_acquire);
}

void AudioArbitrator::setEnabled(bool en) {
  if (!s_active.load(std::memory_order_acquire) || !s_mutex) {
    s_enabled.store(en, std::memory_order_release);
    return;
  }

  xSemaphoreTake(s_mutex, portMAX_DELAY);
  const bool prev_en = s_enabled.load(std::memory_order_relaxed);
  s_enabled.store(en, std::memory_order_release);
  if (prev_en == en) {
    xSemaphoreGive(s_mutex);
    return;
  }

  const ArbOwner def = s_default_owner.load(std::memory_order_relaxed);
  bool was_dlna = false;
  bool was_spotify = false;
  bool was_airplay = false;
  if (!en) {
    s_grace_epoch++;
    s_mute_grace = false;
    if (s_grace_timer) (void)esp_timer_stop(s_grace_timer);
    const ArbState st = s_state.load(std::memory_order_relaxed);
    was_airplay = (st == ArbState::AirPlay ||
                   (st == ArbState::GraceWait && s_last_non_default == ArbOwner::AirPlay));
    was_dlna = (st == ArbState::DLNA ||
                (st == ArbState::GraceWait && s_last_non_default == ArbOwner::DLNA));
    was_spotify = (st == ArbState::Spotify ||
                   (st == ArbState::GraceWait && s_last_non_default == ArbOwner::Spotify));
    s_owner.store(def, std::memory_order_release);
    s_state.store(stateForOwner(def), std::memory_order_release);
  }
  xSemaphoreGive(s_mutex);

  if (!en) {
    if (s_hooks.set_airplay_enabled) s_hooks.set_airplay_enabled(false);
    if (s_hooks.set_dlna_enabled) s_hooks.set_dlna_enabled(false);
    if (s_hooks.set_spotify_enabled) s_hooks.set_spotify_enabled(false);
    if (was_airplay && s_hooks.stop_airplay_session) s_hooks.stop_airplay_session();
    if (was_dlna && s_hooks.stop_dlna_playback) s_hooks.stop_dlna_playback();
    if (was_spotify && s_hooks.stop_spotify_session) s_hooks.stop_spotify_session();
    if (s_hooks.restore_local_volume) s_hooks.restore_local_volume();
    if (def == ArbOwner::Snapclient && (was_airplay || was_dlna || was_spotify) &&
        s_hooks.on_snapclient_resumed) {
      s_hooks.on_snapclient_resumed();
    }
    if (s_engine) {
      applyPrefillForOwner(def);
      if (!voiceFeedbackActive()) s_engine->flush();
    }
    log_heap(def == ArbOwner::Usb ? "auto-switch DISABLED -> Usb"
                                  : "auto-switch DISABLED -> Snapclient");
  } else {
    if (s_hooks.set_airplay_enabled) {
      s_hooks.set_airplay_enabled(s_mix_airplay.load(std::memory_order_acquire));
    }
    if (s_hooks.set_dlna_enabled) {
      s_hooks.set_dlna_enabled(s_mix_dlna.load(std::memory_order_acquire));
    }
    if (s_hooks.set_spotify_enabled) {
      s_hooks.set_spotify_enabled(s_mix_spotify.load(std::memory_order_acquire));
    }
    log_heap("auto-switch ENABLED");
  }

  notify_arb_state_changed();
}

void AudioArbitrator::applyMixer(bool airplay, bool dlna, bool spotify, bool snapclient) {
  s_mix_airplay.store(airplay, std::memory_order_release);
  s_mix_dlna.store(dlna, std::memory_order_release);
  s_mix_spotify.store(spotify, std::memory_order_release);
  s_mix_snap.store(snapclient, std::memory_order_release);

  if (!s_active.load(std::memory_order_acquire) || !s_mutex) return;

  const bool en = s_enabled.load(std::memory_order_acquire);
  const bool eff_ap = en && airplay;
  const bool eff_dlna = en && dlna;
  const bool eff_spot = en && spotify;
  const ArbOwner def = s_default_owner.load(std::memory_order_acquire);
  const bool eff_snap = (def == ArbOwner::Snapclient) || (en && snapclient);

  bool preempted = false;
  ArbOwner victim = def;
  xSemaphoreTake(s_mutex, portMAX_DELAY);
  const ArbState st = s_state.load(std::memory_order_relaxed);
  const bool block_ap = (!eff_ap && (st == ArbState::AirPlay || (st == ArbState::GraceWait && s_last_non_default == ArbOwner::AirPlay)));
  const bool block_dlna = (!eff_dlna && (st == ArbState::DLNA || (st == ArbState::GraceWait && s_last_non_default == ArbOwner::DLNA)));
  const bool block_spot = (!eff_spot && (st == ArbState::Spotify || (st == ArbState::GraceWait && s_last_non_default == ArbOwner::Spotify)));
  const bool block_snap = (def == ArbOwner::Usb && !eff_snap && st == ArbState::Snapclient);
  if (block_ap || block_dlna || block_spot || block_snap) {
    victim = (st == ArbState::GraceWait) ? s_last_non_default : s_owner.load(std::memory_order_relaxed);
    s_grace_epoch++;
    s_mute_grace = false;
    if (s_grace_timer) (void)esp_timer_stop(s_grace_timer);
    s_owner.store(def, std::memory_order_release);
    s_state.store(stateForOwner(def), std::memory_order_release);
    preempted = true;
  }
  xSemaphoreGive(s_mutex);

  if (s_hooks.set_airplay_enabled) s_hooks.set_airplay_enabled(eff_ap);
  if (s_hooks.set_dlna_enabled) s_hooks.set_dlna_enabled(eff_dlna);
  if (s_hooks.set_spotify_enabled) s_hooks.set_spotify_enabled(eff_spot);

  if (preempted) {
    if (victim == ArbOwner::Snapclient && s_hooks.stop_snapclient) {
      s_hooks.stop_snapclient();
    } else {
      stopSessionForOwner(victim);
    }
    if (s_hooks.restore_local_volume) s_hooks.restore_local_volume();
    if (def == ArbOwner::Snapclient && s_hooks.on_snapclient_resumed) {
      s_hooks.on_snapclient_resumed();
    }
    if (s_engine) {
      applyPrefillForOwner(def);
      if (!voiceFeedbackActive()) s_engine->flush();
    }
  }
  ESP_LOGI(TAG, "mixer updated: ap=%d dlna=%d spot=%d snap=%d (arb_en=%d state=%s)",
           (int)eff_ap, (int)eff_dlna, (int)eff_spot, (int)eff_snap, (int)en, stateName());
  notify_arb_state_changed();
}

bool AudioArbitrator::isEnabled() const {
  return s_enabled.load(std::memory_order_acquire);
}

bool AudioArbitrator::requestOwnership(ArbOwner requester, bool flush_if_same) {
  if (!s_active.load(std::memory_order_acquire) || !s_mutex) return true;
  const ArbOwner def = s_default_owner.load(std::memory_order_acquire);
  if (!isProtocolAllowed(requester, def)) {
    ESP_LOGW(TAG, "takeover rejected (disabled in auto-switch/mixer, requester=%u)", (unsigned)requester);
    return false;
  }

  xSemaphoreTake(s_mutex, portMAX_DELAY);
  if (!isProtocolAllowed(requester, def)) {
    xSemaphoreGive(s_mutex);
    return false;
  }

  const ArbState prev_state = s_state.load(std::memory_order_relaxed);
  const ArbState req_state = stateForOwner(requester);
  if (prev_state == req_state) {
    s_grace_epoch++;
    s_mute_grace = false;
    if (s_grace_timer) (void)esp_timer_stop(s_grace_timer);
    xSemaphoreGive(s_mutex);
    // Same-owner re-request used to skip flush, so DLNA Play while already
    // owner left stale PCM in the ring. AirPlay SETUP→STREAM must not flush.
    const bool do_flush = flush_if_same || requester == ArbOwner::DLNA;
    if (do_flush && s_engine && !voiceFeedbackActive()) {
      s_engine->flush();
    }
    return true;
  }

  // Direct casts (AirPlay/DLNA/Spotify) have priority over Snapclient when USB is default.
  if (def == ArbOwner::Usb && requester == ArbOwner::Snapclient && isDirectCast(prev_state)) {
    xSemaphoreGive(s_mutex);
    return false;
  }

  s_grace_epoch++;
  s_mute_grace = false;
  if (s_grace_timer) (void)esp_timer_stop(s_grace_timer);

  const bool leaving_snap = (prev_state == ArbState::Snapclient);
  const bool stop_snap = leaving_snap && (def == ArbOwner::Snapclient) && (requester != ArbOwner::Snapclient);
  const bool stop_airplay =
      (requester != ArbOwner::AirPlay &&
       (prev_state == ArbState::AirPlay ||
        (prev_state == ArbState::GraceWait && s_last_non_default == ArbOwner::AirPlay)));
  const bool stop_dlna =
      (requester != ArbOwner::DLNA &&
       (prev_state == ArbState::DLNA ||
        (prev_state == ArbState::GraceWait && s_last_non_default == ArbOwner::DLNA)));
  const bool stop_spotify =
      (requester != ArbOwner::Spotify &&
       (prev_state == ArbState::Spotify ||
        (prev_state == ArbState::GraceWait && s_last_non_default == ArbOwner::Spotify)));

  s_owner.store(requester, std::memory_order_release);
  s_state.store(req_state, std::memory_order_release);
  if (requester != def) {
    s_last_non_default = requester;
  }
  xSemaphoreGive(s_mutex);

  if (stop_snap && s_hooks.stop_snapclient) s_hooks.stop_snapclient();
  if (stop_airplay && s_hooks.stop_airplay_session) s_hooks.stop_airplay_session();
  if (stop_dlna && s_hooks.stop_dlna_playback) s_hooks.stop_dlna_playback();
  if (stop_spotify && s_hooks.stop_spotify_session) s_hooks.stop_spotify_session();
  if (leaving_snap && requester != ArbOwner::Snapclient && s_hooks.restore_local_volume) {
    s_hooks.restore_local_volume();
  }
  if (requester == ArbOwner::Snapclient && prev_state != ArbState::Snapclient &&
      s_hooks.on_snapclient_resumed) {
    s_hooks.on_snapclient_resumed();
  }

  if (s_engine) {
    applyPrefillForOwner(requester);
    if (!voiceFeedbackActive()) s_engine->flush();
  }

  log_heap(requester == ArbOwner::AirPlay   ? "takeover -> AirPlay"
           : requester == ArbOwner::DLNA    ? "takeover -> DLNA"
           : requester == ArbOwner::Spotify ? "takeover -> Spotify"
           : requester == ArbOwner::Usb     ? "takeover -> Usb"
                                            : "takeover -> Snapclient");
  notify_arb_state_changed();
  return true;
}

void AudioArbitrator::releaseOwnership(ArbOwner releaser) {
  if (!s_active.load(std::memory_order_acquire) || !s_mutex) return;
  const ArbOwner def = s_default_owner.load(std::memory_order_acquire);
  if (releaser == def) return;

  xSemaphoreTake(s_mutex, portMAX_DELAY);
  const ArbState st = s_state.load(std::memory_order_relaxed);
  const bool owns = (st == stateForOwner(releaser)) ||
                    (st == ArbState::GraceWait && s_last_non_default == releaser);
  if (!owns) {
    xSemaphoreGive(s_mutex);
    return;
  }

  s_grace_epoch++;
  s_mute_grace = false;
  if (s_grace_timer) (void)esp_timer_stop(s_grace_timer);
  s_owner.store(def, std::memory_order_release);
  s_state.store(stateForOwner(def), std::memory_order_release);
  xSemaphoreGive(s_mutex);

  stopSessionForOwner(releaser);

  if (s_hooks.restore_local_volume) {
    s_hooks.restore_local_volume();
  }
  if (def == ArbOwner::Snapclient && s_hooks.on_snapclient_resumed) {
    s_hooks.on_snapclient_resumed();
  }
  if (s_engine) {
    applyPrefillForOwner(def);
    if (!voiceFeedbackActive()) s_engine->flush();
  }
  char msg[64];
  snprintf(msg, sizeof(msg), "%s stopped -> %s", ownerDisplayName(releaser), ownerDisplayName(def));
  log_heap(msg);
  notify_arb_state_changed();
}

void AudioArbitrator::onProtocolMuteChanged(ArbOwner owner, bool muted) {
  if (!s_active.load(std::memory_order_acquire) || !s_mutex) return;
  const ArbOwner def = s_default_owner.load(std::memory_order_acquire);
  if (owner == def) return;

  xSemaphoreTake(s_mutex, portMAX_DELAY);
  const ArbState st = s_state.load(std::memory_order_relaxed);
  if (muted) {
    if (st != stateForOwner(owner)) {
      xSemaphoreGive(s_mutex);
      return;
    }
    s_last_non_default = owner;
    s_mute_grace = true;
    s_state.store(ArbState::GraceWait, std::memory_order_release);
    s_grace_epoch++;
    const uint32_t grace_ms = currentGraceMs();
    if (s_grace_timer) {
      (void)esp_timer_stop(s_grace_timer);
      esp_timer_start_once(s_grace_timer, (uint64_t)grace_ms * 1000ULL);
    }
    xSemaphoreGive(s_mutex);

    if (s_engine && !voiceFeedbackActive()) s_engine->flush();
    char gs[16];
    formatGraceSec(gs, sizeof(gs), grace_ms);
    char msg[64];
    snprintf(msg, sizeof(msg), "%s muted -> MuteWait (%s)", ownerDisplayName(owner), gs);
    log_heap(msg);
    notify_arb_state_changed();
    return;
  }

  if (st == ArbState::GraceWait && s_last_non_default == owner && s_mute_grace) {
    s_mute_grace = false;
    s_grace_epoch++;
    if (s_grace_timer) (void)esp_timer_stop(s_grace_timer);
    s_owner.store(owner, std::memory_order_release);
    s_state.store(stateForOwner(owner), std::memory_order_release);
    xSemaphoreGive(s_mutex);

    if (s_hooks.restore_local_volume) {
      s_hooks.restore_local_volume();
    }

    char msg[64];
    snprintf(msg, sizeof(msg), "%s unmuted -> active", ownerDisplayName(owner));
    log_heap(msg);
    notify_arb_state_changed();
    return;
  }
  xSemaphoreGive(s_mutex);
}

bool AudioArbitrator::isInMuteGrace(ArbOwner owner) const {
  if (!s_active.load(std::memory_order_acquire) || !s_mutex) return false;
  xSemaphoreTake(s_mutex, portMAX_DELAY);
  const bool hit = (s_state.load(std::memory_order_relaxed) == ArbState::GraceWait &&
                    s_last_non_default == owner &&
                    s_mute_grace);
  xSemaphoreGive(s_mutex);
  return hit;
}

bool AudioArbitrator::canFeed(ArbOwner caller) const {
  // Advisory snapshot only. Ownership can change before the caller feeds PCM
  // (TOCTOU). USB pairs this with feedEpoch()/feedPCMIfEpoch(); other
  // producers should re-check or use the epoch helper.
  if (!s_active.load(std::memory_order_acquire)) return true;
  return s_state.load(std::memory_order_acquire) == stateForOwner(caller);
}

bool AudioArbitrator::isSnapclientPaused() const {
  if (!s_active.load(std::memory_order_acquire)) return false;
  if (s_default_owner.load(std::memory_order_acquire) == ArbOwner::Usb) {
    return !(s_enabled.load(std::memory_order_acquire) &&
             s_mix_snap.load(std::memory_order_acquire));
  }
  return s_state.load(std::memory_order_acquire) != ArbState::Snapclient;
}

ArbOwner AudioArbitrator::defaultOwner() const {
  return s_default_owner.load(std::memory_order_acquire);
}

ArbOwner AudioArbitrator::currentOwner() const {
  return s_owner.load(std::memory_order_acquire);
}

ArbState AudioArbitrator::currentState() const {
  return s_state.load(std::memory_order_acquire);
}

const char* AudioArbitrator::stateName() const {
  switch (s_state.load(std::memory_order_acquire)) {
    case ArbState::Snapclient: return "snapclient";
    case ArbState::AirPlay:    return "airplay";
    case ArbState::DLNA:       return "dlna";
    case ArbState::Spotify:    return "spotify";
    case ArbState::GraceWait:  return "grace";
    case ArbState::Usb:        return "usb";
  }
  return "snapclient";
}

AudioArbitrator& arbitrator() {
  static AudioArbitrator s_inst;
  return s_inst;
}

}  // namespace geelen_idf

#endif
