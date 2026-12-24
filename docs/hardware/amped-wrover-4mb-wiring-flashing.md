# Amped-ESP32 (WROVER 4 MB) — Wiring & Flashing Guide

Target environment: `amped-esp32-idf` (`ESP32-D0WDQ6`, 4 MB Flash, 4 MB Quad PSRAM, custom partition table [`pareto-amp/partitions_4mb.csv`](../../pareto-amp/partitions_4mb.csv)) in companion fork [oskpozn/paretoamp-wrover-4mb](https://github.com/oskpozn/paretoamp-wrover-4mb).

See [amped-wrover.md](amped-wrover.md) for the general hardware notes and [Hardware variants](README.md) for all boards.

---

## 1. Hardware Wiring (`src/hal/boards/amped_wrover.h`)

### I2S DAC (UDA1334A / PCM5100A)

- Feed UDA1334A `VIN` from **`5V`** (its onboard 3.3 V regulator rejects Wi-Fi rail spikes cleanly).
- Leave **`GPIO13`** (active-HIGH external Class-D amp enable) **disconnected** if using a UDA1334A breakout whose `MUTE` pin is active-HIGH.

| Signal | ESP32-WROVER Pin | Notes |
| --- | --- | --- |
| I2S `BCK` / `BCLK` | **`GPIO26`** | `HAL_PIN_I2S_BCK` |
| I2S `WS` / `WSEL` / `LRCK` | **`GPIO25`** | `HAL_PIN_I2S_WS` |
| I2S `DATA` / `DIN` | **`GPIO22`** | `HAL_PIN_I2S_DATA` |
| Amp Enable *(external amp only)* | **`GPIO13`** | `HAL_PIN_AMP_EN` (active HIGH — leave unconnected for UDA1334A) |
| WS2812B Status LED *(optional)* | **`GPIO12`** | `HAL_PIN_WS2812` (`MTDI` strapping pin — must stay idle-low/floating safe at reset) |
| DAC `VIN` / `GND` | **`5V`** / **`GND`** | Connect ground to ESP32 `GND` |

### EC11 Rotary Encoder (`HAL_HAS_ENCODER = 1`, Internal Pull-Ups Enabled)

- Power breakout boards from **`3.3V`** (never `5V`, so pull-up resistors never drive >3.6 V into GPIOs).
- For bare mechanical EC11 switches with no PCB, wire the common pins directly to `GND` and rely on `GPIO_PULLUP_ENABLE`.

| EC11 Pin | ESP32-WROVER Pin | Macro |
| --- | --- | --- |
| `CLK` (`A`) | **`GPIO32`** | `HAL_PIN_ENC_A` |
| `DT` (`B`) | **`GPIO33`** | `HAL_PIN_ENC_B` |
| `SW` (`KEY`) | **`GPIO14`** | `HAL_PIN_ENC_SW` |
| `GND` | **`GND`** | Common ground |
| `+` *(breakout PCB only)* | **`3.3V`** | Never connect `+` to `5V` |

### Reserved / Forbidden GPIOs (Do Not Use)

- `GPIO 6–11`: Internal SPI Flash
- `GPIO 16–17`: PSRAM
- `GPIO 1, 3`: UART0 TX/RX (console/flash)

---

## 2. Option A — Quick Flash Using the Standalone 4 MB Binary (`0x0`)

Pre-built merged 4 MB factory image (`bootloader` `0x1000`, `partitions_4mb.csv` `0x8000`, `factory` app `0x10000`, and `832 KB` Web UI SPIFFS `0x330000`) published in [oskpozn/paretoamp-wrover-4mb](https://github.com/oskpozn/paretoamp-wrover-4mb):

- Binary: `firmware/Wrover-4mb-Autoswitch-DLNA-Airplay-spotify.bin` (`4,194,304` bytes)
- SHA-256: `DB9B970D4DF11956E7C9ABE9903B21B5BCF754A99BB49DCFEFB6011E369F3709`

> Writing at `0x0` overwrites NVS (`0x9000`) with `0xFF`, clearing saved Wi-Fi/config. Use **`--baud 115200`** on CP2102 USB-UART adapters to prevent packet dropouts.

```sh
pip install esptool
esptool --chip esp32 --port COM4 --baud 115200 erase-flash
esptool --chip esp32 --port COM4 --baud 115200 write-flash 0x0 firmware/Wrover-4mb-Autoswitch-DLNA-Airplay-spotify.bin
```

*(If `esptool` stalls at `Connecting...`, hold **BOOT**, tap **RESET** once, and release **BOOT** after `Writing at...` starts.)*

---

## 3. Option B — Build & Flash from Source (PlatformIO)

Use the dedicated [oskpozn/paretoamp-wrover-4mb](https://github.com/oskpozn/paretoamp-wrover-4mb) repository where voice-prompt `.mp3` clips are omitted from `pareto-amp/data/audio/` so SPIFFS fits inside `832 KB` (`0x330000`, `0xD0000`):

```sh
git clone https://github.com/oskpozn/paretoamp-wrover-4mb.git
cd paretoamp-wrover-4mb/pareto-amp

# 1. Build & flash bootloader, partitions_4mb.csv, and firmware (always run upload before uploadfs)
pio run -e amped-esp32-idf -t upload --upload-port COM4

# 2. Build & flash the 832 KB Web UI SPIFFS image
pio run -e amped-esp32-idf -t uploadfs --upload-port COM4

# 3. Monitor serial output (115200 baud)
pio device monitor -e amped-esp32-idf --port COM4
```

---

## 4. Verification & First-Boot Setup

- **Expected serial boot checks:**
  - `SPI Flash Size : 4MB`
  - Partition table: `nvs 00009000`, `phy_init 0000f000`, `factory 00010000 (00320000)`, `spiffs 00330000 (000d0000)`
  - `Found 4MB PSRAM device` → `SPI SRAM memory test OK`
  - `Config: SPIFFS mounted at /spiffs`
  - `encoder: up (A=32 B=33 SW=14, core 0, prio 4, poll=2ms timer)`
  - `voice-cache: voice cache init complete: 0 bytes PSRAM across 8 slot(s)` *(expected when voice MP3s are excluded)*
  - `wifi_init: udp mbox: 32`, `tcp mbox: 32`, `tcp rx win: 32768`, `tcpip mbox: 64`
- **Wi-Fi onboarding:** Join AP **`Geelen-Audio`**, open `http://192.168.4.1/`, and save your home Wi-Fi credentials.
- **Snapserver (`/etc/snapserver.conf`):** Configure `codec = pcm`, `sampleformat = 44100:16:2`, `buffer = 1000`, `chunk_ms = 20`.
- **Network / Auto-Switch mode:** Fresh 4 MB WROVER builds default to `Network` (`Snapclient`) with AirPlay 1 + Spotify Connect Auto-Switch (DLNA kept standalone in Web UI **Mode** to save internal DRAM).
