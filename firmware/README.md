# Compiled Firmware Release — ESP32-S3-N16R8 (16 MB Flash / 8 MB Octal PSRAM)

Full merged factory image (bootloader + 16 MB partition table + `ota_0` app + SPIFFS Web UI & voice clips):

| File | Size | SHA-256 | Description |
| --- | --- | --- | --- |
| `S3N16R8-Autoswitch-DLNA-Airplay-spotify.bin` | `11,665,408` bytes | `AD6DE9E2E290481BECA7366C99B18367317F5DC99F3DC5CBAEA4D9F03DBCC61C` | `v0.2.1.1-s3-spotify`: Snapcast, AirPlay 1, Spotify Connect, DLNA & Auto-Switch |
| `S3N16R8-USB-Audio-Autoswitch-48k.bin` | `11,665,408` bytes | `E9E6F6E2920ECB24E2B0E82E22266CC7D73EEF3D13BC295E8B8ED8AC2B805CC8` | `v0.2.6` (`feat/airplay2` merged to `main`): AirPlay 2 + RAOP (AirMusic), mixer protocol toggles, configurable AirPlay no-track idle disconnect (`Off` / `30s–60m`), deterministic hostname USB serial, `VolumeMode` (Software/Hardware) + protocol initial/live sliders, bidirectional Snapclient → Snapserver `Client.SetVolume` sync, Snapclient switchback presence POST (`:1780/jsonrpc` + `:1704` reconnect), restored WS2812 RGB Status LED (`GPIO 48`) with LED steering, linear USB volume curve + HID Consumer Control Windows sync (`±2%` USB / `±3%` other modes), low-latency `~22–26 ms` `48 kHz` UAC2, UI-switchable `[Audio]` 1 s heartbeat log |
| `S3N16R8-USB-Audio-Autoswitch-44k1.bin` | `11,665,408` bytes | `B76032111A7780545293675986C07F5DF57CB2D1E96E0A6E77526AAD7D1ADF2F` | `v0.2.2-s3-usb-autoswitch`: Earlier `44.1 kHz` 1:1 (~43 ms) USB Auto-Switch test build (pre-onboarding update) |

## Flashing (from `0x0`)

> [!WARNING]
> Flashing a merged factory image at offset `0x0` erases NVS (Wi-Fi credentials, EQ presets, device name).

```bash
esptool --chip esp32s3 --port COM8 --baud 460800 write-flash 0x0 S3N16R8-USB-Audio-Autoswitch-48k.bin
```

Replace `COM5` with your board's serial port (for example `/dev/ttyACM0` or `/dev/ttyUSB0` on Linux/macOS).
