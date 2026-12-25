import assert from "node:assert/strict";
import test from "node:test";
import { DEFAULT_PREFS, parsePrefsJson } from "../src/bridge/prefs.ts";
import { resolvePlotDoubleClick } from "../src/renderer/input_controller.ts";
import {
  clampZeroPadForWindow,
  defaultStftWindowSize,
  encodeQuantizedDb,
  formatNoteNameOnly,
  formatTimeSec,
  formatTimestampFull,
  formatWindowDurationMs,
  parseRtaBuffer,
  snapFreqToSemitone,
} from "../src/bridge/protocol.ts";
import { createShortcutHandler } from "../src/ui/shortcuts.ts";

test("defaultStftWindowSize scales by sample rate tiers (~85 ms physical window)", () => {
  assert.equal(defaultStftWindowSize(8000), 1024);
  assert.equal(defaultStftWindowSize(12000), 1024);
  assert.equal(defaultStftWindowSize(16000), 2048);
  assert.equal(defaultStftWindowSize(24000), 2048);
  assert.equal(defaultStftWindowSize(44100), 4096);
  assert.equal(defaultStftWindowSize(48000), 4096);
  assert.equal(defaultStftWindowSize(88200), 8192);
  assert.equal(defaultStftWindowSize(96000), 8192);
  assert.equal(defaultStftWindowSize(192000), 16384);
  assert.equal(defaultStftWindowSize(384000), 32768);
});

test("clampZeroPadForWindow unlocks 1x..8x across all 128..32768 windows (up to 262144 FFT)", () => {
  assert.equal(clampZeroPadForWindow(4096, 8), 8);
  assert.equal(clampZeroPadForWindow(8192, 8), 8);
  assert.equal(clampZeroPadForWindow(16384, 8), 8);
  assert.equal(clampZeroPadForWindow(32768, 8), 8);
  assert.equal(clampZeroPadForWindow(32768, 4), 4);
  assert.equal(clampZeroPadForWindow(32768, 2), 2);
  assert.equal(clampZeroPadForWindow(128, 8), 8);
});

test("formatWindowDurationMs renders crisp ms and s labels", () => {
  assert.equal(formatWindowDurationMs(128, 48000), "2.7 ms");
  assert.equal(formatWindowDurationMs(4096, 48000), "85 ms");
  assert.equal(formatWindowDurationMs(8192, 96000), "85 ms");
  assert.equal(formatWindowDurationMs(32768, 24000), "1.37 s");
});

test("formatTimeSec switches cleanly from MM:SS to H:MM:SS for multi-hour audio", () => {
  assert.equal(formatTimeSec(0), "00:00");
  assert.equal(formatTimeSec(65), "01:05");
  assert.equal(formatTimeSec(3599), "59:59");
  assert.equal(formatTimeSec(3600), "1:00:00");
  assert.equal(formatTimeSec(10865), "3:01:05");
  assert.equal(formatTimeSec(3661.25, true), "1:01:01.250");
  assert.equal(formatTimeSec(61.5, true), "01:01.500");
});

test("formatTimestampFull always formats as hh:mm:ss.fff", () => {
  assert.equal(formatTimestampFull(0), "00:00:00.000");
  assert.equal(formatTimestampFull(-5), "00:00:00.000");
  assert.equal(formatTimestampFull(Number.NaN), "00:00:00.000");
  assert.equal(formatTimestampFull(74.952), "00:01:14.952");
  assert.equal(formatTimestampFull(3661.25), "01:01:01.250");
  assert.equal(formatTimestampFull(36000.009), "10:00:00.009");
});

test("snapFreqToSemitone snaps to 12-TET A4=440 Hz semitones", () => {
  assert.ok(Math.abs(snapFreqToSemitone(444.2) - 440.0) < 1e-6);
  assert.ok(Math.abs(snapFreqToSemitone(435.0) - 440.0) < 1e-6);
  assert.equal(formatNoteNameOnly(snapFreqToSemitone(444.2)), "A4");
  assert.ok(Math.abs(snapFreqToSemitone(260.0) - 261.625565) < 1e-4);
  assert.equal(formatNoteNameOnly(snapFreqToSemitone(260.0)), "C4");
});

