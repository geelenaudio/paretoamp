// SPDX-License-Identifier: GPL-3.0-or-later

#include "pareto_ap2_api.h"

#include <stdio.h>
#include <string.h>

#include "audio_output.h"
#include "audio_receiver.h"
#include "dacp_client.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "hap.h"
#include "mdns_airplay.h"
#include "playback_events.h"
#include "ptp_clock.h"
#include "rtsp_server.h"
#include "settings.h"
#include "wifi.h"

static pareto_ap2_callbacks_t s_cb = {0};
static float s_cached_vol_db = -15.0f;

static void on_receiver_activity(bool active) {
  if (s_cb.on_activity) {
    s_cb.on_activity(active);
  }
}

void pareto_ap2_set_callbacks(const pareto_ap2_callbacks_t *callbacks) {
  if (callbacks) {
    s_cb = *callbacks;
  } else {
    memset(&s_cb, 0, sizeof(s_cb));
  }
}

esp_err_t pareto_ap2_init(void) {
  esp_err_t err = ptp_clock_init();
  if (err != ESP_OK) {
    return err;
  }
  err = hap_init();
  if (err != ESP_OK) {
    return err;
  }
  err = audio_receiver_init();
  if (err != ESP_OK) {
    return err;
  }
  audio_receiver_set_activity_callback(on_receiver_activity);
  return ESP_OK;
}

esp_err_t pareto_ap2_start_rtsp(void) { return rtsp_server_start(); }

void pareto_ap2_stop_rtsp(void) { rtsp_server_stop(); }

void pareto_ap2_publish_mdns(void) { mdns_airplay_init(); }

void pareto_ap2_remove_mdns(void) { mdns_airplay_remove(); }

void pareto_ap2_end_session(void) {
  rtsp_server_disconnect_clients();
  audio_receiver_end_session();
}

void pareto_ap2_set_volume_db(float volume_db) { airplay_set_volume(volume_db); }

uint8_t pareto_ap2_get_protocol_version(void) {
  return airplay_get_protocol_version();
}

size_t pareto_ap2_read_pcm(int16_t *buffer, size_t frames) {
  return audio_receiver_read(buffer, frames);
}

bool pareto_ap2_is_playing(void) { return audio_receiver_is_playing(); }

bool pareto_ap2_has_data(void) { return audio_receiver_has_data(); }

// ---- Shim implementations called by AirPlay 2 core ----

esp_err_t settings_get_device_name(char *name, size_t len) {
  if (!name || len == 0) {
    return ESP_ERR_INVALID_ARG;
  }
  if (s_cb.get_device_name) {
    s_cb.get_device_name(name, len);
  } else {
    strlcpy(name, "Pareto Amp", len);
  }
  return ESP_OK;
}

void settings_device_name_to_hostname(const char *name, char *out,
                                      size_t out_len) {
  if (!out || out_len == 0) {
    return;
  }
  if (s_cb.get_hostname) {
    s_cb.get_hostname(out, out_len);
    if (out[0] != '\0') {
      return;
    }
  }
  if (!name || !name[0]) {
    strlcpy(out, "pareto-amp", out_len);
    return;
  }
  size_t w = 0;
  for (size_t i = 0; name[i] && w + 1 < out_len; i++) {
    char c = name[i];
    if (c >= 'A' && c <= 'Z') {
      c = (char)(c - 'A' + 'a');
    }
    if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-') {
      out[w++] = c;
    } else if (c == ' ' || c == '_') {
      if (w > 0 && out[w - 1] != '-') {
        out[w++] = '-';
      }
    }
  }
  while (w > 0 && out[w - 1] == '-') {
    w--;
  }
  out[w] = '\0';
  if (w == 0) {
    strlcpy(out, "pareto-amp", out_len);
  }
}

bool settings_airplay_v1(void) { return false; }

esp_err_t settings_get_volume(float *out_db) {
  if (!out_db) {
    return ESP_ERR_INVALID_ARG;
  }
  if (s_cb.get_volume_db) {
    s_cached_vol_db = s_cb.get_volume_db();
  }
  *out_db = s_cached_vol_db;
  return ESP_OK;
}

