# REST API reference

Base URL: `http://<device-ip>/` or `http://192.168.4.1/` when connected to the Geelen-Audio AP.

## Endpoints

### GET /api/status

Returns current status.

Legacy status blob. Prefer `GET /api/state`. Source IDs:

- `0` Bluetooth, `1` Snapcast, `2` DLNA, `3` test tone, `4` USB,
  `5` AirPlay, `6` Spotify.

Current mode selection is `POST /api/mode` with
`{"mode":"bluetooth|snapclient|dlna|test_tone|usb|airplay|spotify"}`.
S3 rejects Bluetooth. WROVER rejects USB. `GET /api/state` includes
`supports_airplay` and `airplay_version` (`2` on ESP32-S3, `1` on
regular ESP32 / WROVER, `0` when the board has no AirPlay).

### GET /api/volume?v=\<0-100\>

Get master volume. If `v` is present, sets both channels and returns the new value.

**Response:** `{ l, r, muted, volume, live? }` plus the rest of the live volume object (`mode`, `active_protocol`, encoder fields, `protocols`). `volume` is `max(l, r)`. `live` is present only when Bluetooth AVRCP has a phone level.

### POST /api/source

Set audio source.

Legacy numeric setter. Prefer `POST /api/mode`. `s` uses the same IDs
as `GET /api/status`. Unsupported sources return 400 on that board.

### EQ (`GET /api/state` + `POST /api/eq`)

EQ lives on `GET /api/state` (`eq` object) and `POST /api/eq`. There is no
separate GET for the curve.

**`eq` fields:** `{ enabled, band_count, max_bands, backend, supports_split,
channel_mode, bands[], bands_r?, max_hw_slots?, hw_slots?, hw_slots_r?,
headroom, active_slot }`.

- `max_bands`: 10 on Amped software PEQ, 15 on Louder TAS hardware PEQ.
- `band_count`: active bands, clamped to `1..max_bands` on load, set, and persist.
- `backend`: `"software"`, `"hardware"`, or `"software (fallback)"`.
  Independent of `enabled`. When EQ is off no cascade is applied; Louder
  still reports `"hardware"` (the native path).
- `supports_split`: true only on Louder (`HAL_HAS_HW_PEQ`). Amped is always
  `"ganged"` and omits `bands_r` (software Unlink is out of scope; see
  [eq.md](eq.md)).
- `channel_mode`: `"ganged"` or `"split"`. `POST /api/eq` accepts optional
  `channel_mode` and `bands_r`. Amped coerces split to ganged (does not 400)
  so a Louder preset still applies using the left curve.
- Louder only: `max_hw_slots` (15), `hw_slots`, `hw_slots_r`. 24 dB/oct
  HP/LP counts as two TAS slots. `POST /api/eq` and preset load return
  **400** `{ error: "hw_slots_exceeded", slots, max_slots, channel }` if
  the curve cannot fit. Amped never returns this.
- Presets are V4 (`EGP4`) with both curves; V3 loads as ganged (R=L).

Canonical schema: [`web/api/openapi.yaml`](../pareto-amp/web/api/openapi.yaml).

Snapcast host/port live on `GET /api/state` (`snapcast: { host, port, connected }`).
`POST /api/snapcast` writes them. There is no `GET /api/snapcast`.

### POST /api/wifi/validate

JSON `{ssid, pass, keep_password?}`. Does not persist. Probe timeout is **18 s**.
A blank `pass` keeps the stored password when `ssid` matches the saved STA SSID
and either `keep_password` is true or the device is in captive `ap_only` mode.
A blank LAN password without `keep_password` does not reuse NVS credentials.
`keep_pass` and `keep` are accepted aliases. Returns `{ok, reason, detail, ip?}`.
Reasons: `AUTH_FAIL`, `NO_AP_FOUND`, `ASSOC_FAIL`, `TIMEOUT`, `FAIL`.

