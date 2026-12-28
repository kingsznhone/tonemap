import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { stripTypeScriptTypes } from "node:module";
import test from "node:test";
import {
  decomposeMidiPitch,
  formatNoteNameOnly,
  formatPitchNote,
  snapFreqToSemitone,
} from "../src/bridge/protocol.ts";
import { hzToMel, hzToScaleCoord, melToHz, scaleCoordToHz } from "../src/renderer/freq_scale.ts";
import { PlaybackClock } from "../src/renderer/playback_clock.ts";
import { RtaFeedController } from "../src/renderer/rta_feed.ts";
import { SliceInteractionController } from "../src/renderer/slice_interaction.ts";
import {
  WheelGestureClassifier,
  computePinchZoomFactor,
  isContinuousPinchDelta,
} from "../src/renderer/wheel_gesture.ts";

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
const { drawSliceReadoutCard, formatPitchNoteTabular } = await import(
  `data:text/javascript;base64,${Buffer.from(stripTypeScriptTypes(overlaysSrc)).toString("base64")}`
);

test("freq_scale round-trips Mel, Log, and Linear coordinates cleanly", () => {
  for (const hz of [0, 50, 440, 1000, 8000, 24000]) {
    const mel = hzToMel(hz);
    assert.ok(Math.abs(melToHz(mel) - hz) < 1e-6);
  }
  assert.equal(hzToMel(-100), 0);

  for (const scale of ["linear", "log", "mel"]) {
    const samples = scale === "log" ? [20, 100, 1000, 20000] : [0, 100, 1000, 20000];
    for (const hz of samples) {
      const coord = hzToScaleCoord(hz, scale);
      assert.ok(Math.abs(scaleCoordToHz(coord, scale) - hz) < 1e-6);
    }
  }

  // Viewport delegates screenYToFreq / freqToPlotY / zoomFreq / panFromOrigin consistently
  const vp = new Viewport();
  vp.setBounds(100, 48000);
  for (const scale of ["linear", "log", "mel"]) {
    vp.setFreqScale(scale);
    vp.resetFreq();
    const y = vp.freqToPlotY(1000, 400);
    const hz = vp.screenYToFreq(y, 400);
    assert.ok(Math.abs(hz - 1000) < 1e-4, `${scale} round-trip mismatch: ${hz}`);
    vp.zoomFreq(0.5, 1000);
    assert.ok(vp.fMin < 1000 && vp.fMax > 1000);
  }
});

test("PlaybackClock handles drift smoothing, stale hostMonoMs rejection, loop wrapping, and holdAt", () => {
  const clock = new PlaybackClock();
  assert.equal(clock.isPlaying, false);

  assert.equal(
    clock.setAnchor(
      { docId: "d1", playing: true, audioTimeSec: 10.0, hostMonoMs: 1000, playbackRate: 1.0 },
      60,
      5000,
    ),
    "updated",
  );
  assert.equal(clock.isPlaying, true);
  assert.ok(Math.abs(clock.extrapolate(5500, 60) - 10.5) < 1e-6);

  // Stale anchor with older hostMonoMs is ignored
  assert.equal(
    clock.setAnchor(
      { docId: "d1", playing: true, audioTimeSec: 9.0, hostMonoMs: 900, playbackRate: 1.0 },
      60,
      5500,
    ),
    "ignored",
  );

  // Drift < 15 ms smooths halfway between extrapolated (10.500) and reported (10.510)
  assert.equal(
    clock.setAnchor(
      { docId: "d1", playing: true, audioTimeSec: 10.51, hostMonoMs: 1500, playbackRate: 1.0 },
      60,
      5500,
    ),
    "smoothed",
  );
  assert.ok(Math.abs(clock.extrapolate(5500, 60) - 10.505) < 1e-6);

  // Loop wrapping
  clock.setLoopEnabled(true);
  clock.setLoopRange([10, 12]);
  assert.ok(Math.abs(clock.extrapolate(8000, 60) - 11.005) < 1e-6);

  // holdAt clamps out-of-loop click to loop start and pauses anchor
  const held = clock.holdAt(25, 8100, 60);
  assert.equal(held, 10);
  assert.equal(clock.playheadSec, 10);
  assert.equal(clock.isPlaying, false);
});

