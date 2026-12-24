import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { stripTypeScriptTypes } from "node:module";
import test from "node:test";

// Node requires explicit extensions for runtime imports; keep production bundler imports intact.
const protocolUrl = JSON.stringify(new URL("../src/bridge/protocol.ts", import.meta.url).href);
const freqScaleUrl = JSON.stringify(new URL("../src/renderer/freq_scale.ts", import.meta.url).href);
const viewportSrc = (await readFile(new URL("../src/renderer/viewport.ts", import.meta.url), "utf8")).replace(
  '"./freq_scale"',
  freqScaleUrl,
);
const { Viewport } = await import(
  `data:text/javascript;base64,${Buffer.from(stripTypeScriptTypes(viewportSrc)).toString("base64")}`
);

const overlaysSrc = (await readFile(new URL("../src/renderer/slice_overlays.ts", import.meta.url), "utf8"))
  .replace('"../bridge/protocol"', protocolUrl)
  .replace('"./freq_scale"', freqScaleUrl);
const overlaysDataUrl = `data:text/javascript;base64,${Buffer.from(stripTypeScriptTypes(overlaysSrc)).toString("base64")}`;
const { drawCorrelationStrip } = await import(overlaysDataUrl);

const nebulaSrc = (await readFile(new URL("../src/renderer/slice_nebula.ts", import.meta.url), "utf8"))
  .replace('"../bridge/protocol"', protocolUrl)
  .replace('"./slice_overlays"', JSON.stringify(overlaysDataUrl));
const { NebulaLayer } = await import(
  `data:text/javascript;base64,${Buffer.from(stripTypeScriptTypes(nebulaSrc)).toString("base64")}`
);

function makeMockCanvas(counters) {
  const ctx = new Proxy(
    {},
    {
      get(target, key) {
        if (key === "createImageData") {
          return (w, h) => ({ width: w, height: h, data: new Uint8ClampedArray(w * h * 4) });
        }
        if (key === "createRadialGradient") {
          return () => {
            counters.radialGrad++;
            return { addColorStop() {} };
          };
        }
        if (key === "createLinearGradient") {
          return () => {
            counters.linearGrad++;
            return { addColorStop() {} };
          };
        }
        if (key === "putImageData") {
          return () => {
            counters.putImageData++;
          };
        }
        if (key === "drawImage") {
          return () => {
            counters.drawImage++;
          };
        }
        if (key === "fillRect") {
          return () => {
            counters.fillRect++;
          };
        }
        if (key === "stroke") {
          return () => {
            counters.stroke++;
          };
        }
        if (key === "fill") {
          return () => {
            counters.fill++;
          };
        }
        if (key === "measureText") {
          return () => ({ width: 40 });
        }
        return target[key] ?? (() => {});
      },
      set(target, key, val) {
        target[key] = val;
        return true;
      },
    },
  );
  return {
    width: 0,
    height: 0,
    getContext: () => ctx,
  };
}

function makeStats() {
  return {
    radialGrad: 0,
    linearGrad: 0,
    putImageData: 0,
    drawImage: 0,
    fillRect: 0,
    stroke: 0,
    fill: 0,
  };
}

test("drawCorrelationStrip batches into 1 putImageData + 1 drawImage and caches Y->Hz LUT", () => {
  const offStats = makeStats();
  const mainStats = makeStats();
  const prevDoc = globalThis.document;
  globalThis.document = {
    createElement: () => makeMockCanvas(offStats),
  };

  try {
    const mainCtx = makeMockCanvas(mainStats).getContext();
    const vp = new Viewport();
    vp.setBounds(120, 48000);
    vp.freqScale = "log";
    vp.resetFreq();

    let yToFreqCalls = 0;
    const origYToFreq = vp.screenYToFreq.bind(vp);
    vp.screenYToFreq = (py, h) => {
      yToFreqCalls++;
      return origYToFreq(py, h);
    };

    const bins = 2049;
    const corrData = new Float32Array(bins).fill(0.8);
    const energyA = new Float32Array(bins).fill(-24);
    const energyB = new Float32Array(bins).fill(-26);
    const plot = { x: 0, y: 16, w: 220, h: 800 };

    // Render 60 playback frames on the same viewport
    for (let f = 0; f < 60; f++) {
      drawCorrelationStrip(mainCtx, {
        plot,
        stripX: 200,
        stripW: 8,
        viewport: vp,
        floorDb: -120,
        corrData,
        energyA,
        energyB,
        bins,
        nyquistHz: 24000,
        hoverY: null,
      });
    }

    assert.equal(offStats.putImageData, 60, "one putImageData per frame");
    assert.equal(mainStats.drawImage, 60, "one drawImage blit per frame");
    assert.equal(mainStats.fillRect, 0, "zero per-row fillRect calls on main canvas");
    assert.equal(yToFreqCalls, 400, "Y->Hz LUT computed once for 400 rows across 60 frames");
  } finally {
    if (prevDoc === undefined) delete globalThis.document;
    else globalThis.document = prevDoc;
  }
});

