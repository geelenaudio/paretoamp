// SPA entry point. Boots the router, mounts the shell, and lazy-loads the
// per-route page module on navigation. The page module default-exports a
// Preact component that receives `{ api }` as props; it may render anything.

import { html, render, useEffect, useState } from "/vendor/htm-preact.mjs";
import { startRouter, onRouteChange, currentRoute, navigate } from "/router.js";
import { api } from "/api.js";
import { t, tParts, useLang, setLang, LANGS } from "/i18n.js";
import {
  IcoHome, IcoMode, IcoKnob, IcoNote, IcoFlask, IcoWifi,
  IcoRefresh, IcoLogs, IcoInfo, IcoSun, IcoMoon,
} from "/icons.js";

// Static registry: (hash path) -> (labelKey, icon, loader). Loader is a callable
// returning Promise<{ default: Component }>. Each page lives in its own file so
// the SPA ships a small shell and streams per-page chunks as the user clicks.
function pageLoader(file) {
  return (attempt = 0) => import(attempt ? `${file}?r=${attempt}` : file);
}

const ROUTES = [
  { path: "/",         labelKey: "nav.overview", icon: IcoHome,    loader: pageLoader("/pages/overview.js") },
  { path: "/mode",     labelKey: "nav.mode",     icon: IcoMode,    loader: pageLoader("/pages/mode.js") },
  { path: "/audio",    labelKey: "nav.audio",    icon: IcoKnob,    loader: pageLoader("/pages/audio.js") },
  { path: "/dsp",      labelKey: "nav.dsp",      icon: IcoNote,    loader: pageLoader("/pages/dsp.js") },
  { path: "/test",     labelKey: "nav.test",     icon: IcoFlask,   loader: pageLoader("/pages/test.js") },
  { path: "/wifi",     labelKey: "nav.wifi",     icon: IcoWifi,    loader: pageLoader("/pages/wifi.js") },
  { path: "/reset",    labelKey: "nav.reset",    icon: IcoRefresh, loader: pageLoader("/pages/reset.js") },
  { path: "/logs",     labelKey: "nav.logs",     icon: IcoLogs,    loader: pageLoader("/pages/logs.js") },
  { path: "/about",    labelKey: "nav.about",    icon: IcoInfo,    loader: pageLoader("/pages/about.js") },
];

// Toast bus: page code imports `toast()` from here and gets a quick transient
// notification. Implemented as a global so every page can poke it without
// threading callbacks.
const toastSubs = new Set();
export function toast(message, kind = "ok", ttl_ms = 2600) {
  const entry = { id: Math.random().toString(36).slice(2), message, kind };
  toastSubs.forEach((fn) => fn({ type: "add", entry }));
  setTimeout(() => {
    toastSubs.forEach((fn) => fn({ type: "remove", id: entry.id }));
  }, ttl_ms);
}
window.__geelenToast = toast; // handy for browser-console debugging

function Toasts() {
  const [items, setItems] = useState([]);
  useEffect(() => {
    const sub = (ev) => {
      setItems((prev) => {
        if (ev.type === "add") return [...prev, ev.entry];
        if (ev.type === "remove") return prev.filter((x) => x.id !== ev.id);
        return prev;
      });
    };
    toastSubs.add(sub);
    return () => toastSubs.delete(sub);
  }, []);
  return html`<div class="toasts" aria-live="polite" aria-relevant="additions">${items.map(
    (item) => html`<div key=${item.id} class="toast toast--${item.kind}" role="status">${item.message}</div>`,
  )}</div>`;
}

// Header theme toggle. Source of truth lives on `<html data-theme>` (set by the
// pre-paint script in index.html). Click flips it, persists to localStorage so
// the choice survives reloads, and re-renders the button's own icon.
function ThemeToggle() {
  const [theme, setThemeState] = useState(
    () => document.documentElement.dataset.theme || "dark",
  );
  useEffect(() => {
    document.documentElement.dataset.theme = theme;
    try { localStorage.setItem("ga-theme", theme); } catch { /* ignore */ }
  }, [theme]);
  const next = theme === "dark" ? "light" : "dark";
  const title = t("shell.themeTitle", { theme: t(`shell.theme.${next}`) });
  return html`<button
    type="button"
    class="icon-btn"
    title=${title}
    aria-label=${title}
    onClick=${() => setThemeState(next)}>
    ${theme === "dark" ? html`<${IcoSun} />` : html`<${IcoMoon} />`}
  </button>`;
}

function LangSelect({ lang }) {
  const title = t("shell.langTitle");
  return html`<select
    class="lang-select"
    title=${title}
    aria-label=${title}
    value=${lang}
    onChange=${(e) => { void setLang(e.target.value); }}>
    ${LANGS.map((item) => html`<option key=${item.id} value=${item.id}>${item.native}</option>`)}
  </select>`;
}

