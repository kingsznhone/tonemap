import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { stripTypeScriptTypes } from "node:module";
import test from "node:test";
import { parsePrefsJson } from "../src/bridge/prefs.ts";
import { computeFollowStep } from "../src/renderer/playhead_follow.ts";
import { createShortcutHandler } from "../src/ui/shortcuts.ts";

// Node requires explicit extensions for runtime imports; keep production bundler imports intact.
const freqScaleUrl = JSON.stringify(new URL("../src/renderer/freq_scale.ts", import.meta.url).href);
const loadWithFreqScale = async (relPath) => {
  const src = (await readFile(new URL(relPath, import.meta.url), "utf8")).replace(
    '"./freq_scale"',
    freqScaleUrl,
  );
  return import(`data:text/javascript;base64,${Buffer.from(stripTypeScriptTypes(src)).toString("base64")}`);
};
const { Viewport } = await loadWithFreqScale("../src/renderer/viewport.ts");
const { ViewportAnimator } = await loadWithFreqScale("../src/renderer/viewport_animator.ts");

test("computeFollowStep holds steady at full-song overview and clamps smoothly at intro/outro", () => {
  const cfg = { enabled: true, mode: "lock", lockRatio: 0.3 };

  // Full-song overview: stays at [0, 200] without moving
  const full = computeFollowStep({
    tStart: 0,
    tEnd: 200,
    durationSec: 200,
    playheadSec: 80,
    config: cfg,
    loopRange: null,
    dtSec: 0.016,
    catchupActive: false,
    wheelHoldActive: false,
    playing: true,
  });
  assert.equal(full.moved, false);
  assert.equal(full.tStart, 0);
  assert.equal(full.tEnd, 200);

  // Intro clamping: span = 20s, lockRatio = 0.3 -> locked at 6s; playhead at 3s clamps tStart = 0
  const intro = computeFollowStep({
    tStart: 0,
    tEnd: 20,
    durationSec: 200,
    playheadSec: 3,
    config: cfg,
    loopRange: null,
    dtSec: 0.016,
    catchupActive: false,
    wheelHoldActive: false,
    playing: true,
  });
  assert.equal(intro.moved, false);
  assert.equal(intro.tStart, 0);

  // Steady-state 1:1 lock past intro: playhead at 50s -> targetStart = 50 - 6 = 44s
  const steady = computeFollowStep({
    tStart: 43.9,
    tEnd: 63.9,
    durationSec: 200,
    playheadSec: 50,
    config: cfg,
    loopRange: null,
    dtSec: 0.016,
    catchupActive: false,
    wheelHoldActive: false,
    playing: true,
  });
  assert.equal(steady.moved, true);
  assert.equal(steady.catchupActive, false);
  assert.ok(Math.abs(steady.tStart - 44) < 1e-6);

  // Outro clamping: playhead at 198s -> targetStart = 192 clamped to 180
  const outro = computeFollowStep({
    tStart: 179.9,
    tEnd: 199.9,
    durationSec: 200,
    playheadSec: 198,
    config: cfg,
    loopRange: null,
    dtSec: 0.016,
    catchupActive: false,
    wheelHoldActive: false,
    playing: true,
  });
  assert.equal(outro.moved, true);
  assert.equal(outro.tStart, 180);
  assert.equal(outro.tEnd, 200);
});

test("computeFollowStep uses damped glide on catch-up, honors wheel hold, and snaps on huge jumps", () => {
  const cfg = { enabled: true, mode: "lock", lockRatio: 0.3 };

  // Wheel hold pauses movement while keeping catchupActive armed
  const held = computeFollowStep({
    tStart: 35,
    tEnd: 55,
    durationSec: 200,
    playheadSec: 50,
    config: cfg,
    loopRange: null,
    dtSec: 0.016,
    catchupActive: true,
    wheelHoldActive: true,
    playing: true,
  });
  assert.equal(held.moved, false);
  assert.equal(held.catchupActive, true);

  // Damped glide moves smoothly part-way from 35 toward target 44
  const glide = computeFollowStep({
    tStart: 35,
    tEnd: 55,
    durationSec: 200,
    playheadSec: 50,
    config: cfg,
    loopRange: null,
    dtSec: 0.016,
    catchupActive: true,
    wheelHoldActive: false,
    playing: true,
  });
  assert.equal(glide.moved, true);
  assert.equal(glide.catchupActive, true);
  assert.ok(glide.tStart > 35 && glide.tStart < 44);

  // Large jump (> 2 screens = > 40s away): snaps directly to target 144
  const jump = computeFollowStep({
    tStart: 10,
    tEnd: 30,
    durationSec: 200,
    playheadSec: 150,
    config: cfg,
    loopRange: null,
    dtSec: 0.016,
    catchupActive: true,
    wheelHoldActive: false,
    playing: true,
  });
  assert.equal(jump.moved, true);
  assert.equal(jump.catchupActive, false);
  assert.equal(jump.tStart, 144);
  assert.equal(jump.tEnd, 164);
});

