import type { WaveformFrame } from "../bridge/protocol";
import type { PlotRect } from "./axis_drawing";
import type { Viewport } from "./viewport";
import type { LanePalette } from "./waveform_chrome";

/** 3-lobe Lanczos windowed-sinc kernel for smooth 4x inter-sample true-peak visualization at deep zoom. */
export function lanczos3(x: number): number {
  const ax = Math.abs(x);
  if (ax < 1e-6) return 1.0;
  if (ax >= 3.0) return 0.0;
  const pix = Math.PI * x;
  return (Math.sin(pix) / pix) * (Math.sin(pix / 3.0) / (pix / 3.0));
}

/** Reusable zero-GC scratch arrays shared across waveform polygon & trilinear bucket passes. */
export class WaveBucketScratch {
  private capacity = 0;
  colX = new Float32Array(0);
  colMn = new Float32Array(0);
  colMx = new Float32Array(0);
  colRms = new Float32Array(0);
  colYTop = new Float32Array(0);
  colYBot = new Float32Array(0);

  ensure(cols: number): void {
    if (this.capacity >= cols) return;
    const cap = Math.max(cols, this.capacity * 2, 256);
    this.capacity = cap;
    this.colX = new Float32Array(cap);
    this.colMn = new Float32Array(cap);
    this.colMx = new Float32Array(cap);
    this.colRms = new Float32Array(cap);
    this.colYTop = new Float32Array(cap);
    this.colYBot = new Float32Array(cap);
  }
}

function reduceRawRange(
  samples: Float32Array,
  i0: number,
  i1: number,
): { mn: number; mx: number; rms: number } {
  let mn = 1e9;
  let mx = -1e9;
  let sq = 0;
  for (let i = i0; i < i1; i++) {
    const v = samples[i]!;
    if (v < mn) mn = v;
    if (v > mx) mx = v;
    sq += v * v;
  }
  return { mn, mx, rms: Math.sqrt(sq / (i1 - i0)) };
}

function reduceEnvRange(env: Float32Array, b0: number, b1: number): { mn: number; mx: number; rms: number } {
  if (b1 - b0 === 1) {
    const o = b0 * 3;
    return { mn: env[o]!, mx: env[o + 1]!, rms: env[o + 2]! };
  }
  let mn = 1e9;
  let mx = -1e9;
  let sq = 0;
  for (let b = b0; b < b1; b++) {
    const o = b * 3;
    const bMn = env[o]!;
    const bMx = env[o + 1]!;
    const bRms = env[o + 2]!;
    if (bMn < mn) mn = bMn;
    if (bMx > mx) mx = bMx;
    sq += bRms * bRms;
  }
  return { mn, mx, rms: Math.sqrt(sq / (b1 - b0)) };
}

function emitTrilinearPair(
  scratch: WaveBucketScratch,
  n: number,
  hasA: boolean,
  xA: number,
  mnA: number,
  mxA: number,
  rmsA: number,
  hasB: boolean,
  xB: number,
  mnB: number,
  mxB: number,
  rmsB: number,
  blend: number,
): number {
  if (hasA && hasB && blend > 0.001) {
    const pMn = mnA < mnB ? mnA : mnB;
    const pMx = mxA > mxB ? mxA : mxB;
    const pRms = Math.sqrt(0.5 * (rmsA * rmsA + rmsB * rmsB));
    mnA += (pMn - mnA) * blend;
    mxA += (pMx - mxA) * blend;
    rmsA += (pRms - rmsA) * blend;
    mnB += (pMn - mnB) * blend;
    mxB += (pMx - mxB) * blend;
    rmsB += (pRms - rmsB) * blend;
  }
  if (hasA) {
    scratch.colX[n] = xA;
    scratch.colMn[n] = mnA;
    scratch.colMx[n] = mxA;
    scratch.colRms[n] = rmsA;
    n++;
  }
  if (hasB) {
    scratch.colX[n] = xB;
    scratch.colMn[n] = mnB;
    scratch.colMx[n] = mxB;
    scratch.colRms[n] = rmsB;
    n++;
  }
  return n;
}

export const WAVE_MAX_COLS = 16384;
export const WAVE_RAW_ENTRY_SAMPLES = 24000;
export const WAVE_RAW_SAFE_BUDGET = 62000;

