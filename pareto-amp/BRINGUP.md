# Pareto Amp bring-up checklist

Pick the env for the board you are flashing. Named tasks from the repo
root: `task fw:amped`, `task fw:amped-4mb`, `task fw:louder`,
`task fw:amped-s3`, `task fw:amped-s3-n16`, `task fw:louder-s3`.
Pin maps: [docs/hardware/README.md](../docs/hardware/README.md).

## Serial logging

- Build/upload: `pio run -e <env> -t upload`
- Monitor: `pio device monitor -e <env>`
- If you see nothing, press **RESET** once while the monitor is open.

Expected early output:

- ROM boot text
- `Pareto Amp – ESP-IDF env boot`
- `HAL_BOARD_NAME` matching the board you flashed

## First boot after partition changes

- Erase once: `pio run -e <env> -t erase`
- Upload again.

Expected:

- No `esp_littlefs: partition "spiffs" could not be found` errors.

## Network / UI

- If STA credentials are not configured, the device starts AP:
  - SSID: `Geelen-Audio` (open, no password)
  - IP: `192.168.4.1`
- Visit `/` and `/api/state` in a browser.

## Louder / S3 / community boards

S3 and Louder envs compile with `pio run -e amped-esp32s3-idf` (etc).
Amped-S3 N8R8 and both Louder pin maps are DevKitC-1 / sonocotta
defaults — confirm the schematic before flashing real hardware.
N16R8 uses BCK=6 / DATA=5. 4 MB Amped uses the 8 MB I2S map plus
encoder GPIO 32/33/14.

Louder boot should log `DAC (Louder-…) init` and `TAS5825M detected`.
See [docs/board_variants.md](../docs/board_variants.md).

## Audio

- I2S init logs use HAL pins (Amped-WROVER: WS=25, BCK=26, DATA=22;
  N16R8: WS=4, BCK=6, DATA=5).
- Amp enable should log `Amp enable (GPIO 13) HIGH` on Amped-WROVER.
- Fresh-flash default is Bluetooth on WROVER and USB on S3.
- If source is Bluetooth, you should see `a2dp_pump up` then the A2DP
  sink start.

## Troubleshooting signals

- Capture free heap / PSRAM early in boot if you suspect memory pressure.
- If BT fails to start on WROVER, switch source to Network (Snapcast)
  to confirm whether the pressure is BT-specific.
- The 4 MB image has no voice MP3s; missing clips are expected.
