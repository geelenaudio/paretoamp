// Audio page: master volume, per-channel balance, master/encoder behavior
// (Software vs Hardware Master), live per-protocol soft volumes & initial
// volumes, and channel routing.

import { html, useEffect, useState, useRef } from "/vendor/htm-preact.mjs";
import { t, useLang, airplayVer, airplayLabel } from "/i18n.js";

function clamp(v, lo, hi) { return Math.max(lo, Math.min(hi, v)); }

function gangedToLR(master, balance) {
  const b = clamp(balance, -100, 100) / 100;
  const l = master * clamp(1 - Math.max(0, b), 0, 1);
  const r = master * clamp(1 - Math.max(0, -b), 0, 1);
  return [Math.round(l), Math.round(r)];
}

function lrToGanged(l, r) {
  const master = Math.max(l, r);
  if (master === 0) return [0, 0];
  const balance = Math.round(((l - r) / master) * -100);
  return [master, clamp(balance, -100, 100)];
}

function readVolume(s) {
  const v = s && s.volume;
  if (!v) return null;
  if (typeof v.l === "number" && typeof v.r === "number") {
    return {
      l: v.l,
      r: v.r,
      live: typeof v.live === "number" ? v.live : null,
      muted: !!v.muted,
      mode: v.mode === "hardware" ? "hardware" : "software",
      active_protocol: v.active_protocol || "snapclient",
      protocols: v.protocols || {},
      enc_double_click_ms: typeof v.enc_double_click_ms === "number" ? clamp(v.enc_double_click_ms, 100, 2000) : 400,
      enc_hold_ms: typeof v.enc_hold_ms === "number" ? clamp(v.enc_hold_ms, 150, 3000) : 200,
      enc_tap_actions: {
        double: (v.enc_tap_actions && v.enc_tap_actions.double) || "next",
        triple: (v.enc_tap_actions && v.enc_tap_actions.triple) || "prev",
        quad:   (v.enc_tap_actions && v.enc_tap_actions.quad)   || "pause",
      },
      enc_step_master: typeof v.enc_step_master === "number" ? clamp(v.enc_step_master, 1, 50) : 3,
    };
  }
  if (typeof v.volume === "number") {
    return {
      l: v.volume,
      r: v.volume,
      muted: !!v.muted,
      mode: "software",
      active_protocol: "snapclient",
      protocols: {},
    };
  }
  return null;
}

const PROTO_DEFS = [
  {
    key: "snapclient",
    label: "Snapclient",
    hintKey: "aud.hint.snapclient",
  },
  {
    key: "airplay",
    label: "AirPlay",
    requiresAirplay: true,
    hintKey: "aud.hint.airplay",
  },
  {
    key: "spotify",
    label: "Spotify Connect",
    requiresSpotify: true,
    hintKey: "aud.hint.spotify",
  },
  {
    key: "dlna",
    label: "DLNA",
    hintKey: "aud.hint.dlna",
  },
];

function fmtDurationSec(sec) {
  if (sec < 60) return `${sec}s`;
  const m = Math.floor(sec / 60);
  const s = sec % 60;
  return s === 0 ? `${m}m` : `${m}m ${s}s`;
}

function fmtGraceMs(ms) {
  if (ms < 60000) {
    const s = ms / 1000;
    return `${(ms % 1000) ? s.toFixed(1) : s.toFixed(0)}s`;
  }
  const totalSec = Math.round(ms / 1000);
  const m = Math.floor(totalSec / 60);
  const s = totalSec % 60;
  return s === 0 ? `${m}m` : `${m}m ${s}s`;
}

// 1..20s (0.5s), 21s..2m (1s), 2m10s..5m (10s), 5m30s..10m (30s), 11m..20m (1m).
const MUTE_WAIT_STEPS = [
  ...Array.from({ length: 39 }, (_, i) => 1000 + i * 500),
  ...Array.from({ length: 100 }, (_, i) => (21 + i) * 1000),
  ...Array.from({ length: 18 }, (_, i) => (130 + i * 10) * 1000),
  ...Array.from({ length: 10 }, (_, i) => (330 + i * 30) * 1000),
  ...Array.from({ length: 10 }, (_, i) => (660 + i * 60) * 1000),
];

function snapMuteIdx(ms) {
  let best = 0;
  for (let i = 1; i < MUTE_WAIT_STEPS.length; i++) {
    if (Math.abs(MUTE_WAIT_STEPS[i] - ms) < Math.abs(MUTE_WAIT_STEPS[best] - ms)) {
      best = i;
    }
  }
  return best;
}

// 1..60 s (step 1 s), then 90..600 s (step 30 s up to 10 min).
const SHORT_IDLE_STEPS = [
  ...Array.from({ length: 60 }, (_, i) => i + 1),
  ...Array.from({ length: 18 }, (_, i) => 90 + i * 30),
];

function snapShortIdleIdx(sec) {
  let best = 0;
  for (let i = 1; i < SHORT_IDLE_STEPS.length; i++) {
    if (Math.abs(SHORT_IDLE_STEPS[i] - sec) < Math.abs(SHORT_IDLE_STEPS[best] - sec)) {
      best = i;
    }
  }
  return best;
}

const IDLE_SPECS = {
  snapclient: {
    field: "snap_idle_s",
    stepped: true,
    min: 1,
    max: 600,
    defaultSec: 1,
    label: "1s – 10m",
    offHintKey: "aud.idleOff.snapclient",
  },
  airplay: {
    field: "airplay_idle_s",
    stepped: false,
    min: 30,
    max: 3600,
    step: 30,
    defaultSec: 120,
    label: "30s – 60m",
    offHintKey: "aud.idleOff.airplay",
  },
  spotify: {
    field: "spotify_idle_s",
    stepped: true,
    min: 1,
    max: 600,
    defaultSec: 1,
    label: "1s – 10m",
    offHintKey: "aud.idleOff.spotify",
  },
};

const KNOB_STEP_PRESETS = [1, 2, 3, 5, 10, 20];
const USB_STEP_PRESETS = [2, 4, 6, 8, 10, 12, 14, 16, 18, 20];