export interface WaveFetchWindow {
  t0: number;
  t1: number;
  cols: number;
  visSamples: number;
  span: number;
  rightPad: number;
  plotPxW: number;
  dur: number;
}

/**
 * Computes the overscanned waveform fetch window `[t0, t1]` and column budget matching C++
 * `Engine::sample_waveform_range` (65,536 raw PCM samples / 16,384 envelope mipmap buckets).
 * Guarantees >= 1.4x page forward runway during playback (even on 4K HiDPI and 192 kHz raw edge)
 * so Page-follow turns (+0.905 * span) NEVER land outside `waveFrame` and flash coarse overview blocks.
 */
export function computeWaveFetchWindow(params: {
  tStart: number;
  tEnd: number;
  durationSec: number;
  sampleRate: number;
  plotPxW: number;
  playing: boolean;
  pageFollow: boolean;
}): WaveFetchWindow {
  const dur = Math.max(1e-6, params.durationSec);
  const span = Math.max(1e-6, params.tEnd - params.tStart);
  const sr = Math.max(1, params.sampleRate);
  const visSamples = span * sr;
  const plotPxW = Math.max(1, params.plotPxW);
  // Cap visible target columns at 4096 so 4K HiDPI monitors still get up to 2.0x overscan runway
  // within the 16384-column C++ response cap (still >1.2x physical px / >2.4x CSS px on 4K).
  const targetVisCols = Math.min(4096, Math.round(plotPxW * 2));

  let leftPad: number;
  let rightPad: number;
  if (visSamples <= WAVE_RAW_ENTRY_SAMPLES) {
    // Raw PCM mode (C++ serves up to 65536 consecutive samples in < 0.4 ms).
    // Even at the 24000-sample upper raw edge, 38000 samples (~1.58x span) remain for forward lookahead,
    // easily covering an entire Page-mode jump (+0.905 * span) with >50% spare runway.
    const availPadSec = Math.max(0, (WAVE_RAW_SAFE_BUDGET - visSamples) / sr);
    const minGuard = 64 / sr;
    if (params.playing) {
      leftPad = Math.min(availPadSec * 0.1, Math.max(span * 0.15, minGuard));
      const wantRight = Math.max(span * (params.pageFollow ? 2.5 : 2.0), 0.5);
      rightPad = Math.min(Math.max(0, availPadSec - leftPad), wantRight);
    } else {
      const halfPad = Math.min(availPadSec * 0.5, Math.max(span * 0.5, minGuard));
      leftPad = halfPad;
      rightPad = halfPad;
    }
  } else {
    const maxTotalOverscan = Math.max(
      0.5,
      Math.min(params.playing ? 2.0 : 1.0, WAVE_MAX_COLS / targetVisCols - 1),
    );
    const totalPad = span * maxTotalOverscan;
    if (params.playing) {
      leftPad = totalPad * 0.1;
      rightPad = totalPad * 0.9;
    } else {
      leftPad = totalPad * 0.5;
      rightPad = totalPad * 0.5;
    }
  }

  const t0 = Math.max(0, params.tStart - leftPad);
  const t1 = Math.min(dur, params.tEnd + rightPad);
  const reqSpan = Math.max(1e-6, t1 - t0);
  const minCols = visSamples <= WAVE_RAW_ENTRY_SAMPLES ? 2048 : 256;
  const cols = Math.max(minCols, Math.min(WAVE_MAX_COLS, Math.round(targetVisCols * (reqSpan / span))));
  return { t0, t1, cols, visSamples, span, rightPad, plotPxW, dur };
}

/**
 * Computes the minimum forward coverage margin required past `viewport.tEnd` before triggering a
 * silent background prefetch. In Page follow mode, always keeps >= 1 full next page (+0.98..1.05 * span)
 * resident ahead of the flip while staying strictly below `rightPad` to prevent refetch loops.
 */
