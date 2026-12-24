# Hardware — Amped-ESP32 (WROVER 4 MB)

Software-EQ Amped topology on a **4 MB** flash ESP32-WROVER / WROOM
module. I2S and amp-enable match the 8 MB Amped-WROVER. This env is
separate because the partition table, SPIFFS budget, and community
encoder wiring differ.

Do not use `amped-esp32-idf` on a 4 MB module. That env is the 8 MB
Amped-WROVER image. Pin macros live in
`src/hal/boards/amped_wrover_4mb.h`.

## MCU

- 4 MB flash, `partitions_4mb.csv` (3.125 MB app, 832 KB SPIFFS).
- Bluetooth Classic A2DP works. Fresh-flash default source is Bluetooth.
- USB is a UART bridge (`HAL_HAS_USB_AUDIO=0`). AirPlay is RAOP / AP1.

## I2S (DAC)

Same as Amped-WROVER.

| Signal | GPIO | Notes |
| ------ | ---- | ----- |
| BCK | 26 | `HAL_PIN_I2S_BCK` |
| WS | 25 | `HAL_PIN_I2S_WS` |
| DATA | 22 | `HAL_PIN_I2S_DATA` |
| Amp enable | 13 | Active HIGH. Leave unconnected for UDA1334A. |

Power a UDA1334A `VIN` from **5 V**. GPIO 6–11 are internal flash.
GPIO 16–17 are PSRAM. GPIO 1 and 3 are UART0.

## Encoder

Community EC11. GPIO 13 stays amp enable. Internal pull-ups are
enabled. Power a breakout from **3.3 V**.

| Signal | GPIO |
| ------ | ---- |
| A / CLK | 32 |
| B / DT | 33 |
| SW | 14 |

## WS2812B

Disabled on this env (`HAL_HAS_WS2812=0`). The 8 MB Amped-WROVER keeps
RGB on GPIO 12.

## Voice prompts

The 832 KB SPIFFS partition cannot hold the SPA plus the voice MP3s.
The 4 MB build omits `data/audio/`. Missing clips are non-fatal.

## Flashing

Factory image: `pareto-amp-amped-esp32-4mb-vX.Y.Z.bin` at offset `0x0`.
See [Using the firmware](../using-firmware.md). On CP2102 adapters,
`--baud 115200` avoids packet drops. If esptool stalls at
`Connecting...`, hold **BOOT**, tap **RESET**, release **BOOT** after
writing starts.

From the repo root: `task fw:amped-4mb`. Raw PlatformIO:

```bash
pio run -e amped-esp32-4mb-idf -t upload
pio run -e amped-esp32-4mb-idf -t uploadfs
```
