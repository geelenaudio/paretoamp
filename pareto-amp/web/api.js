// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Geelen Audio contributors
//
// Thin JSON wrappers around the firmware REST API. Every call returns a
// resolved JSON body or throws; component code handles the throw via the toast
// system.
//
// Phase 4 adds a push-based state channel (`/api/state/stream`, server-sent
// events). `api.subscribeState(cb)` opens the stream lazily, fans out to
// every subscriber, and replays the latest snapshot to late joiners so a
// page mounting after the first event still gets state immediately. Pages
// that previously called `api.getState()` once on mount can switch to a
// subscription with no additional polling — mutations on any device or tab
// land in the local view within ~250 ms (the firmware-side debounce).
// Phone AVRCP volume arrives as `volume.live` on those snapshots, so the
// SPA does not need a REST poll. The App shell keeps one
// subscription for the lifetime of the tab so volume stays fresh on every
// route. Pages that need the one-shot semantics keep using `api.getState()`.

async function j(method, url, body) {
  const init = { method, headers: {} };
  if (body !== undefined) {
    init.headers["Content-Type"] = "application/json";
    init.body = JSON.stringify(body);
  }
  const res = await fetch(url, init);
  const text = await res.text();
  let json = null;
  if (text) {
    try { json = JSON.parse(text); } catch { /* non-JSON fallback */ }
  }
  if (!res.ok) {
    const msg = (json && (json.error || json.message)) || text || res.statusText;
    const err = new Error(`${res.status} ${res.statusText}: ${msg}`);
    err.status = res.status;
    throw err;
  }
  return json ?? {};
}

function isNotFound(err) {
  return !!(err && (err.status === 404 || String(err.message || err).startsWith("404 ")));
}

const LEGACY_SOURCE_MODE = [
  "bluetooth",
  "snapclient",
  "dlna",
  "test_tone",
  "usb",
  "airplay",
  "spotify",
];

async function getOrUnimplemented(url) {
  try {
    return await j("GET", url);
  } catch (e) {
    if (isNotFound(e)) return { _unimplemented: true };
    throw e;
  }
}

