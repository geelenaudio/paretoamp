// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"

#define AUDIO_PLAYBACK_TASK_PRIORITY 9

typedef enum {
  AUDIO_CHANNEL_STEREO = 0,
  AUDIO_CHANNEL_LEFT,
  AUDIO_CHANNEL_RIGHT,
  AUDIO_CHANNEL_MONO,
} audio_channel_mode_t;

esp_err_t audio_output_init(void);
void audio_output_start(void);
void audio_output_flush(void);
void audio_output_stop(void);
void audio_output_set_sample_rate(uint32_t rate);
void audio_output_set_source_rate(int rate);
uint32_t audio_output_get_hardware_latency_us(void);
bool audio_output_get_pipeline_us(int64_t *now_us, uint32_t *pipeline_us);
int64_t audio_output_get_next_playout_time_ns(int64_t now_us);
uint32_t audio_output_get_underruns(void);
