import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { stripTypeScriptTypes } from "node:module";
import test from "node:test";

const protocolUrl = JSON.stringify(new URL("../src/bridge/protocol.ts", import.meta.url).href);
const freqScaleUrl = JSON.stringify(new URL("../src/renderer/freq_scale.ts", import.meta.url).href);

const toDataUrl = async (relPath, replacements = {}) => {
  let src = await readFile(new URL(relPath, import.meta.url), "utf8");
  for (const [from, to] of Object.entries(replacements)) {
    src = src.replaceAll(from, to);
  }
  return `data:text/javascript;base64,${Buffer.from(stripTypeScriptTypes(src)).toString("base64")}`;
};

const { Viewport } = await import(
  await toDataUrl("../src/renderer/viewport.ts", { '"./freq_scale"': freqScaleUrl })
);
const waveChromeUrl = JSON.stringify(
  await toDataUrl("../src/renderer/waveform_chrome.ts", { '"../bridge/protocol"': protocolUrl }),
);
const waveBucketsMod = await import(
  await toDataUrl("../src/renderer/waveform_buckets.ts", { '"./waveform_chrome"': waveChromeUrl })
);
const waveBucketsUrl = JSON.stringify(
  await toDataUrl("../src/renderer/waveform_buckets.ts", { '"./waveform_chrome"': waveChromeUrl }),
);
const {
  WaveBucketScratch,
  collectWorldBuckets,
  computeExpectedWaveBin,
  computeWaveFetchWindow,
  computeWaveLookaheadSec,
} = waveBucketsMod;
const { WaveformViewLayer, computeWaveformYAxisTicks } = await import(
  await toDataUrl("../src/renderer/waveform_view_layer.ts", {
    '"./waveform_buckets"': waveBucketsUrl,
    '"./waveform_chrome"': waveChromeUrl,
  })
);
const { formatCrosshairReadoutText } = await import(
  await toDataUrl("../src/ui/export_actions.ts", { '"../bridge/protocol"': protocolUrl })
);

function createMockCanvas(width = 1600, height = 800) {
  const stats = { lineToCalls: 0, fillCalls: 0, drawImageCalls: 0, fillTextCalls: 0 };
  const ctx = {
    canvas: null,
    fillStyle: "",
    strokeStyle: "",
    lineWidth: 1,
    font: "",
    textAlign: "left",
    textBaseline: "top",
    globalAlpha: 1,
    save() {},
    restore() {},
    setTransform() {},
    clearRect() {},
    fillRect() {},
    strokeRect() {},
    beginPath() {},
    closePath() {},
    rect() {},
    roundRect() {},
    clip() {},
    moveTo() {},
    lineTo() {
      stats.lineToCalls++;
    },
    fill() {
      stats.fillCalls++;
    },
    stroke() {},
    setLineDash() {},
    measureText(s) {
      return { width: String(s).length * 6 };
    },
    fillText() {
      stats.fillTextCalls++;
    },
    drawImage() {
      stats.drawImageCalls++;
    },
  };
  const canvas = {
    width,
    height,
    getContext: () => ctx,
    _stats: stats,
  };
  ctx.canvas = canvas;
  return canvas;
}

function makeEnvelopeFrame(startSec, endSec, count = 4096, sr = 48000) {
  const l = new Float32Array(count * 3);
  const r = new Float32Array(count * 3);
  for (let i = 0; i < count; i++) {
    l[i * 3] = -0.6;
    l[i * 3 + 1] = 0.65;
    l[i * 3 + 2] = 0.25;
    r[i * 3] = -0.55;
    r[i * 3 + 1] = 0.6;
    r[i * 3 + 2] = 0.22;
  }
  return {
    mode: "envelope",
    lanes: 2,
    isFloatPcm: false,
    hasClip: false,
    count,
    sampleRate: sr,
    startSec,
    endSec,
    maxAbsPeak: 0.65,
    envelopes: [l, r],
    samples: [],
  };
}

