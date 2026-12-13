// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Geelen Audio contributors
//
// Core-0 WS2812 status animator. Slow 0..cap sine: boot red → one green
// breath on STA → BT unpaired blue pulse → user colour/brightness from NVS.

#pragma once

#include <cstdint>

#ifdef ESP_PLATFORM

#include "idf_config_manager.h"

namespace geelen_idf {

void ledBegin(ConfigManager* cfg);
const char* ledPhaseName();
void ledTakeoverUser();
void ledNotifyStateChanged();
/** White volume bar for ~2 s, then the current phase (user colour / pairing). */
void ledShowVolume(uint8_t pct, bool muted);

LedProtoSlot ledActiveProtoSlot(const ConfigManager* cfg);
LedRgb ledResolveActiveColor(const ConfigManager* cfg);
const char* ledProtoSlotName(LedProtoSlot slot);
bool ledProtoSlotFromName(const char* name, LedProtoSlot* out);
const char* ledColorModeName(LedColorMode mode);
bool ledColorModeFromName(const char* name, LedColorMode* out);
const char* ledPatternName(LedPattern pat);
bool ledPatternFromName(const char* name, LedPattern* out);

}  // namespace geelen_idf

#endif
