import { type AudioMetrics, decomposeMidiPitch, formatFreqHz } from "../bridge/protocol";
import type { PlotRect } from "./axis_drawing";
import { hzToMel } from "./freq_scale";
import type { TileAxisMeta } from "./tile_manager";
import type { Viewport } from "./viewport";

/** Fixed-width 9-char tabular frequency ("359.2  Hz", " 3.47 kHz") so neither digits nor Hz shift when 'k' toggles. */
export function formatFreqHzTabular(hz: number): string {
  if (hz >= 1000) {
    return `${(hz / 1000).toFixed(2).padStart(5, " ")} kHz`;
  }
  return `${hz.toFixed(1).padStart(5, " ")}  Hz`;
}

/** Fixed-width 8-char tabular pitch label ("G8   +7¢", "F#8 +22¢") so note and cents never jitter. */
export function formatPitchNoteTabular(hz: number): string {
  const parts = decomposeMidiPitch(hz);
  if (!parts) return "—";
  const notePart = `${parts.name}${parts.octave}`.padEnd(3, " ");
  const sign = parts.cents >= 0 ? "+" : "-";
  const centsPart = `${sign}${Math.abs(parts.cents)}¢`.padStart(4, " ");
  return `${notePart} ${centsPart}`;
}

export interface SliceActiveCurveData {
  primary: ArrayLike<number>;
  secondary: ArrayLike<number> | null;
  bins: number;
  nyquistHz: number;
  axisMeta?: TileAxisMeta;
}

export interface SliceCurvePeak {
  rawDb: number;
  tiltedDb: number;
  hz: number;
  plotY: number;
}

export interface RefSlopeOverlayParams {
  plot: PlotRect;
  padX: number;
  innerW: number;
  viewport: Viewport;
  metrics: AudioMetrics | null;
  refSlopeDbPerOct: number;
  tiltDbPerOct: number;
  dbToX: (db: number) => number;
}

export interface PeakAnnotationParams {
  plot: PlotRect;
  padX: number;
  innerW: number;
  viewport: Viewport;
  floorDb: number;
  tiltDbPerOct: number;
  curves: SliceActiveCurveData;
  dbToX: (db: number) => number;
  maxPeaks?: 1 | 2 | 3;
}

export interface CorrelationStripParams {
  plot: PlotRect;
  stripX: number;
  stripW: number;
  viewport: Viewport;
  floorDb: number;
  corrData: ArrayLike<number> | null;
  energyA: ArrayLike<number> | null;
  energyB: ArrayLike<number> | null;
  bins: number;
  nyquistHz: number;
  hoverY?: number | null;
}

export interface SliceHoverOverlayParams {
  plot: PlotRect;
  padX: number;
  innerW: number;
  floorDb: number;
  spanDb: number;
  viewport: Viewport;
  tiltDbPerOct: number;
  hover: { x: number; y: number };
  curves: SliceActiveCurveData | null;
  dbToX: (db: number) => number;
  corrData?: ArrayLike<number> | null;
  corrBins?: number;
  corrNyquistHz?: number;
}

export interface BandpassHighlightParams {
  plot: PlotRect;
  padX: number;
  innerW: number;
  viewport: Viewport;
  bpLowHz: number;
  bpHighHz: number;
}

/** Applies 1 kHz-anchored slope tilt calibration when active and above the noise floor sentinel. */
export function applyTiltDb(rawDb: number, hz: number, tiltDbPerOct: number): number {
  return tiltDbPerOct > 0 && rawDb > -159
    ? rawDb + tiltDbPerOct * Math.log2(Math.max(20, hz) / 1000.0)
    : rawDb;
}

/** Linearly interpolates a spectrum curve's raw dB value at `hz` according to its tile frequency axis. */
export function sampleCurveRawDb(
  data: ArrayLike<number>,
  len: number,
  hz: number,
  nyq: number,
  axisMeta?: TileAxisMeta,
): number {
  const isLogTile = axisMeta?.freqAxis === "log" && axisMeta.freqMaxHz > axisMeta.freqMinHz;
  const isMelTile = axisMeta?.freqAxis === "mel";
  const tLo = isLogTile ? Math.max(1, axisMeta.freqMinHz) : 0;
  const tHi = isLogTile || isMelTile ? Math.max(1, axisMeta.freqMaxHz || nyq) : nyq;
  if (isLogTile) {
    if (hz < tLo * 0.98 || hz > tHi * 1.02) return -160;
    const norm = Math.min(1, Math.max(0, Math.log(Math.max(hz, tLo) / tLo) / Math.log(tHi / tLo)));
    const binF = norm * (len - 1);
    const b0 = Math.floor(binF);
    const b1 = Math.min(len - 1, b0 + 1);
    const frac = binF - b0;
    return (data[b0] ?? -160) * (1 - frac) + (data[b1] ?? -160) * frac;
  }
  if (isMelTile) {
    if (hz < 0 || hz > tHi * 1.02) return -160;
    const melMax = Math.max(1e-6, hzToMel(tHi));
    const norm = Math.min(1, Math.max(0, hzToMel(hz) / melMax));
    const binF = norm * (len - 1);
    const b0 = Math.floor(binF);
    const b1 = Math.min(len - 1, b0 + 1);
    const frac = binF - b0;
    return (data[b0] ?? -160) * (1 - frac) + (data[b1] ?? -160) * frac;
  }
  if (hz < 0 || hz > nyq) return -160;
  const binF = Math.min(len - 1, Math.max(0, (hz / nyq) * (len - 1)));
  const b0 = Math.floor(binF);
  const b1 = Math.min(len - 1, b0 + 1);
  const frac = binF - b0;
  return (data[b0] ?? -160) * (1 - frac) + (data[b1] ?? -160) * frac;
}

