// Wi-Fi page: change credentials from the SPA.
//
// On mount this page fires off two requests in parallel:
//   - /api/wifi/state  — current STA SSID/IP/RSSI + AP fallback flag, used
//     for the status header.
//   - /api/wifi/scan   — list of nearby SSIDs, used to populate the dropdown.
//
// Submitting the form first POSTs JSON to /api/wifi/validate, then
// /api/wifi/commit. On success the page shows a short reboot countdown
// and redirects to the new STA address (or mDNS on Windows).
//
// The Settings card at the bottom hosts power-user knobs (Wi-Fi power-save
// and fallback auto-reconnect). It subscribes to the SSE state stream
// rather than polling so a flip from another tab is reflected immediately.

import { html, useEffect, useState } from "/vendor/htm-preact.mjs";
import { t, tParts, useLang } from "/i18n.js";

// Wi-Fi power-save options. `value` matches the firmware's wire format
// (POST /api/wifi/power-save accepts these strings); `label` is what the
// user sees in the segmented control.
const WIFI_PS_OPTIONS = [
  { value: "none",      labelKey: "wifi.ps.none", hintKey: "wifi.ps.noneHint" },
  { value: "min_modem", labelKey: "wifi.ps.min",  hintKey: "wifi.ps.minHint" },
  { value: "max_modem", labelKey: "wifi.ps.max",  hintKey: "wifi.ps.maxHint" },
];

function rssiPct(rssi) {
  if (rssi == null) return 0;
  const p = ((rssi + 90) / 60) * 100;
  return Math.max(0, Math.min(100, Math.round(p)));
}

function authLabel(a) {
  // Order matches enum wifi_auth_mode_t in esp_wifi_types.h.
  const map = ["open", "WEP", "WPA", "WPA2", "WPA/WPA2", "Enterprise", "WPA3", "WPA2/WPA3", "WAPI"];
  return map[a] || "unknown";
}

function normHostname(v) {
  return (v || "").toLowerCase().replace(/[^a-z0-9-]/g, "").slice(0, 31);
}

function isHostnameValid(v) {
  return /^[a-z0-9](?:[a-z0-9-]{0,29}[a-z0-9])?$/.test(v || "");
}

