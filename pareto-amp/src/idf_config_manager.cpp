// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Geelen Audio contributors
//
// ESP-IDF ConfigManager implementation (NVS + esp_littlefs).

#include "idf_config_manager.h"
#include "idf_airplay.h"
#include "idf_spotify.h"
#include "idf_identity.h"
#include "hal/hal_board.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "esp_vfs.h"
#include "esp_spiffs.h"

#include "freertos/semphr.h"

#include <cstring>
#include <cstdio>
#include <cmath>
#include <sys/stat.h>

namespace geelen_idf {

static const char* TAG = "Config";

static uint8_t clampEqActiveBands(uint8_t n) {
  if (n < 1) n = 1;
  const uint8_t maxb = (uint8_t)HAL_EQ_MAX_BANDS_ACTIVE;
  if (n > maxb) n = maxb;
  return n;
}

// NVS keys — keep names <=15 chars (NVS API limit).
static const char* NVS_NAMESPACE         = "geelen";
static const char* NVS_KEY_VOLUME        = "vol";
static const char* NVS_KEY_PRESET        = "preset";
static const char* NVS_KEY_EQ_LEGACY     = "eq";
static const char* NVS_KEY_SOURCE        = "src";
static const char* NVS_KEY_SNAP_HOST     = "snap_h";
static const char* NVS_KEY_SNAP_PORT     = "snap_p";
static const char* NVS_KEY_WIFI_SSID     = "wifi_ssid";
static const char* NVS_KEY_WIFI_PASS     = "wifi_pass";
static const char* NVS_KEY_WIFI_EVER     = "wifi_ever";
// Legacy NVS key retained so we can erase credentials from devices that previously
// booted with Spotify Connect enabled. Not written by the current firmware.
static const char* NVS_KEY_LEGACY_SPOTIFY = "spotify_js";

// Phase 1 additions.
static const char* NVS_KEY_VOL_L         = "vol_l";
static const char* NVS_KEY_VOL_R         = "vol_r";
static const char* NVS_KEY_MUTED         = "muted";
static const char* NVS_KEY_VOL_MODE      = "vol_mode";
static const char* NVS_KEY_INIT_SNAP     = "init_snap";
static const char* NVS_KEY_INIT_AP       = "init_ap";
static const char* NVS_KEY_INIT_SPOT     = "init_spot";
static const char* NVS_KEY_INIT_DLNA     = "init_dlna";
static const char* NVS_KEY_ARB_GRACE_MS  = "arb_mute_ms";
static const char* NVS_KEY_LEGACY_GRACE  = "arb_grace_ms";
static const char* NVS_KEY_SNAP_IDLE_S   = "snap_idle_s";
static const char* NVS_KEY_AP_IDLE_S     = "ap_idle_s";
static const char* NVS_KEY_SPOT_IDLE_S   = "spot_idle_s";
static const char* NVS_KEY_ENC_DBL_MS    = "enc_dbl_ms";
static const char* NVS_KEY_ENC_HOLD_MS   = "enc_hold_ms";
static const char* NVS_KEY_ENC_TAP2_ACT  = "enc_act_2";
static const char* NVS_KEY_ENC_TAP3_ACT  = "enc_act_3";
static const char* NVS_KEY_ENC_TAP4_ACT  = "enc_act_4";
static const char* NVS_KEY_ENC_STEP_MST  = "enc_step_mst";
static const char* NVS_KEY_ENC_STEP_SNP  = "enc_step_snp";
static const char* NVS_KEY_ENC_STEP_AP   = "enc_step_ap";
static const char* NVS_KEY_ENC_STEP_SPT  = "enc_step_spt";
static const char* NVS_KEY_ENC_STEP_DLN  = "enc_step_dln";
static const char* NVS_KEY_ENC_STEP_USB  = "enc_step_usb";
static const char* NVS_KEY_ZERO_MUTE     = "zero_mute";
static constexpr uint8_t kDefaultZeroMuteMask = (1u << 2) | (1u << 4);  // VolProto::Spotify | VolProto::Usb
static constexpr uint8_t kValidZeroMuteMask   = 0x1Fu;      // 5 protocols (0..4)

const char* mediaActionName(MediaAction a) {
  switch (a) {
    case MediaAction::Pause: return "pause";
    case MediaAction::Next:  return "next";
    case MediaAction::Prev:  return "prev";
    case MediaAction::Stop:  return "stop";
    case MediaAction::Off:
    default:                 return "off";
  }
}

bool parseMediaActionStr(const char* s, MediaAction* out) {
  if (!s || !out) return false;
  if (!strcmp(s, "off") || !strcmp(s, "none")) { *out = MediaAction::Off; return true; }
  if (!strcmp(s, "pause") || !strcmp(s, "play_pause") || !strcmp(s, "toggle")) {
    *out = MediaAction::Pause; return true;
  }
  if (!strcmp(s, "next") || !strcmp(s, "skip")) { *out = MediaAction::Next; return true; }
  if (!strcmp(s, "prev") || !strcmp(s, "previous") || !strcmp(s, "back")) {
    *out = MediaAction::Prev; return true;
  }
  if (!strcmp(s, "stop")) { *out = MediaAction::Stop; return true; }
  return false;
}

static MediaAction sanitizeMediaAction(uint8_t raw, MediaAction fallback) {
  return (raw <= static_cast<uint8_t>(MediaAction::Prev)) ? static_cast<MediaAction>(raw) : fallback;
}

static uint8_t sanitizeEncStep(uint8_t pct, bool even_usb) {
  if (even_usb) {
    if (pct <= 2u) return 2u;
    if (pct >= 20u) return 20u;
    return static_cast<uint8_t>((pct + 1u) & ~1u);
  }
  if (pct < 1u) return 1u;
  if (pct > 50u) return 50u;
  return pct;
}
static const char* NVS_KEY_CH_MODE       = "ch_mode";
static const char* NVS_KEY_CH_L_ON       = "ch_l_on";
static const char* NVS_KEY_CH_R_ON       = "ch_r_on";
static const char* NVS_KEY_LED_R         = "led_r";
static const char* NVS_KEY_LED_G         = "led_g";
static const char* NVS_KEY_LED_B         = "led_b";
static const char* NVS_KEY_LED_BRI       = "led_bri";
static const char* NVS_KEY_LED_USER      = "led_user";
static const char* NVS_KEY_LED_MODE      = "led_mode";
static const char* NVS_KEY_LED_PAT       = "led_pat";
static const char* NVS_KEY_LED_MAP       = "led_map";

static constexpr LedRgb kDefaultLedProtoColors[static_cast<size_t>(LedProtoSlot::kCount)] = {
  {0x2B, 0x98, 0x00},  // Spotify     #2B9800
  {0x00, 0x4B, 0xBE},  // AirPlay     #004BBE
  {0x63, 0x00, 0xC6},  // DLNA/UPnP   #6300C6
  {0xC5, 0x50, 0x00},  // Snapclient  #C55000
  {0xC0, 0x98, 0x00},  // USB Audio   #C09800
  {0xC4, 0x00, 0x00},  // Muted       #C40000
};

static void loadDefaultLedSteering(Config& cfg) {
  cfg.led_r = 255;
  cfg.led_g = 255;
  cfg.led_b = 255;
  cfg.led_bri = 31;
  cfg.led_color_mode = LedColorMode::Protocol;
  cfg.led_user = false;
  cfg.led_pattern = LedPattern::Static;
  memcpy(cfg.led_proto_colors, kDefaultLedProtoColors, sizeof(cfg.led_proto_colors));
}
// Single-layer PEQ storage. Legacy dual-layer keys (`eq_cal*`, `eq_pref*`)
// are read on load and migrated into `eq_bands`; the writer only touches
// the new key set below.
static const char* NVS_KEY_EQ_BANDS      = "eq_bands";
static const char* NVS_KEY_EQ_BANDS_R    = "eq_bands_r";
static const char* NVS_KEY_EQ_CH_MODE    = "eq_ch_mode";
static const char* NVS_KEY_EQ_ON         = "eq_on";
static const char* NVS_KEY_EQ_NB         = "eq_nb";
static const char* NVS_KEY_EQ_SLOT       = "eq_slot";
// Legacy keys (read-only after migration).
static const char* NVS_KEY_LEGACY_EQ_CAL        = "eq_cal";
static const char* NVS_KEY_LEGACY_EQ_CAL_ON     = "eq_cal_on";
static const char* NVS_KEY_LEGACY_EQ_PREF       = "eq_pref";
static const char* NVS_KEY_LEGACY_EQ_PREF_ON    = "eq_pref_on";
static const char* NVS_KEY_LEGACY_EQ_PREF_SLOT  = "eq_pref_sl";
static const char* NVS_KEY_LEGACY_EQ_CAL_NB     = "eq_cal_nb";
static const char* NVS_KEY_LEGACY_EQ_PREF_NB    = "eq_pref_nb";
static const char* NVS_KEY_EQ_HR_MODE    = "eq_hr_mode";
static const char* NVS_KEY_EQ_HR_MANUAL  = "eq_hr_man";
static const char* NVS_KEY_DEV_NAME      = "dev_name";
static const char* NVS_KEY_HOSTNAME      = "hostname";
static const char* NVS_KEY_BT_PIN        = "bt_pin";
static const char* NVS_KEY_BT_WIPE       = "bt_wipe";
static const char* NVS_KEY_STA_MAC       = "sta_mac";
static const char* NVS_KEY_BT_MAC        = "bt_mac";
static const char* NVS_KEY_DLNA_ON       = "dlna_on";
static const char* NVS_KEY_AUTO_SW       = "auto_sw";
static const char* NVS_KEY_USB_ASW       = "usb_asw";
static const char* NVS_KEY_ARB_AP        = "arb_ap";
static const char* NVS_KEY_ARB_DLNA      = "arb_dlna";
static const char* NVS_KEY_ARB_SPOT      = "arb_spot";
static const char* NVS_KEY_ARB_SNAP      = "arb_snap";
static const char* NVS_KEY_VOICE_FB     = "voice_fb";
static const char* NVS_KEY_AUDIO_LOG    = "audio_log";
static const char* NVS_KEY_UART_LOG     = "uart_log";
static const char* NVS_KEY_KNOB_LOG     = "knob_log";
static const char* NVS_KEY_WIFI_PS      = "wifi_ps";
static const char* NVS_KEY_WIFI_AP_REC  = "wifi_ap_rec";
static const char* NVS_KEY_TT_FREQ     = "tt_freq";
static const char* NVS_KEY_TT_AMP      = "tt_amp";
static const char* NVS_KEY_TT_PAN      = "tt_pan";
static const char* NVS_KEY_TT_MODE      = "tt_mode";
static const char* NVS_KEY_TT_SWEEP    = "tt_sweep";
static const char* NVS_KEY_TT_SWP_LO   = "tt_swp_lo";
static const char* NVS_KEY_TT_SWP_HI   = "tt_swp_hi";
static const char* NVS_KEY_TT_DF2      = "tt_df2";

namespace {
constexpr uint8_t D_EQ = 1;
constexpr uint8_t D_AUDIO = 2;
constexpr uint8_t D_NET = 4;
constexpr uint8_t D_TESTTONE = 8;

static unsigned long cfgWallMs() { return (unsigned long)(esp_timer_get_time() / 1000ULL); }

struct CfgGuard {
  const ConfigManager& cfg;
  explicit CfgGuard(const ConfigManager& c) : cfg(c) { cfg.lock(); }
  ~CfgGuard() { cfg.unlock(); }
};
}  // namespace

static const char* MOUNT_POINT = "/spiffs";
static const char* PRESETS_DIR = "/spiffs/presets";

// Legacy factory presets, only used by the Phase-5 migration path to seed
// preset slot 0..3 if the user has never customised them.
static const char* FIXED_PRESET_NAMES[] = { "Flat", "Bass Boost", "Vocals", "Treble Clarity" };
static const int8_t FIXED_PRESET_EQ[][EQ_BANDS] = {
  { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
  { 6, 4, 2, 0, 0, 0, -1, -2, -2, -2 },
  { -2, 0, 2, 3, 2, 0, -1, -1, 0, 0 },
  { -3, -2, -1, 0, 1, 2, 3, 4, 4, 5 },
};

// ISO-262 third-octave centres matching the old 10-band graphic EQ, extended
// out to 15 bands so a Louder-shaped preset gets sensible defaults for the
// extra slots the SPA exposes.
static constexpr size_t kLegacyIsoBaseCount = 10;
static constexpr float kLegacyIsoCentres[PARAMETRIC_BANDS] = {
  31.5f, 63.0f, 125.0f, 250.0f, 500.0f,
  1000.0f, 2000.0f, 4000.0f, 8000.0f, 16000.0f,
  // Louder-specific extras — placeholders above 16 kHz so the SPA renders
  // them at the top of the band list rather than colliding with existing
  // centres. Users typically re-place these on load.
  17000.0f, 18000.0f, 19000.0f, 20000.0f, 22050.0f,
};

static void mountSpiffsOnce() {
  static bool mounted = false;
  if (mounted) return;
  esp_vfs_spiffs_conf_t conf = {
    .base_path = MOUNT_POINT,
    .partition_label = "spiffs",
    .max_files = 8,
    .format_if_mount_failed = true,
  };
  esp_err_t err = esp_vfs_spiffs_register(&conf);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "SPIFFS mount failed: %s", esp_err_to_name(err));
  } else {
    ESP_LOGI(TAG, "SPIFFS mounted at %s", MOUNT_POINT);
  }
  mounted = true;
}