/** Samples the maximum raw dB across the active primary (and optional secondary) slice curve at `hz`. */
export function sampleActiveCurvesRawDb(curves: SliceActiveCurveData, hz: number): number {
  let rawDb = sampleCurveRawDb(curves.primary, curves.bins, hz, curves.nyquistHz, curves.axisMeta);
  if (curves.secondary) {
    rawDb = Math.max(
      rawDb,
      sampleCurveRawDb(curves.secondary, curves.bins, hz, curves.nyquistHz, curves.axisMeta),
    );
  }
  return rawDb;
}

/** Scans the visible frequency range (>= 20 Hz) to find the highest raw dB peak across active curves. */
export function findVisibleCurvePeak(
  curves: SliceActiveCurveData,
  viewport: Viewport,
  plot: PlotRect,
  tiltDbPerOct: number,
  minDb: number,
): SliceCurvePeak | null {
  if (curves.bins <= 1 || plot.h <= 20) return null;

  const scanN = Math.min(Math.round(plot.h), 240);
  let bestRawDb = -160;
  let bestTiltedDb = -160;
  let bestHz = 0;
  let bestPy = 0;

  for (let i = 0; i <= scanN; i++) {
    const py = (i / scanN) * plot.h;
    const hz = viewport.screenYToFreq(py, plot.h);
    if (hz < 20) continue;
    const rawDb = sampleActiveCurvesRawDb(curves, hz);
    if (rawDb > bestRawDb) {
      bestRawDb = rawDb;
      bestHz = hz;
      bestPy = py;
      bestTiltedDb = applyTiltDb(rawDb, hz, tiltDbPerOct);
    }
  }

  if (bestRawDb <= minDb) return null;
  return {
    rawDb: bestRawDb,
    tiltedDb: bestTiltedDb,
    hz: bestHz,
    plotY: bestPy,
  };
}

/** Anchors the tonal-balance reference slope to the track's 500 Hz - 2 kHz average energy. */
export function computeRefSlopeAnchorDb(
  avgSpectrumDb: ArrayLike<number> | undefined,
  nyquistHz: number,
): number {
  let anchorDb = -48;
  if (avgSpectrumDb && avgSpectrumDb.length > 8) {
    const nyq = Math.max(1, nyquistHz);
    const bLo = Math.max(1, Math.floor((500 / nyq) * (avgSpectrumDb.length - 1)));
    const bHi = Math.min(avgSpectrumDb.length - 1, Math.ceil((2000 / nyq) * (avgSpectrumDb.length - 1)));
    let sum = 0;
    let cnt = 0;
    for (let b = bLo; b <= bHi; b++) {
      const v = avgSpectrumDb[b] ?? -160;
      if (v > -140) {
        sum += v;
        cnt++;
      }
    }
    if (cnt > 0) anchorDb = sum / cnt;
  }
  return anchorDb;
}

