// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Geelen Audio contributors
//
// ESP-IDF entrypoint. Pinouts and DAC control are indirected through the
// compile-time HAL under `src/hal/`, so this file compiles unchanged for
// every board variant; only the `BOARD_*` macro selects the actual pins.

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"  // xTaskCreatePinnedToCoreWithCaps
#include "esp_heap_caps.h"           // MALLOC_CAP_SPIRAM
#include "esp_log.h"
#include "driver/i2s_std.h"
#include "driver/i2s_common.h"
#include "driver/gpio.h"
#include "cJSON.h"
#include <atomic>
#include <cmath>

#include "audio_engine.h"
#include "idf_config_manager.h"
#include "idf_wifi_manager.h"
#include "idf_http_server.h"
#include "idf_snapclient.h"
#include "esp_timer.h"
#include "idf_a2dp_sink.h"
#include "idf_airplay.h"
#include "idf_spotify.h"
#include "idf_audio_arbitrator.h"
#include "idf_usb_audio.h"
#include "idf_cpu_sampler.h"
#include "idf_logs.h"
#include "idf_dlna.h"
#include "idf_mp3_streamer.h"
#include "idf_voice_feedback.h"
#include "idf_voice_cache.h"
#include "idf_test_tone.h"
#include "idf_supervisor.h"
#include "idf_state_stream.h"
#include "idf_mode_manager.h"
#include "idf_led.h"
#include "idf_encoder.h"
#include "idf_volume.h"
#include "idf_identity.h"
#include "idf_mdns.h"
#include "idf_events.h"
#include "hal/hal_board.h"
#include "hal/dac.h"

// Board-specific pinouts come from the HAL. On the Amped-WROVER these are
// identical to the pre-refactor hard-coded values (BCK=26, WS=25, DATA=22,
// AMP_EN=13, I2S_STABLE_MS=50).
static constexpr gpio_num_t PIN_I2S_WS = HAL_PIN_I2S_WS;
static constexpr gpio_num_t PIN_I2S_BCK = HAL_PIN_I2S_BCK;
static constexpr gpio_num_t PIN_I2S_DATA = HAL_PIN_I2S_DATA;
static constexpr uint32_t I2S_STABLE_MS = HAL_I2S_STABLE_MS;

static geelen::AudioEngine g_engine;
static i2s_chan_handle_t g_i2s_tx = nullptr;
static geelen_idf::ConfigManager g_cfg;
static geelen_idf::WifiManager g_wifi;
static geelen_idf::HttpServer g_http;
static geelen_idf::Snapclient g_snap;
#if CONFIG_BT_ENABLED
static geelen_idf::A2dpSink g_a2dp;
#endif

// Hook invoked by the HTTP server after POST /api/snapcast persists new
// host/port values. Drops the current socket so the snap task's retry loop
// picks up the freshly-saved config on its next iteration (< ~1 s).
// Declared weak on the caller side (idf_http_server.cpp) so that side stays
// decoupled from Snapclient.
static std::atomic<bool> g_snap_cfg_dirty{false};
static std::atomic<bool> g_snap_resume_pending{false};

extern "C" void on_snapcast_config_changed() {
  g_snap_cfg_dirty.store(true, std::memory_order_release);
  g_snap.requestDisconnect();
  geelen_idf::stateStreamMarkDirty();
}

// Hook invoked by the HTTP server after POST /api/mode persists a new
// source selection. Until the runtime source manager lands (Phase 9 wires
// DLNA on top of it), there is no clean way to stop the Snap task or
// start DLNA in-place — tasks pinned at boot stick around. A brief reboot
// is the simplest correct answer: the on-disk NVS already reflects the
// new source, so app_main picks the right task graph after restart.
//
// The reboot decision now lives inside `geelen_idf::ModeManager`, dispatched
// via `EV_MODE_CHANGE_REQUESTED` (see idf_mode_manager.cpp). This file only
// needs to expose `scheduleRestart` to other translation units.
namespace geelen_idf { void scheduleRestart(unsigned delay_ms); }

// Pull the latest per-channel volume + mute state out of NVS and push it
// into the audio engine. Invoked by idf_api after POST /api/volume and
// also called from app_main at boot so the engine starts with the saved
// values rather than its 100/100 constructor default.
static void apply_volume_from_cfg() {
  geelen_idf::volumeOnMasterChanged();
}
static void apply_channels_from_cfg() {
  g_engine.setChannels(
      g_cfg.getChannelLOn(),
      g_cfg.getChannelROn(),
      g_cfg.getStereoMode() == geelen_idf::StereoMode::Mono);
  ESP_LOGI("geelen", "channels L=%d R=%d mono=%d",
           (int)g_cfg.getChannelLOn(), (int)g_cfg.getChannelROn(),
           (int)(g_cfg.getStereoMode() == geelen_idf::StereoMode::Mono));
  if (!g_cfg.getChannelLOn() || !g_cfg.getChannelROn()) {
    ESP_LOGW("geelen", "a speaker channel is off — Audio page L/R enables");
  }
}

