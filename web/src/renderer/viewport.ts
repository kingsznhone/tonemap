import type { FrequencyScale } from "../bridge/protocol";
import type { PlotRect } from "./axis_drawing";

export const MARGIN_LEFT = 64;
export const MARGIN_RIGHT = 54;
export const MARGIN_TOP = 16;
export const MARGIN_BOTTOM = 30;

export function hzToMel(hz: number): number {
  return 2595.0 * Math.log10(1.0 + hz / 700.0);
}

export function melToHz(mel: number): number {
  return 700.0 * (Math.pow(10.0, mel / 2595.0) - 1.0);
}

/**
 * Pure coordinate & zoom/pan state for the spectrogram time (X) and frequency (Y) axes.
 * Supports Linear, Logarithmic (octave), and Mel scales with invariant-span panning.
 */
export class Viewport {
  tStart = 0;
  tEnd = 10;
  fMin = 0;
  fMax = 24000;

  durationSec = 10;
  nyquistHz = 24000;
  freqScale: FrequencyScale = "mel";

  setBounds(durationSec: number, sampleRate: number): void {
    this.durationSec = Math.max(0.05, durationSec);
    this.nyquistHz = Math.max(1000, sampleRate * 0.5);
    this.reset();
  }

  setFreqScale(scale: FrequencyScale): void {
    const prev = this.freqScale;
    this.freqScale = scale;
    if (scale === prev) return;
    if (scale === "log" && this.fMin < 20) {
      this.fMin = 20;
    } else if (scale !== "log" && this.fMin === 20) {
      this.fMin = 0;
    }
    this.clamp();
  }

  reset(): void {
    this.tStart = 0;
    this.tEnd = this.durationSec;
    this.fMin = this.freqScale === "log" ? 20 : 0;
    this.fMax = this.nyquistHz;
  }

  resetTime(): void {
    this.tStart = 0;
    this.tEnd = this.durationSec;
    this.clamp();
  }

  resetFreq(): void {
    this.fMin = this.freqScale === "log" ? 20 : 0;
    this.fMax = this.nyquistHz;
    this.clamp();
  }

  static getPlotRect(cssWidth: number, cssHeight: number): PlotRect {
    return {
      x: MARGIN_LEFT,
      y: MARGIN_TOP,
      w: Math.max(10, cssWidth - MARGIN_LEFT - MARGIN_RIGHT),
      h: Math.max(10, cssHeight - MARGIN_TOP - MARGIN_BOTTOM),
    };
  }

  timeToPlotX(t: number, plotW: number): number {
    return ((t - this.tStart) / Math.max(1e-9, this.tEnd - this.tStart)) * plotW;
  }

  plotXToTime(px: number, plotW: number): number {
    return this.tStart + (px / Math.max(1, plotW)) * (this.tEnd - this.tStart);
  }

  screenYToFreq(plotY: number, plotH: number): number {
    const v = 1.0 - Math.min(1, Math.max(0, plotY / Math.max(1, plotH)));
    if (this.freqScale === "log") {
      const lo = Math.max(this.fMin, 20);
      const hi = Math.max(this.fMax, lo + 1);
      return lo * Math.pow(hi / lo, v);
    }
    if (this.freqScale === "mel") {
      const m0 = hzToMel(this.fMin);
      const m1 = hzToMel(this.fMax);
      return melToHz(m0 + v * (m1 - m0));
    }
    return this.fMin + v * (this.fMax - this.fMin);
  }

  freqToPlotY(hz: number, plotH: number): number {
    let v = 0;
    if (this.freqScale === "log") {
      const lo = Math.max(this.fMin, 20);
      const hi = Math.max(this.fMax, lo + 1);
      v = Math.log(Math.max(hz, lo) / lo) / Math.log(hi / lo);
    } else if (this.freqScale === "mel") {
      const m0 = hzToMel(this.fMin);
      const m1 = hzToMel(this.fMax);
      v = (hzToMel(hz) - m0) / Math.max(1e-6, m1 - m0);
    } else {
      v = (hz - this.fMin) / Math.max(1e-6, this.fMax - this.fMin);
    }
    return (1.0 - v) * plotH;
  }

  clamp(): void {
    let tSpan = this.tEnd - this.tStart;
    tSpan = Math.min(this.durationSec, Math.max(0.02, tSpan));
    this.tStart = Math.max(0, Math.min(this.durationSec - tSpan, this.tStart));
    this.tEnd = this.tStart + tSpan;

    const minAllowedF = this.freqScale === "log" ? 20 : 0;
    let fSpan = this.fMax - this.fMin;
    fSpan = Math.min(this.nyquistHz - minAllowedF, Math.max(50, fSpan));
    this.fMin = Math.max(minAllowedF, Math.min(this.nyquistHz - fSpan, this.fMin));
    this.fMax = this.fMin + fSpan;
  }

  zoomTime(factor: number, anchorTime: number): void {
    const oldSpan = this.tEnd - this.tStart;
    const newSpan = Math.min(this.durationSec, Math.max(0.02, oldSpan * factor));
    const ratio = (anchorTime - this.tStart) / Math.max(1e-9, oldSpan);
    this.tStart = anchorTime - ratio * newSpan;
    this.tEnd = this.tStart + newSpan;
    this.clamp();
  }

