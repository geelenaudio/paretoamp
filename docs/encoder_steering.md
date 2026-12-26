# EC11 rotary encoder and volume steering

This document describes how the **EC11** quadrature rotary encoder
(`pareto-amp/src/idf_encoder.cpp`), the **Volume Coordinator**
(`pareto-amp/src/idf_volume.cpp`), the **Audio Arbitrator**
(`pareto-amp/src/idf_audio_arbitrator.cpp`), and the Web UI **Audio**
controls (`pareto-amp/web/pages/audio.js`) steer Master, protocol soft
volumes, mute, track skip, and UART hold-override indication.

The encoder is compile-gated. Pin maps:

| Board | A | B | SW |
| ----- | - | - | -- |
| Louder-WROVER | GPIO 35 | GPIO 14 | GPIO 13 |
| Amped-WROVER 4 MB | GPIO 32 | GPIO 33 | GPIO 14 |
| Amped-S3 N16R8 | GPIO 12 | GPIO 13 | GPIO 14 |

Amped-WROVER 8 MB, Amped-S3 N8R8, and Louder-S3 have `HAL_HAS_ENCODER=0`.
See [hal.md](hal.md) and [hardware/README.md](hardware/README.md).

---

## 1. Hardware & Task Architecture

- Firmware enables **internal pull-ups** on A, B, and SW. Power KY-040 /
  EC11 breakouts from **3.3 V** (never 5 V). Bare switches share GND.
- N16R8 media buttons (GPIO 16/17/18) use the same pull-ups.
- **Task & Sampling (`encoderBegin` in `idf_encoder.cpp`):**
  - Dedicated `"encoder"` FreeRTOS task pinned to **Core 0**, priority `4`, **`4096` B** stack allocated strictly in internal DRAM (`xTaskCreatePinnedToCoreWithCaps(..., MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)`).
  - Woken every `2 ms` (`kPollUs = 2000`) by a periodic `esp_timer` (`"enc_poll"`) rather than `vTaskDelay`, avoiding `CONFIG_FREERTOS_HZ = 100` tick-0 WDT stalls.
  - Decodes full 4-edge-per-detent Gray-code transitions via `kQuadTable[16]` (`detents` increments once per `±4` quadrature edges).
  - After `kPersistUs = 250 ms` of idle the encoder commits the live level into ConfigManager. ConfigManager then waits `SAVE_DEBOUNCE_MS = 2000` before the NVS write, so fast turns never stall audio or flash-wear NVS.

---

## 2. Independent Master × Active App Gain (`Software` vs `Hardware` Mode)

Output gain is computed independently from the **Master ceiling** and the **active protocol's software volume**:

$$\text{Effective Output} = \text{Master} \times \text{Active App}$$

Switching protocols or changing **Volume Mode** (`VolumeMode::Software` vs `VolumeMode::Hardware`) **never cross-copies** Master volume into protocol volume or vice versa. Each protocol keeps its own live soft volume (`s_proto_vol[]`) and mute state (`s_proto_muted[]`), initialized on session start from **Initial level** (`Inherit Master` or fixed `0–100%`).

| Volume Mode | Normal Knob Target | Hold Override Target (`>= enc_hold_ms`) |
| --- | --- | --- |
| **Software (`Active App`)** *(default)* | Steers active protocol soft volume (`Snapclient`, `AirPlay`, `Spotify`, `DLNA`, `USB`) and syncs back to remote/host | Temporarily steers **Hardware Master** output ceiling without overwriting active app softvol |
| **Hardware (`Master`)** | Steers **Master** output ceiling while leaving active app softvol independent | Temporarily steers **Active App** soft volume (`Snapclient`, `AirPlay`, `Spotify`, `DLNA`, `USB`) |

---

## 3. Button Gestures & Timers

On WROVER (`CONFIG_BT_ENABLED=1`), hold opens the A2DP pairing window.
On S3, hold uses the Master / Active App override below.