test("computeFollowStep tracks moving playhead with zero velocity lag at deep zoom (20 ms / 50 ms)", () => {
  const cfg = { enabled: true, mode: "lock", lockRatio: 0.3 };
  const dt = 1 / 60;

  // 1) Steady-state 60 Hz playback at 20 ms zoom: never triggers false damped lag or lets playhead escape
  let tStart = 30.0 - 0.3 * 0.02;
  let tEnd = tStart + 0.02;
  let playhead = 30.0;
  let catchup = false;
  for (let i = 0; i < 60; i++) {
    playhead += dt;
    const step = computeFollowStep({
      tStart,
      tEnd,
      durationSec: 200,
      playheadSec: playhead,
      config: cfg,
      loopRange: null,
      dtSec: dt,
      catchupActive: catchup,
      wheelHoldActive: false,
      playing: true,
    });
    tStart = step.tStart;
    tEnd = step.tEnd;
    catchup = step.catchupActive;
    assert.equal(catchup, false);
    assert.ok(playhead >= tStart && playhead <= tEnd, `playhead escaped viewport at frame ${i}`);
    assert.ok(Math.abs(tStart - (playhead - 0.3 * 0.02)) < 1e-6);
  }

  // 2) Active catchup while playing at 50 ms zoom (playhead initially near right edge at 85%):
  //    velocity feedforward must converge to exact lockRatio (0.0 ms lag) without losing playhead
  let cStart = 30.0 - 0.85 * 0.05;
  let cEnd = cStart + 0.05;
  let cPlayhead = 30.0;
  let cCatchup = true;
  for (let i = 0; i < 60; i++) {
    cPlayhead += dt;
    const step = computeFollowStep({
      tStart: cStart,
      tEnd: cEnd,
      durationSec: 200,
      playheadSec: cPlayhead,
      config: cfg,
      loopRange: null,
      dtSec: dt,
      catchupActive: cCatchup,
      wheelHoldActive: false,
      playing: true,
    });
    cStart = step.tStart;
    cEnd = step.tEnd;
    cCatchup = step.catchupActive;
    assert.ok(cPlayhead >= cStart && cPlayhead <= cEnd, `playhead outran catchup at frame ${i}`);
  }
  assert.ok(Math.abs(cStart - (cPlayhead - 0.3 * 0.05)) < 1e-4, "catchup failed to converge to zero lag");
});

test("ViewportAnimator.zoomTime with forceLockRatio aligns zoomed page to live playhead at 8% margin", () => {
  const vp = new Viewport();
  vp.setBounds(200, 48000);
  vp.tStart = 30;
  vp.tEnd = 50;

  const anim = new ViewportAnimator();
  // Simulate Page Follow zoom re-alignment onto live playhead moving at 1x speed
  let ph = 31.5;
  anim.zoomTime(vp, 0.5, ph, true, 0.08, true);
  for (let i = 0; i < 60 && anim.isTimeActive; i++) {
    ph += 1 / 60;
    anim.step(vp, 1 / 60, ph);
  }
  assert.equal(anim.isTimeActive, false);
  const span = vp.tEnd - vp.tStart;
  assert.ok(Math.abs(span - 10) < 0.05);
  assert.ok(ph >= vp.tStart && ph <= vp.tEnd);
  assert.ok(Math.abs((ph - vp.tStart) / span - 0.08) < 1e-4);
});