### POST /api/wifi/commit

Persists the last successful validate and reboots. Optional body:
`{ hostname, device_name, snapcast_host, snapcast_port, usb_auto_switch }`.
Response: `{ ok, reboot: true, hostname, redirect_url, ip?, ip_url? }`.
400 if none validated.

### POST /api/wifi

Form-encoded `ssid=&pass=`. Now probes first; only reboots on success.

### GET /api/system/metrics

Runtime heap, Wi-Fi, CPU (`cpu.valid`, `cpu.core0_pct`, `cpu.core1_pct`),
post-DSP peak/RMS (`audio.out`), and engine health (`audio.engine`:
`underruns`, `overflows`, `i2s_err`, `fill_frames`, `capacity_frames`,
`dma_wait_pct`, `output_active`). `cpu.valid` is false when the 1 Hz
sampler task is not running; the percentages are then reported as 0.
Use the meters and counters to prove audio is flowing when speakers are
disconnected.

### GET /api/system/summary

Small metrics blob for the overview card.

### GET /api/system/tasks

`uxTaskGetSystemState` dump (name, prio, stack HWM, runtime).

### GET / POST /api/volume, /api/volume/protocol & /api/volume/settings

- `GET /api/volume`: master volume & mute (`{ l, r, muted, volume, live?, mode, active_protocol, protocols, … }`). Stored L/R stay independent. When Bluetooth AVRCP has a live phone level, the response also includes `live` (`0–100`).
- `POST /api/volume`: set master L/R (`0–100`) and/or `muted` (`boolean`). Response is `{ l, r, muted }`.
- `POST /api/volume/protocol`: set live soft volume with body field **`volume`** (`0..100`) and/or `muted` for a protocol (`protocol: "snapclient" | "airplay" | "spotify" | "dlna" | "usb"`). Response is `{ protocol, v, muted }`.
- `POST /api/volume/settings`: updates NVS-backed audio/encoder behavior settings and returns the saved object:
  - `mode`: `"software"` | `"hardware"` (`Software` active app vs `Hardware` master ceiling)
  - `initial`: `{ snapclient, airplay, spotify, dlna }` (`-1` = inherit master, `0..100` = fixed initial `%`)
  - `arb_grace_ms`: `1000..1200000` ms (**Encoder mute to disconnect**, default `4000`)
  - `snap_idle_s`: `0` (`off`) or `1..600` s (default `1`)
  - `airplay_idle_s`: `0` (`off`) or `30..3600` s (default `120`)
  - `spotify_idle_s`: `0` (`off`) or `1..600` s (default `5`)
  - `enc_double_click_ms`: `100..2000` ms (default `400`)
  - `enc_hold_ms`: `150..3000` ms (default `401`)
  - `enc_step_master`: `1..50` `%` per detent on Master (default `3`)
  - `enc_step`: `{ snapclient, airplay, spotify, dlna, usb }` (`1..50` `%` for network protocols default `3`; even `2..20` `%` for `usb` default `2`)
  - `zero_is_mute`: `{ snapclient, airplay, spotify, dlna, usb }` (`true` = treating `0%` volume from remote client, Web UI slider, or encoder as muted; `false` = keeping `0%` unmuted; default `true` for `spotify`, `false` for all other protocols)

Full live volume snapshot (`volume` + `arb_grace_ms`) is included on `GET /api/state` and `/api/state/stream`.

### POST /api/led

WS2812 RGB status LED steering. The data pin is board-specific
(see [hal.md](hal.md)); N16R8 uses GPIO 48. Takes over from boot
animation (`led_user=true`). 404 when the image has no WS2812
(Amped 4 MB).

**Body:** `{ "color_mode": "off"|"solid"|"protocol"|"rainbow", "pattern": "static"|"breathing", "color": "#rrggbb", "brightness": 0-100, "protocol_colors": { "snapclient": "#c55000", "spotify": "#2b9800", ... }, "reset_protocol_colors": true }` (omitted fields keep the current value). Protocol colour keys are `spotify`, `airplay`, `dlna`, `snapclient`, `usb`, `muted`.

