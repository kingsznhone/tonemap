import assert from "node:assert/strict";
import test from "node:test";
import { OverviewStripLayer } from "../src/renderer/waveform_strip.ts";

function setup() {
  let drawImageCalls = 0;
  const makeContext = (trackBlit) =>
    new Proxy(
      {},
      {
        get: (target, key) => {
          if (trackBlit && key === "drawImage") {
            return () => {
              drawImageCalls++;
            };
          }
          return target[key] ?? (() => {});
        },
      },
    );
  const canvas = {
    width: 0,
    height: 0,
    getContext: () => makeContext(true),
    ownerDocument: { createElement: () => ({ width: 0, height: 0, getContext: () => makeContext(false) }) },
    getBoundingClientRect: () => ({ left: 0 }),
  };
  const layer = new OverviewStripLayer(canvas);
  layer.resize(1200, 48);
  const plot = { x: 64, y: 16, w: 1080, h: 500 };
  const viewport = { durationSec: 300, tStart: 0, tEnd: 300 };
  const metrics = {
    waveformPeak: [0.2, 0.8],
    waveformRms: [0.1, 0.5],
    shortTermLufs: [-16, -12],
    clippedTimesSec: [30],
  };
  const spec = {};
  const rebuild = layer.rebuildBackground.bind(layer);
  let rebuilds = 0;
  layer.rebuildBackground = (...args) => {
    rebuilds++;
    rebuild(...args);
  };
  const render = (time = 10, mode = "all", loop = null, data = metrics, hovering = true) =>
    layer.render(plot, 1, viewport, data, spec, mode, true, time, loop, hovering, time + 2, time);
  return { layer, plot, viewport, render, metrics, count: () => rebuilds, blits: () => drawImageCalls };
}

test("overview playback and hover reuse waveform, loudness and clip geometry and skip sub-pixel blits", () => {
  const { render, count, blits, metrics } = setup();
  // 240 frames over 1s of a 300s track with steady ST-LUFS -> <= 10 half-pixel playhead blits (96% skipped)
  const steady = { ...metrics, shortTermLufs: [-14, -14, -14] };
  for (let i = 0; i < 240; i++) render(i / 240, "all", null, steady, false);
  assert.equal(count(), 1);
  assert.ok(blits() <= 12, `expected sub-pixel Overview redraw skipping, got ${blits()} blits`);
});

test("overview background updates for modes, loops, metrics, minimap and resize without rebuilding on zoom/pan", () => {
  const { layer, render, count, blits, viewport, metrics } = setup();
  render();
  render(11, "wave");
  const loop = [12, 35];
  render(12, "wave", loop);
  loop[1] = 40;
  render(13, "wave", loop);
  const rebuildsBeforeZoom = count();
  const blitsBeforeZoom = blits();
  viewport.tStart = 5;
  viewport.tEnd = 180;
  render(13, "wave", loop, metrics, false);
  assert.equal(count(), rebuildsBeforeZoom, "zooming tStart/tEnd must not rebuild static background");
  assert.equal(blits(), blitsBeforeZoom + 1, "zooming tStart/tEnd must redraw dynamic amber viewport frame");
  render(15, "wave", loop, { ...metrics });
  layer.invalidateBackground();
  render(16, "wave", loop, metrics);
  layer.resize(900, 48);
  render(17, "wave", loop);
  assert.equal(count(), 7);
});

test("overview zooming and panning across 60 frames never triggers rebuildBackground", () => {
  const { render, count, blits, viewport, metrics } = setup();
  const steady = { ...metrics, shortTermLufs: [-14, -14, -14] };
  render(10, "all", null, steady, false);
  assert.equal(count(), 1);
  const initialBlits = blits();
  for (let i = 1; i <= 60; i++) {
    viewport.tStart = i * 2;
    viewport.tEnd = i * 2 + 40;
    render(10, "all", null, steady, false);
  }
  assert.equal(count(), 1, "follow-lock panning/zooming must reuse cached overview background");
  assert.ok(blits() > initialBlits + 30, "dynamic viewport box should still redraw as tStart/tEnd shift");
});

test("overview clip hit testing still uses original timestamps", () => {
  const { layer, plot, viewport, metrics } = setup();
  assert.deepEqual(layer.hitTest(plot.x + plot.w / 10, plot, viewport, metrics), {
    timeSec: 30,
    isClip: true,
  });
  assert.deepEqual(layer.hitTest(plot.x + plot.w / 2, plot, viewport, metrics), {
    timeSec: 150,
    isClip: false,
  });
});