test("parseRtaBuffer decodes TMR1 meter-only and full stereo 4-curve payloads", () => {
  // 1. Meter-only 48-byte header
  const meterBuf = new ArrayBuffer(48);
  const mv = new DataView(meterBuf);
  mv.setUint8(0, 0x54);
  mv.setUint8(1, 0x4d);
  mv.setUint8(2, 0x52);
  mv.setUint8(3, 0x31); // TMR1
  mv.setUint32(4, 0x01, true); // stereo, no spectrum
  mv.setUint32(8, 0, true);
  mv.setFloat32(12, 24000, true);
  mv.setFloat32(16, 0.8, true); // peakL
  mv.setFloat32(20, 0.4, true); // peakR
  mv.setFloat32(24, 0.5, true); // rmsL
  mv.setFloat32(28, 0.2, true); // rmsR
  mv.setFloat32(32, 0.6, true); // peakM
  mv.setFloat32(36, 0.35, true); // rmsM
  mv.setFloat32(40, 0.75, true); // correlation
  mv.setFloat32(44, -0.5, true); // balance

  const meter = parseRtaBuffer(meterBuf);
  assert.ok(meter);
  assert.equal(meter.isStereo, true);
  assert.equal(meter.hasSpectrum, false);
  assert.equal(meter.bins, 0);
  assert.ok(Math.abs(meter.peakL - 0.8) < 1e-5);
  assert.ok(Math.abs(meter.peakR - 0.4) < 1e-5);
  assert.equal(meter.midDb, undefined);

  // 2. Full stereo 4-curve payload (4 bins per curve)
  const bins = 4;
  const fullBuf = new ArrayBuffer(48 + 4 * bins * 2);
  new Uint8Array(fullBuf, 0, 48).set(new Uint8Array(meterBuf));
  const fv = new DataView(fullBuf);
  fv.setUint32(4, 0x03, true); // stereo + hasSpectrum
  fv.setUint32(8, bins, true);
  const expectedDbs = [-12, -24, -6, -48];
  for (let c = 0; c < 4; c++) {
    const q = encodeQuantizedDb(expectedDbs[c]);
    for (let b = 0; b < bins; b++) {
      fv.setUint16(48 + (c * bins + b) * 2, q, true);
    }
  }
  const full = parseRtaBuffer(fullBuf);
  assert.ok(full);
  assert.equal(full.hasSpectrum, true);
  assert.equal(full.bins, bins);
  assert.ok(Math.abs(full.midDb[0] - -12) < 0.02);
  assert.ok(Math.abs(full.sideDb[0] - -24) < 0.02);
  assert.ok(Math.abs(full.leftDb[0] - -6) < 0.02);
  assert.ok(Math.abs(full.rightDb[0] - -48) < 0.02);

  // 3. 56-byte TMR1 header with kRtaFlagHasSideMeter (0x04)
  const sideBuf = new ArrayBuffer(56);
  new Uint8Array(sideBuf, 0, 48).set(new Uint8Array(meterBuf));
  const sv = new DataView(sideBuf);
  sv.setUint32(4, 0x01 | 0x04, true); // stereo | hasSideMeter
  sv.setFloat32(48, 0.42, true); // peakS
  sv.setFloat32(52, 0.28, true); // rmsS
  const sideMeter = parseRtaBuffer(sideBuf);
  assert.ok(sideMeter);
  assert.ok(Math.abs(sideMeter.peakS - 0.42) < 1e-5);
  assert.ok(Math.abs(sideMeter.rmsS - 0.28) < 1e-5);
});

