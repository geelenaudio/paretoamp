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
#include "idf_logs.h"
#include "idf_snapclient.h"
#include "idf_spotify.h"
#include "idf_state_stream.h"
#include "idf_usb_audio.h"

#include "esp_log.h"
#include "esp_timer.h"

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
std::atomic<bool> s_zero_auto_muted[kNumProtos];
std::atomic<uint8_t> s_pre_zero_pct[kNumProtos];
std::atomic<bool> s_live_muted{false};
std::atomic<bool> s_hold_alt{false};
std::atomic<bool> s_initialized{false};
std::atomic<int64_t> s_spot_local_zero_until_us{0};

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

ArbOwner ownerFromProto(VolProto p) {
  switch (p) {
    case VolProto::Snapclient: return ArbOwner::Snapclient;
    case VolProto::AirPlay:    return ArbOwner::AirPlay;
    case VolProto::DLNA:       return ArbOwner::DLNA;
    case VolProto::Spotify:    return ArbOwner::Spotify;
    case VolProto::Usb:        return ArbOwner::Usb;
    default:                   return ArbOwner::Snapclient;
  }
}

void notifyArbMuteState(VolProto p, bool muted) {
  if (!arbitrator().isActive()) return;
  const ArbOwner o = ownerFromProto(p);
  if (muted && arbitrator().canFeed(o)) {
    arbitrator().onProtocolMuteChanged(o, true);
  } else if (!muted && arbitrator().isInMuteGrace(o)) {
    arbitrator().onProtocolMuteChanged(o, false);
  }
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
    if (pct == 0 && !muted) {
      s_spot_local_zero_until_us.store(esp_timer_get_time() + 1500000LL, std::memory_order_release);
    } else {
      s_spot_local_zero_until_us.store(0, std::memory_order_release);
    }
    spotifySetRemoteVolumePct(eff);
  } else if (p == VolProto::AirPlay) {
    airplaySetRemoteVolumePct(pct, muted);
  } else if (p == VolProto::Usb) {
    usbAudioSetHostVolumePct(pct, muted);
  }
}

bool protoUsesMasterGain(VolProto p) {
  return p == VolProto::Bluetooth || p == VolProto::TestTone;
}

void applyEngineAndDac(uint8_t master_l, uint8_t master_r, bool master_muted, VolProto active) {
  if (!s_engine || !s_cfg) return;
  uint8_t proto_pct = 100;
  bool proto_muted = false;
  if (!protoUsesMasterGain(active)) {
    const size_t idx = static_cast<size_t>(active);
    if (idx < kNumProtos) {
      proto_pct = s_proto_vol[idx].load(std::memory_order_acquire);
      proto_muted = s_proto_muted[idx].load(std::memory_order_acquire);
    }
  }
  const uint8_t master_pct = (master_l > master_r) ? master_l : master_r;
  const bool eff_muted = master_muted || proto_muted;
  s_live_muted.store(eff_muted, std::memory_order_release);
  ledNotifyStateChanged();

  if (geelen_hal::dacHasHwVolume()) {
    geelen_hal::dacSetVolume(master_muted ? 0 : master_pct);
    s_engine->setVolumeLR(100, 100);
    // Keep DAC mute, and also mute the engine so post-DSP meters follow
    // audible output. Protocol mute still lands in setSoftVolume().
    s_engine->setMuted(master_muted);
    s_engine->setSoftVolume(proto_pct, proto_muted);
    return;
  }

  geelen_hal::dacSetVolume(100);
  s_engine->setVolumeLR(master_l, master_r);
  s_engine->setMuted(master_muted);
  s_engine->setSoftVolume(proto_pct, proto_muted);
}

void applyFromCfgUnlocked() {
  if (!s_cfg) return;
  const VolProto active = volumeActiveProto();
  applyEngineAndDac(s_cfg->getVolumeL(), s_cfg->getVolumeR(), s_cfg->isMuted(), active);
}

}  // namespace

