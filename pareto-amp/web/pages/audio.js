// Audio page: master volume, per-channel balance, master/encoder behavior
// (Software vs Hardware Master), live per-protocol soft volumes & initial
// volumes, and channel routing.

import { html, useEffect, useState, useRef } from "/vendor/htm-preact.mjs";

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
      muted: !!v.muted,
      mode: v.mode === "hardware" ? "hardware" : "software",
      active_protocol: v.active_protocol || "snapclient",
      protocols: v.protocols || {},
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
    hint: "Initial level applies before Snapserver pushes ServerSettings.",
  },
  {
    key: "airplay",
    label: "AirPlay",
    requiresAirplay: true,
    hint: "Applied when a new AirPlay 1 / AirPlay 2 session starts.",
  },
  {
    key: "spotify",
    label: "Spotify Connect",
    requiresSpotify: true,
    hint: "Pushed to the Spotify app on new session start.",
  },
  {
    key: "dlna",
    label: "DLNA",
    hint: "Applied when DLNA playback starts or reports GetVolume.",
  },
];

function fmtDurationSec(sec) {
  if (sec < 60) return `${sec}s`;
  const m = Math.floor(sec / 60);
  const s = sec % 60;
  return s === 0 ? `${m}m` : `${m}m ${s}s`;
}

