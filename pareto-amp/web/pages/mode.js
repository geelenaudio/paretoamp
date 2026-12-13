// Mode switch page.
//
// Audio sources map to the firmware's AudioSource enum:
//   - bluetooth : Classic BT A2DP sink                       (ordinal 0)
//   - snapclient: Snapcast client, configurable host/port    (ordinal 1)
//   - dlna      : Native UPnP/AV renderer, configurable name (ordinal 2)
//   - usb       : UAC playback gadget (S3 only, supports_usb) (ordinal 4)
//   - airplay   : Native AirPlay 1 (RAOP) receiver           (ordinal 5)
//   - spotify   : Native Spotify Connect (cspot) receiver      (ordinal 6)
//
// Every card renders a "Select" CTA plus the mode's own inline settings.
// Changing the active mode reboots the device so the firmware can rebuild its
// task graph (BT stack, Snapclient, DLNA, AirPlay, Spotify, test-tone).
//
// Saving a mode's settings (Snapcast host, DLNA name) is independent of
// selecting it — you can pre-configure Snapcast while BT is active, then
// flip to snapclient knowing the target is already set.

import { html, useEffect, useState } from "/vendor/htm-preact.mjs";
import { IcoHeadphones, IcoCast, IcoTv, IcoFlask, IcoUsb, IcoAirPlay, IcoSpotify } from "/icons.js";
import { MixerRow } from "/components/mixer.js";

// Static descriptor. `configure()` returns the inline settings subtree for
// each mode so the card renderer stays declarative.
const MODES = [
  {
    id: "bluetooth",
    label: "Bluetooth",
    requiresBt: true,
    icon: IcoHeadphones,
    blurb:
      "Pair your phone, laptop, or tablet directly. Best when you're the " +
      "only listener and don't need multi-room sync.",
  },
  {
    id: "snapclient",
    label: "Snapcast",
    icon: IcoCast,
    blurb:
      "Join a Snapcast server for sample-accurate multi-room audio. Works " +
      "great with Mopidy, Home Assistant, Spotifyd, and shairport-sync.",
  },
  {
    id: "dlna",
    label: "DLNA renderer",
    icon: IcoTv,
    blurb:
      "Appear as a UPnP/AV MediaRenderer on the LAN. Control from BubbleUPnP, " +
      "VLC, Kodi, or the native app of most NAS/streaming services.",
  },
  {
    id: "airplay",
    label: "AirPlay 2",
    icon: IcoAirPlay,
    blurb:
      "Standalone AirPlay 2 receiver with PTP multi-room sync and video lip-sync. " +
      "Stream AAC or lossless ALAC directly from Apple devices without Snapserver.",
    requiresAirplay: true,
  },
  {
    id: "spotify",
    label: "Spotify Connect",
    icon: IcoSpotify,
    blurb:
      "Standalone Spotify Connect receiver using Zeroconf LAN discovery. " +
      "Control playback and volume directly from the Spotify app.",
    requiresSpotify: true,
  },
  {
    id: "usb",
    label: "USB audio",
    icon: IcoUsb,
    blurb:
      "Appear as a USB sound card on a computer. Playback only, through the " +
      "on-device EQ. ESP32-S3 boards with native USB; not the WROVER UART jack.",
    requiresUsb: true,
  },
  {
    id: "test_tone",
    label: "Test bench",
    icon: IcoFlask,
    blurb:
      "Built-in sine generator through the full DSP chain. Use for room checks " +
      "and wiring verification. Adjust frequency and level on the Test page after boot.",
  },
];

