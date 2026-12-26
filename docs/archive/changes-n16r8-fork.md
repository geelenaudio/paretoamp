> Historical N16R8 community-port notes. Factory binaries named here are
> no longer in this tree. Current images:
> [GitHub Releases](https://github.com/geelenaudio/paretoamp/releases).

# Changelog — ESP32-S3-N16R8 (`oskpozn/paretoamp-S3N16R8`)

Consolidated release and implementation history for the **ESP32-S3-N16R8 (16 MB Flash / 8 MB Octal PSRAM)** fork (`amped-esp32s3-idf`), including changes merged from `CHANGES-AUTOSWITCH-DLNA-AIRPLAY.md`, `CHANGES-SPOTIFY-S3-AND-SQUEEZELITE.md`, and `CHANGES-USB-AUDIO-AUTOSWITCH.md`.

---

## `v0.2.8.1` (`main` & `feat/encoder`) — USB Underrun Fix, Snapclient Resampler, Synced Defaults & OpenWrt 2.4 GHz Tuning Guide

> **Newest / Default factory image:** [`firmware/S3N16R8-USB-Audio-Autoswitch-48k-v0.2.8.1.bin`](../firmware/S3N16R8-USB-Audio-Autoswitch-48k-v0.2.8.1.bin) (`11,665,408` bytes, SHA-256 `9D5998934132B5B7B9BBBBBB1E56604B868588CF3B54B63E68369AF466936BA5`) — see also [release-v0.2.8.1-n16r8-fork.md](release-v0.2.8.1-n16r8-fork.md) and [instrukcja-flashowania-pl.md](../instrukcja-flashowania-pl.md).

- **USB Mode Resume Stutter & `EV_USB_STOPPED` Underflow Race Fix (`idf_usb_audio.cpp`, `idf_audio_arbitrator.cpp`):**
  - Fixed a cross-core `uint64_t` underflow in `pumpTask()` where reading `now` before `s_last_pcm_us` allowed Core 0 `uacOutputCb()` updates to wrap `(now - last)` to `~1.8e19 > kIdleStopUs`, triggering bogus mid-playback `EV_USB_STOPPED`, `drainSb()`, and resampler resets (`s_pos_q16`, `s_carry_frame`). Now reads `last` (`memory_order_acquire`) before `now`, guards `now > last && xStreamBufferBytesAvailable(s_pcm_sb) == 0`, and re-verifies `last2 == last` before posting `EV_USB_STOPPED` or draining.
  - Centered `kUsbPrefillMs` at **`62 ms`** (compensating `CONFIG_FREERTOS_HZ = 100` wakeup overshoot), added an `~80 ms` EMA filter (`s_err_filt_q8`), `500 ms` start settle, `±120 ppm` normal P-cap inside `±800` frames (`±2000 ppm` emergency), `±0.5 ppm/ms` slew limit, and damped `Ki` (`128 → 16`, preserving `s_drift_int_q8` across idle pause/resume).
  - Added lightweight 1 s `[USB]` telemetry (`pkts`, `bytes`, `sz=min..max`, `gap_max`, `sb_drop`, `fill=min..max`, `ppm`, `int`) gated behind `[Audio] 1s log`.
  - Verified on `COM8` across 6 consecutive pause/resume cycles (`sz=192..192`, `gap_max=1.2–1.4 ms`, `sb_drop=0`, zero mid-playback `EV_USB_STOPPED`, zero audible stutters).

- **Out-of-the-Box Firmware Defaults Synced from Verified `COM8` Setup (`idf_config_manager.h`, `idf_config_manager.cpp`, `idf_logs.cpp`):**
  - Mode & switching: `USB` mode with `usb_auto_switch = true`, `auto_switch_enabled = true`, and all mixer protocols enabled.
  - LED WS2812: `Protocol` / `Static`, brightness `31%`, `led_user = false` (clean boot animation transition into protocol color), with updated default colors.
  - Volumes & encoder: `VOLUME_DEFAULT = 100` (`Software`), initial protocol levels Snapclient `20%`, AirPlay `20%`, Spotify `20%`, DLNA `50%`, USB host-driven (`-1`); `zero_is_mute` enabled for `Spotify` & `USB`; steps Master `10%`, USB `10%`, others `5%`; `enc_hold_ms = 200`, `enc_double_click_ms = 400`; `arb_grace_ms = 120000`, `snap_idle_sec = 1`, `airplay_idle_sec = 120`, `spotify_idle_sec = 5`.
  - EQ & logs: `eq_on = true`, `eq_hr_mode = HeadroomMode::Auto`, flat `0 dB` bands; all logs off by default (`audio_stats_log = false`, `uart_logs = false`, `knob_logs = false`, `g_uart_logs_enabled = false`).

- **USB Mode Steady-State Underrun Elimination (`idf_usb_audio.cpp`, `idf_audio_arbitrator.cpp`, `tusb_config_uac.h`):**
  - Raised `kUsbTargetFrames` from `750` (`17.0 ms`) → **`2205` (`50.0 ms`)**, `prefill` from `35` → **`70 ms`**, and `low_water` from `5` → **`3 ms`**, expanding jitter margin from `~12 ms` → **`~47 ms`** (`~67 ms` total latency including `6×128` DMA).
  - Preserved `s_drift_int_q8` across transient `AudioEngine` rebuffers (reset only by `resetResample()` on `EV_USB_STOPPED`, flush, and arbitration leave) and widened `kIntMaxQ8` from `±1500` → **`±2000 ppm`**.
  - Doubled `CFG_TUD_AUDIO_FUNC_1_EP_OUT_SW_BUF_SZ` from `16` → **`32` packets** (`~32.6 ms`, zero added steady-state latency) so Core 0 Wi-Fi/httpd bursts cannot silently drop UAC OUT packets.
  - Verified on `COM8` (`audio-oskar`): `49+ min` continuous USB playback (`2,963 s`) with **`underruns=0`, `overflows=0`, `i2s_err=0`**, followed by 1+ hour multi-protocol testing.
- **Snapclient Q16.16 Linear Rate-Trim Resampler & Bounded `EAGAIN` Retries (`idf_snapclient.h`, `idf_snapclient.cpp`):**
  - Added phase-continuous Q16.16 linear rate-trim resampling (static `.bss` scratch buffers, byte-safe `memcpy` load, zero raw frame drops) with hysteresis (`> 1.30 s` engage / `< 0.80 s` disengage, `+2000/+4000/+8000 ppm` steps) and frame-aligned silent-slice drop above `1.20 s` when `silence_arb_` is active.
  - Added bounded `EAGAIN`/`EWOULDBLOCK` retries across `ServerSettings`, payload, and `kTime` heartbeat loops, raised `checkClientPresenceOnServer` PSRAM RX buffer to `1024 B`, and added disconnect-only `ESP_LOGW` lines.
- **Default LED Protocol & Mute Colors (`idf_config_manager.cpp`, `web/pages/overview.js`):**
  - Updated defaults to Spotify `#2B9800`, AirPlay `#004BBE`, DLNA `#6300C6`, Snapclient `#C55000`, USB `#C09800`, and Muted `#C40000`.
- **OpenWrt 2.4 GHz Wi-Fi Tuning Guide (`docs/wifi_24ghz_tuning.md`, `docs/README.md`):**
  - Documented recommended OpenWrt 2.4 GHz settings (`HE20`, ch. `1/6/11`, `WMM` on, `multicast_to_unicast_all='0'`, keeping `txpower='26 dBm'`, `GTK=86400`), CLI backup/apply/rollback commands, **LuCI (Web UI) step-by-step setup**, `ping -l 1400` / `iw` diagnostics, and measured before/after results.

---

## `v0.2.8` (Merged `feat/encoder` → `main`) — Cross-OS Adaptive UAC2, Startup Stutter Fix, AirPlay `0%` Unmuted & Per-Protocol `0%` Mode Toggle

> **Previous factory image:** [`firmware/S3N16R8-USB-Audio-Autoswitch-48k-v0.2.8.bin`](../firmware/S3N16R8-USB-Audio-Autoswitch-48k-v0.2.8.bin) (`11,665,408` bytes, SHA-256 `29F39A5850BEC4E6E1FDD16D84C669282354C3823279D2F5DCF33A2893607E21`)

- **Cross-OS Adaptive UAC2 & USB Host Support (`components_s3/usb_device_uac/*`, `idf_usb_audio.*`, `idf_encoder.cpp`, `sdkconfig.usb_audio`):**
  - Switched from async feedback endpoint to **Adaptive Isochronous OUT** (`CFG_TUD_AUDIO_ENABLE_FEEDBACK_EP = 0`, `TUSB_ISO_EP_ATT_ADAPTIVE`, self-powered `2 mA` config descriptor, explicit `FRONT_LEFT | FRONT_RIGHT` channel config), resolving choppy playback and non-functional knobs on **macOS** and **iOS** while keeping **Windows** and **Android** plug-and-play.
  - Raised `CONFIG_UAC_TINYUSB_TASK_PRIORITY = 19` (Core 0, Kconfig range raised `1..20`, above `tiT` `18`) and `usb_pump` to `prio 16` (Core 1), and added a software **PI clock-drift tracker** (`err * 6 + int_ppm` inside `±250` frames) in `idf_usb_audio.cpp`.
  - Replaced closed-loop USB encoder sweeps with direct relative HID Consumer Control pulses (`usbAudioStepHidVolume()`, `usbAudioToggleHidMute()`, `10 ms` press / `16 ms` gap), keeping encoder rotation aligned across Windows, macOS, iOS, and Android, and clearing USB mute cleanly on clockwise turns (`detents > 0`).
- **USB Startup & Steady-State Stutter Elimination (`idf_main.cpp`, `tusb_config_uac.h`, `usb_device_uac.c`, `idf_usb_audio.cpp`, `idf_audio_arbitrator.cpp`):**
  - Tuned USB I2S DMA to `6 × 128` (`~17.4 ms`), raised startup prefill to **`35 ms`** (`1543` frames, leaving `~775` frames after DMA prime) and `low_water` to **`5 ms`** (`220` frames), and set steady-state `kUsbTargetFrames = 750` (`~34.4 ms` total latency with `~12 ms` steady-state jitter margin).
  - Raised `CFG_TUD_AUDIO_FUNC_1_EP_OUT_SW_BUF_SZ` to **`16` packets** (`0 ms` added latency), removed the `new_play` `3 ms` holdback burst in `tud_audio_rx_done_isr`, and moved `s_pcm_sb`/resampler/idle-engine flushes synchronously into the `EV_USB_STOPPED` transition.
- **Voice Boot Prompt Startup Stability (`idf_voice_feedback.cpp`):**
  - Raised `voice` task priority to `11` and primed `4096` frames before playback so `"Wi-Fi connected"` / mode announcements never underrun or quiet on boot.
- **AirPlay `0%` Unmuted & Per-Protocol `At 0% volume` Toggle (`idf_config_manager.*`, `idf_api.cpp`, `idf_volume.*`, `idf_airplay.cpp`, `idf_dlna.cpp`, `idf_encoder.cpp`, `web/pages/audio.js`, `web/i18n.js`):**
  - Added per-protocol `zero_is_mute` (`NVS zero_mute` bitmask, default `true` for `Spotify`, `false` for `Snapclient` / `AirPlay` / `DLNA` / `USB`; exposed on `/api/state` and `POST /api/volume/settings`) plus the **At 0% volume** (`Keep unmuted` / `Mute`) pill toggle at the end of every protocol block in **Audio**.
  - Updated `idf_airplay.cpp` (`cb_set_volume_db`, `airplaySetRemoteVolumePct`, `s_pushing_local_vol`) so incoming iOS/macOS/AirMusic `0%` (`-30 dB` / `-144 dB`) obeys the toggle (`Keep unmuted` by default, no false red LED or echo mute lock), while `0% = Mute` triggers mute/red LED/`MuteWait` consistently from remote clients, Web UI slider, and EC11 encoder and unmutes cleanly when stepping up or clicking Unmute (`s_pre_zero_pct` / `s_zero_auto_muted`).
- **Spotify Connect Handover & `Knob / volume logs` Switch (`components/spotify/*`, `idf_spotify.cpp`, `idf_logs.*`, `usb_device_uac.*`, `idf_api.cpp`, `web/pages/logs.js`, `web/i18n.js`):**
  - Added the **Knob / volume logs** toggle (`NVS knob_log`, default `false`, `POST /api/knob-logs`, EN/PL Logs UI) gating UAC volume/mute, encoder hold log (keeping green TX LED blink), master/Spotify/AirPlay volume, and Snapclient settings logs to prevent USB knob-stepping stutter.
  - Raised `kSpotifyHighWaterFrames` from `1000 ms` to **`1800 ms`** (`79,380/88,200` frames, zero extra RAM / USB latency impact) to absorb `~1.06 s` TLS gaps across Spotify track transitions, switched `/spotify_info` to a single `Content-Type: application/json` header (`httpd_resp_set_type`), and improved `cspot` handover (`syncWithRemote()` / `Replace` / `Pause` / `isFinished()` / `decodeURI()` guards, `!remoteFrame.has_typ` partial-decode guard, and omitting synthetic `State.index` so receiver → Windows handover keeps the playlist position instead of resetting to track `0`).
  - Updated the stale `usb_pump up` startup log string in `idf_usb_audio.cpp` to `core 1, prio 16`.
- **Task & Watchdog Hardening (`idf_events.*`, `idf_supervisor.cpp`, `idf_encoder.cpp`):**
  - Raised `geelen-ev` and `encoder` stacks to **`4096 B`** in internal DRAM and excluded periodic `90 s` `EV_MDNS_ANNOUNCE` ticks from masking `on_any_event` / watchdog logs.

---

## `v0.2.7` (`feat/encoder`) — Configurable Encoder Steering, Decoupled Timers, EN/PL UI & Stability Fixes

> **Previous `feat/encoder` factory image:** `S3N16R8-USB-Audio-Autoswitch-48k-v0.2.7.bin` (`11,665,408` bytes, SHA-256 `08C3ACC3D48152054995C04ACB2D5E4FCCE04C445ABF52DA9DAB6B56D44FB54B`)

- **EC11 Encoder Steering, Timers & Track Skip ([encoder_steering.md](../encoder_steering.md), `idf_encoder.cpp`, `idf_volume.cpp`, `idf_spotify.cpp`, `idf_usb_audio.cpp`, `web/pages/audio.js`):**
  - Decoupled **Master** ceiling and per-protocol soft volumes completely (no cross-copying when switching protocols or toggling `Software` / `Hardware` Volume Mode).
  - Added symmetric **Hold override** (`>= enc_hold_ms`, default `401 ms`, configurable `150–3000 ms` in Audio UI) flipping `Software <-> Hardware Master` while held and blinking the onboard Green TX LED (`encoder: Hold override [...]` every `250 ms`).
  - Added **Double-click track skip** (`< enc_double_click_ms`, default `400 ms`, configurable `100–2000 ms`) triggering `CSPOT_NEXT` on Spotify (`spotifyNextTrack()`) and HID Consumer `Scan Next Track` (`0x00B5`) on Windows USB Audio (`usbAudioNextTrack()`).
  - Added per-target **Knob step** sliders/presets (`1% / 2% / 3% / 5% / 10% / 20% / Custom`, `1–50%`, default `3%`) for **Master**, **Snapclient**, **AirPlay**, **Spotify Connect**, and **DLNA**, plus **USB knob step** (`2%–20%` even increments, default `2%` to stay 1:1 with Windows HID).
- **Decoupled `Encoder mute to disconnect` & Per-Protocol `Stop track to disconnect` (`idf_audio_arbitrator.*`, `idf_airplay.cpp`, `idf_spotify.cpp`, `idf_snapclient.cpp`, `web/pages/audio.js`):**
  - Separated explicit mute disconnect (**Encoder mute to disconnect**, `MuteWait` `1 s – 20 m`, multi-tier slider + manual seconds input, default `4 s`) from immediate per-protocol **Stop track to disconnect** (`Snapclient` `1 s – 10 m` default `1 s`, `Spotify` `1 s – 10 m` default `1 s`, `AirPlay` `30 s – 60 m` default `Off`; removed DLNA idle timeout).
  - Fixed remote unmute from Snapserver during `MuteWait` (`cancelMuteWait` restores live volume, LED color, and `last_nonzero_ms_`) and detected Spotify app `0%` drop as `muted = true` (`s_spot_local_zero_until_us` guard) for LED + Web UI status.
- **Core 1 USB Pump Isolation & Safe Audio Switching (`idf_usb_audio.cpp`, `audio_engine.*`, `idf_snapclient.cpp`):**
  - Pinned `usb_pump` to Core 1 (`prio 12`), added monotonic flush-epoch protection (`resetFlushEpoch_`) around `AudioEngine::flush()`, enforced 4-byte stereo frame alignment in `Snapclient::feedStereoAligned()`, and fixed `"snap-vol"` stack overflow (`4096 -> 6144` B internal DRAM + PSRAM JSON-RPC response buffer).
- **Bilingual EN/PL Web UI, Version Metadata & Onboarding/Logs Polish (`web/i18n.js`, `web/app.js`, `web/pages/*`, `idf_wifi_manager.cpp`, `idf_logs.*`):**
  - Bumped `version.txt` to `v0.2.7`, updated **About → Firmware** metadata and repo links, added full **English / Polish** Web UI translation (`500+` keys) with header SVG flag switcher, renamed Overview volume card to `Master Volume`, and updated Polish Identity/Audio labels.
  - Made SoftAP fallback SSID use the configured Friendly Name after onboarding (`WifiManager::resolveApSsid_`) and fixed `/wifi` probe race & blank-password handling.
  - Added **Serial TX logs (green LED)** master switch (`POST /api/uart-logs`, `NVS uart_log`) on the **Logs** page to mute normal UART0 green-LED blinks while preserving Web UI SSE logs and always keeping the `encoder: Hold override` green TX indicator active.
- **mDNS & Snapserver Long-Idle Reliability (`idf_mdns.cpp`, `idf_events.h`, `idf_supervisor.cpp`, `snapcast_protocol.*`, `idf_snapclient.*`, `idf_main.cpp`):**
  - Added silent `90 s` periodic mDNS re-announcement (`EV_MDNS_ANNOUNCE` -> `mdns_service_port_set` on `_http._tcp` & `_spotify-connect._tcp`) before ESP-IDF's `120 s` SRV/A TTL expires.
  - Added Snapclient fast TCP keepalives (`TCP_KEEPIDLE = 10 s`, `TCP_KEEPINTVL = 5 s`, `TCP_KEEPCNT = 3`), `10 s` `kTime` heartbeat (`SNAPCAST_MSG_TIME`) on `:1704`, and silent `60 s` `Client.GetStatus` server presence verification (`Absent` -> clean reconnect + `Hello`).

---

## `feat/airplay2` (Merged into `main`) — AirPlay 2, Volume Mode (`Software` / `Hardware`), Linear USB/HID Sync & RGB LED Steering

> **Factory image:** [`firmware/S3N16R8-USB-Audio-Autoswitch-48k.bin`](../firmware/S3N16R8-USB-Audio-Autoswitch-48k.bin) (`11,665,408` bytes, SHA-256 `E9E6F6E2920ECB24E2B0E82E22266CC7D73EEF3D13BC295E8B8ED8AC2B805CC8`)

- **Onboard WS2812 RGB Status LED Restored (`hal/boards/amped_s3.h`, `idf_led.*`, `idf_config_manager.*`, `idf_api.cpp`, `web/pages/overview.js`):**
  - Re-enabled `HAL_HAS_WS2812=1` with `HAL_PIN_WS2812=GPIO_NUM_48` (matching ESP32-S3-N16R8 boards with onboard RGB LED), restoring the **Status LED** card on **Overview** (`POST /api/led`).
  - Added LED steering controls: **Color Mode** (`Off`, `Solid`, `Protocol Mapped`, `Rainbow Cycle`; default `Off`), **Pattern** (`Static`, `Breathing`; default `Static`), **Brightness** (`30%` default when enabled), clickable predefined color swatches, and customizable **Protocol & State** hex colors (`Spotify #2BFF00`, `AirPlay #0062FF`, `DLNA #7A00F5`, `Snapclient #FF6600`, `USB Audio #FFDD00`, `Muted #FF0000`).
  - Kept the `led` task stack in internal DRAM on S3, moved all WS2812 RMT writes exclusively into `led_task`, and skipped `ledShowVolume()`'s white volume bar when `ledPixelCount() <= 1`.
- **Configurable AirPlay No-Track Disconnect (`idf_config_manager.*`, `idf_api.cpp`, `idf_airplay.cpp`, `rtsp_server.*`, `pareto_ap2_shim.c`, `web/pages/audio.js`):**
  - Added an **Off** / **30s – 60m** (`step 30s`, NVS key `ap_idle_s`) **No-track disconnect** setting under **Audio → Protocol Volumes & Initial Levels → AirPlay** (`POST /api/volume/settings` `airplay_idle_s`, `/api/state` `volume.protocols.airplay.idle_disconnect_s`).
  - When AirPlay 2 stays connected with no audio / paused / flushed for longer than the configured timeout, `airplay_task` triggers `pareto_ap2_end_session()` (`rtsp_server_disconnect_clients()` + `audio_receiver_end_session()`), cleanly closing the RTSP client slot and returning ownership via `AudioArbitrator` (`4 s` grace).
- **Snapclient Live Reconnect, Switchback Presence & Status (`idf_audio_arbitrator.*`, `idf_main.cpp`, `idf_api.cpp`, `idf_snapclient.*`):**
  - Added `ArbHooks::on_snapclient_resumed` whenever `AudioArbitrator` switches back to `Snapclient`, resetting reconnect cooldown and invoking `snapclientRequestPresencePost()` (`Client.GetStatus` check on `POST :1780/jsonrpc` + automatic `:1704` `Hello` reconnect if missing/offline + HTTP `POST :1780/jsonrpc` presence update) so the client re-registers cleanly even after extended Spotify/AirPlay 2 sessions.
  - Added `extern "C"` linkage on `on_snapcast_config_changed()` + `g_snap_cfg_dirty`, fixed `handle_post_snapcast()` host buffer UAF + NVS `cfg->save()`, and added `snapcast.connected` to `/api/state`.

- **Snapclient → Snapserver `Client.SetVolume` Sync (`idf_snapclient.{h,cpp}`, `idf_volume.cpp`, `idf_main.cpp`):**
  - Web UI and rotary encoder volume changes on Snapclient (active in `Software` mode or via the `Snapclient` protocol slider) debounce (`90 ms`) and push `Client.SetVolume` back to Snapserver over TCP JSON-RPC (`stream_port + 1`, with HTTP `POST :1780/jsonrpc` fallback) on a Core 0 `"snap-vol"` task, using a `500 ms` `ServerSettings` echo guard while keeping USB silence-arbitration intact.

- **Volume Coordinator & `Software` / `Hardware` Volume Mode (`idf_volume.{h,cpp}`, `audio_engine.{h,cpp}`, `idf_config_manager.{h,cpp}`, `idf_api.cpp`, `web/pages/audio.js`):**
  - Added selectable **Volume Mode**: **Software** merges Master and active protocol volume into synchronized remote control, whereas **Hardware** keeps Master/DAC as an independent hardware ceiling while each protocol manages its own soft volume (`AudioEngine::setSoftVolume`, `cspot_set_volume`).
  - Added per-protocol **Initial Volume** selectors (`Inherit Master` or `0–100%`, NVS-persisted for Snapclient, AirPlay, Spotify, and DLNA) plus live protocol volume sliders (`Snapclient`, `AirPlay`, `Spotify`, `DLNA`) and `USB Host` readout in **Audio** UI.
- **Linear USB-to-Panel Taper & Bidirectional Windows Sync (`components_s3/usb_device_uac/*`, `idf_usb_audio.{h,cpp}`, `idf_encoder.cpp`):**
  - Lowered UAC2 Feature Unit `bRes` from `256` (`1 dB`) to `32` (`0.125 dB`) over `[-50 dB, 0 dB]` and inverted Windows `AudioSes` perceptual taper (`floor_s = 0.03727594f`, `n = 35.0f`) so Windows and panel percentages match 1:1.
  - Added a TinyUSB HID Consumer Control interface (`ITF_NUM_HID`, `EPNUM_HID 0x83`, `.bcdDevice = 0x0103`) and a non-blocking `esp_timer` (`usb-hid-vol`) state machine to push ESP rotary encoder / Web UI volume & mute changes back to Windows in `Software` mode.
  - Aligned EC11 rotary steps to `±2%` (even-aligned) when `USB` is active in `Software` mode to lock 1:1 with Windows HID step granularity, keeping `±3%` on all other protocols/modes.

---

## `feat/usb-low-latency` (Merged into `main`) — Low-Latency USB (`~22–26 ms`) & UI `[Audio]` Log Toggle

> **Factory image:** [`firmware/S3N16R8-USB-Audio-Autoswitch-48k.bin`](../firmware/S3N16R8-USB-Audio-Autoswitch-48k.bin) (`11,665,408` bytes, SHA-256 `EC224934EE9A03F39B53AD9D35DCFA55D027FCC433125D50492D4E255985FC95`)

- **Safe Low-Latency USB Profile (`idf_main.cpp`, `idf_usb_audio.cpp`, `idf_audio_arbitrator.cpp`, `sdkconfig.usb_audio` / `sdkconfig.amped-esp32s3-idf`):**
  - Reduced USB-mode I2S TX DMA from `8 × 128` (`~23.2 ms`) to **`4 × 128`** frames (`512` frames = `~11.6 ms`).
  - Reduced USB `AudioEngine` prefill/low-water from `50/10 ms` to **`22/5 ms`**, steady-state async feedback setpoint `kUsbTargetFrames` from `900` to **`440`** (`~10 ms`), `StreamBuffer` trigger from `384 B` (`2 ms`) to **`192 B` (`1 ms`)**, and `CONFIG_UAC_SPK_INTERVAL_MS` from `20`/`10` to **`6`** (`3 ms` initial prime).
  - Verified on `COM8`: live USB audio settled at `buf=557..595` frames (`~12.6–13.5 ms` ring + `11.6 ms` DMA ≈ **`~25–26 ms`** total device latency), `underruns=0` during streaming, `overflows=0`, `i2s_err=0`, `dma_wait=88–89%`.
- **Switchable `[Audio] 1s log` & S3 LED Cleanup (`audio_engine.*`, `idf_config_manager.*`, `idf_api.cpp`, `web/api.js`, `web/pages/logs.js`, `src/hal/boards/amped_s3.h`):**
  - Added NVS-persisted `audio_stats_log` (`audio_log` key, **default `false`**) controlling the 1-second `[Audio] buf=... underruns=... overflows=... i2s_err=... dma_wait=...` heartbeat in `AudioEngine::process()`, keeping real-time `audio_task` free of periodic UART0 locking unless enabled live via the **`[Audio] 1s log`** switch on the Web UI **Logs** page or `POST /api/audio-stats-log`.
  - Documented the board LEDs directly in the **Logs** UI (**Red** = status/power, **Green** = UART heartbeat toggled every 1 s by `[Audio] 1s log`, **Blue** = flashing).
  - Disabled unused `HAL_HAS_WS2812` (`0`) in `src/hal/boards/amped_s3.h` because the board has no WS2812 RGB LED (`led.present=false`, hiding the non-functional **Status LED** card on **Overview** and saving flash/RMT resources).

---

## `v0.2.5` — ESP32-S3-N16R8 (`S3N16R8`): Spotify Connect iOS/Windows Fixes & `4 s` Grace

> **Newest / default factory image:** [`firmware/S3N16R8-USB-Audio-Autoswitch-48k.bin`](../firmware/S3N16R8-USB-Audio-Autoswitch-48k.bin) (`11,665,408` bytes, SHA-256 `443E1FC3C91F82762689A660C571299EEAD0725F55C02F0B13D781BC48CA2130`)

- **Spotify Connect (`cspot`) iOS/Windows/Android `login5` Fix:** Updated `LoginBlob::buildZeroconfInfo()` (`/?action=getInfo`) to advertise `"clientID": "65b708073fc0480ea92a077233ca87bd"`, `"scope": "streaming"`, `"version": "2.9.0"`, `"resolverVersion": "1"`, `"deviceType": "Speaker"`, `"supported_capabilities": 1`, `"aliases": []`, and `"supported_drm_media_formats": []`, plus per-parameter URL decoding in `Shim.cpp`, `deviceId`/`APWelcome` credential syncing in `Session.cpp`, username clamping in `AuthChallenges.cpp`, and `30 s`/`5 s` `login5` retry cooldown in `AccessKeyFetcher`.
- **First-Connection Handover & Concurrency Fixes:** Filtered self/stale `Spirc Notify` frames (`became_active_at < inner.became_active_at`) and moved `trackPlayer->resetState()` before `updateTracks()` on `Load` in `SpircHandler.cpp`; unblocked `waitingTrack->loadedSemaphore` on `resetState()`/`stop()` in `TrackPlayer`; fixed `QueuedTrack::expire()` + `processSemaphore` wakeup in `TrackQueue.cpp`; and guarded `MercurySession` callbacks with `callbacksMutex`.
- **Audio Arbitrator Grace Return:** Shortened `kGraceDurationUs` from `8 s` to **`4 s`** (`4000000ULL`) in `idf_audio_arbitrator.cpp`.
- **EC11 Encoder Volume Step:** Increased volume step per detent from `±1%` to **`±3%`** (`kDetentVolumeStepPct = 3`) in `idf_encoder.cpp`.

---

## `v0.2.4` — `S3N16R8` Firmware Release, Docs Consolidation & Mobile Redirect Refinement

> **Default factory image:** [`firmware/S3N16R8-USB-Audio-Autoswitch-48k.bin`](../firmware/S3N16R8-USB-Audio-Autoswitch-48k.bin) (`11,665,408` bytes, SHA-256 `BB1FD95560DEAFC36E10F199E67DE620E55EA06DF8A1DEC537B4B88232BF61BF`)

- Renamed all prebuilt binaries in `firmware/` to the `S3N16R8-*` prefix (`S3N16R8-USB-Audio-Autoswitch-48k.bin`, `S3N16R8-USB-Audio-Autoswitch-44k1.bin`, `S3N16R8-Autoswitch-DLNA-Airplay-spotify.bin`) matching repository [oskpozn/paretoamp-S3N16R8](https://github.com/oskpozn/paretoamp-S3N16R8).
- Refined non-Windows post-save redirect (`probeIp()` returned by `POST /api/wifi/commit`, **8 s** countdown, removed `target="_blank"`/`window.open` for Android `CaptivePortalLogin` click handling, added 1-tap **Copy address** button, `scheduleRestart(1200)`).
- Consolidated root changelogs and wiring/flashing guides into `docs/`, updated architecture/board/onboarding/firmware docs, ignored `AGENTS.md`, and merged `feat/usb-autoswitch` into `main`.

---

## `v0.2.3-s3-usb-onboarding` — Low-Latency 48 kHz USB Default & Full Wi-Fi Onboarding

> **Factory image:** `S3N16R8-USB-Audio-Autoswitch-48k.bin` (`11,665,408` bytes, SHA-256 `BB1FD95560DEAFC36E10F199E67DE620E55EA06DF8A1DEC537B4B88232BF61BF`)

### Highlights

- **`48 kHz` UAC2 Promoted to Default:** Uses `48,000 Hz` 16-bit stereo on USB (`.bcdDevice = 0x0102`) with device-side `48 kHz → 44.1 kHz` Q16.16 resampling and `±2000 ppm` async feedback (`~43 ms` end-to-end latency = `8 × 128` I2S DMA ≈ `23.2 ms` + `900`-frame PSRAM ring ≈ `20.4 ms`), avoiding Windows shared-mixer resampling latency.
- **USB Mode Default on Fresh Flash (`AudioSource::Usb`):** `ConfigManager::resetToDefaults()`, NVS source fallback migration in `idf_config_manager.cpp`, and `handle_source` fallback in `idf_http_server.cpp` default to `AudioSource::Usb` on `#if HAL_HAS_USB_AUDIO` builds.
- **One-Step Wi-Fi Onboarding (`SETUP_HTML` & `#/wifi` SPA):**
  - Added **Hostname** (`[a-z0-9-]`), **Slave friendly name to hostname** switch, **Friendly name** (`device_name`), **Snapserver** (`host` or `host:port`, default `1704`), and **Keep USB soundcard active by default; mute USB when Snapcast, AirPlay 1, DLNA, or Spotify plays** (pre-enabled in AP onboarding so USB + Auto-Switch is active immediately after reboot).
  - `POST /api/wifi/commit` applies identity, Snapserver, and USB Auto-Switch (setting `AudioSource::Usb` when enabled) before saving credentials and returns `hostname`, `redirect_url`, `ip`, and `ip_url`.
  - Post-save redirect uses an **8 s** window (`scheduleRestart(1200)`), targets `http://<hostname>.local/` on Windows and probed `http://<ip>/` on non-Windows (`Android`, `iOS`, `macOS`, `Linux`), removes `target="_blank"` / `window.open` (which Android `CaptivePortalLogin` drops), and includes a 1-tap **Copy address** button.
- **Windows Captive Portal Support:**
  - `WifiManager::dnsTask_` answers only `A`/`IN` queries with `192.168.4.1` and returns clean `NOERROR` (`ANCOUNT=0`) responses for `AAAA` (`28`) and `HTTPS` (`65`).
  - SoftAP enables RFC 8910 **DHCP Option 114** (`ESP_NETIF_CAPTIVEPORTAL_URI` → `http://192.168.4.1/.well-known/captive-portal`) with RFC 8908 `application/captive+json` responses pointing to `http://192.168.4.1/setup`.
  - `/redirect` (`/fwlink`) and external `Host:` requests in `ap_only` mode return `302 Found` → `http://192.168.4.1/setup`, `/` serves `SETUP_HTML` during AP onboarding (`Open full controls` links to `/index.html#/overview`), and `CONFIG_HTTPD_MAX_REQ_HDR_LEN` is raised to `2048`.

---

## `v0.2.2-s3-usb-autoswitch` — Stereo UAC2 USB Audio, USB + Auto-Switch & Dropout Fixes

- **Low-Latency USB Pipeline (`~288 ms → ~43 ms`):**
  - `init_i2s()` in `pareto-amp/src/idf_main.cpp` configures `8 × 128 = 1,024` frames (`~23.2 ms` DMA queue) in `AudioSource::Usb`, keeping non-USB modes on `16 × 512` (`~186 ms`).
  - Added `AudioEngine::setDmaLatencyMs()` / `dmaLatencyMs()` so AirPlay playtime sync remains aligned in USB + Auto-Switch.
  - Set `kUsbPrefillMs = 50`, `kUsbLowWaterMs = 10`, and `kUsbTargetFrames = 900` gated on `isOutputActive()`, with ring-paced async feedback (`-(err * 1500) / 1024`, `±2000 ppm`).
- **Stereo Speaker-Only UAC2 + Friendly Name USB Descriptors:**
  - Configured `usb_device_uac` (`CONFIG_UAC_SPEAKER_CHANNEL_NUM=2`, `CONFIG_UAC_MIC_CHANNEL_NUM=0`) and wired `uac_device_set_identity()` for custom product/serial strings.
- **USB + Auto-Switch Toggle (`usb_auto_sw`):**
  - OFF: standalone PC USB soundcard (`Snapclient`, `AirPlay 1`, `Spotify Connect`, `DLNA` stay idle).
  - ON: USB stays active by default (`Snapclient` stays connected in background and preempts on non-silent PCM; `AirPlay 1`, `Spotify Connect`, and `DLNA` gate/mute USB and return after 8 s `GraceWait`).
- **USB Audio Burp / Dropout Fix:**
  - Replaced `uxTaskGetSystemState()` in `pareto-amp/src/idf_cpu_sampler.cpp` (which paused scheduling for `4.3–6.1 ms` every second) with O(1) `ulTaskGetIdleRunTimeCounterForCore()` + `portGET_RUN_TIME_COUNTER_VALUE()`.
  - Drained `tud_audio_n_read` directly in `tud_audio_rx_done_isr`, bumped `CONFIG_UAC_SPK_NEW_PLAY_INTERVAL` to `100 ms`, and moved `StreamBuffer` / `usb_pump` buffers to static DRAM/PSRAM (`kPcmSbBytes = 24 KiB`).
- *(Legacy `44.1 kHz` 1:1 test image kept in [`firmware/S3N16R8-USB-Audio-Autoswitch-44k1.bin`](../firmware/S3N16R8-USB-Audio-Autoswitch-44k1.bin), SHA-256 `B76032111A7780545293675986C07F5DF57CB2D1E96E0A6E77526AAD7D1ADF2F`, pre-onboarding update.)*

---

## `v0.2.1.1-s3-spotify` — Spotify Connect (`cspot`), S3 Bring-Up & Stabilization

- **Spotify Connect (`pareto-amp/components/spotify/`):**
  - Ported `cspot`, `bell`, `nanopb`, and bundled `tremor` from `sle118/squeezelite-esp32`, decoupled via `cspot_sink.h`, `cspot_private.h`, and `Shim.cpp` (`GET`/`POST /spotify_info`, `_spotify-connect._tcp` mDNS, NVS credentials).
  - Updated `AccessKeyFetcher.cpp` to `login5` v3 (`LOGIN5_CLIENT_ID`), added bounds checks in `TrackQueue.cpp`, dual PSRAM/DRAM allocation guards in `BellTask.h`, and raised `mercury_dispatcher` stack to `8 KiB`.
  - Integrated `idf_spotify.{h,cpp}` (`HAL_HAS_SPOTIFY=1`, `kSpotifyPrefillMs = 300`, `kSpotifyLowWaterMs = 60`), `AudioSource::Spotify = 6`, and `ArbState::Spotify` (`AudioArbitrator`).
  - Added browser tab `<title>` / sidebar Friendly Name binding (`app.js`), disabled unsupported Classic BT UI/API paths on S3 (`supports_bt: false`), fixed `AudioEngine` O2 EQ stage-outer loop, and pinned `cspot` tasks to Core 0 so Core 1 audio + httpd stay uncontended.
- **Merged `48k` pre-USB baseline:** [`firmware/S3N16R8-Autoswitch-DLNA-Airplay-spotify.bin`](../firmware/S3N16R8-Autoswitch-DLNA-Airplay-spotify.bin) (`11,665,408` bytes, SHA-256 `AD6DE9E2E290481BECA7366C99B18367317F5DC99F3DC5CBAEA4D9F03DBCC61C`).

---

## `v0.2.0-autoswitch` — AirPlay 1 (RAOP), In-Place Auto-Switch & S3 Hardware Port

- **AirPlay 1 (`pareto-amp/components/raop/` & `idf_airplay.{h,cpp}`):**
  - Vendored RAOP + ALAC receiver updated for ESP-IDF 5.5.2 and mbedTLS 3.x (`_raop._tcp:5000`, `kAirplayPrefillMs = 240`, `kAirplayLowWaterMs = 40`, RTP reorder + staging buffers in PSRAM).
- **Unified In-Place `AudioArbitrator` (`idf_audio_arbitrator.{h,cpp}`):**
  - Arbitrates live handoffs without rebooting using an **8-second `esp_timer` grace return** (`EV_ARB_GRACE_EXPIRED`), `Snapclient::requestDisconnect()`, `POST /api/autoswitch` (`auto_sw`), and `/api/state` `active_owner`.
- **ESP32-S3-N16R8 Board Integration & Preserved Fixes:**
  - Verified pinout (`src/hal/boards/amped_s3.h`: I2S `BCK=6, WS=4, DATA=5`, `AMP_EN=7`, `WS2812=9`, EC11 `A=12, B=13, SW=14` with `GPIO_PULLUP_ENABLE` + `MALLOC_CAP_INTERNAL` stack).
  - 16 MB partition table (`pareto-amp/partitions_s3_16mb.csv`: 4 MiB `ota_0`/`ota_1`, 3 MiB `spiffs`), `CONFIG_SPIRAM_MODE_OCT=y`, `-Os` Windows GCC ICE workaround, `SNAPCAST_WIRE_CHUNK_TS_SIZE=12`, `SO_KEEPALIVE` + `SHUT_RDWR` + 3 s reconnect cooldown, and raised LwIP TCP/mailbox limits.