test("parsePrefsJson validates bounds, preserves stereo_pan, and resets isolated channels", () => {
  const def1 = parsePrefsJson(null);
  const def2 = parsePrefsJson("{bad json");
  assert.deepEqual(def1, DEFAULT_PREFS);
  assert.deepEqual(def2, DEFAULT_PREFS);
  assert.notEqual(def1.collapsedPanels, DEFAULT_PREFS.collapsedPanels);
  assert.notEqual(def2.collapsedPanels, DEFAULT_PREFS.collapsedPanels);
  assert.equal("controls" in def1.collapsedPanels, false);

  const restored = parsePrefsJson(
    JSON.stringify({
      colormap: "magma",
      floorDb: -95,
      ceilingDb: -5,
      gamma: 1.4,
      freqScale: "log",
      sliceTilt: 6,
      sliceLiveMode: "lr",
      loopEnabled: true,
      volumePct: 190,
      volumeUnit: "db",
      clickAutoPlay: false,
      showSlicePeakPin: false,
      bandpassSlopeDb: 48,
      meterFollowChannel: false,
      meterRangeDb: 96,
      channelMode: "stereo_pan",
    }),
  );
  assert.equal(restored.colormap, "magma");
  assert.equal(restored.floorDb, -95);
  assert.equal(restored.ceilingDb, -5);
  assert.equal(restored.sliceTilt, 6);
  assert.equal(restored.sliceLiveMode, "lr");
  assert.equal(restored.loopEnabled, true);
  assert.equal(restored.volumePct, 190);
  assert.equal(restored.volumeUnit, "db");
  assert.equal(restored.clickAutoPlay, false);
  assert.equal(restored.showSlicePeakPin, false);
  assert.equal(restored.bandpassSlopeDb, 48);
  assert.equal(restored.meterFollowChannel, false);
  assert.equal(restored.meterRangeDb, 96);
  assert.equal(restored.channelMode, "stereo_pan");

  const isolated = parsePrefsJson(JSON.stringify({ channelMode: "side", floorDb: -20, ceilingDb: -40 }));
  assert.equal(isolated.channelMode, "mono_mix");
  assert.equal(isolated.floorDb, -30);
  assert.equal(isolated.ceilingDb, -24);

  // Wavelet and STFT 2D reassignment preferences are stored independently
  const splitSharpen = parsePrefsJson(
    JSON.stringify({
      transformMode: "multires",
      waveletReassigned2d: true,
      stftReassigned2d: false,
    }),
  );
  assert.equal(splitSharpen.waveletReassigned2d, true);
  assert.equal(splitSharpen.stftReassigned2d, false);

  const legacyStft = parsePrefsJson(JSON.stringify({ transformMode: "stft", reassigned2d: true }));
  assert.equal(legacyStft.stftReassigned2d, true);
  assert.equal(legacyStft.waveletReassigned2d, true);
});

