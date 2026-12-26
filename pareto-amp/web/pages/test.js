// Audio test bench: signal generators + guided checks (POST /api/test-tone).

import { html, useEffect, useState, useRef } from "/vendor/htm-preact.mjs";
import { t, tParts, useLang } from "/i18n.js";

function clamp(v, lo, hi) {
  return Math.max(lo, Math.min(hi, v));
}

const MODE_COUNT = 11;

/** Presets for guided-test cards (merge with current UI numbers where omitted). */
const GUIDED_TESTS = [
  { id: "channel",  listenCount: 2, wrongCount: 2, patch: { mode: 7, freq_hz: 600, amp_db: -20, pan: 0 } },
  { id: "polarity", listenCount: 2, wrongCount: 2, patch: { mode: 8, freq_hz: 120, amp_db: -16, pan: 0 } },
  { id: "rattle",   listenCount: 2, wrongCount: 1, patch: { mode: 6, freq_hz: 440, amp_db: -12, pan: 0, sweep_lo_hz: 20, sweep_hi_hz: 5000, sweep_s: 30 } },
  { id: "sub",      listenCount: 2, wrongCount: 2, patch: { mode: 6, freq_hz: 440, amp_db: -10, pan: 0, sweep_lo_hz: 20, sweep_hi_hz: 80, sweep_s: 20 } },
  { id: "tweeter",  listenCount: 1, wrongCount: 2, patch: { mode: 0, freq_hz: 8000, amp_db: -30, pan: 0 } },
  { id: "room",     listenCount: 2, wrongCount: 1, patch: { mode: 6, freq_hz: 440, amp_db: -16, pan: 0, sweep_lo_hz: 30, sweep_hi_hz: 200, sweep_s: 60 } },
  { id: "phantom",  listenCount: 1, wrongCount: 2, patch: { mode: 0, freq_hz: 1000, amp_db: -20, pan: 0 } },
  { id: "hiss",     listenCount: 1, wrongCount: 2, patch: { mode: 10, freq_hz: 440, amp_db: -60, pan: 0 } },
  { id: "pinkref",  listenCount: 1, wrongCount: 2, patch: { mode: 5, freq_hz: 440, amp_db: -20, pan: 0 } },
  { id: "imd",      listenCount: 2, wrongCount: 1, patch: { mode: 9, freq_hz: 19000, dual_f2_hz: 20000, amp_db: -12, pan: 0 } },
];

