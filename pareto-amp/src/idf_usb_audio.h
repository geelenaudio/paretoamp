// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Geelen Audio contributors
//
// USB Audio Class playback gadget (host → device → AudioEngine).
//
// S3 only (`HAL_HAS_USB_AUDIO`). Classic ESP32 WROVER USB is a UART
// bridge and cannot enumerate as UAC — this header is a no-op there.
// TinyUSB takes the USB DWC PHY, so USB mode is selected at boot
// (reboot on mode change) and USB-Serial-JTAG is released first.
//
// PCM from the UAC speaker callback is copied into a PSRAM StreamBuffer;
// `usb_pump` (Core 1, prio 16) resamples to 44.1 kHz s16 stereo and
// `feedPCM`s, gated on voice prompts. The I2S clock stays 44.1 kHz master.

#pragma once

#include <cstdint>

#include "hal/hal_board.h"

namespace geelen {
class AudioEngine;
}

namespace geelen_idf {

class ConfigManager;

#if HAL_HAS_USB_AUDIO
bool usbAudioBegin(geelen::AudioEngine* engine, ConfigManager* cfg, const char* device_name);
// Tear down TinyUSB/OTG and restore USB-Serial-JTAG. Safe if never started.
void usbAudioEnd();
// Recompute UAC product/serial strings from ConfigManager while the gadget is up.
void usbAudioRefreshIdentity();
bool usbAudioMounted();
bool usbAudioStreaming();
bool usbAudioIsActive();
bool usbAudioNextTrack();
bool usbAudioPrevTrack();
bool usbAudioPlayPause();
bool usbAudioStop();
uint32_t usbAudioHostRateHz();
void usbAudioSetHostVolumePct(uint8_t pct, bool muted);
void usbAudioStepHidVolume(int clicks);
void usbAudioToggleHidMute();
bool usbAudioIsHostMuted();
void usbAudioSetKnobLogsEnabled(bool enabled);
#else
inline bool usbAudioBegin(geelen::AudioEngine*, ConfigManager*, const char*) { return false; }
inline void usbAudioEnd() {}
inline void usbAudioRefreshIdentity() {}
inline bool usbAudioMounted() { return false; }
inline bool usbAudioStreaming() { return false; }
inline bool usbAudioIsActive() { return false; }
inline bool usbAudioNextTrack() { return false; }
inline bool usbAudioPrevTrack() { return false; }
inline bool usbAudioPlayPause() { return false; }
inline bool usbAudioStop() { return false; }
inline uint32_t usbAudioHostRateHz() { return 0; }
inline void usbAudioSetHostVolumePct(uint8_t, bool) {}
inline void usbAudioStepHidVolume(int) {}
inline void usbAudioToggleHidMute() {}
inline bool usbAudioIsHostMuted() { return false; }
inline void usbAudioSetKnobLogsEnabled(bool) {}
#endif

}  // namespace geelen_idf