/** Draws the target tonal-balance reference slope curve, +/- 3 dB violet corridor, and top-right badge. */
export function drawRefSlopeOverlay(ctx: CanvasRenderingContext2D, params: RefSlopeOverlayParams): void {
  const { plot, padX, innerW, viewport, metrics, refSlopeDbPerOct, tiltDbPerOct, dbToX } = params;
  if (refSlopeDbPerOct >= 0) return;

  const anchorDb = computeRefSlopeAnchorDb(metrics?.avgSpectrumDb, viewport.nyquistHz);
  const effSlope = refSlopeDbPerOct + tiltDbPerOct;
  const samples = Math.min(Math.round(plot.h), 180);
  const ptsY = new Float32Array(samples + 1);
  const ptsCenter = new Float32Array(samples + 1);
  const ptsLo = new Float32Array(samples + 1);
  const ptsHi = new Float32Array(samples + 1);

  for (let i = 0; i <= samples; i++) {
    const py = (i / samples) * plot.h;
    const hz = viewport.screenYToFreq(py, plot.h);
    const db = anchorDb + effSlope * Math.log2(Math.max(20, hz) / 1000.0);
    ptsY[i] = plot.y + py;
    ptsCenter[i] = dbToX(db);
    ptsLo[i] = dbToX(db - 3.0);
    ptsHi[i] = dbToX(db + 3.0);
  }

  // Translucent +/- 3 dB tonal balance corridor
  ctx.beginPath();
  for (let i = 0; i <= samples; i++) {
    if (i === 0) ctx.moveTo(ptsHi[i]!, ptsY[i]!);
    else ctx.lineTo(ptsHi[i]!, ptsY[i]!);
  }
  for (let i = samples; i >= 0; i--) {
    ctx.lineTo(ptsLo[i]!, ptsY[i]!);
  }
  ctx.closePath();
  ctx.fillStyle = "rgba(167, 139, 250, 0.085)";
  ctx.fill();

  // Subtle corridor boundaries
  ctx.strokeStyle = "rgba(167, 139, 250, 0.22)";
  ctx.lineWidth = 0.75;
  ctx.setLineDash([2, 3]);
  ctx.beginPath();
  for (let i = 0; i <= samples; i++) {
    if (i === 0) ctx.moveTo(ptsHi[i]!, ptsY[i]!);
    else ctx.lineTo(ptsHi[i]!, ptsY[i]!);
  }
  for (let i = 0; i <= samples; i++) {
    if (i === 0) ctx.moveTo(ptsLo[i]!, ptsY[i]!);
    else ctx.lineTo(ptsLo[i]!, ptsY[i]!);
  }
  ctx.stroke();

  // Dashed target centerline
  ctx.strokeStyle = "rgba(196, 181, 253, 0.72)";
  ctx.lineWidth = 1.2;
  ctx.setLineDash([6, 4]);
  ctx.beginPath();
  for (let i = 0; i <= samples; i++) {
    if (i === 0) ctx.moveTo(ptsCenter[i]!, ptsY[i]!);
    else ctx.lineTo(ptsCenter[i]!, ptsY[i]!);
  }
  ctx.stroke();
  ctx.setLineDash([]);

  // Subtle top-right reference badge
  const refTag = `REF ${refSlopeDbPerOct}/oct ±3dB`;
  ctx.font = "600 9px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
  const tw = ctx.measureText(refTag).width + 8;
  ctx.fillStyle = "rgba(15, 23, 42, 0.82)";
  ctx.strokeStyle = "rgba(167, 139, 250, 0.45)";
  ctx.lineWidth = 1;
  ctx.beginPath();
  ctx.roundRect(padX + innerW - tw - 2, plot.y + 4, tw, 14, 3);
  ctx.fill();
  ctx.stroke();
  ctx.fillStyle = "#ddd6fe";
  ctx.textAlign = "right";
  ctx.textBaseline = "middle";
  ctx.fillText(refTag, padX + innerW - 6, plot.y + 11.5);
}

const peakScanRawBuf = new Float32Array(321);
const peakScanHzBuf = new Float32Array(321);

/** Scans the visible frequency range (>= 20 Hz) to find up to `maxPeaks` separated local maxima. */
export function findVisibleCurvePeaks(
  curves: SliceActiveCurveData,
  viewport: Viewport,
  plot: PlotRect,
  tiltDbPerOct: number,
  minDb: number,
  maxPeaks: 1 | 2 | 3 = 1,
): SliceCurvePeak[] {
  if (curves.bins <= 1 || plot.h <= 20) return [];
  if (maxPeaks === 1) {
    const single = findVisibleCurvePeak(curves, viewport, plot, tiltDbPerOct, minDb);
    return single ? [single] : [];
  }

  const scanN = Math.min(Math.round(plot.h), 320);
  const rawVals = peakScanRawBuf;
  const hzVals = peakScanHzBuf;
  for (let i = 0; i <= scanN; i++) {
    const py = (i / scanN) * plot.h;
    const hz = viewport.screenYToFreq(py, plot.h);
    hzVals[i] = hz;
    rawVals[i] = hz >= 20 ? sampleActiveCurvesRawDb(curves, hz) : -160;
  }

  const candidates: SliceCurvePeak[] = [];
  for (let i = 0; i <= scanN; i++) {
    const v = rawVals[i]!;
    if (v <= minDb) continue;
    const prev = i > 0 ? rawVals[i - 1]! : -161;
    const next = i < scanN ? rawVals[i + 1]! : -161;
    if (v >= prev && v >= next && (v > prev || v > next)) {
      const hz = hzVals[i]!;
      const py = (i / scanN) * plot.h;
      candidates.push({
        rawDb: v,
        tiltedDb: applyTiltDb(v, hz, tiltDbPerOct),
        hz,
        plotY: py,
      });
    }
  }

  if (candidates.length === 0) {
    const single = findVisibleCurvePeak(curves, viewport, plot, tiltDbPerOct, minDb);
    return single ? [single] : [];
  }

  candidates.sort((a, b) => b.rawDb - a.rawDb);
  const minSepPx = Math.max(24, plot.h * 0.055);
  const picked: SliceCurvePeak[] = [];
  for (const c of candidates) {
    if (picked.every((p) => Math.abs(p.plotY - c.plotY) >= minSepPx)) {
      picked.push(c);
      if (picked.length >= maxPeaks) break;
    }
  }
  return picked;
}