test("RtaFeedController throttles, coalesces pending timestamps, and cancels stale requests", async () => {
  const calls = [];
  const received = [];
  let activeDocId = "doc-1";
  let sliceVisible = true;
  let playing = true;

  const feed = new RtaFeedController({
    getActiveDocId: () => activeDocId,
    isSliceVisible: () => sliceVisible,
    isPlaying: () => playing,
    onFrameReady: (docId, frame, isPlaying) => {
      received.push({ docId, frame, isPlaying });
    },
  });

  feed.setFetcher((docId, timeSec, signal) => {
    return new Promise((resolve) => {
      calls.push({ docId, timeSec, signal, resolve });
    });
  });

  const t0 = performance.now() - 50;
  feed.schedule(1.0, t0);
  feed.schedule(1.2, t0 + 5); // coalesced into pending while inflight
  feed.schedule(1.4, t0 + 10); // overwrites pending
  assert.equal(calls.length, 1);
  assert.equal(feed.hasPendingWork, true);

  // Resolve first request -> .finally() automatically dispatches coalesced latest pending (1.4s)
  calls[0].resolve({ hasSpectrum: true, bins: 8 });
  await new Promise((resolve) => setTimeout(resolve, 0));
  assert.equal(received.length, 1);
  assert.equal(calls.length, 2);
  assert.equal(calls[1].timeSec, 1.4);

  // Reset aborts in-flight request and drops late resolution
  const second = calls[1];
  feed.reset();
  assert.equal(second.signal.aborted, true);
  second.resolve({ hasSpectrum: true, bins: 8 });
  await new Promise((resolve) => setTimeout(resolve, 0));
  assert.equal(received.length, 1);
  assert.equal(feed.getFrameForDoc("doc-1"), null);

  // Verify throttle + flushPending path when not inflight
  feed.schedule(2.0, t0 + 100);
  calls[2].resolve({ hasSpectrum: true, bins: 8 });
  await new Promise((resolve) => setTimeout(resolve, 0));
  feed.schedule(2.5, t0 + 105); // within 15ms throttle window -> held pending
  assert.equal(calls.length, 3);
  assert.equal(feed.hasPendingWork, true);
  feed.flushPending(t0 + 120); // elapsed >= 15ms -> dispatched
  assert.equal(calls.length, 4);
  assert.equal(calls[3].timeSec, 2.5);

  feed.destroy();
  assert.equal(feed.hasPendingWork, false);
});

test("SliceInteractionController hit-tests, builds, commits, and cancels bandpass boxes cleanly", () => {
  const vp = new Viewport();
  vp.setBounds(60, 48000);
  vp.setFreqScale("linear");
  vp.resetFreq();

  const plot = { x: 64, y: 16, w: 800, h: 400 };
  let activeSel = { t0: 5, t1: 15, f0: 6000, f1: 18000, hasFreqBand: true };
  let lastCommitted = null;
  let lastPreview = null;

  const ctrl = new SliceInteractionController({
    getDurationSec: () => 60,
    getOverlayRect: () => ({ top: 100 }),
    getPlotRect: () => plot,
    getViewport: () => vp,
    getActiveSelection: () => activeSel,
    isPlaying: () => false,
    setActiveSelection: (box) => {
      activeSel = box;
    },
    onSelectionPreview: (box, immediate) => {
      lastPreview = { box, immediate };
    },
    onLoopBandSelect: (box, isEdit) => {
      lastCommitted = { box, isEdit };
    },
    onCancelFreqAnim: () => {},
    onSmoothZoomFreq: () => {},
    onViewportChanged: () => {},
  });

  // Top edge (18 kHz -> plotY = 100 -> clientY = 100 + 16 + 100 = 216)
  assert.equal(ctrl.hitTestBandpass(216), "top");
  // Bottom edge (6 kHz -> plotY = 300 -> clientY = 416)
  assert.equal(ctrl.hitTestBandpass(416), "bottom");
  // Interior
  assert.equal(ctrl.hitTestBandpass(316), "move");
  // Outside
  assert.equal(ctrl.hitTestBandpass(150), "none");

  // Begin moving bandpass up by 50px, preview, then cancel -> restores original selection
  ctrl.beginBandpass(316, "move");
  ctrl.previewBandpass(266);
  assert.ok(activeSel.f1 > 18000 && activeSel.f0 > 6000);
  assert.equal(lastPreview.immediate, false);
  ctrl.cancelBandpass();
  assert.deepEqual(activeSel, { t0: 5, t1: 15, f0: 6000, f1: 18000, hasFreqBand: true });
  assert.equal(lastPreview.immediate, true);

  // Commit top-edge resize -> marks isEdit = true
  ctrl.beginBandpass(216, "top");
  ctrl.commitBandpass(166);
  assert.equal(lastCommitted.isEdit, true);
  assert.ok(lastCommitted.box.f1 > 20000);
});