const char* volProtoName(VolProto p) {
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

bool volProtoFromName(const char* name, VolProto* out) {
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
    s_zero_auto_muted[i].store(false, std::memory_order_release);
    const uint8_t pv = s_proto_vol[i].load(std::memory_order_acquire);
    s_pre_zero_pct[i].store(pv > 0 ? pv : VOLUME_DEFAULT, std::memory_order_release);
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
    case AudioSource::AirPlay:    return VolProto::AirPlay;
    case AudioSource::Dlna:       return VolProto::DLNA;
    case AudioSource::Spotify:    return VolProto::Spotify;
    case AudioSource::Usb:        return VolProto::Usb;
    case AudioSource::Bluetooth:  return VolProto::Bluetooth;
    case AudioSource::TestTone:   return VolProto::TestTone;
    case AudioSource::Network:
    default:                      return VolProto::Snapclient;
  }
}

uint8_t volumeGetProtoPct(VolProto p) {
  if (protoUsesMasterGain(p)) {
    if (!s_cfg) return VOLUME_DEFAULT;
    const uint8_t l = s_cfg->getVolumeL();
    const uint8_t r = s_cfg->getVolumeR();
    return l > r ? l : r;
  }
  const size_t idx = static_cast<size_t>(p);
  if (idx >= kNumProtos) return 100;
  return s_proto_vol[idx].load(std::memory_order_acquire);
}