/** Draws up to 1..3 static peak frequency pins and non-overlapping compact pills along the active curve. */
export function drawPeakAnnotation(ctx: CanvasRenderingContext2D, params: PeakAnnotationParams): void {
  const { plot, padX, innerW, viewport, floorDb, tiltDbPerOct, curves, dbToX, maxPeaks = 1 } = params;
  const peaks = findVisibleCurvePeaks(curves, viewport, plot, tiltDbPerOct, floorDb + 10, maxPeaks);
  if (peaks.length === 0) return;

  ctx.font = "600 9.5px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
  ctx.textAlign = "left";
  ctx.textBaseline = "middle";
  const boxH = 15;

  // Draw secondary peaks first so the #1 primary peak always renders cleanly on top
  for (let idx = peaks.length - 1; idx >= 0; idx--) {
    const peak = peaks[idx]!;
    const isPrimary = idx === 0;
    const px = dbToX(peak.tiltedDb);
    const py = plot.y + peak.plotY;

    ctx.fillStyle = isPrimary ? "#fbbf24" : "rgba(251, 191, 36, 0.72)";
    ctx.beginPath();
    ctx.arc(px, py, isPrimary ? 2.8 : 2.2, 0, Math.PI * 2);
    ctx.fill();
    ctx.strokeStyle = "rgba(11, 14, 21, 0.9)";
    ctx.lineWidth = 1;
    ctx.stroke();

    const pkLabel = `${formatFreqHz(peak.hz)} · ${peak.rawDb.toFixed(1)} dB`;
    const tw = ctx.measureText(pkLabel).width;
    const boxW = tw + 8;
    let bx = px - boxW - 6;
    if (bx < padX + 2) bx = Math.min(padX + innerW - boxW - 2, px + 6);
    const by = Math.max(plot.y + 3, Math.min(plot.y + plot.h - boxH - 3, py - boxH * 0.5));

    ctx.fillStyle = isPrimary ? "rgba(11, 14, 21, 0.86)" : "rgba(11, 14, 21, 0.76)";
    ctx.strokeStyle = isPrimary ? "rgba(251, 191, 36, 0.5)" : "rgba(251, 191, 36, 0.28)";
    ctx.lineWidth = 1;
    ctx.beginPath();
    ctx.roundRect(bx, by, boxW, boxH, 3);
    ctx.fill();
    ctx.stroke();

    ctx.fillStyle = isPrimary ? "#fde68a" : "rgba(253, 230, 138, 0.82)";
    ctx.fillText(pkLabel, bx + 4, by + boxH * 0.5 + 0.5);
  }
}

/** Linearly samples a linear-axis correlation spectrum [-1, +1] at `hz`. */
export function sampleLinearSpectrum(data: ArrayLike<number>, len: number, hz: number, nyq: number): number {
  if (len <= 1 || hz < 0 || hz > nyq) return 0;
  const binF = Math.min(len - 1, Math.max(0, (hz / nyq) * (len - 1)));
  const b0 = Math.floor(binF);
  const b1 = Math.min(len - 1, b0 + 1);
  const frac = binF - b0;
  return (data[b0] ?? 0) * (1 - frac) + (data[b1] ?? 0) * frac;
}

interface CorrStripScratch {
  canvas: HTMLCanvasElement;
  ctx: CanvasRenderingContext2D;
  imgData: ImageData | null;
  rows: number;
  lutSig: string;
  lutHz: Float32Array;
}

let corrStripScratch: CorrStripScratch | null = null;
let corrFallbackLutSig = "";
let corrFallbackLutHz = new Float32Array(0);

function getCorrLutHz(viewport: Viewport, plotH: number, stepPx: number, rows: number): Float32Array {
  const sig = `${viewport.freqScale}:${viewport.fMin.toFixed(2)}:${viewport.fMax.toFixed(2)}:${plotH.toFixed(1)}:${rows}`;
  if (corrStripScratch) {
    if (corrStripScratch.lutSig !== sig || corrStripScratch.lutHz.length < rows) {
      if (corrStripScratch.lutHz.length < rows) {
        corrStripScratch.lutHz = new Float32Array(rows);
      }
      for (let row = 0; row < rows; row++) {
        corrStripScratch.lutHz[row] = viewport.screenYToFreq(row * stepPx + stepPx * 0.5, plotH);
      }
      corrStripScratch.lutSig = sig;
    }
    return corrStripScratch.lutHz;
  }
  if (corrFallbackLutSig !== sig || corrFallbackLutHz.length < rows) {
    if (corrFallbackLutHz.length < rows) {
      corrFallbackLutHz = new Float32Array(rows);
    }
    for (let row = 0; row < rows; row++) {
      corrFallbackLutHz[row] = viewport.screenYToFreq(row * stepPx + stepPx * 0.5, plotH);
    }
    corrFallbackLutSig = sig;
  }
  return corrFallbackLutHz;
}