test("WaveformViewLayer bakes offscreen strip once and scrolls 60 frames with 0 polygon rebuilds", () => {
  const createdCanvases = [];
  const prevDoc = globalThis.document;
  globalThis.document = {
    createElement: (tag) => {
      assert.equal(tag, "canvas");
      const c = createMockCanvas(1600, 800);
      createdCanvases.push(c);
      return c;
    },
  };

  try {
    const layer = new WaveformViewLayer();
    const targetCanvas = createMockCanvas(1800, 900);
    const ctx = targetCanvas.getContext("2d");
    const vp = new Viewport();
    vp.setBounds(200, 48000);
    const plot = { x: 64, y: 16, w: 1080, h: 540 };
    // Frame covering [10.0, 14.0] (4 s window for 2 s zoom playback follow)
    const frame = makeEnvelopeFrame(10.0, 14.0, 4096, 48000);

    // Frame 0 primes lastSpan (direct draw) + Frame 1 bakes the 4 s strip; Frames 2..60 hit cache!
    for (let i = 0; i < 61; i++) {
      vp.tStart = 10.5 + i * (1 / 60);
      vp.tEnd = vp.tStart + 2.0;
      layer.render(ctx, plot, 1200, 600, 1.5, vp, frame, 1.08, "mono_mix", true, false, true, true);
    }

    assert.equal(layer.bgBuildCount, 1, "static Y-axis/grid chrome must build only once while scrolling");
    assert.equal(layer.stripBakeCount, 1, "waveform strip must bake only once across 60 scroll frames");
    assert.equal(layer.directDrawCount, 1, "only initial priming frame should direct-draw");
    // Strip canvas should only have tessellated once; target canvas blits every frame
    assert.ok(targetCanvas._stats.drawImageCalls >= 120, "expected bg + strip drawImage blits");
  } finally {
    globalThis.document = prevDoc;
  }
});

test("WaveformViewLayer avoids baking oversized strip while span is actively zooming", () => {
  const prevDoc = globalThis.document;
  globalThis.document = {
    createElement: () => createMockCanvas(1600, 800),
  };

  try {
    const layer = new WaveformViewLayer();
    const targetCanvas = createMockCanvas(1800, 900);
    const ctx = targetCanvas.getContext("2d");
    const vp = new Viewport();
    vp.setBounds(200, 48000);
    const plot = { x: 64, y: 16, w: 1080, h: 540 };
    const frame = makeEnvelopeFrame(0, 200, 4096, 48000);

    // Simulate 15 frames of smooth exponential zoom-in (span shrinking every frame)
    for (let i = 0; i < 15; i++) {
      const span = 200 * Math.pow(0.85, i);
      vp.tStart = 100 - span * 0.5;
      vp.tEnd = 100 + span * 0.5;
      layer.render(ctx, plot, 1200, 600, 1.5, vp, frame, 1.08, "mono_mix", true, false, true, true);
    }

    assert.equal(layer.bgBuildCount, 1);
    assert.equal(layer.stripBakeCount, 0, "active zoom must draw directly instead of baking 4096px strips");
    assert.equal(layer.directDrawCount, 15);
  } finally {
    globalThis.document = prevDoc;
  }
});

test("WaveformViewLayer in gpuWaveform mode skips offscreen strip & Canvas2D polygon tessellation completely", () => {
  const prevDoc = globalThis.document;
  globalThis.document = {
    createElement: () => createMockCanvas(3840, 2160),
  };

  try {
    const layer = new WaveformViewLayer();
    const targetCanvas = createMockCanvas(3840, 2160);
    const ctx = targetCanvas.getContext("2d");
    const vp = new Viewport();
    vp.setBounds(200, 48000);
    const plot = { x: 64, y: 16, w: 1800, h: 900 };
    const frame = makeEnvelopeFrame(10.0, 14.0, 8192, 48000);

    for (let i = 0; i < 61; i++) {
      vp.tStart = 10.5 + i * (1 / 60);
      vp.tEnd = vp.tStart + 2.0;
      layer.render(
        ctx,
        plot,
        1920,
        1080,
        2.0,
        vp,
        frame,
        1.08,
        "mono_mix",
        true,
        false,
        true,
        true,
        true,
        null,
        true,
      );
    }

    assert.equal(layer.bgBuildCount, 1, "transparent GPU chrome must build only once");
    assert.equal(layer.stripBakeCount, 0, "GPU waveform mode must never bake a Canvas2D strip");
    assert.equal(layer.directDrawCount, 0, "GPU waveform mode must never run Canvas2D polygon tessellation");
  } finally {
    globalThis.document = prevDoc;
  }
});

test("WebGLWaveformRenderer GLSL ES 3.00 shaders declare matching highp float & int precisions", async () => {
  const src = await readFile(new URL("../src/renderer/webgl_waveform.ts", import.meta.url), "utf8");
  const shaders = [...src.matchAll(/`#version 300 es[\s\S]*?`/g)].map((m) => m[0]);
  assert.equal(shaders.length, 4, "expected 2 vertex + 2 fragment shaders");
  for (const sh of shaders) {
    assert.match(sh, /precision highp float;/, "shader must declare precision highp float");
    assert.match(
      sh,
      /precision highp int;/,
      "shader must declare precision highp int to avoid VS/FS link mismatch",
    );
  }
});

