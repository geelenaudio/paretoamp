# Compiled Firmware Release — ESP32-S3-N16R8 (16 MB Flash / 8 MB Octal PSRAM)

Full merged factory image (bootloader + 16 MB partition table + `ota_0` app + SPIFFS Web UI & voice clips):

| File | Size | SHA-256 | Description |
| --- | --- | --- | --- |
| `S3N16R8-Autoswitch-DLNA-Airplay-spotify.bin` | `11,665,408` bytes | `AD6DE9E2E290481BECA7366C99B18367317F5DC99F3DC5CBAEA4D9F03DBCC61C` | `v0.2.1.1-s3-spotify`: Snapcast, AirPlay 1, Spotify Connect, DLNA & Auto-Switch |
| `S3N16R8-USB-Audio-Autoswitch-48k.bin` | `11,665,408` bytes | `FD1BB42C7A91AE5A0519EB8A9C402B8F507D777D35D0CBE94F977E7D4923A16A` | `feat/encoder` (based on `v0.2.6`): Independent Master × Active App gain with symmetric EC11 encoder Hold `>= 0.7 s` override (Software ↔ Hardware Master, blinking Green TX LED, no cross-copying), `<= 0.7 s` double-click track skip on Spotify (`cspot` `CSPOT_NEXT`) & Windows USB Audio (HID Consumer Control `Scan Next Track` `0x00B5`), configurable `0.5 s – 30 s` (default `4 s`) Auto-Switch grace period + Mute grace decoupled from per-protocol `no_track` idle disconnect (`Snapclient` `1 s – 10 m` default `1 s`, `Spotify` `1 s – 10 m` default `1 s`, `AirPlay 2` & `DLNA` `30 s – 60 m`), Core 1 USB pump / epoch-guarded `AudioEngine::flush` / Snapclient stereo-frame alignment + Spotify Spirc `pb_decode` logging & 3 s stale-Notify window, mixer toggles, `VolumeMode`, Snapclient `Client.SetVolume` + presence POST, WS2812 RGB Status LED steering (`GPIO 48`), linear USB volume + HID sync, low-latency `~22–26 ms` `48 kHz` UAC2, UI `[Audio]` 1 s log toggle |
| `S3N16R8-USB-Audio-Autoswitch-44k1.bin` | `11,665,408` bytes | `B76032111A7780545293675986C07F5DF57CB2D1E96E0A6E77526AAD7D1ADF2F` | `v0.2.2-s3-usb-autoswitch`: Earlier `44.1 kHz` 1:1 (~43 ms) USB Auto-Switch test build (pre-onboarding update) |

## Flashing (from `0x0`)

> [!WARNING]
> Flashing a merged factory image at offset `0x0` erases NVS (Wi-Fi credentials, EQ presets, device name).

```bash
esptool --chip esp32s3 --port COM8 --baud 460800 write-flash 0x0 S3N16R8-USB-Audio-Autoswitch-48k.bin
```

Replace `COM5` with your board's serial port (for example `/dev/ttyACM0` or `/dev/ttyUSB0` on Linux/macOS).
