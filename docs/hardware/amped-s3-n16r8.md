# Hardware — Amped-ESP32-S3 (N16R8)

Software-EQ Amped topology on **ESP32-S3-N16R8**. This is a separate
PlatformIO env from the N8R8 Amped-S3: flash is 16 MB and the I2S /
encoder / LED pins follow the community wiring.

Wiring and flashing walkthrough:
[amped-s3-n16r8-wiring-flashing.md](amped-s3-n16r8-wiring-flashing.md).

## MCU

- **ESP32-S3-N16R8** — dual-core 240 MHz, **16 MB** flash
  (`partitions_s3_16mb.csv`), **8 MB** octal PSRAM.
- Classic Bluetooth A2DP is off on S3 (`supports_bt: false`).
- Dual USB: UART0 (`GPIO 43/44`) for console/flash, native USB OTG
  (`GPIO 19/20`) for TinyUSB UAC.

## I2S (DAC)

Pinout (`src/hal/boards/amped_s3_n16r8.h`):

- **BCK** — GPIO 6
- **WS** — GPIO 4
- **DATA** — GPIO 5

These BCK/DATA pins are swapped versus the N8R8 header. Flash
`amped-esp32s3-n16r8-idf` on this module only.

## Amp enable and encoder

- **GPIO 7** — optional amp enable.
- **EC11** — A=GPIO 12, B=GPIO 13, SW=GPIO 14.
- Optional media buttons — Prev=GPIO 16, Pause=GPIO 17, Next=GPIO 18.

## WS2812B

- Onboard RGB on **GPIO 48**.

## USB audio

- GPIO 19/20 (`HAL_HAS_USB_AUDIO=1`).

## Flashing

From the repo root: `task fw:amped-s3-n16`. Raw PlatformIO:

```bash
pio run -e amped-esp32s3-n16r8-idf -t upload
pio run -e amped-esp32s3-n16r8-idf -t uploadfs
```
