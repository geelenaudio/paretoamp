// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Geelen Audio contributors
//
// Reset page: granular scope-targeted wipes of persistent memory.
//
// The firmware's `/api/reset` endpoint accepts a single `{scope}` payload
// where `scope` is one of the values exported by the OpenAPI spec
// (wifi / bluetooth / snapcast / dlna / eq / audio / factory). WiFi, BT,
// and factory scopes force a reboot; the rest take effect live.
//
// UX guardrails:
//   - Every reset requires a two-step click: the initial "Reset" button
//     turns the whole row red and swaps in a "Confirm" primary button.
//     Clicking anywhere else on the page cancels the confirm state.
//   - Scopes that force a reboot surface that fact in both the blurb and
//     the post-reset toast so the user isn't surprised when the device
//     disappears for ~15 s.
//   - Scopes are grouped by impact: Connectivity, Audio state, Danger
//     zone — with a tone stripe on each row (accent / warn / err) so the
//     page reads as a menu instead of a stack of identical cards.

import { html, useEffect, useState } from "/vendor/htm-preact.mjs";
import {
  IcoWifi, IcoHeadphones, IcoCast, IcoTv, IcoSliders, IcoKnob, IcoWarn, IcoRefresh,
} from "/icons.js";
import { t, useLang } from "/i18n.js";

// Grouped definitions. `tone` drives the left stripe + icon colour, `icon` is
// a stroke SVG from icons.js, `reboot` controls the warning text.
const SECTIONS = [
  {
    id: "connectivity",
    titleKey: "rst.sec.conn",
    scopes: [
      { id: "wifi", labelKey: "rst.wifi.l", blurbKey: "rst.wifi.b", tone: "warn", icon: IcoWifi, reboot: true },
      { id: "bluetooth", labelKey: "rst.bt.l", blurbKey: "rst.bt.b", tone: "warn", icon: IcoHeadphones, reboot: true },
      { id: "snapcast", labelKey: "rst.snap.l", blurbKey: "rst.snap.b", tone: "ok", icon: IcoCast, reboot: false },
      { id: "dlna", labelKey: "rst.dlna.l", blurbKey: "rst.dlna.b", tone: "ok", icon: IcoTv, reboot: false },
    ],
  },
  {
    id: "audio",
    titleKey: "rst.sec.audio",
    scopes: [
      { id: "eq", labelKey: "rst.eq.l", blurbKey: "rst.eq.b", tone: "ok", icon: IcoSliders, reboot: false },
      { id: "audio", labelKey: "rst.audio.l", blurbKey: "rst.audio.b", tone: "ok", icon: IcoKnob, reboot: false },
    ],
  },
];

const FACTORY = {
  id: "factory",
  labelKey: "rst.factory.l",
  tone: "danger",
  icon: IcoWarn,
  reboot: true,
  blurbKey: "rst.factory.bBt",
};

function ResetRow({ api, toast, scope }) {
  const [confirming, setConfirming] = useState(false);
  const [busy, setBusy] = useState(false);

  useEffect(() => {
    if (!confirming) return;
    const off = (e) => {
      if (!e.target.closest(`[data-reset-scope="${scope.id}"]`)) setConfirming(false);
    };
    document.addEventListener("click", off, true);
    return () => document.removeEventListener("click", off, true);
  }, [confirming, scope.id]);

  const label = t(scope.labelKey);

  async function doIt() {
    setBusy(true);
    try {
      const r = await api.reset(scope.id);
      if (r.reboot) {
        toast(t("rst.toastReboot", { label }), "warn", 5000);
      } else {
        toast(t("rst.toastOk", { label }), "ok");
      }
      setConfirming(false);
    } catch (e) {
      toast(String(e), "err");
    } finally {
      setBusy(false);
    }
  }

  const klass = "reset-row" + (confirming ? " is-confirming" : "");

  return html`
    <div class=${klass} data-tone=${scope.tone} data-reset-scope=${scope.id}>
      <div class="reset-row__icon" aria-hidden="true"><${scope.icon} /></div>
      <div>
        <div class="reset-row__title">${label}</div>
        <p class="reset-row__blurb">${t(scope.blurbKey)}</p>
        ${scope.reboot
          ? html`<div class="reset-row__note"><${IcoRefresh} /> ${t("rst.rebootNote")}</div>`
          : ""}
      </div>
      <div class="reset-row__actions">
        ${confirming
          ? html`
            <button class="btn" disabled=${busy} onClick=${() => setConfirming(false)}>${t("common.cancel")}</button>
            <button class="btn btn--danger" disabled=${busy} onClick=${doIt}
                    style="background: var(--err); color: var(--accent-ink); border-color: var(--err);">
              ${busy ? "…" : t("rst.confirmBtn", { label: label.toLowerCase() })}
            </button>`
          : html`
            <button class="btn btn--danger" onClick=${() => setConfirming(true)}>
              ${t("rst.resetBtn")}
            </button>`}
      </div>
    </div>
  `;
}

export default function Reset({ api, toast }) {
  useLang();
  const [supportsBt, setSupportsBt] = useState(false);

  useEffect(() => {
    return api.subscribeState((s) => {
      if (s && !s._state_error) setSupportsBt(s.supports_bt !== false);
    });
  }, []);

  const factoryScope = supportsBt
    ? FACTORY
    : {
        ...FACTORY,
        blurbKey: "rst.factory.bNoBt",
      };

  return html`
    <h1 class="page__title">${t("rst.title")}</h1>
    <p class="page__subtitle">
      ${t("rst.sub")}
    </p>

    ${SECTIONS.map((section) => html`
      <h2 class="section-title">${t(section.titleKey)}</h2>
      ${section.scopes
        .filter((s) => supportsBt || s.id !== "bluetooth")
        .map((s) => html`
          <${ResetRow} key=${s.id} api=${api} toast=${toast} scope=${s} />
        `)}
    `)}

    <h2 class="section-title section-title--danger">${t("rst.sec.danger")}</h2>
    <${ResetRow} api=${api} toast=${toast} scope=${factoryScope} />
  `;
}
