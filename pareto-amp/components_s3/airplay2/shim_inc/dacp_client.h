// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

void dacp_init(void);
void dacp_set_session(const char *dacp_id, const char *active_remote,
                      uint32_t client_ip);
void dacp_clear_session(void);
bool dacp_is_active(void);
bool dacp_probe_service(void);
esp_err_t dacp_send_command(const char *cmd);
esp_err_t dacp_send_playpause(void);
esp_err_t dacp_send_play(void);
esp_err_t dacp_send_pause(void);
esp_err_t dacp_send_next(void);
esp_err_t dacp_send_prev(void);
esp_err_t dacp_send_stop(void);
esp_err_t dacp_send_volume_up(void);
esp_err_t dacp_send_volume_down(void);
