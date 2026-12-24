# Hardware — Amped-ESP32 (WROVER 4 MB)

Software-EQ Amped topology on a **4 MB** flash ESP32-WROVER / WROOM
module. I2S and amp-enable match the 8 MB Amped-WROVER. This env is
separate because the partition table, SPIFFS budget, and community
encoder wiring differ.

Wiring and flashing walkthrough:
[amped-wrover-4mb-wiring-flashing.md](amped-wrover-4mb-wiring-flashing.md).

## MCU

- 4 MB flash, `partitions_4mb.csv` (3.125 MB app, 832 KB SPIFFS).
- Bluetooth Classic A2DP works.
- USB is a UART bridge (`HAL_HAS_USB_AUDIO=0`). AirPlay is RAOP / AP1.

## I2S (DAC)

Same as Amped-WROVER (`src/hal/boards/amped_wrover_4mb.h`):

- **BCK** — GPIO 26
- **WS** — GPIO 25
- **DATA** — GPIO 22

## Amp enable and encoder

- **GPIO 13** — amp enable. Do not use it as encoder SW.
- Community EC11 — A=GPIO 32, B=GPIO 33, SW=GPIO 14.

## WS2812B

Disabled on this env (`HAL_HAS_WS2812=0`). The 8 MB Amped-WROVER keeps
RGB on GPIO 12.

## Voice prompts

The 832 KB SPIFFS partition cannot hold the SPA plus the eight voice
MP3s. The 4 MB build omits `data/audio/`. Missing clips are non-fatal.

## Flashing

From the repo root: `task fw:amped-4mb`. Do not flash the 8 MB
`amped-esp32-idf` image onto a 4 MB module.
