// Mode switch page.
//
// Audio sources map to the firmware's AudioSource enum:
//   - bluetooth : Classic BT A2DP sink                       (ordinal 0)
//   - snapclient: Snapcast client, configurable host/port    (ordinal 1)
//   - dlna      : Native UPnP/AV renderer, configurable name (ordinal 2)
//   - usb       : UAC playback gadget (S3 only, supports_usb) (ordinal 4)
//   - airplay   : AirPlay 2 on S3, AirPlay 1 / RAOP on WROVER (ordinal 5)
//   - spotify   : Native Spotify Connect (cspot) receiver      (ordinal 6)
//
// Every card renders a "Select" CTA plus the mode's own inline settings.
// Changing the active mode reboots the device so the firmware can rebuild its
// task graph (BT stack, Snapclient, DLNA, AirPlay, Spotify, test-tone).
//
// Saving a mode's settings (Snapcast host, DLNA name) is independent of
// selecting it — you can pre-configure Snapcast while BT is active, then
// flip to snapclient knowing the target is already set.

import { html, useEffect, useRef, useState } from "/vendor/htm-preact.mjs";
import { IcoHeadphones, IcoCast, IcoTv, IcoFlask, IcoUsb, IcoAirPlay, IcoSpotify } from "/icons.js";
import { MixerRow } from "/components/mixer.js";
import { t, useLang, airplayVer, airplayLabel } from "/i18n.js";

// Static descriptor. `configure()` returns the inline settings subtree for
// each mode so the card renderer stays declarative.
const MODES = [
  {
    id: "bluetooth",
    labelKey: "ov.mode.bt",
    requiresBt: true,
    icon: IcoHeadphones,
    blurbKey: "mode.blurb.bluetooth",
  },
  {
    id: "snapclient",
    labelKey: "ov.mode.snap",
    icon: IcoCast,
    blurbKey: "mode.blurb.snapclient",
  },
  {
    id: "dlna",
    labelKey: "ov.mode.dlna",
    icon: IcoTv,
    blurbKey: "mode.blurb.dlna",
  },
  {
    id: "airplay",
    icon: IcoAirPlay,
    blurbKey: "mode.blurb.airplay",
    requiresAirplay: true,
  },
  {
    id: "spotify",
    labelKey: "ov.mode.spotify",
    icon: IcoSpotify,
    blurbKey: "mode.blurb.spotify",
    requiresSpotify: true,
  },
  {
    id: "usb",
    labelKey: "ov.mode.usb",
    icon: IcoUsb,
    blurbKey: "mode.blurb.usb",
    requiresUsb: true,
  },
  {
    id: "test_tone",
    labelKey: "ov.mode.test",
    icon: IcoFlask,
    blurbKey: "mode.blurb.test_tone",
  },
];

