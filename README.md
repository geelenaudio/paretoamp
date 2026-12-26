# Pareto Amp

[![CI](https://github.com/geelenaudio/paretoamp/actions/workflows/ci.yml/badge.svg)](https://github.com/geelenaudio/paretoamp/actions/workflows/ci.yml)
[![GitHub Release](https://img.shields.io/badge/release-v0.5.0-blue)](https://github.com/geelenaudio/paretoamp/releases)
[![semantic-release: conventionalcommits](https://img.shields.io/badge/semantic--release-conventionalcommits-e10079?logo=semantic-release)](https://github.com/semantic-release/semantic-release)

Firmware from [geelen.audio](https://geelen.audio) for six boards in one tree:
**Amped-ESP32** (WROVER-N8R8, PCM5100A), **Amped-ESP32 4 MB**,
**Amped-ESP32-S3** (WROOM-N8R8), **Amped-ESP32-S3 N16R8**,
**Louder-ESP32-Plus** (WROVER-N8R8 + TAS58xx), and **Louder-ESP32-S3**.
Pinouts and HAL notes:
[docs/hardware/README.md](docs/hardware/README.md),
[docs/board_variants.md](docs/board_variants.md).

**Licence:** GPL-3.0-or-later — [COPYING](COPYING),
[docs/licensing.md](docs/licensing.md).

## Use the firmware

On a desktop **Chrome / Edge / Opera / Firefox 151+**, open the
[browser installer](https://geelenaudio.github.io/flasher/)
(USB, no extra apps). Safari: download from that page, or esptool below.
Custom pin-outs: [Docker builder](docs/custom-firmware.md)
(`ghcr.io/geelenaudio/paretoamp-builder:vX.Y.Z`).

You can also run a release binary without cloning this tree. Download the
factory `.bin` for your board from
[GitHub Releases](https://github.com/geelenaudio/paretoamp/releases)
and write it at flash offset `0x0` (that **wipes NVS**). Full steps,
file names, and first-boot Wi-Fi:
[docs/using-firmware.md](docs/using-firmware.md).

```sh
pip install esptool
esptool --chip esp32  --port /dev/ttyUSB0 write-flash 0x0 pareto-amp-amped-esp32-vX.Y.Z.bin
esptool --chip esp32s3 --port /dev/ttyACM0 write-flash 0x0 pareto-amp-amped-esp32s3-vX.Y.Z.bin
```

Join the open hotspot **Geelen-Audio**, open
[http://192.168.4.1/](http://192.168.4.1/), save home Wi-Fi. Day-to-day
use: [docs/operating_guide.md](docs/operating_guide.md).

## Build from source

To keep NVS while updating, clone the tag and run `task fw:flash`
(app + SPIFFS only). The PlatformIO env is compile-time. An Amped image
never talks to the TAS, so flashing it onto a Louder board makes EQ stay
**software**. Use a named task:

| Board | Flash (app + SPIFFS) | PIO env | AirPlay |
| ----- | -------------------- | ------- | ------- |
| Amped-ESP32 (WROVER 8 MB) | `task fw:amped` | `amped-esp32-idf` | AirPlay 1 / RAOP |
| Amped-ESP32 (WROVER 4 MB) | `task fw:amped-4mb` | `amped-esp32-4mb-idf` | AirPlay 1 / RAOP |
| Louder-ESP32-Plus (WROVER) | `task fw:louder` | `louder-esp32-idf` | AirPlay 1 / RAOP |
| Amped-ESP32-S3 (N8R8) | `task fw:amped-s3` | `amped-esp32s3-idf` | AirPlay 2 |
| Amped-ESP32-S3 (N16R8) | `task fw:amped-s3-n16` | `amped-esp32s3-n16r8-idf` | AirPlay 2 |
| Louder-ESP32-S3 | `task fw:louder-s3` | `louder-esp32s3-idf` | AirPlay 2 |

```sh
task fw:targets                          # board → env cheat sheet
task fw:ports                            # serial devices
task fw:louder                           # WROVER + TAS58xx
task fw:louder PIO_PORT=/dev/ttyACM0     # S3 / other USB CDC port
task fw:monitor PIO_ENV=louder-esp32-idf
```

`task fw:upload` / `fw:web` / `fw:all` still default to **Amped**. Both of these
select Louder on the generic tasks:

```sh
task fw:upload PIO_ENV=louder-esp32-idf
PIO_ENV=louder-esp32-idf task fw:upload
```

Each flash prints `env=` and `port=` before esptool runs. Wrong env names are
rejected before a write.

Confirm the image after reset:

- Amped: `DAC/none: DAC (Amped-…) init — software PEQ backend`
- Louder: `TAS5825M detected` (or TAS5805M) and `HW PEQ uploaded` when EQ is on

`task` finds `pio` on PATH, otherwise `~/.platformio/penv/bin/pio`. Run from the
repo root (the directory with `Taskfile.yml`). Equivalent raw PlatformIO:

```sh
cd pareto-amp
pio run -e louder-esp32-idf -t upload --upload-port /dev/ttyUSB0
pio run -e louder-esp32-idf -t uploadfs --upload-port /dev/ttyUSB0
```

## Community ports

AirPlay, Spotify Connect, Auto-Switch, USB rewrite, encoder/media buttons,
and the EN/PL Web UI come from the community ports
[oskpozn/paretoamp-S3N16R8](https://github.com/oskpozn/paretoamp-S3N16R8)
and [oskpozn/paretoamp-wrover-4mb](https://github.com/oskpozn/paretoamp-wrover-4mb).
Those modules are extra HAL targets. The original Geelen Amped 8 MB boards
keep their pin maps and flash layouts.

How the six images share one tree:
[docs/board_variants.md](docs/board_variants.md).

## Collaborate

Issues and pull requests are welcome. Please read
[CONTRIBUTING.md](CONTRIBUTING.md) before opening one.

- [Open an issue](https://github.com/geelenaudio/paretoamp/issues/new/choose)
  (bug or feature template).
- Fork, branch from `main`, use Conventional Commits (`fix:`, `feat:`,
  `docs:`, …). CI on the PR must pass.
- Do not push version tags; semantic-release tags `main` after merge.

## Contents

- [Using the firmware](docs/using-firmware.md) – [browser installer](https://geelenaudio.github.io/flasher/), download, flash, first boot
- [Custom firmware with Docker](docs/custom-firmware.md) – local PlatformIO container and pin-out JSON
- [Operating guide](docs/operating_guide.md) – Wi-Fi, modes, Bluetooth, Snapcast, AirPlay, Spotify, encoder
- [Contributing](CONTRIBUTING.md) – issues, PRs, Conventional Commits
- [Hardware variants](docs/hardware/README.md) – six boards, pinouts, DAC
- [EQ](docs/eq.md) – single-layer PEQ, software vs TAS5825M hardware
- [Development](docs/development.md) – architecture, modules, build, PlatformIO
- [API reference](docs/api.md) – REST endpoints for the Web UI
- [Manual test matrix](docs/manual-test-matrix.md) – Quick bring-up checks
- [Roadmap](docs/roadmap.md) – deferred follow-ups

## Overview

Pareto Amp is a networked I2S audio solution from [geelen.audio](https://geelen.audio) with:

- **Bluetooth A2DP Sink** – stream from phone/tablet (Classic BT on ESP32-WROVER)
- **USB audio** – S3 boards enumerate as a UAC playback gadget (computer sound card). WROVER USB is UART-only. See [docs/audio_modes.md](docs/audio_modes.md)
- **Network (Snapclient)** – Snapcast client; pair with `snapserver` + `librespot`
- **AirPlay** – AirPlay 2 on S3, AirPlay 1 / RAOP on WROVER
- **Spotify Connect** – on-device `cspot` receiver. Playback depends on the Spotify account; newer accounts often cannot play. See [Operating guide](docs/operating_guide.md#airplay-and-spotify-connect)
- **Parametric EQ** – Amped: 10-band software PEQ + software volume, **always ganged** (one curve on both channels). Independent L/R software curves are out of scope: the stereo cascade already fills most of Core 1 on Amped-WROVER. Louder: 15-band TAS hardware PEQ per channel + hardware volume, optional Unlink. Details: [docs/eq.md](docs/eq.md).
- **Web control panel** – volume, source, EQ, WiFi setup, factory reset
- **WiFi** – validate-then-commit onboarding, STA with AP fallback, captive portal at 192.168.4.1

## CI and releases

On push/PR, [`.github/workflows/ci.yml`](.github/workflows/ci.yml) runs
native tests. Pull requests also compile all six firmware envs and SPIFFS
images (no factory publish). Pushes to `main` also run
[semantic-release](https://github.com/semantic-release/semantic-release).
`feat:` / `fix:` / `BREAKING CHANGE:` commits become a `vMAJOR.MINOR.PATCH`
tag and GitHub Release; only then does CI build and attach factory
images. `docs:` / `chore:` commits do not rebuild firmware. Use
Conventional Commits — see [docs/development.md](docs/development.md).
Version tags are created only by semantic-release, not by hand.