void ConfigManager::lock() const {
  auto* m = static_cast<SemaphoreHandle_t>(mutex_);
  if (m) xSemaphoreTakeRecursive(m, portMAX_DELAY);
}

void ConfigManager::unlock() const {
  auto* m = static_cast<SemaphoreHandle_t>(mutex_);
  if (m) xSemaphoreGiveRecursive(m);
}

ConfigManager::ConfigManager() {
  mutex_ = xSemaphoreCreateRecursiveMutex();
  snapcast_host_[0] = '\0';
  wifi_ssid_[0] = '\0';
  wifi_pass_[0] = '\0';
}

void ConfigManager::loadDefaultEqBands(ParametricBand out[PARAMETRIC_BANDS]) {
  for (size_t i = 0; i < PARAMETRIC_BANDS; ++i) {
    out[i].freq_hz = kLegacyIsoCentres[i];
    out[i].gain_db = 0.f;
    out[i].q = 1.2f;
    out[i].type = geelen::EqFilterType::Bell;
    out[i].slope_db_oct = 12;
    out[i]._pad[0] = out[i]._pad[1] = 0;
  }
}

// Migration helpers for the two on-disk formats we still expect to encounter:
//   - 12-byte-per-band (freq/gain/q as three floats, pre-Phase-1)
//   - 16-byte-per-band (full `ParametricBand`, dual-layer era)
// Both stored exactly 10 bands. The 10 → 15 band expansion pads the tail
// with defaults from `kLegacyIsoCentres`.

// Fill `out` with the same defaults as ConfigManager::loadDefaultEqBands.
// Duplicated as a free function so migration helpers below don't need
// access to the private static — keeps the class header narrower.
static void fillDefaultBands(ParametricBand out[PARAMETRIC_BANDS]) {
  for (size_t i = 0; i < PARAMETRIC_BANDS; ++i) {
    out[i].freq_hz = kLegacyIsoCentres[i];
    out[i].gain_db = 0.f;
    out[i].q = 1.2f;
    out[i].type = geelen::EqFilterType::Bell;
    out[i].slope_db_oct = 12;
    out[i]._pad[0] = out[i]._pad[1] = 0;
  }
}

static void migrateLegacy12ByteEqBlob(const uint8_t* src, size_t src_bands,
                                       ParametricBand out[PARAMETRIC_BANDS]) {
  fillDefaultBands(out);
  for (size_t i = 0; i < src_bands && i < PARAMETRIC_BANDS; ++i) {
    float f, g, q;
    memcpy(&f, src + i * 12, sizeof(float));
    memcpy(&g, src + i * 12 + 4, sizeof(float));
    memcpy(&q, src + i * 12 + 8, sizeof(float));
    out[i].freq_hz = f;
    out[i].gain_db = g;
    out[i].q = q;
    out[i].type = geelen::EqFilterType::Bell;
    out[i].slope_db_oct = 12;
    out[i]._pad[0] = out[i]._pad[1] = 0;
  }
}

static void migrateLegacy16ByteEqBlob(const ParametricBand* src, size_t src_bands,
                                       ParametricBand out[PARAMETRIC_BANDS]) {
  fillDefaultBands(out);
  for (size_t i = 0; i < src_bands && i < PARAMETRIC_BANDS; ++i) {
    out[i] = src[i];
  }
}

void ConfigManager::loadDefaults() {
  config_ = Config{};  // zero everything first
  config_.volume = VOLUME_DEFAULT;
  config_.vol_l = VOLUME_DEFAULT;
  config_.vol_r = VOLUME_DEFAULT;
  config_.muted = false;
  config_.volume_mode = VolumeMode::Software;
  config_.init_vol_snap = 20;
  config_.init_vol_airplay = 20;
  config_.init_vol_spotify = 20;
  config_.init_vol_dlna = 50;
  config_.arb_grace_ms = 4000;
  config_.snap_idle_sec = 1;
  config_.airplay_idle_sec = 120;
  config_.spotify_idle_sec = 5;
  config_.enc_double_click_ms = 400;
  config_.enc_hold_ms = 200;
  config_.enc_tap2_action = MediaAction::Next;
  config_.enc_tap3_action = MediaAction::Prev;
  config_.enc_tap4_action = MediaAction::Pause;
  config_.enc_step_master = 10;
  config_.enc_step_snap = 5;
  config_.enc_step_airplay = 5;
  config_.enc_step_spotify = 5;
  config_.enc_step_dlna = 5;
  config_.enc_step_usb = 10;
  config_.zero_mute_mask = kDefaultZeroMuteMask;
  config_.stereo_mode = StereoMode::Stereo;
  config_.ch_l_on = true;
  config_.ch_r_on = true;
  loadDefaultLedSteering(config_);
  config_.preset_id = 0;
  for (size_t i = 0; i < EQ_BANDS; i++) config_.eq_gains[i] = FIXED_PRESET_EQ[0][i];
  loadDefaultEqBands(config_.eq_bands);
  memcpy(config_.eq_bands_r, config_.eq_bands, sizeof(config_.eq_bands_r));
  config_.eq_ch_mode = EqChannelMode::Ganged;
  config_.eq_active_bands = clampEqActiveBands((uint8_t)PARAMETRIC_BANDS);
  config_.eq_on = true;
  config_.eq_active_slot = 0xFF;  // "unsaved / modified"
  config_.eq_hr_mode = HeadroomMode::Auto;
  config_.eq_hr_manual_db = 0.0f;
  strncpy(config_.dev_name, kDefaultDeviceName, DEV_NAME_MAX - 1);
  config_.dev_name[DEV_NAME_MAX - 1] = '\0';
  hostname_[0] = '\0';
  strncpy(bt_pin_, "1234", BT_PIN_MAX - 1);
  bt_pin_[BT_PIN_MAX - 1] = '\0';
  bt_wipe_bonds_ = false;
  sta_mac_set_ = false;
  bt_mac_set_ = false;
  memset(sta_mac_, 0, sizeof(sta_mac_));
  memset(bt_mac_, 0, sizeof(bt_mac_));
  config_.dlna_on = false;
  config_.auto_switch_enabled = true;
  config_.usb_auto_switch = true;
  config_.arb_mix_airplay = true;
  config_.arb_mix_dlna = true;
  config_.arb_mix_spotify = true;
  config_.arb_mix_snap = true;
  config_.voice_feedback = true;
  config_.audio_stats_log = false;
  config_.uart_logs = false;
  config_.knob_logs = false;
  config_.wifi_ps = WifiPsMode::None;
  config_.wifi_ap_auto_reconnect = true;

#if HAL_HAS_USB_AUDIO
  audio_source_ = AudioSource::Usb;
#elif CONFIG_BT_ENABLED
  audio_source_ = AudioSource::Bluetooth;
#else
  audio_source_ = AudioSource::Network;
#endif
  snapcast_host_[0] = '\0';
  snapcast_port_ = SNAPCAST_PORT_DEFAULT;
  wifi_ssid_[0] = '\0';
  wifi_pass_[0] = '\0';
  wifi_ever_ok_ = false;
  wifi_ever_flag_present_ = false;
  tt_freq_hz_ = 440.f;
  tt_amp_db_ = -12.f;
  tt_pan_ = 0.f;
  tt_mode_ = 0;
  tt_sweep_s_ = 10.f;
  tt_sweep_lo_hz_ = 20.f;
  tt_sweep_hi_hz_ = 20000.f;
  tt_dual_f2_hz_ = 19000.f;
}

void ConfigManager::ensurePresetsDir() {
  mountSpiffsOnce();
  (void)mkdir(PRESETS_DIR, 0777);
}

bool ConfigManager::begin() {
  CfgGuard cfg_guard(*this);
  if (initialized_) return true;

  esp_err_t err = nvs_flash_init();
  if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    nvs_flash_erase();
    err = nvs_flash_init();
  }
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "NVS init failed: %s", esp_err_to_name(err));
    loadDefaults();
    initialized_ = true;
    return true;
  }

  mountSpiffsOnce();
  ensurePresetsDir();

  loadDefaults();
  if (!load()) {
    markDirtyAll();
    save();
  }

  if (dirty_) {
    if (!save()) ESP_LOGW(TAG, "post-load NVS flush failed");
  }
  last_change_ms_ = 0;
  initialized_ = true;
  return true;
}

// Helper: read a u8 NVS key into a bool with default.
static bool nvsGetBool(nvs_handle_t h, const char* key, bool fallback) {
  uint8_t v = 0;
  if (nvs_get_u8(h, key, &v) == ESP_OK) return v != 0;
  return fallback;
}