function SnapcastSettings({ state, onSave, onToggleAutoSwitch, api, toast, busy }) {
  const [host, setHost] = useState("");
  const [port, setPort] = useState(1704);
  const [dirty, setDirty] = useState(false);
  const dirtyRef = useRef(false);
  dirtyRef.current = dirty;

  const snapHost = state.snapcast?.host || "";
  const snapPort = state.snapcast?.port ?? 1704;
  useEffect(() => {
    if (dirtyRef.current) return;
    setHost(snapHost);
    setPort(snapPort);
  }, [snapHost, snapPort]);

  return html`
    <div style="margin-top: var(--sp-4); padding-top: var(--sp-4); border-top: 1px solid var(--line)">
      ${(state.supports_airplay || state.supports_spotify)
        ? html`
          <div style="margin-bottom: var(--sp-4); padding-bottom: var(--sp-3); border-bottom: 1px solid var(--line);">
            <div style="display:flex; align-items:center; justify-content:space-between; gap: var(--sp-3); margin-bottom: var(--sp-2);">
              <span class="field__label" style="margin:0">${t("mode.snap.title", { ver: airplayVer(state) })}</span>
              ${state.active_owner
                ? html`<span class=${"pill " + (state.active_owner === "airplay" || state.active_owner === "dlna" || state.active_owner === "spotify" ? "pill--ok" : state.active_owner === "grace" ? "pill--warn" : "")}>
                    ${state.active_owner}
                  </span>`
                : ""}
            </div>
            <label style="display:flex; align-items:center; gap: var(--sp-3);">
              <span class="switch">
                <input
                  type="checkbox"
                  checked=${state.auto_switch !== false}
                  onChange=${(e) => onToggleAutoSwitch && onToggleAutoSwitch(e.target.checked)}
                  disabled=${busy}
                />
                <span class="switch__slider"></span>
              </span>
              <span>${t("mode.snap.takeover", { ver: airplayVer(state) })}</span>
            </label>
            ${state.auto_switch !== false
              ? html`<${MixerRow} state=${state} includeSnap=${false} api=${api} toast=${toast} disabled=${busy} />`
              : ""}
          </div>`
        : ""}
      <div class="field">
        <label class="field__label" for="snap-host">${t("mode.snap.host")}</label>
        <input
          id="snap-host"
          class="input"
          type="text"
          value=${host}
          placeholder=${t("mode.snap.hostPh")}
          onInput=${(e) => { setHost(e.target.value); setDirty(true); }}
          disabled=${busy}
        />
      </div>
      <div class="field">
        <label class="field__label" for="snap-port">${t("mode.snap.port")}</label>
        <input
          id="snap-port"
          class="input"
          type="number"
          min="1" max="65535"
          value=${port}
          onInput=${(e) => { setPort(parseInt(e.target.value, 10) || 1704); setDirty(true); }}
          disabled=${busy}
        />
      </div>
      <button
        class="btn btn--primary"
        disabled=${busy || !dirty || !host}
        onClick=${async () => {
          const ok = await onSave({ host, port });
          if (ok) setDirty(false);
        }}>
        ${t("mode.snap.save")}
      </button>
    </div>
  `;
}

function DlnaSettings({ state, onSave, busy }) {
  const [name, setName] = useState("");
  const [enabled, setEnabled] = useState(false);
  const [dirty, setDirty] = useState(false);
  const dirtyRef = useRef(false);
  dirtyRef.current = dirty;

  const dlnaName = state.dlna?.name || state.device_name || "Pareto Amp";
  const dlnaEnabled = !!state.dlna?.enabled;
  useEffect(() => {
    if (dirtyRef.current) return;
    setName(dlnaName);
    setEnabled(dlnaEnabled);
  }, [dlnaName, dlnaEnabled]);

  return html`
    <div style="margin-top: var(--sp-4); padding-top: var(--sp-4); border-top: 1px solid var(--line)">
      <div class="field">
        <label class="field__label" for="dlna-name">${t("mode.dlna.name")}</label>
        <input
          id="dlna-name"
          class="input"
          type="text"
          maxLength="32"
          value=${name}
          placeholder=${t("mode.dlna.namePh")}
          onInput=${(e) => { setName(e.target.value); setDirty(true); }}
          disabled=${busy}
        />
      </div>
      <label style="display:flex; align-items:center; gap: var(--sp-3); margin: var(--sp-3) 0;">
        <span class="switch">
          <input
            type="checkbox"
            checked=${enabled}
            onChange=${(e) => { setEnabled(e.target.checked); setDirty(true); }}
            disabled=${busy}
          />
          <span class="switch__slider"></span>
        </span>
        <span>${t("mode.dlna.adv")}</span>
      </label>
      <button
        class="btn btn--primary"
        disabled=${busy || !dirty}
        onClick=${async () => {
          const ok = await onSave({ name, enabled });
          if (ok) setDirty(false);
        }}>
        ${t("mode.dlna.save")}
      </button>
    </div>
  `;
}