**Response:** `{ present, count, phase, color_mode, pattern, color, brightness, active_state, active_color, protocol_colors }`. `count` is compile-time `HAL_WS2812_COUNT` (not writable). 404 if this image has no WS2812.

Also exposed on `GET /api/state` as `led`.

### GET /api/identity

Friendly name, DHCP/mDNS hostname, mDNS URL, and STA/AP/BT MACs
(`current`, `factory`, `overridden`). Canonical schema:
[`web/api/openapi.yaml`](../pareto-amp/web/api/openapi.yaml).
See [identity.md](identity.md).

### POST /api/identity

Any of `name`, `hostname`, `sta_mac`, `bt_mac`. Name/hostname apply live.
MAC change persists and reboots (`reboot: true`). `null` on a MAC field
reverts to factory. 400 on invalid hostname or MAC.

### GET / POST /api/bluetooth

`GET` returns `{ pin, connected, discoverable, window_ms_left }`. PIN is
the 4-digit Classic secret (default `1234`); it is not on `/api/state`.

`POST` accepts optional `pin` and/or `discoverable: true` (reopens the
180 s pairing window; 400 if the A2DP sink is not up). Changing PIN does
not drop bonds.

`GET /api/state` includes `bluetooth: { connected, discoverable, window_ms_left }`
(no PIN). SSE uses the same snapshot.

### POST /api/device-name

Friendly name only (`{ "name": "Kitchen" }`). Applied live to Bluetooth
GAP, DLNA, and mDNS instance.

### POST /api/audio-stats-log

Enable or disable the periodic 1-second `[Audio] buf=... underruns=... overflows=... i2s_err=... dma_wait=...` diagnostic heartbeat from `AudioEngine::process()`. Persisted in NVS (`audio_log`, default `false`) and reflected on `/api/state` as `audio_stats_log`.

**Body:** `{ "enabled": true|false }`
**Response:** `{ "enabled": true|false }`

### POST /api/uart-logs

Master switch controlling forwarding of normal `ESP_LOGx` lines to UART0 (which blinks the onboard green TX LED). Persisted in NVS (`uart_log`, default `false`) and reflected on `/api/state` as `uart_logs`. When `false`, normal UART serial output stops so the green TX LED remains dark while the Web UI `/api/logs/stream` SSE ring and `encoder: Hold override` TX blinks remain active.

**Body:** `{ "enabled": true|false }`
**Response:** `{ "enabled": true|false }`

### POST /api/reset

Reset a scope of persistent config. Body: `{ "scope": "…" }`.

| Scope | Effect | Reboot |
| ----- | ------ | ------ |
| `wifi` | STA credentials (`wifi_ssid` / `wifi_pass` / ever-connected flag). Does **not** reset Wi-Fi power-save. | yes |
| `bluetooth` | wipe Bluedroid bonded peers | yes |
| `snapcast` | Snapcast host/port | no |
| `dlna` | DLNA name/enabled | no |
| `eq` | PEQ curve + preset slots | no |
| `audio` | volume, channels, LED user colour | no |
| `all` / `factory` | everything | yes |

`GET /api/state` `dlna` object: `{ enabled, name, state, uri, title, artist,
album, duration_s, position_s }`. `state` is one of `NO_MEDIA_PRESENT`,
`STOPPED`, `PLAYING`, `PAUSED_PLAYBACK`, `TRANSITIONING`.

`POST /api/dlna` starts or stops the renderer live. Dedicated DLNA mode
keeps the renderer running even when `enabled` is false. Start waits until
STA has an IP, matching boot. Wi-Fi power-save is a separate knob:
`POST /api/wifi/power-save`.

**Response:** `{ "scope": "…", "reboot": true|false }`
