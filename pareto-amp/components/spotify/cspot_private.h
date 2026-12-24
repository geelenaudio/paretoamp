/*
 *  (c) Philippe 2020, philippe_44@outlook.com
 *
 * This software is released under the MIT License.
 * https://opensource.org/licenses/MIT
 *
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "cspot_sink.h"
#include "esp_http_server.h"

struct cspot_s;

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  const char* device_name;
  int http_port;
  int bitrate;        /* 96, 160, or 320; 0 -> 160 */
  int initial_volume; /* 0..65535 */
  bool zeroconf;
  cspot_cmd_cb_t cmd_cb;
  cspot_data_cb_t data_cb;
} cspot_config_t;

struct cspot_s* cspot_create(const cspot_config_t* cfg);
bool cspot_cmd(struct cspot_s* ctx, cspot_event_t event, void* param);
void cspot_set_enabled(struct cspot_s* ctx, bool enabled);
void cspot_set_mdns_enabled(struct cspot_s* ctx, bool enabled);
void cspot_stop_session(struct cspot_s* ctx);
void cspot_set_device_name(struct cspot_s* ctx, const char* name);
void cspot_set_volume(struct cspot_s* ctx, int vol16);

esp_err_t cspot_handle_http_get(httpd_req_t* request);
esp_err_t cspot_handle_http_post(httpd_req_t* request);

#ifdef __cplusplus
}
#endif
