import type { FrequencyScale } from "../bridge/protocol";
import { hzToScaleCoord, minFreqForScale, minSpanForScale, scaleCoordToHz } from "./freq_scale";
import type { Viewport } from "./viewport";

function minScaleBounds(
  nyquistHz: number,
  scale: FrequencyScale,
): {
  minS: number;
  maxS: number;
  minSpanS: number;
} {
  const minHz = minFreqForScale(scale);
  const minS = hzToScaleCoord(minHz, scale);
  const maxS = hzToScaleCoord(Math.max(minHz + 50, nyquistHz), scale);
  const minSpanS = minSpanForScale(scale);
  return { minS, maxS, minSpanS: Math.min(minSpanS, Math.max(1e-4, maxS - minS)) };
}

export interface ViewportAnimStepResult {
  timeChanged: boolean;
  freqChanged: boolean;
  active: boolean;
}

/**
 * Non-linear exponential log-span viewport animator for silky 60–240 fps zoom & fit transitions.
 * - Wheel / keyboard zoom stacks multiplicatively in log-span space (tau = 58 ms -> ~140 ms crisp ease-out)
 * - Anchor point (mouse cursor or live locked playhead) remains pixel-invariant on every frame
 * - Fit / Zoom-to-Selection / Box-Zoom smoothly ease both axes (tau = 72 ms -> ~180 ms)
 * - Automatically snaps instantaneously when prefers-reduced-motion is enabled
 */
export class ViewportAnimator {
  private enabled = true;
  private timeActive = false;
  private timeMode: "anchor" | "playhead" | "bounds" = "anchor";
  private timeTargetSpan = 10;
  private timeAnchorSec = 0;
  private timeAnchorRatio = 0.5;
  private timePlayheadLockRatio: number | null = null;
  private timePlayheadForceRatio = false;
  private timeTargetStart = 0;
  private timeTargetEnd = 10;
  private timeTau = 0.036;

  private freqActive = false;
  private freqMode: "anchor" | "bounds" = "anchor";
  private freqScale: FrequencyScale = "mel";
  private freqTargetSpanS = 1000;
  private freqAnchorS = 500;
  private freqAnchorRatio = 0.5;
  private freqTargetS0 = 0;
  private freqTargetS1 = 1000;
  private freqTau = 0.036;

  get isActive(): boolean {
    return this.timeActive || this.freqActive;
  }

  setEnabled(enabled: boolean): void {
    this.enabled = enabled;
    if (!enabled) {
      this.cancelAll();
    }
  }

  get isTimeActive(): boolean {
    return this.timeActive;
  }

  get isTimeBoundsActive(): boolean {
    return this.timeActive && this.timeMode === "bounds";
  }

  get isFreqActive(): boolean {
    return this.freqActive;
  }

  getTargetTimeSpan(vp: Viewport): number {
    return this.timeActive ? this.timeTargetSpan : Math.max(vp.minTimeSpanSec, vp.tEnd - vp.tStart);
  }

  cancelTime(): void {
    this.timeActive = false;
  }

  cancelFreq(): void {
    this.freqActive = false;
  }

  cancelAll(): void {
    this.timeActive = false;
    this.freqActive = false;
  }

  private shouldAnimate(): boolean {
    if (!this.enabled) return false;
    if (typeof window === "undefined" || typeof window.matchMedia !== "function") return true;
    return !window.matchMedia("(prefers-reduced-motion: reduce)").matches;
  }

  /** Stacks a multiplicative time zoom around `anchorSec` (or dynamically around live playhead when `lockPlayhead`). */
  zoomTime(
    vp: Viewport,
    factor: number,
    anchorSec: number,
    lockPlayhead = false,
    playheadLockRatio?: number,
    forceLockRatio = false,
  ): void {
    const curSpan = Math.max(vp.minTimeSpanSec, vp.tEnd - vp.tStart);
    if (!this.shouldAnimate()) {
      this.timeActive = false;
      if (lockPlayhead && forceLockRatio && playheadLockRatio !== undefined) {
        const nextSpan = Math.min(vp.durationSec, Math.max(vp.minTimeSpanSec, curSpan * factor));
        const r = Math.max(0.05, Math.min(0.95, playheadLockRatio));
        vp.tStart = Math.max(0, Math.min(vp.durationSec - nextSpan, anchorSec - r * nextSpan));
        vp.tEnd = vp.tStart + nextSpan;
        vp.clamp();
      } else {
        vp.zoomTime(factor, anchorSec);
      }
      return;
    }

    const baseSpan = this.timeActive && this.timeMode !== "bounds" ? this.timeTargetSpan : curSpan;
    const nextSpan = Math.min(vp.durationSec, Math.max(vp.minTimeSpanSec, baseSpan * factor));
    const clampedAnchor = Math.max(0, Math.min(vp.durationSec, anchorSec));
    const ratio = (clampedAnchor - vp.tStart) / Math.max(1e-9, curSpan);

    this.timeActive = true;
    this.timeMode = lockPlayhead ? "playhead" : "anchor";
    this.timeTargetSpan = nextSpan;
    this.timeAnchorSec = clampedAnchor;
    this.timeAnchorRatio = Math.max(0, Math.min(1, ratio));
    this.timePlayheadLockRatio =
      lockPlayhead && playheadLockRatio !== undefined
        ? Math.max(0.05, Math.min(0.95, playheadLockRatio))
        : null;
    this.timePlayheadForceRatio = lockPlayhead && forceLockRatio && this.timePlayheadLockRatio !== null;
    this.timeTau = 0.036;
  }

