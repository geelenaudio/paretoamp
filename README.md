# Pareto Amp — ESP32-S3-N16R8 (Low-Latency USB Audio, AirPlay 2 / 1, Spotify Connect, DLNA & Auto-Switch)

**Licence:** GPL-3.0-or-later — [COPYING](COPYING), [docs/licensing.md](docs/licensing.md).

Built on [geelenaudio/paretoamp](https://github.com/geelenaudio/paretoamp), tailored for **ESP32-S3-N16R8** (`16 MB` Quad Flash / `8 MB` Octal PSRAM) wired to a **UDA1334A / PCM5100A** I2S DAC and **EC11** rotary encoder:
- **ESP32-S3-N16R8 (`16 MB` Flash / `8 MB` Octal PSRAM)** — *this repository ([oskpozn/paretoamp-S3N16R8](https://github.com/oskpozn/paretoamp-S3N16R8), `amped-esp32s3-idf`)*
- **ESP32-WROVER (`4 MB` Flash / `4 MB` PSRAM)** — companion repository: [oskpozn/paretoamp-wrover-4mb](https://github.com/oskpozn/paretoamp-wrover-4mb)

### What This Firmware Adds on ESP32-S3-N16R8

> **Newest release (`v0.2.8.1`, `main` & `feat/encoder`):** **`v0.2.8.1 — ESP32-S3-N16R8 (S3N16R8)`** ([`firmware/S3N16R8-USB-Audio-Autoswitch-48k-v0.2.8.1.bin`](firmware/S3N16R8-USB-Audio-Autoswitch-48k-v0.2.8.1.bin), [release notes](docs/release-v0.2.8.1.md), [PL flashing guide](docs/instrukcja-flashowania-pl.md)) — Adaptive UAC2 (`Windows`, `macOS`, `iOS`, `Android`), cross-OS relative HID knob steering, USB PI clock-drift tracker with `6×128` DMA / `62/3 ms` prefill (`2205`-frame / `50 ms` ring target, `~47 ms` jitter margin, `~67 ms` total latency, `now > last` idle-stop race fix, filtered/slew-limited PI tracker, `32`-pkt OUT FIFO, `TinyUSB` prio `19` / `usb_pump` prio `16`), **Snapclient Q16.16 linear rate-trim resampler** + bounded `EAGAIN` retries, **AirPlay 2 + RAOP** (`0%` unmuted by default), per-protocol **At 0% volume** (`Keep unmuted` / `Mute`) flag, Auto-Switch mixer protocol flags, **out-of-the-box defaults synced from `COM8`** (`Protocol/Static` LED, `usb_auto_switch=true`, protocol volumes, EQ on + Auto headroom, all logs off), deterministic hostname-based USB identity, **`Software` / `Hardware` Volume Mode** with UI-configurable EC11 hold override & double-click track skip, decoupled `Encoder mute to disconnect` and per-protocol `Stop track to disconnect`, **bidirectional Snapclient → Snapserver `Client.SetVolume` sync**, **onboard WS2812 RGB Status LED (`GPIO 48`) with LED steering**, [OpenWrt 2.4 GHz Wi-Fi tuning guide](docs/wifi_24ghz_tuning.md), and a **bilingual EN/PL Web UI**.

- **Low-Latency (`~67 ms`) `48 kHz` Adaptive UAC2 USB Soundcard *(Fresh-Flash Default)*:** Stereo speaker-only TinyUSB UAC2 + HID Consumer Control composite gadget on native USB OTG (`GPIO 19/20`, `CFG_TUD_AUDIO_ENABLE_FEEDBACK_EP=0`, self-powered `2 mA`, `FRONT_LEFT|FRONT_RIGHT`, `.bcdDevice = 0x0103`, deterministic Friendly Name / hostname serial USB descriptors) with `TinyUSB` task prio `19` (Core 0, above `tiT`), `usb_pump` prio `16` (Core 1), `32`-packet UAC OUT FIFO, `48 kHz → 44.1 kHz` Q16.16 resampling + PI clock-drift tracker (`kUsbTargetFrames = 2205`, `±2000 ppm` integrator preserved across transient rebuffers, `192 B` `StreamBuffer` trigger), `6 × 128` I2S DMA (`~17.4 ms`), `70/3 ms` prefill/low-water (`~47 ms` jitter margin), linear Windows dB-to-% mapping (`bRes = 32`), and cross-OS relative HID volume/mute/skip sync.
- **UI-Switchable `[Audio] 1s log`, `Serial TX logs (green LED)` & Onboard LEDs:** Periodic `[Audio] buf=... dma_wait=...` stats are **off by default** (`POST /api/audio-stats-log`), and normal UART0 serial TX output can be silenced live via **`Serial TX logs (green LED)`** on the **Logs** page (`POST /api/uart-logs`) so the green TX LED stops flashing during `cspot`/Snapclient/knob bursts while preserving Web UI SSE logs and always keeping the `encoder: Hold override` green indicator active. Onboard **WS2812B RGB Status LED** (`HAL_HAS_WS2812=1`, **`GPIO 48`**) is controlled from **Overview → Status LED** (`POST /api/led`).
- **Spotify Connect (`cspot`) & AirPlay 2 / 1:** AirPlay 2 + RAOP (`_airplay._tcp` + `_raop._tcp:7000`, `240/40 ms` prefill) alongside `cspot` (`_spotify-connect._tcp`, `/spotify_info`, `90 s` periodic mDNS service re-announce before `120 s` SRV/A TTL expiry, `librespot` Zeroconf `getInfo`, `login5`, stale-`Notify` handover), **DLNA/UPnP** (`SSDP:1900`), and **Snapcast** (`:1704` with `10 s` `kTime` heartbeat, `10/5/3 s` TCP keepalive, and silent `60 s` `Client.GetStatus` reconnect).
- **Dual-Mode In-Place `AudioArbitrator` (`USB + Auto-Switch` or `Snapcast + Auto-Switch`):** Preempts smoothly with epoch-guarded `AudioEngine::flush()`, decoupling **Encoder mute to disconnect** (`MuteWait` `1 s – 20 m`, default `4 s`) from per-protocol **Stop track to disconnect** (`Snapclient` `1 s – 10 m`, `Spotify` `1 s – 10 m`, `AirPlay` `30 s – 60 m`).
- **EC11 Rotary Encoder + Bilingual EN/PL Web UI ([docs/encoder_steering.md](docs/encoder_steering.md)):** Independent Master × Active App gain (`Software` / `Hardware` mode), configurable per-target knob steps (`1% / 2% / 3% / 5% / 10% / 20% / Custom` for Master & protocols; even `2%–20%` for USB Host), **per-protocol At 0% volume** (`Keep unmuted` / `Mute`) flag, `< 400 ms` double-click track skip (Spotify & USB HID), `>= 401 ms` Hold override with Green TX LED blink, friendly-name SoftAP fallback after onboarding, and `10`-band Core 1 O2 software PEQ.

---

## Architecture & Audio Pipeline

### 1. Core Split, Producers & Audio Output Pipe

```mermaid
flowchart LR
    subgraph CORE0["Core 0 (Networking, USB PHY & Protocol Tasks)"]
        USBPHY["TinyUSB UAC2 Task (prio 19) + RX ISR<br/>(48 kHz 16-bit Stereo, Adaptive UAC2)"]
        CSPOT["cspot Player + Mercury<br/>(Spotify Connect ZeroConf)"]
        DLNA_SSDP["dlna-ssdp (8 KiB)<br/>(SSDP:1900 + SOAP)"]
        WIFI["Wi-Fi + LwIP TCP/IP + Captive DNS / Option 114"]
    end

    subgraph CORE1["Core 1 (Low-Jitter Audio Path & Control Plane)"]
        USBPUMP["usb_pump (prio 16)<br/>48->44.1 kHz Q16.16"]
        SNAP["Snapclient (:1704, prio 5)"]
        AP1["AirPlay 2 / RAOP (:7000, prio 5)"]
        MP3["dlna-mp3 Helix (prio 5)"]
        ARB["AudioArbitrator<br/>(Usb / Snapclient / AirPlay2 / Spotify / DLNA)"]
        RING[(PSRAM SPSC Ring<br/>88,200 frames)]
        AUDIO["audio_task (prio 20)<br/>10-Band O2 PEQ -> Vol/Mute"]
        HTTP["esp_http_server (prio 10)<br/>SPA + API + /spotify_info + SSE"]
        I2S["I2S TX DMA<br/>6x128 (USB ~17.4ms) / 16x512 (~186ms)<br/>BCK=6, WS=4, DATA=5"]
        DAC["UDA1334A I2S DAC -> Line Out"]
        USBPUMP --> ARB
        SNAP --> ARB
        AP1 --> ARB
        MP3 --> ARB
        ARB -->|"feedPCM()"| RING
        RING --> AUDIO --> I2S --> DAC
    end

    USBPHY -->|"24 KiB StreamBuffer"| USBPUMP
    CSPOT --> ARB
    ENC["EC11 Encoder (GPIO12/13/14)"] --> AUDIO
    HTTP --> AUDIO
```

### 2. In-Place Auto-Switching State Machines

Fresh builds default to **`USB` mode with `USB + Auto-Switch` enabled**:

```mermaid
stateDiagram-v2
    [*] --> USB: "Fresh-flash default (48 kHz Adaptive UAC2, ~34.4 ms, 6x128 DMA)"

    USB --> Snapclient: "Non-silent Snapcast PCM"
    Snapclient --> USB: "~3 s Snapcast silence"

    USB --> AirPlay2: "AirPlay 2 / RAOP stream (mutes USB)"
    USB --> SpotifyConnect: "cspot PLAY (mutes USB)"
    USB --> DLNA: "UPnP SOAP Play (mutes USB)"

    AirPlay2 --> MuteWait_Idle: "Mute / Stop track"
    SpotifyConnect --> MuteWait_Idle: "Mute / Stop track"
    DLNA --> MuteWait_Idle: "Explicit Mute / Stop"

    MuteWait_Idle --> AirPlay2: "Unmuted / Resumed"
    MuteWait_Idle --> SpotifyConnect: "Unmuted / Resumed"
    MuteWait_Idle --> DLNA: "Unmuted / Resumed"
    MuteWait_Idle --> USB: "Timer expired -> return cleanly to USB"
```

When configured in **`Network` (Snapcast) + Auto-Switch** mode (`16 × 512` DMA, `750/150 ms` prefill):

```mermaid
stateDiagram-v2
    [*] --> Snapclient: "Boot in Network Mode (prefill 750 ms)"

    Snapclient --> AirPlay2: "AirPlay 2 / RAOP (prefill 240 ms)"
    Snapclient --> SpotifyConnect: "cspot PLAY (prefill 300 ms)"
    Snapclient --> DLNA: "UPnP SOAP Play"

    AirPlay2 --> MuteWait_Idle: "Mute / Stop track"
    SpotifyConnect --> MuteWait_Idle: "Mute / Stop track"
    DLNA --> MuteWait_Idle: "Explicit Mute / Stop"

    MuteWait_Idle --> Snapclient: "Timer expired -> restore 750 ms prefill"
```

---

## Hardware Wiring (ESP32-S3-N16R8 + UDA1334A + EC11 Encoder)

Full wiring & verification walkthrough: [docs/hardware/amped-s3-n16r8-wiring-flashing.md](docs/hardware/amped-s3-n16r8-wiring-flashing.md).

| Signal | ESP32-S3 Pin | Notes |
| --- | --- | --- |
| DAC `VIN` / `GND` | **`5V`** / **`GND`** | `5V` lets the UDA1334A LDO absorb Wi-Fi rail spikes |
| I2S `BCLK` (`BCK`) | **`GPIO6`** | `HAL_PIN_I2S_BCK` |
| I2S `WSEL` (`WS` / `LRCK`) | **`GPIO4`** | `HAL_PIN_I2S_WS` |
| I2S `DIN` (`DATA`) | **`GPIO5`** | `HAL_PIN_I2S_DATA` |
| Amp Enable *(external Class-D only)* | **`GPIO7`** | Leave disconnected on UDA1334A breakouts |
| EC11 `CLK` (`A`) / `DT` (`B`) / `SW` | **`GPIO12`** / **`GPIO13`** / **`GPIO14`** | Power breakouts from **`3.3V`** (never `5V`); internal pull-ups enabled |
| Media switches *(optional, `INPUT_PULLUP` → `GND`)* | **`GPIO16`** / **`GPIO17`** / **`GPIO18`** | `Prev` (`16`) · `Pause/Play`, hold `≥700 ms` → `Stop` (`17`) · `Next` (`18`); works on Spotify & USB HID |

- **Onboard LEDs:** **WS2812B RGB (`GPIO 48`, `HAL_HAS_WS2812=1`)** for Color/Protocol status steering + **Red** = status/power · **Green** = UART0 TX (toggled via `Serial TX logs (green LED)` & `[Audio] 1s log`, always blinks during encoder Hold override) · **Blue** = flashing.

- **Reserved GPIOs:** `GPIO 35, 36, 37` (Octal PSRAM) · `GPIO 19, 20` (USB OTG Audio) · `GPIO 0, 3, 45, 46` (strapping) · `GPIO 43, 44` (CH343 UART0).

---

## Flashing Guide

### Option A — Flash Prebuilt Factory Binary (`0x0`)

Default `16 MB` factory binary (`bootloader` + `partitions_s3_16mb.csv` + `ota_data` + `app` + `3 MB` SPIFFS Web UI & 8 voice prompts):

- **Newest / Default (`v0.2.8.1`, `48 kHz` Adaptive UAC2 `62/3 ms` + USB resume fix + Snapclient resampler + synced defaults + AirPlay 2 + EN/PL UI):** [`firmware/S3N16R8-USB-Audio-Autoswitch-48k-v0.2.8.1.bin`](firmware/S3N16R8-USB-Audio-Autoswitch-48k-v0.2.8.1.bin) (`11,665,408` bytes, SHA-256 `9D5998934132B5B7B9BBBBBB1E56604B868588CF3B54B63E68369AF466936BA5`)
- All variants & checksums: [`firmware/README.md`](firmware/README.md) · [`firmware/SHA256SUMS.txt`](firmware/SHA256SUMS.txt)

```sh
pip install esptool
esptool --chip esp32s3 --port COM8 --baud 460800 erase-flash
esptool --chip esp32s3 --port COM8 --baud 460800 write-flash 0x0 firmware/S3N16R8-USB-Audio-Autoswitch-48k-v0.2.8.1.bin
```

### Option B — Build & Flash from Source (PlatformIO)

Use Python 3.11–3.13 with PlatformIO Core `6.1.19` (avoid `6.2.0`) and keep `CONFIG_COMPILER_OPTIMIZATION_SIZE=y` (`-Os`) enabled in `sdkconfig.amped-esp32s3-idf`. Run `-t upload` and `-t uploadfs` as **two separate commands**:

```sh
git clone https://github.com/oskpozn/paretoamp-S3N16R8.git
cd paretoamp-S3N16R8/pareto-amp

pio run -e amped-esp32s3-idf -t upload --upload-port COM8
pio run -e amped-esp32s3-idf -t uploadfs --upload-port COM8
```

---

## First-Boot Onboarding

1. Fresh boards boot in **USB audio** mode (`current source=USB`) and broadcast the open setup hotspot **`Geelen-Audio`**.
2. Connect from Windows, Android, or iOS (`http://192.168.4.1/` or OS captive portal), enter Wi-Fi credentials, **Hostname**, **Slave friendly name to hostname**, **Friendly name**, optional **Snapserver** (`192.168.0.152:1704`), and leave **Keep USB soundcard active by default** enabled.
3. Save — after reboot (`~5 s`), Windows redirects to `http://<hostname>.local/` and non-Windows clients target the router DHCP IP `http://<ip>/` (`8 s` window with 1-tap **Copy address**).

Configure Snapserver (`/etc/snapserver.conf`) for uncompressed PCM:

```ini
codec = pcm
sampleformat = 44100:16:2
buffer = 1000
chunk_ms = 20
```

---

## Documentation

- [Changelog & Release Notes](docs/changes.md) — Consolidated history (`v0.2.0` → `v0.2.8.1`) · [`v0.2.8.1` Release Notes](docs/release-v0.2.8.1.md) · [Instrukcja flashowania (PL)](docs/instrukcja-flashowania-pl.md)
- [Encoder Steering](docs/encoder_steering.md) — EC11 hardware, `Software`/`Hardware` modes, Hold override, double-click skip, per-target knob steps, & `MuteWait`
- [Architecture](docs/architecture.md) · [Audio Modes](docs/audio_modes.md) · [Control Plane](docs/control_plane.md)
- [Wi-Fi Onboarding](docs/wifi_onboarding.md) · [Using the Firmware](docs/using-firmware.md) · [Operating Guide](docs/operating_guide.md) · [User Guide](docs/user-guide.md)
- [Board Variants](docs/board_variants.md) · [Development](docs/development.md) · [Roadmap](docs/roadmap.md)
- [Amped-S3-N16R8 Wiring & Flashing](docs/hardware/amped-s3-n16r8-wiring-flashing.md) · [Amped-WROVER 4 MB Wiring & Flashing](docs/hardware/amped-wrover-4mb-wiring-flashing.md) · [Hardware Index](docs/hardware/README.md)
- [EQ Guide](docs/eq.md) · [REST API Reference](docs/api.md) · [Docs Home](docs/README.md)