function SnapcastSettings({ state, onSave, onToggleAutoSwitch, api, toast, busy }) {
  const [host, setHost] = useState("");
  const [port, setPort] = useState(1704);
  const [dirty, setDirty] = useState(false);

  useEffect(() => {
    setHost(state.snapcast?.host || "");
    setPort(state.snapcast?.port ?? 1704);
    setDirty(false);
  }, [state]);

  return html`
    <div style="margin-top: var(--sp-4); padding-top: var(--sp-4); border-top: 1px solid var(--line)">
      ${(state.supports_airplay || state.supports_spotify)
        ? html`
          <div style="margin-bottom: var(--sp-4); padding-bottom: var(--sp-3); border-bottom: 1px solid var(--line);">
            <div style="display:flex; align-items:center; justify-content:space-between; gap: var(--sp-3); margin-bottom: var(--sp-2);">
              <span class="field__label" style="margin:0">Auto-switch (AirPlay 2, DLNA & Spotify)</span>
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
              <span>Take over in-place from Snapcast without rebooting</span>
            </label>
            ${state.auto_switch !== false
              ? html`<${MixerRow} state=${state} includeSnap=${false} api=${api} toast=${toast} disabled=${busy} />`
              : ""}
          </div>`
        : ""}
      <div class="field">
        <label class="field__label" for="snap-host">Server host</label>
        <input
          id="snap-host"
          class="input"
          type="text"
          value=${host}
          placeholder="snapserver.local or 10.0.80.34"
          onInput=${(e) => { setHost(e.target.value); setDirty(true); }}
          disabled=${busy}
        />
      </div>
      <div class="field">
        <label class="field__label" for="snap-port">Port</label>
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
        onClick=${() => onSave({ host, port })}>
        Save Snapcast settings
      </button>
    </div>
  `;
}

function DlnaSettings({ state, onSave, busy }) {
  const [name, setName] = useState("");
  const [enabled, setEnabled] = useState(false);
  const [dirty, setDirty] = useState(false);

  useEffect(() => {
    setName(state.dlna?.name || state.device_name || "Pareto Amp");
    setEnabled(!!state.dlna?.enabled);
    setDirty(false);
  }, [state]);

  return html`
    <div style="margin-top: var(--sp-4); padding-top: var(--sp-4); border-top: 1px solid var(--line)">
      <div class="field">
        <label class="field__label" for="dlna-name">Friendly name (shown on the network)</label>
        <input
          id="dlna-name"
          class="input"
          type="text"
          maxLength="32"
          value=${name}
          placeholder="Living Room Amp"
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
        <span>Advertise as a renderer when this mode is active</span>
      </label>
      <button
        class="btn btn--primary"
        disabled=${busy || !dirty}
        onClick=${() => onSave({ name, enabled })}>
        Save DLNA settings
      </button>
    </div>
  `;
}

function UsbSettings({ state, onToggleUsbAutoSwitch, api, toast, busy }) {
  const showPill = state.mode === "usb" && state.usb_auto_switch && state.active_owner;
  return html`
    <div style="margin-top: var(--sp-4); padding-top: var(--sp-4); border-top: 1px solid var(--line)">
      <div style="display:flex; align-items:center; justify-content:space-between; gap: var(--sp-3); margin-bottom: var(--sp-2);">
        <span class="field__label" style="margin:0">USB + Auto-Switch</span>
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
        <span>Keep USB soundcard active by default; mute USB when Snapcast, AirPlay 2, DLNA, or Spotify plays</span>
      </label>
      ${state.usb_auto_switch
        ? html`<${MixerRow} state=${state} includeSnap=${true} api=${api} toast=${toast} disabled=${busy} />`
        : ""}
      <p class="card__sub" style="margin: var(--sp-2) 0 0;">
        When off: USB soundcard-only mode. Snapcast stays connected when enabled so it overrides immediately on audio.
      </p>
    </div>
  `;
}