```text
Press & hold >= enc_hold_ms (default 401 ms, range 150–3000 ms)
  └──► Enters symmetric Hold override (Software <-> Hardware Master)
       • Loads live target level & logs "encoder: Hold override [...]" every 250 ms
       • Blinks onboard Green TX LED (U0TXD) while held — kept active even when
         "Serial TX logs (green LED)" is switched OFF on the Logs page
       • On release: commits any hold edits and restores normal target cleanly

Short click (< enc_hold_ms)
  ├──► First release: toggles mute on current target (Master or active protocol)
  └──► Second release within < enc_double_click_ms (default 400 ms, range 100–2000 ms)
         ├──► Spotify active  ──► spotifyNextTrack() (`CSPOT_NEXT`)
         └──► USB Audio active ──► usbAudioNextTrack() (HID Consumer `0x00B5` Scan Next Track)
```

*(Note: on Classic Bluetooth builds with `CONFIG_BT_ENABLED=1`, long press instead opens the A2DP pairing window; S3 builds have `CONFIG_BT_ENABLED=0` and use symmetric Hold override.)*

### UI-Configurable Timers (`Audio → Encoder & Master Volume Behavior`)

| Setting | Range | Default | NVS Key | Effect |
| --- | --- | --- | --- | --- |
| **Double-click track skip window** | `100–2000 ms` (`step 10` + manual input) | `400 ms` | `enc_dbl_ms` | Second short click within `< ms` triggers next track (`Spotify` / `USB`) |
| **Hold threshold for opposite target** | `150–3000 ms` (`step 10` + manual input) | `401 ms` | `enc_hold_ms` | Holding `>= ms` switches between `Active App` and `Hardware Master` |

---

## 4. Per-Target Knob Rotation Step Sizes

Each target stores its own rotation increment (`%` per mechanical detent) in NVS and can be configured live via preset pills, slider, or custom numeric input under **Audio**:

| Target | Web UI Location | Allowed Values / Presets | Default | NVS Key |
| --- | --- | --- | --- | --- |
| **Master** | **Master Volume → Knob step** | `1% / 2% / 3% / 5% / 10% / 20%` + `Custom` (`1–50%`) | `3%` | `enc_step_mst` |
| **Snapclient** | **Protocol Volumes → Snapclient → Knob step** | `1% / 2% / 3% / 5% / 10% / 20%` + `Custom` (`1–50%`) | `3%` | `enc_step_snp` |
| **AirPlay** | **Protocol Volumes → AirPlay → Knob step** | `1% / 2% / 3% / 5% / 10% / 20%` + `Custom` (`1–50%`) | `3%` | `enc_step_ap` |
| **Spotify Connect** | **Protocol Volumes → Spotify Connect → Knob step** | `1% / 2% / 3% / 5% / 10% / 20%` + `Custom` (`1–50%`) | `3%` | `enc_step_spt` |
| **DLNA** | **Protocol Volumes → DLNA → Knob step** | `1% / 2% / 3% / 5% / 10% / 20%` + `Custom` (`1–50%`) | `3%` | `enc_step_dln` |
| **USB Host** | **Protocol Volumes → USB Host → USB knob step** | Even `2% / 4% / 6% / 8% / 10% / 12% / 14% / 16% / 18% / 20%` | `2%` | `enc_step_usb` |

### Cross-OS USB HID Steering (`Windows`, `macOS`, `iOS`, `Android`)
Windows/macOS/iOS/Android UAC2 HID Consumer Control (`Volume Up` / `Volume Down`) moves host volume cleanly in **`2%`** increments on even boundaries (`0, 2, 4, …, 100`). When `!hw_target && active_proto == VolProto::Usb`, `idf_encoder.cpp` aligns `live_pct` onto an even boundary before adding `detents * getEncStepUsb()` and emits direct relative HID pulses (`usbAudioStepHidVolume()` and `usbAudioToggleHidMute()` with `10 ms` hold / `16 ms` gap via `s_hid_timer`) rather than closed-loop sweeps; Web UI slider edits continue to use `usbAudioSetHostVolumePct()`. Clockwise rotation (`detents > 0`) clears USB mute (`live_muted = false`), and steering **Master** during USB playback (in Hardware mode or Hold override) bypasses HID and uses **Master Knob step (`1–50%`)**.

