# Compiled Firmware Release — ESP32-S3-N16R8 (16 MB Flash / 8 MB Octal PSRAM)

Full merged factory image (bootloader + 16 MB partition table + `ota_0` app + SPIFFS Web UI & voice clips):

| File | Size | SHA-256 | Description |
| --- | --- | --- | --- |
| `S3N16R8-Autoswitch-DLNA-Airplay-spotify.bin` | `11,665,408` bytes | `AD6DE9E2E290481BECA7366C99B18367317F5DC99F3DC5CBAEA4D9F03DBCC61C` | `v0.2.1.1-s3-spotify`: Snapcast, AirPlay 1, Spotify Connect, DLNA & Auto-Switch |
| `S3N16R8-USB-Audio-Autoswitch-48k-v0.2.7.bin` | `11,665,408` bytes | `7C2A73E42B4F4E10D52DED4646D4F201BF7D4CEF18D85CDD92B5FEEFE24301B7` | `v0.2.7` (`feat/encoder`): Independent Master × Active App gain with symmetric EC11 encoder UI-configurable Hold `>= 401 ms` override (Software ↔ Hardware Master, blinking Green TX LED, no cross-copying), `< 400 ms` double-click track skip on Spotify (`cspot` `CSPOT_NEXT`) & Windows USB Audio (HID Consumer Control `Scan Next Track` `0x00B5`), `Encoder mute to disconnect` (`1 s – 20 m`, default `4 s`, multi-tier slider + manual seconds input) exclusively for explicit mute, decoupled from immediate per-protocol `Stop track to disconnect` (`Snapclient` `1 s – 10 m` default `1 s`, `Spotify` `1 s – 10 m` default `1 s`, `AirPlay 2` `30 s – 60 m`; DLNA idle timeout removed), Core 1 USB pump / epoch-guarded `AudioEngine::flush` / Snapclient stereo-frame alignment + Spotify Spirc `pb_decode` logging & 3 s stale-Notify window, mixer toggles, `VolumeMode`, Snapclient `Client.SetVolume` + presence POST, WS2812 RGB Status LED steering (`GPIO 48`), linear USB volume + HID sync, low-latency `~22–26 ms` `48 kHz` UAC2, UI `[Audio]` 1 s log toggle, updated About Firmware metadata, bilingual EN/PL Web UI with header flag switcher, friendly-name fallback AP SSID after onboarding, & Wi-Fi probe retry/blank-password fixes |
| `S3N16R8-USB-Audio-Autoswitch-44k1.bin` | `11,665,408` bytes | `B76032111A7780545293675986C07F5DF57CB2D1E96E0A6E77526AAD7D1ADF2F` | `v0.2.2-s3-usb-autoswitch`: Earlier `44.1 kHz` 1:1 (~43 ms) USB Auto-Switch test build (pre-onboarding update) |

## Flashing (from `0x0`)

> [!WARNING]
> Flashing a merged factory image at offset `0x0` erases NVS (Wi-Fi credentials, EQ presets, device name).

```bash
esptool --chip esp32s3 --port COM8 --baud 460800 write-flash 0x0 S3N16R8-USB-Audio-Autoswitch-48k-v0.2.7.bin
```

Replace `COM5` with your board's serial port (for example `/dev/ttyACM0` or `/dev/ttyUSB0` on Linux/macOS).