export default function TestTone({ api, toast, navigate }) {
  useLang();
  const [state, setState] = useState(null);
  const [freq, setFreq] = useState(440);
  const [amp, setAmp] = useState(-12);
  const [pan, setPan] = useState(0);
  const [mode, setMode] = useState(0);
  const [sweepS, setSweepS] = useState(10);
  const [sweepLo, setSweepLo] = useState(20);
  const [sweepHi, setSweepHi] = useState(20000);
  const [dualF2, setDualF2] = useState(19000);
  const [guidedRunning, setGuidedRunning] = useState(null);
  const [meters, setMeters] = useState({ pl: -90, pr: -90, rl: -90, rr: -90 });
  const pollRef = useRef(null);
  const applyChain = useRef(Promise.resolve());
  const [metricsNote, setMetricsNote] = useState(null);

  // Seed-once subscription: same rationale as the audio page — the user is
  // editing the test-tone parameters live, so subsequent SSE snapshots
  // would clobber an in-progress slider drag. The first frame populates
  // every `setX` from `state.test_tone`; later frames keep `state.mode`
  // fresh (drives the meter-poll effect below) but leave the editable
  // numeric controls alone.
  useEffect(() => {
    let seeded = false;
    const stop = api.subscribeState((s) => {
      setState(s);
      if (s && s._state_error) return;
      if (seeded) return;
      seeded = true;
      const tt = s.test_tone || {};
      if (tt.freq_hz != null) setFreq(tt.freq_hz);
      if (tt.amp_db != null) setAmp(tt.amp_db);
      if (tt.pan != null) setPan(tt.pan);
      if (tt.mode != null) setMode(clamp(parseInt(String(tt.mode), 10) || 0, 0, 10));
      if (tt.sweep_s != null) setSweepS(tt.sweep_s);
      if (tt.sweep_lo_hz != null) setSweepLo(tt.sweep_lo_hz);
      if (tt.sweep_hi_hz != null) setSweepHi(tt.sweep_hi_hz);
      if (tt.dual_f2_hz != null) setDualF2(tt.dual_f2_hz);
    });
    return stop;
  }, []);

  useEffect(() => {
    if (!state || state.mode !== "test_tone") {
      if (pollRef.current) {
        clearInterval(pollRef.current);
        pollRef.current = null;
      }
      return;
    }
    const tick = async () => {
      try {
        const m = await api.getSystemMetrics();
        if (m && m._unimplemented) {
          setMetricsNote(t("test.metricsUnimpl"));
          return;
        }
        const o = m.audio && m.audio.out;
        if (o) {
          setMetricsNote(null);
          setMeters({
            pl: o.peak_l_db ?? -90,
            pr: o.peak_r_db ?? -90,
            rl: o.rms_l_db ?? -90,
            rr: o.rms_r_db ?? -90,
          });
        }
      } catch (e) {
        setMetricsNote(String(e.message || e));
      }
    };
    tick();
    pollRef.current = setInterval(tick, 200);
    return () => {
      if (pollRef.current) clearInterval(pollRef.current);
      pollRef.current = null;
    };
  }, [state?.mode]);

  function basePatch() {
    return {
      freq_hz: freq,
      amp_db: amp,
      pan,
      mode,
      sweep_s: sweepS,
      sweep_lo_hz: sweepLo,
      sweep_hi_hz: sweepHi,
      dual_f2_hz: dualF2,
    };
  }

  function apply(patch, opts = {}) {
    const run = applyChain.current.then(() => applyNow(patch, opts));
    applyChain.current = run.catch(() => {});
    return run;
  }

  async function applyNow(patch, opts = {}) {
    try {
      const r = await api.setTestTone({ ...basePatch(), ...patch });
      if (r.freq_hz != null) setFreq(r.freq_hz);
      if (r.amp_db != null) setAmp(r.amp_db);
      if (r.pan != null) setPan(r.pan);
      if (r.mode != null) setMode(clamp(parseInt(String(r.mode), 10) || 0, 0, 10));
      if (r.sweep_s != null) setSweepS(r.sweep_s);
      if (r.sweep_lo_hz != null) setSweepLo(r.sweep_lo_hz);
      if (r.sweep_hi_hz != null) setSweepHi(r.sweep_hi_hz);
      if (r.dual_f2_hz != null) setDualF2(r.dual_f2_hz);
      if (!opts.silent) toast(t("test.applied"), "ok", 900);
      return true;
    } catch (e) {
      toast(String(e), "err");
      return false;
    }
  }

  async function runGuided(gt) {
    if (guidedRunning === gt.id) {
      const ok = await apply({ mode: 10, amp_db: -60 }, { silent: true });
      if (ok) {
        setGuidedRunning(null);
        toast(t("test.silenced"), "ok", 1200);
      }
      return;
    }
    const ok = await apply(gt.patch);
    setGuidedRunning(ok ? gt.id : null);
  }

  async function stopAll() {
    const ok = await apply({ mode: 10, amp_db: -60 }, { silent: true });
    if (ok) {
      setGuidedRunning(null);
      toast(t("test.silenced"), "ok", 1200);
    }
  }

  if (state && state._state_error) {
    return html`<div class="stub">${t("shell.stateErr", { err: state._state_error })}</div>`;
  }
  if (!state) return html`<div class="stub">${t("shell.loading")}</div>`;

  const active = state.mode === "test_tone";
  const showFreq = [0, 1, 2, 3, 7, 8, 9].includes(mode);
  const showPan = [0, 1, 2, 3].includes(mode);
  const showSweep = mode === 6;
  const showDual = mode === 9;

  const dbToPct = (db) => clamp(((db + 60) / 60) * 100, 0, 100);

  const nowLabel = active
    ? `${t(`test.m.${mode}`)} · ${Math.round(freq)} Hz · ${amp.toFixed(1)} dB`
    : "—";

  return html`
    <h1 class="page__title">${t("test.title")}</h1>
    <p class="page__subtitle">
      ${tParts("test.subtitle", {
        bench: html`<strong>${t("ov.mode.test")}</strong>`,
        mode: html`<a href="/mode" onClick=${(e) => {
          if (e.defaultPrevented || e.button !== 0 || e.metaKey || e.ctrlKey || e.shiftKey || e.altKey) return;
          e.preventDefault();
          if (navigate) navigate("/mode");
        }}>${t("nav.mode")}</a>`,
      })}
    </p>

    ${!active
      ? html`<div class="banner banner--warn" style="margin-bottom: var(--sp-4)">
          ${tParts("test.notActive", { mode: html`<code>${state.mode || "?"}</code>` })}
        </div>`
      : ""}

    <div
      class="banner banner--warn"
      style="margin-bottom: var(--sp-4); border-left: 3px solid var(--accent-warn, #e8a849)"
    >
      <strong>${t("test.warnStrong")}</strong> ${tParts("test.warnBody", {
        level: html`<strong>−30 dB</strong>`,
      })}
    </div>

    ${active
      ? html`
          <div class="card" style="margin-bottom: var(--sp-4); max-width: 640px">
            <div class="card__title">${t("test.meters.title")}</div>
            <p class="field__hint" style="margin-top: 0; margin-bottom: var(--sp-3)">
              ${t("test.meters.hint")}
            </p>
            <div style="display: grid; grid-template-columns: 1fr 1fr; gap: var(--sp-4)">
              <div>
                <div class="field__label">${t("aud.left")}</div>
                <div style="height: 8px; background: var(--surface-2); border-radius: 4px; overflow: hidden">
                  <div style="width: ${dbToPct(meters.pl)}%; height: 100%; background: var(--accent)"></div>
                </div>
                <div class="field__hint">${t("test.meters.row", { p: meters.pl.toFixed(1), r: meters.rl.toFixed(1) })}</div>
              </div>
              <div>
                <div class="field__label">${t("aud.right")}</div>
                <div style="height: 8px; background: var(--surface-2); border-radius: 4px; overflow: hidden">
                  <div style="width: ${dbToPct(meters.pr)}%; height: 100%; background: var(--accent)"></div>
                </div>
                <div class="field__hint">${t("test.meters.row", { p: meters.pr.toFixed(1), r: meters.rr.toFixed(1) })}</div>
              </div>
            </div>
            ${metricsNote ? html`<div class="field__hint" style="margin-top: var(--sp-2); color: var(--warn)">${metricsNote}</div>` : ""}
            <div class="field__hint" style="margin-top: var(--sp-2)">${t("test.meters.now", { label: nowLabel })}</div>
          </div>
        `
      : ""}

    <div class="card" style="max-width: 720px; margin-bottom: var(--sp-5)">
      <div class="card__title">${t("test.gen.title")}</div>
      <p class="field__hint" style="margin-top: 0">
        ${t("test.gen.hint")}
      </p>

      <div class="field">
        <label class="field__label">${t("test.gen.mode")}</label>
        <select
          class="input"
          disabled=${!active}
          value=${String(mode)}
          onChange=${(e) => {
            const v = clamp(parseInt(e.target.value, 10) || 0, 0, 10);
            setMode(v);
            apply({
              freq_hz: freq,
              amp_db: amp,
              pan,
              mode: v,
              sweep_s: sweepS,
              sweep_lo_hz: sweepLo,
              sweep_hi_hz: sweepHi,
              dual_f2_hz: dualF2,
            });
          }}
        >
          ${Array.from({ length: MODE_COUNT }, (_, i) =>
            html`<option value=${String(i)} title=${t(`test.h.${i}`)}>${i}. ${t(`test.m.${i}`)}</option>`
          )}
        </select>
      </div>
      <p class="field__hint" style="margin-bottom: var(--sp-3)">${t(`test.h.${mode}`)}</p>

      ${showFreq
        ? html`<div class="field">
            <label class="field__label">${t("test.gen.freq")}</label>
            <input
              class="input"
              type="number"
              min="20"
              max="20000"
              step="1"
              disabled=${!active}
              value=${Math.round(freq)}
              onInput=${(e) => setFreq(clamp(parseFloat(e.target.value) || 440, 20, 20000))}
              onBlur=${(e) => {
                const v = clamp(parseFloat(e.target.value) || 440, 20, 20000);
                setFreq(v);
                apply({ freq_hz: v });
              }}
            />
          </div>`
        : ""}

      ${showSweep
        ? html`
            <div class="field">
              <label class="field__label">${t("test.gen.swLo")}</label>
              <input
                class="input"
                type="number"
                min="20"
                max="20000"
                disabled=${!active}
                value=${Math.round(sweepLo)}
                onInput=${(e) => setSweepLo(clamp(parseFloat(e.target.value) || 20, 20, 20000))}
                onBlur=${(e) => {
                  let v = clamp(parseFloat(e.target.value) || 20, 20, 20000);
                  if (v >= sweepHi) v = sweepHi - 10;
                  setSweepLo(v);
                  apply({ sweep_lo_hz: v });
                }}
              />
            </div>
            <div class="field">
              <label class="field__label">${t("test.gen.swHi")}</label>
              <input
                class="input"
                type="number"
                min="20"
                max="20000"
                disabled=${!active}
                value=${Math.round(sweepHi)}
                onInput=${(e) => setSweepHi(clamp(parseFloat(e.target.value) || 20000, 20, 20000))}
                onBlur=${(e) => {
                  let v = clamp(parseFloat(e.target.value) || 20000, 20, 20000);
                  if (v <= sweepLo) v = sweepLo + 10;
                  setSweepHi(v);
                  apply({ sweep_hi_hz: v });
                }}
              />
            </div>
            <div class="field">
              <label class="field__label">${t("test.gen.swDur")}</label>
              <input
                class="input"
                type="number"
                min="1"
                max="60"
                step="1"
                disabled=${!active}
                value=${Math.round(sweepS)}
                onInput=${(e) => setSweepS(clamp(parseFloat(e.target.value) || 10, 1, 60))}
                onBlur=${(e) => {
                  const v = clamp(parseFloat(e.target.value) || 10, 1, 60);
                  setSweepS(v);
                  apply({ sweep_s: v });
                }}
              />
            </div>
          `
        : ""}

      ${showDual
        ? html`<div class="field">
            <label class="field__label">${t("test.gen.dual")}</label>
            <input
              class="input"
              type="number"
              min="20"
              max="20000"
              disabled=${!active}
              value=${Math.round(dualF2)}
              onInput=${(e) => setDualF2(clamp(parseFloat(e.target.value) || 19000, 20, 20000))}
              onBlur=${(e) => {
                const v = clamp(parseFloat(e.target.value) || 19000, 20, 20000);
                setDualF2(v);
                apply({ dual_f2_hz: v });
              }}
            />
          </div>`
        : ""}

      <div class="field">
        <label class="field__label">${t("test.gen.level", { db: amp.toFixed(1) })}</label>
        <input
          class="slider"
          type="range"
          min="-60"
          max="0"
          step="0.5"
          disabled=${!active}
          value=${amp}
          style=${`--fill:${((amp + 60) / 60) * 100}`}
          onInput=${(e) => {
            const v = clamp(parseFloat(e.target.value), -60, 0);
            setAmp(v);
          }}
          onChange=${(e) => {
            const v = clamp(parseFloat(e.target.value), -60, 0);
            setAmp(v);
            apply({ amp_db: v });
          }}
        />
      </div>

      ${showPan
        ? html`<div class="field">
            <label class="field__label">${t("test.gen.pan")}</label>
            <input
              class="slider"
              type="range"
              min="-1"
              max="1"
              step="0.01"
              disabled=${!active}
              value=${pan}
              style=${`--fill:${((pan + 1) / 2) * 100}`}
              onInput=${(e) => {
                const v = clamp(parseFloat(e.target.value), -1, 1);
                setPan(v);
              }}
              onChange=${(e) => {
                const v = clamp(parseFloat(e.target.value), -1, 1);
                setPan(v);
                apply({ pan: v });
              }}
            />
          </div>`
        : ""}
    </div>

    <h2 class="page__title" style="font-size: 1.15rem; margin-bottom: var(--sp-2)">${t("test.guided.title")}</h2>
    <p class="page__subtitle" style="margin-bottom: var(--sp-4)">
      ${t("test.guided.sub")}
    </p>

    <div
      class="grid"
      style="grid-template-columns: repeat(auto-fill, minmax(280px, 1fr)); margin-bottom: 5rem"
    >
      ${GUIDED_TESTS.map(
        (gt) => html`
          <div class="card" style="min-height: 100%">
            <div class="card__title">${t(`test.gt.${gt.id}.t`)}</div>
            <p class="field__hint" style="margin-top: 0"><strong>${t("test.guided.checks")}</strong> ${t(`test.gt.${gt.id}.c`)}</p>
            <p class="field__label" style="margin-bottom: var(--sp-1)">${t("test.guided.listen")}</p>
            <ul style="margin: 0 0 var(--sp-3) 1.1rem; padding: 0; font-size: 0.9rem; line-height: 1.45">
              ${Array.from({ length: gt.listenCount }, (_, idx) => html`<li>${t(`test.gt.${gt.id}.l${idx + 1}`)}</li>`)}
            </ul>
            <p class="field__label" style="margin-bottom: var(--sp-1)">${t("test.guided.wrong")}</p>
            <ul style="margin: 0 0 var(--sp-3) 1.1rem; padding: 0; font-size: 0.9rem; line-height: 1.45">
              ${Array.from({ length: gt.wrongCount }, (_, idx) => html`<li>${t(`test.gt.${gt.id}.w${idx + 1}`)}</li>`)}
            </ul>
            <button
              type="button"
              class="btn ${guidedRunning === gt.id ? "btn--primary" : ""}"
              disabled=${!active}
              onClick=${() => runGuided(gt)}
            >
              ${t(guidedRunning === gt.id ? "test.guided.stop" : "test.guided.run")}
            </button>
          </div>
        `
      )}
    </div>

    <button
      type="button"
      class="btn"
      style="position: fixed; right: 1rem; bottom: 1rem; z-index: 50; box-shadow: 0 4px 14px rgba(0,0,0,0.35)"
      disabled=${!active}
      onClick=${stopAll}
    >
      ${t("test.stopAll")}
    </button>
  `;
}