  /** Smoothly animates the time window to explicit bounds `[tStart, tEnd]` (Fit, Zoom-to-Selection, Box-Zoom). */
  animateTimeTo(vp: Viewport, tStart: number, tEnd: number, tau = 0.048): void {
    let span = Math.min(vp.durationSec, Math.max(vp.minTimeSpanSec, tEnd - tStart));
    const s0 = Math.max(0, Math.min(vp.durationSec - span, tStart));
    const s1 = s0 + span;
    if (!this.shouldAnimate()) {
      this.timeActive = false;
      vp.tStart = s0;
      vp.tEnd = s1;
      vp.clamp();
      return;
    }
    const eps = Math.min(1e-5, vp.minTimeSpanSec * 0.01);
    if (Math.abs(s0 - vp.tStart) < eps && Math.abs(s1 - vp.tEnd) < eps) {
      this.timeActive = false;
      return;
    }
    this.timeActive = true;
    this.timeMode = "bounds";
    this.timeTargetStart = s0;
    this.timeTargetEnd = s1;
    this.timeTargetSpan = span;
    this.timeTau = tau;
  }

  /** Smoothly pans the time window by `deltaSec`, stacking cleanly on rapid Shift+Wheel or Ctrl+Arrows. */
  panTimeBy(vp: Viewport, deltaSec: number): boolean {
    const dur = vp.durationSec;
    const baseSpan =
      this.timeActive && this.timeMode === "bounds"
        ? Math.min(dur, Math.max(vp.minTimeSpanSec, this.timeTargetSpan))
        : Math.min(dur, Math.max(vp.minTimeSpanSec, vp.tEnd - vp.tStart));
    if (baseSpan >= dur - 1e-4) return false;

    const baseStart = this.timeActive && this.timeMode === "bounds" ? this.timeTargetStart : vp.tStart;
    const nextStart = Math.max(0, Math.min(dur - baseSpan, baseStart + deltaSec));
    if (Math.abs(nextStart - baseStart) < Math.min(1e-6, vp.minTimeSpanSec * 0.005)) return false;
    this.animateTimeTo(vp, nextStart, nextStart + baseSpan, 0.036);
    return true;
  }

  /** Stacks a multiplicative frequency zoom in perceptual scale-space (`mel` / `log` / `linear`). */
  zoomFreq(vp: Viewport, factor: number, anchorHz: number): void {
    const scale = vp.freqScale;
    if (!this.shouldAnimate()) {
      this.freqActive = false;
      vp.zoomFreq(factor, anchorHz);
      return;
    }

    const { minS, maxS, minSpanS } = minScaleBounds(vp.nyquistHz, scale);
    const curS0 = hzToScaleCoord(vp.fMin, scale);
    const curS1 = hzToScaleCoord(vp.fMax, scale);
    const curSpanS = Math.max(minSpanS, curS1 - curS0);
    const maxSpanS = Math.max(minSpanS, maxS - minS);

    const baseSpanS =
      this.freqActive && this.freqMode === "anchor" && this.freqScale === scale
        ? this.freqTargetSpanS
        : curSpanS;
    const nextSpanS = Math.min(maxSpanS, Math.max(minSpanS, baseSpanS * factor));
    const anchorS = Math.max(minS, Math.min(maxS, hzToScaleCoord(anchorHz, scale)));
    const ratio = (anchorS - curS0) / Math.max(1e-9, curSpanS);

    this.freqActive = true;
    this.freqMode = "anchor";
    this.freqScale = scale;
    this.freqTargetSpanS = nextSpanS;
    this.freqAnchorS = anchorS;
    this.freqAnchorRatio = Math.max(0, Math.min(1, ratio));
    this.freqTau = 0.036;
  }

