// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Geelen Audio contributors
//
// Amped-ESP32-S3 on ESP32-S3-N16R8 (16 MB flash, 8 MB octal PSRAM) with
// UDA1334A / PCM5100A I2S DAC. Community pin map from the N16R8 port:
// I2S BCK/DATA are swapped versus the N8R8 DevKitC-1 header, an EC11
// encoder sits on GPIO 12/13/14, optional media buttons on 16/17/18, and
// the onboard WS2812 is GPIO 48.
//
// Do not flash this header's env onto an N8R8 Amped-S3: the I2S pins and
// flash layout differ. Use `amped-esp32s3-idf` for WROOM-N8R8.

#pragma once

#include "driver/gpio.h"
#include <cstdint>

#define HAL_BOARD_NAME "Amped-ESP32-S3 (N16R8)"

#define HAL_CHIP_FAMILY "esp32s3"
#define HAL_PSRAM_MB    8

// ---- I2S (audio output) ---------------------------------------------------
#define HAL_PIN_I2S_BCK  GPIO_NUM_6
#define HAL_PIN_I2S_WS   GPIO_NUM_4
#define HAL_PIN_I2S_DATA GPIO_NUM_5

// ---- Amplifier enable ----------------------------------------------------
#define HAL_HAS_AMP_EN    1
#define HAL_PIN_AMP_EN    GPIO_NUM_7
#define HAL_I2S_STABLE_MS 50

// ---- DAC control ---------------------------------------------------------
#define HAL_HAS_I2C_DAC 0
#define HAL_HAS_HW_PEQ  0

// Native USB PHY (GPIO 19/20). UAC gadget is S3-only.
#define HAL_HAS_USB_AUDIO 1

// ---- WS2812B (onboard ESP32-S3-N16R8 RGB LED on GPIO 48) -----------------
#define HAL_HAS_WS2812  1
#define HAL_PIN_WS2812  GPIO_NUM_48
#ifndef HAL_WS2812_COUNT
#define HAL_WS2812_COUNT 1
#endif
#ifndef HAL_WS2812_MAX_DUTY
#define HAL_WS2812_MAX_DUTY 50
#endif

// ---- EQ cap ---------------------------------------------------------------
#define HAL_EQ_MAX_BANDS_ACTIVE 10

#define HAL_HAS_ENCODER 1
#define HAL_PIN_ENC_A   GPIO_NUM_12
#define HAL_PIN_ENC_B   GPIO_NUM_13
#define HAL_PIN_ENC_SW  GPIO_NUM_14

// Optional mechanical media switches (active-LOW to GND, internal pull-ups).
// GPIO 16/17/18 conflict with Louder-S3 I2S WS / amp enable, so these stay
// N16R8-only.
#define HAL_HAS_MEDIA_BTNS 1
#define HAL_PIN_BTN_PREV   GPIO_NUM_16
#define HAL_PIN_BTN_PAUSE  GPIO_NUM_17
#define HAL_PIN_BTN_NEXT   GPIO_NUM_18
