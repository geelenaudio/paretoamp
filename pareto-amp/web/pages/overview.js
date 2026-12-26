// Overview page: a live status dashboard.
//
// Data model:
//   - /api/state/stream : push-based configuration snapshot (device name,
//                   mode, volume, Snapcast host, …). The SPA subscribes once;
//                   the firmware emits a fresh snapshot whenever ConfigManager's
//                   stateVersion advances (debounced ~250 ms). No polling.
//   - /api/system/summary : compact runtime metrics (uptime, heap, PSRAM,
//                   WiFi RSSI, CPU). Polled every POLL_MS while the page is
//                   visible. Automatic throttling-to-zero on tab hide keeps
//                   the device's HTTP load minimal. Full `/api/system/metrics`
//                   (includes audio meters) is reserved for the test page.
//
// The metrics poll uses `setTimeout` in a chain (not `setInterval`) so a
// stalled fetch can't pile up requests; if the previous request is still in
// flight we skip the tick.

import { html, useEffect, useState, useRef } from "/vendor/htm-preact.mjs";
import { MixerRow } from "/components/mixer.js";
import { t, useLang, airplayVer, airplayLabel } from "/i18n.js";

// 3 s is "live enough" for heap / RSSI / CPU while still costing the device
// ~20 % of what the original 1 Hz poll did. The page only mounts when the
// user is on /, so nothing pulls /api/system while they're on other routes.
const POLL_MS = 3000;

// Map a 0..100 value to one of the bar colour ramps so bars turn amber
// before red. Accepts an optional `invert` flag for metrics where low is
// bad (e.g. free heap, RSSI strength) — callers pre-normalise into 0..100.
function levelFor(pct, invert = false) {
  const v = invert ? 100 - pct : pct;
  if (v >= 85) return "err";
  if (v >= 50) return "warn";
  return "ok";
}

function fmtUptime(s) {
  if (s == null) return "—";
  s = Math.floor(s);
  const d = Math.floor(s / 86400);
  const h = Math.floor((s % 86400) / 3600);
  const m = Math.floor((s % 3600) / 60);
  const ss = s % 60;
  if (d) return `${d}d ${h}h ${m}m`;
  if (h) return `${h}h ${m}m ${ss}s`;
  if (m) return `${m}m ${ss}s`;
  return `${ss}s`;
}

function fmtBytes(n) {
  if (n == null) return "—";
  if (n < 1024) return `${n} B`;
  if (n < 1024 * 1024) return `${(n / 1024).toFixed(0)} KiB`;
  return `${(n / 1024 / 1024).toFixed(1)} MiB`;
}

// RSSI -> percentage. Standard mapping: -30 dBm is "full strength", -90 is
// "barely connected". Clamp outside the window.
function rssiToPct(rssi) {
  if (rssi == null) return 0;
  const pct = ((rssi + 90) / 60) * 100;
  return Math.max(0, Math.min(100, Math.round(pct)));
}

function spotifyAccountWarnVisible(state, mode) {
  if (!state || state.supports_spotify === false) return false;
  if (mode === "spotify" || state.active_owner === "spotify") return true;
  const mixOn = !state.mixer || state.mixer.spotify !== false;
  if (!mixOn) return false;
  if ((mode === "snapclient" || state.source === 1) && state.auto_switch !== false) return true;
  if ((mode === "usb" || state.source === 4) && state.usb_auto_switch) return true;
  return false;
}

function modeLabel(mode, state) {
  if (mode === "bluetooth") return t("ov.mode.bt");
  if (mode === "snapclient") return t("ov.mode.snap");
  if (mode === "dlna") return t("ov.mode.dlna");
  if (mode === "test_tone") return t("ov.mode.test");
  if (mode === "usb") return t("ov.mode.usb");
  if (mode === "airplay") return airplayLabel(state);
  if (mode === "spotify") return t("ov.mode.spotify");
  return mode || "—";
}

function ledPhaseLabel(phase) {
  if (phase === "boot") return t("ov.led.phase.boot");
  if (phase === "wifi") return t("ov.led.phase.wifi");
  if (phase === "pairing") return t("ov.led.phase.pairing");
  if (phase === "user") return t("ov.led.phase.user");
  return phase || "—";
}