function ensureCorrStripScratch(rows: number): CorrStripScratch | null {
  if (typeof document === "undefined") return null;
  if (!corrStripScratch) {
    const canvas = document.createElement("canvas");
    canvas.width = 1;
    canvas.height = rows;
    const ctx = canvas.getContext("2d");
    if (!ctx) return null;
    corrStripScratch = {
      canvas,
      ctx,
      imgData: ctx.createImageData(1, rows),
      rows,
      lutSig: "",
      lutHz: new Float32Array(rows),
    };
  } else if (corrStripScratch.rows !== rows) {
    corrStripScratch.canvas.width = 1;
    corrStripScratch.canvas.height = rows;
    corrStripScratch.imgData = corrStripScratch.ctx.createImageData(1, rows);
    corrStripScratch.rows = rows;
  }
  return corrStripScratch;
}

/** Draws a vertical per-frequency stereo phase correlation heatmap strip aligned 1:1 with plot Y. */
export function drawCorrelationStrip(ctx: CanvasRenderingContext2D, params: CorrelationStripParams): void {
  const { plot, stripX, stripW, viewport, floorDb, corrData, energyA, energyB, bins, nyquistHz, hoverY } =
    params;
  if (plot.h < 12 || stripW < 4) return;

  ctx.save();
  // Dark recessed track
  ctx.fillStyle = "rgba(15, 23, 42, 0.78)";
  ctx.beginPath();
  ctx.roundRect(stripX, plot.y, stripW, plot.h, 3);
  ctx.fill();

  if (corrData && bins > 1) {
    ctx.save();
    ctx.beginPath();
    ctx.roundRect(stripX + 0.5, plot.y + 0.5, stripW - 1, plot.h - 1, 2.5);
    ctx.clip();

    const stepPx = 2;
    const rows = Math.max(1, Math.ceil(plot.h / stepPx));
    const nyq = Math.max(1, nyquistHz);
    const minVisibleDb = floorDb + 8;
    const inv22 = 1 / 22;
    const scratch = ensureCorrStripScratch(rows);
    const lutHz = getCorrLutHz(viewport, plot.h, stepPx, rows);

    if (scratch && scratch.imgData) {
      const pixels = scratch.imgData.data;
      for (let row = 0; row < rows; row++) {
        const hz = lutHz[row]!;
        const off = row * 4;
        if (hz < 0 || hz > nyq) {
          pixels[off + 3] = 0;
          continue;
        }

        let db = -160;
        if (energyA) db = Math.max(db, sampleLinearSpectrum(energyA, bins, hz, nyq));
        if (energyB) db = Math.max(db, sampleLinearSpectrum(energyB, bins, hz, nyq));
        const energyAlpha = Math.min(1, Math.max(0, (db - minVisibleDb) * inv22));
        if (energyAlpha <= 0.02) {
          pixels[off + 3] = 0;
          continue;
        }

        const r = Math.min(1, Math.max(-1, sampleLinearSpectrum(corrData, bins, hz, nyq)));
        let red: number;
        let grn: number;
        let blu: number;
        if (r >= 0) {
          // 0.0 amber (#f59e0b) -> +1.0 emerald (#10b981)
          const t = r;
          red = (245 + (16 - 245) * t + 0.5) | 0;
          grn = (158 + (185 - 158) * t + 0.5) | 0;
          blu = (11 + (129 - 11) * t + 0.5) | 0;
        } else {
          // 0.0 amber (#f59e0b) -> -1.0 rose-red (#f43f5e)
          const t = -r;
          red = (245 + (244 - 245) * t + 0.5) | 0;
          grn = (158 + (63 - 158) * t + 0.5) | 0;
          blu = (11 + (94 - 11) * t + 0.5) | 0;
        }
        pixels[off] = red;
        pixels[off + 1] = grn;
        pixels[off + 2] = blu;
        pixels[off + 3] = ((0.18 + 0.8 * energyAlpha) * 255 + 0.5) | 0;
      }
      scratch.ctx.putImageData(scratch.imgData, 0, 0);
      ctx.drawImage(scratch.canvas, stripX, plot.y, stripW, plot.h);
    } else {
      for (let row = 0; row < rows; row++) {
        const hz = lutHz[row]!;
        if (hz < 0 || hz > nyq) continue;

        let db = -160;
        if (energyA) db = Math.max(db, sampleLinearSpectrum(energyA, bins, hz, nyq));
        if (energyB) db = Math.max(db, sampleLinearSpectrum(energyB, bins, hz, nyq));
        const energyAlpha = Math.min(1, Math.max(0, (db - minVisibleDb) * inv22));
        if (energyAlpha <= 0.02) continue;

        const r = Math.min(1, Math.max(-1, sampleLinearSpectrum(corrData, bins, hz, nyq)));
        let red: number;
        let grn: number;
        let blu: number;
        if (r >= 0) {
          const t = r;
          red = Math.round(245 + (16 - 245) * t);
          grn = Math.round(158 + (185 - 158) * t);
          blu = Math.round(11 + (129 - 11) * t);
        } else {
          const t = -r;
          red = Math.round(245 + (244 - 245) * t);
          grn = Math.round(158 + (63 - 158) * t);
          blu = Math.round(11 + (94 - 11) * t);
        }
        ctx.fillStyle = `rgba(${red}, ${grn}, ${blu}, ${(0.18 + 0.8 * energyAlpha).toFixed(3)})`;
        ctx.fillRect(stripX, plot.y + row * stepPx, stripW, stepPx + 0.5);
      }
    }
    ctx.restore();
  }

  // Crisp subtle outline
  ctx.strokeStyle = "rgba(148, 163, 184, 0.24)";
  ctx.lineWidth = 1;
  ctx.beginPath();
  ctx.roundRect(stripX + 0.5, plot.y + 0.5, stripW - 1, plot.h - 1, 2.5);
  ctx.stroke();

  // Hover indicator bar across the strip
  if (hoverY !== undefined && hoverY !== null && hoverY >= plot.y && hoverY <= plot.y + plot.h) {
    ctx.fillStyle = "#f8fafc";
    ctx.fillRect(stripX - 1, hoverY - 1, stripW + 2, 2);
  }

  // Tiny phase symbol header above the strip
  if (plot.y >= 11) {
    ctx.font = "600 9px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
    ctx.fillStyle = "rgba(148, 163, 184, 0.72)";
    ctx.textAlign = "center";
    ctx.textBaseline = "bottom";
    ctx.fillText("φ", stripX + stripW * 0.5, plot.y - 2);
  }
  ctx.restore();
}