test("shortcuts route Alt+Up/Down to frequency zoom, toggle loop on R, toggle transform on T, and route WASDX channels", () => {
  let loops = 0;
  let transforms = 0;
  const timeZoomFactors = [];
  const freqZoomFactors = [];
  let exports = 0;
  let harmonics = 0;
  let harmonicSnaps = 0;
  let harmonicPins = 0;
  let grids = 0;
  let stereoPans = 0;
  let sliceViews = 0;
  let waveStrips = 0;
  let slices = 0;
  let inspectors = 0;
  const channels = [];
  const pans = [];
  const freqPans = [];
  const seeks = [];
  const noop = () => {};
  const handler = createShortcutHandler({
    onEscape: () => false,
    onTogglePlay: noop,
    onToggleLoop: () => {
      loops++;
    },
    onExport: () => {
      exports++;
    },
    onSetScale: noop,
    onToggleTransformFamily: () => {
      transforms++;
    },
    onSelectChannelMonitor: (m) => {
      channels.push(m);
    },
    onToggleStereoPan: () => {
      stereoPans++;
    },
    onToggleSliceViewMode: () => {
      sliceViews++;
    },
    onToggleWaveStrip: () => {
      waveStrips++;
    },
    onToggleSlice: () => {
      slices++;
    },
    onToggleInspector: () => {
      inspectors++;
    },
    onPanTime: (f) => {
      pans.push(f);
    },
    onPanFreq: (f) => {
      freqPans.push(f);
    },
    onSeekDelta: (d) => {
      seeks.push(d);
    },
    onToggleHarmonics: () => {
      harmonics++;
    },
    onToggleHarmonicSnap: () => {
      harmonicSnaps++;
    },
    onPinHarmonics: () => {
      harmonicPins++;
    },
    onToggleGrid: () => {
      grids++;
    },
    onZoomTime: (factor) => {
      timeZoomFactors.push(factor);
    },
    onZoomFreq: (factor) => {
      freqZoomFactors.push(factor);
    },
    onResetZoom: noop,
  });

  // Ensure DOM element checks don't throw in Node
  globalThis.HTMLInputElement ??= class {};
  globalThis.HTMLSelectElement ??= class {};
  globalThis.HTMLTextAreaElement ??= class {};
  globalThis.HTMLButtonElement ??= class {};
  globalThis.document ??= { activeElement: null };

  let prevented = false;
  handler({
    target: null,
    ctrlKey: false,
    metaKey: false,
    altKey: true,
    shiftKey: false,
    key: "ArrowUp",
    code: "ArrowUp",
    preventDefault: () => {
      prevented = true;
    },
  });
  assert.equal(prevented, true);
  prevented = false;
  handler({
    target: null,
    ctrlKey: false,
    metaKey: false,
    altKey: true,
    shiftKey: false,
    key: "ArrowDown",
    code: "ArrowDown",
    preventDefault: () => {
      prevented = true;
    },
  });
  assert.equal(prevented, true);
  assert.deepEqual(freqZoomFactors, [0.65, 1.55]);

  // Ctrl+- no longer triggers frequency zoom
  prevented = false;
  handler({
    target: null,
    ctrlKey: true,
    metaKey: false,
    altKey: false,
    shiftKey: false,
    key: "-",
    code: "Minus",
    preventDefault: () => {
      prevented = true;
    },
  });
  assert.equal(prevented, false);
  assert.equal(freqZoomFactors.length, 2);

  // Alt+Right zooms in time, Alt+Left zooms out time
  prevented = false;
  handler({
    target: null,
    ctrlKey: false,
    metaKey: false,
    altKey: true,
    shiftKey: false,
    key: "ArrowRight",
    code: "ArrowRight",
    preventDefault: () => {
      prevented = true;
    },
  });
  assert.equal(prevented, true);
  prevented = false;
  handler({
    target: null,
    ctrlKey: false,
    metaKey: false,
    altKey: true,
    shiftKey: false,
    key: "ArrowLeft",
    code: "ArrowLeft",
    preventDefault: () => {
      prevented = true;
    },
  });
  assert.equal(prevented, true);
  assert.deepEqual(timeZoomFactors, [0.6, 1.65]);

  prevented = false;
  handler({
    target: null,
    ctrlKey: false,
    metaKey: false,
    altKey: false,
    shiftKey: false,
    key: "r",
    code: "KeyR",
    preventDefault: () => {
      prevented = true;
    },
  });
  assert.equal(prevented, true);
  assert.equal(loops, 1);

  prevented = false;
  handler({
    target: null,
    ctrlKey: false,
    metaKey: false,
    altKey: false,
    shiftKey: false,
    key: "t",
    code: "KeyT",
    preventDefault: () => {
      prevented = true;
    },
  });
  assert.equal(prevented, true);
  assert.equal(transforms, 1);

  for (const [code, key] of [
    ["KeyW", "Process"], // Works even when IME is active
    ["KeyA", "a"],
    ["KeyS", "s"],
    ["KeyD", "d"],
    ["KeyX", "x"],
  ]) {
    prevented = false;
    handler({
      target: null,
      ctrlKey: false,
      metaKey: false,
      altKey: false,
      shiftKey: false,
      key,
      code,
      preventDefault: () => {
        prevented = true;
      },
    });
    assert.equal(prevented, true);
  }
  assert.deepEqual(channels, ["mid", "left", "mono_mix", "right", "side"]);

  // V toggles Stereo Pan View (works with IME active; Ctrl+V does not toggle)
  prevented = false;
  handler({
    target: null,
    ctrlKey: false,
    metaKey: false,
    altKey: false,
    shiftKey: false,
    key: "Process",
    code: "KeyV",
    preventDefault: () => {
      prevented = true;
    },
  });
  assert.equal(prevented, true);
  assert.equal(stereoPans, 1);

  prevented = false;
  handler({
    target: null,
    ctrlKey: true,
    metaKey: false,
    altKey: false,
    shiftKey: false,
    key: "v",
    code: "KeyV",
    preventDefault: () => {
      prevented = true;
    },
  });
  assert.equal(prevented, false);
  assert.equal(stereoPans, 1);

  // Ctrl+S must still trigger export, never channel switch
  prevented = false;
  handler({
    target: null,
    ctrlKey: true,
    metaKey: false,
    altKey: false,
    shiftKey: false,
    key: "s",
    code: "KeyS",
    preventDefault: () => {
      prevented = true;
    },
  });
  assert.equal(prevented, true);
  assert.equal(exports, 1);
  assert.equal(channels.length, 5);

  // Ctrl+Arrows pan 2D view (+Shift fine); bare Left/Right seek audio (±5s, +Shift ±1s)
  for (const [key, shiftKey] of [
    ["ArrowLeft", false],
    ["ArrowRight", false],
    ["ArrowLeft", true],
    ["ArrowRight", true],
    ["ArrowUp", false],
    ["ArrowDown", false],
    ["ArrowUp", true],
    ["ArrowDown", true],
  ]) {
    prevented = false;
    handler({
      target: null,
      ctrlKey: true,
      metaKey: false,
      altKey: false,
      shiftKey,
      key,
      code: key,
      preventDefault: () => {
        prevented = true;
      },
    });
    assert.equal(prevented, true);
  }
  assert.deepEqual(pans, [-0.15, 0.15, -0.03, 0.03]);
  assert.deepEqual(freqPans, [0.15, -0.15, 0.03, -0.03]);

  for (const [key, shiftKey] of [
    ["ArrowLeft", false],
    ["ArrowRight", false],
    ["ArrowLeft", true],
    ["ArrowRight", true],
  ]) {
    prevented = false;
    handler({
      target: null,
      ctrlKey: false,
      metaKey: false,
      altKey: false,
      shiftKey,
      key,
      code: key,
      preventDefault: () => {
        prevented = true;
      },
    });
    assert.equal(prevented, true);
  }
  assert.deepEqual(seeks, [-5, 5, -1, 1]);

  // H = toggle harmonics, Ctrl+H = toggle semitone snap, Shift+H = pin harmonic ruler
  handler({
    target: null,
    ctrlKey: false,
    metaKey: false,
    altKey: false,
    shiftKey: false,
    key: "h",
    code: "KeyH",
    preventDefault: noop,
  });
  handler({
    target: null,
    ctrlKey: true,
    metaKey: false,
    altKey: false,
    shiftKey: false,
    key: "h",
    code: "KeyH",
    preventDefault: noop,
  });
  handler({
    target: null,
    ctrlKey: false,
    metaKey: false,
    altKey: false,
    shiftKey: true,
    key: "H",
    code: "KeyH",
    preventDefault: noop,
  });
  assert.equal(harmonics, 1);
  assert.equal(harmonicSnaps, 1);
  assert.equal(harmonicPins, 1);

  // G toggles coordinate grid; bare Alt calls preventDefault to avoid WebView2 menu-focus trap
  prevented = false;
  handler({
    target: null,
    ctrlKey: false,
    metaKey: false,
    altKey: false,
    shiftKey: false,
    key: "g",
    code: "KeyG",
    preventDefault: () => {
      prevented = true;
    },
  });
  assert.equal(prevented, true);
  assert.equal(grids, 1);

  // C toggles 2D Slice / Aurora Spatial Spectrogram
  prevented = false;
  handler({
    target: null,
    ctrlKey: false,
    metaKey: false,
    altKey: false,
    shiftKey: false,
    key: "c",
    code: "KeyC",
    preventDefault: () => {
      prevented = true;
    },
  });
  assert.equal(prevented, true);
  assert.equal(sliceViews, 1);

  // I / O / P toggle Overview strip, 2D Slice pane, and Inspector panel (works with IME; Ctrl+I/O/P ignored)
  for (const [code, key] of [
    ["KeyI", "Process"],
    ["KeyO", "o"],
    ["KeyP", "p"],
  ]) {
    prevented = false;
    handler({
      target: null,
      ctrlKey: false,
      metaKey: false,
      altKey: false,
      shiftKey: false,
      key,
      code,
      preventDefault: () => {
        prevented = true;
      },
    });
    assert.equal(prevented, true);
  }
  assert.deepEqual([waveStrips, slices, inspectors], [1, 1, 1]);

  for (const [code, key] of [
    ["KeyI", "i"],
    ["KeyO", "o"],
    ["KeyP", "p"],
  ]) {
    prevented = false;
    handler({
      target: null,
      ctrlKey: true,
      metaKey: false,
      altKey: false,
      shiftKey: false,
      key,
      code,
      preventDefault: () => {
        prevented = true;
      },
    });
    assert.equal(prevented, false);
  }
  assert.deepEqual([waveStrips, slices, inspectors], [1, 1, 1]);

  // Range slider focus must not block global shortcuts (Space/R/I/O/P/etc.), while keeping bare arrow nudging
  let plays = 0;
  let sliderBlurred = false;
  class MockRangeInput extends globalThis.HTMLInputElement {
    type = "range";
    blur() {
      sliderBlurred = true;
    }
  }
  const rangeEl = new MockRangeInput();
  const prevActive = globalThis.document.activeElement;
  globalThis.document.activeElement = rangeEl;

  const sliderHandler = createShortcutHandler({
    onEscape: () => false,
    onTogglePlay: () => {
      plays++;
    },
    onToggleLoop: noop,
    onExport: noop,
    onSetScale: noop,
    onToggleTransformFamily: noop,
    onToggleHarmonics: noop,
    onSeekDelta: () => {
      seeks.push(999);
    },
    onZoomTime: noop,
    onZoomFreq: noop,
    onResetZoom: noop,
  });

  // Bare ArrowLeft while range slider is Tab-focused passes through to slider (not intercepted)
  prevented = false;
  sliderHandler({
    target: rangeEl,
    ctrlKey: false,
    metaKey: false,
    altKey: false,
    shiftKey: false,
    key: "ArrowLeft",
    code: "ArrowLeft",
    preventDefault: () => {
      prevented = true;
    },
  });
  assert.equal(prevented, false);

  // Space while range slider is focused still toggles playback and blurs the slider
  prevented = false;
  sliderHandler({
    target: rangeEl,
    ctrlKey: false,
    metaKey: false,
    altKey: false,
    shiftKey: false,
    key: " ",
    code: "Space",
    preventDefault: () => {
      prevented = true;
    },
  });
  assert.equal(prevented, true);
  assert.equal(plays, 1);
  assert.equal(sliderBlurred, true);

  // Text input still blocks global shortcuts
  class MockTextInput extends globalThis.HTMLInputElement {
    type = "text";
  }
  prevented = false;
  sliderHandler({
    target: new MockTextInput(),
    ctrlKey: false,
    metaKey: false,
    altKey: false,
    shiftKey: false,
    key: " ",
    code: "Space",
    preventDefault: () => {
      prevented = true;
    },
  });
  assert.equal(prevented, false);
  assert.equal(plays, 1);
  globalThis.document.activeElement = prevActive;

  // Tab and Shift+Tab are suppressed in the main workspace to avoid accidental focus hopping
  for (const shiftKey of [false, true]) {
    prevented = false;
    handler({
      target: null,
      ctrlKey: false,
      metaKey: false,
      altKey: false,
      shiftKey,
      key: "Tab",
      code: "Tab",
      preventDefault: () => {
        prevented = true;
      },
    });
    assert.equal(prevented, true);
  }

  prevented = false;
  handler({
    target: null,
    ctrlKey: false,
    metaKey: false,
    altKey: true,
    shiftKey: false,
    key: "Alt",
    code: "AltLeft",
    preventDefault: () => {
      prevented = true;
    },
  });
  assert.equal(prevented, true);
});