export default function Mode({ api, toast }) {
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

  const active = state ? (state.mode || (state.source === 0 ? "bluetooth" : "snapclient")) : null;

  async function select(mode) {
    if (busy || mode === active) return;
    setBusy(true);
    try {
      const r = await api.setMode(mode);
      if (r.reboot) {
        toast("Rebooting to switch source. Reconnect in ~15 s.", "warn", 6000);
        return;
      }
      toast(`Mode: ${mode}`, "ok");
    } catch (e) { toast(String(e), "err"); }
    finally { setBusy(false); }
  }

  async function saveSnapcast({ host, port }) {
    setBusy(true);
    try {
      await api.setSnapcast(host, port);
      toast("Snapcast settings saved", "ok");
    } catch (e) { toast(String(e), "err"); }
    finally { setBusy(false); }
  }

  async function saveDlna(patch) {
    setBusy(true);
    try {
      await api.setDlna(patch);
      toast("DLNA settings saved", "ok");
    } catch (e) { toast(String(e), "err"); }
    finally { setBusy(false); }
  }

  async function saveVoiceFeedback(enabled) {
    setBusy(true);
    try {
      await api.setVoiceFeedback(enabled);
      toast("Voice feedback saved", "ok");
    } catch (e) { toast(String(e), "err"); }
    finally { setBusy(false); }
  }

  async function toggleAutoSwitch(enabled) {
    setBusy(true);
    try {
      await api.setAutoSwitch(enabled);
      toast(enabled ? "Auto-switch enabled" : "Auto-switch disabled", "ok");
    } catch (e) { toast(String(e), "err"); }
    finally { setBusy(false); }
  }

  async function toggleUsbAutoSwitch(enabled) {
    setBusy(true);
    try {
      const r = await api.setUsbAutoSwitch(enabled);
      if (r.reboot) {
        toast("Rebooting to apply USB mode…", "warn", 6000);
        return;
      }
      toast(enabled ? "USB + Auto-Switch enabled" : "USB soundcard-only mode selected", "ok");
    } catch (e) { toast(String(e), "err"); }
    finally { setBusy(false); }
  }

  if (!state) return html`<div class="stub">Loading…</div>`;

  const supportsBt = state.supports_bt !== false;

  return html`
    <h1 class="page__title">Mode</h1>
    <p class="page__subtitle">
      Pick which source drives the amplifier. Any mode change reboots the device
      so the firmware can start or stop ${supportsBt ? "Bluetooth, " : ""}Snapclient, DLNA, AirPlay, USB, or the test generator.
    </p>
    ${apOnly ? html`<p class="banner banner--warn" style="margin-bottom:var(--sp-4)">
      Setup hotspot only — Snapcast to a home-LAN server and DLNA from a phone on
      home Wi-Fi cannot reach this device until it joins that network.
    </p>` : ""}

    <div class="card" style="margin-bottom: var(--sp-5); max-width: 520px;">
      <div class="card__title">Voice feedback</div>
      <p style="color: var(--fg-1); margin: var(--sp-3) 0;">
        Short spoken cues from built-in clips (${supportsBt
          ? "Wi-Fi and input mode at boot; Bluetooth connected and pairing while in BT mode"
          : "Wi-Fi and input mode at boot"}).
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
        <span>Enable voice prompts</span>
      </label>
    </div>

    <div class="grid" style="grid-template-columns: repeat(auto-fit, minmax(320px, 1fr))">
      ${MODES.filter((m) => (!m.requiresBt || supportsBt) && (!m.requiresUsb || state.supports_usb) && (!m.requiresAirplay || state.supports_airplay) && (!m.requiresSpotify || state.supports_spotify)).map((m) => {
        const isActive = active === m.id;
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
                <div class="card__title">${isActive ? "Active source" : "Available"}</div>
                <div class="card__value" style="font-size: 20px;">${m.label}</div>
              </div>
              ${isActive
                ? html`<span class="pill pill--ok" style="align-self:center">active</span>`
                : ""}
            </div>
            <p style="color: var(--fg-1); margin: var(--sp-3) 0 0;">${m.blurb}</p>
            <div style="margin-top: var(--sp-4)">
              <button
                class=${"btn" + (isActive ? "" : " btn--primary")}
                disabled=${busy || isActive}
                onClick=${() => select(m.id)}>
                ${isActive ? "Selected" : "Switch to " + m.label}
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
