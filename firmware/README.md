# Compiled Firmware Release — ESP32-S3-N16R8 (16 MB Flash / 8 MB Octal PSRAM)

Full merged factory image (bootloader + 16 MB partition table + `ota_0` app + SPIFFS Web UI & voice clips):

| File | Size | SHA-256 | Description |
| --- | --- | --- | --- |
| `S3N16R8-Autoswitch-DLNA-Airplay-spotify.bin` | `11,665,408` bytes | `AD6DE9E2E290481BECA7366C99B18367317F5DC99F3DC5CBAEA4D9F03DBCC61C` | `v0.2.1.1-s3-spotify`: Snapcast, AirPlay 1, Spotify Connect, DLNA & Auto-Switch |
| `S3N16R8-USB-Audio-Autoswitch-48k-v0.2.8.1.bin` | `11,665,408` bytes | `9D5998934132B5B7B9BBBBBB1E56604B868588CF3B54B63E68369AF466936BA5` | `v0.2.8.1` (`main` & `feat/encoder`, newest): Everything in `v0.2.8` plus USB steady-state & resume stutter fixes (`2205`-frame / `50 ms` ring target, `62/3 ms` prefill/low-water, `~47 ms` jitter margin, `~67 ms` total latency, `uint64_t` `now > last` guard fixing false mid-playback `EV_USB_STOPPED` + `drainSb()` resets, filtered/slew-limited PI tracker with `Ki=16/48000` & `±120 ppm` normal P-cap preserved across idle pause, `500 ms` start settle, `32`-pkt UAC OUT FIFO, gated `[USB]` 1 s telemetry), Snapclient Q16.16 linear rate-trim resampler (`> 1.30 s` hysteresis, zero raw frame drops) + bounded `EAGAIN` retries & disconnect logs, **out-of-the-box defaults synced from `COM8`** (`Protocol/Static` LED at `31%`, new colors `#2B9800`/`#004BBE`/`#6300C6`/`#C55000`/`#C09800`/`#C40000`, `usb_auto_switch=true` with all protocols enabled, Master `100%` + initial protocol volumes `20/20/20/50%`, `Spotify`/`USB` `0% = Mute`, encoder steps `10/10/5%`, `Hold=200 ms`, `Double-click=400 ms`, `EQ on` with flat bands & `Headroom=Auto`, all logs off), [release notes](../docs/release-v0.2.8.1.md), [PL flashing guide](../docs/instrukcja-flashowania-pl.md), and OpenWrt 2.4 GHz tuning guide ([docs/wifi_24ghz_tuning.md](../docs/wifi_24ghz_tuning.md)) |
| `S3N16R8-USB-Audio-Autoswitch-48k-v0.2.8.bin` | `11,665,408` bytes | `29F39A5850BEC4E6E1FDD16D84C669282354C3823279D2F5DCF33A2893607E21` | `v0.2.8` (`main`): Adaptive UAC2 (`Windows`/`macOS`/`iOS`/`Android`) + cross-OS relative HID knob (`usbAudioStepHidVolume`/`usbAudioToggleHidMute`), USB PI clock-drift tracker + `6×128` DMA / `35/5 ms` prefill (`750`-frame target, `~34.4 ms`, `TinyUSB` prio `19` / `usb_pump` prio `16`) + `16`-pkt OUT FIFO + immediate idle flush, per-protocol **At 0% volume** (`Keep unmuted` / `Mute`) flag (`spotify=true`, others `false`) with AirPlay `0%` unmuted default (`AirMusic`/`iOS`/`macOS`), `voice` prio `11` (`4096`-frame prime), Spotify Connect handover fixes (`has_index=false` + `1.8 s` high-water + clean `Content-Type: application/json`), independent Master × Active App gain, per-target knob step sliders (`1–50%`; even `2–20%` USB Host), EC11 Hold `>= 401 ms` override & `< 400 ms` skip, `Encoder mute to disconnect` + per-protocol `Stop track to disconnect`, Snapclient `kTime`/keepalive/`Client.GetStatus` verify, `90 s` mDNS refresh, AirPlay 2 + RAOP, WS2812 RGB LED (`GPIO 48`), `[Audio] 1s log`, `Serial TX logs (green LED)` & `Knob / volume logs` switches, bilingual EN/PL Web UI, & Wi-Fi onboarding fixes |
| `S3N16R8-USB-Audio-Autoswitch-44k1.bin` | `11,665,408` bytes | `B76032111A7780545293675986C07F5DF57CB2D1E96E0A6E77526AAD7D1ADF2F` | `v0.2.2-s3-usb-autoswitch`: Earlier `44.1 kHz` 1:1 (~43 ms) USB Auto-Switch test build (pre-onboarding update) |

## Flashing (from `0x0`)

> [!WARNING]
> Flashing a merged factory image at offset `0x0` erases NVS (Wi-Fi credentials, EQ presets, device name).

```bash
esptool --chip esp32s3 --port COM8 --baud 460800 write-flash 0x0 S3N16R8-USB-Audio-Autoswitch-48k-v0.2.8.1.bin
```

Replace `COM5` with your board's serial port (for example `/dev/ttyACM0` or `/dev/ttyUSB0` on Linux/macOS).
