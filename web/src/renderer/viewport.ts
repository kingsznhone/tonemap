import type { FrequencyScale } from "../bridge/protocol";
import type { PlotRect } from "./axis_drawing";
import {
  hzToMel,
  hzToScaleCoord,
  melToHz,
  minFreqForScale,
  minSpanForScale,
  scaleCoordToHz,
} from "./freq_scale";

export { hzToMel, melToHz };

export const MARGIN_LEFT = 64;
export const MARGIN_RIGHT = 54;
export const MARGIN_TOP = 16;
export const MARGIN_BOTTOM = 30;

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
  minTimeSpanSec = 0.02;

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
    this.fMin = minFreqForScale(this.freqScale);
    this.fMax = this.nyquistHz;
  }

  resetFreq(): void {
    this.fMin = minFreqForScale(this.freqScale);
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
    const scale = this.freqScale;
    const loHz = scale === "log" ? Math.max(this.fMin, 20) : this.fMin;
    const hiHz = scale === "log" ? Math.max(this.fMax, loHz + 1) : this.fMax;
    const s0 = hzToScaleCoord(loHz, scale);
    const s1 = hzToScaleCoord(hiHz, scale);
    return scaleCoordToHz(s0 + v * (s1 - s0), scale);
  }

  freqToPlotY(hz: number, plotH: number): number {
    const scale = this.freqScale;
    const loHz = scale === "log" ? Math.max(this.fMin, 20) : this.fMin;
    const hiHz = scale === "log" ? Math.max(this.fMax, loHz + 1) : this.fMax;
    const s0 = hzToScaleCoord(loHz, scale);
    const s1 = hzToScaleCoord(hiHz, scale);
    const s = hzToScaleCoord(scale === "log" ? Math.max(hz, loHz) : hz, scale);
    const v = (s - s0) / Math.max(1e-6, s1 - s0);
    return (1.0 - v) * plotH;
  }

  clamp(): void {
    let tSpan = this.tEnd - this.tStart;
    tSpan = Math.min(this.durationSec, Math.max(this.minTimeSpanSec, tSpan));
    this.tStart = Math.max(0, Math.min(this.durationSec - tSpan, this.tStart));
    this.tEnd = this.tStart + tSpan;

    const minAllowedF = minFreqForScale(this.freqScale);
    let fSpan = this.fMax - this.fMin;
    fSpan = Math.min(this.nyquistHz - minAllowedF, Math.max(50, fSpan));
    this.fMin = Math.max(minAllowedF, Math.min(this.nyquistHz - fSpan, this.fMin));
    this.fMax = this.fMin + fSpan;
  }

  zoomTime(factor: number, anchorTime: number): void {
    const oldSpan = this.tEnd - this.tStart;
    const newSpan = Math.min(this.durationSec, Math.max(this.minTimeSpanSec, oldSpan * factor));
    const ratio = (anchorTime - this.tStart) / Math.max(1e-9, oldSpan);
    this.tStart = anchorTime - ratio * newSpan;
    this.tEnd = this.tStart + newSpan;
    this.clamp();
  }

  zoomFreq(factor: number, anchorFreq: number): void {
    const scale = this.freqScale;
    const minAllowedF = minFreqForScale(scale);
    const loHz = scale === "log" ? Math.max(this.fMin, 20) : this.fMin;
    const hiHz = scale === "log" ? Math.max(this.fMax, loHz + 10) : this.fMax;
    const sMin = hzToScaleCoord(minAllowedF, scale);
    const sMax = hzToScaleCoord(this.nyquistHz, scale);
    const sLo = hzToScaleCoord(loHz, scale);
    const sHi = hzToScaleCoord(hiHz, scale);
    const sAnchor = hzToScaleCoord(anchorFreq, scale);
    const oldSpan = sHi - sLo;
    const maxSpan = sMax - sMin;
    const newSpan = Math.min(maxSpan, Math.max(minSpanForScale(scale), oldSpan * factor));
    const ratio = (sAnchor - sLo) / Math.max(1e-6, oldSpan);
    const nLo = Math.max(sMin, Math.min(sMax - newSpan, sAnchor - ratio * newSpan));
    this.fMin = scaleCoordToHz(nLo, scale);
    this.fMax = scaleCoordToHz(nLo + newSpan, scale);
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
    const scale = this.freqScale;
    const minAllowedF = minFreqForScale(scale);
    const isFullFreq = origFMin <= minAllowedF + 0.5 && origFMax >= this.nyquistHz - 0.5;
    if (!isFullFreq) {
      const fracY = dy / Math.max(1, plotH);
      const sMin = hzToScaleCoord(minAllowedF, scale);
      const sMax = hzToScaleCoord(this.nyquistHz, scale);
      const oLo = hzToScaleCoord(scale === "log" ? Math.max(20, origFMin) : origFMin, scale);
      const oHi = hzToScaleCoord(scale === "log" ? Math.max(21, origFMax) : origFMax, scale);
      const span = oHi - oLo;
      const nLo = Math.max(sMin, Math.min(sMax - span, oLo + fracY * span));
      this.fMin = scaleCoordToHz(nLo, scale);
      this.fMax = scaleCoordToHz(nLo + span, scale);
    }
    this.clamp();
  }
}