bool volumeGetProtoMuted(VolProto p) {
  if (protoUsesMasterGain(p)) {
    return s_cfg && s_cfg->isMuted();
  }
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

bool volumeGetProtoZeroIsMute(VolProto p) {
  if (!s_cfg) return p == VolProto::Spotify;
  return s_cfg->getZeroIsMuteProto(static_cast<uint8_t>(p));
}

bool volumeIsZeroAutoMuted(VolProto p) {
  const size_t idx = static_cast<size_t>(p);
  if (idx >= kNumProtos) return false;
  return s_proto_muted[idx].load(std::memory_order_acquire) &&
         s_zero_auto_muted[idx].load(std::memory_order_acquire);
}

uint8_t volumeGetProtoPreZeroPct(VolProto p) {
  const size_t idx = static_cast<size_t>(p);
  if (idx >= kNumProtos) return VOLUME_DEFAULT;
  const uint8_t v = s_pre_zero_pct[idx].load(std::memory_order_acquire);
  return v > 0 ? v : VOLUME_DEFAULT;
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

  applyFromCfgUnlocked();
  a2dpNotifyLocalVolume();
  ledShowVolume(pct, muted);
  stateStreamMarkDirty();

  if (logsGetKnobEnabled()) {
    ESP_LOGI(TAG, "master L=%u R=%u muted=%d enc=%s active=%s(%u%%)",
             (unsigned)m_l, (unsigned)m_r, (int)muted,
             s_cfg->getVolumeMode() == VolumeMode::Hardware ? "hw" : "sw",
             volProtoName(volumeActiveProto()), (unsigned)volumeGetProtoPct(volumeActiveProto()));
  }
}

void volumeOnEncoderMasterLive(uint8_t pct, bool muted) {
  if (!s_cfg) return;
  const VolProto active = volumeActiveProto();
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

void volumeOnEncoderProtoLive(VolProto p, uint8_t pct, bool muted) {
  if (pct > VOLUME_MAX) pct = VOLUME_MAX;
  if (protoUsesMasterGain(p)) {
    volumeOnEncoderMasterLive(pct, muted);
    return;
  }
  const size_t idx = static_cast<size_t>(p);
  if (idx >= kNumProtos) return;

  if (pct > 0) {
    s_pre_zero_pct[idx].store(pct, std::memory_order_release);
  }
  const bool zero_mute = volumeGetProtoZeroIsMute(p);
  if (pct == 0 && zero_mute && !muted) {
    muted = true;
  }
  if (!muted) {
    s_zero_auto_muted[idx].store(false, std::memory_order_release);
  } else if (pct == 0 && zero_mute) {
    s_zero_auto_muted[idx].store(true, std::memory_order_release);
  }

  s_proto_vol[idx].store(pct, std::memory_order_release);
  s_proto_muted[idx].store(muted, std::memory_order_release);
  if (p == VolProto::Snapclient) {
    pushToRemote(p, pct, muted);
  }
  if (s_cfg && p == volumeActiveProto()) {
    applyFromCfgUnlocked();
    ledShowVolume(pct, muted);
  }
}

void volumeCommitProto(VolProto p, uint8_t pct, bool muted, bool push_remote) {
  if (pct > VOLUME_MAX) pct = VOLUME_MAX;
  if (protoUsesMasterGain(p)) {
    (void)push_remote;
    volumeCommitMasterGanged(pct, muted);
    return;
  }
  const size_t idx = static_cast<size_t>(p);
  if (idx >= kNumProtos) return;

  if (pct > 0) {
    s_pre_zero_pct[idx].store(pct, std::memory_order_release);
  }
  const bool zero_mute = volumeGetProtoZeroIsMute(p);
  if (pct == 0 && zero_mute && !muted) {
    muted = true;
  }
  if (!muted) {
    s_zero_auto_muted[idx].store(false, std::memory_order_release);
  } else if (pct == 0 && zero_mute) {
    s_zero_auto_muted[idx].store(true, std::memory_order_release);
  }

  s_proto_vol[idx].store(pct, std::memory_order_release);
  s_proto_muted[idx].store(muted, std::memory_order_release);
  if (push_remote) {
    pushToRemote(p, pct, muted);
  }
  if (s_cfg && p == volumeActiveProto()) {
    applyFromCfgUnlocked();
    ledShowVolume(pct, muted);
  }
  notifyArbMuteState(p, muted);
  stateStreamMarkDirty();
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
    s_zero_auto_muted[idx].store(false, std::memory_order_release);
    if (start_pct > 0) {
      s_pre_zero_pct[idx].store(start_pct, std::memory_order_release);
    }
  }

  if (p == VolProto::Spotify) {
    pushToRemote(VolProto::Spotify, s_proto_vol[idx].load(std::memory_order_acquire),
                 s_proto_muted[idx].load(std::memory_order_acquire));
  }

  applyFromCfgUnlocked();
  stateStreamMarkDirty();
  ESP_LOGI(TAG, "session start %s -> %u%% (init=%d, master=%u%%, enc=%s)",
           volProtoName(p), (unsigned)volumeGetProtoPct(p), (int)iv,
           (unsigned)s_cfg->getVolume(),
           s_cfg->getVolumeMode() == VolumeMode::Hardware ? "hw" : "sw");
}

void volumeOnOwnerRestored() {
  if (!s_cfg) return;
  applyFromCfgUnlocked();
  stateStreamMarkDirty();
}

void volumeOnProtocolRemote(VolProto p, uint8_t pct, bool muted, bool is_active_owner) {
  if (pct > VOLUME_MAX) pct = VOLUME_MAX;
  const size_t idx = static_cast<size_t>(p);
  if (idx >= kNumProtos) return;

  if (p == VolProto::Spotify && pct == 0 && !muted) {
    // Echo of a local mute push (eff=0): keep saved pre-mute pct & muted=true.
    if (s_proto_muted[idx].load(std::memory_order_acquire) ||
        arbitrator().isInMuteGrace(ArbOwner::Spotify)) {
      return;
    }
  }

  if (pct > 0) {
    s_pre_zero_pct[idx].store(pct, std::memory_order_release);
  }

  bool zero_auto = false;
  const bool zero_mute = volumeGetProtoZeroIsMute(p);
  if (pct == 0 && !muted && zero_mute) {
    // Spotify Connect has no separate mute flag (app Mute sends 0%): preserve
    // pre-mute pct when available so encoder unmute restores the prior level.
    const int64_t zero_guard = s_spot_local_zero_until_us.load(std::memory_order_acquire);
    const uint8_t prev_pct = s_proto_vol[idx].load(std::memory_order_acquire);
    if (p == VolProto::Spotify && is_active_owner && prev_pct > 0 && esp_timer_get_time() >= zero_guard) {
      pct = prev_pct;
    }
    muted = true;
    zero_auto = true;
  }

  s_proto_vol[idx].store(pct, std::memory_order_release);
  s_proto_muted[idx].store(muted, std::memory_order_release);
  s_zero_auto_muted[idx].store(zero_auto, std::memory_order_release);

  const bool in_mute_grace = arbitrator().isActive() && arbitrator().isInMuteGrace(ownerFromProto(p));
  if ((is_active_owner || in_mute_grace) && s_cfg) {
    applyFromCfgUnlocked();
    ledShowVolume(pct, muted);
  }
  notifyArbMuteState(p, muted);
  stateStreamMarkDirty();
}

void volumeSetProtocolFromUi(VolProto p, uint8_t pct, bool muted) {
  if (pct > VOLUME_MAX) pct = VOLUME_MAX;
  const size_t idx = static_cast<size_t>(p);
  if (idx >= kNumProtos) return;

  if (pct > 0) {
    s_pre_zero_pct[idx].store(pct, std::memory_order_release);
  }
  const uint8_t prev_pct = s_proto_vol[idx].load(std::memory_order_acquire);
  const bool prev_muted = s_proto_muted[idx].load(std::memory_order_acquire);
  const bool prev_zero_auto = s_zero_auto_muted[idx].load(std::memory_order_acquire);
  const bool zero_mute = volumeGetProtoZeroIsMute(p);

  bool zero_auto = false;
  if (pct == 0 && zero_mute) {
    if (prev_muted && !muted) {
      // Explicit Unmute clicked while sitting at 0%: restore previous >0% level.
      pct = volumeGetProtoPreZeroPct(p);
      muted = false;
    } else {
      muted = true;
      zero_auto = (prev_pct > 0 || !prev_muted || prev_zero_auto);
    }
  } else if (pct > 0 && muted && prev_muted && prev_zero_auto && prev_pct == 0) {
    // Slider dragged up from auto-muted 0%: unmute automatically.
    muted = false;
  }

  s_proto_vol[idx].store(pct, std::memory_order_release);
  s_proto_muted[idx].store(muted, std::memory_order_release);
  s_zero_auto_muted[idx].store(zero_auto, std::memory_order_release);
  pushToRemote(p, pct, muted);

  if (s_cfg && p == volumeActiveProto()) {
    applyFromCfgUnlocked();
    ledShowVolume(pct, muted);
  }
  notifyArbMuteState(p, muted);
  stateStreamMarkDirty();
}

void volumeOnSettingsChanged() {
  if (!s_cfg) return;
  const VolProto active = volumeActiveProto();
  for (size_t i = 0; i < kNumProtos; ++i) {
    const VolProto p = static_cast<VolProto>(i);
    if (s_proto_vol[i].load(std::memory_order_acquire) == 0) {
      const bool zero_mute = volumeGetProtoZeroIsMute(p);
      const bool cur_muted = s_proto_muted[i].load(std::memory_order_acquire);
      if (zero_mute && !cur_muted) {
        s_proto_muted[i].store(true, std::memory_order_release);
        s_zero_auto_muted[i].store(true, std::memory_order_release);
        if (p == active) {
          pushToRemote(p, 0, true);
        }
        notifyArbMuteState(p, true);
      } else if (!zero_mute && cur_muted && s_zero_auto_muted[i].load(std::memory_order_acquire)) {
        s_proto_muted[i].store(false, std::memory_order_release);
        s_zero_auto_muted[i].store(false, std::memory_order_release);
        if (p == active) {
          pushToRemote(p, 0, false);
        }
        notifyArbMuteState(p, false);
      }
    }
  }
  applyFromCfgUnlocked();
  ledShowVolume(volumeGetProtoPct(active), volumeGetProtoMuted(active));
  stateStreamMarkDirty();
}

bool volumeIsLiveMuted() {
  return s_live_muted.load(std::memory_order_acquire);
}

void volumeSetHoldAltActive(bool active) {
  const bool prev = s_hold_alt.exchange(active, std::memory_order_acq_rel);
  if (prev != active) {
    stateStreamMarkDirty();
  }
}

bool volumeIsHoldAltActive() {
  return s_hold_alt.load(std::memory_order_acquire);
}

}  // namespace geelen_idf