bool ConfigManager::load() {
  nvs_handle_t h;
  if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) return false;

  bool ok = true;

  // Legacy scalar volume is always read first; vol_l / vol_r override it
  // below if they exist. This lets devices upgrading from pre-Phase-1
  // firmware keep their chosen level across the rewrite.
  uint8_t legacy_vol = VOLUME_DEFAULT;
  if (nvs_get_u8(h, NVS_KEY_VOLUME, &legacy_vol) == ESP_OK) {
    config_.volume = legacy_vol;
    config_.vol_l = legacy_vol;
    config_.vol_r = legacy_vol;
  } else {
    ok = false;
  }

  uint8_t tmp8 = 0;
  if (nvs_get_u8(h, NVS_KEY_VOL_L, &tmp8) == ESP_OK) config_.vol_l = tmp8;
  if (nvs_get_u8(h, NVS_KEY_VOL_R, &tmp8) == ESP_OK) config_.vol_r = tmp8;
  config_.muted = nvsGetBool(h, NVS_KEY_MUTED, false);
  if (nvs_get_u8(h, NVS_KEY_VOL_MODE, &tmp8) == ESP_OK && tmp8 <= 1u) {
    config_.volume_mode = (VolumeMode)tmp8;
  }
  const auto load_init_vol = [&](const char* key, int8_t& out) {
    uint8_t raw = 255;
    if (nvs_get_u8(h, key, &raw) == ESP_OK) {
      out = (raw <= VOLUME_MAX) ? (int8_t)raw : -1;
    }
  };
  load_init_vol(NVS_KEY_INIT_SNAP, config_.init_vol_snap);
  load_init_vol(NVS_KEY_INIT_AP, config_.init_vol_airplay);
  load_init_vol(NVS_KEY_INIT_SPOT, config_.init_vol_spotify);
  load_init_vol(NVS_KEY_INIT_DLNA, config_.init_vol_dlna);
  uint32_t grace_raw = 0;
  uint16_t legacy_grace_u16 = 0;
  if (nvs_get_u32(h, NVS_KEY_ARB_GRACE_MS, &grace_raw) == ESP_OK) {
    if (grace_raw < 1000u) grace_raw = 1000u;
    if (grace_raw > 1200000u) grace_raw = 1200000u;
    config_.arb_grace_ms = grace_raw;
  } else if (nvs_get_u16(h, NVS_KEY_LEGACY_GRACE, &legacy_grace_u16) == ESP_OK) {
    uint32_t v = legacy_grace_u16;
    if (v < 1000u) v = 1000u;
    if (v > 1200000u) v = 1200000u;
    config_.arb_grace_ms = v;
  }
  const auto load_idle_range = [&](const char* key, uint16_t& out, uint16_t min_s, uint16_t max_s) {
    uint16_t raw = 0;
    if (nvs_get_u16(h, key, &raw) == ESP_OK) {
      if (raw > 0) {
        if (raw < min_s) raw = min_s;
        if (raw > max_s) raw = max_s;
      }
      out = raw;
    }
  };
  load_idle_range(NVS_KEY_SNAP_IDLE_S, config_.snap_idle_sec, 1u, 600u);
  load_idle_range(NVS_KEY_AP_IDLE_S, config_.airplay_idle_sec, 30u, 3600u);
  load_idle_range(NVS_KEY_SPOT_IDLE_S, config_.spotify_idle_sec, 1u, 600u);
  {
    uint16_t raw = 0;
    if (nvs_get_u16(h, NVS_KEY_ENC_DBL_MS, &raw) == ESP_OK) {
      if (raw < 100u) raw = 100u;
      if (raw > 2000u) raw = 2000u;
      config_.enc_double_click_ms = raw;
    }
    if (nvs_get_u16(h, NVS_KEY_ENC_HOLD_MS, &raw) == ESP_OK) {
      if (raw < 150u) raw = 150u;
      if (raw > 3000u) raw = 3000u;
      config_.enc_hold_ms = raw;
    }
  }
  {
    uint8_t a = 0;
    if (nvs_get_u8(h, NVS_KEY_ENC_TAP2_ACT, &a) == ESP_OK) {
      config_.enc_tap2_action = sanitizeMediaAction(a, MediaAction::Next);
    }
    if (nvs_get_u8(h, NVS_KEY_ENC_TAP3_ACT, &a) == ESP_OK) {
      config_.enc_tap3_action = sanitizeMediaAction(a, MediaAction::Prev);
    }
    if (nvs_get_u8(h, NVS_KEY_ENC_TAP4_ACT, &a) == ESP_OK) {
      config_.enc_tap4_action = sanitizeMediaAction(a, MediaAction::Pause);
    }
  }
  const auto load_step = [&](const char* key, uint8_t& out, bool even_usb) {
    if (nvs_get_u8(h, key, &tmp8) == ESP_OK) {
      out = sanitizeEncStep(tmp8, even_usb);
    }
  };
  load_step(NVS_KEY_ENC_STEP_MST, config_.enc_step_master, false);
  load_step(NVS_KEY_ENC_STEP_SNP, config_.enc_step_snap, false);
  load_step(NVS_KEY_ENC_STEP_AP,  config_.enc_step_airplay, false);
  load_step(NVS_KEY_ENC_STEP_SPT, config_.enc_step_spotify, false);
  load_step(NVS_KEY_ENC_STEP_DLN, config_.enc_step_dlna, false);
  load_step(NVS_KEY_ENC_STEP_USB, config_.enc_step_usb, true);
  if (nvs_get_u8(h, NVS_KEY_ZERO_MUTE, &tmp8) == ESP_OK) {
    config_.zero_mute_mask = tmp8 & kValidZeroMuteMask;
  }

  if (nvs_get_u8(h, NVS_KEY_CH_MODE, &tmp8) == ESP_OK)
    config_.stereo_mode = (tmp8 == 1) ? StereoMode::Mono : StereoMode::Stereo;
  config_.ch_l_on = nvsGetBool(h, NVS_KEY_CH_L_ON, true);
  config_.ch_r_on = nvsGetBool(h, NVS_KEY_CH_R_ON, true);
  if (nvs_get_u8(h, NVS_KEY_LED_R, &tmp8) == ESP_OK) config_.led_r = tmp8;
  if (nvs_get_u8(h, NVS_KEY_LED_G, &tmp8) == ESP_OK) config_.led_g = tmp8;
  if (nvs_get_u8(h, NVS_KEY_LED_B, &tmp8) == ESP_OK) config_.led_b = tmp8;
  if (nvs_get_u8(h, NVS_KEY_LED_BRI, &tmp8) == ESP_OK) {
    config_.led_bri = tmp8 > 100 ? 100 : tmp8;
  }
  config_.led_user = nvsGetBool(h, NVS_KEY_LED_USER, false);
  if (nvs_get_u8(h, NVS_KEY_LED_MODE, &tmp8) == ESP_OK) {
    if (tmp8 <= static_cast<uint8_t>(LedColorMode::Rainbow)) {
      config_.led_color_mode = static_cast<LedColorMode>(tmp8);
    }
  } else if (config_.led_user) {
    config_.led_color_mode = (config_.led_bri == 0) ? LedColorMode::Off : LedColorMode::Solid;
#if CONFIG_IDF_TARGET_ESP32S3
  } else if (config_.led_bri == 0) {
    config_.led_bri = 31;
#endif
  }
  if (nvs_get_u8(h, NVS_KEY_LED_PAT, &tmp8) == ESP_OK &&
      tmp8 <= static_cast<uint8_t>(LedPattern::Breathing)) {
    config_.led_pattern = static_cast<LedPattern>(tmp8);
  }
  {
    size_t map_len = sizeof(config_.led_proto_colors);
    if (nvs_get_blob(h, NVS_KEY_LED_MAP, config_.led_proto_colors, &map_len) != ESP_OK ||
        map_len != sizeof(config_.led_proto_colors)) {
      memcpy(config_.led_proto_colors, kDefaultLedProtoColors, sizeof(config_.led_proto_colors));
    }
  }

  if (nvs_get_u8(h, NVS_KEY_PRESET, &config_.preset_id) != ESP_OK) ok = false;

  // Legacy int8_t EQ — if present, migrate into eq_cal on first load.
  size_t len = EQ_BANDS * sizeof(int8_t);
  bool legacy_eq_present =
    nvs_get_blob(h, NVS_KEY_EQ_LEGACY, config_.eq_gains, &len) == ESP_OK &&
    len == EQ_BANDS * sizeof(int8_t);

  // Parametric EQ — single 15-band curve.
  //
  // Try the current 15-band blob first; if absent, fall back to the legacy
  // 10-band `eq_pref` / `eq_cal` blobs (in that order — preference is what
  // the user was actively editing before the refactor). Legacy blobs come
  // in two on-disk shapes:
  //   - 16 bytes/band × 10 = 160 bytes (dual-layer era)
  //   - 12 bytes/band × 10 = 120 bytes (pre-Phase-1)
  {
    uint8_t eq_blob[512];
    len = sizeof(eq_blob);
    constexpr size_t kBands15  = PARAMETRIC_BANDS * sizeof(ParametricBand);          // 15*16 = 240
    constexpr size_t kBands10  = 10u * sizeof(ParametricBand);                        // 10*16 = 160
    constexpr size_t kBands10_12 = 10u * 12u;                                         // 10*12 = 120

    if (nvs_get_blob(h, NVS_KEY_EQ_BANDS, eq_blob, &len) == ESP_OK && len == kBands15) {
      memcpy(config_.eq_bands, eq_blob, kBands15);
    } else {
      // Fall back to legacy `eq_pref` (user's active curve pre-refactor).
      bool migrated = false;
      len = sizeof(eq_blob);
      if (nvs_get_blob(h, NVS_KEY_LEGACY_EQ_PREF, eq_blob, &len) == ESP_OK) {
        if (len == kBands10) {
          ESP_LOGW(TAG, "Migrating legacy `eq_pref` (10 bands, dual-layer) to `eq_bands`");
          migrateLegacy16ByteEqBlob(reinterpret_cast<const ParametricBand*>(eq_blob), 10,
                                    config_.eq_bands);
          migrated = true;
        } else if (len == kBands10_12) {
          ESP_LOGW(TAG, "Migrating legacy `eq_pref` (10 bands, 12-byte) to `eq_bands`");
          migrateLegacy12ByteEqBlob(eq_blob, 10, config_.eq_bands);
          migrated = true;
        }
      }
      // If no `eq_pref`, try `eq_cal` — some devices only ever populated the
      // calibration layer (Snapclient's automatic RMS-matching pass).
      if (!migrated) {
        len = sizeof(eq_blob);
        if (nvs_get_blob(h, NVS_KEY_LEGACY_EQ_CAL, eq_blob, &len) == ESP_OK) {
          if (len == kBands10) {
            ESP_LOGW(TAG, "Migrating legacy `eq_cal` (10 bands, dual-layer) to `eq_bands`");
            migrateLegacy16ByteEqBlob(reinterpret_cast<const ParametricBand*>(eq_blob), 10,
                                      config_.eq_bands);
            migrated = true;
          } else if (len == kBands10_12) {
            ESP_LOGW(TAG, "Migrating legacy `eq_cal` (10 bands, 12-byte) to `eq_bands`");
            migrateLegacy12ByteEqBlob(eq_blob, 10, config_.eq_bands);
            migrated = true;
          }
        }
      }
      // Final fallback: graphic-EQ int8_t gains, migrated to bell filters.
      if (!migrated) {
        loadDefaultEqBands(config_.eq_bands);
        if (legacy_eq_present) {
          ESP_LOGW(TAG, "Migrating legacy graphic-EQ gains to `eq_bands`");
          for (size_t i = 0; i < 10 && i < PARAMETRIC_BANDS; ++i)
            config_.eq_bands[i].gain_db = (float)config_.eq_gains[i];
          config_.eq_on = true;
          config_.eq_active_bands = 10;
        }
      }
      if (migrated) markDirtyEq();
    }
  }

  // Right curve: missing blob (older firmware) copies L. Amped never splits.
  {
    uint8_t eq_blob[sizeof(config_.eq_bands_r)];
    size_t rlen = sizeof(eq_blob);
    constexpr size_t kBands15 = PARAMETRIC_BANDS * sizeof(ParametricBand);
    if (nvs_get_blob(h, NVS_KEY_EQ_BANDS_R, eq_blob, &rlen) == ESP_OK && rlen == kBands15) {
      memcpy(config_.eq_bands_r, eq_blob, kBands15);
    } else {
      memcpy(config_.eq_bands_r, config_.eq_bands, sizeof(config_.eq_bands_r));
    }
  }
  if (nvs_get_u8(h, NVS_KEY_EQ_CH_MODE, &tmp8) == ESP_OK && tmp8 == 1) {
    config_.eq_ch_mode = EqChannelMode::Split;
  } else {
    config_.eq_ch_mode = EqChannelMode::Ganged;
  }
#if !HAL_HAS_HW_PEQ
  config_.eq_ch_mode = EqChannelMode::Ganged;
  memcpy(config_.eq_bands_r, config_.eq_bands, sizeof(config_.eq_bands_r));
