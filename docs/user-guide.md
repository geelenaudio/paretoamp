# User guide

## First-time setup

1. Power the device. Fresh ESP32-S3 boards default to **USB audio** mode and start an open setup AP **`Geelen-Audio`** if no Wi-Fi credentials are verified.
2. Connect your phone/PC to **`Geelen-Audio`** (`http://192.168.4.1/` or OS captive portal).
3. Enter your home Wi-Fi **SSID** / **Password**, set **Hostname** (`<hostname>.local/`), toggle **Slave friendly name to hostname** (or set a separate **Friendly name**), optionally set your **Snapserver** host/port, keep **Keep USB soundcard active by default** enabled, and tap **Validate & save**.
4. The device probes the Wi-Fi credentials without dropping **`Geelen-Audio`**, saves all configuration on success, reboots onto your home Wi-Fi (`~5 s`), and redirects after **8 s** (`http://<hostname>.local/` on Windows, probed `http://<ip>/` on mobile/non-Windows, with a 1-tap **Copy address** button).

## Wi-Fi

- **Station mode:** Reached via **`http://<hostname>.local/`** (default `http://geelen-audio.local/`) or router DHCP IP.
- **AP fallback:** First-boot unconfigured devices broadcast **`Geelen-Audio`**. After onboarding, SoftAP fallback uses your configured **Friendly name**. The reconnect ladder never interrupts an active onboarding session.
- Details: [wifi_onboarding.md](wifi_onboarding.md).

## USB audio (S3 default mode) & USB + Auto-Switch

On **Amped-ESP32-S3-N16R8**, **USB audio** is the fresh-flash default mode. Plugging the native USB OTG port (`GPIO 19/20`) into Windows, macOS, iOS, or Android enumerates a **48 kHz 16-bit stereo Adaptive UAC2 speaker** named after the device's **Friendly name** (microphone disabled, `~34.4 ms` end-to-end device latency).

- **USB + Auto-Switch ON** *(pre-enabled during Wi-Fi onboarding)*: keeps USB active by default while Snapclient, AirPlay 2/1, Spotify Connect, and DLNA preempt/mute USB automatically and return via configurable `Encoder mute to disconnect` / per-protocol `Stop track to disconnect` timers.
- **USB + Auto-Switch OFF:** standalone PC USB soundcard (network receivers stay idle).

*(Note: Classic Bluetooth A2DP is disabled on S3 in this build; WROVER boards maintain Classic Bluetooth A2DP in [oskpozn/paretoamp-wrover-4mb](https://github.com/oskpozn/paretoamp-wrover-4mb).)*

## Direct Network Streaming (AirPlay 2/1, Spotify Connect, DLNA & Snapcast)

- **Snapcast (`Network` mode):** Connects to your Snapserver (`port 1704`) with bidirectional `Client.SetVolume` sync, `10 s` `kTime` heartbeat, `60 s` server presence verify, and in-place Auto-Switch for AirPlay, Spotify Connect, and DLNA.
- **Spotify Connect (`cspot`):** On-device Spotify Connect Zeroconf receiver (`_spotify-connect._tcp`, periodically refreshed every `90 s`) — no external `librespot` host required.
- **AirPlay 2 / 1 (`_airplay._tcp` + `_raop._tcp:7000`):** PTP multi-room sync and RAOP fallback.
- **DLNA / UPnP:** Advertises renderer on SSDP `1900` (`http://<ip>/dlna/desc.xml`).

## Identity / mDNS & EC11 Encoder

- **Overview**, **Wi-Fi onboarding**, and **About → Identity** edit **Friendly name** (`device_name`, reflected in browser title, sidebar brand, fallback AP SSID, USB descriptor, mDNS, Spotify, AirPlay, DLNA) and **Hostname** (`http://<hostname>.local/`).
- **EC11 Rotary Encoder** (`GPIO 12/13/14` on S3, [encoder_steering.md](encoder_steering.md)): rotate adjusts the active target using per-target step sliders (`±3%` / `±2%` USB default), short press mutes, double click (`< 400 ms`) skips track on Spotify/USB, and hold (`>= 401 ms`) temporarily switches `Software <-> Hardware Master` while blinking the green TX LED.

## Web UI

- **Language & Theme:** Instant **English / Polish** switcher (flag button in header) and light/dark theme toggle.
- **Overview (`MASTER VOLUME` & Status LED):** Master volume readout, protocol/output summary, and WS2812 RGB Status LED steering (`GPIO 48`: Off, Solid, Protocol Mapped, Rainbow; Static/Breathing).
- **Audio:** Independent Master ceiling × protocol soft volumes, `Software` / `Hardware` mode, configurable double-click & hold timers, `Encoder mute to disconnect`, per-protocol `Stop track to disconnect`, per-target knob step sliders, and per-protocol **At 0% volume** (`Keep unmuted` / `Mute`) toggles.
- **Logs:** Live SSE viewer with `[Audio] 1s log` and **`Serial TX logs (green LED)`** switches (muting UART0 green TX flashes while preserving SSE logs and encoder Hold blinks).
- **EQ:** Parametric curve. Amped caps at 10 bands (software, always
  ganged — independent L/R is Louder-only; the Amped cascade is already at
  the Core 1 budget). Louder caps at 15 on-chip; default is one shared L/R
  curve. On Louder, **Unlink L/R** edits channels separately, with **Copy
  L→R / R→L** and **Relink** (uses Left). See [eq.md](eq.md).
- **Wi-Fi:** Validate then commit (same flow as the captive portal).
- **Reset:** Scoped reset via `/api/reset`.

## EQ presets

Presets apply to the live curve (both L/R on Louder when unlinked). A
15-band Louder preset loaded on Amped keeps all bands in storage; only
the first 10 of the **left** curve are applied.