extern "C" void on_volume_changed()   { apply_volume_from_cfg(); }
extern "C" void on_channels_changed() { apply_channels_from_cfg(); }
extern "C" void on_led_changed()      { geelen_idf::ledTakeoverUser(); }
extern "C" void on_audio_stats_log_changed() {
  g_engine.setStatsLogEnabled(g_cfg.getAudioStatsLogEnabled());
}
extern "C" void on_uart_logs_changed() {
  geelen_idf::logsSetUartEnabled(g_cfg.getUartLogsEnabled());
}
extern "C" void on_knob_logs_changed() {
  const bool on = g_cfg.getKnobLogsEnabled();
  geelen_idf::logsSetKnobEnabled(on);
  geelen_idf::usbAudioSetKnobLogsEnabled(on);
}

/** Called from `idf_api.cpp` appendSystemMetrics — forwards to `g_engine`. */
extern "C" void geelen_engine_read_output_meters(float* pl, float* pr, float* rl, float* rr) {
  float a, b, c, d;
  g_engine.readOutputMeters(a, b, c, d);
  if (pl) *pl = a;
  if (pr) *pr = b;
  if (rl) *rl = c;
  if (rr) *rr = d;
}

extern "C" void geelen_engine_read_stats(uint32_t* underruns, uint32_t* overflows, uint32_t* i2s_err,
                                         uint32_t* fill_frames, uint32_t* capacity_frames,
                                         uint8_t* dma_wait_pct, int* output_active) {
  uint32_t u = 0, o = 0, e = 0, fill = 0, cap = 0;
  uint8_t dma = 0;
  bool active = false;
  g_engine.readEngineStats(u, o, e, fill, cap, dma, active);
  if (underruns) *underruns = u;
  if (overflows) *overflows = o;
  if (i2s_err) *i2s_err = e;
  if (fill_frames) *fill_frames = fill;
  if (capacity_frames) *capacity_frames = cap;
  if (dma_wait_pct) *dma_wait_pct = dma;
  if (output_active) *output_active = active ? 1 : 0;
}

// Push EQ from NVS into the engine / TAS, then apply headroom.
// Louder: hardware PEQ (independent L/R banks when split). If I2C fails,
// software fallback stays ganged on the left curve — do not run two
// software cascades. Amped: one software cascade on the left/ganged curve
// (Core 1 budget; Unlink is Louder-only — see docs/eq.md).
extern "C" void geelen_eq_set_backend(const char* label);

static float peak_from_bands(const geelen::EqBand* left, const geelen::EqBand* right, uint8_t n,
                             bool split) {
  const float pL = geelen::eqPeakGainDb((float)geelen::SAMPLE_RATE, left, n);
  float pR = pL;
  if (split && right) {
    pR = geelen::eqPeakGainDb((float)geelen::SAMPLE_RATE, right, n);
  }
  return pL > pR ? pL : pR;
}

static float peak_from_cfg() {
  if (!g_cfg.getEqEnabled()) return 0.f;
  geelen_idf::ParametricBand left[geelen_idf::PARAMETRIC_BANDS];
  geelen_idf::ParametricBand right[geelen_idf::PARAMETRIC_BANDS];
  g_cfg.getEqBands(left);
  g_cfg.getEqBandsR(right);
  const uint8_t n = g_cfg.getEqActiveBands();
  const bool split = (g_cfg.getEqChannelMode() == geelen_idf::EqChannelMode::Split);
  return peak_from_bands(reinterpret_cast<const geelen::EqBand*>(left),
                         reinterpret_cast<const geelen::EqBand*>(right), n, split);
}

// In Auto mode the headroom dB equals -peak gain of the louder of L/R so
// the post-EQ signal tops out at ≤ 0 dBFS. Peak is taken from the band
// lists (not the software cascade cache) so Louder HW PEQ still pads PCM
// when the engine cascade is disabled. Manual mode applies the user's cap.
static void apply_eq_from_cfg() {
  geelen_idf::ParametricBand left[geelen_idf::PARAMETRIC_BANDS];
  geelen_idf::ParametricBand right[geelen_idf::PARAMETRIC_BANDS];
  g_cfg.getEqBands(left);
  g_cfg.getEqBandsR(right);
  const uint8_t band_count = g_cfg.getEqActiveBands();
  const bool enabled = g_cfg.getEqEnabled();
  const bool split = (g_cfg.getEqChannelMode() == geelen_idf::EqChannelMode::Split);
  const auto* eq_l = reinterpret_cast<const geelen::EqBand*>(left);
  const auto* eq_r = reinterpret_cast<const geelen::EqBand*>(right);

  bool hw_ok = false;
  if (geelen_hal::dacSupportsHwPeq()) {
    if (enabled) {
      hw_ok = geelen_hal::dacApplyPeqBandsLR(eq_l, band_count, eq_r, band_count, !split);
      if (!hw_ok) {
        ESP_LOGW("geelen",
                 "HW PEQ upload failed; falling back to software cascade (ganged L)");
        geelen_hal::dacSetHwPeqEnabled(false);
      }
    } else {
      geelen_hal::dacSetHwPeqEnabled(false);
    }
  }
  if (hw_ok) {
    g_engine.setEqCurve(eq_l, band_count, /*enabled*/ false);
    g_engine.setEqBackend(geelen::AudioEngine::EqBackend::Hardware);
    geelen_eq_set_backend("hardware");
  } else if (geelen_hal::dacSupportsHwPeq() && enabled) {
    g_engine.setEqCurve(eq_l, band_count, /*enabled*/ true);
    g_engine.setEqBackend(geelen::AudioEngine::EqBackend::Software);
    geelen_eq_set_backend("software (fallback)");
  } else if (geelen_hal::dacSupportsHwPeq()) {
    // EQ off on a HW-PEQ board: bypass both paths, report the native
    // backend (not "software") so `state.eq.backend` stays independent
    // of `enabled`.
    g_engine.setEqCurve(eq_l, band_count, /*enabled*/ false);
    g_engine.setEqBackend(geelen::AudioEngine::EqBackend::Hardware);
    geelen_eq_set_backend("hardware");
  } else {
    g_engine.setEqCurve(eq_l, band_count, enabled);
    g_engine.setEqBackend(geelen::AudioEngine::EqBackend::Software);
    geelen_eq_set_backend("software");
  }

  float db = g_cfg.getHeadroomManualDb();
  if (g_cfg.getHeadroomMode() == geelen_idf::HeadroomMode::Auto) {
    const float peak = enabled ? peak_from_bands(eq_l, eq_r, band_count, split) : 0.f;
    db = peak > 0.f ? -peak : 0.f;
  }
  g_engine.setHeadroomDb(db);
}