const SLICE_HOVER_FONT_ROW1 = "600 10px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
const SLICE_HOVER_FONT_ROW2 = "500 9.5px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";

export interface SliceReadoutCardParams {
  plot: PlotRect;
  padX: number;
  innerW: number;
  hoverPy: number;
  borderColor: string;
  row1Left: string;
  row1Right: string;
  row2Left: string;
  row2Right: string;
  row2RightColor: string;
  col1Align?: "left" | "right";
  colGap?: number;
  layoutKey: string;
  sampleRow1Left?: string;
  sampleRow1Right?: string;
  sampleRow2Left: string;
  sampleRow2Right: string;
}

const readoutCardWidthCache = new WeakMap<
  CanvasRenderingContext2D,
  Map<string, { leftColW: number; rightColW: number }>
>();

function getReadoutCardWidths(
  ctx: CanvasRenderingContext2D,
  layoutKey: string,
  sampleRow1Left: string,
  sampleRow1Right: string,
  sampleRow2Left: string,
  sampleRow2Right: string,
): { leftColW: number; rightColW: number } {
  let byLayout = readoutCardWidthCache.get(ctx);
  if (!byLayout) {
    byLayout = new Map();
    readoutCardWidthCache.set(ctx, byLayout);
  }
  const existing = byLayout.get(layoutKey);
  if (existing) return existing;

  ctx.font = SLICE_HOVER_FONT_ROW1;
  const col1W1 = ctx.measureText(sampleRow1Left).width;
  const col2W1 = ctx.measureText(sampleRow1Right).width;
  ctx.font = SLICE_HOVER_FONT_ROW2;
  const col1W2 = ctx.measureText(sampleRow2Left).width;
  const col2W2 = ctx.measureText(sampleRow2Right).width;
  const measured = {
    leftColW: Math.max(col1W1, col1W2),
    rightColW: Math.max(col2W1, col2W2),
  };
  byLayout.set(layoutKey, measured);
  return measured;
}

/** Semantic phase correlation readout color: rose (< -0.2), amber (-0.2..+0.2), emerald (>= +0.2). */
export function phaseCorrelationColor(corr: number): string {
  return corr < -0.2 ? "#fb7185" : corr < 0.2 ? "#fbbf24" : "#34d399";
}

/**
 * Draws the shared fixed-width 2x2 tabular floating hover readout card used by both
 * 2D RTA (`drawSliceHoverOverlay`) and Aurora Nebula (`NebulaLayer.render`).
 */