function UsbSettings({ state, onToggleUsbAutoSwitch, api, toast, busy }) {
  const showPill = state.mode === "usb" && state.usb_auto_switch && state.active_owner;
  return html`
    <div style="margin-top: var(--sp-4); padding-top: var(--sp-4); border-top: 1px solid var(--line)">
      <div style="display:flex; align-items:center; justify-content:space-between; gap: var(--sp-3); margin-bottom: var(--sp-2);">
        <span class="field__label" style="margin:0">${t("mode.usb.title")}</span>
        ${showPill
          ? html`<span class=${"pill " + (state.active_owner === "usb" ? "" : state.active_owner === "grace" ? "pill--warn" : "pill--ok")}>
              ${state.active_owner}
            </span>`
          : ""}
      </div>
      <label style="display:flex; align-items:center; gap: var(--sp-3);">
        <span class="switch">
          <input
            type="checkbox"
            checked=${!!state.usb_auto_switch}
            onChange=${(e) => onToggleUsbAutoSwitch && onToggleUsbAutoSwitch(e.target.checked)}
            disabled=${busy}
          />
          <span class="switch__slider"></span>
        </span>
        <span>${t("mode.usb.keep")}</span>
      </label>
      ${state.usb_auto_switch
        ? html`<${MixerRow} state=${state} includeSnap=${true} api=${api} toast=${toast} disabled=${busy} />`
        : ""}
      <p class="card__sub" style="margin: var(--sp-2) 0 0;">
        ${t("mode.usb.offHint")}
      </p>
    </div>
  `;
}

