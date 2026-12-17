# Compiled Firmware Release — ESP32-S3-N16R8 (16 MB Flash / 8 MB Octal PSRAM)

Full merged factory image (bootloader + 16 MB partition table + `ota_0` app + SPIFFS Web UI & voice clips):

| File | Size | SHA-256 | Description |
| --- | --- | --- | --- |
| `S3N16R8-Autoswitch-DLNA-Airplay-spotify.bin` | `11,665,408` bytes | `AD6DE9E2E290481BECA7366C99B18367317F5DC99F3DC5CBAEA4D9F03DBCC61C` | `v0.2.1.1-s3-spotify`: Snapcast, AirPlay 1, Spotify Connect, DLNA & Auto-Switch |
| `S3N16R8-USB-Audio-Autoswitch-48k-v0.2.7.bin` | `11,665,408` bytes | `08C3ACC3D48152054995C04ACB2D5E4FCCE04C445ABF52DA9DAB6B56D44FB54B` | `v0.2.7` (`feat/encoder`): Independent Master × Active App gain, per-target knob step sliders (`1–50%` Master/protocols; even `2–20%` USB Host), symmetric EC11 Hold `>= 401 ms` override (Software ↔ Hardware Master, always-active Green TX LED blink), `< 400 ms` double-click skip on Spotify & USB Audio HID, `Encoder mute to disconnect` (`1 s – 20 m`), per-protocol `Stop track to disconnect`, Snapclient `kTime` (`10 s`) + `10/5/3 s` TCP keepalive + `60 s` `Client.GetStatus` verify + `snap-vol` `6144 B` stack fix, `90 s` mDNS service re-announce, Core 1 USB pump / epoch-guarded `AudioEngine::flush`, AirPlay 2 + RAOP, WS2812 RGB Status LED steering (`GPIO 48`), `[Audio] 1s log` & `Serial TX logs (green LED)` switches, bilingual EN/PL Web UI, friendly-name fallback AP SSID, & Wi-Fi probe/password fixes |
| `S3N16R8-USB-Audio-Autoswitch-44k1.bin` | `11,665,408` bytes | `B76032111A7780545293675986C07F5DF57CB2D1E96E0A6E77526AAD7D1ADF2F` | `v0.2.2-s3-usb-autoswitch`: Earlier `44.1 kHz` 1:1 (~43 ms) USB Auto-Switch test build (pre-onboarding update) |

## Flashing (from `0x0`)

> [!WARNING]
> Flashing a merged factory image at offset `0x0` erases NVS (Wi-Fi credentials, EQ presets, device name).

```bash
esptool --chip esp32s3 --port COM8 --baud 460800 write-flash 0x0 S3N16R8-USB-Audio-Autoswitch-48k-v0.2.7.bin
```

Replace `COM5` with your board's serial port (for example `/dev/ttyACM0` or `/dev/ttyUSB0` on Linux/macOS).
