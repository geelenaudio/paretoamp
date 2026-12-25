# Board variants

Six PlatformIO environments share one firmware tree. The compile-time HAL
under `pareto-amp/src/hal/` selects pin maps, DAC drivers, flash layout,
and the EQ backend from the `BOARD_*` symbol passed by the active env.

Supporting another module is a HAL + env problem: pin header, flash size,
partition table, sdkconfig, and a named PlatformIO env. Protocol code
(Snapcast, AirPlay, Spotify, USB, Auto-Switch) stays shared.

| Product | SoC | Flash | PIO env | `BOARD_*` | Notes |
| ------- | --- | ----- | ------- | --------- | ----- |
| Amped-ESP32 | ESP32-WROVER-N8R8 | 8 MB | `amped-esp32-idf` | `BOARD_AMPED_WROVER` | Software volume + 10-band PEQ. No encoder (GPIO 13 is amp enable). WS2812 GPIO 12. BT A2DP, AirPlay 1, Spotify. |
| Amped-ESP32 4 MB | ESP32-WROVER 4 MB | 4 MB | `amped-esp32-4mb-idf` | `BOARD_AMPED_WROVER_4MB` | Same I2S as Amped-WROVER. Community EC11 on GPIO 32/33/14. WS2812 off. Voice MP3s omitted (832 KB SPIFFS). |
| Amped-ESP32-S3 | ESP32-S3-WROOM-N8R8 | 8 MB | `amped-esp32s3-idf` | `BOARD_AMPED_S3` | DevKitC-1 I2S (BCK=5, DATA=6). USB UAC. AirPlay 2. No encoder until a pinout exists. WS2812 GPIO 9. |
| Amped-ESP32-S3 N16R8 | ESP32-S3-N16R8 | 16 MB | `amped-esp32s3-n16r8-idf` | `BOARD_AMPED_S3_N16R8` | Community I2S (BCK=6, DATA=5). EC11 GPIO 12/13/14. Optional media buttons GPIO 16/17/18. WS2812 GPIO 48. USB UAC. AirPlay 2. |
| Louder-ESP32 / Plus | ESP32-WROVER-N8R8 | 8 MB | `louder-esp32-idf` | `BOARD_LOUDER_WROVER` | TAS hardware volume + 15-band PEQ. Encoder GPIO 35/14/13. |
| Louder-ESP32-S3 | ESP32-S3-WROOM-N8R8 | 8 MB | `louder-esp32s3-idf` | `BOARD_LOUDER_S3` | TAS5825M. USB UAC. Media buttons stay off: GPIO 16/17 are I2S WS / amp enable. |

Louder-ESP32 (TAS5805M) and Louder-ESP32-Plus (TAS5825M) share
`louder-esp32-idf` when the pinout matches; `tas5805m_init` probes `DIE_ID`
(`0x95` = TAS5825M). Amped Plus PCM5122 DSP is not in this firmware —
Amped envs always stay on software volume and software PEQ.

## Feature gates

These stay compile-time, keyed off the board header or `IDF_TARGET`:

| Feature | WROVER 8 MB | WROVER 4 MB | S3 N8R8 | S3 N16R8 | Louder WROVER | Louder S3 |
| ------- | ----------- | ----------- | ------- | -------- | ------------- | --------- |
| Classic BT A2DP | yes | yes | no | no | yes | no |
| USB UAC | no | no | yes | yes | no | yes |
| AirPlay | RAOP / AP1 | RAOP / AP1 | AirPlay 2 | AirPlay 2 | RAOP / AP1 | AirPlay 2 |
| Spotify Connect | yes | yes | yes | yes | yes | yes |
| Encoder | no | yes (32/33/14) | no | yes (12/13/14) | yes (35/14/13) | no |
| Media buttons | no | no | no | yes (16/17/18) | no | no |
| Voice prompts | yes | omitted | yes | yes | yes | yes |
| C++ exceptions | yes (cspot) | yes | yes | yes | yes | yes |

Regular ESP32 / WROVER images stay on AirPlay 1 / RAOP. AirPlay 2 needs
ESP32-S3 because HAP, PTP, FairPlay, and the buffered receiver exceed the
ESP32 CPU and RAM budget.

## How to add another module

1. Copy the closest `src/hal/boards/*.h` and set pins / capability flags.
2. Add a `BOARD_*` branch in `hal_board.h`.
3. Add a PlatformIO env with flash size, partition CSV, and sdkconfig.
4. Teach `scripts/merge_factory.py` the env slug and partition CSV.
5. Add a named Taskfile target and a CI matrix row.
6. Document the pinout under `docs/hardware/`.

Do not reuse an existing env for a different flash size or pin map. An
N16R8 image on N8R8 hardware (or the reverse) will boot the wrong I2S
pins and the wrong partition table.

## Build / flash

From the **repo root**:

```bash
task fw:targets
task fw:amped                          # Amped-WROVER 8 MB
task fw:amped-4mb                      # Amped-WROVER 4 MB
task fw:louder                         # Louder-WROVER, TAS58xx HW PEQ
task fw:amped-s3                       # Amped-S3 N8R8
task fw:amped-s3-n16                   # Amped-S3 N16R8
task fw:louder-s3
task fw:louder PIO_PORT=/dev/ttyACM0
```

Generic `task fw:build` / `fw:upload` default to `amped-esp32-idf`.

Raw PlatformIO (from `pareto-amp/`):

```bash
pio run -e amped-esp32-idf
pio run -e amped-esp32s3-n16r8-idf -t upload --upload-port /dev/ttyACM0
```

`hal_board.h` includes exactly one of `src/hal/boards/*.h`. Amped builds
compile `dac_none.cpp` (GPIO amp enable). Louder builds compile
`dac_tas5825m.cpp` and link `components/tas5805m`.

Original Amped-WROVER remains the on-device validated Geelen target.
N16R8 and 4 MB WROVER were hardware-validated in the community ports.
S3 N8R8 and both Louder envs stay build-validated until confirmed on
those schematics. See [hardware/README.md](hardware/README.md) and
[roadmap.md](roadmap.md).
