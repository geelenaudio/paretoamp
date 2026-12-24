// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Geelen Audio contributors
//
// Rotary encoder (volume / mute / pair) on boards with HAL_HAS_ENCODER.
// No-op on Amped: GPIO 13 is amp-enable there.

#pragma once

#ifdef ESP_PLATFORM

#include "idf_config_manager.h"

namespace geelen_idf {

class ConfigManager;

void encoderBegin(ConfigManager* cfg);
/** Execute a transport/media action (Pause/Play, Next, Prev) on the active
 *  supported source (Spotify Connect or USB HID). Shared by multi-tap encoder
 *  and future physical buttons. */
bool encoderRunMediaAction(MediaAction action);

}  // namespace geelen_idf

#endif