#endif
  if (config_.eq_ch_mode == EqChannelMode::Ganged) {
    memcpy(config_.eq_bands_r, config_.eq_bands, sizeof(config_.eq_bands_r));
  }

  // Enable flag: prefer the new key, fall back to whichever legacy layer was
  // enabled (`eq_pref_on` takes precedence over `eq_cal_on`).
  if (nvs_get_u8(h, NVS_KEY_EQ_ON, &tmp8) == ESP_OK) {
    config_.eq_on = (tmp8 != 0);
  } else {
    const bool pref_on = nvsGetBool(h, NVS_KEY_LEGACY_EQ_PREF_ON, false);
    const bool cal_on  = nvsGetBool(h, NVS_KEY_LEGACY_EQ_CAL_ON,  false);
    config_.eq_on = pref_on || cal_on;
  }

  // Active-band count: prefer the new key, else migrate from `eq_pref_nb`.
  // A previous WIP of this refactor could persist `eq_nb=1` while the
  // 15-band blob still held the user's full curve. Prefer a larger legacy
  // `eq_pref_nb` when present, and raise the count if later bands are
  // clearly in use.
  if (nvs_get_u8(h, NVS_KEY_EQ_NB, &tmp8) == ESP_OK && tmp8 >= 1 &&
      tmp8 <= (uint8_t)PARAMETRIC_BANDS) {
    config_.eq_active_bands = tmp8;
    uint8_t legacy_nb = 0;
    if (nvs_get_u8(h, NVS_KEY_LEGACY_EQ_PREF_NB, &legacy_nb) == ESP_OK &&
        legacy_nb > tmp8 && legacy_nb <= 10u) {
      ESP_LOGW(TAG, "Raising eq_nb %u -> %u from leftover eq_pref_nb",
               (unsigned)tmp8, (unsigned)legacy_nb);
      config_.eq_active_bands = legacy_nb;
      markDirtyEq();
    }
  } else if (nvs_get_u8(h, NVS_KEY_LEGACY_EQ_PREF_NB, &tmp8) == ESP_OK && tmp8 >= 1 &&
             tmp8 <= 10u) {
    config_.eq_active_bands = tmp8;
  } else if (nvs_get_u8(h, NVS_KEY_LEGACY_EQ_CAL_NB, &tmp8) == ESP_OK && tmp8 >= 1 &&
             tmp8 <= 10u) {
    config_.eq_active_bands = tmp8;
  } else {
    config_.eq_active_bands = 10;
  }
  {
    uint8_t last_used = 0;
    for (uint8_t i = 0; i < (uint8_t)PARAMETRIC_BANDS; ++i) {
      if (std::fabs(config_.eq_bands[i].gain_db) > 0.25f) last_used = (uint8_t)(i + 1);
    }
    if (last_used > config_.eq_active_bands) {
      ESP_LOGW(TAG, "Raising eq_nb %u -> %u (non-flat bands after stored count)",
               (unsigned)config_.eq_active_bands, (unsigned)last_used);
      config_.eq_active_bands = last_used;
      markDirtyEq();
    }
  }
  {
    const uint8_t clamped = clampEqActiveBands(config_.eq_active_bands);
    if (clamped != config_.eq_active_bands) {
      ESP_LOGW(TAG, "Clamping eq_nb %u -> %u (board max)",
               (unsigned)config_.eq_active_bands, (unsigned)clamped);
      config_.eq_active_bands = clamped;
      markDirtyEq();
    }
  }

  // Active preset slot.
  if (nvs_get_u8(h, NVS_KEY_EQ_SLOT, &tmp8) == ESP_OK) {
    config_.eq_active_slot = tmp8;
  } else if (nvs_get_u8(h, NVS_KEY_LEGACY_EQ_PREF_SLOT, &tmp8) == ESP_OK) {
    config_.eq_active_slot = tmp8;
  }

  if (nvs_get_u8(h, NVS_KEY_EQ_HR_MODE, &tmp8) == ESP_OK)
    config_.eq_hr_mode = (tmp8 == 1) ? HeadroomMode::Manual : HeadroomMode::Auto;
  size_t hr_len = sizeof(float);
  float hr_manual = 0.0f;
  if (nvs_get_blob(h, NVS_KEY_EQ_HR_MANUAL, &hr_manual, &hr_len) == ESP_OK &&
      hr_len == sizeof(float)) {
    if (hr_manual > 0.0f) hr_manual = 0.0f;
    config_.eq_hr_manual_db = hr_manual;
  }

  size_t name_len = DEV_NAME_MAX;
  if (nvs_get_str(h, NVS_KEY_DEV_NAME, config_.dev_name, &name_len) != ESP_OK) {
    strncpy(config_.dev_name, kDefaultDeviceName, DEV_NAME_MAX - 1);
    config_.dev_name[DEV_NAME_MAX - 1] = '\0';
  }

  {
    size_t hl = HOSTNAME_MAX;
    if (nvs_get_str(h, NVS_KEY_HOSTNAME, hostname_, &hl) != ESP_OK) {
      hostname_[0] = '\0';
    } else if (hostname_[0] && !identityHostnameValid(hostname_)) {
      ESP_LOGW(TAG, "ignoring invalid stored hostname");
      hostname_[0] = '\0';
    }
  }
  {
    size_t pl = BT_PIN_MAX;
    char pinbuf[BT_PIN_MAX]{};
    if (nvs_get_str(h, NVS_KEY_BT_PIN, pinbuf, &pl) == ESP_OK &&
        pinbuf[0] && pinbuf[1] && pinbuf[2] && pinbuf[3] && !pinbuf[4] &&
        pinbuf[0] >= '0' && pinbuf[0] <= '9' &&
        pinbuf[1] >= '0' && pinbuf[1] <= '9' &&
        pinbuf[2] >= '0' && pinbuf[2] <= '9' &&
        pinbuf[3] >= '0' && pinbuf[3] <= '9') {
      memcpy(bt_pin_, pinbuf, BT_PIN_MAX);
    } else {
      strncpy(bt_pin_, "1234", BT_PIN_MAX - 1);
      bt_pin_[BT_PIN_MAX - 1] = '\0';
    }
  }
  bt_wipe_bonds_ = nvsGetBool(h, NVS_KEY_BT_WIPE, false);
  {
    size_t ml = 6;
    uint8_t blob[6] = {};
    if (nvs_get_blob(h, NVS_KEY_STA_MAC, blob, &ml) == ESP_OK && ml == 6 &&
        identitySanitizeCustomMac(blob)) {
      memcpy(sta_mac_, blob, 6);
      sta_mac_set_ = true;
    }
    ml = 6;
    if (nvs_get_blob(h, NVS_KEY_BT_MAC, blob, &ml) == ESP_OK && ml == 6 &&
        identitySanitizeCustomMac(blob)) {
      memcpy(bt_mac_, blob, 6);
      bt_mac_set_ = true;
    }
  }

  config_.dlna_on = nvsGetBool(h, NVS_KEY_DLNA_ON, false);
  config_.auto_switch_enabled = nvsGetBool(h, NVS_KEY_AUTO_SW, true);
  config_.usb_auto_switch = nvsGetBool(h, NVS_KEY_USB_ASW, true);
  config_.arb_mix_airplay = nvsGetBool(h, NVS_KEY_ARB_AP, true);
  config_.arb_mix_dlna = nvsGetBool(h, NVS_KEY_ARB_DLNA, true);
  config_.arb_mix_spotify = nvsGetBool(h, NVS_KEY_ARB_SPOT, true);
  config_.arb_mix_snap = nvsGetBool(h, NVS_KEY_ARB_SNAP, true);
  config_.voice_feedback = nvsGetBool(h, NVS_KEY_VOICE_FB, true);
  config_.audio_stats_log = nvsGetBool(h, NVS_KEY_AUDIO_LOG, false);
  config_.uart_logs = nvsGetBool(h, NVS_KEY_UART_LOG, false);
  config_.knob_logs = nvsGetBool(h, NVS_KEY_KNOB_LOG, false);
  if (nvs_get_u8(h, NVS_KEY_WIFI_PS, &tmp8) == ESP_OK && tmp8 <= 2u) {
    config_.wifi_ps = (WifiPsMode)tmp8;
  } else {
    config_.wifi_ps = WifiPsMode::None;
  }
  config_.wifi_ap_auto_reconnect = nvsGetBool(h, NVS_KEY_WIFI_AP_REC, true);

  uint8_t src = 0;
  bool source_needs_migration = false;
  if (nvs_get_u8(h, NVS_KEY_SOURCE, &src) == ESP_OK) {
#if HAL_HAS_USB_AUDIO
    constexpr AudioSource kFallbackSource = AudioSource::Usb;
    constexpr const char* kFallbackName = "USB";
#elif CONFIG_BT_ENABLED
    constexpr AudioSource kFallbackSource = AudioSource::Bluetooth;
    constexpr const char* kFallbackName = "Bluetooth";
#else
    constexpr AudioSource kFallbackSource = AudioSource::Network;
    constexpr const char* kFallbackName = "Snapcast";
#endif
    if (src > (uint8_t)AudioSource::Spotify) {
      ESP_LOGW(TAG, "Migrating unknown audio source %u -> %s", (unsigned)src, kFallbackName);
      audio_source_ = kFallbackSource;
      source_needs_migration = true;
#if !CONFIG_BT_ENABLED
    } else if (src == (uint8_t)AudioSource::Bluetooth) {
      ESP_LOGW(TAG, "Bluetooth source disabled on this build; migrating to %s", kFallbackName);
      audio_source_ = kFallbackSource;
      source_needs_migration = true;
#endif
    } else if (src == (uint8_t)AudioSource::Usb && !HAL_HAS_USB_AUDIO) {
      ESP_LOGW(TAG, "USB audio source not supported on this board; migrating to %s", kFallbackName);
      audio_source_ = kFallbackSource;
      source_needs_migration = true;
    } else if (src == (uint8_t)AudioSource::AirPlay && !HAL_HAS_AIRPLAY) {
      ESP_LOGW(TAG, "AirPlay source not supported on this board; migrating to %s", kFallbackName);
      audio_source_ = kFallbackSource;
      source_needs_migration = true;
    } else if (src == (uint8_t)AudioSource::Spotify && !HAL_HAS_SPOTIFY) {
      ESP_LOGW(TAG, "Spotify source not supported on this board; migrating to %s", kFallbackName);
      audio_source_ = kFallbackSource;
      source_needs_migration = true;
    } else {
      audio_source_ = (AudioSource)src;
    }
  }

  len = SNAPCAST_HOST_MAX;
  if (nvs_get_str(h, NVS_KEY_SNAP_HOST, snapcast_host_, &len) != ESP_OK) snapcast_host_[0] = '\0';
  uint16_t p = 0;
  if (nvs_get_u16(h, NVS_KEY_SNAP_PORT, &p) == ESP_OK) snapcast_port_ = p;

  len = WIFI_SSID_MAX;
  if (nvs_get_str(h, NVS_KEY_WIFI_SSID, wifi_ssid_, &len) != ESP_OK) wifi_ssid_[0] = '\0';
  len = WIFI_PASS_MAX;
  if (nvs_get_str(h, NVS_KEY_WIFI_PASS, wifi_pass_, &len) != ESP_OK) wifi_pass_[0] = '\0';
  {
    uint8_t ever = 0;
    if (nvs_get_u8(h, NVS_KEY_WIFI_EVER, &ever) == ESP_OK) {
      wifi_ever_flag_present_ = true;
      wifi_ever_ok_ = ever != 0;
    } else {
      wifi_ever_flag_present_ = false;
      wifi_ever_ok_ = false;
    }
  }

  {
    float f = tt_freq_hz_;
    size_t fl = sizeof(f);
    if (nvs_get_blob(h, NVS_KEY_TT_FREQ, &f, &fl) == ESP_OK && fl == sizeof(f) && f >= 20.f && f <= 20000.f) tt_freq_hz_ = f;
    fl = sizeof(f);
    if (nvs_get_blob(h, NVS_KEY_TT_AMP, &f, &fl) == ESP_OK && fl == sizeof(f) && f >= -60.f && f <= 0.f) tt_amp_db_ = f;
    fl = sizeof(f);
    if (nvs_get_blob(h, NVS_KEY_TT_PAN, &f, &fl) == ESP_OK && fl == sizeof(f) && f >= -1.f && f <= 1.f) tt_pan_ = f;
    if (nvs_get_u8(h, NVS_KEY_TT_MODE, &tmp8) == ESP_OK && tmp8 <= 10u) tt_mode_ = tmp8;
    fl = sizeof(f);
    if (nvs_get_blob(h, NVS_KEY_TT_SWEEP, &f, &fl) == ESP_OK && fl == sizeof(f) && f >= 1.f && f <= 60.f) tt_sweep_s_ = f;
    fl = sizeof(f);
    if (nvs_get_blob(h, NVS_KEY_TT_SWP_LO, &f, &fl) == ESP_OK && fl == sizeof(f) && f >= 20.f && f <= 20000.f) tt_sweep_lo_hz_ = f;
    fl = sizeof(f);
    if (nvs_get_blob(h, NVS_KEY_TT_SWP_HI, &f, &fl) == ESP_OK && fl == sizeof(f) && f >= 20.f && f <= 20000.f) tt_sweep_hi_hz_ = f;
    fl = sizeof(f);
    if (nvs_get_blob(h, NVS_KEY_TT_DF2, &f, &fl) == ESP_OK && fl == sizeof(f) && f >= 20.f && f <= 20000.f) tt_dual_f2_hz_ = f;
    if (tt_sweep_hi_hz_ <= tt_sweep_lo_hz_) tt_sweep_hi_hz_ = tt_sweep_lo_hz_ + 100.f;
  }

  nvs_close(h);

  if (source_needs_migration) {
    nvs_handle_t wh;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &wh) == ESP_OK) {
      (void)nvs_erase_key(wh, NVS_KEY_LEGACY_SPOTIFY);
      (void)nvs_commit(wh);
      nvs_close(wh);
    }
    markDirtyAll();
  }

  if (config_.volume > VOLUME_MAX) config_.volume = VOLUME_DEFAULT;
  if (config_.vol_l > VOLUME_MAX) config_.vol_l = VOLUME_DEFAULT;
  if (config_.vol_r > VOLUME_MAX) config_.vol_r = VOLUME_DEFAULT;
  if (config_.preset_id >= NUM_FIXED_PRESETS + NUM_CUSTOM_SLOTS) config_.preset_id = 0;
  return ok;
}