extern "C" void on_eq_changed() { apply_eq_from_cfg(); }

extern "C" float compute_eq_peak_db() { return peak_from_cfg(); }

static void release_i2s() {
  if (!g_i2s_tx) return;
  (void)i2s_channel_disable(g_i2s_tx);
  (void)i2s_del_channel(g_i2s_tx);
  g_i2s_tx = nullptr;
}

static void fatal_audio_halt(const char* why) {
  ESP_LOGE("geelen", "%s — treating as fatal; HTTP/Wi-Fi will not stay up without audio", why);
  geelen_hal::dacAmpEnable(false);
  release_i2s();
  geelen_idf::scheduleRestart(1500);
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(1000));
  }
}

static bool sta_has_ip() {
  const auto st = g_wifi.status();
  return st.sta_connected && st.sta_ip != 0;
}

static std::atomic<bool> g_dlna_wanted{false};

static void maybe_start_dlna() {
  if (!g_dlna_wanted.load(std::memory_order_acquire)) return;
  if (!sta_has_ip()) {
    ESP_LOGI("geelen", "DLNA deferred until STA has an IP");
    return;
  }
  if (!geelen_idf::dlna::start((httpd_handle_t)g_http.nativeHandle(), &g_cfg)) {
    ESP_LOGW("geelen", "DLNA start failed");
  }
}

namespace geelen_idf {

// POST /api/dlna uses the same STA-IP gate as boot. Dedicated DLNA mode
// still sets wanted=true even when advertise is off; EV_WIFI_UP starts
// the renderer once the STA address exists.
void dlnaSetWanted(bool wanted) {
  g_dlna_wanted.store(wanted, std::memory_order_release);
  if (wanted) {
    maybe_start_dlna();
  } else {
    dlna::stopPlayback();
    dlna::stop();
  }
}

}  // namespace geelen_idf

static void on_wifi_up_dlna(void* /*arg*/, esp_event_base_t /*base*/, int32_t /*id*/, void* /*data*/) {
  maybe_start_dlna();
}

static bool init_i2s() {
  i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  // Increase DMA buffering to tolerate bursty A2DP delivery + WiFi/BT coexist jitter.
  // Defaults (6 * 240 frames) are only ~33ms of audio at 44.1kHz stereo 16-bit.
  // Keep this moderate so BT controller can still allocate internal RAM.
  const bool usb_low_latency =
      (g_cfg.getAudioSource() == geelen_idf::AudioSource::Usb);
  if (usb_low_latency) {
    // Low-latency USB soundcard DMA (~17.4 ms: 6 * 128 frames @ 44.1 kHz); AudioEngine's PSRAM
    // ring still buffers 240-750 ms for AirPlay/Spotify/Snapcast in USB + Auto-Switch.
    chan_cfg.dma_desc_num = 6;
    chan_cfg.dma_frame_num = 128;
  } else {
    // (~185ms: 16 * 512 frames). If `i2s_channel_write` often returns ESP_ERR_TIMEOUT (263)
    // with written=0, try raising dma_desc_num / dma_frame_num (RAM tradeoff) or check
    // Wi-Fi/BT coexistence and core pinning — see audio_task vs other high-priority work.
    chan_cfg.dma_desc_num = 16;
    chan_cfg.dma_frame_num = 512;
  }
  g_engine.setDmaLatencyMs((uint32_t)(((uint64_t)chan_cfg.dma_desc_num *
                                       (uint64_t)chan_cfg.dma_frame_num * 1000ULL) /
                                      (uint64_t)geelen::SAMPLE_RATE));
  // When the engine stops writing (source went idle, Snapcast stream dropped,
  // A2DP paused) the DMA descriptors must NOT keep looping their last
  // contents — that's what caused the "sine wave that won't stop until the
  // device is unplugged" bug. With auto_clear=true, the driver zero-fills
  // the DMA buffers on TX underrun so the amp goes silent automatically.
  chan_cfg.auto_clear = true;
  if (i2s_new_channel(&chan_cfg, &g_i2s_tx, nullptr) != ESP_OK) {
    g_i2s_tx = nullptr;
    return false;
  }

  i2s_std_clk_config_t clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(geelen::SAMPLE_RATE);
  // Force APLL for accurate audio clocks on ESP32. If the I2S clock runs slow, audio
  // pitch drops and the ring buffer will overflow (producer faster than consumer).
  // The S3 does not expose an APLL for I2S (only PLL_F160M/XTAL); use the default
  // clock source there — the S3 PLL is already tight enough for the ring drift math
  // the AudioEngine does.
#if SOC_I2S_SUPPORTS_APLL
  clk_cfg.clk_src = I2S_CLK_SRC_APLL;
#endif
  clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;

  i2s_std_config_t std_cfg = {
    .clk_cfg = clk_cfg,
    .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
    .gpio_cfg = {
      .mclk = I2S_GPIO_UNUSED,
      .bclk = PIN_I2S_BCK,
      .ws = PIN_I2S_WS,
      .dout = PIN_I2S_DATA,
      .din = I2S_GPIO_UNUSED,
      .invert_flags = {
        .mclk_inv = false,
        .bclk_inv = false,
        .ws_inv = false,
      },
    },
  };

  if (i2s_channel_init_std_mode(g_i2s_tx, &std_cfg) != ESP_OK) {
    release_i2s();
    return false;
  }
  if (i2s_channel_enable(g_i2s_tx) != ESP_OK) {
    release_i2s();
    return false;
  }
  return true;
}