test("NebulaLayer uses pre-baked sprite atlas, batched ribbon strokes, and cached Y->Hz LUT", () => {
  const offStats = makeStats();
  const mainStats = makeStats();
  const prevDoc = globalThis.document;
  globalThis.document = {
    createElement: () => makeMockCanvas(offStats),
  };

  try {
    const mainCtx = makeMockCanvas(mainStats).getContext();
    const nebula = new NebulaLayer();
    nebula.resize(260, 900);

    const vp = new Viewport();
    vp.setBounds(120, 48000);
    vp.freqScale = "log";
    vp.resetFreq();

    let yToFreqCalls = 0;
    const origYToFreq = vp.screenYToFreq.bind(vp);
    vp.screenYToFreq = (py, h) => {
      yToFreqCalls++;
      return origYToFreq(py, h);
    };

    const bins = 2049;
    const leftDb = new Float32Array(bins);
    const rightDb = new Float32Array(bins);
    const midDb = new Float32Array(bins);
    const corrSpectrum = new Float32Array(bins);
    for (let i = 0; i < bins; i++) {
      leftDb[i] = -18 - (i % 15);
      rightDb[i] = -22 - ((i + 5) % 15);
      midDb[i] = -20 - (i % 15);
      corrSpectrum[i] = 0.25;
    }

    const rtaFrame = {
      hasSpectrum: true,
      isStereo: true,
      bins,
      nyquistHz: 24000,
      midDb,
      sideDb: midDb,
      leftDb,
      rightDb,
      corrSpectrum,
      peakLeft: 0.5,
      peakRight: 0.5,
      rmsLeft: 0.2,
      rmsRight: 0.2,
      peakMid: 0.5,
      rmsMid: 0.2,
      peakSide: 0.2,
      rmsSide: 0.1,
      correlation: 0.25,
      balance: 0,
    };

    const plot = { x: 0, y: 16, w: 260, h: 800 };

    // Frame 1 warms up the 32-bucket sprite atlas + 2 cached linear gradients + 240-row LUT
    nebula.render(mainCtx, {
      plot,
      dpr: 1,
      padX: 8,
      innerW: 230,
      viewport: vp,
      floorDb: -120,
      ceilingDb: 0,
      rtaFrame,
      isPlaying: true,
      hovering: false,
      frozen: false,
      dtSec: 1 / 60,
      sampleTimeSec: 1.0,
      hover: null,
      colorMode: "freq",
      decay: "normal",
      showHalo: true,
    });

    // Reset counters after warm-up and measure 10 steady playback frames
    const reset = (s) => {
      for (const k of Object.keys(s)) s[k] = 0;
    };
    reset(offStats);
    reset(mainStats);
    yToFreqCalls = 0;

    for (let f = 0; f < 10; f++) {
      nebula.render(mainCtx, {
        plot,
        dpr: 1,
        padX: 8,
        innerW: 230,
        viewport: vp,
        floorDb: -120,
        ceilingDb: 0,
        rtaFrame,
        isPlaying: true,
        hovering: false,
        frozen: false,
        dtSec: 1 / 60,
        sampleTimeSec: 1.0 + (f + 1) / 60,
        hover: null,
        colorMode: "freq",
        decay: "normal",
        showHalo: true,
      });
    }

    assert.equal(offStats.radialGrad, 0, "zero per-frame createRadialGradient allocations");
    assert.equal(mainStats.linearGrad, 0, "ribbon LinearGradients cached across frames");
    assert.equal(yToFreqCalls, 0, "zero per-frame screenYToFreq calls on steady viewport");
    assert.ok(mainStats.stroke <= 60, `expected <= 6 batched strokes/frame, got ${mainStats.stroke / 10}`);
    assert.ok(
      offStats.fill <= 320,
      `expected <= 32 color-batched dust fills/frame, got ${offStats.fill / 10}`,
    );
    assert.ok(
      offStats.fillRect <= 10,
      `expected only trail fade fillRects on offscreen canvas, got ${offStats.fillRect}`,
    );

    // Also verify pan color mode caches its horizontal gradient and batches cleanly
    nebula.render(mainCtx, {
      plot,
      dpr: 1,
      padX: 8,
      innerW: 230,
      viewport: vp,
      floorDb: -120,
      ceilingDb: 0,
      rtaFrame,
      isPlaying: true,
      hovering: false,
      frozen: false,
      dtSec: 1 / 60,
      sampleTimeSec: 1.3,
      hover: null,
      colorMode: "pan",
      decay: "normal",
      showHalo: true,
    });
    reset(offStats);
    reset(mainStats);
    for (let f = 0; f < 5; f++) {
      nebula.render(mainCtx, {
        plot,
        dpr: 1,
        padX: 8,
        innerW: 230,
        viewport: vp,
        floorDb: -120,
        ceilingDb: 0,
        rtaFrame,
        isPlaying: true,
        hovering: false,
        frozen: false,
        dtSec: 1 / 60,
        sampleTimeSec: 1.3 + (f + 1) / 60,
        hover: null,
        colorMode: "pan",
        decay: "normal",
        showHalo: true,
      });
    }
    assert.equal(offStats.radialGrad, 0, "zero per-frame createRadialGradient in pan mode");
    assert.equal(mainStats.linearGrad, 0, "pan LinearGradients cached across frames");
    assert.ok(mainStats.stroke <= 30, `expected <= 6 strokes/frame in pan mode, got ${mainStats.stroke / 5}`);

    // Frozen Nebula must preserve its ribbon across resize, Y-zoom, colorMode and showHalo toggles
    nebula.resize(300, 600, true);
    vp.fMin = 100;
    vp.fMax = 8000;
    reset(mainStats);
    nebula.render(mainCtx, {
      plot: { x: 0, y: 16, w: 300, h: 560 },
      dpr: 1,
      padX: 8,
      innerW: 260,
      viewport: vp,
      floorDb: -120,
      ceilingDb: 0,
      rtaFrame: null,
      isPlaying: false,
      hovering: false,
      frozen: true,
      dtSec: 1 / 60,
      sampleTimeSec: 2.0,
      hover: null,
      colorMode: "freq",
      decay: "normal",
      showHalo: false,
    });
    assert.ok(
      mainStats.stroke >= 2,
      `expected frozen Nebula ribbon to stay rendered after resize/Y-zoom/toggle, got ${mainStats.stroke} strokes`,
    );
  } finally {
    if (prevDoc === undefined) delete globalThis.document;
    else globalThis.document = prevDoc;
  }
});
