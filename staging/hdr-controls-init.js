// Opt-in (?hdrui) live controls for the WebGPU backend's HDR boost and glow.
// Shows nothing when the SDL/WebGL fallback is active.
import { createHdrControls } from './hdr-controls.js';

const KEYS = ['strength', 'threshold', 'saturation', 'enabled', 'bloom', 'text'];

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
  const push = () => m._OnJSHdrParams(params.strength, params.threshold, params.saturation, params.enabled ? 1 : 0, params.bloom, params.text);
  const isAndroid = /Android/i.test(navigator.userAgent || '');
  const defaults = { strength: 2.0, threshold: 0.25, saturation: 1.15, enabled: true, bloom: isAndroid ? 0.3 : 0.5, text: 0.4 };
  const ui = createHdrControls(document.getElementById('gameContainer') || document.body, params, push, defaults);
  ui.setStatus('WebGPU HDR: boost + glow');
});
