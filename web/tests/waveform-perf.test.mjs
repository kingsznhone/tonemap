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
const waveBucketsUrl = JSON.stringify(
  await toDataUrl("../src/renderer/waveform_buckets.ts", { '"./waveform_chrome"': waveChromeUrl }),
);
const { WaveformViewLayer } = await import(
  await toDataUrl("../src/renderer/waveform_view_layer.ts", {
    '"./waveform_buckets"': waveBucketsUrl,
    '"./waveform_chrome"': waveChromeUrl,
  })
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
