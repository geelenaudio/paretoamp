# Using the firmware

Prebuilt merged factory binaries (`bootloader` + `partitions_s3_16mb.csv` + `ota_data` + `app` + `SPIFFS` Web UI & 8 voice prompts) are committed directly under [`firmware/`](../firmware/) in [oskpozn/paretoamp-S3N16R8](https://github.com/oskpozn/paretoamp-S3N16R8). Flash one file at offset `0x0` and the board boots straight into Pareto Amp.

To build from source instead, see [Development](development.md) and [Amped-S3-N16R8 Wiring & Flashing](hardware/amped-s3-n16r8-wiring-flashing.md).

## 1. Pick the binary for your board

| Board | Variant | File (`firmware/`) | Size | SHA-256 | `--chip` |
| --- | --- | --- | --- | --- | --- |
| **Amped-ESP32-S3-N16R8** | **`v0.2.8.1` *(default)*: 48 kHz Adaptive UAC2 (`70/3 ms` USB fix), Snapclient Resampler, Synced Defaults, AirPlay 2/1, EN/PL UI** | [`S3N16R8-USB-Audio-Autoswitch-48k-v0.2.8.1.bin`](../firmware/S3N16R8-USB-Audio-Autoswitch-48k-v0.2.8.1.bin) | `11,665,408` B | `7D9B204237C419C346C731E5A2F8290E4792022DFAEAEAEC6675B84E43F1F82F` | `esp32s3` |
| Amped-ESP32-S3-N16R8 | `v0.2.8` previous release (`35/5 ms` USB) | [`S3N16R8-USB-Audio-Autoswitch-48k-v0.2.8.bin`](../firmware/S3N16R8-USB-Audio-Autoswitch-48k-v0.2.8.bin) | `11,665,408` B | `29F39A5850BEC4E6E1FDD16D84C669282354C3823279D2F5DCF33A2893607E21` | `esp32s3` |
| Amped-ESP32-S3-N16R8 | `v0.2.2` legacy 44.1 kHz 1:1 UAC2 *(pre-onboarding update)* | [`S3N16R8-USB-Audio-Autoswitch-44k1.bin`](../firmware/S3N16R8-USB-Audio-Autoswitch-44k1.bin) | `11,665,408` B | `B76032111A7780545293675986C07F5DF57CB2D1E96E0A6E77526AAD7D1ADF2F` | `esp32s3` |
| Amped-ESP32-S3-N16R8 | `v0.2.1.1` baseline (Snapcast, AP1, Spotify, DLNA, pre-USB) | [`S3N16R8-Autoswitch-DLNA-Airplay-spotify.bin`](../firmware/S3N16R8-Autoswitch-DLNA-Airplay-spotify.bin) | `11,665,408` B | `AD6DE9E2E290481BECA7366C99B18367317F5DC99F3DC5CBAEA4D9F03DBCC61C` | `esp32s3` |
| Amped-ESP32-WROVER 4 MB | Maintained in [oskpozn/paretoamp-wrover-4mb](https://github.com/oskpozn/paretoamp-wrover-4mb) | `Wrover-4mb-Autoswitch-DLNA-Airplay-spotify.bin` | `4,194,304` B | `DB9B970D4DF11956E7C9ABE9903B21B5BCF754A99BB49DCFEFB6011E369F3709` | `esp32` |

Pinouts: [hardware/README.md](hardware/README.md) and [Amped-S3-N16R8 Wiring & Flashing](hardware/amped-s3-n16r8-wiring-flashing.md).

## 2. Install esptool

Python 3, then:

```sh
pip install esptool
esptool version
```

Serial port examples: `COM5`/`COM6`/`COM8` on Windows CH343 UART, `/dev/ttyACM0` (S3 native USB), `/dev/ttyUSB0` (UART adapter), or `/dev/cu.usbserial-*` (macOS).

## 3. Flash at `0x0`

A factory write **erases NVS**: Wi-Fi credentials, EQ presets, and identity are reset, and fresh S3 boards boot into **USB audio** mode (`current source=USB`). To update app + SPIFFS from source while preserving NVS, run `pio run -e amped-esp32s3-idf -t upload` + `-t uploadfs` ([Development](development.md)).

If flashing via the S3 native USB-C port while already running in USB audio mode, hold **BOOT**, tap **RESET**, release **BOOT** so the ROM download port appears (the CH343 UART bridge stays available without button holds).

```sh
esptool --chip esp32s3 --port COM8 --baud 460800 erase-flash
esptool --chip esp32s3 --port COM8 --baud 460800 write-flash 0x0 firmware/S3N16R8-USB-Audio-Autoswitch-48k-v0.2.8.1.bin
```

## 4. First boot

1. After a few seconds you hear **Wi-Fi not connected** and **USB mode**.
2. Join the open hotspot **Geelen-Audio** (no password).
3. Windows opens `http://192.168.4.1/setup` via DHCP Option 114 or `/redirect`; on mobile, open the captive sheet or browse to [http://192.168.4.1/](http://192.168.4.1/).
4. Enter Wi-Fi credentials, **Hostname**, **Friendly name** (or slave it to Hostname), optional **Snapserver**, leave **USB Auto-Switch** enabled, and tap **Validate & save**.
5. After reboot (`~5 s`), Windows redirects to `http://<hostname>.local/` and non-Windows clients target the probed router IP `http://<ip>/`.

## After that

| Want | Where |
| ---- | ----- |
| Volume, source, EQ, Auto-Switch, identity | Web UI (`http://<hostname>.local/` or device IP) |
| USB sound card (`48 kHz` UAC2) | Active by default after flash; [audio modes](audio_modes.md) |
| AirPlay 1 / Spotify Connect / DLNA / Snapcast | In-place via Auto-Switch or standalone on **Mode** |
| Serial log | `115200 8N1` on the CH343 UART bridge |