esp_err_t settings_set_volume(float volume_db) {
  s_cached_vol_db = volume_db;
  if (s_cb.set_volume_db) {
    s_cb.set_volume_db(volume_db);
  }
  return ESP_OK;
}

esp_err_t settings_persist_volume(void) { return ESP_OK; }

esp_err_t wifi_get_mac_str(char *mac_str, size_t len) {
  if (!mac_str || len < 18) {
    return ESP_ERR_INVALID_ARG;
  }
  uint8_t mac[6] = {0};
  esp_err_t err = esp_read_mac(mac, ESP_MAC_WIFI_STA);
  if (err != ESP_OK) {
    return err;
  }
  snprintf(mac_str, len, "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1],
           mac[2], mac[3], mac[4], mac[5]);
  return ESP_OK;
}

void playback_events_emit(playback_source_t source, playback_event_t event,
                          const playback_event_data_t *data) {
  (void)source;
  if (!s_cb.on_playback_event) {
    return;
  }
  pareto_ap2_event_t evt = PARETO_AP2_EVT_DISCONNECTED;
  switch (event) {
  case PLAYBACK_EVENT_CONNECTED:
    evt = PARETO_AP2_EVT_CONNECTED;
    break;
  case PLAYBACK_EVENT_PLAYING:
    evt = PARETO_AP2_EVT_PLAYING;
    break;
  case PLAYBACK_EVENT_PAUSED:
    evt = PARETO_AP2_EVT_PAUSED;
    break;
  case PLAYBACK_EVENT_DISCONNECTED:
    evt = PARETO_AP2_EVT_DISCONNECTED;
    break;
  case PLAYBACK_EVENT_METADATA:
    evt = PARETO_AP2_EVT_METADATA;
    break;
  }
  const char *title =
      (data && event == PLAYBACK_EVENT_METADATA) ? data->metadata.title : NULL;
  const char *artist =
      (data && event == PLAYBACK_EVENT_METADATA) ? data->metadata.artist : NULL;
  const char *album =
      (data && event == PLAYBACK_EVENT_METADATA) ? data->metadata.album : NULL;
  s_cb.on_playback_event(evt, title, artist, album);
}

void dacp_init(void) {}
void dacp_set_session(const char *dacp_id, const char *active_remote,
                      uint32_t client_ip) {
  (void)dacp_id;
  (void)active_remote;
  (void)client_ip;
}
void dacp_clear_session(void) {}
bool dacp_is_active(void) { return false; }
bool dacp_probe_service(void) { return false; }
esp_err_t dacp_send_command(const char *cmd) {
  (void)cmd;
  return ESP_ERR_NOT_SUPPORTED;
}
esp_err_t dacp_send_playpause(void) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t dacp_send_play(void) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t dacp_send_pause(void) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t dacp_send_next(void) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t dacp_send_prev(void) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t dacp_send_stop(void) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t dacp_send_volume_up(void) { return ESP_ERR_NOT_SUPPORTED; }
esp_err_t dacp_send_volume_down(void) { return ESP_ERR_NOT_SUPPORTED; }

esp_err_t audio_output_init(void) { return ESP_OK; }
void audio_output_start(void) {}
void audio_output_stop(void) {}
void audio_output_flush(void) {
  if (s_cb.on_flush) {
    s_cb.on_flush();
  }
}
void audio_output_set_sample_rate(uint32_t rate) {
  if (s_cb.on_source_rate) {
    s_cb.on_source_rate((int)rate);
  }
}
void audio_output_set_source_rate(int rate) {
  if (s_cb.on_source_rate) {
    s_cb.on_source_rate(rate);
  }
}
uint32_t audio_output_get_hardware_latency_us(void) {
  if (s_cb.get_hardware_latency_us) {
    return s_cb.get_hardware_latency_us();
  }
  return 185000U;
}
bool audio_output_get_pipeline_us(int64_t *now_us, uint32_t *pipeline_us) {
  if (s_cb.get_pipeline_us) {
    return s_cb.get_pipeline_us(now_us, pipeline_us);
  }
  return false;
}
int64_t audio_output_get_next_playout_time_ns(int64_t now_us) {
  return (now_us * 1000LL) +
         ((int64_t)audio_output_get_hardware_latency_us() * 1000LL);
}
uint32_t audio_output_get_underruns(void) { return 0; }