test("resolvePlotDoubleClick enforces the 3x3 modifier x selection matrix", () => {
  const fullVp = { tStart: 0, tEnd: 120, durationSec: 120, fMin: 0, fMax: 24000, nyquistHz: 24000 };
  const zoomVp = { tStart: 30, tEnd: 60, durationSec: 120, fMin: 300, fMax: 5000, nyquistHz: 24000 };
  const timeSel = { t0: 20, t1: 40, f0: 0, f1: 24000, hasFreqBand: false };
  const soloSel = { t0: 20, t1: 40, f0: 500, f1: 4000, hasFreqBand: true };
  const fullSel = { t0: 0, t1: 120, f0: 0, f1: 24000, hasFreqBand: false };

  // Row 1: bare double-click -> only zooms when inside an active selection
  assert.deepEqual(resolvePlotDoubleClick("none", null, false, fullVp), { kind: "none" });
  assert.deepEqual(resolvePlotDoubleClick("none", timeSel, false, fullVp), { kind: "none" });
  assert.deepEqual(resolvePlotDoubleClick("none", timeSel, true, fullVp), { kind: "zoom_to_selection" });

  // Row 2: Ctrl+Double-Click
  assert.deepEqual(resolvePlotDoubleClick("ctrl", null, false, zoomVp), {
    kind: "set_selection",
    box: { t0: 30, t1: 60, f0: 0, f1: 24000, hasFreqBand: false },
    isEdit: false,
  });
  assert.deepEqual(resolvePlotDoubleClick("ctrl", timeSel, false, zoomVp), {
    kind: "set_selection",
    box: { t0: 30, t1: 60, f0: 0, f1: 24000, hasFreqBand: false },
    isEdit: false,
  });
  assert.deepEqual(resolvePlotDoubleClick("ctrl", soloSel, true, fullVp), {
    kind: "set_selection",
    box: { t0: 20, t1: 40, f0: 0, f1: 24000, hasFreqBand: false },
    isEdit: true,
  });
  assert.deepEqual(resolvePlotDoubleClick("ctrl", timeSel, true, fullVp), { kind: "none" });
  assert.deepEqual(resolvePlotDoubleClick("ctrl", fullSel, true, zoomVp), {
    kind: "set_selection",
    box: { t0: 30, t1: 60, f0: 0, f1: 24000, hasFreqBand: false },
    isEdit: false,
  });

  // Row 3: Alt+Double-Click
  assert.deepEqual(resolvePlotDoubleClick("alt", null, false, zoomVp), {
    kind: "set_selection",
    box: { t0: 30, t1: 60, f0: 300, f1: 5000, hasFreqBand: true },
    isEdit: false,
  });
  assert.deepEqual(resolvePlotDoubleClick("alt", timeSel, false, zoomVp), {
    kind: "set_selection",
    box: { t0: 30, t1: 60, f0: 300, f1: 5000, hasFreqBand: true },
    isEdit: false,
  });
  assert.deepEqual(resolvePlotDoubleClick("alt", timeSel, true, zoomVp), {
    kind: "set_selection",
    box: { t0: 20, t1: 40, f0: 300, f1: 5000, hasFreqBand: true },
    isEdit: true,
  });
});

