// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Geelen Audio contributors
//
// Central Master & Per-Protocol Volume Coordinator.
//
// Two modes controlled by ConfigManager::getVolumeMode():
//   - Software (default): Master volume and active protocol soft volume merge
//     and steer each other. Turning Master/encoder adjusts the active protocol
//     and vice versa, applying Master L/R gain once in AudioEngine.
//   - Hardware: Master L/R + Mute act as the independent master output ceiling
//     (adjustable only via Web UI Master/Split or the hardware rotary encoder).
//     Each protocol maintains its own independent soft volume (0..100 + mute),
//     and effective output gain is Master * ActiveProtocol.

#pragma once

#include <cstdint>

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
  kCount = 5,
};

const char* volProtoName(VolProto p);
bool volProtoFromName(const char* name, VolProto* out);

void volumeInit(geelen::AudioEngine* engine, ConfigManager* cfg);

VolProto volumeActiveProto();

uint8_t volumeGetProtoPct(VolProto p);
bool volumeGetProtoMuted(VolProto p);
int8_t volumeGetProtoInit(VolProto p);

/** Resolved starting volume for a protocol at session connect/query (respects init_vol_* or inherits Master). */
uint8_t volumeResolveInitialPct(VolProto p);

/** Push Master L/R/muted + optional Software sync out to AudioEngine, DAC, LEDs, and active remote. */
void volumeOnMasterChanged();

/** Live unpersisted encoder rotation preview (preserves L/R balance & Hardware-mode protocol gain). */
void volumeOnEncoderLive(uint8_t pct, bool muted);

/** Persist ganged encoder setpoint while preserving any Master L/R balance offset. */
void volumeCommitMasterGanged(uint8_t pct, bool muted);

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

/** Effective mute state across Master + (in Hardware mode) active protocol soft mute. */
bool volumeIsLiveMuted();

/** Temporary Hardware Master override while encoder button is held >= 1 s. */
void volumeSetHoldMasterActive(bool active);
bool volumeIsHoldMasterActive();
void volumeOnHoldMasterLive(uint8_t pct, bool muted);
void volumeCommitHoldMaster(uint8_t pct, bool muted);

}  // namespace geelen_idf