test("computeFollowStep pauses scrolling when A-B selection fits in view, and flips cleanly in Page mode", () => {
  // A-B loop [40, 50] fully inside [35, 55]: hold steady without shaking
  const inLoop = computeFollowStep({
    tStart: 35,
    tEnd: 55,
    durationSec: 200,
    playheadSec: 49.5,
    config: { enabled: true, mode: "lock", lockRatio: 0.3 },
    loopRange: [40, 50],
    dtSec: 0.016,
    catchupActive: false,
    wheelHoldActive: false,
    playing: true,
  });
  assert.equal(inLoop.moved, false);

  // Page mode: inside page [20, 40] -> stays put
  const midPage = computeFollowStep({
    tStart: 20,
    tEnd: 40,
    durationSec: 200,
    playheadSec: 32,
    config: { enabled: true, mode: "page", lockRatio: 0.3 },
    loopRange: null,
    dtSec: 0.016,
    catchupActive: false,
    wheelHoldActive: false,
    playing: true,
  });
  assert.equal(midPage.moved, false);

  // Page mode: hits right edge (39.8 >= 20 + 20 * 0.985 = 39.7) -> flips with 8% leading margin
  const flip = computeFollowStep({
    tStart: 20,
    tEnd: 40,
    durationSec: 200,
    playheadSec: 39.8,
    config: { enabled: true, mode: "page", lockRatio: 0.3 },
    loopRange: null,
    dtSec: 0.016,
    catchupActive: false,
    wheelHoldActive: false,
    playing: true,
  });
  assert.equal(flip.moved, true);
  assert.ok(Math.abs(flip.tStart - (39.8 - 1.6)) < 1e-6);
  assert.ok(Math.abs(flip.tEnd - (39.8 + 18.4)) < 1e-6);
});

test("F / Shift+F shortcuts and follow prefs clamp cleanly", () => {
  let followToggles = 0;
  let modeToggles = 0;
  const noop = () => {};
  const handler = createShortcutHandler({
    onEscape: () => false,
    onTogglePlay: noop,
    onToggleLoop: noop,
    onToggleFollow: () => {
      followToggles++;
    },
    onToggleFollowMode: () => {
      modeToggles++;
    },
    onExport: noop,
    onSetScale: noop,
    onToggleTransformFamily: noop,
    onToggleHarmonics: noop,
    onZoomTime: noop,
    onZoomFreq: noop,
    onResetZoom: noop,
  });

  globalThis.HTMLInputElement ??= class {};
  globalThis.HTMLSelectElement ??= class {};
  globalThis.HTMLTextAreaElement ??= class {};
  globalThis.HTMLButtonElement ??= class {};
  globalThis.document ??= { activeElement: null };

  handler({
    target: null,
    ctrlKey: false,
    metaKey: false,
    altKey: false,
    shiftKey: false,
    key: "f",
    code: "KeyF",
    preventDefault: noop,
  });
  handler({
    target: null,
    ctrlKey: false,
    metaKey: false,
    altKey: false,
    shiftKey: true,
    key: "F",
    code: "KeyF",
    preventDefault: noop,
  });
  assert.equal(followToggles, 1);
  assert.equal(modeToggles, 1);

  const parsed = parsePrefsJson(
    JSON.stringify({ followEnabled: true, followMode: "page", followLockRatio: 0.99 }),
  );
  assert.equal(parsed.followEnabled, true);
  assert.equal(parsed.followMode, "page");
  assert.equal(parsed.followLockRatio, 0.9);
});

test("ViewportAnimator eases time/freq zoom non-linearly, stacks notches, and preserves playhead anchor", () => {
  const vp = new Viewport();
  vp.setBounds(200, 48000);
  vp.tStart = 44;
  vp.tEnd = 64; // 20s span, playhead at 50s -> ratio = 0.30

  const anim = new ViewportAnimator();
  // Stack two wheel zoom-in notches around live playhead locked at 0.30
  anim.zoomTime(vp, 1 / 1.22, 50, true, 0.3);
  anim.zoomTime(vp, 1 / 1.22, 50, true, 0.3);
  const expectedSpan = 20 / (1.22 * 1.22);

  // Mid-animation frame: moves partway and preserves exact 0.30 playhead screen ratio even as playhead advances
  const step1 = anim.step(vp, 0.016, 50.016);
  assert.equal(step1.timeChanged, true);
  assert.equal(step1.active, true);
  const midSpan = vp.tEnd - vp.tStart;
  assert.ok(midSpan < 20 && midSpan > expectedSpan);
  const midRatio = (50.016 - vp.tStart) / midSpan;
  assert.ok(Math.abs(midRatio - 0.3) < 1e-4);

  // Settle to target span
  let ph = 50.016;
  for (let i = 0; i < 40 && anim.isActive; i++) {
    ph += 0.016;
    anim.step(vp, 0.016, ph);
  }
  assert.equal(anim.isActive, false);
  assert.ok(Math.abs(vp.tEnd - vp.tStart - expectedSpan) < 1e-3);

  // Smooth frequency zoom on Mel scale converges cleanly
  vp.setFreqScale("mel");
  anim.zoomFreq(vp, 0.5, 2000);
  const fMid = anim.step(vp, 0.016, ph);
  assert.equal(fMid.freqChanged, true);
  assert.ok(vp.fMin > 0 && vp.fMax < 24000);

  // Smooth reset back to full bounds
  anim.animateFreqTo(vp, 0, 24000);
  for (let i = 0; i < 60 && anim.isFreqActive; i++) {
    anim.step(vp, 0.016, ph);
  }
  assert.equal(anim.isFreqActive, false);
  assert.ok(vp.fMin < 1 && Math.abs(vp.fMax - 24000) < 1);
});