  /** Smoothly animates the frequency window to explicit Hz bounds `[fMin, fMax]` (Reset Freq, Box-Zoom, Zoom-to-Selection). */
  animateFreqTo(vp: Viewport, fMin: number, fMax: number, tau = 0.048): void {
    const scale = vp.freqScale;
    const { minS, maxS, minSpanS } = minScaleBounds(vp.nyquistHz, scale);
    let s0 = Math.max(minS, Math.min(maxS, hzToScaleCoord(fMin, scale)));
    let s1 = Math.max(minS, Math.min(maxS, hzToScaleCoord(fMax, scale)));
    if (s1 < s0) [s0, s1] = [s1, s0];
    const spanS = Math.max(minSpanS, s1 - s0);
    s0 = Math.max(minS, Math.min(maxS - spanS, s0));
    s1 = s0 + spanS;

    if (!this.shouldAnimate()) {
      this.freqActive = false;
      vp.fMin = scaleCoordToHz(s0, scale);
      vp.fMax = scaleCoordToHz(s1, scale);
      vp.clamp();
      return;
    }

    const curS0 = hzToScaleCoord(vp.fMin, scale);
    const curS1 = hzToScaleCoord(vp.fMax, scale);
    if (Math.abs(s0 - curS0) < 1e-4 && Math.abs(s1 - curS1) < 1e-4) {
      this.freqActive = false;
      return;
    }

    this.freqActive = true;
    this.freqMode = "bounds";
    this.freqScale = scale;
    this.freqTargetS0 = s0;
    this.freqTargetS1 = s1;
    this.freqTargetSpanS = spanS;
    this.freqTau = tau;
  }

  /** Smoothly pans the frequency axis by `fraction` of its current scale-space span (Ctrl+Up/Down). */
  panFreqByFraction(vp: Viewport, fraction: number): boolean {
    const scale = vp.freqScale;
    const { minS, maxS, minSpanS } = minScaleBounds(vp.nyquistHz, scale);
    const maxSpanS = Math.max(minSpanS, maxS - minS);
    const useTarget = this.freqActive && this.freqMode === "bounds" && this.freqScale === scale;
    const baseS0 = useTarget ? this.freqTargetS0 : hzToScaleCoord(vp.fMin, scale);
    const baseS1 = useTarget ? this.freqTargetS1 : hzToScaleCoord(vp.fMax, scale);
    const baseSpanS = Math.min(maxSpanS, Math.max(minSpanS, baseS1 - baseS0));
    if (baseSpanS >= maxSpanS - 1e-4) return false;

    const nextS0 = Math.max(minS, Math.min(maxS - baseSpanS, baseS0 + fraction * baseSpanS));
    if (Math.abs(nextS0 - baseS0) < 1e-5) return false;
    const nextS1 = nextS0 + baseSpanS;

    if (!this.shouldAnimate()) {
      this.freqActive = false;
      vp.fMin = scaleCoordToHz(nextS0, scale);
      vp.fMax = scaleCoordToHz(nextS1, scale);
      vp.clamp();
      return true;
    }

    this.freqActive = true;
    this.freqMode = "bounds";
    this.freqScale = scale;
    this.freqTargetS0 = nextS0;
    this.freqTargetS1 = nextS1;
    this.freqTargetSpanS = baseSpanS;
    this.freqTau = 0.036;
    return true;
  }

