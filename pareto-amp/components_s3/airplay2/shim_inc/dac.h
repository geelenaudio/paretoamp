// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "esp_err.h"

static inline esp_err_t dac_set_volume(float volume_db) {
  (void)volume_db;
  return ESP_OK;
}