export function drawSliceReadoutCard(ctx: CanvasRenderingContext2D, params: SliceReadoutCardParams): void {
  const {
    plot,
    padX,
    innerW,
    hoverPy,
    borderColor,
    row1Left,
    row1Right,
    row2Left,
    row2Right,
    row2RightColor,
    col1Align = "left",
    colGap = 10,
    layoutKey,
    sampleRow1Left = "99.99 kHz",
    sampleRow1Right = "C#9 +50¢",
    sampleRow2Left,
    sampleRow2Right,
  } = params;

  const padInner = 6;
  const { leftColW, rightColW } = getReadoutCardWidths(
    ctx,
    layoutKey,
    sampleRow1Left,
    sampleRow1Right,
    sampleRow2Left,
    sampleRow2Right,
  );
  const cardW = Math.min(innerW - 4, Math.ceil(padInner * 2 + leftColW + colGap + rightColW));
  const cardH = 31;
  const cardX = padX + 2;
  const cardY = hoverPy < 52 ? plot.y + plot.h - cardH - 4 : plot.y + 4;

  ctx.fillStyle = "rgba(9, 12, 19, 0.92)";
  ctx.strokeStyle = borderColor;
  ctx.lineWidth = 1;
  ctx.beginPath();
  ctx.roundRect(cardX, cardY, cardW, cardH, 4);
  ctx.fill();
  ctx.stroke();

  ctx.save();
  ctx.beginPath();
  ctx.roundRect(cardX, cardY, cardW, cardH, 4);
  ctx.clip();

  const col1X = col1Align === "right" ? cardX + padInner + leftColW : cardX + padInner;
  const col2X = cardX + padInner + leftColW + colGap;

  ctx.textBaseline = "top";
  ctx.font = SLICE_HOVER_FONT_ROW1;
  ctx.fillStyle = "#e0f2fe";
  ctx.textAlign = col1Align;
  ctx.fillText(row1Left, col1X, cardY + 4);
  ctx.textAlign = "left";
  ctx.fillText(row1Right, col2X, cardY + 4);

  ctx.font = SLICE_HOVER_FONT_ROW2;
  ctx.fillStyle = "#cbd5e1";
  ctx.textAlign = col1Align;
  ctx.fillText(row2Left, col1X, cardY + 17);
  if (row2Right) {
    ctx.textAlign = "left";
    ctx.fillStyle = row2RightColor;
    ctx.fillText(row2Right, col2X, cardY + 17);
  }
  ctx.restore();
}

/** Draws the direct 2D slice hover crosshair, curve intersection dot, and floating readout pill. */
export function drawSliceHoverOverlay(ctx: CanvasRenderingContext2D, params: SliceHoverOverlayParams): void {
  const {
    plot,
    padX,
    innerW,
    floorDb,
    spanDb,
    viewport,
    tiltDbPerOct,
    hover,
    curves,
    dbToX,
    corrData,
    corrBins,
    corrNyquistHz,
  } = params;
  if (hover.y < plot.y || hover.y > plot.y + plot.h) return;

  const hy = hover.y;
  const hx = Math.max(padX, Math.min(padX + innerW, hover.x));
  const hoverPy = hy - plot.y;
  const hoverHz = viewport.screenYToFreq(hoverPy, plot.h);
  const pitch = formatPitchNoteTabular(hoverHz);
  const cursorDb = floorDb + ((hx - padX) / innerW) * spanDb;

  let curveRawDb: number | null = null;
  let curveX: number | null = null;
  if (curves && curves.bins > 1) {
    const raw = sampleActiveCurvesRawDb(curves, hoverHz);
    if (raw > -158) {
      curveRawDb = raw;
      curveX = dbToX(applyTiltDb(raw, hoverHz, tiltDbPerOct));
    }
  }

  let hoverCorr: number | null = null;
  if (corrData && corrBins && corrBins > 1 && corrNyquistHz && corrNyquistHz > 0) {
    hoverCorr = Math.min(1, Math.max(-1, sampleLinearSpectrum(corrData, corrBins, hoverHz, corrNyquistHz)));
  }

  // Crosshair lines
  ctx.save();
  ctx.setLineDash([3, 3]);
  ctx.strokeStyle = "rgba(56, 189, 248, 0.65)";
  ctx.lineWidth = 1;
  ctx.beginPath();
  ctx.moveTo(padX, hy);
  ctx.lineTo(padX + innerW, hy);
  ctx.moveTo(hx, plot.y);
  ctx.lineTo(hx, plot.y + plot.h);
  ctx.stroke();
  ctx.setLineDash([]);

  if (curveX !== null) {
    ctx.fillStyle = "#38bdf8";
    ctx.beginPath();
    ctx.arc(curveX, hy, 3.2, 0, Math.PI * 2);
    ctx.fill();
    ctx.strokeStyle = "#f8fafc";
    ctx.lineWidth = 1.2;
    ctx.stroke();
  }

  // Floating readout card placed away from cursor vertically with fixed 2-column tabular alignment:
  // Col 1 (freq / dB) is right-aligned to a fixed rail so units never dance;
  // Col 2 (tabular pitch / phase) is left-aligned to a fixed rail with reserved width.
  const hasCorr = hoverCorr !== null;
  const corrStr = hoverCorr !== null ? `φ ${hoverCorr >= 0 ? "+" : ""}${hoverCorr.toFixed(2)}` : "";
  const left2 = hasCorr
    ? curveRawDb !== null
      ? `${curveRawDb.toFixed(1)} dB`
      : `${cursorDb.toFixed(0)} dB`
    : curveRawDb !== null
      ? `${curveRawDb.toFixed(1)} dBFS`
      : `${cursorDb.toFixed(1)} dBFS`;
  const right2 = hasCorr ? corrStr : curveRawDb !== null ? `(${cursorDb.toFixed(0)} dB)` : "";

  drawSliceReadoutCard(ctx, {
    plot,
    padX,
    innerW,
    hoverPy,
    borderColor: "rgba(56, 189, 248, 0.55)",
    row1Left: formatFreqHzTabular(hoverHz),
    row1Right: pitch,
    row2Left: left2,
    row2Right: right2,
    row2RightColor: hoverCorr !== null ? phaseCorrelationColor(hoverCorr) : "#94a3b8",
    col1Align: "right",
    colGap: 10,
    layoutKey: hasCorr ? "rta:corr" : "rta:plain",
    sampleRow2Left: hasCorr ? "-140.0 dB" : "-140.0 dBFS",
    sampleRow2Right: hasCorr ? "φ +1.00" : "(-140 dB)",
  });
  ctx.restore();
}