test("WaveformViewLayer preserves forward strip runway on 4K HiDPI monitors (colsPx=3600)", () => {
  const prevDoc = globalThis.document;
  globalThis.document = {
    createElement: () => createMockCanvas(3840, 2160),
  };

  try {
    const layer = new WaveformViewLayer();
    const targetCanvas = createMockCanvas(3840, 2160);
    const ctx = targetCanvas.getContext("2d");
    const vp = new Viewport();
    vp.setBounds(200, 48000);
    // 4K maximized @ 200% DPI: cssWidth=1920, plot.w=1800 -> colsPx=3600
    const plot = { x: 64, y: 16, w: 1800, h: 900 };
    const frame = makeEnvelopeFrame(10.0, 14.0, 8192, 48000);

    for (let i = 0; i < 61; i++) {
      vp.tStart = 10.5 + i * (1 / 60);
      vp.tEnd = vp.tStart + 2.0;
      layer.render(ctx, plot, 1920, 1080, 2.0, vp, frame, 1.08, "mono_mix", true, false, true, true);
    }

    assert.equal(layer.bgBuildCount, 1);
    assert.equal(layer.stripBakeCount, 1, "4K strip must NOT re-bake every frame while scrolling");
    assert.equal(layer.directDrawCount, 1);
  } finally {
    globalThis.document = prevDoc;
  }
});

test("computeExpectedWaveBin prevents perpetual refetch loops across all zoom spans and HiDPI widths", () => {
  const dur = 240;
  for (const sr of [44100, 48000, 96000, 192000]) {
    for (const plotPxW of [1200, 1900, 2600, 3400, 3600]) {
      for (const span of [0.6, 1.0, 1.5, 2.0, 2.5, 3.3, 5.0, 12.0, 45.0, 120.0]) {
        const tStart = 60.0;
        const w0 = computeWaveFetchWindow({
          tStart,
          tEnd: tStart + span,
          durationSec: dur,
          sampleRate: sr,
          plotPxW,
          playing: true,
          pageFollow: false,
        });

        // Ensure 4K screens still retain generous forward runway past the lookahead trigger
        if (tStart + span + w0.rightPad < dur) {
          const lookahead = computeWaveLookaheadSec({
            playing: true,
            pageFollow: false,
            visSamples: w0.visSamples,
            span: w0.span,
            rightPad: w0.rightPad,
          });
          assert.ok(
            w0.t1 - (tStart + span) - lookahead >= span * 0.5,
            `4K overscan starved at plotPxW=${plotPxW} span=${span}`,
          );
        }

        // Frame returned by C++ has world-aligned bin_samples = expectedBin
        const returnedBin = computeExpectedWaveBin(w0.t0, w0.t1, sr, w0.cols);
        // On the next playback frame (+16 ms), checking expectedBin must match returnedBin (0 refetch!)
        const tStartNext = tStart + 1 / 60;
        const w1 = computeWaveFetchWindow({
          tStart: tStartNext,
          tEnd: tStartNext + span,
          durationSec: dur,
          sampleRate: sr,
          plotPxW,
          playing: true,
          pageFollow: false,
        });
        const nextExpected = computeExpectedWaveBin(w1.t0, w1.t1, sr, w1.cols);
        assert.ok(
          returnedBin <= nextExpected,
          `refetch storm at sr=${sr} plotPxW=${plotPxW} span=${span}: returned=${returnedBin} next=${nextExpected}`,
        );
      }
    }
  }
});