test("ViewportAnimator cleanly overrides an in-flight resetZoom bounds animation on immediate wheel zoom", () => {
  const vp = new Viewport();
  vp.setBounds(200, 48000);
  vp.tStart = 60;
  vp.tEnd = 80; // zoomed in 20s

  const anim = new ViewportAnimator();
  // Simulate overview double-click -> resetZoom to [0, 200]
  anim.animateTimeTo(vp, 0, 200);
  assert.equal(anim.isTimeBoundsActive, true);
  anim.step(vp, 0.016, 70);
  const midResetSpan = vp.tEnd - vp.tStart;
  assert.ok(midResetSpan > 20 && midResetSpan < 200);

  // User immediately wheels to zoom in mid-animation -> must override bounds and shrink monotonically
  anim.zoomTime(vp, 1 / 1.28, 70, false);
  assert.equal(anim.isTimeBoundsActive, false);
  let prevSpan = vp.tEnd - vp.tStart;
  for (let i = 0; i < 15 && anim.isTimeActive; i++) {
    anim.step(vp, 0.016, 70);
    const curSpan = vp.tEnd - vp.tStart;
    assert.ok(curSpan <= prevSpan + 1e-6);
    prevSpan = curSpan;
  }
  assert.ok(prevSpan < midResetSpan);
});

test("ViewportAnimator smooth-pans time/freq on Shift+Wheel and Ctrl+Arrows, and snaps immediately when disabled", () => {
  const vp = new Viewport();
  vp.setBounds(200, 48000);
  vp.tStart = 40;
  vp.tEnd = 60;
  vp.setFreqScale("mel");
  vp.fMin = 500;
  vp.fMax = 4000;

  const anim = new ViewportAnimator();
  // Stack two Ctrl+Right time pans (+3s each = +6s total)
  assert.equal(anim.panTimeBy(vp, 3), true);
  assert.equal(anim.panTimeBy(vp, 3), true);
  anim.step(vp, 0.016, 50);
  assert.ok(vp.tStart > 40 && vp.tStart < 46);
  for (let i = 0; i < 40 && anim.isTimeActive; i++) {
    anim.step(vp, 0.016, 50);
  }
  assert.ok(Math.abs(vp.tStart - 46) < 1e-3);
  assert.ok(Math.abs(vp.tEnd - 66) < 1e-3);

  // Smooth Ctrl+Up frequency pan
  assert.equal(anim.panFreqByFraction(vp, 0.15), true);
  const fMid = anim.step(vp, 0.016, 50);
  assert.equal(fMid.freqChanged, true);
  assert.ok(vp.fMin > 500 && vp.fMax > 4000);

  // Global animation toggle OFF -> instant snap on pan & zoom, zero active animation
  anim.setEnabled(false);
  assert.equal(anim.isActive, false);
  const startBefore = vp.tStart;
  anim.panTimeBy(vp, 4);
  assert.equal(anim.isActive, false);
  assert.ok(Math.abs(vp.tStart - (startBefore + 4)) < 1e-4);

  const prefOff = parsePrefsJson(JSON.stringify({ smoothAnimations: false }));
  assert.equal(prefOff.smoothAnimations, false);
  const prefDefault = parsePrefsJson(null);
  assert.equal(prefDefault.smoothAnimations, true);
});
