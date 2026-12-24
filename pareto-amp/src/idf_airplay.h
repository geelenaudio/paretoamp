// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Geelen Audio contributors
//
// AirPlay receiver bridge into AudioEngine.
//
// ESP32-S3 builds run AirPlay 2 (`components_s3/airplay2`, port 7000).
// Regular ESP32 / WROVER builds run AirPlay 1 / RAOP (`components/raop`,
// port 5000). Boards without `HAL_HAS_AIRPLAY` collapse to no-op stubs.

#pragma once

#include <cstdint>
#include "sdkconfig.h"

#if CONFIG_IDF_TARGET_ESP32S3 || CONFIG_IDF_TARGET_ESP32
#define HAL_HAS_AIRPLAY 1
#else
#define HAL_HAS_AIRPLAY 0
#endif

namespace geelen {
class AudioEngine;
}

namespace geelen_idf {

class ConfigManager;

#if HAL_HAS_AIRPLAY
bool airplayStart(geelen::AudioEngine* engine, ConfigManager* cfg);
void airplayStop();
bool airplayIsRunning();
void airplaySetEnabled(bool enabled);
void airplayStopSession();
void airplaySetRemoteVolumePct(uint8_t pct, bool muted = false);
#else
inline bool airplayStart(geelen::AudioEngine*, ConfigManager*) { return false; }
inline void airplayStop() {}
inline bool airplayIsRunning() { return false; }
inline void airplaySetEnabled(bool) {}
inline void airplayStopSession() {}
inline void airplaySetRemoteVolumePct(uint8_t, bool = false) {}
#endif

}  // namespace geelen_idf
