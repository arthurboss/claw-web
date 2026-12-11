// HDR controls panel for the WebGPU backend (opt-in via ?hdrui, Shift+H toggles HDR).
// No external dependencies. Usage:
//   import { createHdrControls } from './hdr-controls.js';
//   const ui = createHdrControls(document.body, params, onChange);
//   ui.setStatus('ok');

const STYLE_ID = 'hdr-ui-ui-style';
const OPEN_KEY = 'clawHdrPanelOpen';

const CSS = `
.hdr-ui-panel {
  position: absolute;
  bottom: 6px;
  left: 6px;
  z-index: 2147483000;
  box-sizing: border-box;
  padding: 6px 8px;
  border-radius: 4px;
  background: rgba(16, 16, 20, 0.75);
  color: #e8e8e8;
  font: 11px/1.35 ui-monospace, Menlo, Consolas, monospace;
  user-select: none;
}
.hdr-ui-panel * { box-sizing: border-box; }
.hdr-ui-head {
  display: flex;
  justify-content: space-between;
  align-items: center;
  gap: 8px;
  margin-bottom: 4px;
}
.hdr-ui-title { font-weight: bold; }
.hdr-ui-btn {
  font: inherit;
  color: inherit;
  background: rgba(255, 255, 255, 0.12);
  border: 1px solid rgba(255, 255, 255, 0.25);
  border-radius: 3px;
  padding: 0 6px;
  cursor: pointer;
}
.hdr-ui-row {
  display: flex;
  align-items: center;
  gap: 6px;
  margin: 3px 0;
}
.hdr-ui-row > span.hdr-ui-name { flex: 0 0 72px; }
.hdr-ui-row input[type=range] { flex: 1; min-width: 90px; margin: 0; }
.hdr-ui-row input[type=checkbox] { margin: 0; }
.hdr-ui-val {
  flex: 0 0 40px;
  text-align: right;
  font-variant-numeric: tabular-nums;
}
.hdr-ui-status {
  margin-top: 5px;
  max-width: 260px;
  white-space: pre-wrap;
  color: #9fe6c8;
}
.hdr-ui-body { min-width: 194px; }
.hdr-ui-body[hidden], .hdr-ui-btn[hidden] { display: none; }
.hdr-ui-panel.hdr-ui-collapsed .hdr-ui-head { margin-bottom: 0; }
`;

// Pointer, mouse, touch and click events stop at the panel so the game
// (bubble-phase listeners on window/document/canvas) does not see them.
const BLOCKED_EVENTS = [
  'pointerdown', 'pointerup', 'pointermove', 'pointercancel',
  'mousedown', 'mouseup', 'mousemove',
  'touchstart', 'touchend', 'touchmove',
  'click', 'dblclick', 'contextmenu', 'wheel',
];

const SLIDERS = [
  { key: 'strength', label: 'strength', min: 0, max: 6, step: 0.1, decimals: 1 },
  { key: 'threshold', label: 'threshold', min: 0, max: 0.95, step: 0.01, decimals: 2 },
  { key: 'saturation', label: 'saturation', min: 0.8, max: 1.6, step: 0.01, decimals: 2 },
  { key: 'bloom', label: 'glow', min: 0, max: 0.2, step: 0.01, decimals: 2 },
  { key: 'text', label: 'text peak', min: 1, max: 3, step: 0.05, decimals: 2 },
];

function injectStyles() {
  if (document.getElementById(STYLE_ID)) return;
  const style = document.createElement('style');
  style.id = STYLE_ID;
  style.textContent = CSS;
  document.head.appendChild(style);
}

function el(tag, className, text) {
  const node = document.createElement(tag);
  if (className) node.className = className;
  if (text !== undefined) node.textContent = text;
  return node;
}

