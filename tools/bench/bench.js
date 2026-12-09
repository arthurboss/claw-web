/*
 * Renderer benchmark for Captain Claw WASM (WebGL2 / SDL_Renderer today).
 *
 * Inject into the already-running game page, e.g. via an eval call:
 *   window.clawBench.run(10)   -> Promise<object>   (measured window, seconds)
 *   window.clawBench.startup() -> object            (startup timings, sync)
 *
 * Plain script: no modules, no imports. Restores every wrapped global after run().
 * See tools/bench/README.md for what each number means.
 */
(function () {
  'use strict';

  var DEFAULT_SECONDS = 10;
  var JANK_THRESHOLD_MS = 25;

  function now() {
    return performance.now();
  }

  function round(x, digits) {
    var f = Math.pow(10, digits === undefined ? 3 : digits);
    return Math.round(x * f) / f;
  }

  // Nearest-rank percentile on an already-sorted array.
  function percentile(sorted, p) {
    var idx = Math.ceil((p / 100) * sorted.length) - 1;
    return sorted[Math.min(sorted.length - 1, Math.max(0, idx))];
  }

  function summarize(values) {
    if (!values.length) return null;
    var sorted = values.slice().sort(function (a, b) { return a - b; });
    var sum = 0;
    for (var i = 0; i < sorted.length; i++) sum += sorted[i];
    return {
      mean: round(sum / sorted.length),
      p50: round(percentile(sorted, 50)),
      p95: round(percentile(sorted, 95)),
      p99: round(percentile(sorted, 99)),
      max: round(sorted[sorted.length - 1])
    };
  }

  var running = false;

  function run(seconds) {
    if (running) {
      return Promise.reject(new Error('clawBench: a run is already in progress'));
    }
    var secs = (typeof seconds === 'number' && seconds > 0) ? seconds : DEFAULT_SECONDS;
    running = true;

    var origRAF = window.requestAnimationFrame;
    var origSetTimeout = window.setTimeout;
    var proto = (typeof WebGL2RenderingContext !== 'undefined' && WebGL2RenderingContext.prototype) || null;

    var active = true;
    var inFrame = false;
    var frameStarts = [];   // rAF callback entry times (ms, performance.now clock)
    var frameDurs = [];     // synchronous duration of each rAF callback (ms)
    var timeoutsInFrame = 0; // setTimeout calls made inside a frame (ASYNCIFY yields show up here)
    var counts = { draws: 0, uploads: 0 };
    var savedGL = [];

    // 1. Wrap requestAnimationFrame. The game's runner (openclaw.js MainLoop.requestAnimationFrame)
    //    calls the global `requestAnimationFrame(...)` on every frame, so this intercepts it.
    window.requestAnimationFrame = function (cb) {
      return origRAF.call(window, function (ts) {
        if (!active) return cb(ts);
        var t0 = now();
        frameStarts.push(t0);
        inFrame = true;
        try {
          return cb(ts);
        } finally {
          inFrame = false;
          frameDurs.push(now() - t0);
        }
      });
    };

    // 2. Count setTimeout calls issued from inside a frame. Emscripten's emscripten_sleep()
    //    (ASYNCIFY) yields via setTimeout(resolve, ms); RenderForcePresent() uses it.
    window.setTimeout = function () {
      if (active && inFrame) timeoutsInFrame++;
      return origSetTimeout.apply(this, arguments);
    };

    // 3. Count WebGL2 draw calls and texture uploads.
    function wrapGL(name, bucket) {
      if (!proto || typeof proto[name] !== 'function') return;
      var orig = proto[name];
      savedGL.push([name, orig]);
      proto[name] = function () {
        if (active) counts[bucket]++;
        return orig.apply(this, arguments);
      };
    }
    wrapGL('drawArrays', 'draws');
    wrapGL('drawElements', 'draws');
    wrapGL('drawArraysInstanced', 'draws');
    wrapGL('drawElementsInstanced', 'draws');
    wrapGL('texImage2D', 'uploads');
    wrapGL('texSubImage2D', 'uploads');

    function restore() {
      window.requestAnimationFrame = origRAF;
      window.setTimeout = origSetTimeout;
      for (var i = 0; i < savedGL.length; i++) {
        proto[savedGL[i][0]] = savedGL[i][1];
      }
      savedGL = [];
    }

    return new Promise(function (resolve, reject) {
      var t0 = now();
      origSetTimeout.call(window, function () {
        active = false;
        var t1 = now();
        var result;
        try {
          result = build(t0, t1);
        } catch (e) {
          restore();
          running = false;
          reject(e);
          return;
        }
        restore();
        running = false;
        resolve(result);
      }, secs * 1000);
    });

    function build(t0, t1) {
      var elapsedSec = (t1 - t0) / 1000;
      var n = frameStarts.length;

      var intervals = [];
      var jank = 0;
      for (var i = 1; i < n; i++) {
        var d = frameStarts[i] - frameStarts[i - 1];
        intervals.push(d);
        if (d > JANK_THRESHOLD_MS) jank++;
      }

      var cpuTotal = 0;
      for (var j = 0; j < frameDurs.length; j++) cpuTotal += frameDurs[j];

      var cpu = summarize(frameDurs);
      if (cpu) cpu.total = round(cpuTotal);

      return {
        seconds: round(elapsedSec, 2),
        frames: n,
        effectiveFps: n > 0 ? round(n / elapsedSec, 2) : 0,
        rafIntervalMs: summarize(intervals),
        intervalsOver25ms: jank,
        cpuMsPerFrame: cpu,
        drawCallsTotal: counts.draws,
        drawCallsPerFrame: n > 0 ? round(counts.draws / n, 2) : 0,
        textureUploadsTotal: counts.uploads,
        textureUploadsPerFrame: n > 0 ? round(counts.uploads / n, 2) : 0,
        timeoutsInFrame: timeoutsInFrame,
        viewport: {
          width: window.innerWidth,
          height: window.innerHeight,
          devicePixelRatio: window.devicePixelRatio
        }
      };
    }
  }

  // Startup timings from what the browser records. The game sets no performance marks itself.
  function startup() {
    var out = { nowMs: round(now(), 1), navigation: null, paint: [], resources: [], marks: [], measures: [] };

    var nav = performance.getEntriesByType('navigation')[0];
    if (nav) {
      out.navigation = {
        type: nav.type,
        responseStartMs: round(nav.responseStart, 1),
        domInteractiveMs: round(nav.domInteractive, 1),
        domContentLoadedMs: round(nav.domContentLoadedEventEnd, 1),
        loadEventMs: round(nav.loadEventEnd, 1),
        transferSize: nav.transferSize
      };
    }

    performance.getEntriesByType('paint').forEach(function (p) {
      out.paint.push({ name: p.name, startMs: round(p.startTime, 1) });
    });

    var pattern = /(openclaw\.(wasm|js|data)|ASSETS\.ZIP|CLAW\.REZ|game-init\.js|claw-web\.html)(\?|$)/;
    performance.getEntriesByType('resource').forEach(function (r) {
      if (!pattern.test(r.name)) return;
      var path = r.name.split('?')[0];
      out.resources.push({
        file: path.substring(path.lastIndexOf('/') + 1),
        initiatorType: r.initiatorType,
        startMs: round(r.startTime, 1),
        durationMs: round(r.duration, 1),
        transferSize: r.transferSize,
        encodedBodySize: r.encodedBodySize,
        decodedBodySize: r.decodedBodySize
      });
    });

    performance.getEntriesByType('mark').forEach(function (m) {
      out.marks.push({ name: m.name, startMs: round(m.startTime, 1) });
    });
    performance.getEntriesByType('measure').forEach(function (m) {
      out.measures.push({ name: m.name, startMs: round(m.startTime, 1), durationMs: round(m.duration, 1) });
    });

    return out;
  }

  window.clawBench = { run: run, startup: startup };
})();