export const api = {
  get: (url) => j("GET", url),
  post: (url, body) => j("POST", url, body ?? {}),
  delete: (url) => j("DELETE", url),

  // Convenience wrappers (stable SPA surface — implementations may swap
  // Phase 0 compat endpoints for Phase 1 JSON endpoints without page churn).

  async getState() {
    // Phase 1 replaces this with /api/state. For now, synthesize a view over
    // /api/status so the SPA can render something real during Phase 0.
    try {
      const s = await j("GET", "/api/state");
      return s;
    } catch (_) {
      const legacy = await j("GET", "/api/status");
      const src = typeof legacy.source === "number" ? legacy.source : 0;
      return {
        mode: LEGACY_SOURCE_MODE[src] || "snapclient",
        source: src,
        volume: { l: legacy.volume ?? 80, r: legacy.volume ?? 80, muted: false },
        channels: { stereo_mono: "stereo", l_on: true, r_on: true },
        snapcast: { host: legacy.snap_host || "", port: legacy.snap_port || 1704 },
        device_name: "Pareto Amp",
        firmware: "dev",
        voice_feedback: true,
        audio_stats_log: false,
        uart_logs: false,
        knob_logs: false,
        _legacy: true,
      };
    }
  },

  async getSystem() {
    return await getOrUnimplemented("/api/system");
  },

  async getSystemMetrics() {
    return await getOrUnimplemented("/api/system/metrics");
  },

  async getSystemIdentity() {
    return await getOrUnimplemented("/api/system/identity");
  },

  async getSystemSummary() {
    return await getOrUnimplemented("/api/system/summary");
  },

  async getSystemTasks() {
    return await getOrUnimplemented("/api/system/tasks");
  },

  async getTestTone() {
    return await j("GET", "/api/test-tone");
  },

  async setTestTone(patch) {
    return await j("POST", "/api/test-tone", patch);
  },

  async setVolume(percentL, percentR, muted) {
    try {
      return await j("POST", "/api/volume", { l: percentL, r: percentR, muted: !!muted });
    } catch (e) {
      if (!isNotFound(e)) throw e;
      // Phase 0 fallback: single scalar `v=`.
      const v = Math.round((percentL + percentR) / 2);
      return await j("GET", `/api/volume?v=${v}`);
    }
  },

  async setProtocolVolume(protocol, volume, muted) {
    return await j("POST", "/api/volume/protocol", {
      protocol,
      volume: Math.round(volume),
      muted: !!muted,
    });
  },

  async setVolumeSettings(patch) {
    return await j("POST", "/api/volume/settings", patch);
  },

  async setMode(mode) {
    try {
      return await j("POST", "/api/mode", { mode });
    } catch (e) {
      if (!isNotFound(e)) throw e;
      const map = { bluetooth: 0, snapclient: 1, dlna: 2, test_tone: 3, usb: 4, airplay: 5, spotify: 6 };
      const s = map[mode] ?? 0;
      return await j("POST", `/api/source?s=${s}`);
    }
  },

  async setSnapcast(host, port) {
    return await j("POST", "/api/snapcast", { host, port });
  },

  async setChannels(patch) {
    return await j("POST", "/api/channels", patch);
  },

  async setLed(patch) {
    return await j("POST", "/api/led", patch);
  },

  async setDlna(patch) {
    return await j("POST", "/api/dlna", patch);
  },

  async setAutoSwitch(enabled) {
    return await j("POST", "/api/autoswitch", { enabled: !!enabled });
  },

  async setUsbAutoSwitch(enabled) {
    return await j("POST", "/api/autoswitch", { usb_auto_switch: !!enabled });
  },

  async setMixer(mixer) {
    return await j("POST", "/api/autoswitch", { mixer });
  },

  async setVoiceFeedback(enabled) {
    return await j("POST", "/api/voice-feedback", { enabled: !!enabled });
  },

  async setAudioStatsLog(enabled) {
    return await j("POST", "/api/audio-stats-log", { enabled: !!enabled });
  },

  async setUartLogs(enabled) {
    return await j("POST", "/api/uart-logs", { enabled: !!enabled });
  },

  async setKnobLogs(enabled) {
    return await j("POST", "/api/knob-logs", { enabled: !!enabled });
  },

  async setDeviceName(name) {
    return await j("POST", "/api/device-name", { name });
  },

  async getIdentity() {
    return await getOrUnimplemented("/api/identity");
  },

  async setIdentity(patch) {
    return await j("POST", "/api/identity", patch);
  },

  async getBluetooth() {
    return await j("GET", "/api/bluetooth");
  },

  async setBluetooth(patch) {
    return await j("POST", "/api/bluetooth", patch);
  },

  // Single-layer PEQ. The server accepts { enabled, band_count, bands }
  // and clamps `band_count` to the per-board runtime cap
  // (`state.eq.max_bands`).
  async setEqCurve(patch) {
    return await j("POST", "/api/eq", patch);
  },
  // Alias kept temporarily so any external caller / bookmarklet that already
  // used the pre-refactor name still works. New code should call setEqCurve.
  async setEqLayer(patch) { return this.setEqCurve(patch); },

  async setHeadroom(patch) {
    return await j("POST", "/api/eq/headroom", patch);
  },

  async getPresets() { return await j("GET", "/api/eq/presets"); },
  async savePreset(idx, name) { return await j("POST", `/api/eq/presets/${idx}/save`, { name }); },
  async loadPreset(idx)       { return await j("POST", `/api/eq/presets/${idx}/load`); },
  async renamePreset(idx, name) { return await j("POST", `/api/eq/presets/${idx}/rename`, { name }); },
  async deletePreset(idx)     { return await j("DELETE", `/api/eq/presets/${idx}`); },

  async reset(scope) { return await j("POST", "/api/reset", { scope }); },

  async setWifi(ssid, pass) {
    const body = `ssid=${encodeURIComponent(ssid)}&pass=${encodeURIComponent(pass)}`;
    const res = await fetch("/api/wifi", {
      method: "POST",
      headers: { "Content-Type": "application/x-www-form-urlencoded" },
      body,
    });
    const data = await res.json().catch(() => ({}));
    if (!res.ok || data.ok === false) {
      const reason = data.reason || res.statusText;
      const detail = data.detail ? ` — ${data.detail}` : "";
      throw new Error(`${reason}${detail}`);
    }
    return data;
  },

  async validateWifi(ssid, pass, keepPassword) {
    const body = { ssid, pass };
    // Firmware refills the saved PSK on a blank password only when this
    // flag is set (or during AP-only captive onboarding). Omit it when
    // the caller typed a new password.
    if (keepPassword) body.keep_password = true;
    return await j("POST", "/api/wifi/validate", body);
  },

  async commitWifi(opts) {
    return await j("POST", "/api/wifi/commit", opts || {});
  },

  // Wi-Fi onboarding helpers used by the /wifi page and (in AP-only mode)
  // by the inline captive setup form. /scan is a synchronous active scan
  // on the firmware side and can take ~3 s.
  async getWifiScan() {
    return await j("GET", "/api/wifi/scan");
  },

  async getWifiState() {
    return await j("GET", "/api/wifi/state");
  },

  // Wi-Fi power-save selector (Phase 5). Persisted in NVS, applied on
  // next boot — the firmware deliberately does NOT hot-apply because
  // flipping `esp_wifi_set_ps` mid-stream interacts poorly with active
  // BT coex. Callers should surface "applies after reboot" in the UI.
  async setWifiPowerSave(mode) {
    return await j("POST", "/api/wifi/power-save", { mode });
  },

  async setWifiAutoReconnect(enabled) {
    return await j("POST", "/api/wifi/auto-reconnect", { enabled: !!enabled });
  },

  // Subscribe to push-based device state updates. The SSE source is shared
  // across every subscriber so opening five pages still uses one socket
  // (also cheaper for the firmware: it tops out at three concurrent SSE
  // sockets total — see kMaxSubscribers in idf_state_stream.cpp).
  //
  // Returns an `unsubscribe()` function. Closing the last subscription
  // does not FIN the EventSource immediately: App unmounts the old page
  // (`setPage(null)`) before the next module loads, so every nav click
  // has a gap with zero subscribers. A ~2 s grace keeps the socket so
  // firmware does not prune/accept on each click (that starved a2dp_pump
  // and produced BT_APPL Pkt dropped). A long-idled tab with no
  // subscribers still closes after the timer.
  //
  // The callback fires:
  //   - immediately if a snapshot is already cached (late joiner)
  //   - on every fresh `event: snapshot` from the server
  //   - on `event: diff` (top-level keys merged into the last snapshot)
  //   - never on heartbeats (`event: ping` is silently consumed)
  //
  // If the stream fails, or stays open without a snapshot, the helper
  // falls back to `GET /api/state` so the SPA can still render.
  subscribeState(cb) {
    return _stateBus.subscribe(cb);
  },
};