export function computeWaveLookaheadSec(params: {
  playing: boolean;
  pageFollow: boolean;
  visSamples: number;
  span: number;
  rightPad: number;
}): number {
  if (!params.playing) return 0;
  if (params.pageFollow) {
    const desired =
      params.visSamples <= WAVE_RAW_ENTRY_SAMPLES ? Math.max(params.span * 1.0, 0.12) : params.span * 1.05;
    return Math.min(params.rightPad * 0.78, desired);
  }
  if (params.visSamples <= WAVE_RAW_ENTRY_SAMPLES) {
    return Math.min(params.rightPad * 0.55, Math.max(params.span * 0.75, 0.12));
  }
  return Math.min(params.rightPad * 0.45, Math.max(params.span * 0.3, 0.25));
}

/**
 * Mirrors C++ `Engine::sample_waveform_range`'s exact power-of-2 bucket size selection so
 * `scheduleWaveformFetch` never enters a 240 Hz refetch storm when `pxPerBucket` lands in (0.85, 1.0].
 */
export function computeExpectedWaveBin(t0: number, t1: number, sampleRate: number, cols: number): number {
  const sr = Math.max(1, sampleRate);
  const clampedCols = Math.max(64, Math.min(WAVE_MAX_COLS, Math.round(cols)));
  const s0 = Math.floor(Math.max(0, t0) * sr);
  const s1 = Math.max(s0 + 1, Math.ceil(Math.max(0, t1) * sr));
  const numFrames = s1 - s0;
  const targetBin = Math.max(1, Math.ceil(numFrames / clampedCols));
  let bin = 1;
  while (bin < targetBin && bin < 1073741824) {
    bin <<= 1;
  }
  return bin;
}

/**
 * Collects world-locked power-of-2 buckets covering `[tStart, tEnd]` (with 1 guard pair on
 * each side) into reusable scratch arrays, applying continuous trilinear mipmap morphing across
 * `[minBucketPx, 2 * minBucketPx]` device-pixel bucket widths so every 2x LOD/stride handoff
 * is seamless and translation-invariant.
 */