  /** Advances active non-linear zoom/pan animations by `dtSec` and updates `vp` in place. */
  step(vp: Viewport, dtSec: number, livePlayheadSec: number): ViewportAnimStepResult {
    const dt = Math.min(0.08, Math.max(0.001, dtSec));
    let timeChanged = false;
    let freqChanged = false;

    if (this.timeActive) {
      const alpha = 1 - Math.exp(-dt / this.timeTau);
      const curSpan = Math.max(vp.minTimeSpanSec, vp.tEnd - vp.tStart);
      const prevStart = vp.tStart;
      const prevEnd = vp.tEnd;

      if (this.timeMode === "bounds") {
        const logCur = Math.log(curSpan);
        const logTgt = Math.log(Math.max(vp.minTimeSpanSec, this.timeTargetSpan));
        const curCenter = 0.5 * (vp.tStart + vp.tEnd);
        const tgtCenter = 0.5 * (this.timeTargetStart + this.timeTargetEnd);

        const nextSpan = Math.exp(logCur + (logTgt - logCur) * alpha);
        const nextCenter = curCenter + (tgtCenter - curCenter) * alpha;
        const done =
          Math.abs(logTgt - logCur) < 0.0015 &&
          Math.abs(tgtCenter - curCenter) < Math.max(1e-7, Math.min(1e-4, this.timeTargetSpan * 0.0008));

        if (done) {
          vp.tStart = this.timeTargetStart;
          vp.tEnd = this.timeTargetEnd;
          this.timeActive = false;
        } else {
          vp.tStart = nextCenter - nextSpan * 0.5;
          vp.tEnd = nextCenter + nextSpan * 0.5;
        }
        vp.clamp();
      } else {
        const logCur = Math.log(curSpan);
        const logTgt = Math.log(Math.max(vp.minTimeSpanSec, this.timeTargetSpan));
        const done = Math.abs(logTgt - logCur) < 0.0012;
        const nextSpan = done ? this.timeTargetSpan : Math.exp(logCur + (logTgt - logCur) * alpha);

        const anchorSec =
          this.timeMode === "playhead"
            ? Math.max(0, Math.min(vp.durationSec, livePlayheadSec))
            : this.timeAnchorSec;
        let ratio = this.timeAnchorRatio;
        if (this.timeMode === "playhead") {
          const curRatio = Math.max(0, Math.min(1, (anchorSec - vp.tStart) / Math.max(1e-9, curSpan)));
          ratio =
            this.timePlayheadLockRatio !== null &&
            (this.timePlayheadForceRatio || Math.abs(curRatio - this.timePlayheadLockRatio) < 0.02)
              ? this.timePlayheadLockRatio
              : curRatio;
        }

        vp.tStart = anchorSec - ratio * nextSpan;
        vp.tEnd = vp.tStart + nextSpan;
        vp.clamp();
        if (done) {
          this.timeActive = false;
        }
      }

      if (Math.abs(vp.tStart - prevStart) > 1e-6 || Math.abs(vp.tEnd - prevEnd) > 1e-6) {
        timeChanged = true;
      }
    }

    if (this.freqActive) {
      if (this.freqScale !== vp.freqScale) {
        this.freqActive = false;
      } else {
        const scale = vp.freqScale;
        const { minS, maxS, minSpanS } = minScaleBounds(vp.nyquistHz, scale);
        const alpha = 1 - Math.exp(-dt / this.freqTau);
        const prevFMin = vp.fMin;
        const prevFMax = vp.fMax;
        const curS0 = hzToScaleCoord(vp.fMin, scale);
        const curS1 = hzToScaleCoord(vp.fMax, scale);
        const curSpanS = Math.max(minSpanS, curS1 - curS0);

        if (this.freqMode === "bounds") {
          const logCur = Math.log(curSpanS);
          const logTgt = Math.log(Math.max(minSpanS, this.freqTargetSpanS));
          const curCenter = 0.5 * (curS0 + curS1);
          const tgtCenter = 0.5 * (this.freqTargetS0 + this.freqTargetS1);
          const done =
            Math.abs(logTgt - logCur) < 0.0015 &&
            Math.abs(tgtCenter - curCenter) < Math.max(1e-4, this.freqTargetSpanS * 0.001);

          let nextS0: number;
          let nextS1: number;
          if (done) {
            nextS0 = this.freqTargetS0;
            nextS1 = this.freqTargetS1;
            this.freqActive = false;
          } else {
            const nextSpan = Math.exp(logCur + (logTgt - logCur) * alpha);
            const nextCenter = curCenter + (tgtCenter - curCenter) * alpha;
            nextS0 = Math.max(minS, Math.min(maxS - nextSpan, nextCenter - nextSpan * 0.5));
            nextS1 = nextS0 + nextSpan;
          }
          vp.fMin = scaleCoordToHz(nextS0, scale);
          vp.fMax = scaleCoordToHz(nextS1, scale);
          vp.clamp();
        } else {
          const logCur = Math.log(curSpanS);
          const logTgt = Math.log(Math.max(minSpanS, this.freqTargetSpanS));
          const done = Math.abs(logTgt - logCur) < 0.0012;
          const nextSpan = done ? this.freqTargetSpanS : Math.exp(logCur + (logTgt - logCur) * alpha);
          const nextS0 = Math.max(
            minS,
            Math.min(maxS - nextSpan, this.freqAnchorS - this.freqAnchorRatio * nextSpan),
          );
          const nextS1 = nextS0 + nextSpan;
          vp.fMin = scaleCoordToHz(nextS0, scale);
          vp.fMax = scaleCoordToHz(nextS1, scale);
          vp.clamp();
          if (done) {
            this.freqActive = false;
          }
        }

        if (Math.abs(vp.fMin - prevFMin) > 1e-4 || Math.abs(vp.fMax - prevFMax) > 1e-4) {
          freqChanged = true;
        }
      }
    }

    return { timeChanged, freqChanged, active: this.timeActive || this.freqActive };
  }
}
