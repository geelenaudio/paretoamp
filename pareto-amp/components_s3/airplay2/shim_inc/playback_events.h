// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
  PLAYBACK_SOURCE_NONE = 0,
  PLAYBACK_SOURCE_AIRPLAY,
  PLAYBACK_SOURCE_BLUETOOTH,
  PLAYBACK_SOURCE_USB,
  PLAYBACK_SOURCE_SENDSPIN,
  PLAYBACK_SOURCE_COUNT,
} playback_source_t;

typedef enum {
  PLAYBACK_EVENT_CONNECTED,
  PLAYBACK_EVENT_PLAYING,
  PLAYBACK_EVENT_PAUSED,
  PLAYBACK_EVENT_DISCONNECTED,
  PLAYBACK_EVENT_METADATA,
} playback_event_t;

#define METADATA_STRING_MAX 64

typedef struct {
  char title[METADATA_STRING_MAX];
  char artist[METADATA_STRING_MAX];
  char album[METADATA_STRING_MAX];
  char genre[METADATA_STRING_MAX];
  uint32_t duration_secs;
  uint32_t position_secs;
  bool has_artwork;
} playback_metadata_t;

typedef union {
  playback_metadata_t metadata;
} playback_event_data_t;

void playback_events_emit(playback_source_t source, playback_event_t event,
                          const playback_event_data_t *data);
