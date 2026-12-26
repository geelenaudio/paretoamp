# Custom firmware with Docker

Official boards should use a GitHub Release image and the
[browser installer](https://geelenaudio.github.io/flasher/).
Use this Docker runtime when you need a different pin-out or to attach
an encoder, media buttons, or a WS2812 strip to a known module.

The container runs PlatformIO on **your** computer. It does not compile
in the browser. Chip family, flash size, PSRAM mode, USB audio, and
Amped vs Louder stay tied to the base env you pick.

## What you need

- Docker Engine or Docker Desktop
- A clone of this repository, checked out at the firmware tag you want
  to build (`vX.Y.Z`)
- About 2 GB free disk for the image and the first toolchain download
- Chrome, Edge, Opera, or Firefox 151+ if you will flash from the
  browser installer afterwards

## 1. Get the image

Each firmware release publishes the builder to GitHub Container Registry
with the same SemVer tag as the software:

```sh
git clone --branch vX.Y.Z --depth 1 https://github.com/geelenaudio/paretoamp.git
cd paretoamp
docker pull ghcr.io/geelenaudio/paretoamp-builder:vX.Y.Z
```

`:latest` tracks `main`. Use the matching `vX.Y.Z` tag when you start
from a release. `:X.Y.Z` is the same image without the leading `v`.

Or build the image from this tree:

```sh
docker build -f docker/Dockerfile -t pareto-amp-builder .
```

The image pins PlatformIO Core 6.1.19, matching CI. The ESP-IDF platform
itself stays pinned in `pareto-amp/platformio.ini`. You still clone this
repository: the container mounts the firmware tree at `/src`.

## 2. Open the local builder UI

```sh
docker run --rm -p 8080:8080 \
  -v "$PWD":/src \
  -v pareto-pio-cache:/pio \
  ghcr.io/geelenaudio/paretoamp-builder:vX.Y.Z
```

If you built the image locally, use `pareto-amp-builder` in place of the
GHCR name. From current `main`, use `:latest`.

Open [http://127.0.0.1:8080/](http://127.0.0.1:8080/).

1. Pick the base board that matches the module (flash size and DAC).
2. Change I2S, amp enable, LED, encoder, or button pins if your wiring
   differs.
3. Click **Validate pins**. The builder refuses flash, PSRAM, USB, and
   UART pins, input-only pins used as outputs, and two functions on the
   same GPIO.
4. Click **Build factory image**. The first build downloads the
   toolchain into the `pareto-pio-cache` volume.
5. Download the `.bin` from the page. It is also written to
   `docker/out/`.

On Windows PowerShell, replace `"$PWD"` with `${PWD}`.

## 3. Build from a JSON file

Example configs live in `docker/examples/`.

```sh
docker run --rm \
  -v "$PWD":/src \
  -v pareto-pio-cache:/pio \
  ghcr.io/geelenaudio/paretoamp-builder:vX.Y.Z validate docker/examples/amped-wrover-encoder.json

docker run --rm \
  -v "$PWD":/src \
  -v pareto-pio-cache:/pio \
  ghcr.io/geelenaudio/paretoamp-builder:vX.Y.Z build docker/examples/amped-wrover-encoder.json
```

`amped-wrover-encoder.json` starts from Amped-WROVER 8 MB and turns on
the 4 MB community encoder pins (32 / 33 / 14). GPIO 13 stays amp
enable.

Minimal JSON:

```json
{
  "base_env": "amped-esp32-idf",
  "board_name": "Amped-ESP32 with encoder",
  "encoder": { "enabled": true, "a": 32, "b": 33, "sw": 14 }
}
```

Omitted fields keep the official defaults for that env.

Valid `base_env` values:

| Base env | Module | Flash |
| -------- | ------ | ----- |
| `amped-esp32-idf` | Amped-ESP32 WROVER | 8 MB |
| `amped-esp32-4mb-idf` | Amped-ESP32 | 4 MB |
| `louder-esp32-idf` | Louder-ESP32 / Plus | 8 MB |
| `amped-esp32s3-idf` | Amped-ESP32-S3 N8R8 | 8 MB |
| `amped-esp32s3-n16r8-idf` | Amped-ESP32-S3 N16R8 | 16 MB |
| `louder-esp32s3-idf` | Louder-ESP32-S3 | 8 MB |

## 4. Flash the custom image

A factory write at `0x0` **erases NVS**.

In the [browser installer](https://geelenaudio.github.io/flasher/),
open **Flash a local image**, choose the same exact board as the base
env (flash size and Amped vs Louder), and pick the `.bin` from
`docker/out/`. Or use esptool:

```sh
esptool --chip esp32 --port /dev/ttyUSB0 write-flash 0x0 docker/out/pareto-amp-custom-amped-esp32-vX.Y.Z.bin
esptool --chip esp32s3 --port /dev/ttyACM0 write-flash 0x0 docker/out/pareto-amp-custom-amped-esp32s3-vX.Y.Z.bin
```

Use `--chip esp32s3` for every S3 base env. Use the 4 MB or 16 MB base
when that is the module: a custom pin-out does not change the partition
table.

## Pin rules the builder enforces

- ESP32: do not use GPIO 6–11 (flash), 16–17 (WROVER PSRAM), or 1 / 3
  (UART0). GPIO 34–39 are input-only and have no internal pull-up.
- ESP32-S3: do not use GPIO 26–37 (flash / octal PSRAM), 19 / 20 (USB),
  or 43 / 44 (UART0).
- GPIO 12 on ESP32 is a strapping pin. WS2812 is allowed there because
  the data line idles low.
- Amped GPIO 13 is amp enable. An encoder switch needs a different pin.
- Louder-S3 GPIO 16 / 17 are I2S WS and TAS PDN. Do not put N16R8 media
  buttons on those pins.

Board defaults and reserved pins: [HAL](hal.md),
[hardware](hardware/README.md).

## Keep NVS

The Docker output is a factory image. To rebuild official firmware and
keep Wi-Fi / EQ, use `task fw:flash` as described in
[Development](development.md).