bool ConfigManager::save() {
  CfgGuard cfg_guard(*this);
  if (!dirty_) return true;
  nvs_handle_t h;
  if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) return false;

  const uint8_t dm = dirty_domains_;
  if (dm == 0) {
    nvs_close(h);
    dirty_ = false;
    return true;
  }

  if (dm & D_EQ) {
    nvs_set_u8(h, NVS_KEY_PRESET, config_.preset_id);
    nvs_set_blob(h, NVS_KEY_EQ_LEGACY, config_.eq_gains, EQ_BANDS * sizeof(int8_t));
    // Single-layer PEQ. Legacy `eq_cal*` / `eq_pref*` keys are intentionally
    // NOT rewritten so a downgrade to old firmware falls back cleanly to its
    // defaults (better than partially-mangled state).
    nvs_set_blob(h, NVS_KEY_EQ_BANDS, config_.eq_bands, sizeof(config_.eq_bands));
    nvs_set_blob(h, NVS_KEY_EQ_BANDS_R, config_.eq_bands_r, sizeof(config_.eq_bands_r));
    nvs_set_u8(h, NVS_KEY_EQ_CH_MODE, config_.eq_ch_mode == EqChannelMode::Split ? 1 : 0);
    nvs_set_u8(h, NVS_KEY_EQ_ON, config_.eq_on ? 1 : 0);
    nvs_set_u8(h, NVS_KEY_EQ_NB, clampEqActiveBands(config_.eq_active_bands));
    nvs_set_u8(h, NVS_KEY_EQ_SLOT, config_.eq_active_slot);
    nvs_set_u8(h, NVS_KEY_EQ_HR_MODE, config_.eq_hr_mode == HeadroomMode::Manual ? 1 : 0);
    nvs_set_blob(h, NVS_KEY_EQ_HR_MANUAL, &config_.eq_hr_manual_db, sizeof(float));
  }
  if (dm & D_AUDIO) {
    nvs_set_u8(h, NVS_KEY_VOLUME, config_.volume);
    nvs_set_u8(h, NVS_KEY_VOL_L, config_.vol_l);
    nvs_set_u8(h, NVS_KEY_VOL_R, config_.vol_r);
    nvs_set_u8(h, NVS_KEY_MUTED, config_.muted ? 1 : 0);
    nvs_set_u8(h, NVS_KEY_VOL_MODE, (uint8_t)config_.volume_mode);
    const auto enc_init = [](int8_t v) -> uint8_t {
      return (v >= 0 && v <= (int8_t)VOLUME_MAX) ? (uint8_t)v : 255u;
    };
    nvs_set_u8(h, NVS_KEY_INIT_SNAP, enc_init(config_.init_vol_snap));
    nvs_set_u8(h, NVS_KEY_INIT_AP, enc_init(config_.init_vol_airplay));
    nvs_set_u8(h, NVS_KEY_INIT_SPOT, enc_init(config_.init_vol_spotify));
    nvs_set_u8(h, NVS_KEY_INIT_DLNA, enc_init(config_.init_vol_dlna));
    nvs_set_u32(h, NVS_KEY_ARB_GRACE_MS, config_.arb_grace_ms);
    nvs_set_u16(h, NVS_KEY_SNAP_IDLE_S, config_.snap_idle_sec);
    nvs_set_u16(h, NVS_KEY_AP_IDLE_S, config_.airplay_idle_sec);
    nvs_set_u16(h, NVS_KEY_SPOT_IDLE_S, config_.spotify_idle_sec);
    nvs_set_u16(h, NVS_KEY_ENC_DBL_MS, config_.enc_double_click_ms);
    nvs_set_u16(h, NVS_KEY_ENC_HOLD_MS, config_.enc_hold_ms);
    nvs_set_u8(h, NVS_KEY_ENC_TAP2_ACT, static_cast<uint8_t>(config_.enc_tap2_action));
    nvs_set_u8(h, NVS_KEY_ENC_TAP3_ACT, static_cast<uint8_t>(config_.enc_tap3_action));
    nvs_set_u8(h, NVS_KEY_ENC_TAP4_ACT, static_cast<uint8_t>(config_.enc_tap4_action));
    nvs_set_u8(h, NVS_KEY_ENC_STEP_MST, config_.enc_step_master);
    nvs_set_u8(h, NVS_KEY_ENC_STEP_SNP, config_.enc_step_snap);
    nvs_set_u8(h, NVS_KEY_ENC_STEP_AP,  config_.enc_step_airplay);
    nvs_set_u8(h, NVS_KEY_ENC_STEP_SPT, config_.enc_step_spotify);
    nvs_set_u8(h, NVS_KEY_ENC_STEP_DLN, config_.enc_step_dlna);
    nvs_set_u8(h, NVS_KEY_ENC_STEP_USB, config_.enc_step_usb);
    nvs_set_u8(h, NVS_KEY_ZERO_MUTE, config_.zero_mute_mask & kValidZeroMuteMask);
    nvs_set_u8(h, NVS_KEY_CH_MODE, config_.stereo_mode == StereoMode::Mono ? 1 : 0);
    nvs_set_u8(h, NVS_KEY_CH_L_ON, config_.ch_l_on ? 1 : 0);
    nvs_set_u8(h, NVS_KEY_CH_R_ON, config_.ch_r_on ? 1 : 0);
    nvs_set_u8(h, NVS_KEY_LED_R, config_.led_r);
    nvs_set_u8(h, NVS_KEY_LED_G, config_.led_g);
    nvs_set_u8(h, NVS_KEY_LED_B, config_.led_b);
    nvs_set_u8(h, NVS_KEY_LED_BRI, config_.led_bri);
    nvs_set_u8(h, NVS_KEY_LED_USER, config_.led_user ? 1 : 0);
    nvs_set_u8(h, NVS_KEY_LED_MODE, static_cast<uint8_t>(config_.led_color_mode));
    nvs_set_u8(h, NVS_KEY_LED_PAT, static_cast<uint8_t>(config_.led_pattern));
    nvs_set_blob(h, NVS_KEY_LED_MAP, config_.led_proto_colors, sizeof(config_.led_proto_colors));
  }
  if (dm & D_NET) {
    nvs_set_u8(h, NVS_KEY_SOURCE, (uint8_t)audio_source_);
    nvs_set_str(h, NVS_KEY_SNAP_HOST, snapcast_host_);
    nvs_set_u16(h, NVS_KEY_SNAP_PORT, snapcast_port_);
    nvs_set_str(h, NVS_KEY_WIFI_SSID, wifi_ssid_);
    nvs_set_str(h, NVS_KEY_WIFI_PASS, wifi_pass_);
    if (wifi_ever_flag_present_) {
      nvs_set_u8(h, NVS_KEY_WIFI_EVER, wifi_ever_ok_ ? 1 : 0);
    }
    nvs_set_str(h, NVS_KEY_DEV_NAME, config_.dev_name);
    if (hostname_[0]) {
      nvs_set_str(h, NVS_KEY_HOSTNAME, hostname_);
    } else {
      nvs_erase_key(h, NVS_KEY_HOSTNAME);
    }
    nvs_set_str(h, NVS_KEY_BT_PIN, bt_pin_);
    nvs_set_u8(h, NVS_KEY_BT_WIPE, bt_wipe_bonds_ ? 1 : 0);
    if (sta_mac_set_) {
      nvs_set_blob(h, NVS_KEY_STA_MAC, sta_mac_, 6);
    } else {
      nvs_erase_key(h, NVS_KEY_STA_MAC);
    }
    if (bt_mac_set_) {
      nvs_set_blob(h, NVS_KEY_BT_MAC, bt_mac_, 6);
    } else {
      nvs_erase_key(h, NVS_KEY_BT_MAC);
    }
    nvs_set_u8(h, NVS_KEY_DLNA_ON, config_.dlna_on ? 1 : 0);
    nvs_set_u8(h, NVS_KEY_AUTO_SW, config_.auto_switch_enabled ? 1 : 0);
    nvs_set_u8(h, NVS_KEY_USB_ASW, config_.usb_auto_switch ? 1 : 0);
    nvs_set_u8(h, NVS_KEY_ARB_AP, config_.arb_mix_airplay ? 1 : 0);
    nvs_set_u8(h, NVS_KEY_ARB_DLNA, config_.arb_mix_dlna ? 1 : 0);
    nvs_set_u8(h, NVS_KEY_ARB_SPOT, config_.arb_mix_spotify ? 1 : 0);
    nvs_set_u8(h, NVS_KEY_ARB_SNAP, config_.arb_mix_snap ? 1 : 0);
    nvs_set_u8(h, NVS_KEY_VOICE_FB, config_.voice_feedback ? 1 : 0);
    nvs_set_u8(h, NVS_KEY_AUDIO_LOG, config_.audio_stats_log ? 1 : 0);
    nvs_set_u8(h, NVS_KEY_UART_LOG, config_.uart_logs ? 1 : 0);
    nvs_set_u8(h, NVS_KEY_KNOB_LOG, config_.knob_logs ? 1 : 0);
    nvs_set_u8(h, NVS_KEY_WIFI_PS, (uint8_t)config_.wifi_ps);
    nvs_set_u8(h, NVS_KEY_WIFI_AP_REC, config_.wifi_ap_auto_reconnect ? 1u : 0u);
  }
  if (dm & D_TESTTONE) {
    nvs_set_blob(h, NVS_KEY_TT_FREQ, &tt_freq_hz_, sizeof(tt_freq_hz_));
    nvs_set_blob(h, NVS_KEY_TT_AMP, &tt_amp_db_, sizeof(tt_amp_db_));
    nvs_set_blob(h, NVS_KEY_TT_PAN, &tt_pan_, sizeof(tt_pan_));
    nvs_set_u8(h, NVS_KEY_TT_MODE, tt_mode_);
    nvs_set_blob(h, NVS_KEY_TT_SWEEP, &tt_sweep_s_, sizeof(tt_sweep_s_));
    nvs_set_blob(h, NVS_KEY_TT_SWP_LO, &tt_sweep_lo_hz_, sizeof(tt_sweep_lo_hz_));
    nvs_set_blob(h, NVS_KEY_TT_SWP_HI, &tt_sweep_hi_hz_, sizeof(tt_sweep_hi_hz_));
    nvs_set_blob(h, NVS_KEY_TT_DF2, &tt_dual_f2_hz_, sizeof(tt_dual_f2_hz_));
  }

  esp_err_t err = nvs_commit(h);
  nvs_close(h);
  if (err == ESP_OK) {
    dirty_ = false;
    dirty_domains_ = 0;
  }
  return err == ESP_OK;
}

