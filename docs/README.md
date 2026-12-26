# Pareto Amp — Documentation

This directory documents the Pareto Amp firmware from
[geelen.audio](https://geelen.audio). One tree builds six boards. Start
with the page that matches what you are doing.

| If you want to… | Read |
| --------------- | ---- |
| Flash a release image | [Using the firmware](using-firmware.md) |
| Build a custom pin-out | [Custom firmware with Docker](custom-firmware.md) |
| Set up Wi-Fi and play audio | [Operating guide](operating_guide.md) |
| Check pins for your board | [Hardware variants](hardware/README.md) |
| Build or change the firmware | [Development](development.md) |
| Understand the audio path | [Architecture](architecture.md) |

## Operations

- [Using the firmware](using-firmware.md) — browser installer, GitHub
  Release image, flash at `0x0`, first boot.
- [Custom firmware with Docker](custom-firmware.md) — GHCR builder image
  tagged with the firmware SemVer, pin-out JSON, flash the resulting
  factory image.
- [Instrukcja flashowania (PL)](instrukcja-flashowania-pl.md) — ta sama
  procedura po polsku.
- [Operating guide](operating_guide.md) — boot prompts, Wi-Fi, modes,
  Bluetooth, Snapcast, AirPlay, Spotify, DLNA, encoder, troubleshooting.
- [Manual test matrix](manual-test-matrix.md) — bring-up checks before
  calling a build good.
- [Contributing](../CONTRIBUTING.md) — issues, pull requests, Conventional
  Commits.

## How it works

- [Architecture](architecture.md) — Core 0 / Core 1 task graph, ring
  buffer, arbitrator, USB, Spotify, AirPlay, voice cache.
- [Control plane](control_plane.md) — event bus, supervisor, Mode Manager,
  Wi-Fi reconnect, SPA state stream.
- [Audio modes](audio_modes.md) — `AudioSource` values, Auto-Switch, why
  mode changes reboot.
- [Encoder steering](encoder_steering.md) — boards with an EC11, volume
  modes, mute / skip / hold.
- [Voice prompts](voice_prompts.md) — clip catalogue and when each fires.
  The 4 MB image omits the MP3s.
- [Wi-Fi onboarding](wifi_onboarding.md) — validate-then-commit, AP
  fallback, captive portal.
- [2.4 GHz Wi-Fi tuning](wifi_24ghz_tuning.md) — optional OpenWrt notes
  from S3 Snapcast measurements.
- [EQ](eq.md) — software PEQ vs TAS hardware PEQ.
- [HAL](hal.md) — compile-time board selector.
- [Identity](identity.md) — device name, hostname, mDNS, MAC override.
- [Board variants](board_variants.md) — six PlatformIO envs and how to
  add another module.
- [Roadmap](roadmap.md) — shipped work and remaining follow-ups.

## Reference

- [REST API](api.md) — endpoint notes. The canonical schema is
  [`web/api/openapi.yaml`](../pareto-amp/web/api/openapi.yaml) and is
  served at `/docs` on the device.
- [Hardware variants](hardware/README.md) — one page per board.
  [hardware.md](hardware.md) points at that index.
- [Licensing](licensing.md) — firmware licence and third-party inventory.

## Development

- [Development](development.md) — PlatformIO envs, flash, factory images,
  SemVer, native tests, SPIFFS, OpenAPI, standalone UI preview.

Fork-era N16R8 release notes live in [`archive/`](archive/) and are not
part of the current release path. Current images come from
[GitHub Releases](https://github.com/geelenaudio/paretoamp/releases).
