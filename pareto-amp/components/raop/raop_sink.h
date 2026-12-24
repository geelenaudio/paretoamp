/*
   This example code is in the Public Domain (or CC0 licensed, at your option.)

   Unless required by applicable law or agreed to in writing, this
   software is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR
   CONDITIONS OF ANY KIND, either express or implied.
*/

#ifndef RAOP_SINK_H
#define RAOP_SINK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdarg.h>

#define RAOP_SAMPLE_RATE 44100

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  RAOP_SETUP,
  RAOP_STREAM,
  RAOP_PLAY,
  RAOP_FLUSH,
  RAOP_METADATA,
  RAOP_ARTWORK,
  RAOP_PROGRESS,
  RAOP_PAUSE,
  RAOP_STOP,
  RAOP_STALLED,
  RAOP_VOLUME,
  RAOP_TIMING,
  RAOP_PREV,
  RAOP_NEXT,
  RAOP_REW,
  RAOP_FWD,
  RAOP_VOLUME_UP,
  RAOP_VOLUME_DOWN,
  RAOP_RESUME,
  RAOP_TOGGLE
} raop_event_t;

typedef bool (*raop_cmd_cb_t)(raop_event_t event, ...);
typedef void (*raop_data_cb_t)(const uint8_t *data, size_t len, uint32_t playtime);

#ifdef __cplusplus
}
#endif

#endif /* RAOP_SINK_H */