export function collectWorldBuckets(
  scratch: WaveBucketScratch,
  frame: WaveformFrame | null,
  laneIdx: number,
  tStart: number,
  tEnd: number,
  plotPxX: number,
  colsPx: number,
  minBucketPx: number,
): { count: number; effBucketPxW: number } {
  if (!frame || frame.count === 0) return { count: 0, effBucketPxW: 1 };
  const tSpan = tEnd - tStart;
  if (tSpan <= 1e-9) return { count: 0, effBucketPxW: 1 };

  const sr = Math.max(1, frame.sampleRate);
  const invSpanCols = colsPx / tSpan;
  // Narrow the trilinear morph band to [minBucketPx, 1.45 * minBucketPx] with smoothstep so the
  // upper 55% of every zoom octave stays 100% un-merged (razor-sharp fine peaks) while keeping
  // every 2x stride handoff strictly C0-continuous (blend=1 at 1.0x matches parent's blend=0 at 2.0x).
  const morphSpanPx = minBucketPx * 0.45;
  const maxMorphPx = minBucketPx + morphSpanPx;

  if (frame.mode === "raw") {
    const samples = frame.samples[laneIdx];
    const count = frame.count;
    if (!samples || count === 0) return { count: 0, effBucketPxW: 1 };
    const samplePxW = colsPx / (tSpan * sr);
    let stride = 1;
    while (samplePxW * stride < minBucketPx && stride < count) {
      stride <<= 1;
    }
    const effBucketPxW = samplePxW * stride;
    const rawBlend =
      effBucketPxW < maxMorphPx ? Math.max(0, Math.min(1, (maxMorphPx - effBucketPxW) / morphSpanPx)) : 0;
    const blend = rawBlend * rawBlend * (3 - 2 * rawBlend);
    const parentStride = stride << 1;

    const frameStartSample = Math.round(frame.startSec * sr);
    const visWorldS0 = Math.floor(tStart * sr);
    const visWorldS1 = Math.ceil(tEnd * sr);
    const w0 = Math.floor(visWorldS0 / parentStride) * parentStride - parentStride;
    const w1 = Math.ceil(visWorldS1 / parentStride) * parentStride + parentStride;
    const firstW = Math.max(w0, Math.floor(frameStartSample / parentStride) * parentStride);
    const lastW = Math.min(w1, Math.ceil((frameStartSample + count) / parentStride) * parentStride);
    if (lastW <= firstW) return { count: 0, effBucketPxW };

    scratch.ensure(Math.ceil((lastW - firstW) / stride) + 4);
    const invSr = 1 / sr;
    let n = 0;
    for (let wp = firstW; wp < lastW; wp += parentStride) {
      const a0 = Math.max(0, wp - frameStartSample);
      const a1 = Math.min(count, wp + stride - frameStartSample);
      const b0 = Math.max(0, wp + stride - frameStartSample);
      const b1 = Math.min(count, wp + parentStride - frameStartSample);
      const hasA = a1 > a0;
      const hasB = b1 > b0;
      const a = hasA ? reduceRawRange(samples, a0, a1) : { mn: 0, mx: 0, rms: 0 };
      const b = hasB ? reduceRawRange(samples, b0, b1) : { mn: 0, mx: 0, rms: 0 };
      n = emitTrilinearPair(
        scratch,
        n,
        hasA,
        plotPxX + ((wp + 0.5 * stride) * invSr - tStart) * invSpanCols,
        a.mn,
        a.mx,
        a.rms,
        hasB,
        plotPxX + ((wp + 1.5 * stride) * invSr - tStart) * invSpanCols,
        b.mn,
        b.mx,
        b.rms,
        blend,
      );
    }
    return { count: n, effBucketPxW };
  }

  const env = frame.envelopes[laneIdx];
  const count = frame.count;
  if (!env || count === 0) return { count: 0, effBucketPxW: 1 };
  const fSpan = frame.endSec - frame.startSec;
  if (fSpan <= 1e-9) return { count: 0, effBucketPxW: 1 };

  const bucketDur = fSpan / count;
  const rawBucketPxW = (bucketDur / tSpan) * colsPx;
  let stride = 1;
  while (rawBucketPxW * stride < minBucketPx && stride < count) {
    stride <<= 1;
  }
  const effBucketPxW = rawBucketPxW * stride;
  const rawBlend =
    effBucketPxW < maxMorphPx ? Math.max(0, Math.min(1, (maxMorphPx - effBucketPxW) / morphSpanPx)) : 0;
  const blend = rawBlend * rawBlend * (3 - 2 * rawBlend);
  const parentStride = stride << 1;

  // Align parent pairs strictly to world bucket indices so zoom morphing & scrolling stay deterministic
  const binSamples = Math.max(1, Math.round(bucketDur * sr));
  const worldB0 = Math.round((frame.startSec * sr) / binSamples);
  const parentOffset = (parentStride - (worldB0 % parentStride)) % parentStride;

  const visF0 = (tStart - frame.startSec) / bucketDur;
  const visF1 = (tEnd - frame.startSec) / bucketDur;
  const p0 = Math.floor((visF0 - parentOffset) / parentStride) - 1;
  const p1 = Math.ceil((visF1 - parentOffset) / parentStride) + 1;
  const maxOut = Math.max(0, (p1 - p0 + 2) * 2);
  if (maxOut === 0) return { count: 0, effBucketPxW };

  scratch.ensure(maxOut);
  let n = 0;
  for (let p = p0; p <= p1; p++) {
    const base = parentOffset + p * parentStride;
    const aStart = base;
    const aEnd = base + stride;
    const bStart = aEnd;
    const bEnd = base + parentStride;
    if (bEnd <= 0 || aStart >= count) continue;

    const ac0 = Math.max(0, aStart);
    const ac1 = Math.min(count, aEnd);
    const bc0 = Math.max(0, bStart);
    const bc1 = Math.min(count, bEnd);
    const hasA = ac1 > ac0;
    const hasB = bc1 > bc0;
    const a = hasA ? reduceEnvRange(env, ac0, ac1) : { mn: 0, mx: 0, rms: 0 };
    const b = hasB ? reduceEnvRange(env, bc0, bc1) : { mn: 0, mx: 0, rms: 0 };
    n = emitTrilinearPair(
      scratch,
      n,
      hasA,
      plotPxX + (frame.startSec + 0.5 * (aStart + aEnd) * bucketDur - tStart) * invSpanCols,
      a.mn,
      a.mx,
      a.rms,
      hasB,
      plotPxX + (frame.startSec + 0.5 * (bStart + bEnd) * bucketDur - tStart) * invSpanCols,
      b.mn,
      b.mx,
      b.rms,
      blend,
    );
  }
  return { count: n, effBucketPxW };
}

