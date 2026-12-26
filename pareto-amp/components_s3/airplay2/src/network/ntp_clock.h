// SPDX-FileCopyrightText: 2026 airplay-esp32 contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

/**
 * NTP-like timing for AirPlay 1 synchronization.
 * Sends timing requests to the sender and calculates clock offset from
 * responses. Based on shairport-sync's timing implementation.
 */

/**
 * Start NTP timing client.
 * Sends periodic timing requests to the remote client and calculates offset.
 * @param remote_ip Remote IP address (network byte order)
 * @param remote_port Remote timing port (0 to listen/sync-only without polling)
 * @param local_port Optional local timing port (if 0 on entry, filled with bound port)
 * @return ESP_OK on success
 */
esp_err_t ntp_clock_start_client(uint32_t remote_ip, uint16_t remote_port,
                                 uint16_t *local_port);

/**
 * Reset NTP clock state without starting a UDP client.
 */
void ntp_clock_reset(void);

/**
 * Observe an AirPlay 1 (0x54) sync packet timestamp as a provisional NTP
 * clock offset fallback when RTT polling (0xD2/0xD3) has not locked yet.
 */
void ntp_clock_observe_sync(uint64_t network_time_ns, int64_t arrival_ns);

/**
 * Stop NTP timing and free resources.
 */
void ntp_clock_stop(void);

/**
 * Check if NTP timing is synchronized.
 * @return true if we have valid offset measurements
 */
bool ntp_clock_is_locked(void);

/**
 * Get current offset from local clock to remote time in nanoseconds.
 * remote_time = local_time + offset
 */
int64_t ntp_clock_get_offset_ns(void);