static void amp_enable_after_i2s_stable() {
  // Avoid power-on pops: bring the amp up only after the I2S clock is stable.
  // The DAC HAL owns the actual GPIO / TAS5825M state machine.
  vTaskDelay(pdMS_TO_TICKS(I2S_STABLE_MS));
  geelen_hal::dacAmpEnable(true);
}

/** Test tone shares the engine ring with voice prompts; start it only after boot clips finish. */
static void test_tone_after_voice_task(void*) {
  geelen_idf::voiceFeedbackWaitForBootDone(portMAX_DELAY);
  geelen_idf::testToneStart(&g_engine, &g_cfg);
  vTaskDelete(nullptr);
}

// APSTA onboarding keeps both Wi-Fi stacks resident; starting Bluedroid
// immediately can exhaust the BT OSI timer pool (osi_alarm_new err 0x101).
// We wait out the worst of boot/Wi-Fi churn, then start A2DP so users who
// never fix Wi-Fi can still pair for audio.
#if CONFIG_BT_ENABLED
static constexpr int kBtDeferPollMs = 500;
// 6 * 500 ms = 3 s settle after AP is up. Do not start Bluedroid in the
// same tick as the AP (osi_alarm OOM); do not wait a full minute either.
static constexpr int kBtDeferMaxPolls = 6;

static const char* a2dp_name_from_cfg() {
  static char name[geelen_idf::DEV_NAME_MAX];
  g_cfg.getDeviceName(name, sizeof(name));
  return name[0] ? name : geelen_idf::kDefaultDeviceName;
}

static void deferred_a2dp_start_task(void*) {
  for (int i = 0; i < kBtDeferMaxPolls && g_wifi.isApOnly(); ++i) {
    vTaskDelay(pdMS_TO_TICKS(kBtDeferPollMs));
  }
  if (!g_wifi.isApOnly()) {
    ESP_LOGI("geelen", "Wi-Fi left AP-only mode; starting Bluetooth A2DP");
  } else {
    ESP_LOGW(
        "geelen",
        "Wi-Fi still in captive AP after %u s — starting Bluetooth anyway "
        "(pair for audio without fixing Wi-Fi)",
        (unsigned)((kBtDeferMaxPolls * kBtDeferPollMs) / 1000));
  }
  a2dpSetConfig(&g_cfg);
  g_a2dp.begin(a2dp_name_from_cfg());
  vTaskDelete(nullptr);
}
#endif  // CONFIG_BT_ENABLED

static void audio_task(void*) {
  // Steady playback: process() blocks in i2s_channel_write (portMAX_DELAY) —
  // DMA is the pacer; we must not vTaskDelay(1) on every iteration or we'd cap
  // drain rate and starve the ring (Snap/A2DP would see overflows / Pkt dropped).
  //
  // Prefill / rebuffer / empty-ring paths return false *without* touching I2S.
  // A tight loop there would peg Core 1 at 100 % and starve BT stack tasks
  // (symptom: BT_APPL "Pkt dropped", no audible voice prompts). Yield one tick
  // only on those early returns so producers and the controller can run.
  for (;;) {
    if (!g_engine.process()) {
      vTaskDelay(1);
    }
  }
}

static void configure_uart_log_levels() {
  // Keep global default at INFO and only adjust tags we care about (avoids httpd/wifi/lwip spam).
  esp_log_level_set("*", ESP_LOG_INFO);
  esp_log_level_set("geelen", ESP_LOG_INFO);
  esp_log_level_set("wifi", ESP_LOG_WARN);
  // The "httpd" tag fires `E httpd_accept_conn: error in accept (113)` +
  // `W httpd_server: error accepting new connection` whenever a browser
  // aborts a TCP connection between select() readiness and accept() — i.e.
  // standard LAN behaviour during page reloads or SPA retry storms. Both
  // are cosmetic (errno 113 = ERR_RTE = peer already gone). We silence the
  // tag entirely; httpd_start failures and per-route errors are surfaced
  // via our own "geelen" logging in idf_http_server.cpp / idf_api.cpp.
  esp_log_level_set("httpd", ESP_LOG_NONE);
  esp_log_level_set("httpd_uri", ESP_LOG_WARN);
  esp_log_level_set("httpd_txrx", ESP_LOG_WARN);
  esp_log_level_set("httpd_parse", ESP_LOG_WARN);
  esp_log_level_set("httpd_sess", ESP_LOG_WARN);
  esp_log_level_set("esp_netif_lwip", ESP_LOG_WARN);
  esp_log_level_set("event", ESP_LOG_WARN);
  esp_log_level_set("raop", ESP_LOG_INFO);
  esp_log_level_set("raop-rtp", ESP_LOG_INFO);
  esp_log_level_set("raop-util", ESP_LOG_INFO);
  esp_log_level_set("raop-alac", ESP_LOG_INFO);
  esp_log_level_set("airplay", ESP_LOG_INFO);
  esp_log_level_set("audio_v2", ESP_LOG_NONE);
}