function ProtocolVolumeRow({
  def,
  entry,
  isActive,
  isHardwareMode,
  masterPct,
  api,
  toast,
}) {
  const serverV = typeof entry?.v === "number" ? entry.v : 100;
  const serverMuted = !!entry?.muted;
  const serverInit = typeof entry?.init === "number" ? entry.init : -1;
  const serverIdleS = typeof entry?.idle_disconnect_s === "number" ? entry.idle_disconnect_s : 0;

  const [v, setV] = useState(serverV);
  const [pMuted, setPMuted] = useState(serverMuted);
  const [initMode, setInitMode] = useState(serverInit >= 0 ? "fixed" : "inherit");
  const [initV, setInitV] = useState(serverInit >= 0 ? serverInit : 100);
  const [idleOn, setIdleOn] = useState(serverIdleS >= 30);
  const [idleS, setIdleS] = useState(serverIdleS >= 30 ? Math.min(3600, serverIdleS) : 120);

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
    if (def.key !== "airplay") return;
    if (!draggingIdle.current && Date.now() >= echoIdleUntil.current) {
      setIdleOn(serverIdleS >= 30);
      if (serverIdleS >= 30) setIdleS(Math.min(3600, serverIdleS));
    }
  }, [def.key, serverIdleS]);

  function commitLive(nextV, nextMuted) {
    echoVUntil.current = Date.now() + 350;
    clearTimeout(commitVT.current);
    commitVT.current = setTimeout(async () => {
      try {
        await api.setProtocolVolume(def.key, nextV, nextMuted);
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
    echoIdleUntil.current = Date.now() + 400;
    clearTimeout(commitIdleT.current);
    commitIdleT.current = setTimeout(async () => {
      try {
        await api.setVolumeSettings({ airplay_idle_s: nextSec });
      } catch (e) {
        toast(String(e), "err");
      }
    }, 40);
  }

  const effOut = isHardwareMode ? Math.round((masterPct * (pMuted ? 0 : v)) / 100) : (pMuted ? 0 : v);

  return html`
    <div style="padding: var(--sp-3) 0; border-top: 1px solid var(--line);">
      <div class="row--between" style="margin-bottom: var(--sp-2); gap: var(--sp-2); flex-wrap: wrap;">
        <div class="row" style="gap: var(--sp-2); flex-wrap: wrap;">
          <strong style="font-size: var(--text-md);">${def.label}</strong>
          ${isActive ? html`<span class="chip chip--accent">Active</span>` : ""}
          ${pMuted ? html`<span class="chip" style="color: var(--warn)">Muted</span>` : ""}
          ${isActive && isHardwareMode
            ? html`<span style="font-size: var(--text-xs); color: var(--fg-2);">Output: ${effOut}%</span>`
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
          ${pMuted ? "Un-mute" : "Mute"}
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
          <span style="font-size: var(--text-xs); color: var(--fg-1);">Initial:</span>
          <div class="pill-group">
            <button
              type="button"
              class=${"btn" + (initMode === "inherit" ? " btn--primary" : "")}
              style="padding: 3px 9px; font-size: var(--text-xs);"
              onClick=${() => {
                setInitMode("inherit");
                commitInitial(-1);
              }}>Inherit Master</button>
            <button
              type="button"
              class=${"btn" + (initMode === "fixed" ? " btn--primary" : "")}
              style="padding: 3px 9px; font-size: var(--text-xs);"
              onClick=${() => {
                setInitMode("fixed");
                commitInitial(initV);
              }}>Fixed %</button>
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
          <span style="font-size: var(--text-xs); color: var(--fg-2);">${def.hint}</span>
        `}
      </div>

      ${def.key === "airplay" ? html`
        <div class="row--between" style="margin-top: var(--sp-2); gap: var(--sp-3); flex-wrap: wrap;">
          <div class="row" style="gap: var(--sp-2); flex-wrap: wrap;">
            <span style="font-size: var(--text-xs); color: var(--fg-1);">No-track disconnect:</span>
            <div class="pill-group">
              <button
                type="button"
                class=${"btn" + (!idleOn ? " btn--primary" : "")}
                style="padding: 3px 9px; font-size: var(--text-xs);"
                onClick=${() => {
                  setIdleOn(false);
                  commitIdle(0);
                }}>Off</button>
              <button
                type="button"
                class=${"btn" + (idleOn ? " btn--primary" : "")}
                style="padding: 3px 9px; font-size: var(--text-xs);"
                onClick=${() => {
                  setIdleOn(true);
                  commitIdle(idleS);
                }}>30s – 60m</button>
            </div>
          </div>
          ${idleOn ? html`
            <div class="row" style="gap: var(--sp-2); flex: 1; min-width: 170px;">
              <input
                class="slider"
                type="range"
                min="30"
                max="3600"
                step="30"
                value=${idleS}
                style=${`--fill:${Math.round(((idleS - 30) / 3570) * 100)}`}
                onInput=${(e) => {
                  draggingIdle.current = true;
                  setIdleS(parseInt(e.target.value, 10));
                }}
                onChange=${() => {
                  draggingIdle.current = false;
                  commitIdle(idleS);
                }} />
              <span class="chip">${fmtDurationSec(idleS)}</span>
            </div>
          ` : html`
            <span style="font-size: var(--text-xs); color: var(--fg-2);">Stays connected until sender disconnects.</span>
          `}
        </div>
      ` : ""}
    </div>
  `;
}

export default function Audio({ api, toast }) {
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

  const [master, setMaster] = useState(80);
  const [balance, setBalance] = useState(0);

  const commitT = useRef(null);
  const dragging = useRef(false);
  const seeded = useRef(false);
  const echoUntil = useRef(0);
  const modeEchoUntil = useRef(0);

  useEffect(() => {
    const stop = api.subscribeState((s) => {
      setState(s);
      const vol = readVolume(s);
      if (!vol) return;
      setActiveProto(vol.active_protocol);
      setProtos(vol.protocols);
      if (Date.now() >= modeEchoUntil.current) {
        setVolMode(vol.mode);
      }
      if (dragging.current) return;
      if (seeded.current && Date.now() < echoUntil.current) return;
      setL(vol.l); setR(vol.r);
      setMuted(vol.muted);
      const [m, b] = lrToGanged(vol.l, vol.r);
      setMaster(m); setBalance(b);
      if (!seeded.current) {
        seeded.current = true;
        setLon(s.channels?.l_on !== false);
        setRon(s.channels?.r_on !== false);
        setStereo(s.channels?.stereo_mono !== "mono");
        if (Math.abs(vol.l - vol.r) > 2) setMode("split");
      }
    });
    return stop;
  }, []);

  async function commitVolume(nextL, nextR, nextMuted) {
    echoUntil.current = Date.now() + 300;
    clearTimeout(commitT.current);
    commitT.current = setTimeout(async () => {
      try { await api.setVolume(nextL, nextR, nextMuted); }
      catch (e) { toast(String(e), "err"); }
    }, 40);
  }
  async function commitChannels(patch) {
    try { await api.setChannels(patch); }
    catch (e) { toast(String(e), "err"); }
  }
  async function changeVolMode(nextMode) {
    modeEchoUntil.current = Date.now() + 400;
    setVolMode(nextMode);
    try {
      await api.setVolumeSettings({ mode: nextMode });
      toast(
        nextMode === "hardware"
          ? "Hardware master mode: apps use independent soft volume"
          : "Software synced mode: master steers active app",
        "ok",
      );
    } catch (e) {
      toast(String(e), "err");
    }
  }

  function onMasterInput(v) {
    dragging.current = true;
    setMaster(v);
    const [nl, nr] = gangedToLR(v, balance);
    setL(nl); setR(nr);
  }
  function onBalanceInput(v) {
    dragging.current = true;
    setBalance(v);
    const [nl, nr] = gangedToLR(master, v);
    setL(nl); setR(nr);
  }
  function onGangedCommit() {
    dragging.current = false;
    commitVolume(l, r, muted);
  }

  function onSplitInput(channel, v) {
    dragging.current = true;
    if (channel === "l") setL(v); else setR(v);
  }
  function onSplitCommit() {
    dragging.current = false;
    commitVolume(l, r, muted);
    const [m, b] = lrToGanged(l, r);
    setMaster(m); setBalance(b);
  }

  function toggleMute() {
    const next = !muted;
    setMuted(next);
    commitVolume(l, r, next);
  }
  function toggleChannel(which) {
    const nlon = which === "l" ? !lon : lon;
    const nron = which === "r" ? !ron : ron;
    setLon(nlon); setRon(nron);
    commitChannels({
      stereo_mono: stereo ? "stereo" : "mono",
      l_on: nlon, r_on: nron,
    });
  }
  function toggleStereo() {
    const next = !stereo;
    setStereo(next);
    commitChannels({
      stereo_mono: next ? "stereo" : "mono",
      l_on: lon, r_on: ron,
    });
  }

  if (!state) return html`<div class="stub">Loading…</div>`;

  const headline = mode === "ganged" ? master : Math.max(l, r);
  const isHw = volMode === "hardware";
  const activeEntry = protos[activeProto];
  const activeProtoPct = typeof activeEntry?.v === "number" ? (activeEntry.muted ? 0 : activeEntry.v) : headline;
  const effectivePct = isHw ? Math.round(((muted ? 0 : headline) * activeProtoPct) / 100) : (muted ? 0 : headline);

  const visibleProtos = PROTO_DEFS.filter((d) => {
    if (d.requiresAirplay && !state.supports_airplay) return false;
    if (d.requiresSpotify && !state.supports_spotify) return false;
    return true;
  });

  const usbEntry = protos.usb;

  return html`
    <h1 class="page__title">Audio</h1>
    <p class="page__subtitle">
      Volume, master behavior, protocol soft volumes, and channel routing.
      ${muted ? html`<strong style="color:var(--warn)"> Muted.</strong>` : ""}
    </p>

    <div class="card">
      <div class="row--between" style="margin-bottom: var(--sp-5)">
        <div>
          <div class="card__title">Master Volume</div>
          <div class="vol-big">
            ${headline}%
            <span class="vol-big__sub">
              L ${l}% · R ${r}%
              ${isHw ? ` · ${activeProto} ${activeProtoPct}% → Out ${effectivePct}%` : ""}
            </span>
          </div>
        </div>
        <div class="row" style="gap: var(--sp-2); flex-wrap: wrap; justify-content: flex-end">
          <div class="pill-group">
            <button class=${"btn" + (mode === "ganged" ? " btn--primary" : "")}
                    onClick=${() => setMode("ganged")}>Ganged</button>
            <button class=${"btn" + (mode === "split" ? " btn--primary" : "")}
                    onClick=${() => setMode("split")}>Split L/R</button>
          </div>
          <button class=${"btn" + (muted ? " btn--danger" : "")} onClick=${toggleMute}>
            ${muted ? "Un-mute" : "Mute"}
          </button>
        </div>
      </div>

      ${mode === "ganged" ? html`
        <div class="field">
          <label class="field__label" for="master">Master</label>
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
          <label class="field__label" for="balance">Balance</label>
          <div class="row" style="gap: var(--sp-3)">
            <input id="balance" class="slider" type="range" min="-100" max="100"
                   value=${balance}
                   style=${`--fill:${(balance + 100) / 2}`}
                   onInput=${(e) => onBalanceInput(parseInt(e.target.value, 10))}
                   onChange=${onGangedCommit} />
            <span class="chip">${balance === 0 ? "centre" : balance > 0 ? `R ${balance}` : `L ${Math.abs(balance)}`}</span>
          </div>
        </div>
      ` : html`
        <div class="field">
          <label class="field__label" for="lvol">Left</label>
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
          <label class="field__label" for="rvol">Right</label>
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
    </div>

    <div class="card">
      <div class="row--between" style="margin-bottom: var(--sp-3); gap: var(--sp-3); flex-wrap: wrap;">
        <div>
          <div class="card__title">Encoder & Master Volume Behavior</div>
          <div class="card__sub">Choose whether Master & rotary encoder sync with the active app or act purely as the master output ceiling.</div>
        </div>
        <div class="pill-group">
          <button
            type="button"
            class=${"btn" + (volMode === "software" ? " btn--primary" : "")}
            onClick=${() => changeVolMode("software")}>Software (Synced)</button>
          <button
            type="button"
            class=${"btn" + (volMode === "hardware" ? " btn--primary" : "")}
            onClick=${() => changeVolMode("hardware")}>Hardware (Master)</button>
        </div>
      </div>
      <p style="color: var(--fg-1); margin: 0; font-size: var(--text-sm);">
        ${isHw
          ? "Hardware Master: Master & encoder steer only the final output ceiling and are accessible only from the Web UI or rotary knob. Each source (Spotify, AirPlay, DLNA, Snapclient, USB) keeps its own independent soft volume."
          : "Software Synced: Master volume merges with and steers the active protocol volume, and client volume changes steer Master."}
      </p>
    </div>

    <div class="card">
      <div class="card__title">Protocol Volumes & Initial Levels</div>
      <p style="color: var(--fg-1); margin-top: var(--sp-2); margin-bottom: var(--sp-3); font-size: var(--text-sm);">
        Live per-protocol soft volume and initial level applied on new streams (for protocols that allow it).
        Set e.g. DLNA to Fixed 100% so it always starts loud even if another source was quiet.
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
          toast=${toast} />
      `)}

      ${state.supports_usb && usbEntry ? html`
        <div style="padding-top: var(--sp-3); border-top: 1px solid var(--line);">
          <div class="row--between" style="margin-bottom: var(--sp-2); gap: var(--sp-2); flex-wrap: wrap;">
            <div class="row" style="gap: var(--sp-2);">
              <strong style="font-size: var(--text-md);">USB Host</strong>
              ${activeProto === "usb" ? html`<span class="chip chip--accent">Active</span>` : ""}
              ${usbEntry.muted ? html`<span class="chip" style="color: var(--warn)">Muted</span>` : ""}
            </div>
            <span style="font-size: var(--text-xs); color: var(--fg-2);">Controlled by USB host (Windows / macOS)</span>
          </div>
          <div class="row" style="gap: var(--sp-3);">
            <input class="slider" type="range" min="0" max="100" disabled
                   value=${usbEntry.v ?? 100}
                   style=${`--fill:${usbEntry.v ?? 100}; opacity: .75;`} />
            <span class="chip">${usbEntry.v ?? 100}%</span>
          </div>
        </div>
      ` : ""}
    </div>

    <div class="card">
      <div class="card__title">Channel routing</div>
      <p style="color: var(--fg-1); margin-top: var(--sp-2)">
        Turn a channel off to route to a single speaker, or sum the signal
        to mono before the per-channel volume so a single subwoofer or mono
        system receives L+R mixed together.
      </p>

      <label class="toggle-row">
        <span class="switch">
          <input type="checkbox" checked=${lon} onChange=${() => toggleChannel("l")} />
          <span class="switch__slider"></span>
        </span>
        <span>
          <span class="toggle-row__label">Left channel output</span>
          <span class="toggle-row__help">Disable to route only Right to both outputs.</span>
        </span>
      </label>

      <label class="toggle-row">
        <span class="switch">
          <input type="checkbox" checked=${ron} onChange=${() => toggleChannel("r")} />
          <span class="switch__slider"></span>
        </span>
        <span>
          <span class="toggle-row__label">Right channel output</span>
          <span class="toggle-row__help">Disable to route only Left to both outputs.</span>
        </span>
      </label>

      <label class="toggle-row">
        <span class="switch">
          <input type="checkbox" checked=${!stereo} onChange=${toggleStereo} />
          <span class="switch__slider"></span>
        </span>
        <span>
          <span class="toggle-row__label">Mono sum (L + R → both outputs)</span>
          <span class="toggle-row__help">
            Useful when only one speaker is connected or for centering a
            mono-recorded source.
          </span>
        </span>
      </label>
    </div>
  `;
}
