# Using the firmware

You do not need to build anything. Each [GitHub Release](https://github.com/geelenaudio/paretoamp/releases)
attaches one factory image per board: bootloader, partition table, app, and
the web UI. Flash that file at offset `0x0` and the board is a Pareto Amp.

**Chrome, Edge, Opera, or Firefox 151+:** use the
[browser installer](https://geelenaudio.github.io/flasher/)
(USB, pick the exact board, pick a release). Safari cannot talk to serial
ports; use Download on that page or esptool below. A factory write **wipes
NVS**.

Custom pin-outs and extra encoders, buttons, or LEDs: build with the
[Docker runtime](custom-firmware.md), then flash that local image from
the installer or with esptool.

To change the code instead, see [Development](development.md) and
[Contributing](../CONTRIBUTING.md).

## 1. Pick the file for your board

| Board | SoC | File | `--chip` | AirPlay |
| ----- | --- | ---- | -------- | ------- |
| Amped-ESP32 | ESP32-WROVER 8 MB | `pareto-amp-amped-esp32-vX.Y.Z.bin` | `esp32` | AirPlay 1 / RAOP |
| Amped-ESP32 4 MB | ESP32-WROVER 4 MB | `pareto-amp-amped-esp32-4mb-vX.Y.Z.bin` | `esp32` | AirPlay 1 / RAOP |
| Louder-ESP32 / Plus | ESP32-WROVER + TAS58xx | `pareto-amp-louder-esp32-vX.Y.Z.bin` | `esp32` | AirPlay 1 / RAOP |
| Amped-ESP32-S3 | ESP32-S3 N8R8 | `pareto-amp-amped-esp32s3-vX.Y.Z.bin` | `esp32s3` | AirPlay 2 |
| Amped-ESP32-S3 N16R8 | ESP32-S3 16 MB | `pareto-amp-amped-esp32s3-n16r8-vX.Y.Z.bin` | `esp32s3` | AirPlay 2 |
| Louder-ESP32-S3 | ESP32-S3 + TAS58xx | `pareto-amp-louder-esp32s3-vX.Y.Z.bin` | `esp32s3` | AirPlay 2 |

`X.Y.Z` is the release tag without the `v` (About on the device shows the
same string). Amped and Louder images are **not** interchangeable: an Amped
image never talks to the TAS, so EQ stays software if you flash it onto a
Louder board. Regular ESP32 images run AirPlay 1 / RAOP only. AirPlay 2
needs an ESP32-S3 image.

Pinouts: [hardware](hardware/README.md).

## 2. Install esptool

Python 3, then:

```sh
pip install esptool
esptool version
```

The command is `esptool` (not `esptool.py`). You also need a USB data cable
and a serial port: typically `/dev/ttyUSB0` (WROVER), `/dev/ttyACM0` (S3),
`/dev/cu.usbserial-*` (macOS), or `COMx` (Windows).

## 3. Flash at `0x0`

A factory write **erases NVS**: Wi-Fi, EQ, presets, device name. That is
what you want on a new board or after a messy upgrade. To update app +
website and **keep** NVS, clone the matching tag and run `task fw:flash`
instead ([Development](development.md)).

Put the S3 into download mode if the port does not appear: hold **BOOT**,
tap **RESET**, release **BOOT**. WROVER boards usually reset themselves
over USB-serial.

```sh
# ESP32 WROVER — pick the filename from the table above
esptool --chip esp32 --port /dev/ttyUSB0 write-flash 0x0 pareto-amp-amped-esp32-vX.Y.Z.bin

# ESP32-S3 — pick the filename from the table above
esptool --chip esp32s3 --port /dev/ttyACM0 write-flash 0x0 pareto-amp-amped-esp32s3-vX.Y.Z.bin
```

Use the 4 MB or N16R8 filename when that is your module. An 8 MB image
on a 4 MB chip, or an N16R8 image on N8R8, is the wrong flash layout
and pin map. When the write finishes, tap RESET (or power-cycle).

## 4. First boot

1. After a few seconds you should hear **Wi-Fi not connected** and a mode
   clip, unless voice feedback is off or this is the 4 MB image without
   voice MP3s.
2. Join the open hotspot **Geelen-Audio** (no password).
3. The phone often pops a captive sheet. If it does not, open
   [http://192.168.4.1/](http://192.168.4.1/).
4. Pick your home Wi-Fi, enter the password, save. Wrong passwords stay on
   the portal; a success reboots onto the LAN.

Then open `http://geelen-audio.local/` (or the DHCP IP). WROVER boards
advertise Bluetooth as **Pareto Amp**. S3 boards start in USB audio.
Full walkthrough: [Operating guide](operating_guide.md).

## After that

| Want | Where |
| ---- | ----- |
| Volume, source, EQ, identity | Web UI on the LAN |
| USB sound card (S3 only) | Mode → USB audio ([audio modes](audio_modes.md)) |
| Spotify Connect | Mode → Spotify, or Auto-Switch. Does not work with every Spotify account; see [Operating guide](operating_guide.md#airplay-and-spotify-connect) |
| AirPlay | Mode → AirPlay, or Auto-Switch. S3 is AirPlay 2; WROVER is AirPlay 1 / RAOP |
| Multi-room Snapcast | Snapserver on the LAN |
| Serial log | 115200 8N1 on the same USB port |
| Bug or idea | [Contributing](../CONTRIBUTING.md) |