test("Page-mode playback preloads 100% of next page before flip across 44.1..384 kHz and 1080p..4K", () => {
  const dur = 240;
  for (const sr of [44100, 48000, 96000, 192000, 384000]) {
    for (const plotPxW of [1280, 1920, 2880, 3600]) {
      // Cover raw deep zoom, the 24000-sample raw/envelope cliff (e.g. 120 ms @ 192 kHz), and envelope zoom
      for (const span of [0.01, 0.05, 0.12, 0.125, 0.25, 0.5, 1.0, 2.0, 5.0]) {
        const page1Start = 60.0;
        const page1End = page1Start + span;
        const w1 = computeWaveFetchWindow({
          tStart: page1Start,
          tEnd: page1End,
          durationSec: dur,
          sampleRate: sr,
          plotPxW,
          playing: true,
          pageFollow: true,
        });

        // Raw request must never exceed C++ 65536-sample raw threshold
        if (w1.visSamples <= 24000) {
          const reqSamples = Math.ceil(w1.t1 * sr) - Math.floor(w1.t0 * sr);
          assert.ok(
            reqSamples <= 65536,
            `raw fetch exceeds 65536 cap at sr=${sr} span=${span}: ${reqSamples}`,
          );
        }

        // Exact Page-mode jump (+0.905 * span): new page MUST lie 100% inside preloaded [w1.t0, w1.t1]
        const page2Start = page1Start + span * 0.905;
        const page2End = page2Start + span;
        assert.ok(
          w1.t0 <= page2Start + 1e-6 && w1.t1 >= page2End - 1e-6,
          `Page 2 right edge uncovered (solid-block flash!) at sr=${sr} plotPxW=${plotPxW} span=${span}: ` +
            `frame=[${w1.t0.toFixed(4)}, ${w1.t1.toFixed(4)}] vs page2=[${page2Start.toFixed(4)}, ${page2End.toFixed(4)}]`,
        );

        // Hysteresis check: lookahead must stay strictly below rightPad so Page 1 does not loop-refetch
        const lookahead = computeWaveLookaheadSec({
          playing: true,
          pageFollow: true,
          visSamples: w1.visSamples,
          span: w1.span,
          rightPad: w1.rightPad,
        });
        assert.ok(
          lookahead >= span * 0.905,
          `lookahead too small to trigger Page N+2 prefetch at sr=${sr} span=${span}: ${lookahead} < ${span * 0.905}`,
        );
        assert.ok(
          w1.t1 - page1End > lookahead + 1e-4,
          `hysteresis violated (refetch loop) at sr=${sr} span=${span}: runway=${w1.t1 - page1End} <= lookahead=${lookahead}`,
        );
      }
    }
  }
});

test("computeWaveformYAxisTicks adapts tick density to lane pixel height and switches Linear / dBFS cleanly", () => {
  // Linear mode: pure numeric labels (+1.00 / +0.50 / 0, never mixed 0dB)
  const linCompact = computeWaveformYAxisTicks(1.08, 190, "linear", true);
  const linTall = computeWaveformYAxisTicks(1.08, 760, "linear", false);
  assert.ok(linCompact.some((t) => t.label === "+1.00") && linCompact.some((t) => t.label === "0"));
  assert.ok(!linCompact.some((t) => t.label.includes("dB")), "linear mode must not mix dB labels");
  assert.ok(
    linTall.length > linCompact.length,
    `taller lane (${linTall.length}) should produce denser ticks than compact lane (${linCompact.length})`,
  );
  // Minimum pixel spacing respected everywhere
  for (let i = 1; i < linTall.length; i++) {
    assert.ok(linTall[i].y - linTall[i - 1].y >= 17.9, "linear ticks must not overlap");
  }

  // dBFS mode: 0dB / -6dB / -12dB / -∞ in compact dual lane, richer levels when taller or zoomed in
  const dbCompact = computeWaveformYAxisTicks(1.08, 220, "dbfs", true);
  const dbTall = computeWaveformYAxisTicks(1.08, 760, "dbfs", false);
  const dbZoomed = computeWaveformYAxisTicks(0.25, 320, "dbfs", false);
  const dbFloat = computeWaveformYAxisTicks(2.5, 420, "dbfs", false);

  assert.ok(
    dbCompact.some((t) => t.label === "0dB"),
    "dBFS compact should include 0dB",
  );
  assert.ok(
    dbCompact.some((t) => t.label === "-6dB"),
    "dBFS compact should include -6dB",
  );
  assert.ok(
    dbCompact.some((t) => t.label === "-∞"),
    "dBFS compact should include -∞",
  );
  assert.ok(
    dbTall.length > dbCompact.length,
    `taller dBFS lane (${dbTall.length}) should reveal more ticks than compact (${dbCompact.length})`,
  );
  // Ensure dBFS ticks keep airy studio spacing (no cramped -2dB/-3dB clutter)
  for (let i = 1; i < dbCompact.length; i++) {
    assert.ok(dbCompact[i].y - dbCompact[i - 1].y >= 27.9, "compact dBFS ticks must keep >= 28 px spacing");
  }
  assert.ok(
    !dbTall.some((t) => t.label === "-2dB" || t.label === "-1dB"),
    "avoid awkward -1dB/-2dB crowding",
  );
  assert.ok(
    dbZoomed.some((t) => t.label === "-18dB") && !dbZoomed.some((t) => t.label === "0dB"),
    "vertically zoomed dBFS axis should reveal -18dB and omit off-screen 0dB",
  );
  assert.ok(
    dbFloat.some((t) => t.label === "+6dB"),
    "float headroom should label +6dB",
  );
});