/**
 * Collects world-locked trilinear buckets and computes slope-aware perpendicular thickness
 * compensated `(colX, colYTop, colYBot)` in physical device pixels.
 * Shared by both the WebGL2 GPU envelope renderer and the Canvas2D fallback renderer.
 */
export function prepareSlopeCompensatedRibbon(
  scratch: WaveBucketScratch,
  frame: WaveformFrame | null,
  laneIdx: number,
  tStart: number,
  tEnd: number,
  plotPxX: number,
  colsPx: number,
  laneTopPx: number,
  laneHPx: number,
  ampMax: number,
  minPeakH: number,
  minBucketPx: number,
): { count: number; effBucketPxW: number } {
  const { count: n, effBucketPxW } = collectWorldBuckets(
    scratch,
    frame,
    laneIdx,
    tStart,
    tEnd,
    plotPxX,
    colsPx,
    minBucketPx,
  );
  if (n === 0) return { count: 0, effBucketPxW };

  const { colX, colMn, colMx, colYTop, colYBot } = scratch;
  const laneMidPx = laneTopPx + laneHPx * 0.5;
  const scaleY = (laneHPx * 0.5) / ampMax;
  const halfMinPeak = minPeakH * 0.5;

  for (let k = 0; k < n; k++) {
    let yTop = laneMidPx - colMx[k]! * scaleY;
    let yBot = laneMidPx - colMn[k]! * scaleY;
    if (yBot - yTop < minPeakH) {
      const mid = 0.5 * (yTop + yBot);
      yTop = mid - halfMinPeak;
      yBot = mid + halfMinPeak;
    }
    colYTop[k] = yTop;
    colYBot[k] = yBot;
  }

  // Slope-aware perpendicular thickness compensation: 1-vertex diagonal edges render with
  // smooth subpixel AA (zero 90-degree staircases), while redistributing any clamped half to the
  // interior side keeps steep 89-degree cliffs solid without ever overshooting peak dBFS bounds.
  if (n >= 2) {
    let prevOrigTop = colYTop[0]!;
    let prevOrigBot = colYBot[0]!;
    for (let k = 0; k < n; k++) {
      const yT = colYTop[k]!;
      const yB = colYBot[k]!;
      const curH = yB - yT;
      const yMid = 0.5 * (yT + yB);
      const kNext = k + 1 < n ? k + 1 : n - 1;
      const nextTop = colYTop[kNext]!;
      const nextBot = colYBot[kNext]!;

      const slopeL =
        k > 0
          ? Math.abs(yMid - 0.5 * (prevOrigTop + prevOrigBot)) / Math.max(0.25, colX[k]! - colX[k - 1]!)
          : 0;
      const slopeR =
        k + 1 < n ? Math.abs(0.5 * (nextTop + nextBot) - yMid) / Math.max(0.25, colX[k + 1]! - colX[k]!) : 0;
      const maxSlope = slopeL > slopeR ? slopeL : slopeR;
      const reqH = minPeakH * Math.hypot(1, maxSlope);
      const deficit = reqH - curH;
      if (deficit > 0) {
        const loBound = Math.min(yT, prevOrigTop, nextTop);
        const hiBound = Math.max(yB, prevOrigBot, nextBot);
        const roomUp = yT - loBound;
        const roomDown = hiBound - yB;
        let addUp = Math.min(deficit * 0.5, roomUp);
        let addDown = Math.min(deficit * 0.5, roomDown);
        let rem = deficit - addUp - addDown;
        if (rem > 0) {
          const extraUp = Math.min(rem, roomUp - addUp);
          addUp += extraUp;
          rem -= extraUp;
        }
        if (rem > 0) {
          const extraDown = Math.min(rem, roomDown - addDown);
          addDown += extraDown;
        }
        colYTop[k] = yT - addUp;
        colYBot[k] = yB + addDown;
      }
      prevOrigTop = yT;
      prevOrigBot = yB;
    }
  }

  return { count: n, effBucketPxW };
}

