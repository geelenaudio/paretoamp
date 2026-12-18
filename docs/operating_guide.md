# Operating guide

A practical guide for using the ESP32-S3-N16R8 Pareto Amp once powered on. To flash a prebuilt factory binary, see [Using the firmware](using-firmware.md) or [Amped-S3-N16R8 Wiring & Flashing](hardware/amped-s3-n16r8-wiring-flashing.md). For internal design, see [Architecture](architecture.md).

## What you should hear at boot

Around 3–5 seconds after power-up, the device speaks two short clips back-to-back:

1. **Either "Wi-Fi connected" or "Wi-Fi not connected"** — depending on whether saved Wi-Fi credentials succeeded.
2. **The mode clip for the currently selected source** — `"USB mode"` *(fresh-flash default on S3)*, `"Snapcast mode"`, `"DLNA mode"`, or silent on Test-tone mode.

If you turn voice feedback off in **Settings** (`About`), the device boots silent.

## First-time setup

1. **Power on.** Fresh S3 boards boot in **USB audio** mode (`current source=USB`) and, without Wi-Fi credentials, start the open setup hotspot:
   - SSID: `Geelen-Audio` (open, no password)
2. You hear `"Wi-Fi not connected"` + `"USB mode"`. Even before Wi-Fi is configured, plugging the native USB-C OTG port into a computer immediately enumerates the `48 kHz` **Pareto Amp** USB speaker.
3. **Connect your phone or laptop** to `Geelen-Audio`.
   - Windows detects the captive portal (`http://192.168.4.1/.well-known/captive-portal` via DHCP Option 114, or `msftconnecttest.com/redirect` → `302 http://192.168.4.1/setup`). *(Note: if your PC also has an active Ethernet internet cable plugged in, its lower route metric routes `msftconnecttest.com` over Ethernet — open `http://192.168.4.1/` directly or unplug Ethernet during onboarding.)*
   - Android/iOS pop their captive sheet, or you can browse directly to [http://192.168.4.1/](http://192.168.4.1/). (`Open full controls` opens `/index.html#/overview`.)
4. **Configure everything in one step** on the onboarding sheet:
   - Pick your home 2.4 GHz **SSID** and **Password**.
   - Set **Hostname** (`.local/` address) and toggle **Slave friendly name to hostname** (or customize **Friendly name** independently).
   - Optionally enter **Snapserver** (`host` or `host:port`, default `1704`).
   - Keep **Keep USB soundcard active by default; mute USB when Snapcast, AirPlay 1, DLNA, or Spotify plays** checked (`usb_auto_switch`, pre-enabled by default).
   - Tap **Validate & save**. Credentials are verified without dropping the hotspot.
5. On validation success, the device reboots (~1.2 s delay) onto your Wi-Fi and redirects after **8 s** (with a 1-tap **Copy address** button on mobile):
   - **Windows:** opens `http://<hostname>.local/` (mDNS).
   - **Non-Windows (Android / iOS / macOS / Linux):** targets the probed router IP `http://<ip>/` directly (showing `.local/` as an alternate link).

If credentials fail validation (`AUTH_FAIL` / `NO_AP_FOUND`), the board stays on `Geelen-Audio` so you can retry immediately.

## Switching modes & Auto-Switch

On **ESP32-S3-N16R8**, the default fresh-flash workflow is **USB + Auto-Switch** (or switch to **Snapcast + Auto-Switch**, standalone **AirPlay 1**, **Spotify Connect**, **DLNA**, or **Test tone** on the **Mode** page; Classic Bluetooth is disabled on S3).

| Mode | Who plays | When to use |
|---|---|---|
| **USB audio** *(fresh-flash default)* | Desktop / Mobile over Adaptive UAC2 (`48 kHz` → `44.1 kHz`, `~34.4 ms` on Windows/macOS/iOS/Android) | Low-latency soundcard; with **USB Auto-Switch** on, Snapcast/AirPlay 2/Spotify/DLNA preempt USB and return automatically |
| **Snapcast (`Network`)** | A Snapserver on your LAN (`:1704`) | Multi-room sync; with **Auto-Switch** on, AirPlay 2, Spotify Connect, and DLNA hijack in-place with configurable `MuteWait` & stop-track return |
| **AirPlay 2 / 1** | Apple AirPlay 2 & RAOP (`_airplay._tcp` / `_raop._tcp:7000`) | Standalone AirPlay receiver |
| **Spotify Connect** | Spotify app (`_spotify-connect._tcp` / `cspot`) | Standalone Spotify Connect speaker |
| **DLNA** | Any UPnP controller (`SSDP:1900`) | Standalone DLNA renderer |
| **Test tone** | On-device generator | Diagnostic / speaker check (sine / square / pink / log sweep) |

- Switching `AudioSource` in Web UI **Mode** persists NVS and **reboots** (`~4.5 s` onto Wi-Fi).
- Toggling **Auto-Switch** in **Network** mode applies live without rebooting; toggling **USB Auto-Switch** in **USB** mode reboots cleanly to adjust DMA latency (`6×128` vs `16×512`) and start/stop background network receivers.
- **EC11 Rotary Encoder ([encoder_steering.md](encoder_steering.md)):**
  - Rotate steers Active App (`Software` mode, default `±3%` network / `±2%` USB) or Master (`Hardware` mode, default `±3%`); every target's step size is configurable in **Audio** (`1%–50%` Master/protocols, even `2%–20%` USB Host).
  - Short click toggles mute (triggers **Encoder mute to disconnect**, `1 s – 20 m`, default `4 s`).
  - Double click (`< 400 ms` default, `100–2000 ms` configurable) skips to the next track on Spotify or USB Audio.
  - Hold (`>= 401 ms` default, `150–3000 ms` configurable) temporarily steers the opposite target (`Software <-> Hardware Master`) while blinking the onboard Green TX LED (`U0TXD`).
- **Logs Page (`[Audio] 1s log`, `Serial TX logs (green LED)` & Board LEDs):**
  - `[Audio] 1s log` (`POST /api/audio-stats-log`, default `OFF`) toggles 1 Hz `[Audio]` buffer/DMA diagnostics.
  - **`Serial TX logs (green LED)`** (`POST /api/uart-logs`, default `ON`) turns normal UART0 serial TX logging off to stop `cspot`/Snapclient/knob logs from flashing the onboard green TX LED while keeping Web UI SSE logs and the `encoder: Hold override` green TX indicator active at all times.
  - Onboard **WS2812B RGB LED (`GPIO 48`)** is configurable on **Overview → Status LED** (`Off`, `Solid`, `Protocol Mapped`, `Rainbow Cycle`; `Static` / `Breathing`).
- **Bilingual Web UI:** Switch live between **English** and **Polish** via the flag toggle in the top header.

See [audio_modes.md](audio_modes.md) for the full breakdown.

## Pairing Bluetooth

The stack stays **one phone** (`CONFIG_BT_ACL_CONNECTIONS=1`). It is
inquiry-visible only during a **3-minute pairing window** after A2DP
starts, after the phone disconnects, or when you tap **Pair new device**
on Overview. While connected it is connectable but hidden from scan
lists. After the window it is quiet: the last bonded phone can still
reconnect; nobody new will see it in a scan.

1. Put the device in Bluetooth mode. It advertises as the friendly name
   (default `Pareto Amp`).
2. During the pairing window, choose it from the phone's Bluetooth
   settings.
   - Modern phones often use SSP and never ask for a PIN.
   - For legacy PIN_REQ, the PIN is set under **About → Identity**
     (default `1234`). Changing the PIN does not unpair phones;
     **Reset → Bluetooth pairings** does.
   - You will hear a "Pairing" voice prompt while a PIN request is in
     flight.
3. On successful connect, you will hear "Bluetooth connected". The LED
   pairing pulse stops; the device drops out of scan lists.
4. Phone volume keys (AVRCP Target absolute volume) move the amp's
   ganged 0–100% level and persist like the Web UI. On Amped that is
   software gain; on Louder it is the TAS digital fader — the phone icon
   still tracks the same percent. Play/pause stays on the phone (A2DP
   audio-state); this firmware does not handle transport keys.
5. Music plays only AFTER the connect prompt finishes — that is by
   design so you don't lose the first second of a song.

The last paired device is remembered and will reconnect on next
power-on (quiet mode still accepts that bond).

## Snapcast quick-start

1. Set up snapserver somewhere on your LAN. A Raspberry Pi running
   `snapserver` + `librespot` (for Spotify) is a popular choice.
2. In the Web UI, set Mode to Snapcast and enter your snapserver host /
   port. Default port is `1704` (the audio stream port; not 1705 which
   is the JSON-RPC control channel).
3. The snap task reconnects automatically when you save host/port — no
   reboot needed.

## DLNA / UPnP

DLNA is always available when `dlna_enabled` is on, regardless of the
selected mode (except test tone). To play to the device:

1. From your phone or laptop, open a DLNA controller app and choose
   `Pareto Amp` (or whatever you renamed it to).
2. Pick a track and hit Play. The device acknowledges within a second.
3. Volume / pause / next-track all work through standard UPnP
   AVTransport / RenderingControl actions.

A DLNA `Play` arriving during the boot mode clip waits up to 15 s for
the prompt to finish before starting music — so the user always gets
the spoken mode confirmation.

## Troubleshooting

### "I don't hear the boot prompts"

- Check Voice Feedback in the Web UI Settings page; if it is off, no
  prompts are spoken.
- Check the amp enable line — GPIO 13 must go HIGH within ~50 ms of
  I2S init. If you are seeing audio later but not at boot, this might
  be a hardware mod issue.
- Boot prompts play as soon as the PCM cache is ready (no Bluedroid
  settle delay). If you only hear silence past 10 s, look at the serial
  log for `voice-fb` warnings.

### "Bluetooth connects but I don't hear music"

- Did you hear "Bluetooth connected" first? If yes, the prompt path
  works; check that the phone is actually streaming (and not muted on
  the phone side).
- If you hear nothing after the connect prompt, look at the serial log
  for `A2DP Audio state: 1` (started). No started → the phone is not
  streaming yet.
- If the prompt is also missing, the boot pair may still be in flight —
  wait 10 s and try again.

### "192.168.4.1 doesn't load"

- Make sure your phone is connected to `Geelen-Audio` (not your home
  Wi-Fi). Most phones automatically switch to the network that has
  Internet, which is the wrong direction here — turn cellular data off
  while you set up.
- Try the URL of any HTTP site (e.g. `http://example.com/`); the
  captive DNS will redirect to the setup page.
- If your OS is iOS / Android and refuses to follow the captive prompt,
  go directly to `http://192.168.4.1/` once connected to the AP — that
  is the full SPA, not only the Wi-Fi sheet.

### "Wi-Fi keeps falling back to AP"

- Double-check the saved password. ESP32 does not log the wrong-password
  error very loudly; on the SETUP HTML page you can re-enter it.
- 5 GHz-only networks will not work (this is an ESP32, 2.4 GHz only).
- If your router's 2.4 GHz radio is on a non-default channel (12 / 13)
  and you are in a country where the ESP32 region is locked to 1–11,
  STA association fails silently. Move the AP to channel 1 / 6 / 11.

### "Sound is glitchy / pulsing"

- Test-tone log sweep stuttered briefly in earlier firmware; current
  builds use a fast multiplicative step that should not stutter on a
  healthy board. If it does, check CPU usage with `/api/system/metrics`.
- Snapcast jitter usually comes from the network — wired backhaul
  to the snapserver is the easiest fix.
- Bluetooth pulsing tends to be coexistence with 2.4 GHz Wi-Fi. Move
  the device away from the router or switch the AP to channel 1 if
  the router defaults to channel 6 / 11.

### "Mode change didn't take effect"

The device reboots after any mode change. If you are on the Web UI you
will see a brief "device is restarting" indication; wait ~5 s and
reload. The boot prompts will tell you which mode it landed in.