function KnobStepControl({
  label,
  value,
  presets,
  min,
  max,
  sliderStep = 1,
  allowCustom = true,
  onChangeValue,
}) {
  const [localV, setLocalV] = useState(value);
  const [draft, setDraft] = useState(null);
  const [customOpen, setCustomOpen] = useState(false);
  const dragging = useRef(false);
  const echoUntil = useRef(0);
  const commitT = useRef(null);
  const customInputRef = useRef(null);

  useEffect(() => {
    if (!dragging.current && Date.now() >= echoUntil.current) {
      setLocalV(value);
    }
  }, [value]);

  function commit(next) {
    echoUntil.current = Date.now() + 450;
    clearTimeout(commitT.current);
    commitT.current = setTimeout(() => onChangeValue(next), 40);
  }

  const isPreset = presets.includes(localV);
  const showCustom = allowCustom && (!isPreset || customOpen);
  const sliderMax = allowCustom ? Math.max(20, localV) : max;
  const fillPct = Math.round(((localV - min) / Math.max(1, sliderMax - min)) * 100);

  return html`
    <div style="margin-top: var(--sp-2);">
      <div class="row--between" style="gap: var(--sp-2); flex-wrap: wrap; margin-bottom: var(--sp-1);">
        <span style="font-size: var(--text-xs); color: var(--fg-1);">${label}</span>
        <div class="pill-group" style="flex-wrap: wrap;">
          ${presets.map((p) => html`
            <button
              key=${p}
              type="button"
              class=${"btn" + (localV === p && !customOpen ? " btn--primary" : "")}
              style="padding: 3px 8px; font-size: var(--text-xs);"
              onClick=${() => {
                setCustomOpen(false);
                setDraft(null);
                setLocalV(p);
                commit(p);
              }}>${p}%</button>
          `)}
          ${allowCustom ? html`
            <button
              type="button"
              class=${"btn" + (showCustom ? " btn--primary" : "")}
              style="padding: 3px 8px; font-size: var(--text-xs);"
              onClick=${() => {
                setCustomOpen(true);
                setDraft(String(localV));
                setTimeout(() => customInputRef.current?.focus(), 0);
              }}>${t("aud.step.custom")}</button>
          ` : ""}
        </div>
      </div>
      <div class="row" style="gap: var(--sp-2); flex-wrap: wrap;">
        <input
          class="slider"
          type="range"
          min=${min}
          max=${sliderMax}
          step=${sliderStep}
          value=${localV}
          style=${`flex: 1; min-width: 160px; --fill:${fillPct}`}
          onInput=${(e) => {
            dragging.current = true;
            const n = parseInt(e.target.value, 10);
            setCustomOpen(false);
            setDraft(null);
            setLocalV(n);
          }}
          onChange=${(e) => {
            dragging.current = false;
            const n = clamp(parseInt(e.target.value, 10) || min, min, max);
            setLocalV(n);
            commit(n);
          }} />
        <span class="chip">${localV}%</span>
        ${showCustom ? html`
          <label class="row" style="gap: 4px; font-size: var(--text-xs); color: var(--fg-1);">
            <input
              ref=${customInputRef}
              type="number"
              min=${min}
              max=${max}
              step="1"
              value=${draft !== null ? draft : String(localV)}
              style="width: 60px; padding: 4px 6px; border-radius: var(--r-sm); border: 1px solid var(--border); background: var(--bg-2); color: var(--fg-0); font-size: var(--text-xs);"
              onFocus=${() => {
                dragging.current = true;
                setDraft(String(localV));
              }}
              onInput=${(e) => setDraft(e.target.value)}
              onBlur=${(e) => {
                dragging.current = false;
                const n = parseInt(e.target.value, 10);
                setDraft(null);
                if (Number.isFinite(n)) {
                  const cl = clamp(n, min, max);
                  setLocalV(cl);
                  if (presets.includes(cl)) setCustomOpen(false);
                  commit(cl);
                }
              }}
              onKeyDown=${(e) => {
                if (e.key === "Enter") e.currentTarget.blur();
              }} />
            <span>%</span>
          </label>
        ` : ""}
      </div>
    </div>
  `;
}

function ZeroModeToggle({ value, onChange }) {
  const [localZ, setLocalZ] = useState(!!value);
  const echoUntil = useRef(0);

  useEffect(() => {
    if (Date.now() >= echoUntil.current) {
      setLocalZ(!!value);
    }
  }, [value]);

  function select(next) {
    echoUntil.current = Date.now() + 450;
    setLocalZ(next);
    onChange(next);
  }

  return html`
    <div class="row--between" style="margin-top: var(--sp-2); gap: var(--sp-3); flex-wrap: wrap;">
      <span style="font-size: var(--text-xs); color: var(--fg-1);">${t("aud.protos.zeroMode")}</span>
      <div class="pill-group">
        <button
          type="button"
          class=${"btn" + (!localZ ? " btn--primary" : "")}
          style="padding: 3px 9px; font-size: var(--text-xs);"
          onClick=${() => select(false)}>${t("aud.protos.zeroUnmuted")}</button>
        <button
          type="button"
          class=${"btn" + (localZ ? " btn--primary" : "")}
          style="padding: 3px 9px; font-size: var(--text-xs);"
          onClick=${() => select(true)}>${t("aud.protos.zeroMute")}</button>
      </div>
    </div>
  `;
}