const LED_COLOR_MODES = [
  { value: "off", labelKey: "ov.led.mode.off" },
  { value: "solid", labelKey: "ov.led.mode.solid" },
  { value: "protocol", labelKey: "ov.led.mode.protocol" },
  { value: "rainbow", labelKey: "ov.led.mode.rainbow" },
];

const LED_PATTERNS = [
  { value: "static", labelKey: "ov.led.pat.static" },
  { value: "breathing", labelKey: "ov.led.pat.breathing" },
];

const LED_PROTO_DEFS = [
  { key: "spotify",    label: "Spotify",         def: "#2B9800" },
  { key: "airplay",    label: "AirPlay",         def: "#004BBE" },
  { key: "dlna",       label: "DLNA / UPnP",     def: "#6300C6" },
  { key: "snapclient", label: "Snapclient",      def: "#C55000" },
  { key: "usb",        label: "USB Audio (DAC)", def: "#C09800" },
  { key: "muted",      labelKey: "ov.led.proto.muted", def: "#C40000" },
];

const LED_PREDEFINED = [
  { label: "Spotify",    hex: "#2B9800" },
  { label: "AirPlay",    hex: "#004BBE" },
  { label: "DLNA",       hex: "#6300C6" },
  { label: "Snapclient", hex: "#C55000" },
  { label: "USB DAC",    hex: "#C09800" },
  { labelKey: "ov.led.proto.muted",  hex: "#C40000" },
  { labelKey: "ov.led.swatch.white", hex: "#FFFFFF" },
];

function ledStateLabel(key) {
  const found = LED_PROTO_DEFS.find((d) => d.key === key);
  return found ? (found.labelKey ? t(found.labelKey) : found.label) : (key || "—");
}