/**
 * Draws a world-locked antialiased diagonal Peak + RMS ribbon and over-0 dBFS clip highlights
 * in identity device-pixel coordinates (`ctx.setTransform(1,0,0,1,0,0)`).
 */
export function drawWorldLockedPolygon(
  ctx: CanvasRenderingContext2D,
  scratch: WaveBucketScratch,
  frame: WaveformFrame | null,
  laneIdx: number,
  tStart: number,
  tEnd: number,
  plotPxX: number,
  colsPx: number,
  laneTopPx: number,
  laneHPx: number,
  ampMax: number,
  minPeakH: number,
  clipW: number,
  minClipH: number,
  minBucketPx: number,
  rmsWeight: number,
  peakFill: string,
  palette: LanePalette,
  isFloatPcm: boolean,
  showClipHighlights = true,
): void {
  const { count: n, effBucketPxW } = prepareSlopeCompensatedRibbon(
    scratch,
    frame,
    laneIdx,
    tStart,
    tEnd,
    plotPxX,
    colsPx,
    laneTopPx,
    laneHPx,
    ampMax,
    minPeakH,
    minBucketPx,
  );
  if (n === 0) return;

  const { colX, colMn, colMx, colRms, colYTop, colYBot } = scratch;
  const laneMidPx = laneTopPx + laneHPx * 0.5;
  const scaleY = (laneHPx * 0.5) / ampMax;

  // Pass 1: Peak ribbon
  ctx.fillStyle = peakFill;
  ctx.beginPath();
  ctx.moveTo(colX[0]!, colYTop[0]!);
  for (let k = 1; k < n; k++) {
    ctx.lineTo(colX[k]!, colYTop[k]!);
  }
  for (let k = n - 1; k >= 0; k--) {
    ctx.lineTo(colX[k]!, colYBot[k]!);
  }
  ctx.closePath();
  ctx.fill();

  // Pass 2: Smoothly dissolving RMS core strictly clamped inside [mn, mx]
  if (rmsWeight > 0.01) {
    for (let k = 0; k < n; k++) {
      const mn = colMn[k]!;
      const mx = colMx[k]!;
      const r = colRms[k]!;
      const top = mx < r ? mx : r;
      const bot = mn > -r ? mn : -r;
      if (top > bot) {
        colYTop[k] = laneMidPx - top * scaleY;
        colYBot[k] = laneMidPx - bot * scaleY;
      } else {
        const yMid = laneMidPx - 0.5 * (mn + mx) * scaleY;
        colYTop[k] = yMid;
        colYBot[k] = yMid;
      }
    }
    ctx.save();
    ctx.globalAlpha = rmsWeight;
    ctx.fillStyle = palette.rmsCore;
    ctx.beginPath();
    ctx.moveTo(colX[0]!, colYTop[0]!);
    for (let k = 1; k < n; k++) {
      ctx.lineTo(colX[k]!, colYTop[k]!);
    }
    for (let k = n - 1; k >= 0; k--) {
      ctx.lineTo(colX[k]!, colYBot[k]!);
    }
    ctx.closePath();
    ctx.fill();
    ctx.restore();
  }

  // Pass 3: Over-0 dBFS excursions (> +1.0 / < -1.0) & flat-top hard clips (>= 0.9999)
  if (!showClipHighlights) return;
  const yPos1 = laneMidPx - scaleY;
  const yNeg1 = laneMidPx + scaleY;
  const clipThresh = isFloatPcm ? 1.0001 : 0.9999;
  const clipBarW = Math.max(clipW, effBucketPxW);
  ctx.fillStyle = isFloatPcm ? "rgba(249, 115, 22, 0.96)" : "rgba(239, 68, 68, 0.96)";
  for (let k = 0; k < n; k++) {
    const mn = colMn[k]!;
    const mx = colMx[k]!;
    if (mx < clipThresh && mn > -clipThresh) continue;
    const x0 = colX[k]! - clipBarW * 0.5;
    if (mx >= clipThresh) {
      const yTop = laneMidPx - mx * scaleY;
      ctx.fillRect(x0, yTop, clipBarW, Math.max(minClipH, yPos1 - yTop));
    }
    if (mn <= -clipThresh) {
      const yBot = laneMidPx - mn * scaleY;
      ctx.fillRect(x0, yNeg1, clipBarW, Math.max(minClipH, yBot - yNeg1));
    }
  }
}