void ConfigManager::tick(unsigned long now_ms) {
  CfgGuard cfg_guard(*this);
  if (!initialized_ || !dirty_) return;
  if (now_ms - last_change_ms_ >= SAVE_DEBOUNCE_MS) save();
}

void ConfigManager::markDirtyEq() {
  CfgGuard cfg_guard(*this);
  dirty_ = true;
  dirty_domains_ |= D_EQ;
  last_change_ms_ = cfgWallMs();
  state_version_.fetch_add(1, std::memory_order_relaxed);
}
void ConfigManager::markDirtyAudio() {
  CfgGuard cfg_guard(*this);
  dirty_ = true;
  dirty_domains_ |= D_AUDIO;
  last_change_ms_ = cfgWallMs();
  state_version_.fetch_add(1, std::memory_order_relaxed);
}
void ConfigManager::markDirtyNet() {
  CfgGuard cfg_guard(*this);
  dirty_ = true;
  dirty_domains_ |= D_NET;
  last_change_ms_ = cfgWallMs();
  state_version_.fetch_add(1, std::memory_order_relaxed);
}
void ConfigManager::markDirtyTestTone() {
  CfgGuard cfg_guard(*this);
  dirty_ = true;
  dirty_domains_ |= D_TESTTONE;
  last_change_ms_ = cfgWallMs();
  state_version_.fetch_add(1, std::memory_order_relaxed);
}
void ConfigManager::markDirtyAll() {
  CfgGuard cfg_guard(*this);
  dirty_ = true;
  dirty_domains_ = 0xFF;
  last_change_ms_ = cfgWallMs();
  state_version_.fetch_add(1, std::memory_order_relaxed);
}

void ConfigManager::setTestToneParams(float freq_hz, float amp_db, float pan, uint8_t mode, float sweep_s,
                                      float sweep_lo_hz, float sweep_hi_hz, float dual_f2_hz) {
  CfgGuard cfg_guard(*this);
  if (freq_hz < 20.f) freq_hz = 20.f;
  if (freq_hz > 20000.f) freq_hz = 20000.f;
  if (amp_db < -60.f) amp_db = -60.f;
  if (amp_db > 0.f) amp_db = 0.f;
  if (pan < -1.f) pan = -1.f;
  if (pan > 1.f) pan = 1.f;
  if (mode > 10u) mode = 0;
  if (sweep_s < 1.f) sweep_s = 1.f;
  if (sweep_s > 60.f) sweep_s = 60.f;
  if (sweep_lo_hz < 20.f) sweep_lo_hz = 20.f;
  if (sweep_lo_hz > 20000.f) sweep_lo_hz = 20000.f;
  if (sweep_hi_hz < 20.f) sweep_hi_hz = 20.f;
  if (sweep_hi_hz > 20000.f) sweep_hi_hz = 20000.f;
  if (sweep_hi_hz <= sweep_lo_hz) sweep_hi_hz = sweep_lo_hz + 100.f;
  if (dual_f2_hz < 20.f) dual_f2_hz = 20.f;
  if (dual_f2_hz > 20000.f) dual_f2_hz = 20000.f;
  tt_freq_hz_ = freq_hz;
  tt_amp_db_ = amp_db;
  tt_pan_ = pan;
  tt_mode_ = mode;
  tt_sweep_s_ = sweep_s;
  tt_sweep_lo_hz_ = sweep_lo_hz;
  tt_sweep_hi_hz_ = sweep_hi_hz;
  tt_dual_f2_hz_ = dual_f2_hz;
  markDirtyTestTone();
}

// ---- Volume ---------------------------------------------------------------

void ConfigManager::setVolume(uint8_t v) {
  CfgGuard cfg_guard(*this);
  if (v > VOLUME_MAX) v = VOLUME_MAX;
  config_.volume = v;
  config_.vol_l = v;
  config_.vol_r = v;
  markDirtyAudio();
}

void ConfigManager::setVolumeLR(uint8_t l, uint8_t r) {
  CfgGuard cfg_guard(*this);
  if (l > VOLUME_MAX) l = VOLUME_MAX;
  if (r > VOLUME_MAX) r = VOLUME_MAX;
  config_.vol_l = l;
  config_.vol_r = r;
  // Legacy scalar: pick the greater of the two so the Snap ServerSettings
  // fallback path still reflects what the user asked for.
  config_.volume = (l > r) ? l : r;
  markDirtyAudio();
}

void ConfigManager::setMuted(bool m) {
  CfgGuard cfg_guard(*this);
  config_.muted = m;
  markDirtyAudio();
}

static int8_t sanitizeInitVol(int8_t v) {
  if (v < 0) return -1;
  if (v > (int8_t)VOLUME_MAX) return (int8_t)VOLUME_MAX;
  return v;
}

void ConfigManager::setVolumeMode(VolumeMode m) {
  CfgGuard cfg_guard(*this);
  config_.volume_mode = m;
  markDirtyAudio();
}
void ConfigManager::setInitVolSnap(int8_t v) {
  CfgGuard cfg_guard(*this);
  config_.init_vol_snap = sanitizeInitVol(v);
  markDirtyAudio();
}
void ConfigManager::setInitVolAirPlay(int8_t v) {
  CfgGuard cfg_guard(*this);
  config_.init_vol_airplay = sanitizeInitVol(v);
  markDirtyAudio();
}
void ConfigManager::setInitVolSpotify(int8_t v) {
  CfgGuard cfg_guard(*this);
  config_.init_vol_spotify = sanitizeInitVol(v);
  markDirtyAudio();
}
void ConfigManager::setInitVolDlna(int8_t v) {
  CfgGuard cfg_guard(*this);
  config_.init_vol_dlna = sanitizeInitVol(v);
  markDirtyAudio();
}
void ConfigManager::setArbGraceMs(uint32_t ms) {
  CfgGuard cfg_guard(*this);
  if (ms < 1000u) ms = 1000u;
  if (ms > 1200000u) ms = 1200000u;
  config_.arb_grace_ms = ms;
  markDirtyAudio();
}
static uint16_t sanitizeIdleSec(uint16_t s, uint16_t min_s, uint16_t max_s) {
  if (s == 0) return 0;
  if (s < min_s) return min_s;
  if (s > max_s) return max_s;
  return s;
}
void ConfigManager::setSnapIdleSec(uint16_t s) {
  CfgGuard cfg_guard(*this);
  config_.snap_idle_sec = sanitizeIdleSec(s, 1u, 600u);
  markDirtyAudio();
}
void ConfigManager::setAirplayIdleSec(uint16_t s) {
  CfgGuard cfg_guard(*this);
  config_.airplay_idle_sec = sanitizeIdleSec(s, 30u, 3600u);
  markDirtyAudio();
}
void ConfigManager::setSpotifyIdleSec(uint16_t s) {
  CfgGuard cfg_guard(*this);
  config_.spotify_idle_sec = sanitizeIdleSec(s, 1u, 600u);
  markDirtyAudio();
}
void ConfigManager::setEncDoubleClickMs(uint16_t ms) {
  CfgGuard cfg_guard(*this);
  if (ms < 100u) ms = 100u;
  if (ms > 2000u) ms = 2000u;
  config_.enc_double_click_ms = ms;
  markDirtyAudio();
}
void ConfigManager::setEncHoldMs(uint16_t ms) {
  CfgGuard cfg_guard(*this);
  if (ms < 150u) ms = 150u;
  if (ms > 3000u) ms = 3000u;
  config_.enc_hold_ms = ms;
  markDirtyAudio();
}
MediaAction ConfigManager::getEncTapAction(uint8_t taps) const {
  CfgGuard cfg_guard(*this);
  switch (taps) {
    case 2:  return config_.enc_tap2_action;
    case 3:  return config_.enc_tap3_action;
    case 4:  return config_.enc_tap4_action;
    default: return MediaAction::Off;
  }
}
void ConfigManager::setEncTapAction(uint8_t taps, MediaAction act) {
  CfgGuard cfg_guard(*this);
  const MediaAction clean = sanitizeMediaAction(static_cast<uint8_t>(act), MediaAction::Off);
  switch (taps) {
    case 2: config_.enc_tap2_action = clean; break;
    case 3: config_.enc_tap3_action = clean; break;
    case 4: config_.enc_tap4_action = clean; break;
    default: return;
  }
  markDirtyAudio();
}
void ConfigManager::setEncStepMaster(uint8_t pct) {
  CfgGuard cfg_guard(*this);
  config_.enc_step_master = sanitizeEncStep(pct, false);
  markDirtyAudio();
}
void ConfigManager::setEncStepSnap(uint8_t pct) {
  CfgGuard cfg_guard(*this);
  config_.enc_step_snap = sanitizeEncStep(pct, false);
  markDirtyAudio();
}
void ConfigManager::setEncStepAirPlay(uint8_t pct) {
  CfgGuard cfg_guard(*this);
  config_.enc_step_airplay = sanitizeEncStep(pct, false);
  markDirtyAudio();
}
void ConfigManager::setEncStepSpotify(uint8_t pct) {
  CfgGuard cfg_guard(*this);
  config_.enc_step_spotify = sanitizeEncStep(pct, false);
  markDirtyAudio();
}
void ConfigManager::setEncStepDlna(uint8_t pct) {
  CfgGuard cfg_guard(*this);
  config_.enc_step_dlna = sanitizeEncStep(pct, false);
  markDirtyAudio();
}
void ConfigManager::setEncStepUsb(uint8_t pct) {
  CfgGuard cfg_guard(*this);
  config_.enc_step_usb = sanitizeEncStep(pct, true);
  markDirtyAudio();
}
void ConfigManager::setZeroIsMuteProto(uint8_t idx, bool en) {
  CfgGuard cfg_guard(*this);
  if (idx >= 5) return;
  const uint8_t bit = static_cast<uint8_t>(1u << idx);
  if (en) {
    config_.zero_mute_mask |= bit;
  } else {
    config_.zero_mute_mask &= static_cast<uint8_t>(~bit);
  }
  config_.zero_mute_mask &= kValidZeroMuteMask;
  markDirtyAudio();
}

// ---- Channels -------------------------------------------------------------

void ConfigManager::setStereoMode(StereoMode m) {
  CfgGuard cfg_guard(*this);
  config_.stereo_mode = m;
  markDirtyAudio();
}

void ConfigManager::setChannels(bool l_on, bool r_on) {
  CfgGuard cfg_guard(*this);
  config_.ch_l_on = l_on;
  config_.ch_r_on = r_on;
  markDirtyAudio();
}

LedRgb ConfigManager::defaultLedProtoColor(LedProtoSlot slot) {
  const size_t idx = static_cast<size_t>(slot);
  if (idx >= static_cast<size_t>(LedProtoSlot::kCount)) return kDefaultLedProtoColors[3];
  return kDefaultLedProtoColors[idx];
}