export default function Overview({ api, navigate, toast }) {
  useLang();
  const [state, setState] = useState(null);
  const [sys, setSys] = useState(null);
  const [err, setErr] = useState(null);
  const [metricsErr, setMetricsErr] = useState(null);
  const inflight = useRef(false);
  const [ledColorMode, setLedColorMode] = useState("off");
  const [ledPattern, setLedPattern] = useState("static");
  const [ledColor, setLedColor] = useState("#ffffff");
  const [ledBri, setLedBri] = useState(30);
  const [ledProtoColors, setLedProtoColors] = useState({});
  const ledDraggingBri = useRef(false);
  const ledEchoUntil = useRef(0);
  const [nameDraft, setNameDraft] = useState("");
  const [nameBusy, setNameBusy] = useState(false);
  const nameSeeded = useRef(false);
  const [pairLeftMs, setPairLeftMs] = useState(0);
  const [pairBusy, setPairBusy] = useState(false);

  // Push-based config subscription. The first frame arrives within one
  // RTT of mount (the broadcaster sends an initial snapshot before
  // detaching the socket); subsequent frames arrive only when a mutation
  // bumps stateVersion.
  useEffect(() => {
    const stop = api.subscribeState((s) => {
      if (s && s._state_error) {
        setErr(s._state_error);
        return;
      }
      setErr(null);
      setState(s);
      if (s.led && !ledDraggingBri.current && Date.now() >= ledEchoUntil.current) {
        if (s.led.color_mode) setLedColorMode(s.led.color_mode);
        if (s.led.pattern) setLedPattern(s.led.pattern);
        if (s.led.color) setLedColor(s.led.color);
        if (typeof s.led.brightness === "number") setLedBri(s.led.brightness);
        if (s.led.protocol_colors) setLedProtoColors(s.led.protocol_colors);
      }
      if (!nameSeeded.current && s.device_name) {
        nameSeeded.current = true;
        setNameDraft(s.device_name);
      }
    });
    return stop;
  }, []);

  // 1 Hz metrics poll.
  useEffect(() => {
    let cancelled = false;
    let timer = null;

    async function tick() {
      if (cancelled) return;
      if (document.visibilityState !== "visible") {
        timer = setTimeout(tick, POLL_MS);
        return;
      }
      if (inflight.current) {
        timer = setTimeout(tick, POLL_MS);
        return;
      }
      inflight.current = true;
      try {
        const data = await api.getSystemSummary();
        if (cancelled) return;
        if (data && data._unimplemented) {
          setMetricsErr(t("ov.metricsUnimpl"));
        } else {
          setSys(data);
          setMetricsErr(null);
        }
      } catch (e) {
        if (!cancelled) setMetricsErr(String(e.message || e));
      } finally {
        inflight.current = false;
      }
      timer = setTimeout(tick, POLL_MS);
    }

    tick();
    return () => { cancelled = true; if (timer) clearTimeout(timer); };
  }, []);

  const bt = (state && state.bluetooth) || {};
  useEffect(() => {
    const base = bt.window_ms_left || 0;
    if (!bt.discoverable || base <= 0) {
      setPairLeftMs(0);
      return;
    }
    const start = Date.now();
    setPairLeftMs(base);
    const t = setInterval(() => {
      setPairLeftMs(Math.max(0, base - (Date.now() - start)));
    }, 500);
    return () => clearInterval(t);
  }, [bt.discoverable, bt.window_ms_left, bt.connected]);

  if (err && !state) return html`<div class="card">${t("shell.stateErr", { err })}</div>`;
  if (!state) return html`<div class="stub">${t("ov.loading")}</div>`;

  const SOURCE_FROM_ORD = ["bluetooth", "snapclient", "dlna", "test_tone", "usb", "airplay", "spotify"];
  const mode = state.mode || SOURCE_FROM_ORD[state.source] || "snapclient";
  const effMuted = !!(state.volume?.muted || state.volume?.protocols?.[state.volume?.active_protocol]?.muted);

  // Derived metrics.
  const heapPct = sys && sys.free_heap != null && sys.min_free_heap != null
    ? Math.max(0, Math.min(100, Math.round(
        // Rough "heap pressure": how close current free is to the lowest we've ever seen.
        // If current ≈ min, pressure is 100%. If free is much higher, pressure is small.
        100 - ((sys.free_heap - sys.min_free_heap) / Math.max(1, sys.free_heap) * 100)
      )))
    : null;
  const rssiPct = sys && sys.wifi ? rssiToPct(sys.wifi.rssi) : 0;
  const c0 = sys && sys.cpu ? sys.cpu.core0_pct : 0;
  const c1 = sys && sys.cpu ? sys.cpu.core1_pct : 0;

  const nameDirty = nameDraft !== (state.device_name || "");

  async function pairNew() {
    setPairBusy(true);
    try {
      await api.setBluetooth({ discoverable: true });
      toast && toast(t("ov.bt.toast"), "ok");
    } catch (e) {
      toast && toast(String(e), "err");
    } finally {
      setPairBusy(false);
    }
  }

  async function saveName() {
    const n = (nameDraft || "").trim();
    if (!n) return;
    setNameBusy(true);
    try {
      await api.setDeviceName(n);
      toast && toast(t("ov.renamed"), "ok");
    } catch (e) {
      toast && toast(String(e), "err");
    } finally {
      setNameBusy(false);
    }
  }

  return html`
    <h1 class="page__title">${t("ov.title")}</h1>
    <p class="page__subtitle">${t("ov.subtitle", { name: state.device_name || t("ov.thisDev") })}</p>
    ${metricsErr ? html`<p class="banner banner--warn" style="margin-bottom:var(--sp-4)">${t("ov.metricsErr", { err: metricsErr })}</p>` : ""}
    ${spotifyAccountWarnVisible(state, mode)
      ? html`<p class="banner banner--warn" style="margin-bottom:var(--sp-4)">${t("spotify.accountWarn")}</p>`
      : ""}

    <div class="grid">
      <div class="card card--metric">
        <div class="card__title">${t("ov.device")}</div>
        <div class="field" style="margin-top:6px">
          <input
            class="input"
            type="text"
            maxlength="31"
            value=${nameDraft}
            placeholder="Pareto Amp"
            aria-label=${t("ov.deviceName")}
            onInput=${(e) => setNameDraft(e.target.value)}
            onKeyDown=${(e) => { if (e.key === "Enter" && nameDirty) saveName(); }}
            disabled=${nameBusy}
          />
        </div>
        <div class="card__sub" style="display:flex;align-items:center;gap:8px;flex-wrap:wrap;margin-top:8px">
          <span>${t("ov.fwUptime", { fw: state.firmware || "dev", up: fmtUptime(sys?.uptime_s) })}</span>
          ${nameDirty ? html`<button type="button" class="btn btn--primary" style="padding:4px 10px"
              disabled=${nameBusy} onClick=${saveName}>${t("ov.saveName")}</button>` : ""}
        </div>
      </div>

      <div class="card card--metric">
        <div class="card__title">${t("ov.mode")}</div>
        <div class="card__value">${modeLabel(mode, state)}</div>
        <div class="card__sub">
          <span class="pill pill--ok">${t("common.active")}</span>
          ${effMuted ? html`<span class="pill pill--warn" style="margin-left:6px">${t("common.muted")}</span>` : ""}
        </div>
      </div>

      <div class="card card--metric">
        <div class="card__title">${t("ov.volume")}</div>
        <div class="card__value">
          ${state.volume?.l ?? "—"}%${
            state.volume && state.volume.l !== state.volume.r
              ? html` / <span style="color:var(--fg-1)">${state.volume.r}%</span>`
              : ""
          }
        </div>
        <div class="card__sub">
          ${state.channels?.stereo_mono === "mono" ? t("ov.monoSum") : t("ov.stereo")} ·
          ${state.channels?.l_on === false ? t("ov.lOff") : ""}
          ${state.channels?.r_on === false ? t("ov.rOff") : ""}
          ${t("ov.mutedFlag", { val: effMuted ? t("ov.yes") : t("ov.no") })}
        </div>
      </div>

      <div class="card card--metric">
        <div class="card__title">${t("ov.wifi")}</div>
        <div class="card__value" style="font-size:18px;font-family:var(--font-mono)">
          ${sys?.wifi?.ssid || (sys?.wifi?.connected === false ? t("ov.wifiDisc") : "—")}
        </div>
        <div class="card__sub">
          ${sys?.wifi?.connected
            ? html`${sys.wifi.rssi} dBm · ${t("ov.ch")} ${sys.wifi.channel ?? "?"} · ${sys.wifi.ip}`
            : t("ov.noLink")}
        </div>
        <div class="bar" data-level=${levelFor(rssiPct, true)} style=${`--fill:${rssiPct}`}></div>
      </div>

      <div class="card card--metric">
        <div class="card__title">${t("ov.cpu")}</div>
        <div class="card__value">${c0 || 0}% <span style="color:var(--fg-2);font-size:14px">${t("ov.core", { n: 0 })}</span></div>
        <div class="bar" data-level=${levelFor(c0)} style=${`--fill:${c0}`}></div>
        <div class="card__sub" style="margin-top:var(--sp-3)">${c1 || 0}% ${t("ov.core", { n: 1 })}</div>
        <div class="bar" data-level=${levelFor(c1)} style=${`--fill:${c1}`}></div>
      </div>

      <div class="card card--metric">
        <div class="card__title">${t("ov.memory")}</div>
        <div class="card__value">${fmtBytes(sys?.free_heap)} <span style="color:var(--fg-2);font-size:14px">${t("ov.freeHeap")}</span></div>
        ${heapPct != null
          ? html`<div class="bar" data-level=${levelFor(heapPct)} style=${`--fill:${heapPct}`}></div>`
          : ""}
        <div class="card__sub" style="margin-top:var(--sp-3)">
          ${t("ov.minFree", { v: fmtBytes(sys?.min_free_heap) })}
          ${sys?.free_psram ? t("ov.psramFree", { v: fmtBytes(sys.free_psram) }) : ""}
        </div>
      </div>
    </div>

    ${state.led?.present ? html`
      <div class="card" style="margin-top:var(--sp-4)">
        <div class="row--between" style="flex-wrap:wrap;gap:var(--sp-2)">
          <div class="card__title" style="margin:0">${t("ov.led.title")}</div>
          <div class="row" style="gap:var(--sp-2)">
            ${ledColorMode !== "off" && state.led.active_color ? html`
              <span class="led-dot" style=${`background:${state.led.active_color}`}></span>
            ` : ""}
            <span class="chip">
              ${ledColorMode === "protocol"
                ? ledStateLabel(state.led.active_state)
                : ledPhaseLabel(state.led.phase)}
              ${state.led.count > 1 ? ` · ${state.led.count}px` : ""}
            </span>
          </div>
        </div>

        <div class="field" style="margin-top:var(--sp-4)">
          <label class="field__label">${t("ov.led.colorMode")}</label>
          <div class="pill-group" role="group" aria-label=${t("ov.led.colorMode")}>
            ${LED_COLOR_MODES.map((m) => html`
              <button key=${m.value}
                      class=${"btn" + (ledColorMode === m.value ? " btn--primary" : "")}
                      onClick=${() => {
                        setLedColorMode(m.value);
                        ledEchoUntil.current = Date.now() + 700;
                        api.setLed({ color_mode: m.value }).catch((e) => toast && toast(String(e), "err"));
                      }}>
                ${t(m.labelKey)}
              </button>
            `)}
          </div>
        </div>

        ${ledColorMode !== "off" ? html`
          <div class="field" style="margin-top:var(--sp-4)">
            <label class="field__label">${t("ov.led.pattern")}</label>
            <div class="pill-group" role="group" aria-label=${t("ov.led.pattern")}>
              ${LED_PATTERNS.map((p) => html`
                <button key=${p.value}
                        class=${"btn" + (ledPattern === p.value ? " btn--primary" : "")}
                        onClick=${() => {
                          setLedPattern(p.value);
                          ledEchoUntil.current = Date.now() + 700;
                          api.setLed({ pattern: p.value }).catch((e) => toast && toast(String(e), "err"));
                        }}>
                  ${t(p.labelKey)}
                </button>
              `)}
            </div>
          </div>
        ` : ""}

        ${ledColorMode === "solid" ? html`
          <div class="field" style="margin-top:var(--sp-4)">
            <label class="field__label">${t("ov.led.predef")}</label>
            <div class="led-swatches">
              ${LED_PREDEFINED.map((item) => {
                const active = ledColor.toLowerCase() === item.hex.toLowerCase();
                return html`
                  <button key=${item.hex} type="button"
                          class=${"led-swatch" + (active ? " led-swatch--active" : "")}
                          onClick=${() => {
                            const hex = item.hex.toLowerCase();
                            setLedColor(hex);
                            ledEchoUntil.current = Date.now() + 700;
                            api.setLed({ color_mode: "solid", color: hex }).catch((e) => toast && toast(String(e), "err"));
                          }}>
                    <span class="led-dot" style=${`background:${item.hex}`}></span>
                    <span>${item.labelKey ? t(item.labelKey) : item.label}</span>
                  </button>
                `;
              })}
            </div>
          </div>
          <div class="field" style="margin-top:var(--sp-3)">
            <label class="field__label" for="led-color">${t("ov.led.custom")}</label>
            <div class="row" style="gap:var(--sp-3)">
              <input id="led-color" type="color" value=${ledColor}
                     onInput=${(e) => setLedColor(e.target.value)}
                     onChange=${(e) => {
                       const c = e.target.value;
                       setLedColor(c);
                       ledEchoUntil.current = Date.now() + 700;
                       api.setLed({ color_mode: "solid", color: c }).catch((e2) => toast && toast(String(e2), "err"));
                     }} />
              <span class="chip">${ledColor.toUpperCase()}</span>
            </div>
          </div>
        ` : ""}

        ${ledColorMode === "protocol" ? html`
          <div class="field" style="margin-top:var(--sp-4)">
            <div class="row--between" style="margin-bottom:var(--sp-2)">
              <label class="field__label" style="margin:0">${t("ov.led.protoMap")}</label>
              <button type="button" class="btn" style="padding:3px 10px;font-size:12px"
                      onClick=${() => {
                        const next = {};
                        for (const d of LED_PROTO_DEFS) next[d.key] = d.def.toLowerCase();
                        setLedProtoColors(next);
                        ledEchoUntil.current = Date.now() + 700;
                        api.setLed({ reset_protocol_colors: true }).catch((e) => toast && toast(String(e), "err"));
                      }}>
                ${t("ov.led.reset")}
              </button>
            </div>
            <div class="led-map">
              ${LED_PROTO_DEFS.map((d) => {
                const label = d.labelKey ? t(d.labelKey) : d.label;
                const hex = (ledProtoColors[d.key] || d.def).toLowerCase();
                const isAct = state.led.active_state === d.key;
                return html`
                  <div key=${d.key} class=${"led-map__row" + (isAct ? " led-map__row--active" : "")}>
                    <div class="row" style="gap:var(--sp-2);min-width:0">
                      <span style="font-size:13px;font-weight:500">${label}</span>
                      ${isAct ? html`<span class="chip chip--accent" style="min-width:auto">${t("common.Active")}</span>` : ""}
                    </div>
                    <div class="row" style="gap:var(--sp-2)">
                      <input type="color" class="led-map__picker" value=${hex} aria-label=${t("ov.led.colourAria", { label })}
                             onInput=${(e) => setLedProtoColors((prev) => ({ ...prev, [d.key]: e.target.value }))}
                             onChange=${(e) => {
                               const c = e.target.value;
                               setLedProtoColors((prev) => ({ ...prev, [d.key]: c }));
                               ledEchoUntil.current = Date.now() + 700;
                               api.setLed({ protocol_colors: { [d.key]: c } }).catch((err2) => toast && toast(String(err2), "err"));
                             }} />
                      <span class="chip" style="min-width:68px">${hex.toUpperCase()}</span>
                    </div>
                  </div>
                `;
              })}
            </div>
          </div>
        ` : ""}

        ${ledColorMode === "rainbow" ? html`
          <p class="card__sub" style="margin-top:var(--sp-3)">
            ${t("ov.led.rainbowHint", { breath: ledPattern === "breathing" ? t("ov.led.rainbowBreath") : "" })}
          </p>
        ` : ""}

        ${ledColorMode !== "off" ? html`
          <div class="field" style="margin-top:var(--sp-4)">
            <label class="field__label" for="led-bri">${t("ov.led.brightness")}</label>
            <div class="row" style="gap:var(--sp-3)">
              <input id="led-bri" class="slider" type="range" min="0" max="100"
                     value=${ledBri}
                     style=${`--fill:${ledBri}`}
                     onInput=${(e) => {
                       ledDraggingBri.current = true;
                       setLedBri(parseInt(e.target.value, 10));
                     }}
                     onChange=${(e) => {
                       ledDraggingBri.current = false;
                       const v = parseInt(e.target.value, 10);
                       setLedBri(v);
                       ledEchoUntil.current = Date.now() + 700;
                       api.setLed({ brightness: v }).catch((err2) => toast && toast(String(err2), "err"));
                     }} />
              <span class="chip">${ledBri}%</span>
            </div>
          </div>
        ` : ""}
      </div>` : ""}

    ${state.supports_bt !== false && mode === "bluetooth"
      ? html`
        <div class="card" style="margin-top:var(--sp-4)">
            <div class="card__title">${t("ov.mode.bt")}</div>
          <div class="card__value" style="font-size:18px">
            ${bt.connected
              ? t("common.connected")
              : bt.discoverable
                ? t("ov.bt.pairing", { s: Math.ceil(pairLeftMs / 1000) })
                : t("ov.bt.hidden")}
          </div>
          <p class="card__sub" style="margin:8px 0 12px">
            ${t("ov.bt.blurb")}
          </p>
          <button
            type="button"
            class="btn btn--primary"
            disabled=${pairBusy || !!bt.connected}
            onClick=${pairNew}>
            ${pairBusy ? "…" : t("ov.bt.pairBtn")}
          </button>
        </div>`
      : ""}

    ${state.mode === "usb" || state.source === 4
      ? html`
        <div class="card" style="margin-top:var(--sp-4)">
          <div style="display:flex; align-items:center; justify-content:space-between; gap: var(--sp-3);">
            <div class="card__title">${t("ov.usb.title")}</div>
            ${state.usb_auto_switch && state.active_owner
              ? html`<span class=${"pill " + (state.active_owner === "usb" ? "" : state.active_owner === "grace" ? "pill--warn" : "pill--ok")}>
                  ${state.active_owner === "usb"
                    ? t("ov.usb.card")
                    : state.active_owner === "snapclient"
                      ? t("ov.arb.snapActive")
                      : state.active_owner === "airplay"
                        ? t("ov.arb.airplayActive", { ver: airplayVer(state) })
                        : state.active_owner === "dlna"
                          ? t("ov.arb.dlnaActive")
                          : state.active_owner === "spotify"
                            ? t("ov.arb.spotifyActive")
                            : t("ov.arb.muteWait", { time: ((ms) => ms < 60000 ? `${(ms / 1000).toFixed(ms % 1000 ? 1 : 0)} s` : `${Math.floor(ms / 60000)}m${Math.round(ms / 1000) % 60 ? ` ${Math.round(ms / 1000) % 60}s` : ""}`)(state.arb_grace_ms ?? 4000) })}
                </span>`
              : ""}
          </div>
          <dl class="kv" style="margin-top:var(--sp-3)">
            <dt>${t("ov.usb.host")}</dt><dd>${state.usb?.connected ? t("common.connected") : t("ov.usb.waiting")}</dd>
            <dt>${t("ov.usb.playback")}</dt><dd>${state.usb?.streaming ? t("ov.usb.streaming") : t("ov.usb.idle")}</dd>
            <dt>${t("ov.usb.rate")}</dt><dd>${state.usb?.rate_hz ? `${(state.usb.rate_hz / 1000).toFixed(0)} kHz` : "48 kHz"} ${t("ov.stereo")}</dd>
          </dl>
          <label style="display:flex; align-items:center; gap: var(--sp-3); margin-top: var(--sp-4); padding-top: var(--sp-3); border-top: 1px solid var(--line);">
            <span class="switch">
              <input
                type="checkbox"
                checked=${!!state.usb_auto_switch}
                onChange=${async (e) => {
                  const next = e.target.checked;
                  try {
                    const r = await api.setUsbAutoSwitch(next);
                    if (r.reboot) {
                      toast && toast(t("ov.usb.rebootToast"), "warn", 6000);
                    } else {
                      toast && toast(t(next ? "ov.usb.onToast" : "ov.usb.offToast"), "ok");
                    }
                  } catch (err) {
                    toast && toast(String(err), "err");
                  }
                }}
              />
              <span class="switch__slider"></span>
            </span>
            <span>${t("ov.usb.toggle")}</span>
          </label>
          ${state.usb_auto_switch
            ? html`<${MixerRow} state=${state} includeSnap=${true} api=${api} toast=${toast} />`
            : ""}
        </div>`
      : ""}

    ${state.mode === "snapclient" || state.source === 1
      ? html`
        <div class="card" style="margin-top:var(--sp-4)">
          <div style="display:flex; align-items:center; justify-content:space-between; gap: var(--sp-3);">
            <div class="card__title">${t("ov.mode.snap")}</div>
            ${(state.supports_airplay || state.supports_spotify) && state.active_owner
              ? html`<span class=${"pill " + (state.active_owner === "airplay" || state.active_owner === "dlna" || state.active_owner === "spotify" ? "pill--ok" : state.active_owner === "grace" ? "pill--warn" : "")}>
                  ${state.active_owner === "snapclient"
                    ? t("ov.arb.snapActive")
                    : state.active_owner === "airplay"
                      ? t("ov.arb.airplayActive", { ver: airplayVer(state) })
                      : state.active_owner === "dlna"
                        ? t("ov.arb.dlnaActive")
                        : state.active_owner === "spotify"
                          ? t("ov.arb.spotifyActive")
                          : t("ov.arb.muteWait", { time: ((ms) => ms < 60000 ? `${(ms / 1000).toFixed(ms % 1000 ? 1 : 0)} s` : `${Math.floor(ms / 60000)}m${Math.round(ms / 1000) % 60 ? ` ${Math.round(ms / 1000) % 60}s` : ""}`)(state.arb_grace_ms ?? 4000) })}
                </span>`
              : ""}
          </div>
          <dl class="kv" style="margin-top:var(--sp-3)">
            <dt>${t("ov.snap.host")}</dt><dd>${state.snapcast?.host || t("ov.snap.notSet")}</dd>
            <dt>${t("ov.snap.port")}</dt><dd>${state.snapcast?.port ?? 1704}</dd>
          </dl>
          ${(state.supports_airplay || state.supports_spotify)
            ? html`
              <label style="display:flex; align-items:center; gap: var(--sp-3); margin-top: var(--sp-4); padding-top: var(--sp-3); border-top: 1px solid var(--line);">
                <span class="switch">
                  <input
                    type="checkbox"
                    checked=${state.auto_switch !== false}
                    onChange=${async (e) => {
                      const next = e.target.checked;
                      try {
                        await api.setAutoSwitch(next);
                        toast && toast(t(next ? "ov.snap.asOn" : "ov.snap.asOff"), "ok");
                      } catch (err) {
                        toast && toast(String(err), "err");
                      }
                    }}
                  />
                  <span class="switch__slider"></span>
                </span>
                <span>${t("ov.snap.autoSwitch", { ver: airplayVer(state) })}</span>
              </label>
              ${state.auto_switch !== false
                ? html`<${MixerRow} state=${state} includeSnap=${false} api=${api} toast=${toast} />`
                : ""}`
            : ""}
        </div>`
      : ""}
  `;
}