---

## 5. Decoupled Mute vs. Stop-Track Auto-Switch

Under **Audio**:

- **`Encoder mute to disconnect` (`arb_mute_ms`, `1 s – 20 m`, default `4000 ms`):**
  - Multi-tier slider (`0.5 s` steps to `20 s`, `1 s` to `2 m`, `10 s` to `5 m`, `30 s` to `10 m`, `1 m` to `20 m`) plus manual seconds input (`1–1200 s`).
  - Applies to explicit mute (`encoder` click, Web UI mute, or protocol remote mute such as Snapserver `muted: true`), plus `0%` volume on protocols whose **At 0% volume** flag is set to **Mute**.
- **Per-Protocol `At 0% volume` Toggle (`zero_is_mute`, NVS `zero_mute` bitmask):**
  - Located at the end of every protocol block (`Snapclient`, `AirPlay`, `Spotify Connect`, `DLNA`, `USB Host`) under **Audio**:
    - **`Mute`** *(default for Spotify Connect)*: lowering volume to `0%` via the remote app, Web UI slider, or encoder sets `muted = true` (`s_zero_auto_muted`), lights the red Mute LED, and starts `MuteWait`. Raising volume `> 0%` (app, slider, or encoder clockwise) auto-unmutes; pressing **Unmute** at `0%` restores `s_pre_zero_pct` (and on USB steps HID volume up without toggling OS HID Mute when `!usbAudioIsHostMuted()`).
    - **`Keep unmuted`** *(default for Snapclient, AirPlay, DLNA, USB Host)*: `0%` stays unmuted across remote clients (including iOS/macOS `-30 dB` and AirMusic `-144 dB`), Web UI slider, and encoder, keeping the protocol connected. Explicit mute remains independent.
  - Unmuting during `MuteWait` (even remotely from Snapserver) cancels `MuteWait`, restores live volume and protocol LED color, and resets silence timers.
- **`Stop track to disconnect` (per protocol, decoupled from `MuteWait`):**
  - **Snapclient** (`snap_idle_s`): `Off` or `1 s – 10 m` (default `1 s`, stepped `1–60 s` + `30 s` to `10 m`).
  - **Spotify Connect** (`spotify_idle_s`): `Off` or `1 s – 10 m` (default `5 s`).
  - **AirPlay** (`airplay_idle_s`): `Off` or `30 s – 60 m` (default `120 s`).
  - **DLNA:** idle timeout removed (DLNA streams audio continuously until stopped by controller or explicit mute).

---

## 6. Protocol Sync Notes & API Surface

- **Snapclient (`"snap-vol"` task, `6144 B` internal DRAM):** Debounces (`90 ms`) `Client.SetVolume` TCP JSON-RPC (`stream_port + 1`, HTTP `POST :1780/jsonrpc` fallback) with a `500 ms` `ServerSettings` echo guard.
- **API Endpoints (`pareto-amp/src/idf_api.cpp`):**
  - `GET /api/state` (and `/api/state/stream` SSE): `volume.{ l, r, muted, mode, active_protocol, enc_double_click_ms, enc_hold_ms, enc_step_master, protocols.<name>.{ v, muted, init, enc_step, zero_is_mute, idle_disconnect_s } }`, root `arb_grace_ms`, and `airplay_version`.
  - `POST /api/volume/settings`: accepts any subset of `{ mode, initial, arb_grace_ms, snap_idle_s, airplay_idle_s, spotify_idle_s, enc_double_click_ms, enc_hold_ms, enc_step_master, enc_step, zero_is_mute }`.
