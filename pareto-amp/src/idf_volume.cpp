// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Geelen Audio contributors

#include "idf_volume.h"

#include "audio_engine.h"
#include "hal/dac.h"
#include "idf_a2dp_sink.h"
#include "idf_airplay.h"
#include "idf_audio_arbitrator.h"
#include "idf_config_manager.h"
#include "idf_led.h"
#include "idf_snapclient.h"
#include "idf_spotify.h"
#include "idf_state_stream.h"
#include "idf_usb_audio.h"

#include "esp_log.h"

#include <atomic>
#include <cmath>
#include <cstring>

namespace geelen_idf {

namespace {

constexpr const char* TAG = "vol";
constexpr size_t kNumProtos = static_cast<size_t>(VolProto::kCount);

geelen::AudioEngine* s_engine = nullptr;
ConfigManager* s_cfg = nullptr;

std::atomic<uint8_t> s_proto_vol[kNumProtos];
std::atomic<bool> s_proto_muted[kNumProtos];
std::atomic<bool> s_live_muted{false};
std::atomic<bool> s_hold_master{false};
std::atomic<bool> s_initialized{false};

VolProto protoFromOwner(ArbOwner o) {
  switch (o) {
    case ArbOwner::Snapclient: return VolProto::Snapclient;
    case ArbOwner::AirPlay:    return VolProto::AirPlay;
    case ArbOwner::DLNA:       return VolProto::DLNA;
    case ArbOwner::Spotify:    return VolProto::Spotify;
    case ArbOwner::Usb:        return VolProto::Usb;
  }
  return VolProto::Snapclient;
}

void computeScaledMasterLR(uint8_t target_pct, uint8_t* out_l, uint8_t* out_r) {
  if (target_pct > VOLUME_MAX) target_pct = VOLUME_MAX;
  if (!s_cfg) {
    *out_l = target_pct;
    *out_r = target_pct;
    return;
  }
  const uint8_t cur_l = s_cfg->getVolumeL();
  const uint8_t cur_r = s_cfg->getVolumeR();
  const uint8_t cur_max = (cur_l > cur_r) ? cur_l : cur_r;
  if (cur_max == 0 || cur_l == cur_r) {
    *out_l = target_pct;
    *out_r = target_pct;
    return;
  }
  *out_l = static_cast<uint8_t>(lroundf((float)target_pct * (float)cur_l / (float)cur_max));
  *out_r = static_cast<uint8_t>(lroundf((float)target_pct * (float)cur_r / (float)cur_max));
}

void pushToRemote(VolProto p, uint8_t pct, bool muted) {
  const uint8_t eff = muted ? 0 : pct;
  if (p == VolProto::Snapclient) {
    snapclientSetRemoteVolumePct(pct, muted);
  } else if (p == VolProto::Spotify) {
    spotifySetRemoteVolumePct(eff);
  } else if (p == VolProto::AirPlay) {
    airplaySetRemoteVolumePct(eff);
  } else if (p == VolProto::Usb) {
    usbAudioSetHostVolumePct(pct, muted);
  }
}

void applyEngineAndDac(uint8_t master_l, uint8_t master_r, bool master_muted, VolProto active) {
  if (!s_engine || !s_cfg) return;
  const size_t idx = static_cast<size_t>(active);
  const uint8_t proto_pct = s_proto_vol[idx].load(std::memory_order_acquire);
  const bool proto_muted = s_proto_muted[idx].load(std::memory_order_acquire);
  const bool hw_mode = (s_cfg->getVolumeMode() == VolumeMode::Hardware);
  const uint8_t master_pct = (master_l > master_r) ? master_l : master_r;
  const bool eff_muted = master_muted || (hw_mode && proto_muted);
  s_live_muted.store(eff_muted, std::memory_order_release);
  ledNotifyStateChanged();

  if (geelen_hal::dacHasHwVolume()) {
    if (hw_mode) {
      // Master drives hardware DAC amp; protocol softvol drives PCM stage.
      geelen_hal::dacSetVolume(master_muted ? 0 : master_pct);
      s_engine->setVolumeLR(100, 100);
      s_engine->setMuted(false);
      s_engine->setSoftVolume(proto_pct, proto_muted);
    } else {
      geelen_hal::dacSetVolume(master_muted ? 0 : master_pct);
      s_engine->setVolumeLR(100, 100);
      s_engine->setMuted(master_muted);
      s_engine->setSoftVolume(100, false);
    }
    return;
  }

  geelen_hal::dacSetVolume(100);
  if (hw_mode) {
    s_engine->setVolumeLR(master_l, master_r);
    s_engine->setMuted(master_muted);
    s_engine->setSoftVolume(proto_pct, proto_muted);
  } else {
    s_engine->setVolumeLR(master_l, master_r);
    s_engine->setMuted(master_muted);
    s_engine->setSoftVolume(100, false);
  }
}

void applyFromCfgUnlocked() {
  if (!s_cfg) return;
  const VolProto active = volumeActiveProto();
  applyEngineAndDac(s_cfg->getVolumeL(), s_cfg->getVolumeR(), s_cfg->isMuted(), active);
}

void syncMasterFromPct(uint8_t pct, bool muted) {
  if (!s_cfg) return;
  uint8_t nl = pct, nr = pct;
  computeScaledMasterLR(pct, &nl, &nr);
  if (s_cfg->getVolumeL() != nl || s_cfg->getVolumeR() != nr) {
    s_cfg->setVolumeLR(nl, nr);
  }
  if (s_cfg->isMuted() != muted) {
    s_cfg->setMuted(muted);
  }
}

}  // namespace

const char* volProtoName(VolProto p) {
  switch (p) {
    case VolProto::Snapclient: return "snapclient";
    case VolProto::AirPlay:    return "airplay";
    case VolProto::Spotify:    return "spotify";
    case VolProto::DLNA:       return "dlna";
    case VolProto::Usb:        return "usb";
    default:                   return "snapclient";
  }
}

bool volProtoFromName(const char* name, VolProto* out) {
  if (!name || !out) return false;
  if (std::strcmp(name, "snapclient") == 0) { *out = VolProto::Snapclient; return true; }
  if (std::strcmp(name, "airplay") == 0)    { *out = VolProto::AirPlay; return true; }
  if (std::strcmp(name, "spotify") == 0)    { *out = VolProto::Spotify; return true; }
  if (std::strcmp(name, "dlna") == 0)       { *out = VolProto::DLNA; return true; }
  if (std::strcmp(name, "usb") == 0)        { *out = VolProto::Usb; return true; }
  return false;
}

void volumeInit(geelen::AudioEngine* engine, ConfigManager* cfg) {
  s_engine = engine;
  s_cfg = cfg;
  const uint8_t master = cfg ? cfg->getVolume() : VOLUME_DEFAULT;
  for (size_t i = 0; i < kNumProtos; ++i) {
    const VolProto p = static_cast<VolProto>(i);
    if (p == VolProto::Usb) {
      // TinyUSB UAC starts at 0 dB (100%) until host sends SET_CUR.
      s_proto_vol[i].store(100, std::memory_order_release);
    } else {
      const int8_t iv = volumeGetProtoInit(p);
      s_proto_vol[i].store(iv >= 0 ? (uint8_t)iv : master, std::memory_order_release);
    }
    s_proto_muted[i].store(false, std::memory_order_release);
  }
  s_initialized.store(true, std::memory_order_release);
  applyFromCfgUnlocked();
}

VolProto volumeActiveProto() {
  if (arbitrator().isActive()) {
    return protoFromOwner(arbitrator().currentOwner());
  }
  if (!s_cfg) return VolProto::Snapclient;
  switch (s_cfg->getAudioSource()) {
    case AudioSource::AirPlay:  return VolProto::AirPlay;
    case AudioSource::Dlna:     return VolProto::DLNA;
    case AudioSource::Spotify:  return VolProto::Spotify;
    case AudioSource::Usb:      return VolProto::Usb;
    case AudioSource::Network:
    default:                    return VolProto::Snapclient;
  }
}

uint8_t volumeGetProtoPct(VolProto p) {
  const size_t idx = static_cast<size_t>(p);
  if (idx >= kNumProtos) return 100;
  return s_proto_vol[idx].load(std::memory_order_acquire);
}

bool volumeGetProtoMuted(VolProto p) {
  const size_t idx = static_cast<size_t>(p);
  if (idx >= kNumProtos) return false;
  return s_proto_muted[idx].load(std::memory_order_acquire);
}

int8_t volumeGetProtoInit(VolProto p) {
  if (!s_cfg) return -1;
  switch (p) {
    case VolProto::Snapclient: return s_cfg->getInitVolSnap();
    case VolProto::AirPlay:    return s_cfg->getInitVolAirPlay();
    case VolProto::Spotify:    return s_cfg->getInitVolSpotify();
    case VolProto::DLNA:       return s_cfg->getInitVolDlna();
    case VolProto::Usb:
    default:                   return -1;
  }
}

uint8_t volumeResolveInitialPct(VolProto p) {
  const int8_t iv = volumeGetProtoInit(p);
  if (iv >= 0) return static_cast<uint8_t>(iv);
  if (p == VolProto::Usb) return s_proto_vol[static_cast<size_t>(VolProto::Usb)].load(std::memory_order_acquire);
  return s_cfg ? s_cfg->getVolume() : VOLUME_DEFAULT;
}

void volumeOnMasterChanged() {
  if (!s_cfg) return;
  const bool muted = s_cfg->isMuted();
  const int live = a2dpLiveVolumePct();
  const uint8_t m_l = s_cfg->getVolumeL();
  const uint8_t m_r = s_cfg->getVolumeR();
  const uint8_t pct = (live >= 0) ? static_cast<uint8_t>(live) : ((m_l > m_r) ? m_l : m_r);

  if (s_cfg->getVolumeMode() == VolumeMode::Software) {
    const VolProto active = volumeActiveProto();
    const size_t idx = static_cast<size_t>(active);
    s_proto_vol[idx].store(pct, std::memory_order_release);
    s_proto_muted[idx].store(muted, std::memory_order_release);
    pushToRemote(active, pct, muted);
  }

  applyFromCfgUnlocked();
  a2dpNotifyLocalVolume();
  ledShowVolume(pct, muted);
  stateStreamMarkDirty();

  ESP_LOGI(TAG, "master L=%u R=%u muted=%d mode=%s active=%s(%u%%)",
           (unsigned)m_l, (unsigned)m_r, (int)muted,
           s_cfg->getVolumeMode() == VolumeMode::Hardware ? "hw" : "sw",
           volProtoName(volumeActiveProto()), (unsigned)volumeGetProtoPct(volumeActiveProto()));
}

void volumeOnEncoderLive(uint8_t pct, bool muted) {
  if (!s_cfg) return;
  const VolProto active = volumeActiveProto();
  if (s_cfg->getVolumeMode() == VolumeMode::Software) {
    const size_t idx = static_cast<size_t>(active);
    s_proto_vol[idx].store(pct, std::memory_order_release);
    s_proto_muted[idx].store(muted, std::memory_order_release);
    if (active == VolProto::Usb || active == VolProto::Snapclient) {
      pushToRemote(active, pct, muted);
    }
  }
  uint8_t l = pct, r = pct;
  computeScaledMasterLR(pct, &l, &r);
  applyEngineAndDac(l, r, muted, active);
  ledShowVolume(pct, muted);
  a2dpNotifyLocalVolume();
}

void volumeCommitMasterGanged(uint8_t pct, bool muted) {
  if (!s_cfg) return;
  uint8_t nl = pct, nr = pct;
  computeScaledMasterLR(pct, &nl, &nr);
  s_cfg->setVolumeLR(nl, nr);
  s_cfg->setMuted(muted);
  volumeOnMasterChanged();
}

void volumeOnProtocolSessionStart(VolProto p, bool force_apply_init) {
  if (!s_cfg) return;
  const size_t idx = static_cast<size_t>(p);
  if (idx >= kNumProtos) return;

  const int8_t iv = volumeGetProtoInit(p);
  uint8_t start_pct = s_proto_vol[idx].load(std::memory_order_acquire);
  if (force_apply_init) {
    if (iv >= 0) {
      start_pct = static_cast<uint8_t>(iv);
    } else if (p != VolProto::Usb) {
      start_pct = s_cfg->getVolume();
    }
    s_proto_vol[idx].store(start_pct, std::memory_order_release);
    s_proto_muted[idx].store(false, std::memory_order_release);
  }

  if (s_cfg->getVolumeMode() == VolumeMode::Software && p == volumeActiveProto()) {
    if (iv >= 0) {
      syncMasterFromPct(start_pct, false);
    } else {
      const uint8_t m = s_cfg->getVolume();
      s_proto_vol[idx].store(m, std::memory_order_release);
      s_proto_muted[idx].store(s_cfg->isMuted(), std::memory_order_release);
    }
  }

  if (p == VolProto::Spotify) {
    pushToRemote(VolProto::Spotify, s_proto_vol[idx].load(std::memory_order_acquire),
                 s_proto_muted[idx].load(std::memory_order_acquire));
  }

  applyFromCfgUnlocked();
  stateStreamMarkDirty();
  ESP_LOGI(TAG, "session start %s -> %u%% (init=%d, master=%u%%, mode=%s)",
           volProtoName(p), (unsigned)volumeGetProtoPct(p), (int)iv,
           (unsigned)s_cfg->getVolume(),
           s_cfg->getVolumeMode() == VolumeMode::Hardware ? "hw" : "sw");
}

void volumeOnOwnerRestored() {
  if (!s_cfg) return;
  const VolProto active = volumeActiveProto();
  if (s_cfg->getVolumeMode() == VolumeMode::Software) {
    // In Software mode, returning to default owner merges active protocol back with Master
    // unless Snapclient/Usb keeps Master unchanged.
    const size_t idx = static_cast<size_t>(active);
    if (active == VolProto::Usb) {
      s_proto_vol[idx].store(s_cfg->getVolume(), std::memory_order_release);
      s_proto_muted[idx].store(s_cfg->isMuted(), std::memory_order_release);
      pushToRemote(VolProto::Usb, s_cfg->getVolume(), s_cfg->isMuted());
    } else if (active == VolProto::Snapclient) {
      // Snapclient either applies cached server volume or falls back to Master.
      const int8_t iv = volumeGetProtoInit(VolProto::Snapclient);
      if (iv >= 0) {
        syncMasterFromPct((uint8_t)iv, false);
        s_proto_vol[idx].store((uint8_t)iv, std::memory_order_release);
      }
    }
  }
  applyFromCfgUnlocked();
  stateStreamMarkDirty();
}

void volumeOnProtocolRemote(VolProto p, uint8_t pct, bool muted, bool is_active_owner) {
  if (pct > VOLUME_MAX) pct = VOLUME_MAX;
  const size_t idx = static_cast<size_t>(p);
  if (idx >= kNumProtos) return;

  s_proto_vol[idx].store(pct, std::memory_order_release);
  s_proto_muted[idx].store(muted, std::memory_order_release);

  if (is_active_owner && s_cfg) {
    if (s_cfg->getVolumeMode() == VolumeMode::Software) {
      syncMasterFromPct(pct, muted);
    }
    applyFromCfgUnlocked();
    ledShowVolume(pct, muted);
  }
  stateStreamMarkDirty();
}

void volumeSetProtocolFromUi(VolProto p, uint8_t pct, bool muted) {
  if (pct > VOLUME_MAX) pct = VOLUME_MAX;
  const size_t idx = static_cast<size_t>(p);
  if (idx >= kNumProtos) return;

  s_proto_vol[idx].store(pct, std::memory_order_release);
  s_proto_muted[idx].store(muted, std::memory_order_release);
  pushToRemote(p, pct, muted);

  if (s_cfg && p == volumeActiveProto()) {
    if (s_cfg->getVolumeMode() == VolumeMode::Software) {
      syncMasterFromPct(pct, muted);
    }
    applyFromCfgUnlocked();
    ledShowVolume(pct, muted);
  }
  stateStreamMarkDirty();
}

void volumeOnSettingsChanged() {
  if (!s_cfg) return;
  if (s_cfg->getVolumeMode() == VolumeMode::Software) {
    const VolProto active = volumeActiveProto();
    const size_t idx = static_cast<size_t>(active);
    const uint8_t pct = s_cfg->getVolume();
    const bool muted = s_cfg->isMuted();
    s_proto_vol[idx].store(pct, std::memory_order_release);
    s_proto_muted[idx].store(muted, std::memory_order_release);
    pushToRemote(active, pct, muted);
  }
  applyFromCfgUnlocked();
  stateStreamMarkDirty();
}

bool volumeIsLiveMuted() {
  return s_live_muted.load(std::memory_order_acquire);
}

void volumeSetHoldMasterActive(bool active) {
  const bool prev = s_hold_master.exchange(active, std::memory_order_acq_rel);
  if (prev != active) {
    stateStreamMarkDirty();
  }
}

bool volumeIsHoldMasterActive() {
  return s_hold_master.load(std::memory_order_acquire);
}

void volumeOnHoldMasterLive(uint8_t pct, bool muted) {
  if (!s_cfg) return;
  const VolProto active = volumeActiveProto();
  uint8_t l = pct, r = pct;
  computeScaledMasterLR(pct, &l, &r);
  if (s_cfg->getVolumeMode() == VolumeMode::Hardware) {
    applyEngineAndDac(l, r, muted, active);
  } else {
    s_live_muted.store(muted, std::memory_order_release);
    ledNotifyStateChanged();
    if (geelen_hal::dacHasHwVolume()) {
      const uint8_t m_pct = (l > r) ? l : r;
      geelen_hal::dacSetVolume(muted ? 0 : m_pct);
      if (s_engine) s_engine->setVolumeLR(100, 100);
    } else if (s_engine) {
      geelen_hal::dacSetVolume(100);
      s_engine->setVolumeLR(l, r);
    }
    if (s_engine) {
      s_engine->setMuted(muted);
      s_engine->setSoftVolume(100, false);
    }
  }
  ledShowVolume(pct, muted);
  a2dpNotifyLocalVolume();
}

void volumeCommitHoldMaster(uint8_t pct, bool muted) {
  if (!s_cfg) return;
  uint8_t nl = pct, nr = pct;
  computeScaledMasterLR(pct, &nl, &nr);
  s_cfg->setVolumeLR(nl, nr);
  s_cfg->setMuted(muted);
  volumeOnHoldMasterLive(pct, muted);
  stateStreamMarkDirty();
}

}  // namespace geelen_idf
