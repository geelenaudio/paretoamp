# Amped-ESP32-S3 (N16R8) — Wiring & Flashing Guide

Target environment: `amped-esp32s3-idf` (`ESP32-S3-N16R8`, 16 MB Quad Flash, 8 MB Octal PSRAM, partition table [`pareto-amp/partitions_s3_16mb.csv`](../../pareto-amp/partitions_s3_16mb.csv)).

See [amped-s3.md](amped-s3.md) for the short hardware profile and [Hardware variants](README.md) for all boards.

---

## 1. Hardware Wiring (`src/hal/boards/amped_s3.h`)

### I2S DAC (UDA1334A / PCM5100A)

- Power UDA1334A `VIN` from **`5V`** so its onboard 3.3 V regulator absorbs Wi-Fi current transients cleanly.
- If using a UDA1334A breakout with an active-HIGH `MUTE` pin, leave **`GPIO7`** disconnected (or tie UDA1334A `MUTE` to `GND`). Use `GPIO7` only for an external Class-D amp's active-HIGH enable (`SD`/`EN`) pin.

| Signal | ESP32-S3 Pin | Notes |
| --- | --- | --- |
| I2S `BCK` / `BCLK` | **`GPIO6`** | `HAL_PIN_I2S_BCK` |
| I2S `WS` / `WSEL` / `LRCK` | **`GPIO4`** | `HAL_PIN_I2S_WS` |
| I2S `DATA` / `DIN` | **`GPIO5`** | `HAL_PIN_I2S_DATA` |
| Amp Enable *(external amp only)* | **`GPIO7`** | `HAL_PIN_AMP_EN` (active HIGH) |
| DAC `VIN` / `GND` | **`5V`** / **`GND`** | Common ground with ESP32-S3 |

- **Onboard LEDs:** **Red** = status/power · **Green** = UART heartbeat (toggled by `[Audio] 1s log` in Web UI **Logs**) · **Blue** = flashing (`HAL_HAS_WS2812=0`, no WS2812 RGB LED).

### EC11 Rotary Encoder (`HAL_HAS_ENCODER = 1`, Internal Pull-Ups Enabled)

- Power breakout PCBs from **`3.3V`** (never `5V`). For bare mechanical EC11 encoders, tie common pins to `GND` and rely on firmware `GPIO_PULLUP_ENABLE`.

| EC11 Pin | ESP32-S3 Pin | Macro |
| --- | --- | --- |
| `CLK` (`A`) | **`GPIO12`** | `HAL_PIN_ENC_A` |
| `DT` (`B`) | **`GPIO13`** | `HAL_PIN_ENC_B` |
| `SW` (`KEY`) | **`GPIO14`** | `HAL_PIN_ENC_SW` |
| `GND` | **`GND`** | Common ground |
| `+` *(breakout PCB only)* | **`3.3V`** | Never connect `+` to `5V` |

### Optional Media Switch Buttons (`HAL_HAS_MEDIA_BTNS = 1`, Internal Pull-Ups Enabled)

Compatible with any SPST normally-open momentary button or mechanical keyboard switch (Cherry MX, Gateron, Kailh, Choc, etc.). Wire one leg of each switch to the GPIO below and the second leg to **`GND`** (no external resistors needed; `20 ms` software debounce inside the `2 ms` `encoder_task` poll loop). Works on **Spotify Connect** and **USB Audio** (HID Consumer Control; AirPlay reverse control requires DACP and is not yet implemented).

| Action | ESP32-S3 Pin | Macro | Notes |
| --- | --- | --- | --- |
| **Previous** (`Prev`) | **`GPIO16`** | `HAL_PIN_BTN_PREV` | Short press → `Prev` (`CSPOT_PREV` / HID `0x00B6`) |
| **Pause / Play** *(Hold → Stop)* | **`GPIO17`** | `HAL_PIN_BTN_PAUSE` | Short press → `Pause / Play` (`CSPOT_TOGGLE` / HID `0x00CD`); Hold **`≥ 700 ms`** → `Stop` (`CSPOT_STOP` / HID `0x00B7`) |
| **Next** (`Skip`) | **`GPIO18`** | `HAL_PIN_BTN_NEXT` | Short press → `Next` (`CSPOT_NEXT` / HID `0x00B5`) |
| Common return | **`GND`** | — | Shared ground across all switches |

### USB Ports & Reserved GPIOs (ESP32-S3-N16R8)

