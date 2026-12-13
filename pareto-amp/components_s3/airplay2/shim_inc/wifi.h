// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stddef.h>
#include "esp_err.h"

esp_err_t wifi_get_mac_str(char *mac_str, size_t len);