/**
 * Draws the 1:1 frequency-aligned bandpass highlight band and out-of-band dimming veil
 * on the 2D Slice canvas so Alt+Drag / Bandpass Solo frequency bounds mirror the spectrogram live.
 */
export function drawBandpassHighlightOverlay(
  ctx: CanvasRenderingContext2D,
  params: BandpassHighlightParams,
): void {
  const { plot, padX, innerW, viewport, bpLowHz, bpHighHz } = params;
  if (plot.h < 8 || bpHighHz <= bpLowHz + 0.5) return;

  const yTopRaw = plot.y + viewport.freqToPlotY(bpHighHz, plot.h);
  const yBotRaw = plot.y + viewport.freqToPlotY(Math.max(0, bpLowHz), plot.h);
  const y0 = Math.max(plot.y, Math.min(plot.y + plot.h, Math.min(yTopRaw, yBotRaw)));
  const y1 = Math.max(plot.y, Math.min(plot.y + plot.h, Math.max(yTopRaw, yBotRaw)));
  const bandH = y1 - y0;

  ctx.save();
  // Attenuate out-of-band frequencies above and below the passband
  ctx.fillStyle = "rgba(5, 8, 15, 0.48)";
  if (y0 > plot.y) {
    ctx.fillRect(padX, plot.y, innerW, y0 - plot.y);
  }
  if (y1 < plot.y + plot.h) {
    ctx.fillRect(padX, y1, innerW, plot.y + plot.h - y1);
  }

  if (bandH > 0.5) {
    // Passband cyan highlight wash
    ctx.fillStyle = "rgba(34, 211, 238, 0.085)";
    ctx.fillRect(padX, y0, innerW, bandH);

    // Crisp left-edge cyan passband rail
    ctx.fillStyle = "rgba(34, 211, 238, 0.85)";
    ctx.fillRect(padX, y0, 2, bandH);
  }

  // Passband cutoff lines (only draw when inside visible frequency window)
  ctx.strokeStyle = "rgba(34, 211, 238, 0.72)";
  ctx.lineWidth = 1;
  ctx.setLineDash([4, 3]);
  if (yTopRaw >= plot.y && yTopRaw <= plot.y + plot.h) {
    ctx.beginPath();
    ctx.moveTo(padX, yTopRaw);
    ctx.lineTo(padX + innerW, yTopRaw);
    ctx.stroke();
  }
  if (yBotRaw >= plot.y && yBotRaw <= plot.y + plot.h) {
    ctx.beginPath();
    ctx.moveTo(padX, yBotRaw);
    ctx.lineTo(padX + innerW, yBotRaw);
    ctx.stroke();
  }
  ctx.setLineDash([]);

  // Compact passband tag anchored inside the highlighted band when room permits
  if (bandH >= 18) {
    const tag = `BP ${formatFreqHz(bpLowHz)}–${formatFreqHz(bpHighHz)}`;
    ctx.font = "600 8.5px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
    const tw = ctx.measureText(tag).width + 8;
    if (tw <= innerW - 6) {
      const tx = padX + 5;
      const ty = Math.min(y1 - 15, Math.max(plot.y + 3, y0 + 3));
      ctx.fillStyle = "rgba(8, 25, 38, 0.84)";
      ctx.strokeStyle = "rgba(34, 211, 238, 0.5)";
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.roundRect(tx, ty, tw, 13, 3);
      ctx.fill();
      ctx.stroke();
      ctx.fillStyle = "#a5f3fc";
      ctx.textAlign = "left";
      ctx.textBaseline = "middle";
      ctx.fillText(tag, tx + 4, ty + 7);
    }
  }
  ctx.restore();
}
