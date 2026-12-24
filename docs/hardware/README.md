# Hardware variants index

This firmware targets six boards. Every build uses the same code tree; the
[`src/hal/`](../../pareto-amp/src/hal/) layer selects pinouts, DAC
drivers, flash layout, and EQ backend at compile time.

| Board | SoC | Flash | DAC / amp | Volume | EQ | RGB GPIO | PIO env |
| ----- | --- | ----- | --------- | ------ | -- | -------- | ------- |
| [Amped-ESP32 (WROVER)](amped-wrover.md) | ESP32-WROVER-N8R8 | 8 MB | PCM5100A + TPA311x | Software | Software 10 | 12 | `amped-esp32-idf` |
| [Amped-ESP32 4 MB](amped-wrover-4mb.md) | ESP32-WROVER 4 MB | 4 MB | UDA1334A / PCM5100A | Software | Software 10 | off | `amped-esp32-4mb-idf` |
| [Amped-ESP32-S3](amped-s3.md) | ESP32-S3-WROOM-N8R8 | 8 MB | PCM5100A + TPA311x | Software | Software 10 | 9 | `amped-esp32s3-idf` |
| [Amped-ESP32-S3 N16R8](amped-s3-n16r8.md) | ESP32-S3-N16R8 | 16 MB | UDA1334A / PCM5100A | Software | Software 10 | 48 | `amped-esp32s3-n16r8-idf` |
| [Louder-ESP32-Plus (WROVER)](louder-wrover.md) | ESP32-WROVER-N8R8 | 8 MB | TAS5805M or TAS5825M | TAS `0x4C` | Hardware 15 | 12 | `louder-esp32-idf` |
| [Louder-ESP32-S3](louder-s3.md) | ESP32-S3-WROOM-N8R8 | 8 MB | TAS5825M | TAS `0x4C` | Hardware 15 | 21 | `louder-esp32s3-idf` |

RGB is optional WS2812B on Sonocotta `RGB OUT`, except the N16R8 onboard
LED on GPIO 48 and the 4 MB community wiring that leaves RGB off. Pixel
count and peak brightness are compile-time per board: Amped-WROVER is
**12 / 10**; Louder-WROVER is **8 / 50**; S3 headers default to **1 / 50**.
Override with `-DHAL_WS2812_COUNT=N` / `-DHAL_WS2812_MAX_DUTY=N` (count
cap 64). See [`docs/hal.md`](../hal.md).

Encoders: Louder-WROVER GPIO 35/14/13; Amped 4 MB GPIO 32/33/14;
N16R8 GPIO 12/13/14. Amped-WROVER 8 MB cannot use GPIO 13 for encoder
switch (amp enable). Media buttons GPIO 16/17/18 are N16R8-only.

See [`docs/board_variants.md`](../board_variants.md) for the HAL rationale
and [`docs/hal.md`](../hal.md) for the layering.

Louder analog PLAY, hardware volume, and 15-band PEQ are documented against
[tas5825m.pdf](tas5825m.pdf) (SLASEH7H). [slaa847.pdf](slaa847.pdf) is
EEPROM-via-SPI boot (unused). [sbaa414.pdf](sbaa414.pdf) is PCM6xx0 ADC
biquads (Q1.31), not TAS coefficient format.

## Validation status

- **Amped-WROVER 8 MB** (`amped-esp32-idf`): validated on-device by the
  Geelen refactor (`/dev/ttyUSB0`).
- **Amped-S3 N16R8** and **Amped-WROVER 4 MB**: hardware-validated in the
  community ports; now built as separate envs in this tree.
- **Amped-S3 N8R8, Louder-WROVER, Louder-S3:** build-validated
  (`pio run -e <env>`). On-device bring-up is in
  [`docs/roadmap.md`](../roadmap.md).
