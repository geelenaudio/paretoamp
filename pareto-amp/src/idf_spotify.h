// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Geelen Audio contributors
//
// Native Spotify Connect (cspot) receiver bridge (cspot -> AudioEngine).

#pragma once

#include <cstdint>
#include "esp_http_server.h"
#include "sdkconfig.h"

#if CONFIG_IDF_TARGET_ESP32S3 || CONFIG_IDF_TARGET_ESP32
#define HAL_HAS_SPOTIFY 1
#else
#define HAL_HAS_SPOTIFY 0
#endif

namespace geelen {
class AudioEngine;
}

namespace geelen_idf {

class ConfigManager;

#if HAL_HAS_SPOTIFY
bool spotifyStart(geelen::AudioEngine* engine, ConfigManager* cfg);
void spotifyStop();
bool spotifyIsRunning();
bool spotifyIsActive();
bool spotifyNextTrack();
bool spotifyPrevTrack();
bool spotifyPlayPause();
bool spotifyStopPlayback();
void spotifySetEnabled(bool enabled);
void spotifyStopSession();
void spotifySetRemoteVolumePct(uint8_t pct);
void spotifyOnIdleSettingChanged();
void spotifyApplyIdentity();
bool spotifyRegisterHttpHandlers(httpd_handle_t server);
#else
inline bool spotifyStart(geelen::AudioEngine*, ConfigManager*) { return false; }
inline void spotifyStop() {}
inline bool spotifyIsRunning() { return false; }
inline bool spotifyIsActive() { return false; }
inline bool spotifyNextTrack() { return false; }
inline bool spotifyPrevTrack() { return false; }
inline bool spotifyPlayPause() { return false; }
inline bool spotifyStopPlayback() { return false; }
inline void spotifySetEnabled(bool) {}
inline void spotifyStopSession() {}
inline void spotifySetRemoteVolumePct(uint8_t) {}
inline void spotifyOnIdleSettingChanged() {}
inline void spotifyApplyIdentity() {}
inline bool spotifyRegisterHttpHandlers(httpd_handle_t) { return true; }
#endif

}  // namespace geelen_idf