  zoomFreq(factor: number, anchorFreq: number): void {
    const minF = this.freqScale === "log" ? 20 : 0;
    if (this.freqScale === "log") {
      const lo = Math.max(this.fMin, 20);
      const hi = Math.max(this.fMax, lo + 10);
      const logLo = Math.log(lo);
      const logHi = Math.log(hi);
      const logAnchor = Math.log(Math.max(20, anchorFreq));
      const oldSpan = logHi - logLo;
      const maxSpan = Math.log(this.nyquistHz) - Math.log(20);
      const newSpan = Math.min(maxSpan, Math.max(0.15, oldSpan * factor));
      const ratio = (logAnchor - logLo) / Math.max(1e-6, oldSpan);
      const nLo = Math.max(
        Math.log(20),
        Math.min(Math.log(this.nyquistHz) - newSpan, logAnchor - ratio * newSpan),
      );
      this.fMin = Math.exp(nLo);
      this.fMax = Math.exp(nLo + newSpan);
    } else if (this.freqScale === "mel") {
      const mLo = hzToMel(this.fMin);
      const mHi = hzToMel(this.fMax);
      const mAnchor = hzToMel(anchorFreq);
      const oldSpan = mHi - mLo;
      const maxSpan = hzToMel(this.nyquistHz) - hzToMel(0);
      const newSpan = Math.min(maxSpan, Math.max(40, oldSpan * factor));
      const ratio = (mAnchor - mLo) / Math.max(1e-6, oldSpan);
      const nLo = Math.max(0, Math.min(hzToMel(this.nyquistHz) - newSpan, mAnchor - ratio * newSpan));
      this.fMin = melToHz(nLo);
      this.fMax = melToHz(nLo + newSpan);
    } else {
      const oldSpan = this.fMax - this.fMin;
      const newSpan = Math.min(this.nyquistHz - minF, Math.max(50, oldSpan * factor));
      const ratio = (anchorFreq - this.fMin) / Math.max(1e-6, oldSpan);
      this.fMin = anchorFreq - ratio * newSpan;
      this.fMax = this.fMin + newSpan;
    }
    this.clamp();
  }

  panFromOrigin(
    origTStart: number,
    origTEnd: number,
    origFMin: number,
    origFMax: number,
    dx: number,
    dy: number,
    plotW: number,
    plotH: number,
  ): void {
    const tSpan = origTEnd - origTStart;
    const dt = -(dx / Math.max(1, plotW)) * tSpan;
    this.tStart = Math.max(0, Math.min(this.durationSec - tSpan, origTStart + dt));
    this.tEnd = this.tStart + tSpan;

    // Never accidentally zoom frequency when dragging at full range; preserve exact scale span!
    const minAllowedF = this.freqScale === "log" ? 20 : 0;
    const isFullFreq = origFMin <= minAllowedF + 0.5 && origFMax >= this.nyquistHz - 0.5;
    if (!isFullFreq) {
      const fracY = dy / Math.max(1, plotH);
      if (this.freqScale === "log") {
        const logMin = Math.log(20);
        const logMax = Math.log(this.nyquistHz);
        const oLo = Math.log(Math.max(20, origFMin));
        const oHi = Math.log(Math.max(21, origFMax));
        const span = oHi - oLo;
        const nLo = Math.max(logMin, Math.min(logMax - span, oLo + fracY * span));
        this.fMin = Math.exp(nLo);
        this.fMax = Math.exp(nLo + span);
      } else if (this.freqScale === "mel") {
        const melMax = hzToMel(this.nyquistHz);
        const oLo = hzToMel(origFMin);
        const oHi = hzToMel(origFMax);
        const span = oHi - oLo;
        const nLo = Math.max(0, Math.min(melMax - span, oLo + fracY * span));
        this.fMin = melToHz(nLo);
        this.fMax = melToHz(nLo + span);
      } else {
        const span = origFMax - origFMin;
        const nLo = Math.max(0, Math.min(this.nyquistHz - span, origFMin + fracY * span));
        this.fMin = nLo;
        this.fMax = nLo + span;
      }
    }
    this.clamp();
  }

  /** Pans the frequency window vertically by `fraction` of its current visual span (+ = higher freq). */
  panFreqByFraction(fraction: number): boolean {
    const minAllowedF = this.freqScale === "log" ? 20 : 0;
    if (this.fMin <= minAllowedF + 0.5 && this.fMax >= this.nyquistHz - 0.5) return false;
    const prevMin = this.fMin;
    const prevMax = this.fMax;
    if (this.freqScale === "log") {
      const logMin = Math.log(20);
      const logMax = Math.log(this.nyquistHz);
      const oLo = Math.log(Math.max(20, this.fMin));
      const oHi = Math.log(Math.max(21, this.fMax));
      const span = oHi - oLo;
      const nLo = Math.max(logMin, Math.min(logMax - span, oLo + fraction * span));
      this.fMin = Math.exp(nLo);
      this.fMax = Math.exp(nLo + span);
    } else if (this.freqScale === "mel") {
      const melMax = hzToMel(this.nyquistHz);
      const oLo = hzToMel(this.fMin);
      const oHi = hzToMel(this.fMax);
      const span = oHi - oLo;
      const nLo = Math.max(0, Math.min(melMax - span, oLo + fraction * span));
      this.fMin = melToHz(nLo);
      this.fMax = melToHz(nLo + span);
    } else {
      const span = this.fMax - this.fMin;
      const nLo = Math.max(0, Math.min(this.nyquistHz - span, this.fMin + fraction * span));
      this.fMin = nLo;
      this.fMax = nLo + span;
    }
    this.clamp();
    return Math.abs(this.fMin - prevMin) > 1e-4 || Math.abs(this.fMax - prevMax) > 1e-4;
  }
}