export default function Wifi({ api, toast }) {
  useLang();
  const [state, setState] = useState(null);
  const [scan, setScan] = useState(null);
  const [scanErr, setScanErr] = useState(null);
  const [scanning, setScanning] = useState(false);
  const [ssid, setSsid] = useState("");
  const [manual, setManual] = useState(false);
  const [pass, setPass] = useState("");
  const [hostname, setHostname] = useState("");
  const [deviceName, setDeviceName] = useState("");
  const [slaveName, setSlaveName] = useState(true);
  const [snapHost, setSnapHost] = useState("");
  const [usbAutoSwitch, setUsbAutoSwitch] = useState(true);
  const [supportsUsb, setSupportsUsb] = useState(true);
  const [busy, setBusy] = useState(false);
  const [validating, setValidating] = useState(false);
  const [countdown, setCountdown] = useState(null);
  const [redirectUrl, setRedirectUrl] = useState("");
  // Settings card — Wi-Fi power-save selector. Mirrors `state.wifi.power_save`
  // from /api/state. `psBusy` gates the buttons during the POST round-trip
  // so a fast double-tap doesn't fire two requests.
  const [ps, setPs] = useState(null);
  const [psBusy, setPsBusy] = useState(false);
  const [apReconn, setApReconn] = useState(true);
  const [apReconnBusy, setApReconnBusy] = useState(false);

  useEffect(() => {
    let cancelled = false;
    api.getWifiState().then(
      (s) => {
        if (cancelled) return;
        setState(s);
        if (s && !s._err) {
          const hn = normHostname(s.hostname || "geelen-audio") || "geelen-audio";
          const dn = (s.device_name || "").trim();
          const slaved = !(s.hostname_custom && dn && dn.toLowerCase() !== hn);
          setHostname(hn);
          setSlaveName(slaved);
          setDeviceName(slaved ? hn : (dn || hn));
          setSnapHost(
            s.snapcast_host
              ? s.snapcast_host + (s.snapcast_port && s.snapcast_port !== 1704 ? `:${s.snapcast_port}` : "")
              : "",
          );
          const hasUsb = s.supports_usb !== false;
          setSupportsUsb(hasUsb);
          setUsbAutoSwitch(
            hasUsb
              ? ((s.usb_auto_switch !== undefined && !s.ap_only) ? !!s.usb_auto_switch : true)
              : false,
          );
        }
      },
      () => { if (!cancelled) setState({ _err: true }); },
    );
    return () => { cancelled = true; };
  }, []);

  // Subscribe to the SSE device-state stream for the power-save value so
  // a flip from another tab / curl reflects here instantly. We keep the
  // one-shot getWifiState() above for the live STA status block (RSSI,
  // IP, AP fallback) which is not part of the persisted state snapshot.
  useEffect(() => {
    const stop = api.subscribeState((s) => {
      const next = s && s.wifi && s.wifi.power_save;
      if (next) setPs(next);
      if (s && s.wifi && typeof s.wifi.ap_auto_reconnect === "boolean") {
        setApReconn(s.wifi.ap_auto_reconnect);
      }
    });
    return stop;
  }, []);

  async function onToggleApReconn(next) {
    if (apReconnBusy) return;
    setApReconnBusy(true);
    const prev = apReconn;
    setApReconn(next);
    try {
      await api.setWifiAutoReconnect(next);
      toast && toast(t("wifi.apReconnSaved"), "ok");
    } catch (e) {
      setApReconn(prev);
      toast && toast(t("wifi.apReconnFail", { msg: e.message || e }), "err", 5000);
    } finally {
      setApReconnBusy(false);
    }
  }

  async function onChangePs(next) {
    if (psBusy || next === ps) return;
    setPsBusy(true);
    const prev = ps;
    setPs(next); // optimistic — SSE will reaffirm
    try {
      await api.setWifiPowerSave(next);
      toast && toast(t("wifi.psSaved"), "ok");
    } catch (e) {
      setPs(prev);
      toast && toast(t("wifi.psFail", { msg: e.message || e }), "err", 5000);
    } finally {
      setPsBusy(false);
    }
  }

  async function rescan() {
    if (validating || busy) return;
    setScanning(true);
    setScanErr(null);
    try {
      const r = await api.getWifiScan();
      const list = (r && r.networks) || [];
      setScan(list);
      if (!ssid && list.length) setSsid(list[0].ssid);
    } catch (e) {
      setScanErr(String(e));
      setScan([]);
    } finally {
      setScanning(false);
    }
  }
  useEffect(() => { rescan(); }, []);

  async function onSubmit(ev) {
    ev.preventDefault();
    if (busy || validating) return;
    const target = manual ? ssid.trim() : ssid;
    if (!target) {
      toast && toast(t("wifi.pickErr"), "err");
      return;
    }
    const effHost = normHostname(hostname || "geelen-audio");
    if (!isHostnameValid(effHost)) {
      toast && toast(t("wifi.hostErr"), "err");
      return;
    }
    const effName = slaveName ? effHost : ((deviceName || "").trim() || effHost);
    // Blank password on the current STA network means "keep the saved PSK".
    // Firmware now requires keep_password for that refill; a typed password
    // must not send the flag. A different SSID with a blank password is a
    // new/open network, not a keep.
    const keepPassword = pass === ""
      && !!(state && !state.ap_only && state.ssid && target === state.ssid);
    setValidating(true);
    let startedCountdown = false;
    try {
      const r = await api.validateWifi(target, pass, keepPassword);
      if (!r || !r.ok) {
        const reason = (r && r.reason) || "FAIL";
        const detail = (r && r.detail) ? ` — ${r.detail}` : "";
        toast && toast(`${reason}${detail}`, "err", 6000);
        return;
      }
      toast && toast(t("wifi.valOk"), "ok", 4000);
      setBusy(true);
      const payload = {
        hostname: effHost,
        device_name: effName,
        snapcast_host: snapHost.trim(),
      };
      if (supportsUsb) payload.usb_auto_switch = !!usbAutoSwitch;
      const c = await api.commitWifi(payload);
      const isWin = /Windows/i.test(navigator.userAgent || "");
      const mdnsUrl = (c && c.redirect_url) || `http://${effHost}.local/`;
      const ipUrl = (c && c.ip_url) || (r && r.ip ? `http://${r.ip}/` : "");
      const url = (!isWin && ipUrl) ? ipUrl : mdnsUrl;
      setRedirectUrl(url);
      startedCountdown = true;
      setCountdown(8);
    } catch (e) {
      toast && toast(t("wifi.valFail", { msg: e.message || e }), "err", 5000);
    } finally {
      setValidating(false);
      if (!startedCountdown) setBusy(false);
    }
  }

  // Reboot countdown + auto-redirect (mDNS on Windows, probed STA IP elsewhere).
  useEffect(() => {
    if (countdown == null) return;
    const targetUrl = redirectUrl || `http://${normHostname(hostname || "geelen-audio") || "geelen-audio"}.local/`;
    if (countdown <= 0) {
      window.location.href = targetUrl;
      return;
    }
    if (countdown <= 4) {
      const ctrl = typeof AbortController !== "undefined" ? new AbortController() : null;
      const to = ctrl ? setTimeout(() => ctrl.abort(), 900) : null;
      fetch(`${targetUrl}api/status`, { mode: "no-cors", cache: "no-store", signal: ctrl ? ctrl.signal : undefined })
        .then(() => { if (to) clearTimeout(to); window.location.href = targetUrl; })
        .catch(() => { if (to) clearTimeout(to); });
    }
    const t = setTimeout(() => setCountdown((n) => (n == null ? null : n - 1)), 1000);
    return () => clearTimeout(t);
  }, [countdown, redirectUrl]);

  if (countdown != null) {
    const url = redirectUrl || `http://${normHostname(hostname || "geelen-audio") || "geelen-audio"}.local/`;
    async function copyAddress() {
      try {
        await navigator.clipboard.writeText(url);
        toast && toast(t("wifi.copied", { url }), "ok");
      } catch {
        toast && toast(t("log.clipErr"), "err");
      }
    }
    return html`
      <h1 class="page__title">${t("wifi.rebotTitle")}</h1>
      <p class="page__subtitle">${t("wifi.rebotSub", { ssid: ssid || t("wifi.yourNet") })}</p>
      <div class="card" style="text-align:center;padding:32px">
        <div style="font-size:42px;font-weight:600;font-family:var(--font-mono)">${Math.max(0, countdown)}</div>
        <div class="page__subtitle">
          ${t("wifi.redir")} <a href=${url} style="color:var(--accent)">${url}</a>…
        </div>
        <button type="button" class="btn" style="margin-top:12px" onClick=${copyAddress}>
          ${t("wifi.copy")}
        </button>
        <p class="page__subtitle" style="margin-top:16px">
          ${t("wifi.apHint")}
        </p>
      </div>
    `;
  }

  return html`
    <h1 class="page__title">${t("wifi.title")}</h1>
    <p class="page__subtitle">${t("wifi.sub")}</p>

    <div class="card" style="margin-bottom:var(--sp-4)">
      <div class="card__title">${t("wifi.status")}</div>
      ${!state
        ? html`<div class="page__subtitle">${t("shell.loading")}</div>`
        : state._err
          ? html`<div class="page__subtitle">${t("wifi.readErr")}</div>`
          : html`
            <dl class="kv" style="margin-top:var(--sp-3)">
              <dt>${t("wifi.mode")}</dt>
              <dd>
                ${state.ap_only
                  ? html`<span class="pill pill--warn">${t("wifi.setupAp")}</span>`
                  : state.sta_connected
                    ? html`<span class="pill pill--ok">${t("wifi.joined", { ssid: state.ssid || t("wifi.network") })}</span>`
                    : html`<span class="pill pill--err">${t("common.disconnected")}</span>`}
              </dd>
              ${state.sta_connected ? html`
                <dt>${t("wifi.ssid")}</dt><dd style="font-family:var(--font-mono)">${state.ssid || "—"}</dd>
                <dt>${t("wifi.ip")}</dt><dd style="font-family:var(--font-mono)">${state.ip || "—"}</dd>
                <dt>${t("wifi.rssi")}</dt><dd>${state.rssi} dBm (${rssiPct(state.rssi)}%)</dd>
              ` : ""}
              ${state.ap_only ? html`
                <dt>${t("wifi.hsSsid")}</dt><dd style="font-family:var(--font-mono)">${state.ap_ssid || "Geelen-Audio"}</dd>
                <dt>${t("wifi.hsIp")}</dt><dd style="font-family:var(--font-mono)">${state.ap_ip || "192.168.4.1"}</dd>
              ` : ""}
            </dl>`}
    </div>

    <form class="card" onSubmit=${onSubmit}>
      <div class="card__title" style="display:flex;justify-content:space-between;align-items:center">
        <span>${t("wifi.connect")}</span>
        <button type="button" class="btn btn--ghost" onClick=${rescan} disabled=${scanning || validating || busy}>
          ${t(scanning ? "wifi.scanning" : "wifi.rescan")}
        </button>
      </div>

      <label style="display:block;margin-top:var(--sp-3)" for="wifi-ssid">
        <div class="page__subtitle" style="margin-bottom:4px">${t("wifi.netLabel")}</div>
        ${manual
          ? html`<input
              id="wifi-ssid"
              type="text"
              value=${ssid}
              onInput=${(e) => setSsid(e.target.value)}
              placeholder=${t("wifi.ssidPh")}
              autocomplete="off"
              style="width:100%" />`
          : html`<select
              id="wifi-ssid"
              value=${ssid}
              onChange=${(e) => setSsid(e.target.value)}
              style="width:100%">
              ${(scan || []).map((n) => html`
                <option value=${n.ssid}>
                  ${n.ssid} — ${n.rssi} dBm · ${t("ov.ch")} ${n.channel} · ${authLabel(n.auth)}
                </option>
              `)}
              ${!scan || scan.length === 0
                ? html`<option value="">${t(scanning ? "wifi.scanning" : "wifi.noNets")}</option>`
                : ""}
            </select>`}
        <div style="margin-top:6px">
          <button type="button" class="btn btn--ghost" onClick=${() => setManual((m) => !m)}>
            ${t(manual ? "wifi.pickList" : "wifi.typeManual")}
          </button>
        </div>
        ${scanErr ? html`<div class="page__subtitle" style="color:var(--err);margin-top:4px">${scanErr}</div>` : ""}
      </label>

      <label style="display:block;margin-top:var(--sp-3)" for="wifi-pass">
        <div class="page__subtitle" style="margin-bottom:4px">${t("wifi.pass")}</div>
        <input
          id="wifi-pass"
          type="password"
          value=${pass}
          onInput=${(e) => setPass(e.target.value)}
          autocomplete="new-password"
          placeholder=${t(state && state.sta_connected ? "wifi.passKeep" : "wifi.passPh")}
          style="width:100%" />
      </label>

      <label style="display:block;margin-top:var(--sp-3)" for="wifi-host">
        <div class="page__subtitle" style="margin-bottom:4px">
          ${t("wifi.hostname")} <span style="opacity:.75">${hostname ? `(${hostname}.local/)` : ""}</span>
        </div>
        <input
          id="wifi-host"
          type="text"
          maxlength="31"
          value=${hostname}
          onInput=${(e) => {
            const hn = normHostname(e.target.value);
            setHostname(hn);
            if (slaveName) setDeviceName(hn || "geelen-audio");
          }}
          placeholder=${t("wifi.hostPh")}
          style="width:100%" />
      </label>

      <label style="display:flex;align-items:center;gap:var(--sp-3);margin-top:var(--sp-3);cursor:pointer" for="wifi-slave">
        <span class="switch">
          <input
            id="wifi-slave"
            type="checkbox"
            checked=${slaveName}
            onChange=${(e) => {
              const on = e.target.checked;
              setSlaveName(on);
              if (on) setDeviceName(hostname || "geelen-audio");
            }} />
          <span class="switch__slider"></span>
        </span>
        <span>${t("wifi.slaveName")}</span>
      </label>

      <label style="display:block;margin-top:var(--sp-3)" for="wifi-dname">
        <div class="page__subtitle" style="margin-bottom:4px">${t("wifi.friendlyName")}</div>
        <input
          id="wifi-dname"
          type="text"
          maxlength="31"
          value=${slaveName ? (hostname || "geelen-audio") : deviceName}
          readOnly=${slaveName}
          onInput=${(e) => setDeviceName(e.target.value)}
          placeholder="Pareto Amp"
          style=${"width:100%" + (slaveName ? ";opacity:0.7" : "")} />
      </label>

      <label style="display:block;margin-top:var(--sp-3)" for="wifi-snap">
        <div class="page__subtitle" style="margin-bottom:4px">${t("wifi.snap")} <span style="opacity:.75">${t("wifi.snapOpt")}</span></div>
        <input
          id="wifi-snap"
          type="text"
          maxlength="63"
          value=${snapHost}
          onInput=${(e) => setSnapHost(e.target.value)}
          placeholder="192.168.0.152"
          style="width:100%" />
      </label>

      ${supportsUsb ? html`
        <label style="display:flex;align-items:center;gap:var(--sp-3);margin-top:var(--sp-3);cursor:pointer" for="wifi-usb-asw">
          <span class="switch">
            <input
              id="wifi-usb-asw"
              type="checkbox"
              checked=${usbAutoSwitch}
              onChange=${(e) => setUsbAutoSwitch(e.target.checked)} />
            <span class="switch__slider"></span>
          </span>
          <span>${t("wifi.usbAuto")}</span>
        </label>
      ` : ""}

      <div style="margin-top:var(--sp-4);display:flex;gap:8px;align-items:center">
        <button type="submit" class="btn btn--primary" disabled=${busy || validating}>
          ${t(validating ? "wifi.checking" : busy ? "wifi.saving" : "wifi.valSave")}
        </button>
        <span class="page__subtitle">${t("wifi.valHint")}</span>
      </div>
    </form>

    <div class="card" style="margin-top:var(--sp-4)">
      <div class="card__title">${t("wifi.settings")}</div>

      <div style="margin-top:var(--sp-3)">
        <div class="page__subtitle" style="margin-bottom:6px">
          ${t("wifi.ps")}
        </div>
        <div role="radiogroup"
             aria-label=${t("wifi.ps")}
             style="display:flex;gap:6px;flex-wrap:wrap">
          ${WIFI_PS_OPTIONS.map((opt) => {
            const active = ps === opt.value;
            return html`<button
              type="button"
              role="radio"
              aria-checked=${active}
              class=${"btn " + (active ? "btn--primary" : "btn--ghost")}
              disabled=${psBusy || ps == null}
              title=${t(opt.hintKey)}
              onClick=${() => onChangePs(opt.value)}>
              ${t(opt.labelKey)}
            </button>`;
          })}
        </div>
        <div class="page__subtitle" style="margin-top:8px">
          ${ps == null
            ? t("wifi.psLoad")
            : ((WIFI_PS_OPTIONS.find((o) => o.value === ps) || {}).hintKey ? t(WIFI_PS_OPTIONS.find((o) => o.value === ps).hintKey) : "")}
        </div>
        <div class="page__subtitle" style="margin-top:6px">
          ${tParts("wifi.psNote", { def: html`<strong>${t("wifi.ps.none")}</strong>` })}
        </div>
      </div>

      <div style="margin-top:var(--sp-4);padding-top:var(--sp-3);border-top:1px solid var(--line)">
        <label style="display:flex;align-items:center;gap:var(--sp-3);cursor:pointer" for="wifi-ap-reconn">
          <span class="switch">
            <input
              id="wifi-ap-reconn"
              type="checkbox"
              checked=${apReconn}
              disabled=${apReconnBusy}
              onChange=${(e) => onToggleApReconn(e.target.checked)} />
            <span class="switch__slider"></span>
          </span>
          <span>${t("wifi.apReconn")}</span>
        </label>
        <div class="page__subtitle" style="margin-top:6px">
          ${t("wifi.apReconnHint")}
        </div>
      </div>
    </div>
  `;
}
