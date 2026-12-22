# Pareto Amp — Documentation

This directory documents the Pareto Amp firmware (from [geelen.audio](https://geelen.audio)) that runs on the Amped-ESP32 and related boards: how
the audio pipeline is wired together, how the device onboards onto Wi-Fi,
which spoken prompts you can expect to hear, and how to build / flash / extend
the project.

If you are operating the device, start with the **Operating guide**. If you
are diving into the code, start with **Architecture**.

## Contents

### Operations

- [Using the firmware](using-firmware.md) — [oskpozn/paretoamp-S3N16R8](https://github.com/oskpozn/paretoamp-S3N16R8) prebuilt factory binaries (`firmware/`), `esptool` `0x0` flashing, first-boot USB default & hotspot.
- [Instrukcja flashowania (PL)](instrukcja-flashowania-pl.md) — Polish step-by-step update & full NVS wipe guide for `v0.2.8.1`.
- [Release notes `v0.2.8.1`](release-v0.2.8.1.md) — standalone release notes for `v0.2.8.1` (defaults, USB fix, Snapclient resampler, Wi-Fi docs).
- [Operating guide](operating_guide.md) — first-time setup, USB + Auto-Switch, Snapcast, AirPlay 1/2, Spotify Connect, DLNA, EC11 encoder, Logs/TX LED controls, troubleshooting.
- [User guide](user-guide.md) — quick user reference (USB audio, AirPlay 1/2, Spotify Connect, Snapcast, Identity/mDNS, bilingual EN/PL Web UI, EQ presets).
- [Changelog](changes.md) — consolidated implementation & release notes (`v0.2.0` → `v0.2.8`).
- [Manual test matrix](manual-test-matrix.md) — checklist for verifying a
  build before flashing.

### How it works

- [Architecture](architecture.md) — Core 0 / Core 1 task graph, ring buffer, `AudioArbitrator`, USB UAC2 pipeline, `cspot` & RAOP bridges, voice cache. Diagrams included.
- [Control plane](control_plane.md) — Geelen event bus, supervisor +
  watchdog, Mode Manager FSM, Wi-Fi reconnect ladder, BT coex
  preference, push-based SPA state. Diagrams included.
- [Audio modes](audio_modes.md) — the `AudioSource` modes
  (`Usb` default on S3, `Network`/Snapcast, `AirPlay`, `Spotify`, `Dlna`, `Bluetooth`, `TestTone`) and `AudioArbitrator` in-place handoffs, `MuteWait`, and stop-track timers.
- [Encoder steering](encoder_steering.md) — EC11 rotary encoder hardware, `Software`/`Hardware` modes, symmetric Hold override (`GPIO 43` TX blink), double-click skip (`Spotify` / `USB HID`), per-target knob steps, and decoupled `MuteWait` vs stop-track timers.
- [Voice prompts](voice_prompts.md) — every clip in the PSRAM cache, when
  each fires, FIFO ordering guarantees.
- [Wi-Fi onboarding](wifi_onboarding.md) — validate-then-commit, AP
  fallback, extended portal fields, `.local/` / IP auto-redirect, Windows Option 114 / DNS / `/redirect` handling.
- [2.4 GHz Wi-Fi tuning](wifi_24ghz_tuning.md) — OpenWrt `HE20` / `multicast_to_unicast_all='0'` / `txpower` guide, 1400 B ping & `iw` diagnostics, and measured ESP32-S3 Snapcast results.
- [EQ](eq.md) — single-layer PEQ, software vs TAS5825M hardware backends.
- [HAL](hal.md) — compile-time board selector and DAC interface.
- [Identity](identity.md) — device name, hostname, mDNS, MAC override.
- [Board variants](board_variants.md) — PlatformIO envs and validated ESP32-S3-N16R8 vs ESP32-WROVER 4 MB forks.
- [Roadmap](roadmap.md) — shipped milestones and remaining follow-ups.

### Reference

- [REST API](api.md) — endpoint reference (canonical schema lives in [`web/api/openapi.yaml`](../pareto-amp/web/api/openapi.yaml) and renders at `/docs` on the device).
- [Hardware variants](hardware/README.md) — pinout index, [Amped-S3-N16R8 Wiring & Flashing](hardware/amped-s3-n16r8-wiring-flashing.md), [Amped-WROVER 4 MB Wiring & Flashing](hardware/amped-wrover-4mb-wiring-flashing.md), and [hardware.md](hardware.md).
- [Licensing](licensing.md) — firmware licence and third-party inventory.

### Development

- [Development](development.md) — PlatformIO env, build / flash / factory
  images, SemVer tags, native test, adding SPIFFS audio, OpenAPI workflow.