// PSRAM-backed cJSON allocators. Every /api/* JSON handler builds a cJSON
// tree (~1-3 KiB of small alloc bursts) and immediately serializes it to a
// string (another 0.5-2 KiB). Doing this from internal DRAM directly
// competes with WiFi RX malloc and BT controller pbufs — measured: a single
// EQ-page asset burst (parallel /api/state + /api/eq/presets +
// /api/state/stream initial frame) tipped DRAM into the `wifi:m f null` /
// `BT_APPL: Pkt dropped` cascade with audio underruns. PSRAM has 2 MiB
// free at all times so steering cJSON there is essentially free.
//
// Safety: heap_caps_malloc(MALLOC_CAP_SPIRAM) is thread-safe and reentrant
// (internal mutex), and httpd_resp_send_chunk copies caller data into
// DMA-capable pbufs — it never DMAs from PSRAM directly. cJSON is never
// invoked from ISR context in this codebase.
static void* cjson_malloc_psram(size_t sz) {
  return heap_caps_malloc(sz, MALLOC_CAP_SPIRAM);
}
static void cjson_free_psram(void* p) {
  heap_caps_free(p);
}

extern "C" void app_main(void) {
  configure_uart_log_levels();
  // Hook the logger *before* the first INFO so the live-stream ring captures
  // the full boot log, including NVS / Wi-Fi banner lines.
  geelen_idf::logsInit();
  // Steer cJSON allocations onto PSRAM before any handler runs (also before
  // ConfigManager's NVS hydration, which builds intermediate JSON for some
  // legacy fields). Hooks are global state in cJSON's translation unit;
  // setting them once here applies to every cJSON_* call thereafter.
  {
    cJSON_Hooks hooks{};
    hooks.malloc_fn = &cjson_malloc_psram;
    hooks.free_fn = &cjson_free_psram;
    cJSON_InitHooks(&hooks);
  }
  ESP_LOGI("geelen", "Pareto Amp – ESP-IDF env boot");
  // Bring up the control-plane event loop early so any subsystem that
  // wants to post an event during init has somewhere to post it. Phase 0
  // only logs events; Phases 1–4 migrate Wi-Fi / voice / mode / state-diff
  // onto this bus. Failures are non-fatal — existing orchestration paths
  // still drive the firmware.
  if (!geelen_idf::supervisorBegin()) {
    ESP_LOGE("geelen", "supervisorBegin failed — event bus unavailable; continuing with degraded orchestration");
  }
  g_cfg.begin();
  if (geelen_idf::eventRegister(EV_WIFI_UP, &on_wifi_up_dlna, nullptr) != ESP_OK) {
    ESP_LOGW("geelen", "failed to register DLNA EV_WIFI_UP handler");
  }
  geelen_idf::logsSetUartEnabled(g_cfg.getUartLogsEnabled());
  geelen_idf::logsSetKnobEnabled(g_cfg.getKnobLogsEnabled());
  geelen_idf::usbAudioSetKnobLogsEnabled(g_cfg.getKnobLogsEnabled());
  geelen_idf::identityInit(&g_cfg);
  // Bring up the Mode Manager once the config is loaded so its log line
  // shows the persisted source. No producers are wired through it yet
  // (Phase 3 ships the FSM scaffold; later phases plug in concrete
  // `IProducer` implementations for snap / test-tone / DLNA-stream).
  geelen_idf::modeManager().begin(&g_cfg);
  geelen_idf::ledBegin(&g_cfg);
  geelen_idf::encoderBegin(&g_cfg);
  // SPIFFS is mounted by `g_cfg.begin()` — decode every voice prompt into
  // PSRAM right after, before any subsystem can ask for one. This replaces
  // the per-prompt Helix decode + streamer-singleton borrow with a small
  // read-only PCM table; see idf_voice_cache.h for the rationale.
  geelen_idf::voiceCacheInit();
  if (!geelen_idf::configStartDebouncedSaveTask(&g_cfg)) {
    ESP_LOGE("geelen", "cfg_save task failed — NVS writes only happen on explicit save()");
  }
  // Start the CPU sampler early so its calibration baseline has seconds of
  // mostly-idle time to settle before WiFi/BT/audio kick in.
  if (!geelen_idf::cpuSamplerStart()) {
    ESP_LOGW("geelen", "CPU sampler failed to start — overview CPU%% will stay at 0");
  }
  geelen_idf::mdnsBegin(&g_cfg);
  g_wifi.begin(&g_cfg);
  geelen_idf::identitySetWifi(&g_wifi);
  // Bring up the SSE broadcaster before httpd so the URI handler installed
  // by `g_http.begin` sees an initialized broadcaster and never has to
  // 503 a connecting SPA tab during the boot window.
  geelen_idf::stateStreamInit(&g_cfg);
  g_http.begin(&g_cfg, &g_wifi);

#if CONFIG_BT_ENABLED
  g_a2dp.setEngine(&g_engine);
#endif

  // Bring the DAC HAL up before the AudioEngine so any hardware PEQ backend
  // is available when `apply_eq_from_cfg` runs. On Amped this is a no-op that
  // just configures the amp-enable GPIO; on Louder it initialises I2C and the
  // TAS5825M and leaves the DAC in HI-Z until `amp_enable_after_i2s_stable`.
  if (!geelen_hal::dacInit()) {
    ESP_LOGW("geelen", "DAC HAL init failed — continuing with software audio path");
  }
  ESP_LOGI("geelen", "Board: %s (EQ max %u bands, HW PEQ %s)",
           HAL_BOARD_NAME,
           (unsigned)HAL_EQ_MAX_BANDS_ACTIVE,
           geelen_hal::dacSupportsHwPeq() ? "yes" : "no");

  if (!g_engine.begin()) {
    fatal_audio_halt("AudioEngine begin failed");
  }
  if (!init_i2s()) {
    fatal_audio_halt("I2S init failed");
  }
  g_engine.setI2SChannel((void*)g_i2s_tx);
  g_engine.setStatsLogEnabled(g_cfg.getAudioStatsLogEnabled());
  // Apply the saved audio state to the engine before the amp goes live so
  // the very first buffer played respects the user's persisted settings.
  geelen_idf::volumeInit(&g_engine, &g_cfg);
  apply_volume_from_cfg();
  apply_channels_from_cfg();
  apply_eq_from_cfg();
  amp_enable_after_i2s_stable();
  // Chip is in PLAY with host BQ RAM. Re-apply volume onto TAS 0x4C and
  // move EQ onto hardware when the DAC reports it is ready.
  apply_volume_from_cfg();
  apply_eq_from_cfg();
  geelen_hal::dacLogStatus();

  // Stack sized for: process() locals (process_buf 512 B, work[] 1 KB) +
  // ESP_LOGI vsnprintf 256 B + i2s_channel_write internal frames + FreeRTOS
  // overhead. 4 KB was the historical value but left zero margin once voice
  // prompts started feeding the engine; 6 KB adds headroom without measurable
  // RAM cost. (The IirDelaySnapshot rollback that used to cost ~1.5 KB is gone.)
  // NOTE: stack stays in internal DRAM. PSRAM stack was attempted to free
  // ~6 KiB DRAM but the runtime heap actually got *more* fragmented (the
  // saved DRAM was eaten back by BT host + LwIP small allocs), so the move
  // didn't translate into useful headroom. Audio task perf is also more
  // sensitive to stack-access latency than other tasks; keep it internal.
  if (xTaskCreatePinnedToCore(audio_task, "audio", 6144, nullptr, 20, nullptr, 1) != pdPASS) {
    fatal_audio_halt("audio task create failed");
  }

  geelen_idf::mp3::streamer()->setEngine(&g_engine);
  geelen_idf::voiceFeedbackSetContext(&g_cfg, &g_wifi, &g_engine);
  // Schedules the boot prompts and spawns the voice task. PCM comes
  // straight from `voiceCacheInit()` — the prior 3.5 s "boot settle" wait
  // existed only to let the Helix decoder + MP3 streamer race finish
  // before the first prompt; with the cache there is nothing to race.
  // audio_task is already running so the engine can drain boot clips.
  geelen_idf::voiceFeedbackScheduleBoot();

  const geelen_idf::AudioSource src = g_cfg.getAudioSource();
  ESP_LOGI("geelen", "Selected source: %u", (unsigned)src);

  // Native DLNA renderer. Dedicated DLNA mode always starts the renderer.
  // `dlna_on` is the "advertise while in other modes" switch. Snap/USB
  // auto-switch can also start it when the mixer includes DLNA.
  // SSDP LOCATION needs a real STA address, so start is gated on EV_WIFI_UP
  // (and on the current STA IP if it is already acquired).
#if HAL_HAS_AIRPLAY || HAL_HAS_SPOTIFY
  const bool usb_autoswitch =
      HAL_HAS_USB_AUDIO && (src == geelen_idf::AudioSource::Usb) && g_cfg.getUsbAutoSwitchEnabled();
  const bool arb_mode = (src == geelen_idf::AudioSource::Network) || usb_autoswitch;
  const bool auto_dlna =
      (((src == geelen_idf::AudioSource::Network) && g_cfg.getAutoSwitchEnabled()) || usb_autoswitch) &&
      g_cfg.getArbMixDlna();
#else
  const bool usb_autoswitch = false;
  const bool arb_mode = false;
  const bool auto_dlna = false;
#endif
  if ((src == geelen_idf::AudioSource::Dlna ||
       (!arb_mode && g_cfg.getDlnaEnabled()) || auto_dlna) &&
      src != geelen_idf::AudioSource::TestTone) {
    g_dlna_wanted.store(true, std::memory_order_release);
    maybe_start_dlna();
  }

  // Start BT Classic A2DP sink only when BT is selected. Defer if we are
  // still in captive APSTA onboarding — see deferred_a2dp_start_task.
#if CONFIG_BT_ENABLED
  if (src == geelen_idf::AudioSource::Bluetooth) {
    geelen_idf::a2dpSetConfig(&g_cfg);
    if (!g_wifi.isApOnly()) {
      g_a2dp.begin(a2dp_name_from_cfg());
    } else {
      ESP_LOGW("geelen",
               "AP-only Wi-Fi onboarding: deferring Bluetooth ~%u s (or until STA "
               "gets an IP) to avoid Bluedroid init OOM; then A2DP starts anyway",
               (unsigned)((kBtDeferMaxPolls * kBtDeferPollMs) / 1000));
      if (xTaskCreate(deferred_a2dp_start_task, "bt_defer", 4096, nullptr, 5, nullptr) != pdPASS) {
        ESP_LOGE("geelen", "bt_defer task create failed — starting Bluetooth immediately");
        g_a2dp.begin(a2dp_name_from_cfg());
      }
    }
  }
#else
  if (src == geelen_idf::AudioSource::Bluetooth) {
    ESP_LOGW("geelen", "Bluetooth source selected but BT is disabled in sdkconfig — ignoring");
  }
#endif

#if HAL_HAS_USB_AUDIO
  if (src == geelen_idf::AudioSource::Usb) {
    char usb_name[geelen_idf::DEV_NAME_MAX];
    g_cfg.getDeviceName(usb_name, sizeof(usb_name));
    if (!geelen_idf::usbAudioBegin(&g_engine, &g_cfg, usb_name[0] ? usb_name : geelen_idf::kDefaultDeviceName)) {
      ESP_LOGW("geelen", "USB audio gadget failed to start");
    }
  }
#else
  if (src == geelen_idf::AudioSource::Usb) {
    ESP_LOGW("geelen", "USB audio source selected but HAL_HAS_USB_AUDIO=0 — ignoring");
  }
#endif

  // (Historical) Phase 2 made the eager `mp3::streamer()->ensureTaskNow()`
  // here obsolete: voice prompts no longer go through the MP3 streamer
  // (they're PCM-cached at boot — see idf_voice_cache), so the only
  // remaining caller is DLNA SOAP `Play`, which is initiated by an
  // external UPnP request and can afford the lazy 20 KiB allocation.
  //
  // Skipping the eager spawn frees the dlna-mp3 task's 8 KiB stack +
  // 12.5 KiB Helix in/out buffers (= 20 KiB internal DRAM) for the
  // entire lifetime of the boot when DLNA isn't used. That headroom
  // is what keeps WiFi RX malloc and httpd workers happy under
  // sustained BT playback (without it, runtime DRAM steady-states at
  // ~8 KiB free / ~3.5 KiB largest, and any TCP burst to httpd RSTs
  // mid-handler with `wifi:m f null` warnings).
  //
  // The task is now created on demand inside `mp3::Streamer::playFile`
  // via `ensureTaskNow()` — same call path, just deferred until first
  // DLNA Play. See idf_mp3_streamer.cpp for the lazy-spawn site.

  char host[geelen_idf::SNAPCAST_HOST_MAX] = {0};
  g_cfg.getSnapcastHost(host, sizeof(host));
  const bool snap_on = host[0] != '\0';

  const auto start_arb_and_snap = [&](geelen_idf::ArbOwner def_owner) {
#if HAL_HAS_AIRPLAY || HAL_HAS_SPOTIFY
    geelen_idf::ArbHooks arb_hooks{};
    if (def_owner == geelen_idf::ArbOwner::Snapclient) {
      arb_hooks.stop_snapclient = []() { g_snap.requestDisconnect(); };
    }
    arb_hooks.on_snapclient_resumed = []() {
      g_snap_resume_pending.store(true, std::memory_order_release);
      if (geelen_idf::snapclientIsConnected()) {
        geelen_idf::snapclientRequestPresencePost(true);
      }
    };
    arb_hooks.stop_airplay_session = &geelen_idf::airplayStopSession;
    arb_hooks.set_airplay_enabled = &geelen_idf::airplaySetEnabled;
    arb_hooks.stop_dlna_playback = &geelen_idf::dlna::stopPlayback;
    arb_hooks.set_dlna_enabled = [](bool en) {
      if (en) {
        g_dlna_wanted.store(true, std::memory_order_release);
        maybe_start_dlna();
      } else {
        g_dlna_wanted.store(false, std::memory_order_release);
        geelen_idf::dlna::stopPlayback();
        geelen_idf::dlna::stop();
      }
    };
    arb_hooks.stop_spotify_session = &geelen_idf::spotifyStopSession;
    arb_hooks.set_spotify_enabled = &geelen_idf::spotifySetEnabled;
    arb_hooks.restore_local_volume = []() { geelen_idf::volumeOnOwnerRestored(); };
    geelen_idf::arbitrator().init(&g_engine, &g_cfg, arb_hooks, def_owner);
    geelen_idf::volumeOnSettingsChanged();
#if HAL_HAS_AIRPLAY
    if (!geelen_idf::airplayStart(&g_engine, &g_cfg)) {
      ESP_LOGW("geelen", "AirPlay background listener failed to start");
    }
#endif
#if HAL_HAS_SPOTIFY
    if (!geelen_idf::spotifyStart(&g_engine, &g_cfg)) {
      ESP_LOGW("geelen", "Spotify Connect background listener failed to start");
    }
#endif
#endif
    if (snap_on) {
      ESP_LOGI("geelen", "Snapclient loop starting -> %s:%u (default=%s)", host,
               (unsigned)g_cfg.getSnapcastPort(),
               def_owner == geelen_idf::ArbOwner::Usb ? "usb" : "snapclient");
    } else {
      ESP_LOGW("geelen",
               "Snapcast host not configured yet; the snap task will idle until "
               "one is saved via POST /api/snapcast (or the Snapcast section of the Web UI).");
    }
    g_snap.setEngine(&g_engine);
    g_snap.setConfig(&g_cfg);
    g_snap.setSilenceArbitration(def_owner == geelen_idf::ArbOwner::Usb);

    if (xTaskCreatePinnedToCore(
        [](void*) {
          char h[geelen_idf::SNAPCAST_HOST_MAX];
          bool was_connected = false;
          int64_t last_disconnect_ms = 0;
          int64_t last_presence_verify_ms = 0;
          while (true) {
            if (g_snap_cfg_dirty.exchange(false, std::memory_order_acq_rel)) {
              g_snap.disconnect();
              was_connected = false;
              last_disconnect_ms = 0;
              geelen_idf::stateStreamMarkDirty();
            }
            if (geelen_idf::arbitrator().isSnapclientPaused()) {
              if (g_snap.isConnected()) {
                g_snap.disconnect();
              }
              if (was_connected) {
                was_connected = false;
                last_disconnect_ms = esp_timer_get_time() / 1000LL;
                geelen_idf::stateStreamMarkDirty();
              }
              vTaskDelay(pdMS_TO_TICKS(100));
              continue;
            }
            const bool resumed = g_snap_resume_pending.exchange(false, std::memory_order_acq_rel);
            if (resumed) {
              last_disconnect_ms = 0;
            }
            if (!g_snap.isConnected()) {
              if (was_connected) {
                was_connected = false;
                last_disconnect_ms = esp_timer_get_time() / 1000LL;
                geelen_idf::stateStreamMarkDirty();
              }
              if (last_disconnect_ms != 0) {
                const int64_t now_ms = esp_timer_get_time() / 1000LL;
                if (now_ms - last_disconnect_ms < 3000) {
                  vTaskDelay(pdMS_TO_TICKS(200));
                  continue;
                }
              }
              g_cfg.getSnapcastHost(h, sizeof(h));
              if (h[0] == '\0') {
                vTaskDelay(pdMS_TO_TICKS(1000));
                continue;
              }
              const uint16_t p = g_cfg.getSnapcastPort();
              if (!g_snap.connect(h, p)) {
                last_disconnect_ms = esp_timer_get_time() / 1000LL;
                ESP_LOGW("geelen",
                         "Snap connect to %s:%u failed, retrying in 3 s", h,
                         (unsigned)p);
                vTaskDelay(pdMS_TO_TICKS(200));
                continue;
              }
              was_connected = true;
              last_presence_verify_ms = esp_timer_get_time() / 1000LL;
              geelen_idf::stateStreamMarkDirty();
              geelen_idf::snapclientRequestPresencePost(false);
            } else {
              const int64_t now_ms = esp_timer_get_time() / 1000LL;
              if (now_ms - last_presence_verify_ms >= 60000LL) {
                last_presence_verify_ms = now_ms;
                geelen_idf::snapclientRequestPresenceVerify();
              }
            }
            g_snap.tick();
          }
        },
        "snap", 4096, nullptr, 5, nullptr, 1) != pdPASS) {
      ESP_LOGE("geelen", "snap task create failed — Snapclient will not run this boot");
    }
  };

  if (src == geelen_idf::AudioSource::TestTone) {
    BaseType_t ok = xTaskCreatePinnedToCore(test_tone_after_voice_task, "tt-after-voice", 3072, nullptr,
                                            4, nullptr, 1);
    if (ok != pdPASS) {
      ESP_LOGW("geelen", "tt-after-voice task failed; starting test tone without voice wait");
      geelen_idf::testToneStart(&g_engine, &g_cfg);
    }
  } else if (src == geelen_idf::AudioSource::Network) {
    start_arb_and_snap(geelen_idf::ArbOwner::Snapclient);
  } else if (usb_autoswitch) {
    start_arb_and_snap(geelen_idf::ArbOwner::Usb);
  } else if (src == geelen_idf::AudioSource::AirPlay) {
#if CONFIG_IDF_TARGET_ESP32S3
    ESP_LOGI("geelen", "AirPlay 2 mode starting");
#else
    ESP_LOGI("geelen", "AirPlay 1 (RAOP) mode starting");
#endif
    if (!geelen_idf::airplayStart(&g_engine, &g_cfg)) {
      ESP_LOGW("geelen", "AirPlay failed to start");
    }
  } else if (src == geelen_idf::AudioSource::Spotify) {
    ESP_LOGI("geelen", "Spotify Connect mode starting");
    if (!geelen_idf::spotifyStart(&g_engine, &g_cfg)) {
      ESP_LOGW("geelen", "Spotify Connect failed to start");
    }
  }

  // No tone fallback in normal operation. When no active source is configured/running,
  // the device should stay silent (and avoid filling the PCM ring buffer).
}