test("formatCrosshairReadoutText omits placeholder dash when waveAmp is missing and formats full waveform readout cleanly", () => {
  const fullWave = formatCrosshairReadoutText(
    { active: true, timeSec: 36.107, freqHz: 0, db: -6.02, pitch: "—", waveAmp: 0.5, waveLane: "L" },
    true,
  );
  assert.equal(fullWave, "00:36.107 | L: +0.5000 | -6.0 dBFS");

  const dbOnlyFallback = formatCrosshairReadoutText(
    { active: true, timeSec: 36.107, freqHz: 0, db: -63.7, pitch: "—", waveAmp: null },
    true,
  );
  assert.equal(dbOnlyFallback, "00:36.107 | -63.7 dBFS");
  assert.ok(!dbOnlyFallback.includes("—"), "must never emit empty dash segment in waveform copy");

  const timeOnlyFallback = formatCrosshairReadoutText(
    { active: true, timeSec: 36.107, freqHz: 0, db: null, pitch: "—", waveAmp: null },
    true,
  );
  assert.equal(timeOnlyFallback, "00:36.107");
});

test("collectWorldBuckets keeps sharp un-merged spikes in upper octave, stays C0-continuous, and emits uniform colX", () => {
  const count = 2048;
  const env = new Float32Array(count * 3);
  for (let i = 0; i < count; i++) {
    // Alternating sharp spike and quiet valley to verify peaks are not prematurely smeared
    const spike = i % 2 === 0 ? 0.95 : 0.1;
    env[i * 3] = -spike;
    env[i * 3 + 1] = spike;
    env[i * 3 + 2] = spike * 0.4;
  }
  const frame = {
    mode: "envelope",
    lanes: 1,
    isFloatPcm: false,
    hasClip: false,
    count,
    sampleRate: 48000,
    startSec: 0,
    endSec: 10,
    maxAbsPeak: 0.95,
    envelopes: [env],
    samples: [],
  };

  const scratch = new WaveBucketScratch();
  const minBucketPx = 0.75;

  // At colsPx = 1200 over 10s, rawBucketPxW = 1200 / 2048 = 0.586 -> stride=2, effBucketPxW = 1.172 (> 1.45 * 0.75 = 1.0875)
  // Upper 55% of octave must keep blend=0 (no smearing into parent) and strictly uniform colX spacing
  const res = collectWorldBuckets(scratch, frame, 0, 1.0, 9.0, 64, 960, minBucketPx);
  assert.ok(res.count > 100);
  const stepX = (scratch.colX[res.count - 1] - scratch.colX[0]) / (res.count - 1);
  for (let k = 1; k < res.count; k++) {
    const dx = scratch.colX[k] - scratch.colX[k - 1];
    assert.ok(Math.abs(dx - stepX) < 1e-3, `non-uniform colX step at k=${k}: ${dx} vs ${stepX}`);
  }

  // Test sharp spike preservation when rawBucketPxW = 1.25 px (stride=1, effBucketPxW = 1.25 > 1.0875 -> blend=0)
  const sharp = collectWorldBuckets(scratch, frame, 0, 1.0, 5.0, 64, 1024, minBucketPx);
  assert.ok(sharp.effBucketPxW >= minBucketPx * 1.45);
  let sawHigh = false;
  let sawLow = false;
  for (let k = 0; k < sharp.count; k++) {
    if (scratch.colMx[k] > 0.9) sawHigh = true;
    if (scratch.colMx[k] < 0.2) sawLow = true;
  }
  assert.ok(sawHigh && sawLow, "sharp alternating spikes must remain crisp without premature blending");

  // Just above handoff (effBucketPxW = 0.7501 -> blend ~ 1.0) must match parent envelope (max=0.95)
  const handoff = collectWorldBuckets(scratch, frame, 0, 0, 10, 64, Math.ceil(count * 0.7501), minBucketPx);
  for (let k = 2; k < handoff.count - 2; k++) {
    assert.ok(
      scratch.colMx[k] > 0.94,
      `expected C0 handoff merge near minBucketPx, got colMx=${scratch.colMx[k]}`,
    );
  }
});
