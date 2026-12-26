// Shared AudioArbitrator mixer protocol toggles (used in Overview and Mode pages).
import { html } from "/vendor/htm-preact.mjs";
import { t, useLang, airplayLabel } from "/i18n.js";

export function MixerRow({ state, includeSnap, api, toast, disabled = false }) {
  useLang();
  const mix = state.mixer || { airplay: true, dlna: true, spotify: true, snapclient: true };
  const items = [];
  if (includeSnap) items.push({ key: "snapclient", label: "Snapcast" });
  if (state.supports_airplay) items.push({ key: "airplay", label: airplayLabel(state) });
  items.push({ key: "dlna", label: "DLNA" });
  if (state.supports_spotify) items.push({ key: "spotify", label: "Spotify" });

  async function toggle(key) {
    if (disabled) return;
    const nextVal = !(mix[key] !== false);
    const patch = {
      airplay: mix.airplay !== false,
      dlna: mix.dlna !== false,
      spotify: mix.spotify !== false,
      snapclient: mix.snapclient !== false,
      [key]: nextVal,
    };
    try {
      await api.setMixer(patch);
      toast && toast(t("mixer.updated", { key, state: t(nextVal ? "mixer.on" : "mixer.off") }), "ok");
    } catch (e) {
      toast && toast(String(e), "err");
    }
  }

  return html`
    <div style="margin-top: var(--sp-3); padding-top: var(--sp-3); border-top: 1px dashed var(--line);">
      <div class="card__sub" style="margin-bottom: var(--sp-2);">${t("mixer.label")}</div>
      <div style="display:flex; flex-wrap:wrap; gap: var(--sp-2);">
        ${items.map((it) => {
          const on = mix[it.key] !== false;
          return html`
            <button
              type="button"
              disabled=${disabled}
              class=${"chip " + (on ? "chip--accent" : "")}
              style=${"cursor:pointer; padding:6px 12px;" + (on ? "" : "opacity:.55;")}
              onClick=${() => toggle(it.key)}>
              ${on ? "● " : "○ "}${it.label}
            </button>`;
        })}
      </div>
    </div>`;
}