LedRgb ConfigManager::getLedProtoColor(LedProtoSlot slot) const {
  CfgGuard cfg_guard(*this);
  const size_t idx = static_cast<size_t>(slot);
  if (idx >= static_cast<size_t>(LedProtoSlot::kCount)) return kDefaultLedProtoColors[3];
  return config_.led_proto_colors[idx];
}

void ConfigManager::setLed(uint8_t r, uint8_t g, uint8_t b, uint8_t brightness) {
  CfgGuard cfg_guard(*this);
  config_.led_r = r;
  config_.led_g = g;
  config_.led_b = b;
  config_.led_bri = brightness > 100 ? 100 : brightness;
  config_.led_user = true;
  markDirtyAudio();
}

void ConfigManager::setLedSteering(LedColorMode mode, LedPattern pattern,
                                   uint8_t r, uint8_t g, uint8_t b, uint8_t brightness) {
  CfgGuard cfg_guard(*this);
  config_.led_color_mode = mode;
  config_.led_pattern = pattern;
  config_.led_r = r;
  config_.led_g = g;
  config_.led_b = b;
  config_.led_bri = brightness > 100 ? 100 : brightness;
  config_.led_user = true;
  markDirtyAudio();
}

void ConfigManager::setLedProtoColor(LedProtoSlot slot, LedRgb rgb) {
  CfgGuard cfg_guard(*this);
  const size_t idx = static_cast<size_t>(slot);
  if (idx >= static_cast<size_t>(LedProtoSlot::kCount)) return;
  config_.led_proto_colors[idx] = rgb;
  config_.led_user = true;
  markDirtyAudio();
}

void ConfigManager::resetLedProtoColors() {
  CfgGuard cfg_guard(*this);
  memcpy(config_.led_proto_colors, kDefaultLedProtoColors, sizeof(config_.led_proto_colors));
  markDirtyAudio();
}

// ---- Preset (legacy) ------------------------------------------------------

void ConfigManager::setPresetId(uint8_t id) {
  CfgGuard cfg_guard(*this);
  if (id >= NUM_FIXED_PRESETS + NUM_CUSTOM_SLOTS) return;
  config_.preset_id = id;
  markDirtyEq();
}

void ConfigManager::getEQGains(int8_t out[EQ_BANDS]) const {
  CfgGuard cfg_guard(*this);
  for (size_t i = 0; i < EQ_BANDS; i++) out[i] = config_.eq_gains[i];
}

void ConfigManager::setEQGains(const int8_t gains[EQ_BANDS]) {
  CfgGuard cfg_guard(*this);
  for (size_t i = 0; i < EQ_BANDS; i++) {
    int8_t g = gains[i];
    if (g < EQ_GAIN_MIN) g = EQ_GAIN_MIN;
    if (g > EQ_GAIN_MAX) g = EQ_GAIN_MAX;
    config_.eq_gains[i] = g;
  }
  markDirtyEq();
}

// ---- Parametric EQ --------------------------------------------------------

static float clampf(float v, float lo, float hi) {
  if (v < lo) return lo;
  if (v > hi) return hi;
  return v;
}

static void clampBand(ParametricBand& b) {
  b.freq_hz = clampf(b.freq_hz, 20.0f, 20000.0f);
  b.gain_db = clampf(b.gain_db, -18.0f, 18.0f);
  const float q_hi = (b.type == geelen::EqFilterType::Notch) ? 100.0f : 10.0f;
  b.q = clampf(b.q, 0.1f, q_hi);
  if (b.slope_db_oct != 6 && b.slope_db_oct != 12 && b.slope_db_oct != 24) b.slope_db_oct = 12;
  const uint8_t t = (uint8_t)b.type;
  if (t > (uint8_t)geelen::EqFilterType::HighPass) b.type = geelen::EqFilterType::Bell;
}

void ConfigManager::getEqBands(ParametricBand out[PARAMETRIC_BANDS]) const {
  CfgGuard cfg_guard(*this);
  for (size_t i = 0; i < PARAMETRIC_BANDS; ++i) out[i] = config_.eq_bands[i];
}
void ConfigManager::setEqBands(const ParametricBand bands[PARAMETRIC_BANDS]) {
  CfgGuard cfg_guard(*this);
  for (size_t i = 0; i < PARAMETRIC_BANDS; ++i) {
    config_.eq_bands[i] = bands[i];
    clampBand(config_.eq_bands[i]);
  }
  if (config_.eq_ch_mode == EqChannelMode::Ganged) {
    memcpy(config_.eq_bands_r, config_.eq_bands, sizeof(config_.eq_bands_r));
  }
  config_.eq_active_slot = 0xFF;
  markDirtyEq();
}
void ConfigManager::getEqBandsR(ParametricBand out[PARAMETRIC_BANDS]) const {
  CfgGuard cfg_guard(*this);
  for (size_t i = 0; i < PARAMETRIC_BANDS; ++i) out[i] = config_.eq_bands_r[i];
}
void ConfigManager::setEqBandsR(const ParametricBand bands[PARAMETRIC_BANDS]) {
  CfgGuard cfg_guard(*this);
  for (size_t i = 0; i < PARAMETRIC_BANDS; ++i) {
    config_.eq_bands_r[i] = bands[i];
    clampBand(config_.eq_bands_r[i]);
  }
  if (config_.eq_ch_mode == EqChannelMode::Ganged) {
    memcpy(config_.eq_bands, config_.eq_bands_r, sizeof(config_.eq_bands));
  }
  config_.eq_active_slot = 0xFF;
  markDirtyEq();
}
void ConfigManager::setEqChannelMode(EqChannelMode m) {
  CfgGuard cfg_guard(*this);
#if !HAL_HAS_HW_PEQ
  m = EqChannelMode::Ganged;
#endif
  if (m == EqChannelMode::Ganged) {
    memcpy(config_.eq_bands_r, config_.eq_bands, sizeof(config_.eq_bands_r));
  }
  config_.eq_ch_mode = m;
  markDirtyEq();
}
void ConfigManager::setEqEnabled(bool on) {
  CfgGuard cfg_guard(*this);
  config_.eq_on = on;
  markDirtyEq();
}
void ConfigManager::setEqActiveSlot(uint8_t slot) {
  CfgGuard cfg_guard(*this);
  config_.eq_active_slot = slot;
  markDirtyEq();
}
void ConfigManager::setEqActiveBands(uint8_t n) {
  CfgGuard cfg_guard(*this);
  config_.eq_active_bands = clampEqActiveBands(n);
  markDirtyEq();
}

void ConfigManager::setHeadroom(HeadroomMode mode, float manual_db) {
  CfgGuard cfg_guard(*this);
  config_.eq_hr_mode = mode;
  if (manual_db > 0.0f) manual_db = 0.0f;
  if (manual_db < -60.0f) manual_db = -60.0f;
  config_.eq_hr_manual_db = manual_db;
  markDirtyEq();
}

// ---- Audio source / Snapcast / WiFi --------------------------------------

void ConfigManager::setAudioSource(AudioSource s) {
  CfgGuard cfg_guard(*this);
#if CONFIG_BT_ENABLED
  constexpr AudioSource kFallbackSource = AudioSource::Bluetooth;
#else
  constexpr AudioSource kFallbackSource = AudioSource::Network;
  if (s == AudioSource::Bluetooth) s = kFallbackSource;
#endif
#if !HAL_HAS_USB_AUDIO
  if (s == AudioSource::Usb) s = kFallbackSource;
#endif
#if !HAL_HAS_AIRPLAY
  if (s == AudioSource::AirPlay) s = kFallbackSource;
#endif
#if !HAL_HAS_SPOTIFY
  if (s == AudioSource::Spotify) s = kFallbackSource;
#endif
  audio_source_ = s;
  markDirtyNet();
}

bool ConfigManager::getSnapcastHost(char* out, size_t max_len) const {
  CfgGuard cfg_guard(*this);
  if (!out || max_len == 0) return false;
  strncpy(out, snapcast_host_, max_len - 1);
  out[max_len - 1] = '\0';
  return true;
}

void ConfigManager::setSnapcastHost(const char* host) {
  CfgGuard cfg_guard(*this);
  if (!host) return;
  strncpy(snapcast_host_, host, SNAPCAST_HOST_MAX - 1);
  snapcast_host_[SNAPCAST_HOST_MAX - 1] = '\0';
  markDirtyNet();
}

void ConfigManager::setSnapcastPort(uint16_t port) {
  CfgGuard cfg_guard(*this);
  snapcast_port_ = port;
  markDirtyNet();
}

bool ConfigManager::getWifiSsid(char* out, size_t max_len) const {
  CfgGuard cfg_guard(*this);
  if (!out || max_len == 0) return false;
  strncpy(out, wifi_ssid_, max_len - 1);
  out[max_len - 1] = '\0';
  return true;
}

void ConfigManager::setWifiSsid(const char* ssid) {
  CfgGuard cfg_guard(*this);
  if (!ssid) return;
  strncpy(wifi_ssid_, ssid, WIFI_SSID_MAX - 1);
  wifi_ssid_[WIFI_SSID_MAX - 1] = '\0';
  markDirtyNet();
}

bool ConfigManager::getWifiPass(char* out, size_t max_len) const {
  CfgGuard cfg_guard(*this);
  if (!out || max_len == 0) return false;
  strncpy(out, wifi_pass_, max_len - 1);
  out[max_len - 1] = '\0';
  return true;
}

void ConfigManager::setWifiPass(const char* pass) {
  CfgGuard cfg_guard(*this);
  if (!pass) return;
  strncpy(wifi_pass_, pass, WIFI_PASS_MAX - 1);
  wifi_pass_[WIFI_PASS_MAX - 1] = '\0';
  markDirtyNet();
}

void ConfigManager::setWifiEverConnectedOk(bool ok) {
  CfgGuard cfg_guard(*this);
  wifi_ever_ok_ = ok;
  wifi_ever_flag_present_ = true;
  markDirtyNet();
}

// ---- Device name / DLNA ---------------------------------------------------

bool ConfigManager::getDeviceName(char* out, size_t max_len) const {
  CfgGuard cfg_guard(*this);
  if (!out || max_len == 0) return false;
  strncpy(out, config_.dev_name, max_len - 1);
  out[max_len - 1] = '\0';
  return true;
}

void ConfigManager::setDeviceName(const char* name) {
  CfgGuard cfg_guard(*this);
  if (!name) return;
  strncpy(config_.dev_name, name, DEV_NAME_MAX - 1);
  config_.dev_name[DEV_NAME_MAX - 1] = '\0';
  markDirtyNet();
}

bool ConfigManager::getHostname(char* out, size_t max_len) const {
  CfgGuard cfg_guard(*this);
  if (!out || max_len == 0) return false;
  if (hostname_[0]) {
    strncpy(out, hostname_, max_len - 1);
    out[max_len - 1] = '\0';
    return true;
  }
  return identitySlugHostname(config_.dev_name, out, max_len);
}

bool ConfigManager::setHostname(const char* hostname) {
  CfgGuard cfg_guard(*this);
  if (!hostname || !hostname[0]) {
    hostname_[0] = '\0';
    markDirtyNet();
    return true;
  }
  char norm[HOSTNAME_MAX];
  if (!identityNormalizeHostname(hostname, norm, sizeof(norm))) return false;
  strncpy(hostname_, norm, HOSTNAME_MAX - 1);
  hostname_[HOSTNAME_MAX - 1] = '\0';
  markDirtyNet();
  return true;
}

bool ConfigManager::getStaMacOverride(uint8_t out[6]) const {
  CfgGuard cfg_guard(*this);
  if (!sta_mac_set_ || !out) return false;
  memcpy(out, sta_mac_, 6);
  return true;
}