// Render nav items as real <a href> anchors so the native affordances
// (tooltip on hover, right-click → "Open in new tab", cmd/ctrl-click,
// screen-reader semantics) all keep working. Plain left-clicks without
// modifiers are intercepted and routed client-side via pushState; we
// only swallow the default when we're sure we're handling it ourselves.
function Nav({ active }) {
  function onNavClick(ev, path) {
    if (ev.defaultPrevented) return;
    if (ev.button !== 0) return;
    if (ev.metaKey || ev.ctrlKey || ev.shiftKey || ev.altKey) return;
    ev.preventDefault();
    navigate(path);
  }
  return html`<nav class="shell__nav" aria-label=${t("shell.nav")}>
    ${ROUTES.map(
      (r) => html`<a
        key=${r.path}
        href=${r.path}
        class=${"nav-item" + (active === r.path ? " nav-item--active" : "")}
        aria-label=${t(r.labelKey)}
        aria-current=${active === r.path ? "page" : undefined}
        onClick=${(e) => onNavClick(e, r.path)}>
        <span class="nav-item__icon"><${r.icon} /></span>
        <span class="nav-item__label">${t(r.labelKey)}</span>
      </a>`,
    )}
  </nav>`;
}

function App() {
  const lang = useLang();
  const [route, setRoute] = useState(currentRoute());
  const [Page, setPage] = useState(null);
  const [loadError, setLoadError] = useState(null);
  const [apOnly, setApOnly] = useState(false);
  const [apSsid, setApSsid] = useState("Geelen-Audio");
  const [deviceName, setDeviceName] = useState("Pareto Amp");

  useEffect(() => onRouteChange(setRoute), []);
  useEffect(() => {
    startRouter();
  }, []);
  useEffect(() => {
    // Keep one EventSource for the whole tab so volume (and the rest of
    // state) stays current on every route, including pages that do not
    // subscribe themselves.
    return api.subscribeState((s) => {
      const name = (s && s.device_name) || "Pareto Amp";
      setDeviceName(name);
      document.title = name;
    });
  }, []);
  useEffect(() => {
    let cancelled = false;
    async function refreshWifi() {
      try {
        const s = await api.getWifiState();
        if (cancelled || !s) return;
        setApOnly(!!(s.ap_only || (s.ap_running && !s.sta_connected)));
        if (s.ap_ssid) setApSsid(s.ap_ssid);
      } catch { /* banner stays at last known value */ }
    }
    refreshWifi();
    const id = setInterval(refreshWifi, 4000);
    return () => { cancelled = true; clearInterval(id); };
  }, []);

  useEffect(() => {
    setLoadError(null);
    setPage(null);
    const entry = ROUTES.find((r) => r.path === route);
    if (!entry) { setLoadError("shell.noPage"); return; }
    let cancelled = false;
    (async () => {
      let lastErr = null;
      for (let attempt = 0; attempt < 3; attempt++) {
        try {
          const m = await entry.loader(attempt);
          if (!cancelled) setPage(() => m.default);
          return;
        } catch (err) {
          lastErr = err;
          await new Promise((resolve) => setTimeout(resolve, 300 * (attempt + 1)));
        }
      }
      if (!cancelled) setLoadError(String(lastErr));
    })();
    return () => { cancelled = true; };
  }, [route]);

  const body = loadError
    ? html`<div class="card" style="border-color: var(--err)">
        <h2 class="page__title">${t("shell.loadErr")}</h2>
        <p class="page__subtitle">${loadError === "shell.noPage" ? t("shell.noPage") : loadError}</p>
      </div>`
    : Page
      ? html`<${Page} api=${api} toast=${toast} navigate=${navigate} lang=${lang} />`
      : html`<div class="stub">${t("shell.loading")}</div>`;

  return html`
    <div class="shell">
      <div class="shell__brand">
        <div class="shell__brand-mark">
          <img src="/logo/geelen_audio.svg" alt="" width="72" height="42" />
        </div>
        <span class="shell__brand-text">${deviceName}</span>
      </div>
      <header class="shell__header">
        <div class="shell__header-title">${t("shell.title")}</div>
        <div class="shell__header-actions">
          <${LangSelect} lang=${lang} />
          <${ThemeToggle} />
        </div>
      </header>
      <${Nav} active=${route} />
      <main class="shell__main">
        ${apOnly ? html`<div class="banner banner--warn" style="margin-bottom:var(--sp-4)">
          <strong>${t("shell.apTitle")}</strong>${" "}
          ${tParts("shell.apBody", {
            wifi: html`<a href="/wifi" onClick=${(e) => { e.preventDefault(); navigate("/wifi"); }}>Wi-Fi</a>`,
            url: html`<span style="font-family:var(--font-mono)">http://192.168.4.1/</span>`,
            ssid: apSsid,
          })}
        </div>` : ""}
        ${body}
      </main>
      <${Toasts} />
    </div>
  `;
}

render(html`<${App} />`, document.getElementById("app"));
