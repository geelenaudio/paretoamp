// Live log ring buffer + SSE stream source.
//
// Installs an esp_log vprintf hook that mirrors every ESP_LOGx line to:
//   1. the original vprintf (UART / JTAG), so serial debugging still works;
//   2. a FreeRTOS ring buffer consumed by the SSE handler.
//
// The ring buffer holds N most-recent formatted lines. On SSE connect the
// handler replays the current ring contents, then blocks on the ring for
// new entries.
//
// Only one subscriber is active at a time. A new `/api/logs/stream`
// connection bumps a monotonic epoch; the previous streaming task sees
// the drift and exits (last-writer-wins). That lets a fresh reload take
// over even if a stale tab is still holding a half-dead socket.
//
// Storage shape is "raw lines" rather than parsed {level, tag, msg}
// structs: we hand the client everything the UART saw and let the JS
// layer do the prettification. This keeps the firmware side small and
// makes future log-format changes a UI-only concern.
#pragma once

#include "esp_http_server.h"

namespace geelen_idf {

// Installs the vprintf hook. Safe to call multiple times (idempotent).
void logsInit();

// Enable/disable forwarding normal ESP_LOGx lines to UART0 (onboard green TX LED).
// When disabled, Web UI SSE logs continue working and encoder hold override blinks remain active.
void logsSetUartEnabled(bool enabled);
bool logsGetUartEnabled();

// Enable/disable per-step knob/UAC/protocol volume & mute logs (default false
// to prevent TinyUSB control-path stalls during USB knob stepping).
void logsSetKnobEnabled(bool enabled);
bool logsGetKnobEnabled();

// Register the SSE endpoint under /api/logs/stream. Called from
// registerApiHandlers once the ring is alive.
void logsRegisterStream(httpd_handle_t server);

}  // namespace geelen_idf
