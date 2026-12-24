# Board variants

Four PlatformIO environments share one firmware tree. The compile-time HAL
under `pareto-amp/src/hal/` selects pin maps, DAC drivers, and the
EQ backend from the `BOARD_*` symbol passed by the active env.

| Product                | SoC                     | PIO env              | `BOARD_*`             | Volume + EQ + Protocols                                    |
| ---------------------- | ----------------------- | -------------------- | --------------------- | ---------------------------------------------------------- |
| Amped-ESP32            | ESP32-WROVER (4 MB / 8 MB) | `amped-esp32-idf` | `BOARD_AMPED_WROVER`  | Software volume + 10-band PEQ, EC11 encoder, BT/Snap/AP1/Spotify *(see [paretoamp-wrover-4mb](https://github.com/oskpozn/paretoamp-wrover-4mb) for 4 MB builds)* |
| Amped-ESP32-S3-N16R8   | ESP32-S3 (16 MB / 8 MB Octal) | `amped-esp32s3-idf` | `BOARD_AMPED_S3`    | Software volume + 10-band PEQ, EC11 encoder, 48 kHz USB UAC2 + Snap/AP1/Spotify/DLNA Auto-Switch |
| Louder-ESP32 / Plus    | ESP32-WROVER-N8R8       | `louder-esp32-idf`   | `BOARD_LOUDER_WROVER` | TAS hardware volume + 15-band PEQ per channel              |
| Louder-ESP-Pro         | ESP32-S3-WROOM          | `louder-esp32s3-idf` | `BOARD_LOUDER_S3`     | TAS5825M hardware volume + 15-band PEQ per channel; USB UAC2 |

Louder-ESP32 (TAS5805M) and Louder-ESP32-Plus (TAS5825M) share
`louder-esp32-idf` when the pinout matches; `tas5805m_init` probes `DIE_ID`
(`0x95` = TAS5825M). Amped Plus PCM5122 DSP is not in this firmware —
Amped envs always stay on software volume and software PEQ.

Bluetooth AVRCP still syncs the same 0–100% control value on every board.

Build / flash from the **repo root** (named tasks pick the env so you cannot
silently write Amped firmware onto a Louder board):

```bash
task fw:targets
task fw:amped                          # Amped-WROVER, software PEQ
task fw:louder                         # Louder-WROVER, TAS58xx HW PEQ
task fw:amped-s3
task fw:louder-s3
task fw:louder PIO_PORT=/dev/ttyACM0   # override serial port
```

Generic `task fw:build` / `fw:upload` default to `amped-esp32-idf`. To point
them at Louder, pass the env (shell prefix **or** CLI var — both work):

```bash
task fw:upload PIO_ENV=louder-esp32-idf
PIO_ENV=louder-esp32-idf task fw:upload
```

Raw PlatformIO (from `pareto-amp/`):

```bash
pio run -e amped-esp32-idf
pio run -e louder-esp32-idf -t upload --upload-port /dev/ttyUSB0
```

`hal_board.h` includes exactly one of `src/hal/boards/*.h`. Amped builds
compile `dac_none.cpp` (GPIO amp enable). Louder builds compile
`dac_tas5825m.cpp` and link `components/tas5805m`.

**Amped-ESP32-S3-N16R8** (`amped-esp32s3-idf` in [oskpozn/paretoamp-S3N16R8](https://github.com/oskpozn/paretoamp-S3N16R8)) is hardware-validated on UDA1334A I2S DAC + EC11 rotary encoder (`COM5`/`COM6`/`COM8`). Classic Bluetooth A2DP is disabled on S3 (`supports_bt: false`). **Amped-ESP32-WROVER 4 MB** (`amped-esp32-idf`) is maintained and hardware-validated in [oskpozn/paretoamp-wrover-4mb](https://github.com/oskpozn/paretoamp-wrover-4mb). The Louder S3/WROVER envs stay build-validated upstream. See [hardware/README.md](hardware/README.md), [amped-s3-n16r8-wiring-flashing.md](hardware/amped-s3-n16r8-wiring-flashing.md), and [roadmap.md](roadmap.md).