test("createShortcutHandler ignores key-repeat on discrete toggles while keeping continuous zoom/pan/seek", () => {
  let toggles = 0;
  let zooms = 0;
  let pans = 0;
  let seeks = 0;
  const bump = () => {
    toggles++;
  };
  const handler = createShortcutHandler({
    onEscape: () => {
      toggles++;
      return true;
    },
    onTogglePlay: bump,
    onToggleLoop: bump,
    onToggleFollow: bump,
    onToggleFollowMode: bump,
    onExport: bump,
    onSetScale: bump,
    onToggleTransformFamily: bump,
    onToggleHarmonics: bump,
    onToggleHarmonicSnap: bump,
    onPinHarmonics: bump,
    onToggleGrid: bump,
    onSelectChannelMonitor: bump,
    onToggleStereoPan: bump,
    onToggleSliceViewMode: bump,
    onToggleMainViewMode: bump,
    onToggleWaveStrip: bump,
    onToggleSlice: bump,
    onToggleInspector: bump,
    onPanTime: () => {
      pans++;
    },
    onPanFreq: () => {
      pans++;
    },
    onSeekDelta: () => {
      seeks++;
    },
    onZoomTime: () => {
      zooms++;
    },
    onZoomFreq: () => {
      zooms++;
    },
    onResetZoom: bump,
  });

  const fire = (spec) => {
    let prevented = false;
    handler({
      target: null,
      ctrlKey: false,
      metaKey: false,
      altKey: false,
      shiftKey: false,
      repeat: false,
      preventDefault: () => {
        prevented = true;
      },
      ...spec,
    });
    return prevented;
  };

  // Discrete toggles fire on initial press (repeat: false) and ignore repeat: true
  const discreteKeys = [
    { key: "Tab", code: "Tab" },
    { key: " ", code: "Space" },
    { key: "t", code: "KeyT" },
    { key: "r", code: "KeyR" },
    { key: "f", code: "KeyF" },
    { key: "v", code: "KeyV" },
    { key: "c", code: "KeyC" },
    { key: "i", code: "KeyI" },
    { key: "o", code: "KeyO" },
    { key: "p", code: "KeyP" },
    { key: "g", code: "KeyG" },
    { key: "h", code: "KeyH" },
    { key: "1", code: "Digit1" },
    { key: "0", code: "Digit0" },
    { key: "s", code: "KeyS", ctrlKey: true },
  ];
  for (const k of discreteKeys) {
    const before = toggles;
    fire({ ...k, repeat: false });
    assert.equal(toggles, before + 1, `expected initial press for ${k.code}`);
    fire({ ...k, repeat: true });
    assert.equal(toggles, before + 1, `expected repeat ignored for ${k.code}`);
  }
  // Tab repeat still calls preventDefault so focus never escapes
  assert.equal(fire({ key: "Tab", code: "Tab", repeat: true }), true);

  // Continuous navigation & zoom shortcuts still repeat smoothly when held
  fire({ key: "+", code: "Equal", repeat: true });
  fire({ key: "-", code: "Minus", repeat: true });
  fire({ key: "ArrowUp", code: "ArrowUp", altKey: true, repeat: true });
  fire({ key: "ArrowRight", code: "ArrowRight", ctrlKey: true, repeat: true });
  fire({ key: "ArrowRight", code: "ArrowRight", repeat: true });
  assert.equal(zooms, 3);
  assert.equal(pans, 1);
  assert.equal(seeks, 1);
});
