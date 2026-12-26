// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Geelen Audio contributors
//
// Unified in-place Audio Arbitrator (Network mode & USB + Auto-Switch mode).
//
// Coordinates AudioEngine ownership among a default fallback owner (Snapclient
// in Network mode, or Usb soundcard in USB + Auto-Switch mode) and active
// network sources (AirPlay 1, DLNA, Spotify Connect, or non-silent Snapclient)
// without rebooting, including a default 4-second grace timer after direct
// casts stop (configurable via arb_grace_ms).

#pragma once

#include <cstdint>
#include "sdkconfig.h"

namespace geelen {
class AudioEngine;
}

namespace geelen_idf {

class ConfigManager;

enum class ArbOwner : uint8_t {
  Snapclient = 0,
  AirPlay = 1,
  DLNA = 2,
  Spotify = 3,
  Usb = 4,
};

enum class ArbState : uint8_t {
  Snapclient = 0,
  AirPlay = 1,
  DLNA = 2,
  Spotify = 3,
  GraceWait = 4,
  Usb = 5,
};

struct ArbHooks {
  void (*stop_snapclient)() = nullptr;
  void (*on_snapclient_resumed)() = nullptr;
  void (*stop_airplay_session)() = nullptr;
  void (*set_airplay_enabled)(bool en) = nullptr;
  void (*stop_dlna_playback)() = nullptr;
  void (*set_dlna_enabled)(bool en) = nullptr;
  void (*stop_spotify_session)() = nullptr;
  void (*set_spotify_enabled)(bool en) = nullptr;
  void (*restore_local_volume)() = nullptr;
};

#if CONFIG_IDF_TARGET_ESP32S3 || CONFIG_IDF_TARGET_ESP32

class AudioArbitrator {
 public:
  void init(geelen::AudioEngine* engine, ConfigManager* cfg, const ArbHooks& hooks,
            ArbOwner default_owner = ArbOwner::Snapclient);
  bool isActive() const;

  void setEnabled(bool en);
  bool isEnabled() const;
  void applyMixer(bool airplay, bool dlna, bool spotify, bool snapclient);

  /** Take engine ownership. When `requester` already owns the engine, the
   *  ring is left intact unless `flush_if_same` is true. DLNA Play re-requests
   *  while already owner, so a same-owner DLNA request always flushes. */
  bool requestOwnership(ArbOwner requester, bool flush_if_same = false);
  void releaseOwnership(ArbOwner releaser);
  void onProtocolMuteChanged(ArbOwner owner, bool muted);
  bool isInMuteGrace(ArbOwner owner) const;

  /** Snapshot of whether `caller` currently owns the engine.
   *  This is racy versus a later `feedPCM()`: ownership can change between
   *  the check and the write. USB closes that window with `feedEpoch()` +
   *  `feedPCMIfEpoch()`. Other producers should treat a true result as
   *  advisory and re-check, or feed through the epoch helper. */
  bool canFeed(ArbOwner caller) const;
  bool isSnapclientPaused() const;

  ArbOwner defaultOwner() const;
  ArbOwner currentOwner() const;
  ArbState currentState() const;
  const char* stateName() const;
};

AudioArbitrator& arbitrator();

#else

class AudioArbitrator {
 public:
  void init(geelen::AudioEngine*, ConfigManager*, const ArbHooks&,
            ArbOwner = ArbOwner::Snapclient) {}
  bool isActive() const { return false; }
  void setEnabled(bool) {}
  bool isEnabled() const { return false; }
  void applyMixer(bool, bool, bool, bool) {}
  bool requestOwnership(ArbOwner r, bool = false) { return r == ArbOwner::Snapclient; }
  void releaseOwnership(ArbOwner) {}
  void onProtocolMuteChanged(ArbOwner, bool) {}
  bool isInMuteGrace(ArbOwner) const { return false; }
  bool canFeed(ArbOwner) const { return true; }
  bool isSnapclientPaused() const { return false; }
  ArbOwner defaultOwner() const { return ArbOwner::Snapclient; }
  ArbOwner currentOwner() const { return ArbOwner::Snapclient; }
  ArbState currentState() const { return ArbState::Snapclient; }
  const char* stateName() const { return "snapclient"; }
};

inline AudioArbitrator& arbitrator() {
  static AudioArbitrator s_stub;
  return s_stub;
}

#endif

}  // namespace geelen_idf
