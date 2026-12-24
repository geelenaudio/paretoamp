# Hardware variants index

This firmware targets four boards. Every build uses the same code tree; the
[`src/hal/`](../../pareto-amp/src/hal/) layer selects pinouts, DAC
drivers, and EQ backend at compile time.

| Board                                                                                      | SoC                       | DAC / amp            | Volume     | EQ backend | Bands | RGB GPIO | PIO env               |
| ------------------------------------------------------------------------------------------ | ------------------------- | -------------------- | ---------- | ---------- | ----- | -------- | --------------------- |
| [Amped-ESP32 (WROVER)](amped-wrover.md) · [Wiring & Flashing](amped-wrover-4mb-wiring-flashing.md) | ESP32-WROVER (4 MB / 8 MB) | UDA1334A / PCM5100A  | Software   | Software   | 10    | 12       | `amped-esp32-idf`     |
| [Amped-ESP32-S3-N16R8](amped-s3.md) · [Wiring & Flashing](amped-s3-n16r8-wiring-flashing.md)      | ESP32-S3-N16R8 (16 MB / 8 MB Octal) | UDA1334A / PCM5100A | Software | Software | 10    | 9        | `amped-esp32s3-idf`   |
| [Louder-ESP32-Plus (WROVER)](louder-wrover.md)                                             | ESP32-WROVER-N8R8         | TAS5805M or TAS5825M | TAS `0x4C` | Hardware   | 15    | 12       | `louder-esp32-idf`    |
| [Louder-ESP32-S3](louder-s3.md)                                                            | ESP32-S3-WROOM-N8R8       | TAS5825M             | TAS `0x4C` | Hardware   | 15    | 21       | `louder-esp32s3-idf`  |

RGB is optional WS2812B on Sonocotta `RGB OUT`. Pixel count and peak
brightness are compile-time per board: Amped-WROVER is **12 / 10**;
Louder-WROVER is **8 / 50**; S3 headers default to **1 / 50**. Override with
`-DHAL_WS2812_COUNT=N` / `-DHAL_WS2812_MAX_DUTY=N` (count cap 64). See
[`docs/hal.md`](../hal.md). Louder-WROVER also has a rotary encoder
(GPIO 35/14/13); Amped-WROVER cannot use GPIO 13 for that (amp enable).

See [`docs/board_variants.md`](../board_variants.md) for the HAL rationale and
[`docs/hal.md`](../hal.md) for the layering (per-board header → DAC HAL → the
rest of the firmware).

Louder analog PLAY, hardware volume, and 15-band PEQ are documented against
[tas5825m.pdf](tas5825m.pdf) (SLASEH7H). [slaa847.pdf](slaa847.pdf) is
EEPROM-via-SPI boot (unused). [sbaa414.pdf](sbaa414.pdf) is PCM6xx0 ADC
biquads (Q1.31), not TAS coefficient format.

## Validation status

- **Amped-ESP32-S3-N16R8** (`amped-esp32s3-idf`): hardware-validated on UDA1334A I2S DAC + EC11 rotary encoder (`COM5`, `COM6`, `COM8`) in [oskpozn/paretoamp-S3N16R8](https://github.com/oskpozn/paretoamp-S3N16R8).
- **Amped-ESP32-WROVER 4 MB** (`amped-esp32-idf`): hardware-validated on UDA1334A + EC11 (`COM4`) in [oskpozn/paretoamp-wrover-4mb](https://github.com/oskpozn/paretoamp-wrover-4mb).
- **Louder-WROVER & Louder-S3:** build-validated (`pio run -e <env>`), see [`docs/roadmap.md`](../roadmap.md).