- **Native USB OTG (`GPIO 19, 20`):** Used by TinyUSB UAC2 USB Audio (`host 48,000 Hz -> 44,100 Hz`) and USB-Serial-JTAG in non-USB modes.
- **UART0 (`GPIO 43, 44`, e.g. CH343 bridge):** Dedicated serial console & reliable flashing port even while USB Audio owns the native USB PHY.
- **Reserved / Do Not Assign:** `GPIO 35, 36, 37` (Octal PSRAM), `GPIO 26–32` (flash/PSRAM lines), `GPIO 19, 20` (USB D-/D+), `GPIO 0, 3, 45, 46` (boot strapping), `GPIO 43, 44` (UART0).

---

## 2. Option A — Quick Flash Using the Merged Factory Binary (`0x0`)

Ready-to-flash 16 MB factory binary (bootloader `0x0`, `partitions_s3_16mb.csv` `0x8000`, `ota_data_initial.bin` `0xf000`, firmware `0x20000`, and 3 MB Web UI + voice-prompts SPIFFS `0x820000`):

- **Default (`v0.2.4`, 48 kHz UAC2):** [`firmware/S3N16R8-USB-Audio-Autoswitch-48k.bin`](../../firmware/S3N16R8-USB-Audio-Autoswitch-48k.bin) (`11,665,408` bytes, SHA-256 `BB1FD95560DEAFC36E10F199E67DE620E55EA06DF8A1DEC537B4B88232BF61BF`)
- See [`firmware/README.md`](../../firmware/README.md) and [`firmware/SHA256SUMS.txt`](../../firmware/SHA256SUMS.txt) for hashes and alternate variants.

> Flashing at offset `0x0` overwrites NVS (`0x9000`) with `0xFF`, clearing saved Wi-Fi/config and booting into the fresh-flash **USB** default mode + **`Geelen-Audio`** onboarding AP. Replace `COM8` with your serial port (`/dev/ttyACM0` or `/dev/ttyUSB0` on Linux/macOS).

```sh
pip install esptool
esptool --chip esp32s3 --port COM8 --baud 460800 erase-flash
esptool --chip esp32s3 --port COM8 --baud 460800 write-flash 0x0 firmware/S3N16R8-USB-Audio-Autoswitch-48k.bin
```

---

## 3. Option B — Build & Flash from Source (PlatformIO)

- Keep all 8 voice prompt `.mp3` clips in `pareto-amp/data/audio/`.
- Keep `CONFIG_COMPILER_OPTIMIZATION_SIZE=y` (`-Os`) active in `sdkconfig.amped-esp32s3-idf` to avoid a Windows `xtensa-esp32s3-elf-gcc` ICE in `esp_lcd_panel_rgb.c` (if a parallel compile hits an ICE, retry without cleaning using `-j 1`).
- Run `-t upload` and `-t uploadfs` as **two separate commands**.

```sh
cd pareto-amp

# 1. Build & flash bootloader, partitions_s3_16mb.csv, otadata, and firmware
pio run -e amped-esp32s3-idf -t upload --upload-port COM8

# 2. Build & flash the 3 MB SPIFFS filesystem (Web UI + voice prompts)
pio run -e amped-esp32s3-idf -t uploadfs --upload-port COM8

# 3. Monitor serial output (115200 baud)
pio device monitor -e amped-esp32s3-idf --port COM8
```

---

## 4. Verification & First-Boot Setup

- **Expected serial boot checks:**
  - `SPI Flash Size : 16MB`
  - Partition table: `nvs 00009000`, `otadata 0000f000`, `phy_init 00011000`, `ota_0 00020000 (00400000)`, `ota_1 00420000 (00400000)`, `spiffs 00820000 (00300000)`
  - `Found 8MB PSRAM device` (`octal_psram`) → `SPI SRAM memory test OK`
  - `voice-cache: voice cache init complete: 1875456 bytes PSRAM across 8 slot(s)`
  - `encoder: up (A=12 B=13 SW=14, core 0, prio 4, poll=2ms timer)`
  - `mode-mgr: mode manager up (current source=USB)` *(fresh-flash default)*
  - `usb-audio: usb_pump up (core 0, prio 10, host 48000 Hz -> 44100 Hz)`
  - `arb: arbitrator initialized (state=usb enabled=1 ...)`
- **First-boot onboarding:**
  - Connect to the open hotspot **`Geelen-Audio`** (captive portal or `http://192.168.4.1/setup`).
  - Enter Wi-Fi credentials, **Hostname**, **Slave friendly name to hostname**, **Friendly name**, optional **Snapserver** (`host` or `host:port`), and keep **Keep USB soundcard active by default** enabled.
  - Ensure Snapserver (`/etc/snapserver.conf`) uses `codec = pcm`, `sampleformat = 44100:16:2`, `buffer = 1000`, `chunk_ms = 20`.