export default function Mode({ api, toast }) {
  useLang();
  const [state, setState] = useState(null);
  const [busy, setBusy] = useState(false);
  const [apOnly, setApOnly] = useState(false);

  // Push-based subscription replaces the manual `refresh()` after every
  // mutation: the firmware re-publishes the snapshot when stateVersion
  // bumps (which `setMode`, `setSnapcast`, `setDlna`, `setVoiceFeedback`
  // all trigger via markDirty*). One round-trip per mutation, not two.
  useEffect(() => {
    const stop = api.subscribeState((s) => setState(s));
    return stop;
  }, []);

  useEffect(() => {
    let cancelled = false;
    api.getWifiState().then(
      (s) => {
        if (cancelled || !s) return;
        setApOnly(!!(s.ap_only || (s.ap_running && !s.sta_connected)));
      },
      () => {},
    );
    return () => { cancelled = true; };
  }, []);

  const SOURCE_FROM_ORD = ["bluetooth", "snapclient", "dlna", "test_tone", "usb", "airplay", "spotify"];
  const active = state
    ? (state.mode || SOURCE_FROM_ORD[state.source] || "snapclient")
    : null;

  async function select(mode) {
    if (busy || mode === active) return;
    setBusy(true);
    try {
      const r = await api.setMode(mode);
      if (r.reboot) {
        toast(t("mode.rebootToast"), "warn", 6000);
        return;
      }
      toast(t("mode.modeToast", { mode }), "ok");
      return true;
    } catch (e) { toast(String(e), "err"); return false; }
    finally { setBusy(false); }
  }

  async function saveSnapcast({ host, port }) {
    setBusy(true);
    try {
      await api.setSnapcast(host, port);
      toast(t("mode.snap.saved"), "ok");
      return true;
    } catch (e) { toast(String(e), "err"); return false; }
    finally { setBusy(false); }
  }

  async function saveDlna(patch) {
    setBusy(true);
    try {
      await api.setDlna(patch);
      toast(t("mode.dlna.saved"), "ok");
      return true;
    } catch (e) { toast(String(e), "err"); return false; }
    finally { setBusy(false); }
  }

  async function saveVoiceFeedback(enabled) {
    setBusy(true);
    try {
      await api.setVoiceFeedback(enabled);
      toast(t("mode.voice.saved"), "ok");
    } catch (e) { toast(String(e), "err"); }
    finally { setBusy(false); }
  }

  async function toggleAutoSwitch(enabled) {
    setBusy(true);
    try {
      await api.setAutoSwitch(enabled);
      toast(t(enabled ? "ov.snap.asOn" : "ov.snap.asOff"), "ok");
    } catch (e) { toast(String(e), "err"); }
    finally { setBusy(false); }
  }

  async function toggleUsbAutoSwitch(enabled) {
    setBusy(true);
    try {
      const r = await api.setUsbAutoSwitch(enabled);
      if (r.reboot) {
        toast(t("ov.usb.rebootToast"), "warn", 6000);
        return;
      }
      toast(t(enabled ? "ov.usb.onToast" : "mode.usb.onlyToast"), "ok");
    } catch (e) { toast(String(e), "err"); }
    finally { setBusy(false); }
  }

  if (state && state._state_error) {
    return html`<div class="stub">${t("shell.stateErr", { err: state._state_error })}</div>`;
  }
  if (!state) return html`<div class="stub">${t("shell.loading")}</div>`;

  const supportsBt = state.supports_bt !== false;

  return html`
    <h1 class="page__title">${t("mode.title")}</h1>
    <p class="page__subtitle">
      ${t("mode.subtitle", { bt: supportsBt ? t("mode.subtitle.bt") : "" })}
    </p>
    ${apOnly ? html`<p class="banner banner--warn" style="margin-bottom:var(--sp-4)">
      ${t("mode.apWarn")}
    </p>` : ""}

    <div class="card" style="margin-bottom: var(--sp-5); max-width: 520px;">
      <div class="card__title">${t("mode.voice.title")}</div>
      <p style="color: var(--fg-1); margin: var(--sp-3) 0;">
        ${t(supportsBt ? "mode.voice.blurbBt" : "mode.voice.blurbNoBt")}
      </p>
      <label style="display:flex; align-items:center; gap: var(--sp-3);">
        <span class="switch">
          <input
            type="checkbox"
            checked=${!!state.voice_feedback}
            onChange=${(e) => saveVoiceFeedback(e.target.checked)}
            disabled=${busy}
          />
          <span class="switch__slider"></span>
        </span>
        <span>${t("mode.voice.enable")}</span>
      </label>
    </div>

    <div class="grid" style="grid-template-columns: repeat(auto-fit, minmax(320px, 1fr))">
      ${MODES.filter((m) => (!m.requiresBt || supportsBt) && (!m.requiresUsb || state.supports_usb) && (!m.requiresAirplay || state.supports_airplay) && (!m.requiresSpotify || state.supports_spotify)).map((m) => {
        const isActive = active === m.id;
        const label = m.id === "airplay"
          ? airplayLabel(state)
          : (m.labelKey ? t(m.labelKey) : m.label);
        const blurbKey = m.id === "airplay" && airplayVer(state) === 1
          ? "mode.blurb.airplay1"
          : m.blurbKey;
        return html`
          <div key=${m.id} class="card" style=${{
            borderColor: isActive ? "var(--accent)" : "var(--line)",
            boxShadow: isActive ? "0 0 0 1px var(--accent)" : "var(--shadow-1)",
          }}>
            <div style="display:flex; align-items:flex-start; gap: var(--sp-4);">
              <div class=${"mode-card__icon" + (isActive ? " mode-card__icon--active" : "")} aria-hidden="true">
                <${m.icon} />
              </div>
              <div style="flex:1">
                <div class="card__title">${t(isActive ? "mode.activeSource" : "mode.available")}</div>
                <div class="card__value" style="font-size: 20px;">${label}</div>
              </div>
              ${isActive
                ? html`<span class="pill pill--ok" style="align-self:center">${t("common.active")}</span>`
                : ""}
            </div>
            <p style="color: var(--fg-1); margin: var(--sp-3) 0 0;">${t(blurbKey)}</p>
            ${m.id === "spotify"
              ? html`<p class="banner banner--warn" style="margin: var(--sp-3) 0 0;">${t("spotify.accountWarn")}</p>`
              : ""}
            <div style="margin-top: var(--sp-4)">
              <button
                class=${"btn" + (isActive ? "" : " btn--primary")}
                disabled=${busy || isActive}
                onClick=${() => select(m.id)}>
                ${isActive ? t("mode.selected") : t("mode.switchTo", { label })}
              </button>
            </div>
            ${m.id === "snapclient"
              ? html`<${SnapcastSettings} state=${state} onSave=${saveSnapcast} onToggleAutoSwitch=${toggleAutoSwitch} api=${api} toast=${toast} busy=${busy} />`
              : ""}
            ${m.id === "dlna"
              ? html`<${DlnaSettings} state=${state} onSave=${saveDlna} busy=${busy} />`
              : ""}
            ${m.id === "usb"
              ? html`<${UsbSettings} state=${state} onToggleUsbAutoSwitch=${toggleUsbAutoSwitch} api=${api} toast=${toast} busy=${busy} />`
              : ""}
          </div>
        `;
      })}
    </div>
  `;
}