test("decomposeMidiPitch powers both standard and tabular pitch formatting, and drawSliceReadoutCard renders 2x2 cells", () => {
  assert.equal(decomposeMidiPitch(Number.NaN), null);
  assert.equal(decomposeMidiPitch(10), null);
  assert.deepEqual(decomposeMidiPitch(440), { midi: 69, name: "A", octave: 4, cents: 0 });
  assert.equal(formatPitchNote(440), "A4 +0¢");
  assert.equal(formatNoteNameOnly(440), "A4");
  assert.equal(formatPitchNoteTabular(440), "A4   +0¢");
  assert.equal(formatPitchNote(Number.NaN), "—");
  assert.equal(formatPitchNoteTabular(Number.NaN), "—");
  assert.ok(Math.abs(snapFreqToSemitone(442) - 440) < 1e-6);

  const drawnTexts = [];
  const ctx = new Proxy(
    {},
    {
      get(target, key) {
        if (key === "measureText") return () => ({ width: 50 });
        if (key === "fillText") return (text, x, y) => drawnTexts.push({ text, x, y });
        return target[key] ?? (() => {});
      },
      set(target, key, val) {
        target[key] = val;
        return true;
      },
    },
  );
  drawSliceReadoutCard(ctx, {
    plot: { x: 0, y: 16, w: 200, h: 400 },
    padX: 8,
    innerW: 180,
    hoverPy: 100,
    borderColor: "rgba(56, 189, 248, 0.55)",
    row1Left: "440.0  Hz",
    row1Right: "A4   +0¢",
    row2Left: "-12.0 dB",
    row2Right: "φ +0.95",
    row2RightColor: "#34d399",
    col1Align: "right",
    layoutKey: "test:card",
    sampleRow2Left: "-140.0 dB",
    sampleRow2Right: "φ +1.00",
  });
  assert.deepEqual(
    drawnTexts.map((d) => d.text),
    ["440.0  Hz", "A4   +0¢", "-12.0 dB", "φ +0.95"],
  );
});

test("WheelGestureClassifier cleanly separates Windows Precision Touchpad 4 gestures from HiDPI mouse wheels", () => {
  const clf = new WheelGestureClassifier();

  // G1: Physical mouse wheel across 100% / 125% / 150% / 200% DPI (including 150% 5-line ±166.67)
  for (const [dY, wdY] of [
    [-166.67, 120],
    [166.67, -120],
    [100, -120],
    [80, -120],
    [66.67, -120],
    [50, -120],
  ]) {
    clf.reset();
    assert.equal(
      clf.classify({ deltaX: 0, deltaY: dY, deltaMode: 0, ctrlKey: false, wheelDeltaY: wdY }, 1000),
      "mouse_wheel",
      `expected mouse_wheel for dY=${dY} wdY=${wdY}`,
    );
  }

  // G2/G3: Touchpad 2-finger pure vertical slide (pixel-matched wheelDeltaY === -deltaY)
  clf.reset();
  for (let i = 0; i < 4; i++) {
    const dY = [6, 8, 16, 19][i];
    assert.equal(
      clf.classify({ deltaX: 0, deltaY: dY, deltaMode: 0, ctrlKey: false, wheelDeltaY: -dY }, 2000 + i * 10),
      "touchpad_pan",
    );
  }

  // G4/G5: Touchpad 2-finger horizontal & diagonal omnidirectional pan
  clf.reset();
  assert.equal(
    clf.classify({ deltaX: -29, deltaY: 0, deltaMode: 0, ctrlKey: false, wheelDeltaY: 0 }, 3000),
    "touchpad_pan",
  );
  assert.equal(
    clf.classify({ deltaX: -15, deltaY: 5, deltaMode: 0, ctrlKey: false, wheelDeltaY: -5 }, 3010),
    "touchpad_pan",
  );

  // G6/G7: Touchpad 2-finger pinch (ctrlKey=true, fractional dY, wdY=±120)
  clf.reset();
  const pinchSample = { deltaX: 0, deltaY: -6.71, deltaMode: 0, ctrlKey: true, wheelDeltaY: 120 };
  assert.equal(clf.classify(pinchSample, 4000), "pinch");
  assert.equal(isContinuousPinchDelta(pinchSample), true);
  assert.ok(computePinchZoomFactor(-6.71) < 1.0 && computePinchZoomFactor(4.93) > 1.0);
  // Physical Ctrl+MouseWheel stays discrete (not continuous pinch)
  assert.equal(isContinuousPinchDelta({ deltaY: 166.67, deltaMode: 0 }), false);
});