export function createHdrControls(parentElement, params, onChange, defaults) {
  injectStyles();

  // The panel is absolutely positioned, so the parent must be a containing block.
  if (getComputedStyle(parentElement).position === 'static') {
    parentElement.style.position = 'relative';
  }

  const panel = el('div', 'hdr-ui-panel');

  // Header with collapse button.
  const head = el('div', 'hdr-ui-head');
  const title = el('span', 'hdr-ui-title', 'HDR');
  const collapseBtn = el('button', 'hdr-ui-btn', '-');
  collapseBtn.type = 'button';
  collapseBtn.title = 'Collapse / expand';
  const resetBtn = el('button', 'hdr-ui-btn', 'reset');
  resetBtn.type = 'button';
  resetBtn.title = 'Restore default HDR settings';
  head.append(title, resetBtn, collapseBtn);

  const body = el('div', 'hdr-ui-body');

  // HDR on/off checkbox.
  const enabledRow = el('label', 'hdr-ui-row');
  const enabledBox = document.createElement('input');
  enabledBox.type = 'checkbox';
  enabledRow.append(enabledBox, document.createTextNode(' HDR (Shift+H)'));
  body.appendChild(enabledRow);

  // Sliders.
  const sliderEntries = SLIDERS.map((cfg) => {
    const row = el('div', 'hdr-ui-row');
    const name = el('span', 'hdr-ui-name', cfg.label);
    const input = document.createElement('input');
    input.type = 'range';
    input.min = String(cfg.min);
    input.max = String(cfg.max);
    input.step = String(cfg.step);
    const value = el('span', 'hdr-ui-val');
    row.append(name, input, value);
    body.appendChild(row);
    return { cfg, input, value };
  });

  // Status line.
  const status = el('div', 'hdr-ui-status');
  body.appendChild(status);

  panel.append(head, body);
  parentElement.appendChild(panel);

  // Keep pointer/mouse/touch/click events from reaching the game.
  for (const type of BLOCKED_EVENTS) {
    panel.addEventListener(type, (e) => e.stopPropagation(), { passive: true });
  }

  // Reflect params into the controls.
  function formatValue(cfg) {
    return Number(params[cfg.key]).toFixed(cfg.decimals);
  }

  function syncControls() {
    enabledBox.checked = !!params.enabled;
    for (const entry of sliderEntries) {
      entry.input.value = String(params[entry.cfg.key]);
      entry.value.textContent = formatValue(entry.cfg);
    }
  }

  // Checkbox change: update params, notify, drop focus so game keys keep working.
  enabledBox.addEventListener('change', () => {
    params.enabled = enabledBox.checked;
    onChange();
    enabledBox.blur();
  });

  // Slider drag: update params and value label live, notify on every step.
  // On release ('change') drop focus so arrow keys go back to the game.
  for (const entry of sliderEntries) {
    entry.input.addEventListener('input', () => {
      params[entry.cfg.key] = parseFloat(entry.input.value);
      entry.value.textContent = formatValue(entry.cfg);
      onChange();
    });
    entry.input.addEventListener('change', () => {
      entry.input.blur();
    });
  }

  // Reset: restore the defaults, refresh the controls, notify.
  resetBtn.addEventListener('click', () => {
    Object.assign(params, defaults);
    syncControls();
    onChange();
    resetBtn.blur();
  });

  // Collapse / expand. Collapsed until the user opens it; the choice is remembered.
  function setOpen(open) {
    body.hidden = !open;
    resetBtn.hidden = !open || !defaults;
    panel.classList.toggle('hdr-ui-collapsed', !open);
    collapseBtn.textContent = open ? '-' : '+';
    collapseBtn.title = open ? 'Collapse' : 'Expand';
  }
  let startOpen = false;
  try { startOpen = localStorage.getItem(OPEN_KEY) === '1'; } catch (e) { /* storage unavailable */ }
  setOpen(startOpen);
  collapseBtn.addEventListener('click', () => {
    const open = body.hidden;
    setOpen(open);
    try { localStorage.setItem(OPEN_KEY, open ? '1' : '0'); } catch (e) { /* storage unavailable */ }
    collapseBtn.blur();
  });

  // Shift+H toggles HDR. Capture phase so it runs before the game's listeners.
  function onKeyDown(e) {
    const isH = e.code === 'KeyH' || (e.key || '').toLowerCase() === 'h';
    if (!isH || !e.shiftKey || e.ctrlKey || e.altKey || e.metaKey) return;
    e.preventDefault();
    e.stopPropagation();
    if (e.repeat) return;
    params.enabled = !params.enabled;
    syncControls();
    onChange();
  }
  window.addEventListener('keydown', onKeyDown, true);

  syncControls();

  return {
    setStatus(text) {
      status.textContent = String(text);
    },
  };
}
