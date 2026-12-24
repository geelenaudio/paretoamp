> Historical N16R8 community-port notes. The factory binary named here is
> no longer in this tree. Current images:
> [GitHub Releases](https://github.com/geelenaudio/paretoamp/releases).

# Release Notes — `v0.2.8.1` (ESP32-S3-N16R8)

**Factory image:** `firmware/S3N16R8-USB-Audio-Autoswitch-48k-v0.2.8.1.bin` (`11,665,408` bytes, offset `0x0`)
**SHA-256:** `9D5998934132B5B7B9BBBBBB1E56604B868588CF3B54B63E68369AF466936BA5`

## Summary

`v0.2.8.1` focuses on **zero-underrun USB playback**, **smooth Snapclient burst/drift recovery**, **refined default settings ready out of the box** (matching the verified `COM8` / `audio-s3-oskar` setup), **updated WS2812 protocol colors**, and **OpenWrt 2.4 GHz Wi-Fi tuning documentation** (CLI + LuCI).

Verified across `49+` minutes of continuous USB playback (`underruns=0`, `overflows=0`, `i2s_err=0`) and `1+` hour of multi-protocol testing.

## What Changed Since `v0.2.8`

### USB Audio Stability Fix
- Raised USB ring target from `750` (`17.0 ms`) → **`2205` frames (`50.0 ms`)**, startup prefill from `35` → **`62 ms`** (centered right on `2205` after `6×128` DMA + `0–10 ms` tick wakeup), and low-water threshold from `5` → **`3 ms`**.
  - Expands steady-state jitter margin from `~12 ms` → **`~47 ms`** (`~67 ms` total latency including `6×128` I2S DMA).
- Fixed a cross-core **`uint64_t` underflow race** in `pumpTask()` (`idf_usb_audio.cpp`): reading `last` (`memory_order_acquire`) before `now` with `now > last` and `xStreamBufferBytesAvailable(s_pcm_sb) == 0` (plus re-checking `last2 == last`) prevents false mid-playback `EV_USB_STOPPED` + `drainSb()` audio drops and resampler resets.
- Smoothed the PI clock-drift tracker with an **`~80 ms` EMA error filter** (`s_err_filt_q8`), **`500 ms` start settle**, **`±120 ppm` normal P-cap** inside `±800` frames (`±2000 ppm` emergency), **`±0.5 ppm/ms` slew limit**, and **8× damped `Ki`** (`128 → 16`), while preserving learned `s_drift_int_q8` across idle pause/resume.
- Doubled TinyUSB's UAC OUT software FIFO (`CFG_TUD_AUDIO_FUNC_1_EP_OUT_SW_BUF_SZ`) from `16` → **`32` packets** (`~32.6 ms`, zero added steady-state latency) to protect against Core 0 Wi-Fi/httpd spikes.
- Added lightweight 1 s `[USB]` telemetry (`pkts`, `bytes`, `sz=min..max`, `gap_max`, `sb_drop`, `fill=min..max`, `ppm`, `int`) gated behind `[Audio] 1s log` (off by default).

### Snapclient Drift & Resilience
- Added a phase-continuous **Q16.16 linear rate-trim resampler** (static `.bss` scratch buffers, byte-safe `memcpy` load, zero raw frame drops) with hysteresis (`> 1.30 s` engage / `< 0.80 s` disengage; `+2000 / +4000 / +8000 ppm` trim steps) and frame-aligned silent-slice drop above `1.20 s` when `silence_arb_` is active.
- Added bounded `EAGAIN`/`EWOULDBLOCK` retries across `ServerSettings`, payload, and `kTime` heartbeat loops, raised `checkClientPresenceOnServer` PSRAM RX buffer to `1024 B`, and added disconnect-only `ESP_LOGW` diagnostics.

### Out-of-the-Box Firmware Defaults (Synced from Verified `COM8` Setup)
- **Mode & Auto-Switch:** `USB` mode with **`usb_auto_switch = true`** and all mixer protocols enabled (`AirPlay`, `DLNA`, `Spotify`, `Snapclient`).
- **LED WS2812:** mode **`Protocol`**, pattern **`Static`**, brightness **`31%`** (`led_user=false` so boot animations finish cleanly into the protocol color).
- **Updated Default Protocol & Mute Colors:**
  - Spotify: `#2B9800`
  - AirPlay: `#004BBE`
  - DLNA / UPnP: `#6300C6`
  - Snapclient: `#C55000`
  - USB Audio: `#C09800`
  - Muted: `#C40000`
- **Volumes & `0%` Behavior:**
  - Master default **`100%`** (`Software` mode).
  - Initial protocol volumes: Snapclient **`20%`**, AirPlay **`20%`**, Spotify **`20%`**, DLNA **`50%`**, USB host-driven (`-1`).
  - `At 0% volume = Mute`: **`Spotify` & `USB`** (others keep `0%` unmuted).
- **Encoder & Timers:**
  - Steps: Master **`10%`**, USB **`10%`**, Snapclient / AirPlay / Spotify / DLNA **`5%`**.
  - Hold override: **`200 ms`**; double-click skip: **`400 ms`**.
  - `Encoder mute to disconnect` (`arb_grace_ms`): **`120 s`** (`2 m`).
  - `Stop track to disconnect`: Snapclient **`1 s`**, AirPlay **`120 s`**, Spotify **`5 s`**.
- **EQ:** enabled by default with **Headroom = `Auto`** and **flat `0 dB` bands** (no speaker-specific room curve baked into factory defaults).
- **Logs:** all off by default (`audio_stats_log = false`, `uart_logs = false`, `knob_logs = false`) — keeping the onboard green TX LED quiet while preserving `encoder: Hold override` TX blinking and Web UI SSE logs.
- **Board-specific fields remain generic:** empty Snapserver host, default device identity/onboarding AP.

### Documentation
- Added [2.4 GHz Wi-Fi Tuning Guide (OpenWrt CLI + LuCI)](../wifi_24ghz_tuning.md) with measured before/after results (`multicast_to_unicast_all='0'`, `HE20`, `26 dBm`, `ping -l 1400`, `iw` counters).
- Added [Instrukcja flashowania (PL)](../instrukcja-flashowania-pl.md) for remote updates from older branches with full NVS erase.

## Upgrading

- **Fresh flash / full NVS wipe (`0x0`):**
  ```sh
  esptool --chip esp32s3 --port COM8 --baud 460800 erase-flash
  esptool --chip esp32s3 --port COM8 --baud 460800 write-flash 0x0 firmware/S3N16R8-USB-Audio-Autoswitch-48k-v0.2.8.1.bin
  ```
- **Source update preserving NVS:**
  ```sh
  pio run -d pareto-amp -e amped-esp32s3-idf -t upload --upload-port COM8
  pio run -d pareto-amp -e amped-esp32s3-idf -t uploadfs --upload-port COM8
  ```