function ProtocolVolumeRow({
  def,
  entry,
  isActive,
  isHardwareMode,
  masterPct,
  api,
  toast,
  state,
}) {
  const idleSpec = IDLE_SPECS[def.key];
  const serverV = typeof entry?.v === "number" ? entry.v : 100;
  const serverMuted = !!entry?.muted;
  const serverInit = typeof entry?.init === "number" ? entry.init : -1;
  const serverStep = typeof entry?.enc_step === "number" ? clamp(entry.enc_step, 1, 50) : 3;
  const serverZeroMute = typeof entry?.zero_is_mute === "boolean"
    ? entry.zero_is_mute
    : def.key === "spotify";
  const serverIdleS = typeof entry?.idle_disconnect_s === "number"
    ? entry.idle_disconnect_s
    : (idleSpec ? idleSpec.defaultSec : 0);

  const [v, setV] = useState(serverV);
  const [pMuted, setPMuted] = useState(serverMuted);
  const [initMode, setInitMode] = useState(serverInit >= 0 ? "fixed" : "inherit");
  const [initV, setInitV] = useState(serverInit >= 0 ? serverInit : 100);
  const [idleOn, setIdleOn] = useState(idleSpec ? serverIdleS >= idleSpec.min : false);
  const [idleS, setIdleS] = useState(
    idleSpec
      ? (serverIdleS >= idleSpec.min ? clamp(serverIdleS, idleSpec.min, idleSpec.max) : idleSpec.defaultSec)
      : 0,
  );

  const draggingV = useRef(false);
  const echoVUntil = useRef(0);
  const commitVT = useRef(null);

  const draggingInit = useRef(false);
  const echoInitUntil = useRef(0);
  const commitInitT = useRef(null);

  const draggingIdle = useRef(false);
  const echoIdleUntil = useRef(0);
  const commitIdleT = useRef(null);

  useEffect(() => {
    if (!draggingV.current && Date.now() >= echoVUntil.current) {
      setV(serverV);
      setPMuted(serverMuted);
    }
  }, [serverV, serverMuted]);

  useEffect(() => {
    if (!draggingInit.current && Date.now() >= echoInitUntil.current) {
      setInitMode(serverInit >= 0 ? "fixed" : "inherit");
      if (serverInit >= 0) setInitV(serverInit);
    }
  }, [serverInit]);

  useEffect(() => {
    if (!idleSpec) return;
    if (!draggingIdle.current && Date.now() >= echoIdleUntil.current) {
      setIdleOn(serverIdleS >= idleSpec.min);
      if (serverIdleS >= idleSpec.min) {
        setIdleS(clamp(serverIdleS, idleSpec.min, idleSpec.max));
      }
    }
  }, [def.key, serverIdleS]);

  function commitLive(nextV, nextMuted) {
    echoVUntil.current = Date.now() + 350;
    clearTimeout(commitVT.current);
    commitVT.current = setTimeout(async () => {
      try {
        const res = await api.setProtocolVolume(def.key, nextV, nextMuted);
        if (res && typeof res.v === "number" && !draggingV.current) {
          setV(res.v);
          setPMuted(!!res.muted);
        }
      } catch (e) {
        toast(String(e), "err");
      }
    }, 40);
  }

  function commitInitial(nextVal) {
    echoInitUntil.current = Date.now() + 400;
    clearTimeout(commitInitT.current);
    commitInitT.current = setTimeout(async () => {
      try {
        await api.setVolumeSettings({ initial: { [def.key]: nextVal } });
      } catch (e) {
        toast(String(e), "err");
      }
    }, 40);
  }

  function commitIdle(nextSec) {
    if (!idleSpec) return;
    echoIdleUntil.current = Date.now() + 400;
    clearTimeout(commitIdleT.current);
    commitIdleT.current = setTimeout(async () => {
      try {
        await api.setVolumeSettings({ [idleSpec.field]: nextSec });
      } catch (e) {
        toast(String(e), "err");
      }
    }, 40);
  }

  const effOut = Math.round((masterPct * (pMuted ? 0 : v)) / 100);

  return html`
    <div style="padding: var(--sp-3) 0; border-top: 1px solid var(--line);">
      <div class="row--between" style="margin-bottom: var(--sp-2); gap: var(--sp-2); flex-wrap: wrap;">
        <div class="row" style="gap: var(--sp-2); flex-wrap: wrap;">
          <strong style="font-size: var(--text-md);">${def.key === "airplay" ? airplayLabel(state) : def.label}</strong>
          ${isActive ? html`<span class="chip chip--accent">${t("common.Active")}</span>` : ""}
          ${pMuted ? html`<span class="chip" style="color: var(--warn)">${t("common.Muted")}</span>` : ""}
          ${isActive
            ? html`<span style="font-size: var(--text-xs); color: var(--fg-2);">${t("aud.protos.output", { v: effOut })}</span>`
            : ""}
        </div>
        <button
          type="button"
          class=${"btn" + (pMuted ? " btn--danger" : "")}
          style="padding: 4px 10px; font-size: var(--text-xs);"
          onClick=${() => {
            const nextM = !pMuted;
            setPMuted(nextM);
            commitLive(v, nextM);
          }}>
          ${t(pMuted ? "common.unmute" : "common.mute")}
        </button>
      </div>

      <div class="row" style="gap: var(--sp-3);">
        <input
          class="slider"
          type="range"
          min="0"
          max="100"
          value=${v}
          style=${`--fill:${v}`}
          onInput=${(e) => {
            draggingV.current = true;
            setV(parseInt(e.target.value, 10));
          }}
          onChange=${() => {
            draggingV.current = false;
            commitLive(v, pMuted);
          }} />
        <span class="chip">${v}%</span>
      </div>
      <div class="row--between" style="margin-top: var(--sp-2); gap: var(--sp-3); flex-wrap: wrap;">
        <div class="row" style="gap: var(--sp-2); flex-wrap: wrap;">
          <span style="font-size: var(--text-xs); color: var(--fg-1);">${t("aud.protos.initial")}</span>
          <div class="pill-group">
            <button
              type="button"
              class=${"btn" + (initMode === "inherit" ? " btn--primary" : "")}
              style="padding: 3px 9px; font-size: var(--text-xs);"
              onClick=${() => {
                setInitMode("inherit");
                commitInitial(-1);
              }}>${t("aud.protos.inherit")}</button>
            <button
              type="button"
              class=${"btn" + (initMode === "fixed" ? " btn--primary" : "")}
              style="padding: 3px 9px; font-size: var(--text-xs);"
              onClick=${() => {
                setInitMode("fixed");
                commitInitial(initV);
              }}>${t("aud.protos.fixed")}</button>
          </div>
        </div>
        ${initMode === "fixed" ? html`
          <div class="row" style="gap: var(--sp-2); flex: 1; min-width: 170px;">
            <input
              class="slider"
              type="range"
              min="0"
              max="100"
              value=${initV}
              style=${`--fill:${initV}`}
              onInput=${(e) => {
                draggingInit.current = true;
                setInitV(parseInt(e.target.value, 10));
              }}
              onChange=${() => {
                draggingInit.current = false;
                commitInitial(initV);
              }} />
            <span class="chip">${initV}%</span>
          </div>
        ` : html`
          <span style="font-size: var(--text-xs); color: var(--fg-2);">${t(def.hintKey, def.key === "airplay" ? { ver: airplayVer(state) } : undefined)}</span>
        `}
      </div>

      ${idleSpec ? html`
        <div class="row--between" style="margin-top: var(--sp-2); gap: var(--sp-3); flex-wrap: wrap;">
          <div class="row" style="gap: var(--sp-2); flex-wrap: wrap;">
            <span style="font-size: var(--text-xs); color: var(--fg-1);">${t("aud.protos.stopTrack")}</span>
            <div class="pill-group">
              <button
                type="button"
                class=${"btn" + (!idleOn ? " btn--primary" : "")}
                style="padding: 3px 9px; font-size: var(--text-xs);"
                onClick=${() => {
                  setIdleOn(false);
                  commitIdle(0);
                }}>${t("common.off")}</button>
              <button
                type="button"
                class=${"btn" + (idleOn ? " btn--primary" : "")}
                style="padding: 3px 9px; font-size: var(--text-xs);"
                onClick=${() => {
                  setIdleOn(true);
                  commitIdle(idleS);
                }}>${idleSpec.label}</button>
            </div>
          </div>
          ${idleOn ? html`
            <div class="row" style="gap: var(--sp-2); flex: 1; min-width: 170px;">
              ${idleSpec.stepped ? (() => {
                const idx = snapShortIdleIdx(idleS);
                const maxIdx = SHORT_IDLE_STEPS.length - 1;
                return html`
                  <input
                    class="slider"
                    type="range"
                    min="0"
                    max=${maxIdx}
                    step="1"
                    value=${idx}
                    style=${`--fill:${Math.round((idx / maxIdx) * 100)}`}
                    onInput=${(e) => {
                      draggingIdle.current = true;
                      const sec = SHORT_IDLE_STEPS[parseInt(e.target.value, 10)] || idleSpec.defaultSec;
                      setIdleS(sec);
                    }}
                    onChange=${(e) => {
                      draggingIdle.current = false;
                      const sec = SHORT_IDLE_STEPS[parseInt(e.target.value, 10)] || idleSpec.defaultSec;
                      setIdleS(sec);
                      commitIdle(sec);
                    }} />
                  <span class="chip">${fmtDurationSec(SHORT_IDLE_STEPS[idx])}</span>
                `;
              })() : html`
                <input
                  class="slider"
                  type="range"
                  min=${idleSpec.min}
                  max=${idleSpec.max}
                  step=${idleSpec.step}
                  value=${idleS}
                  style=${`--fill:${Math.round(((idleS - idleSpec.min) / (idleSpec.max - idleSpec.min)) * 100)}`}
                  onInput=${(e) => {
                    draggingIdle.current = true;
                    setIdleS(parseInt(e.target.value, 10));
                  }}
                  onChange=${() => {
                    draggingIdle.current = false;
                    commitIdle(idleS);
                  }} />
                <span class="chip">${fmtDurationSec(idleS)}</span>
              `}
            </div>
          ` : html`
            <span style="font-size: var(--text-xs); color: var(--fg-2);">${t(idleSpec.offHintKey)}</span>
          `}
        </div>
      ` : ""}
      <${KnobStepControl}
        label=${t("aud.step.knob")}
        value=${serverStep}
        presets=${KNOB_STEP_PRESETS}
        min=${1}
        max=${50}
        onChangeValue=${async (nextStep) => {
          try {
            await api.setVolumeSettings({ enc_step: { [def.key]: nextStep } });
          } catch (e) {
            toast(String(e), "err");
          }
        }} />
      <${ZeroModeToggle}
        value=${serverZeroMute}
        onChange=${async (nextZeroMute) => {
          try {
            await api.setVolumeSettings({ zero_is_mute: { [def.key]: nextZeroMute } });
          } catch (e) {
            toast(String(e), "err");
          }
        }} />
      ${def.key === "spotify"
        ? html`<p class="banner banner--warn" style="margin: var(--sp-3) 0 0;">${t("spotify.accountWarn")}</p>`
        : ""}
    </div>
  `;
}

