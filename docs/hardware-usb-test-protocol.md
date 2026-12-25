# Hardware USB test protocol

Use this protocol for the two USB-attached amps only:

| Port | Expected board | PIO env |
| ---- | -------------- | ------- |
| `/dev/ttyUSB0` | Amped-ESP32 WROVER, MAC `80:f3:da:59:94:48` | `amped-esp32-idf` |
| `/dev/ttyACM0` | Louder-ESP32-S3, MAC `a4:cb:8f:eb:c7:50` | `louder-esp32s3-idf` |

Ignore every other LAN amp, including `10.0.80.22`. Speakers may stay
disconnected. Audio proof is `/api/system/metrics`: post-DSP peaks/RMS
plus `audio.engine` underruns, overflows, I2S errors, ring fill, and
`dma_wait_pct`.

## 0. Preconditions

1. Confirm both serial ports exist and match the MACs above.
2. Flash current firmware + SPIFFS (`task fw:amped` on USB0,
   `task fw:louder-s3 PIO_PORT=/dev/ttyACM0`). Keep Amped NVS so STA
   credentials survive. The S3 currently running ESPHome needs a full
   Pareto flash, then STA join to `geelenioIoT`.
3. Record each amp's STA IP from UART or DHCP. Do not use any other IP.

## 1. Boot and identity

- UART shows the matching board name, no reboot loop.
- `GET /api/system/identity` chip model and STA MAC match the USB device.
- Amped: `supports_bt=true`, `supports_usb=false`, `airplay_version=1`,
  software EQ, `max_bands=10`.
- Louder-S3: `supports_bt=false`, `supports_usb=true`, `airplay_version=2`,
  hardware EQ, `max_bands=15`.
- `GET /`, `/api/state`, `/api/status`, `/api/system/metrics`,
  `/docs` all return success.
- `GET /api/system/tasks` must return JSON with a `tasks` array and no
  `error` field.

## 2. Web UI

Open the SPA on each STA IP. Check Overview, Mode, Audio, EQ/DSP, Test,
Logs, Wi-Fi, About. Volume slider and mute must round-trip through
`/api/state`. Louder-S3 Overview and Mode must leave “Loading device
state…” from `/api/state/stream`, or from the SPA `GET /api/state`
fallback if the stream stays open without a snapshot.

## 3. Control plane

- Volume 0 / 50 / 80 / 100, mute on/off. Check POST status codes.
- LED colour/brightness if `led.present`. POST body uses `color_mode`,
  not `mode`.
- Identity rename, then restore.
- EQ enable, one band change, restore.
- Unsupported mode returns 400: USB on Amped, Bluetooth on S3.
- `POST /api/audio-stats-log {"enabled":true}` then confirm UART `[Audio]`
  lines if serial is still CDC.

## 4. Test tone (speakerless audio)

1. `POST /api/mode {"mode":"test_tone"}` and wait for reboot.
2. Confirm peaks rise above −40 dBFS on both channels.
3. Mute: peaks fall toward silence on both software-volume and
   hardware-volume boards. `/api/system/metrics` is post-DSP, so mute
   must also silence the engine.
4. Unmute: peaks return.
5. After **20 s** (`hw_usb_test.py --soak-s`, default 20), `underruns` /
   `overflows` / `i2s_err` must not climb continuously. `output_active`
   should be true while the tone runs.

## 5. Board sources

Amped USB0:

- Bluetooth: enter Bluetooth mode first, then open the pairing window.
  Host scan sees the sink, A2DP connect if the host can pair, playback
  meters if a source is available. POST `/api/volume` `{l:70,r:60}`
  must still read back `70/60` while A2DP is connected; phone volume
  appears as `volume.live`.
- Snapcast: point at this host’s `10.0.80.x` address `:1704`. Assign
  USB-amp groups (matched by MAC) to the Desktop stream before writing
  the FIFO, then meters move. Assigning every group is allowed only with
  `--allow-snap-assign-all`. A short FIFO write is a failure.
- DLNA: dedicated DLNA mode answers SSDP and SOAP even when
  `dlna.enabled` is false. SOAP against a stopped renderer returns a
  fault and does not hang HTTP.
- AirPlay 1: `_raop._tcp` on port 5000.
- Spotify: `_spotify-connect._tcp` advertised.

Louder-S3 ACM0:

- USB audio: **manual**. Host enumerates a UAC speaker; play PCM;
  meters move. `hw_usb_test.py` does not drive host UAC playback.
  Serial may switch from USB-Serial-JTAG to TinyUSB.
- Snapcast, DLNA, AirPlay 2 (`:7000` / `_airplay._tcp`), Spotify as above.
- Bluetooth mode must 400.

## 6. Restore

Return each board to its default source (Bluetooth on Amped, USB on S3)
unless a later check needs the current mode. Leave speakers disconnected.
Turn `audio_stats_log` and `uart_logs` back off and mute so the devices
are not left chatty.
