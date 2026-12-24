export type FollowMode = "lock" | "page";

export interface FollowConfig {
  enabled: boolean;
  mode: FollowMode;
  /** Target horizontal playhead anchor fraction inside the spectrogram plot [0.10 .. 0.90]. */
  lockRatio: number;
}

export interface FollowStepInput {
  tStart: number;
  tEnd: number;
  durationSec: number;
  playheadSec: number;
  config: FollowConfig;
  loopRange: readonly [number, number] | null;
  dtSec: number;
  catchupActive: boolean;
  wheelHoldActive: boolean;
  /** True when audio is actively playing; when paused, only explicit catch-up glides move the camera. */
  playing: boolean;
  /** When false, disables damped catch-up gliding and snaps immediately to the target position. */
  smoothMotion?: boolean;
}

export interface FollowStepResult {
  tStart: number;
  tEnd: number;
  moved: boolean;
  catchupActive: boolean;
}

export const FOLLOW_LOCK_RATIO_MIN = 0.1;
export const FOLLOW_LOCK_RATIO_MAX = 0.9;
export const FOLLOW_LOCK_RATIO_DEFAULT = 0.3;

export function clampFollowLockRatio(ratio: number): number {
  if (!Number.isFinite(ratio)) return FOLLOW_LOCK_RATIO_DEFAULT;
  return Math.min(FOLLOW_LOCK_RATIO_MAX, Math.max(FOLLOW_LOCK_RATIO_MIN, ratio));
}

/**
 * Pure playhead-follow camera integrator supporting:
 * - Natural edge clamping (full-song overview, track intro, and track outro require zero special jumps)
 * - Smooth exponential catch-up when zooming in, seeking, or adjusting the lock slider
 * - Zero-lag 1:1 locked scrolling during steady-state playback
 * - Crisp page turns with an 8% leading margin in Page mode
 * - Silent suspension while an A-B loop selection already fits completely inside the current viewport
 */
export function computeFollowStep(input: FollowStepInput): FollowStepResult {
  const {
    tStart,
    tEnd,
    durationSec,
    playheadSec,
    config,
    loopRange,
    dtSec,
    catchupActive,
    wheelHoldActive,
    playing,
    smoothMotion = true,
  } = input;

  if (!config.enabled || durationSec <= 0.05) {
    return { tStart, tEnd, moved: false, catchupActive: false };
  }

  const span = Math.min(durationSec, Math.max(1e-5, tEnd - tStart));
  // Full-song overview: nothing to scroll; stay armed so zooming in seamlessly engages follow.
  if (span >= durationSec - 1e-4) {
    return { tStart: 0, tEnd: durationSec, moved: false, catchupActive: false };
  }

  // If an A-B selection is active and fits entirely inside the visible viewport, hold steady
  // so looping B -> A never shakes the spectrogram back and forth.
  if (
    loopRange &&
    loopRange[1] > loopRange[0] &&
    loopRange[0] >= tStart - 1e-4 &&
    loopRange[1] <= tEnd + 1e-4
  ) {
    return { tStart, tEnd, moved: false, catchupActive: false };
  }

  const maxStart = Math.max(0, durationSec - span);

  if (config.mode === "page") {
    if (!playing && !catchupActive) {
      return { tStart, tEnd, moved: false, catchupActive: false };
    }
    const rightEdge = tStart + span * 0.985;
    if (playheadSec < tStart - 1e-4 || playheadSec >= rightEdge) {
      const nextStart = Math.max(0, Math.min(maxStart, playheadSec - span * 0.08));
      const moved = Math.abs(nextStart - tStart) > 1e-5;
      return {
        tStart: nextStart,
        tEnd: nextStart + span,
        moved,
        catchupActive: false,
      };
    }
    return { tStart, tEnd, moved: false, catchupActive: false };
  }

  // Smooth Lock mode
  if (wheelHoldActive) {
    return { tStart, tEnd, moved: false, catchupActive: true };
  }

  if (!playing && !catchupActive) {
    return { tStart, tEnd, moved: false, catchupActive: false };
  }

  const p = clampFollowLockRatio(config.lockRatio);
  const targetStart = Math.max(0, Math.min(maxStart, playheadSec - p * span));
  const diff = targetStart - tStart;
  const absDiff = Math.abs(diff);

  if (absDiff <= Math.max(1e-7, Math.min(1e-5, span * 0.00025))) {
    return {
      tStart: targetStart,
      tEnd: targetStart + span,
      moved: absDiff > Math.min(1e-6, span * 0.0001),
      catchupActive: false,
    };
  }

  // Large jump (> 2 screens): snap directly to avoid fetching dozens of intermediate tiles.
  if (absDiff > span * 2.0) {
    return {
      tStart: targetStart,
      tEnd: targetStart + span,
      moved: true,
      catchupActive: false,
    };
  }

  // Engage damped glide if explicitly catching up OR if a sudden moderate offset appeared
  // (e.g. seek, loop wrap, or freshly armed follow while playhead is offset from target).
  // Guard with `dt * 3.0` so normal 1x playback steps at deep zoom (e.g. 20 ms span at 60 Hz)
  // never falsely trigger catch-up damping.
  const dt = Math.min(0.1, Math.max(0.001, dtSec));
  const jumpThreshold = Math.max(span * 0.12, dt * 3.0);
  const useDampedGlide = smoothMotion && (catchupActive || absDiff > jumpThreshold);
  if (useDampedGlide) {
    const tau = 0.075;
    const alpha = 1 - Math.exp(-dt / tau);
    // Velocity feedforward while playing: advance the camera at 1x playback speed (+dt) while
    // exponentially decaying only the positional error so steady-state lag converges to 0.0 ms
    // (without feedforward, first-order damping lags by v*tau = 75-85 ms and lets the playhead
    // run off the right edge of deep-zoom viewports).
    const baseStart = playing ? Math.min(maxStart, tStart + dt) : tStart;
    const residual = targetStart - baseStart;
    const nextStart = Math.max(0, Math.min(maxStart, baseStart + residual * alpha));
    const rem = Math.abs(targetStart - nextStart);
    if (rem <= Math.max(1e-7, Math.min(1e-5, span * 0.001))) {
      return {
        tStart: targetStart,
        tEnd: targetStart + span,
        moved: true,
        catchupActive: false,
      };
    }
    return {
      tStart: nextStart,
      tEnd: nextStart + span,
      moved: true,
      catchupActive: true,
    };
  }

  // Steady-state locked tracking: 1:1 zero-lag lock at exact lockRatio.
  return {
    tStart: targetStart,
    tEnd: targetStart + span,
    moved: true,
    catchupActive: false,
  };
}
