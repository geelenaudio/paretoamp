// SPDX-License-Identifier: GPL-3.0-or-later
// Lightweight runtime i18n store with Preact hook.
// Catalogs live in /locales/<lang>.js so the SPA boot path stays small
// enough for the device HTTP server to send inline.

import { useEffect, useState } from "/vendor/htm-preact.mjs";

const STORAGE_KEY = "ga-lang";

export const LANGS = [
  { id: "en", native: "English" },
  { id: "pl", native: "Polski" },
  { id: "ja", native: "日本語" },
  { id: "de", native: "Deutsch" },
  { id: "fr", native: "Français" },
  { id: "es", native: "Español" },
  { id: "it", native: "Italiano" },
  { id: "nl", native: "Nederlands" },
  { id: "zh", native: "中文" },
];

const LANG_IDS = new Set(LANGS.map((item) => item.id));

export function normalizeLang(tag) {
  if (!tag) return "";
  const lower = String(tag).toLowerCase().replace(/_/g, "-");
  if (LANG_IDS.has(lower)) return lower;
  const base = lower.split("-")[0];
  if (base === "zh") return "zh";
  return LANG_IDS.has(base) ? base : "";
}

export function detectBrowserLang() {
  const tags = [];
  try {
    if (navigator.languages && navigator.languages.length) tags.push(...navigator.languages);
    if (navigator.language) tags.push(navigator.language);
  } catch { /* ignore */ }
  for (const tag of tags) {
    const hit = normalizeLang(tag);
    if (hit) return hit;
  }
  return "en";
}

function readInitialLang() {
  try {
    const saved = localStorage.getItem(STORAGE_KEY);
    if (LANG_IDS.has(saved)) return saved;
  } catch { /* ignore */ }
  const docLang = normalizeLang(document.documentElement.lang);
  if (docLang) return docLang;
  return detectBrowserLang();
}

let currentLang = readInitialLang();
document.documentElement.lang = currentLang;

const catalogs = Object.create(null);
const subs = new Set();

function sleep(ms) {
  return new Promise((resolve) => setTimeout(resolve, ms));
}

async function importCatalog(lang, attempt) {
  const url = attempt ? `/locales/${lang}.js?r=${attempt}` : `/locales/${lang}.js`;
  const mod = await import(url);
  if (!mod || typeof mod.default !== "object" || !mod.default) {
    throw new Error(`empty catalog ${lang}`);
  }
  return mod.default;
}

async function loadCatalog(lang) {
  let lastErr = null;
  for (let attempt = 0; attempt < 4; attempt++) {
    try {
      return await importCatalog(lang, attempt);
    } catch (err) {
      lastErr = err;
      await sleep(250 * (attempt + 1));
    }
  }
  throw lastErr || new Error(`catalog ${lang} failed`);
}

async function ensureCatalog(lang) {
  if (catalogs[lang]) return catalogs[lang];
  catalogs[lang] = await loadCatalog(lang);
  return catalogs[lang];
}

export function getLang() {
  return currentLang;
}

export async function setLang(next) {
  const val = LANG_IDS.has(next) ? next : "en";
  if (val === currentLang && catalogs[val]) return;
  try {
    await ensureCatalog(val);
  } catch {
    if (val !== "en") {
      try { await ensureCatalog("en"); } catch { /* keep previous catalog */ }
    }
    if (!catalogs[val] && !catalogs.en && !catalogs[currentLang]) return;
  }
  currentLang = catalogs[val] ? val : (catalogs.en ? "en" : currentLang);
  document.documentElement.lang = currentLang;
  try { localStorage.setItem(STORAGE_KEY, currentLang); } catch { /* ignore */ }
  subs.forEach((fn) => fn(currentLang));
}

export function useLang() {
  const [lang, setState] = useState(currentLang);
  useEffect(() => {
    const sub = (v) => setState(v);
    subs.add(sub);
    return () => subs.delete(sub);
  }, []);
  return lang;
}

try {
  await ensureCatalog(currentLang);
} catch {
  if (currentLang !== "en") {
    currentLang = "en";
    document.documentElement.lang = currentLang;
    try { await ensureCatalog("en"); } catch { /* t() falls back to keys */ }
  }
}

export function t(key, vars) {
  const table = catalogs[currentLang] || catalogs.en || {};
  let str = table[key] || (catalogs.en && catalogs.en[key]) || key;
  if (vars) {
    str = str.replace(/\{(\w+)\}/g, (_, k) => (vars[k] != null ? String(vars[k]) : ""));
  }
  return str;
}

// Split a translated sentence on {placeholders} so callers can inject
// links or emphasis without breaking word order in other languages.
export function tParts(key, vars) {
  const str = t(key);
  const out = [];
  const re = /\{(\w+)\}/g;
  let last = 0;
  let match;
  while ((match = re.exec(str))) {
    if (match.index > last) out.push(str.slice(last, match.index));
    const value = vars ? vars[match[1]] : "";
    out.push(value != null ? value : "");
    last = match.index + match[0].length;
  }
  if (last < str.length) out.push(str.slice(last));
  return out;
}

export function airplayVer(state) {
  return Number(state && state.airplay_version) === 1 ? 1 : 2;
}

export function airplayLabel(state) {
  return t("ov.mode.airplay", { ver: airplayVer(state) });
}
