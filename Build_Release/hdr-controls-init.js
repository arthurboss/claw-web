// Live controls for the WebGPU backend's HDR boost and glow.
// Shows nothing when the SDL/WebGL fallback is active.
import { createHdrControls } from './hdr-controls.js';

const KEYS = ['strength', 'threshold', 'saturation', 'enabled', 'bloom', 'text'];

const STORE_KEY = 'clawHdrParams';
// Bumped when the glow default changes, so a previously saved glow value gives way to the new default.
const GLOW_REV = 2;

function waitForBackend() {
  return new Promise((resolve) => {
    const tick = () => {
      const m = window.Module;
      if (m && m._GetJSHdrParam) {
        const v = m._GetJSHdrParam(0);
        if (!Number.isNaN(v)) return resolve(m);
      }
      setTimeout(tick, 500);
    };
    tick();
  });
}

waitForBackend().then((m) => {
  const params = {};
  KEYS.forEach((k, i) => { params[k] = m._GetJSHdrParam(i); });
  params.enabled = params.enabled > 0.5;
  if (!(params.text >= 1)) params.text = 1.3;
  const apply = () => m._OnJSHdrParams(params.strength, params.threshold, params.saturation, params.enabled ? 1 : 0, params.bloom, params.text);
  // Persist user adjustments; explicit URL overrides (?hdr=, ?bloom=...) win over saved values.
  const urlOverride = [...new URLSearchParams(location.search).keys()].some((k) => /^(hdr(?!ui)|bloom)/.test(k));
  const push = () => {
    apply();
    try { localStorage.setItem(STORE_KEY, JSON.stringify({ ...params, glowRev: GLOW_REV })); } catch (e) { /* storage unavailable */ }
  };
  if (!urlOverride) {
    try {
      const saved = JSON.parse(localStorage.getItem(STORE_KEY) || 'null');
      if (saved) {
        KEYS.forEach((k) => {
          if (k === 'text' && !(saved[k] >= 1)) return;  // older saves used a 0-1 scale
          if (k === 'enabled') { if (typeof saved[k] === 'boolean') params[k] = saved[k]; }
          else if (k === 'bloom') { if (saved.glowRev === GLOW_REV && Number.isFinite(saved[k])) params[k] = Math.min(saved[k], 0.2); }
          else if (Number.isFinite(saved[k])) params[k] = saved[k];
        });
        apply();
      }
    } catch (e) { /* ignore corrupt saved value */ }
  }
  // No 'enabled' here: reset restores the tuning and leaves HDR on or off as the user set it.
  const defaults = { strength: 2.0, threshold: 0.05, saturation: 1.15, bloom: 0.08, text: 1.3 };
  const ui = createHdrControls(document.getElementById('gameContainer') || document.body, params, push, defaults);
  ui.setStatus('WebGPU HDR: boost + glow');

});
