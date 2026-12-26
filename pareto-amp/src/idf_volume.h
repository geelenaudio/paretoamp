// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Geelen Audio contributors
//
// Central Master & Per-Protocol Volume Coordinator.
//
// Two encoder-target modes controlled by ConfigManager::getVolumeMode():
//   - Software (default): Master volume ceiling and per-protocol soft volumes
//     stay independent (`AudioEngine` always applies Master * ActiveProtocol).
//     Normal encoder steers ActiveProtocol (synced bidirectionally with the
//     active app/host), while holding >= 0.7 s temporarily switches to Master.
//   - Hardware: Master and per-protocol soft volumes stay independent.
//     Normal encoder steers Master L/R ceiling, while holding >= 0.7 s
//     temporarily switches to ActiveProtocol soft volume.

#pragma once

#include <cstdint>
#include <cstring>

namespace geelen {
class AudioEngine;
}

namespace geelen_idf {

class ConfigManager;

enum class VolProto : uint8_t {
  Snapclient = 0,
  AirPlay = 1,
  Spotify = 2,
  DLNA = 3,
  Usb = 4,
  kCount = 5,  // stored per-protocol slots; Bluetooth/TestTone sit after this
  Bluetooth = 5,
  TestTone = 6,
};

// Inline so native Unity can pin the REST / encoder names (including the
// "bt" alias) without linking idf_volume.cpp and the IDF runtime.
inline const char* volProtoName(VolProto p) {
  switch (p) {
    case VolProto::Snapclient: return "snapclient";
    case VolProto::AirPlay:    return "airplay";
    case VolProto::Spotify:    return "spotify";
    case VolProto::DLNA:       return "dlna";
    case VolProto::Usb:        return "usb";
    case VolProto::Bluetooth:  return "bluetooth";
    case VolProto::TestTone:   return "test_tone";
    default:                   return "snapclient";
  }
}

inline bool volProtoFromName(const char* name, VolProto* out) {
  if (!name || !out) return false;
  if (std::strcmp(name, "snapclient") == 0) { *out = VolProto::Snapclient; return true; }
  if (std::strcmp(name, "airplay") == 0)    { *out = VolProto::AirPlay; return true; }
  if (std::strcmp(name, "spotify") == 0)    { *out = VolProto::Spotify; return true; }
  if (std::strcmp(name, "dlna") == 0)       { *out = VolProto::DLNA; return true; }
  if (std::strcmp(name, "usb") == 0)        { *out = VolProto::Usb; return true; }
  if (std::strcmp(name, "bluetooth") == 0 || std::strcmp(name, "bt") == 0) {
    *out = VolProto::Bluetooth;
    return true;
  }
  if (std::strcmp(name, "test_tone") == 0)  { *out = VolProto::TestTone; return true; }
  return false;
}

void volumeInit(geelen::AudioEngine* engine, ConfigManager* cfg);

VolProto volumeActiveProto();

uint8_t volumeGetProtoPct(VolProto p);
bool volumeGetProtoMuted(VolProto p);
int8_t volumeGetProtoInit(VolProto p);
bool volumeGetProtoZeroIsMute(VolProto p);
bool volumeIsZeroAutoMuted(VolProto p);
uint8_t volumeGetProtoPreZeroPct(VolProto p);

/** Resolved starting volume for a protocol at session connect/query (respects init_vol_* or inherits Master). */
uint8_t volumeResolveInitialPct(VolProto p);

/** Push Master L/R/muted + optional Software sync out to AudioEngine, DAC, LEDs, and active remote. */
void volumeOnMasterChanged();

/** Live unpersisted encoder preview of Master L/R (preserves balance & active protocol gain). */
void volumeOnEncoderMasterLive(uint8_t pct, bool muted);

/** Persist ganged Master encoder setpoint while preserving any Master L/R balance offset. */
void volumeCommitMasterGanged(uint8_t pct, bool muted);

/** Live unpersisted encoder preview of a protocol's soft volume (leaves Master unchanged). */
void volumeOnEncoderProtoLive(VolProto p, uint8_t pct, bool muted);

/** Persist protocol soft volume from encoder & push to remote app/host (leaves Master unchanged). */
void volumeCommitProto(VolProto p, uint8_t pct, bool muted, bool push_remote = true);

/** Apply initial volume & engine state when a protocol session starts / takes ownership. */
void volumeOnProtocolSessionStart(VolProto p, bool force_apply_init = true);

/** Re-apply active owner gain when Arbitrator restores default owner (Usb / Snapclient). */
void volumeOnOwnerRestored();

/** Handle a remote volume/mute event from a protocol client/host (e.g. Spotify, AirPlay, USB, DLNA, Snapserver). */
void volumeOnProtocolRemote(VolProto p, uint8_t pct, bool muted, bool is_active_owner);

/** Update a protocol's soft volume from the Web UI slider and sync active engine / remote app. */
void volumeSetProtocolFromUi(VolProto p, uint8_t pct, bool muted);

/** Re-evaluate engine gain & sync when volume_mode or init_vol_* settings change. */
void volumeOnSettingsChanged();

/** Effective mute state across Master + active protocol soft mute. */
bool volumeIsLiveMuted();

/** Temporary opposite-mode override while encoder button is held >= 0.7 s. */
void volumeSetHoldAltActive(bool active);
bool volumeIsHoldAltActive();

}  // namespace geelen_idf