/** Deep-zoom raw PCM sample polyline + optional 4x Lanczos-3 inter-sample curve + sample dots. */
export function drawRawPolylineLane(
  ctx: CanvasRenderingContext2D,
  plot: PlotRect,
  laneTop: number,
  laneH: number,
  viewport: Viewport,
  frame: WaveformFrame,
  laneIdx: number,
  ampMax: number,
  palette: LanePalette,
  isFloatPcm: boolean,
  showClipHighlights = true,
): void {
  const samples = frame.samples[laneIdx];
  const count = frame.count;
  if (!samples || count === 0) return;

  const laneMid = laneTop + laneH * 0.5;
  const halfH = laneH * 0.5;
  const ampToY = (a: number) => laneMid - (a / ampMax) * halfH;
  const sr = Math.max(1, frame.sampleRate);
  const dtSample = 1.0 / sr;
  const pxPerSample = plot.w / Math.max(1e-6, (viewport.tEnd - viewport.tStart) * sr);

  const firstVis = Math.max(0, Math.floor((viewport.tStart - frame.startSec) * sr) - 2);
  const lastVis = Math.min(count - 1, Math.ceil((viewport.tEnd - frame.startSec) * sr) + 2);
  if (lastVis < firstVis) return;

  // 1) Optional 4x Lanczos-3 reconstructed analog curve (<= 600 visible samples)
  const visCount = lastVis - firstVis + 1;
  if (pxPerSample >= 3.5 && visCount <= 600) {
    const subSteps = 4;
    ctx.beginPath();
    let started = false;
    for (let i = firstVis; i < lastVis; i++) {
      for (let s = 0; s < subSteps; s++) {
        const frac = s / subSteps;
        const idxF = i + frac;
        let val = 0;
        for (let k = -2; k <= 3; k++) {
          const si = Math.max(0, Math.min(count - 1, i + k));
          val += samples[si]! * lanczos3(frac - k);
        }
        const x = plot.x + viewport.timeToPlotX(frame.startSec + idxF * dtSample, plot.w);
        const y = ampToY(val);
        if (!started) {
          ctx.moveTo(x, y);
          started = true;
        } else {
          ctx.lineTo(x, y);
        }
      }
    }
    ctx.strokeStyle = palette.sinc;
    ctx.lineWidth = 1.1;
    ctx.setLineDash([2, 2]);
    ctx.stroke();
    ctx.setLineDash([]);
  }

  // 2) Crisp sample polyline
  ctx.beginPath();
  for (let i = firstVis; i <= lastVis; i++) {
    const x = plot.x + viewport.timeToPlotX(frame.startSec + i * dtSample, plot.w);
    const y = ampToY(samples[i]!);
    if (i === firstVis) ctx.moveTo(x, y);
    else ctx.lineTo(x, y);
  }
  ctx.strokeStyle = palette.stroke;
  ctx.lineJoin = "round";
  ctx.lineWidth = pxPerSample >= 4 ? 1.5 : 1.25;
  ctx.stroke();

  // 3) Over-0 / clipped highlights & sample dots when zoomed in
  const clipThresh = isFloatPcm ? 1.0001 : 0.9999;
  const clipColor = isFloatPcm ? "#fb923c" : "#ef4444";
  const showDots = pxPerSample >= 5.0;
  const dotR = pxPerSample >= 14 ? 3.0 : 2.1;

  for (let i = firstVis; i <= lastVis; i++) {
    const v = samples[i]!;
    const isOver = showClipHighlights && Math.abs(v) >= clipThresh;
    if (!showDots && !isOver) continue;
    const x = plot.x + viewport.timeToPlotX(frame.startSec + i * dtSample, plot.w);
    const y = ampToY(v);
    ctx.fillStyle = isOver ? clipColor : palette.dot;
    ctx.beginPath();
    ctx.arc(x, y, isOver ? Math.max(dotR, 2.8) : dotR, 0, Math.PI * 2);
    ctx.fill();
  }
}