bool ConfigManager::getBtMacOverride(uint8_t out[6]) const {
  CfgGuard cfg_guard(*this);
  if (!bt_mac_set_ || !out) return false;
  memcpy(out, bt_mac_, 6);
  return true;
}

bool ConfigManager::setStaMacOverride(const uint8_t mac[6]) {
  CfgGuard cfg_guard(*this);
  if (!mac) return false;
  uint8_t tmp[6];
  memcpy(tmp, mac, 6);
  if (!identitySanitizeCustomMac(tmp)) return false;
  memcpy(sta_mac_, tmp, 6);
  sta_mac_set_ = true;
  markDirtyNet();
  return true;
}

bool ConfigManager::setBtMacOverride(const uint8_t mac[6]) {
  CfgGuard cfg_guard(*this);
  if (!mac) return false;
  uint8_t tmp[6];
  memcpy(tmp, mac, 6);
  if (!identitySanitizeCustomMac(tmp)) return false;
  memcpy(bt_mac_, tmp, 6);
  bt_mac_set_ = true;
  markDirtyNet();
  return true;
}

void ConfigManager::clearStaMacOverride() {
  CfgGuard cfg_guard(*this);
  sta_mac_set_ = false;
  memset(sta_mac_, 0, sizeof(sta_mac_));
  markDirtyNet();
}

void ConfigManager::clearBtMacOverride() {
  CfgGuard cfg_guard(*this);
  bt_mac_set_ = false;
  memset(bt_mac_, 0, sizeof(bt_mac_));
  markDirtyNet();
}

void ConfigManager::setDlnaEnabled(bool on) {
  CfgGuard cfg_guard(*this);
  config_.dlna_on = on;
  markDirtyNet();
}

void ConfigManager::setAutoSwitchEnabled(bool on) {
  CfgGuard cfg_guard(*this);
  config_.auto_switch_enabled = on;
  markDirtyNet();
}

void ConfigManager::setUsbAutoSwitchEnabled(bool on) {
  CfgGuard cfg_guard(*this);
  config_.usb_auto_switch = on;
  markDirtyNet();
}

void ConfigManager::setArbMixAirPlay(bool on) {
  CfgGuard cfg_guard(*this);
  config_.arb_mix_airplay = on;
  markDirtyNet();
}

void ConfigManager::setArbMixDlna(bool on) {
  CfgGuard cfg_guard(*this);
  config_.arb_mix_dlna = on;
  markDirtyNet();
}

void ConfigManager::setArbMixSpotify(bool on) {
  CfgGuard cfg_guard(*this);
  config_.arb_mix_spotify = on;
  markDirtyNet();
}

void ConfigManager::setArbMixSnap(bool on) {
  CfgGuard cfg_guard(*this);
  config_.arb_mix_snap = on;
  markDirtyNet();
}

void ConfigManager::setVoiceFeedbackEnabled(bool on) {
  CfgGuard cfg_guard(*this);
  config_.voice_feedback = on;
  markDirtyNet();
}

void ConfigManager::setAudioStatsLogEnabled(bool on) {
  CfgGuard cfg_guard(*this);
  config_.audio_stats_log = on;
  markDirtyNet();
}

void ConfigManager::setUartLogsEnabled(bool on) {
  CfgGuard cfg_guard(*this);
  config_.uart_logs = on;
  markDirtyNet();
}

void ConfigManager::setKnobLogsEnabled(bool on) {
  CfgGuard cfg_guard(*this);
  config_.knob_logs = on;
  markDirtyNet();
}

bool ConfigManager::getBtPin(char* out, size_t max_len) const {
  CfgGuard cfg_guard(*this);
  if (!out || max_len == 0) return false;
  strncpy(out, bt_pin_[0] ? bt_pin_ : "1234", max_len - 1);
  out[max_len - 1] = '\0';
  return true;
}

bool ConfigManager::setBtPin(const char* pin) {
  CfgGuard cfg_guard(*this);
  if (!pin || strlen(pin) != 4) return false;
  for (int i = 0; i < 4; ++i) {
    if (pin[i] < '0' || pin[i] > '9') return false;
  }
  memcpy(bt_pin_, pin, 4);
  bt_pin_[4] = '\0';
  markDirtyNet();
  return true;
}

bool ConfigManager::consumeBtWipeBonds() {
  CfgGuard cfg_guard(*this);
  if (!bt_wipe_bonds_) return false;
  bt_wipe_bonds_ = false;
  markDirtyNet();
  save();
  return true;
}

void ConfigManager::requestBtWipeBonds() {
  CfgGuard cfg_guard(*this);
  bt_wipe_bonds_ = true;
  markDirtyNet();
}

void ConfigManager::setWifiPsMode(WifiPsMode mode) {
  CfgGuard cfg_guard(*this);
  if (config_.wifi_ps == mode) return;
  config_.wifi_ps = mode;
  markDirtyNet();
}

void ConfigManager::setWifiApAutoReconnect(bool enabled) {
  CfgGuard cfg_guard(*this);
  if (config_.wifi_ap_auto_reconnect == enabled) return;
  config_.wifi_ap_auto_reconnect = enabled;
  markDirtyNet();
}

// ---- Reset scopes ---------------------------------------------------------

static void nvsErase(const char* key) {
  nvs_handle_t h;
  if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) return;
  (void)nvs_erase_key(h, key);
  (void)nvs_commit(h);
  nvs_close(h);
}

static void deleteSpiffsEqPresets() {
  for (size_t i = 0; i < PRESET_SLOT_COUNT; ++i) {
    char p[64];
    snprintf(p, sizeof(p), "%s/pref_%u.bin", PRESETS_DIR, (unsigned)i);
    (void)remove(p);
  }
}

void ConfigManager::factoryReset() {
  CfgGuard cfg_guard(*this);
  loadDefaults();
  nvs_handle_t h;
  if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &h) == ESP_OK) {
    (void)nvs_erase_all(h);
    (void)nvs_commit(h);
    nvs_close(h);
  }
  deleteSpiffsEqPresets();
  requestBtWipeBonds();
  markDirtyAll();
  save();
}

void ConfigManager::resetWifi() {
  CfgGuard cfg_guard(*this);
  wifi_ssid_[0] = '\0';
  wifi_pass_[0] = '\0';
  wifi_ever_ok_ = false;
  wifi_ever_flag_present_ = true;  // persist the "never verified" marker
  config_.wifi_ps = WifiPsMode::None;
  config_.wifi_ap_auto_reconnect = true;
  nvsErase(NVS_KEY_WIFI_SSID);
  nvsErase(NVS_KEY_WIFI_PASS);
  nvsErase(NVS_KEY_WIFI_EVER);
  nvsErase(NVS_KEY_WIFI_PS);
  nvsErase(NVS_KEY_WIFI_AP_REC);
  markDirtyNet();
  save();
}

void ConfigManager::resetBluetoothPairings() {
  CfgGuard cfg_guard(*this);
  requestBtWipeBonds();
  save();
}

void ConfigManager::resetSnapcast() {
  CfgGuard cfg_guard(*this);
  snapcast_host_[0] = '\0';
  snapcast_port_ = SNAPCAST_PORT_DEFAULT;
  nvsErase(NVS_KEY_SNAP_HOST);
  nvsErase(NVS_KEY_SNAP_PORT);
  markDirtyNet();
  save();
}

void ConfigManager::resetDlna() {
  CfgGuard cfg_guard(*this);
  config_.dlna_on = false;
  nvsErase(NVS_KEY_DLNA_ON);
  markDirtyNet();
  save();
}

void ConfigManager::resetEq() {
  CfgGuard cfg_guard(*this);
  loadDefaultEqBands(config_.eq_bands);
  memcpy(config_.eq_bands_r, config_.eq_bands, sizeof(config_.eq_bands_r));
  config_.eq_ch_mode = EqChannelMode::Ganged;
  config_.eq_active_bands = clampEqActiveBands((uint8_t)PARAMETRIC_BANDS);
  config_.eq_on = true;
  config_.eq_active_slot = 0xFF;
  config_.eq_hr_mode = HeadroomMode::Auto;
  config_.eq_hr_manual_db = 0.0f;
  for (size_t i = 0; i < EQ_BANDS; i++) config_.eq_gains[i] = 0;

  nvsErase(NVS_KEY_EQ_BANDS);
  nvsErase(NVS_KEY_EQ_BANDS_R);
  nvsErase(NVS_KEY_EQ_CH_MODE);
  nvsErase(NVS_KEY_EQ_ON);
  nvsErase(NVS_KEY_EQ_NB);
  nvsErase(NVS_KEY_EQ_SLOT);
  nvsErase(NVS_KEY_EQ_HR_MODE);
  nvsErase(NVS_KEY_EQ_HR_MANUAL);
  nvsErase(NVS_KEY_EQ_LEGACY);
  // Also purge legacy dual-layer keys so a factory reset doesn't leak old
  // state back through the load-time migration on next boot.
  nvsErase(NVS_KEY_LEGACY_EQ_CAL);
  nvsErase(NVS_KEY_LEGACY_EQ_CAL_ON);
  nvsErase(NVS_KEY_LEGACY_EQ_CAL_NB);
  nvsErase(NVS_KEY_LEGACY_EQ_PREF);
  nvsErase(NVS_KEY_LEGACY_EQ_PREF_ON);
  nvsErase(NVS_KEY_LEGACY_EQ_PREF_NB);
  nvsErase(NVS_KEY_LEGACY_EQ_PREF_SLOT);

  // Also clear all SPIFFS preset files so "reset presets" restores factory.
  deleteSpiffsEqPresets();

  markDirtyEq();
  save();
}

void ConfigManager::resetAudio() {
  CfgGuard cfg_guard(*this);
  config_.volume = VOLUME_DEFAULT;
  config_.vol_l = VOLUME_DEFAULT;
  config_.vol_r = VOLUME_DEFAULT;
  config_.muted = false;
  config_.volume_mode = VolumeMode::Software;
  config_.init_vol_snap = 20;
  config_.init_vol_airplay = 20;
  config_.init_vol_spotify = 20;
  config_.init_vol_dlna = 50;
  config_.arb_grace_ms = 4000;
  config_.snap_idle_sec = 1;
  config_.airplay_idle_sec = 120;
  config_.spotify_idle_sec = 5;
  config_.enc_double_click_ms = 400;
  config_.enc_hold_ms = 200;
  config_.enc_tap2_action = MediaAction::Next;
  config_.enc_tap3_action = MediaAction::Prev;
  config_.enc_tap4_action = MediaAction::Pause;
  config_.enc_step_master = 10;
  config_.enc_step_snap = 5;
  config_.enc_step_airplay = 5;
  config_.enc_step_spotify = 5;
  config_.enc_step_dlna = 5;
  config_.enc_step_usb = 10;
  config_.zero_mute_mask = kDefaultZeroMuteMask;
  config_.stereo_mode = StereoMode::Stereo;
  config_.ch_l_on = true;
  config_.ch_r_on = true;
  loadDefaultLedSteering(config_);
  markDirtyAudio();
  save();
}

bool configStartDebouncedSaveTask(ConfigManager* cfg) {
  if (!cfg) return false;
  // Stack MUST stay in internal DRAM. tick() → save() → nvs_set_* →
  // spi_flash_read with the cache disabled. A PSRAM stack panics:
  //   esp_task_stack_is_sane_cache_disabled() at cache_utils.c:127
  const BaseType_t ok = xTaskCreatePinnedToCore(
      [](void* arg) {
        auto* c = static_cast<ConfigManager*>(arg);
        for (;;) {
          vTaskDelay(pdMS_TO_TICKS(200));
          c->tick(cfgWallMs());
        }
      },
      "cfg_save", 3072, cfg, 3, nullptr, 0);
  if (ok != pdPASS) {
    ESP_LOGE(TAG, "cfg_save task create failed");
    return false;
  }
  return true;
}

}  // namespace geelen_idf
