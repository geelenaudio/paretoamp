# Hardware — Amped-ESP32-S3 (N16R8)

Software-EQ Amped topology running on **ESP32-S3-N16R8** with UDA1334A / PCM5100A I2S DAC and EC11 rotary encoder. See [amped-s3-n16r8-wiring-flashing.md](amped-s3-n16r8-wiring-flashing.md) for the full wiring and standalone flashing walkthrough.

## MCU

- **ESP32-S3-N16R8** — dual-core 240 MHz, **16 MB Quad Flash** (`partitions_s3_16mb.csv`), **8 MB Octal PSRAM** (`CONFIG_SPIRAM_MODE_OCT=y`).
- Classic Bluetooth A2DP is disabled in this S3 build (`supports_bt: false`).
- Dual USB-C jacks on N16R8 devkits: **UART0 (`GPIO 43/44`, CH343)** for console/flashing and **Native USB OTG (`GPIO 19/20`)** for TinyUSB UAC2 USB audio.

## I2S (DAC)

- **UDA1334A / PCM5100A** (32-bit stereo DAC, I2S input only). Feed `VIN` from `5V`.
- Pinout (`src/hal/boards/amped_s3.h`):
  - **BCK** — `GPIO 6` (`HAL_PIN_I2S_BCK`)
  - **WS** — `GPIO 4` (`HAL_PIN_I2S_WS`)
  - **DATA** — `GPIO 5` (`HAL_PIN_I2S_DATA`)

## Amp enable & EC11 Rotary Encoder

- **GPIO 7** (`HAL_PIN_AMP_EN`) drives an optional external Class-D amp enable (leave disconnected on UDA1334A breakouts with active-HIGH `MUTE`).
- **EC11 Encoder (`HAL_HAS_ENCODER = 1`):** `A = GPIO 12`, `B = GPIO 13`, `SW = GPIO 14` (`GPIO_PULLUP_ENABLE` enabled, internal DRAM task stack).

## Onboard LEDs & WS2812B

- **WS2812B:** disabled (`HAL_HAS_WS2812=0`; no RGB LED fitted, **Overview** Status LED card hidden).
- **Board LEDs:** **Red** = status/power · **Green** = UART heartbeat (blinks 1 Hz when `[Audio] 1s log` is enabled in **Logs**) · **Blue** = flashing.

## EQ backend

- **Software** parametric EQ, 10 bands (O2 stage-outer cascade, always ganged; [eq.md](../eq.md)).

## USB audio

- GPIO 19/20 (`HAL_HAS_USB_AUDIO=1`). **USB audio** (`48 kHz` 16-bit stereo UAC2 → `44.1 kHz` I2S, `~22–26 ms` on `feat/usb-low-latency`) is the fresh-flash default source on S3 with **USB Auto-Switch** pre-enabled during Wi-Fi onboarding.

## Flashing

See [amped-s3-n16r8-wiring-flashing.md](amped-s3-n16r8-wiring-flashing.md) for `esptool` `0x0` factory flashing (`firmware/S3N16R8-USB-Audio-Autoswitch-48k.bin`) and PlatformIO (`upload` + `uploadfs`) commands.
