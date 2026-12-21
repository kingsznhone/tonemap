import { type AudioMetrics, formatFreqHz, formatPitchNote } from "../bridge/protocol";
import type { PlotRect } from "./axis_drawing";
import type { TileAxisMeta } from "./tile_manager";
import type { Viewport } from "./viewport";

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
    const melMax = Math.max(1e-6, 2595.0 * Math.log10(1.0 + tHi / 700.0));
    const norm = Math.min(1, Math.max(0, (2595.0 * Math.log10(1.0 + Math.max(0, hz) / 700.0)) / melMax));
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

/** Samples frequency and raw dB at a plot-local Y coordinate across the active slice curves. */
export function sampleActiveCurvesAtPlotY(
  curves: SliceActiveCurveData,
  viewport: Viewport,
  plotH: number,
  plotY: number,
): { hz: number; rawDb: number } {
  const hz = viewport.screenYToFreq(plotY, plotH);
  return { hz, rawDb: sampleActiveCurvesRawDb(curves, hz) };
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

/** Draws the static peak frequency pin and compact pill along the active curve. */
export function drawPeakAnnotation(ctx: CanvasRenderingContext2D, params: PeakAnnotationParams): void {
  const { plot, padX, innerW, viewport, floorDb, tiltDbPerOct, curves, dbToX } = params;
  const peak = findVisibleCurvePeak(curves, viewport, plot, tiltDbPerOct, floorDb + 10);
  if (!peak) return;

  const px = dbToX(peak.tiltedDb);
  const py = plot.y + peak.plotY;

  ctx.fillStyle = "#fbbf24";
  ctx.beginPath();
  ctx.arc(px, py, 2.8, 0, Math.PI * 2);
  ctx.fill();
  ctx.strokeStyle = "rgba(11, 14, 21, 0.9)";
  ctx.lineWidth = 1;
  ctx.stroke();

  const pkLabel = `${formatFreqHz(peak.hz)} · ${peak.rawDb.toFixed(1)} dB`;
  ctx.font = "600 9.5px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
  const tw = ctx.measureText(pkLabel).width;
  const boxW = tw + 8;
  const boxH = 15;
  let bx = px - boxW - 6;
  if (bx < padX + 2) bx = Math.min(padX + innerW - boxW - 2, px + 6);
  const by = Math.max(plot.y + 3, Math.min(plot.y + plot.h - boxH - 3, py - boxH * 0.5));

  ctx.fillStyle = "rgba(11, 14, 21, 0.84)";
  ctx.strokeStyle = "rgba(251, 191, 36, 0.45)";
  ctx.lineWidth = 1;
  ctx.beginPath();
  ctx.roundRect(bx, by, boxW, boxH, 3);
  ctx.fill();
  ctx.stroke();

  ctx.fillStyle = "#fde68a";
  ctx.textAlign = "left";
  ctx.textBaseline = "middle";
  ctx.fillText(pkLabel, bx + 4, by + boxH * 0.5 + 0.5);
}

/** Draws the direct 2D slice hover crosshair, curve intersection dot, and floating readout pill. */
export function drawSliceHoverOverlay(ctx: CanvasRenderingContext2D, params: SliceHoverOverlayParams): void {
  const { plot, padX, innerW, floorDb, spanDb, viewport, tiltDbPerOct, hover, curves, dbToX } = params;
  if (hover.y < plot.y || hover.y > plot.y + plot.h) return;

  const hy = hover.y;
  const hx = Math.max(padX, Math.min(padX + innerW, hover.x));
  const hoverPy = hy - plot.y;
  const hoverHz = viewport.screenYToFreq(hoverPy, plot.h);
  const pitch = formatPitchNote(hoverHz);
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

  // Floating readout card placed away from cursor vertically
  const line1 = `${formatFreqHz(hoverHz)}  ${pitch}`;
  const line2 =
    curveRawDb !== null
      ? `${curveRawDb.toFixed(1)} dBFS  (${cursorDb.toFixed(0)} dB)`
      : `${cursorDb.toFixed(1)} dBFS`;
  ctx.font = "600 10px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
  const w1 = ctx.measureText(line1).width;
  ctx.font = "500 9.5px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
  const w2 = ctx.measureText(line2).width;
  const cardW = Math.min(innerW - 4, Math.max(w1, w2) + 12);
  const cardH = 31;
  const cardX = padX + 2;
  const nearTop = hoverPy < 52;
  const cardY = nearTop ? plot.y + plot.h - cardH - 4 : plot.y + 4;

  ctx.fillStyle = "rgba(9, 12, 19, 0.92)";
  ctx.strokeStyle = "rgba(56, 189, 248, 0.55)";
  ctx.lineWidth = 1;
  ctx.beginPath();
  ctx.roundRect(cardX, cardY, cardW, cardH, 4);
  ctx.fill();
  ctx.stroke();

  ctx.textAlign = "left";
  ctx.textBaseline = "top";
  ctx.font = "600 10px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
  ctx.fillStyle = "#e0f2fe";
  ctx.fillText(line1, cardX + 6, cardY + 4);
  ctx.font = "500 9.5px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
  ctx.fillStyle = "#cbd5e1";
  ctx.fillText(line2, cardX + 6, cardY + 17);
  ctx.restore();
}