export default function Audio({ api, toast }) {
  useLang();
  const [state, setState] = useState(null);
  const [mode, setMode] = useState("ganged"); // "ganged" | "split"

  const [l, setL] = useState(80);
  const [r, setR] = useState(80);
  const [muted, setMuted] = useState(false);
  const [volMode, setVolMode] = useState("software");
  const [activeProto, setActiveProto] = useState("snapclient");
  const [protos, setProtos] = useState({});
  const [lon, setLon] = useState(true);
  const [ron, setRon] = useState(true);
  const [stereo, setStereo] = useState(true);
  const [graceMs, setGraceMs] = useState(4000);
  const [graceDraft, setGraceDraft] = useState(null);
  const [dblMs, setDblMs] = useState(400);
  const [dblDraft, setDblDraft] = useState(null);
  const [holdMs, setHoldMs] = useState(200);
  const [holdDraft, setHoldDraft] = useState(null);
  const [tapActs, setTapActs] = useState({ double: "next", triple: "prev", quad: "pause" });
  const [stepMaster, setStepMaster] = useState(3);

  const [master, setMaster] = useState(80);
  const [balance, setBalance] = useState(0);
  const [phoneVol, setPhoneVol] = useState(null);

  const commitT = useRef(null);
  const pendingVol = useRef({ l: 80, r: 80, muted: false });
  const dragging = useRef(false);
  const seeded = useRef(false);
  const echoUntil = useRef(0);
  const channelsEchoUntil = useRef(0);
  const lRef = useRef(80);
  const rRef = useRef(80);
  const mutedRef = useRef(false);
  const masterRef = useRef(80);
  const balanceRef = useRef(0);
  const modeEchoUntil = useRef(0);
  const draggingGrace = useRef(false);
  const echoGraceUntil = useRef(0);
  const commitGraceT = useRef(null);
  const draggingDbl = useRef(false);
  const echoDblUntil = useRef(0);
  const commitDblT = useRef(null);
  const draggingHold = useRef(false);
  const echoHoldUntil = useRef(0);
  const commitHoldT = useRef(null);
  const echoTapUntil = useRef(0);

  useEffect(() => {
    const stop = api.subscribeState((s) => {
      if (s && s._state_error) {
        setState(s);
        return;
      }
      setState(s);
      if (typeof s.arb_grace_ms === "number" &&
          !draggingGrace.current &&
          Date.now() >= echoGraceUntil.current) {
        setGraceMs(clamp(s.arb_grace_ms, 1000, 1200000));
      }
      const vol = readVolume(s);
      if (!vol) return;
      setActiveProto(vol.active_protocol);
      setProtos(vol.protocols);
      if (!draggingDbl.current && Date.now() >= echoDblUntil.current && typeof vol.enc_double_click_ms === "number") {
        setDblMs(vol.enc_double_click_ms);
      }
      if (!draggingHold.current && Date.now() >= echoHoldUntil.current && typeof vol.enc_hold_ms === "number") {
        setHoldMs(vol.enc_hold_ms);
      }
      if (Date.now() >= echoTapUntil.current && vol.enc_tap_actions) {
        setTapActs(vol.enc_tap_actions);
      }
      if (typeof vol.enc_step_master === "number") {
        setStepMaster(clamp(vol.enc_step_master, 1, 50));
      }
      if (Date.now() >= modeEchoUntil.current) {
        setVolMode(vol.mode);
      }
      if (dragging.current) return;
      if (seeded.current && Date.now() < echoUntil.current) return;
      setL(vol.l); setR(vol.r);
      setMuted(vol.muted);
      lRef.current = vol.l; rRef.current = vol.r; mutedRef.current = vol.muted;
      setPhoneVol(typeof vol.live === "number" ? vol.live : null);
      const [m, b] = lrToGanged(vol.l, vol.r);
      setMaster(m); setBalance(b);
      masterRef.current = m; balanceRef.current = b;
      if (!seeded.current) {
        seeded.current = true;
        if (Math.abs(vol.l - vol.r) > 2) setMode("split");
      }
      if (Date.now() >= channelsEchoUntil.current) {
        setLon(s.channels?.l_on !== false);
        setRon(s.channels?.r_on !== false);
        setStereo(s.channels?.stereo_mono !== "mono");
      }
    });
    return stop;
  }, []);

  async function commitVolume(nextL, nextR, nextMuted) {
    pendingVol.current = { l: nextL, r: nextR, muted: nextMuted };
    lRef.current = nextL; rRef.current = nextR; mutedRef.current = nextMuted;
    echoUntil.current = Date.now() + 300;
    clearTimeout(commitT.current);
    commitT.current = setTimeout(async () => {
      const p = pendingVol.current;
      try { await api.setVolume(p.l, p.r, p.muted); }
      catch (e) { toast(String(e), "err"); }
    }, 40);
  }
  async function commitChannels(patch, rollback) {
    try { await api.setChannels(patch); }
    catch (e) {
      if (rollback) rollback();
      toast(String(e), "err");
    }
  }
  async function changeVolMode(nextMode) {
    const prev = volMode;
    modeEchoUntil.current = Date.now() + 400;
    setVolMode(nextMode);
    try {
      await api.setVolumeSettings({ mode: nextMode });
      toast(
        t(nextMode === "hardware" ? "aud.beh.hwToast" : "aud.beh.swToast", { ms: holdMs }),
        "ok",
      );
    } catch (e) {
      setVolMode(prev);
      toast(String(e), "err");
    }
  }
  function commitGrace(nextMs) {
    echoGraceUntil.current = Date.now() + 400;
    clearTimeout(commitGraceT.current);
    commitGraceT.current = setTimeout(async () => {
      try {
        await api.setVolumeSettings({ arb_grace_ms: nextMs });
      } catch (e) {
        toast(String(e), "err");
      }
    }, 40);
  }
  function commitEncTiming(field, nextMs, echoRef, timerRef) {
    echoRef.current = Date.now() + 400;
    clearTimeout(timerRef.current);
    timerRef.current = setTimeout(async () => {
      try {
        await api.setVolumeSettings({ [field]: nextMs });
      } catch (e) {
        toast(String(e), "err");
      }
    }, 40);
  }
  async function commitTapAction(slot, action) {
    const prev = tapActs;
    const next = { ...tapActs, [slot]: action };
    echoTapUntil.current = Date.now() + 500;
    setTapActs(next);
    try {
      await api.setVolumeSettings({ enc_tap_actions: { [slot]: action } });
    } catch (e) {
      setTapActs(prev);
      toast(String(e), "err");
    }
  }

  function onMasterInput(v) {
    dragging.current = true;
    setMaster(v);
    masterRef.current = v;
    const [nl, nr] = gangedToLR(v, balanceRef.current);
    setL(nl); setR(nr);
    lRef.current = nl; rRef.current = nr;
  }
  function onBalanceInput(v) {
    dragging.current = true;
    setBalance(v);
    balanceRef.current = v;
    const [nl, nr] = gangedToLR(masterRef.current, v);
    setL(nl); setR(nr);
    lRef.current = nl; rRef.current = nr;
  }
  function onGangedCommit() {
    dragging.current = false;
    commitVolume(lRef.current, rRef.current, mutedRef.current);
  }

  function onSplitInput(channel, v) {
    dragging.current = true;
    if (channel === "l") { setL(v); lRef.current = v; }
    else { setR(v); rRef.current = v; }
  }
  function onSplitCommit() {
    dragging.current = false;
    commitVolume(lRef.current, rRef.current, mutedRef.current);
    const [m, b] = lrToGanged(lRef.current, rRef.current);
    setMaster(m); setBalance(b);
    masterRef.current = m; balanceRef.current = b;
  }

  function toggleMute() {
    const next = !mutedRef.current;
    setMuted(next);
    mutedRef.current = next;
    commitVolume(lRef.current, rRef.current, next);
  }
  function toggleChannel(which) {
    const nlon = which === "l" ? !lon : lon;
    const nron = which === "r" ? !ron : ron;
    channelsEchoUntil.current = Date.now() + 500;
    setLon(nlon); setRon(nron);
    commitChannels({
      stereo_mono: stereo ? "stereo" : "mono",
      l_on: nlon, r_on: nron,
    }, () => { setLon(lon); setRon(ron); });
  }
  function toggleStereo() {
    const next = !stereo;
    channelsEchoUntil.current = Date.now() + 500;
    setStereo(next);
    commitChannels({
      stereo_mono: next ? "stereo" : "mono",
      l_on: lon, r_on: ron,
    }, () => { setStereo(stereo); });
  }

  if (state && state._state_error) {
    return html`<div class="stub">${t("shell.stateErr", { err: state._state_error })}</div>`;
  }
  if (!state) return html`<div class="stub">${t("shell.loading")}</div>`;

  const headline = mode === "ganged" ? master : Math.max(l, r);
  const isHw = volMode === "hardware";
  const activeEntry = protos[activeProto];
  const activeProtoPct = typeof activeEntry?.v === "number" ? (activeEntry.muted ? 0 : activeEntry.v) : 100;
  const masterForEff = phoneVol != null ? phoneVol : headline;
  const effectivePct = Math.round(((muted ? 0 : masterForEff) * activeProtoPct) / 100);

  const visibleProtos = PROTO_DEFS.filter((d) => {
    if (d.requiresAirplay && !state.supports_airplay) return false;
    if (d.requiresSpotify && !state.supports_spotify) return false;
    return true;
  });

  const usbEntry = protos.usb;

  return html`
    <h1 class="page__title">${t("aud.title")}</h1>
    <p class="page__subtitle">
      ${t("aud.subtitle")}
      ${muted ? html`<strong style="color:var(--warn)">${t("aud.mutedSuffix")}</strong>` : ""}
    </p>

    <div class="card">
      <div class="row--between" style="margin-bottom: var(--sp-5)">
        <div>
          <div class="card__title">${t("aud.masterVol")}</div>
          <div class="vol-big">
            ${headline}%
            <span class="vol-big__sub">
              ${t("aud.outSub", { l, r, proto: activeProto, pv: activeProtoPct, eff: effectivePct })}
              ${phoneVol != null ? html` · ${t("aud.live", { v: phoneVol })}` : ""}
            </span>
          </div>
        </div>
        <div class="row" style="gap: var(--sp-2); flex-wrap: wrap; justify-content: flex-end">
          <div class="pill-group">
            <button class=${"btn" + (mode === "ganged" ? " btn--primary" : "")}
                    onClick=${() => setMode("ganged")}>${t("aud.ganged")}</button>
            <button class=${"btn" + (mode === "split" ? " btn--primary" : "")}
                    onClick=${() => setMode("split")}>${t("aud.split")}</button>
          </div>
          <button class=${"btn" + (muted ? " btn--danger" : "")} onClick=${toggleMute}>
            ${t(muted ? "common.unmute" : "common.mute")}
          </button>
        </div>
      </div>

      ${mode === "ganged" ? html`
        <div class="field">
          <label class="field__label" for="master">${t("aud.master")}</label>
          <div class="row" style="gap: var(--sp-3)">
            <input id="master" class="slider" type="range" min="0" max="100"
                   value=${master}
                   style=${`--fill:${master}`}
                   onInput=${(e) => onMasterInput(parseInt(e.target.value, 10))}
                   onChange=${onGangedCommit} />
            <span class="chip">${master}%</span>
          </div>
        </div>
        <div class="field" style="margin-top: var(--sp-4)">
          <label class="field__label" for="balance">${t("aud.balance")}</label>
          <div class="row" style="gap: var(--sp-3)">
            <input id="balance" class="slider" type="range" min="-100" max="100"
                   value=${balance}
                   style=${`--fill:${(balance + 100) / 2}`}
                   onInput=${(e) => onBalanceInput(parseInt(e.target.value, 10))}
                   onChange=${onGangedCommit} />
            <span class="chip">${balance === 0 ? t("aud.centre") : balance > 0 ? `R ${balance}` : `L ${Math.abs(balance)}`}</span>
          </div>
        </div>
      ` : html`
        <div class="field">
          <label class="field__label" for="lvol">${t("aud.left")}</label>
          <div class="row" style="gap: var(--sp-3)">
            <input id="lvol" class="slider" type="range" min="0" max="100"
                   value=${l}
                   style=${`--fill:${l}`}
                   onInput=${(e) => onSplitInput("l", parseInt(e.target.value, 10))}
                   onChange=${onSplitCommit} />
            <span class="chip">${l}%</span>
          </div>
        </div>
        <div class="field" style="margin-top: var(--sp-4)">
          <label class="field__label" for="rvol">${t("aud.right")}</label>
          <div class="row" style="gap: var(--sp-3)">
            <input id="rvol" class="slider" type="range" min="0" max="100"
                   value=${r}
                   style=${`--fill:${r}`}
                   onInput=${(e) => onSplitInput("r", parseInt(e.target.value, 10))}
                   onChange=${onSplitCommit} />
            <span class="chip">${r}%</span>
          </div>
        </div>
      `}
      <div style="margin-top: var(--sp-4); padding-top: var(--sp-3); border-top: 1px solid var(--line);">
        <${KnobStepControl}
          label=${t("aud.step.knob")}
          value=${stepMaster}
          presets=${KNOB_STEP_PRESETS}
          min=${1}
          max=${50}
          onChangeValue=${async (nextStep) => {
            setStepMaster(nextStep);
            try {
              await api.setVolumeSettings({ enc_step_master: nextStep });
            } catch (e) {
              toast(String(e), "err");
            }
          }} />
      </div>
    </div>

    <div class="card">
      <div class="row--between" style="margin-bottom: var(--sp-3); gap: var(--sp-3); flex-wrap: wrap;">
        <div>
          <div class="card__title">${t("aud.beh.title")}</div>
          <div class="card__sub">${t("aud.beh.sub", { ms: holdMs })}</div>
        </div>
        <div class="pill-group">
          <button
            type="button"
            class=${"btn" + (volMode === "software" ? " btn--primary" : "")}
            onClick=${() => changeVolMode("software")}>${t("aud.beh.swBtn")}</button>
          <button
            type="button"
            class=${"btn" + (volMode === "hardware" ? " btn--primary" : "")}
            onClick=${() => changeVolMode("hardware")}>${t("aud.beh.hwBtn")}</button>
        </div>
      </div>
      <p style="color: var(--fg-1); margin: 0 0 var(--sp-4) 0; font-size: var(--text-sm);">
        ${t(isHw ? "aud.beh.hwDesc" : "aud.beh.swDesc", { ms: holdMs })}
      </p>

      <div class="field" style="padding-top: var(--sp-3); border-top: 1px solid var(--line);">
        <label class="field__label" for="enc-dbl">${t("aud.beh.dblLabel", { ms: dblMs })}</label>
        <div class="row" style="gap: var(--sp-3); flex-wrap: wrap;">
          <input
            id="enc-dbl"
            class="slider"
            type="range"
            min="100"
            max="2000"
            step="10"
            value=${dblMs}
            style=${`flex:1; min-width:180px; --fill:${Math.round(((dblMs - 100) / 1900) * 100)}`}
            onInput=${(e) => {
              draggingDbl.current = true;
              setDblMs(parseInt(e.target.value, 10));
            }}
            onChange=${(e) => {
              draggingDbl.current = false;
              const v = clamp(parseInt(e.target.value, 10) || 400, 100, 2000);
              setDblMs(v);
              commitEncTiming("enc_double_click_ms", v, echoDblUntil, commitDblT);
            }} />
          <span class="chip">${dblMs} ms</span>
          <label class="row" style="gap: 4px; font-size: var(--text-xs); color: var(--fg-1);">
            <input
              type="number"
              min="100"
              max="2000"
              step="1"
              value=${dblDraft !== null ? dblDraft : String(dblMs)}
              style="width: 72px; padding: 4px 6px; border-radius: var(--r-sm); border: 1px solid var(--border); background: var(--bg-2); color: var(--fg-0); font-size: var(--text-xs);"
              onFocus=${() => {
                draggingDbl.current = true;
                setDblDraft(String(dblMs));
              }}
              onInput=${(e) => setDblDraft(e.target.value)}
              onBlur=${(e) => {
                draggingDbl.current = false;
                const v = parseInt(e.target.value, 10);
                setDblDraft(null);
                if (Number.isFinite(v)) {
                  const cl = clamp(v, 100, 2000);
                  setDblMs(cl);
                  commitEncTiming("enc_double_click_ms", cl, echoDblUntil, commitDblT);
                }
              }}
              onKeyDown=${(e) => {
                if (e.key === "Enter") e.currentTarget.blur();
              }} />
            <span>ms</span>
          </label>
        </div>
      </div>

      <div class="field" style="margin-top: var(--sp-3);">
        <label class="field__label" for="enc-hold">${t("aud.beh.holdLabel", { ms: holdMs })}</label>
        <div class="row" style="gap: var(--sp-3); flex-wrap: wrap;">
          <input
            id="enc-hold"
            class="slider"
            type="range"
            min="150"
            max="3000"
            step="10"
            value=${holdMs}
            style=${`flex:1; min-width:180px; --fill:${Math.round(((holdMs - 150) / 2850) * 100)}`}
            onInput=${(e) => {
              draggingHold.current = true;
              setHoldMs(parseInt(e.target.value, 10));
            }}
            onChange=${(e) => {
              draggingHold.current = false;
              const v = clamp(parseInt(e.target.value, 10) || 401, 150, 3000);
              setHoldMs(v);
              commitEncTiming("enc_hold_ms", v, echoHoldUntil, commitHoldT);
            }} />
          <span class="chip">${holdMs} ms</span>
          <label class="row" style="gap: 4px; font-size: var(--text-xs); color: var(--fg-1);">
            <input
              type="number"
              min="150"
              max="3000"
              step="1"
              value=${holdDraft !== null ? holdDraft : String(holdMs)}
              style="width: 72px; padding: 4px 6px; border-radius: var(--r-sm); border: 1px solid var(--border); background: var(--bg-2); color: var(--fg-0); font-size: var(--text-xs);"
              onFocus=${() => {
                draggingHold.current = true;
                setHoldDraft(String(holdMs));
              }}
              onInput=${(e) => setHoldDraft(e.target.value)}
              onBlur=${(e) => {
                draggingHold.current = false;
                const v = parseInt(e.target.value, 10);
                setHoldDraft(null);
                if (Number.isFinite(v)) {
                  const cl = clamp(v, 150, 3000);
                  setHoldMs(cl);
                  commitEncTiming("enc_hold_ms", cl, echoHoldUntil, commitHoldT);
                }
              }}
              onKeyDown=${(e) => {
                if (e.key === "Enter") e.currentTarget.blur();
              }} />
            <span>ms</span>
          </label>
        </div>
      </div>

      <div class="field" style="margin-top: var(--sp-3); padding-top: var(--sp-3); border-top: 1px solid var(--line);">
        <div class="field__label">${t("aud.tap.title")}</div>
        <p style="color: var(--fg-1); margin: 2px 0 var(--sp-3) 0; font-size: var(--text-xs);">
          ${t("aud.tap.desc")}
        </p>
        ${[
          { slot: "double", labelKey: "aud.tap.double" },
          { slot: "triple", labelKey: "aud.tap.triple" },
          { slot: "quad",   labelKey: "aud.tap.quad" },
        ].map((row) => html`
          <div key=${row.slot} class="row" style="gap: var(--sp-2); align-items: center; flex-wrap: wrap; margin-bottom: var(--sp-2);">
            <span style="min-width: 118px; font-size: var(--text-sm); color: var(--fg-0);">${t(row.labelKey)}</span>
            <div class="seg" role="group" aria-label=${t(row.labelKey)}>
              ${[
                { value: "off",   labelKey: "aud.tap.actOff" },
                { value: "pause", labelKey: "aud.tap.actPause" },
                { value: "next",  labelKey: "aud.tap.actNext" },
                { value: "prev",  labelKey: "aud.tap.actPrev" },
              ].map((opt) => {
                const active = (tapActs[row.slot] || "off") === opt.value;
                return html`
                  <button
                    key=${opt.value}
                    type="button"
                    class=${"btn btn--sm" + (active ? " btn--primary" : "")}
                    aria-pressed=${active}
                    onClick=${() => commitTapAction(row.slot, opt.value)}>${t(opt.labelKey)}</button>
                `;
              })}
            </div>
          </div>
        `)}
      </div>
    </div>

    <div class="card">
      <div class="card__title">${t("aud.muteDisc.title")}</div>
      <p style="color: var(--fg-1); margin-top: var(--sp-2); margin-bottom: var(--sp-3); font-size: var(--text-sm);">
        ${t("aud.muteDisc.desc")}
      </p>
      <div class="row" style="gap: var(--sp-3); flex-wrap: wrap;">
        <input
          class="slider"
          type="range"
          min="0"
          max=${MUTE_WAIT_STEPS.length - 1}
          step="1"
          value=${snapMuteIdx(graceMs)}
          style=${`flex:1; min-width:180px; --fill:${Math.round((snapMuteIdx(graceMs) / (MUTE_WAIT_STEPS.length - 1)) * 100)}`}
          onInput=${(e) => {
            draggingGrace.current = true;
            setGraceMs(MUTE_WAIT_STEPS[parseInt(e.target.value, 10)] ?? 4000);
          }}
          onChange=${(e) => {
            draggingGrace.current = false;
            const ms = MUTE_WAIT_STEPS[parseInt(e.target.value, 10)] ?? 4000;
            setGraceMs(ms);
            commitGrace(ms);
          }} />
        <span class="chip">${fmtGraceMs(graceMs)}</span>
        <label class="row" style="gap: 4px; font-size: var(--text-xs); color: var(--fg-1);">
          <input
            type="number"
            min="1"
            max="1200"
            step="0.5"
            value=${graceDraft !== null ? graceDraft : String(graceMs / 1000)}
            style="width: 72px; padding: 4px 6px; border-radius: var(--r-sm); border: 1px solid var(--border); background: var(--bg-2); color: var(--fg-0); font-size: var(--text-xs);"
            onFocus=${() => {
              draggingGrace.current = true;
              setGraceDraft(String(graceMs / 1000));
            }}
            onInput=${(e) => setGraceDraft(e.target.value)}
            onBlur=${(e) => {
              draggingGrace.current = false;
              const v = parseFloat(e.target.value);
              setGraceDraft(null);
              if (Number.isFinite(v)) {
                const ms = clamp(Math.round(v * 2) * 500, 1000, 1200000);
                setGraceMs(ms);
                commitGrace(ms);
              }
            }}
            onKeyDown=${(e) => {
              if (e.key === "Enter") e.currentTarget.blur();
            }} />
          <span>s</span>
        </label>
      </div>
    </div>

    <div class="card">
      <div class="card__title">${t("aud.protos.title")}</div>
      <p style="color: var(--fg-1); margin-top: var(--sp-2); margin-bottom: var(--sp-3); font-size: var(--text-sm);">
        ${t("aud.protos.desc")}
      </p>

      ${visibleProtos.map((def) => html`
        <${ProtocolVolumeRow}
          key=${def.key}
          def=${def}
          entry=${protos[def.key]}
          isActive=${activeProto === def.key}
          isHardwareMode=${isHw}
          masterPct=${headline}
          api=${api}
          toast=${toast}
          state=${state} />
      `)}

      ${state.supports_usb && usbEntry ? html`
        <div style="padding-top: var(--sp-3); border-top: 1px solid var(--line);">
          <div class="row--between" style="margin-bottom: var(--sp-2); gap: var(--sp-2); flex-wrap: wrap;">
            <div class="row" style="gap: var(--sp-2);">
              <strong style="font-size: var(--text-md);">${t("aud.protos.usbHost")}</strong>
              ${activeProto === "usb" ? html`<span class="chip chip--accent">${t("common.Active")}</span>` : ""}
              ${usbEntry.muted ? html`<span class="chip" style="color: var(--warn)">${t("common.Muted")}</span>` : ""}
            </div>
            <span style="font-size: var(--text-xs); color: var(--fg-2);">${t("aud.protos.usbHint")}</span>
          </div>
          <div class="row" style="gap: var(--sp-3);">
            <input class="slider" type="range" min="0" max="100" disabled
                   value=${usbEntry.v ?? 100}
                   style=${`--fill:${usbEntry.v ?? 100}; opacity: .75;`} />
            <span class="chip">${usbEntry.v ?? 100}%</span>
          </div>
          <${KnobStepControl}
            label=${t("aud.step.usb")}
            value=${typeof usbEntry.enc_step === "number" ? clamp(usbEntry.enc_step, 2, 20) : 2}
            presets=${USB_STEP_PRESETS}
            min=${2}
            max=${20}
            sliderStep=${2}
            allowCustom=${false}
            onChangeValue=${async (nextStep) => {
              try {
                await api.setVolumeSettings({ enc_step: { usb: nextStep } });
              } catch (e) {
                toast(String(e), "err");
              }
            }} />
          <${ZeroModeToggle}
            value=${!!usbEntry.zero_is_mute}
            onChange=${async (nextZeroMute) => {
              try {
                await api.setVolumeSettings({ zero_is_mute: { usb: nextZeroMute } });
              } catch (e) {
                toast(String(e), "err");
              }
            }} />
        </div>
      ` : ""}
    </div>

    <div class="card">
      <div class="card__title">${t("aud.route.title")}</div>
      <p style="color: var(--fg-1); margin-top: var(--sp-2)">
        ${t("aud.route.desc")}
      </p>

      <label class="toggle-row">
        <span class="switch">
          <input type="checkbox" checked=${lon} onChange=${() => toggleChannel("l")} />
          <span class="switch__slider"></span>
        </span>
        <span>
          <span class="toggle-row__label">${t("aud.route.lLabel")}</span>
          <span class="toggle-row__help">${t("aud.route.lHelp")}</span>
        </span>
      </label>

      <label class="toggle-row">
        <span class="switch">
          <input type="checkbox" checked=${ron} onChange=${() => toggleChannel("r")} />
          <span class="switch__slider"></span>
        </span>
        <span>
          <span class="toggle-row__label">${t("aud.route.rLabel")}</span>
          <span class="toggle-row__help">${t("aud.route.rHelp")}</span>
        </span>
      </label>

      <label class="toggle-row">
        <span class="switch">
          <input type="checkbox" checked=${!stereo} onChange=${toggleStereo} />
          <span class="switch__slider"></span>
        </span>
        <span>
          <span class="toggle-row__label">${t("aud.route.monoLabel")}</span>
          <span class="toggle-row__help">${t("aud.route.monoHelp")}</span>
        </span>
      </label>
    </div>
  `;
}
