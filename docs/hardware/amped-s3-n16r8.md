# Hardware — Amped-ESP32-S3 (N16R8)

Software-EQ Amped topology on **ESP32-S3-N16R8**. This is a separate
PlatformIO env from the N8R8 Amped-S3: flash is 16 MB and the I2S /
encoder / LED pins follow the community wiring.

Do not use `amped-esp32s3-idf` on this module. That env is the 8 MB
N8R8 pin map. Pin macros live in
`src/hal/boards/amped_s3_n16r8.h`.

## MCU

- **ESP32-S3-N16R8** — dual-core 240 MHz, **16 MB** flash
  (`partitions_s3_16mb.csv`), **8 MB** octal PSRAM.
- Classic Bluetooth A2DP is off on S3 (`supports_bt: false`).
- Dual USB: UART0 (`GPIO 43/44`) for console/flash, native USB OTG
  (`GPIO 19/20`) for TinyUSB UAC.

## I2S (DAC)

UDA1334A or PCM5100A. These BCK/DATA pins are swapped versus the N8R8
header.

| Signal | GPIO | Notes |
| ------ | ---- | ----- |
| BCK | 6 | `HAL_PIN_I2S_BCK` |
| WS | 4 | `HAL_PIN_I2S_WS` |
| DATA | 5 | `HAL_PIN_I2S_DATA` |
| Amp enable | 7 | Active HIGH. External Class-D only. |

Power a UDA1334A `VIN` from **5 V**. If the breakout `MUTE` pin is
active-HIGH, leave GPIO 7 disconnected or tie `MUTE` to GND.

Reserved: GPIO 35/36/37 (octal PSRAM), GPIO 26–32 (flash/PSRAM),
GPIO 19/20 (USB), GPIO 0/3/45/46 (strapping), GPIO 43/44 (UART0).

## Encoder and media buttons

EC11, internal pull-ups enabled. Power a breakout from **3.3 V**.

| Signal | GPIO |
| ------ | ---- |
| A / CLK | 12 |
| B / DT | 13 |
| SW | 14 |

Optional media buttons, also active-LOW with internal pull-ups:

| Action | GPIO |
| ------ | ---- |
| Previous | 16 |
| Pause / play (hold ≥ 700 ms → stop) | 17 |
| Next | 18 |

Gesture details: [encoder_steering.md](../encoder_steering.md).

## WS2812B

Onboard RGB on **GPIO 48** (`HAL_HAS_WS2812=1`, count 1).

## USB audio

GPIO 19/20 (`HAL_HAS_USB_AUDIO=1`). Fresh-flash default source is USB.

## Flashing

Factory image: `pareto-amp-amped-esp32s3-n16r8-vX.Y.Z.bin` at offset
`0x0`. See [Using the firmware](../using-firmware.md).

From the repo root: `task fw:amped-s3-n16`. Raw PlatformIO:

```bash
pio run -e amped-esp32s3-n16r8-idf -t upload
pio run -e amped-esp32s3-n16r8-idf -t uploadfs
```

Keep `CONFIG_COMPILER_OPTIMIZATION_SIZE=y` in
`sdkconfig.amped-esp32s3-n16r8-idf`. Run `-t upload` and `-t uploadfs`
as two separate commands.
