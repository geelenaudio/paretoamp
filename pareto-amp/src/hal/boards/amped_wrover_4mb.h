// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Geelen Audio contributors
//
// Amped-ESP32 on a 4 MB flash WROVER / WROOM module + UDA1334A / PCM5100A.
// I2S and amp-enable match the 8 MB Amped-WROVER. The community 4 MB port
// adds an EC11 encoder on GPIO 32/33/14 (GPIO 13 stays amp enable) and
// leaves WS2812 off so the Status LED card stays hidden on that wiring.
//
// Flash layout is `partitions_4mb.csv` (832 KB SPIFFS). Voice MP3s are
// omitted from this image; missing clips are non-fatal.

#pragma once

#include "driver/gpio.h"
#include <cstdint>

#define HAL_BOARD_NAME "Amped-ESP32 (WROVER 4 MB)"

#define HAL_CHIP_FAMILY "esp32"
#define HAL_PSRAM_MB    4

// ---- I2S (audio output) ---------------------------------------------------
#define HAL_PIN_I2S_BCK  GPIO_NUM_26
#define HAL_PIN_I2S_WS   GPIO_NUM_25
#define HAL_PIN_I2S_DATA GPIO_NUM_22

// ---- Encoder (community 4 MB wiring; SW is not GPIO 13) -------------------
#define HAL_HAS_ENCODER 1
#define HAL_PIN_ENC_A   GPIO_NUM_32
#define HAL_PIN_ENC_B   GPIO_NUM_33
#define HAL_PIN_ENC_SW  GPIO_NUM_14

// ---- Amplifier enable ----------------------------------------------------
#define HAL_HAS_AMP_EN    1
#define HAL_PIN_AMP_EN    GPIO_NUM_13
#define HAL_I2S_STABLE_MS 50

// ---- DAC control ---------------------------------------------------------
#define HAL_HAS_I2C_DAC   0
#define HAL_HAS_HW_PEQ    0

// Classic ESP32 has no USB PHY; the USB jack is a UART bridge.
#define HAL_HAS_USB_AUDIO 0

// ---- WS2812B (disabled on the community 4 MB wiring) ---------------------
#define HAL_HAS_WS2812  0
#define HAL_PIN_WS2812  GPIO_NUM_12
#ifndef HAL_WS2812_COUNT
#define HAL_WS2812_COUNT 12
#endif
#ifndef HAL_WS2812_MAX_DUTY
#define HAL_WS2812_MAX_DUTY 10
#endif

// ---- EQ cap ---------------------------------------------------------------
#define HAL_EQ_MAX_BANDS_ACTIVE 10
