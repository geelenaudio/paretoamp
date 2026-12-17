// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  PARETO_AP2_EVT_CONNECTED = 0,
  PARETO_AP2_EVT_PLAYING,
  PARETO_AP2_EVT_PAUSED,
  PARETO_AP2_EVT_DISCONNECTED,
  PARETO_AP2_EVT_METADATA,
} pareto_ap2_event_t;

typedef struct {
  void (*get_device_name)(char *out, size_t len);
  void (*get_hostname)(char *out, size_t len);
  float (*get_volume_db)(void);
  void (*set_volume_db)(float volume_db);
  void (*on_activity)(bool active);
  void (*on_playback_event)(pareto_ap2_event_t evt, const char *title,
                            const char *artist, const char *album);
  void (*on_flush)(void);
  void (*on_source_rate)(int sample_rate);
  bool (*get_pipeline_us)(int64_t *now_us, uint32_t *pipeline_us);
  uint32_t (*get_hardware_latency_us)(void);
} pareto_ap2_callbacks_t;

void pareto_ap2_set_callbacks(const pareto_ap2_callbacks_t *callbacks);

esp_err_t pareto_ap2_init(void);
esp_err_t pareto_ap2_start_rtsp(void);
void pareto_ap2_stop_rtsp(void);
void pareto_ap2_publish_mdns(void);
void pareto_ap2_remove_mdns(void);
void pareto_ap2_end_session(void);
void pareto_ap2_set_volume_db(float volume_db);
uint8_t pareto_ap2_get_protocol_version(void);
size_t pareto_ap2_read_pcm(int16_t *buffer, size_t frames);
bool pareto_ap2_is_playing(void);
bool pareto_ap2_has_data(void);

#ifdef __cplusplus
}
#endif