// Internal singleton: lazily-opened EventSource + Set of callbacks +
// last-snapshot cache. Hidden from the api.* surface deliberately —
// callers should reach for it via `subscribeState`.
const _stateBus = (() => {
  let es = null;
  let lastSnapshot = null;
  let lastError = null;
  const subs = new Set();
  let fallbackInFlight = false;
  let fallbackAttempts = 0;
  let fallbackRetryTimer = null;
  const FALLBACK_MAX_ATTEMPTS = 4;
  const FALLBACK_RETRY_MS = 800;
  // App sets Page to null before the next lazy page module loads, so
  // subscribe-count hits 0 on every nav click. Delay close so the next
  // page reuses the same EventSource instead of FINing the firmware SSE.
  let closeTimer = null;
  const CLOSE_GRACE_MS = 2000;
  // If the SSE socket stays open but never delivers a snapshot (for
  // example a skipped oversized frame), fall back to GET /api/state.
  let snapshotTimer = null;
  const SNAPSHOT_WAIT_MS = 2000;

  function normalizeState(data) {
    if (!data || !data.volume) return data;
    const v = data.volume;
    if (typeof v.l === "number" && typeof v.r === "number") return data;
    if (typeof v.volume === "number") {
      return { ...data, volume: { l: v.volume, r: v.volume, muted: !!v.muted } };
    }
    return data;
  }

  function emit(data) {
    lastSnapshot = normalizeState(data);
    lastError = null;
    fallbackAttempts = 0;
    cancelSnapshotTimer();
    cancelFallbackRetry();
    for (const cb of subs) {
      try { cb(lastSnapshot); } catch { /* swallow component errors */ }
    }
  }

  function emitError(err) {
    lastError = String((err && err.message) || err || "state unavailable");
    const payload = { _state_error: lastError };
    for (const cb of subs) {
      try { cb(payload); } catch { /* swallow component errors */ }
    }
  }

  function cancelFallbackRetry() {
    if (fallbackRetryTimer != null) {
      clearTimeout(fallbackRetryTimer);
      fallbackRetryTimer = null;
    }
  }

  function cancelSnapshotTimer() {
    if (snapshotTimer != null) {
      clearTimeout(snapshotTimer);
      snapshotTimer = null;
    }
  }

  function armSnapshotTimer() {
    cancelSnapshotTimer();
    snapshotTimer = setTimeout(() => {
      snapshotTimer = null;
      if (!lastSnapshot) tryFallback();
    }, SNAPSHOT_WAIT_MS);
  }

  function open() {
    if (es) return;
    fallbackAttempts = 0;
    try {
      es = new EventSource("/api/state/stream");
    } catch (e) {
      tryFallback();
      return;
    }
    armSnapshotTimer();
    es.addEventListener("snapshot", (ev) => {
      try { emit(JSON.parse(ev.data)); } catch { /* malformed; wait for next */ }
    });
    es.addEventListener("diff", (ev) => {
      try {
        const patch = JSON.parse(ev.data);
        emit({ ...(lastSnapshot || {}), ...patch });
      } catch { /* malformed; wait for next */ }
    });
    es.addEventListener("ping", () => { /* heartbeat */ });
    es.addEventListener("error", () => {
      // The browser auto-reconnects EventSource on transient network blips;
      // we only fall back to REST if we've never seen a snapshot at all.
      if (!lastSnapshot) tryFallback();
    });
  }

  function cancelCloseTimer() {
    if (closeTimer != null) {
      clearTimeout(closeTimer);
      closeTimer = null;
    }
  }

  function close() {
    cancelCloseTimer();
    cancelSnapshotTimer();
    cancelFallbackRetry();
    fallbackInFlight = false;
    if (es) {
      es.close();
      es = null;
    }
  }

  function scheduleClose() {
    cancelCloseTimer();
    closeTimer = setTimeout(() => {
      closeTimer = null;
      if (subs.size === 0) close();
    }, CLOSE_GRACE_MS);
  }

  function tryFallback() {
    if (lastSnapshot || fallbackInFlight) return;
    fallbackInFlight = true;
    api.getState().then(
      (s) => {
        fallbackInFlight = false;
        emit(s);
      },
      (err) => {
        fallbackInFlight = false;
        if (lastSnapshot) return;
        fallbackAttempts += 1;
        if (fallbackAttempts < FALLBACK_MAX_ATTEMPTS) {
          cancelFallbackRetry();
          fallbackRetryTimer = setTimeout(() => {
            fallbackRetryTimer = null;
            tryFallback();
          }, FALLBACK_RETRY_MS);
          return;
        }
        emitError(err);
      },
    );
  }

  return {
    subscribe(cb) {
      cancelCloseTimer();
      subs.add(cb);
      open();
      // Replay the latest snapshot synchronously so a page mounting
      // after the first frame doesn't have to wait for the next change.
      if (lastSnapshot) {
        try { cb(lastSnapshot); } catch {}
      } else if (lastError) {
        try { cb({ _state_error: lastError }); } catch {}
      }
      return () => {
        subs.delete(cb);
        if (subs.size === 0) scheduleClose();
      };
    },
  };
})();
