import { type ChannelMode, type WaveformFrame, formatTimeSec } from "../bridge/protocol";
import type { PlotRect } from "./axis_drawing";
import type { Viewport } from "./viewport";

export interface WaveformHoverInfo {
  laneLabel: string;
  /** Exact sample value in raw mode, or signed peak excursion in envelope mode. */
  value: number;
  /** Min / max envelope at hovered column (envelope mode). */
  minVal: number;
  maxVal: number;
  rmsVal: number;
  isRaw: boolean;
  clipped: boolean;
}

export interface LanePalette {
  rgb: [number, number, number];
  stroke: string;
  rmsCore: string;
  dot: string;
  sinc: string;
  badgeText: string;
}

export const WAVE_AMP_MIN = 0.001; // -60 dBFS
export const WAVE_AMP_MAX = 8.0; // +18 dBFS
export const WAVE_AMP_DEFAULT = 1.08; // Slight headroom so ±1.0 (0 dBFS) red lines sit cleanly inside plot

export function computeDefaultWaveAmpMax(isFloatPcm: boolean, peakDbfs: number | null | undefined): number {
  if (
    isFloatPcm &&
    peakDbfs !== null &&
    peakDbfs !== undefined &&
    Number.isFinite(peakDbfs) &&
    peakDbfs > 0.1
  ) {
    const lin = Math.pow(10, peakDbfs / 20);
    return Math.max(WAVE_AMP_DEFAULT, Math.min(WAVE_AMP_MAX, lin * 1.16));
  }
  return WAVE_AMP_DEFAULT;
}

export function formatLinearAmp(v: number, ampMax: number): string {
  const decimals = ampMax <= 0.05 ? 4 : ampMax <= 0.4 ? 3 : 2;
  const sign = v > 0 ? "+" : "";
  return `${sign}${v.toFixed(decimals)}`;
}

export function formatAmpDbfs(absVal: number): string {
  if (absVal <= 1e-7) return "-∞ dBFS";
  const db = 20 * Math.log10(absVal);
  return `${db > 0 ? "+" : ""}${db.toFixed(1)} dBFS`;
}

export function rgba(rgb: [number, number, number], a: number): string {
  return `rgba(${rgb[0]}, ${rgb[1]}, ${rgb[2]}, ${a.toFixed(3)})`;
}

export function laneLabelFor(
  lanes: 1 | 2,
  laneIdx: number,
  channelMode: ChannelMode,
  isStereoDoc: boolean,
): string {
  if (lanes === 2) return laneIdx === 0 ? "L" : "R";
  if (!isStereoDoc) return "M";
  switch (channelMode) {
    case "left":
      return "L";
    case "right":
      return "R";
    case "mid":
      return "Mid";
    case "side":
      return "Side";
    default:
      return "M";
  }
}

export function lanePaletteFor(
  lanes: 1 | 2,
  laneIdx: number,
  channelMode: ChannelMode,
  isStereoDoc: boolean,
): LanePalette {
  if (lanes === 2) {
    return laneIdx === 0
      ? {
          rgb: [56, 189, 248],
          stroke: "rgba(56, 189, 248, 0.90)",
          rmsCore: "rgba(56, 189, 248, 0.94)",
          dot: "#7dd3fc",
          sinc: "rgba(186, 230, 253, 0.65)",
          badgeText: "#7dd3fc",
        }
      : {
          rgb: [244, 114, 182],
          stroke: "rgba(244, 114, 182, 0.88)",
          rmsCore: "rgba(244, 114, 182, 0.92)",
          dot: "#f9a8d4",
          sinc: "rgba(251, 207, 232, 0.65)",
          badgeText: "#f9a8d4",
        };
  }
  if (isStereoDoc && channelMode === "left") {
    return lanePaletteFor(2, 0, channelMode, true);
  }
  if (isStereoDoc && channelMode === "right") {
    return lanePaletteFor(2, 1, channelMode, true);
  }
  if (isStereoDoc && channelMode === "side") {
    return {
      rgb: [167, 139, 250],
      stroke: "rgba(167, 139, 250, 0.90)",
      rmsCore: "rgba(167, 139, 250, 0.94)",
      dot: "#c4b5fd",
      sinc: "rgba(221, 214, 254, 0.65)",
      badgeText: "#c4b5fd",
    };
  }
  return {
    rgb: [203, 213, 225],
    stroke: "rgba(226, 232, 240, 0.88)",
    rmsCore: "rgba(226, 232, 240, 0.92)",
    dot: "#f1f5f9",
    sinc: "rgba(241, 245, 249, 0.62)",
    badgeText: "#e2e8f0",
  };
}

function chooseAmpTickStep(ampMax: number): number {
  const target = ampMax / 2.2;
  const candidates = [0.0005, 0.001, 0.002, 0.005, 0.01, 0.02, 0.05, 0.1, 0.2, 0.25, 0.5, 1.0, 2.0, 4.0];
  for (const c of candidates) {
    if (c >= target) return c;
  }
  return 4.0;
}

function drawLaneYAxisAndGrid(
  ctx: CanvasRenderingContext2D,
  plot: PlotRect,
  laneTop: number,
  laneH: number,
  ampMax: number,
  showGrid: boolean,
  compact: boolean,
): void {
  const laneMid = laneTop + laneH * 0.5;
  const halfH = laneH * 0.5;
  const ampToY = (a: number) => laneMid - (a / ampMax) * halfH;

  const y0 = Math.round(laneMid) + 0.5;
  ctx.strokeStyle = "rgba(148, 163, 184, 0.30)";
  ctx.lineWidth = 1;
  ctx.beginPath();
  ctx.moveTo(plot.x, y0);
  ctx.lineTo(plot.x + plot.w, y0);
  ctx.stroke();

  const step = chooseAmpTickStep(ampMax);
  const ticks: number[] = [0];
  for (let v = step; v <= ampMax * 0.985; v += step) {
    ticks.push(v, -v);
  }
  if (ampMax >= 1.0 && !ticks.some((t) => Math.abs(t - 1.0) < step * 0.35)) {
    ticks.push(1.0, -1.0);
  }

  ctx.font = "10.5px 'Cascadia Mono', ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
  ctx.textAlign = "right";
  ctx.textBaseline = "middle";
  const minLabelGap = compact ? 15 : 18;
  const drawnYs: number[] = [];

  ticks.sort((a, b) => {
    const pa = Math.abs(Math.abs(a) - 1.0) < 1e-4 ? 0 : Math.abs(a) < 1e-6 ? 1 : 2;
    const pb = Math.abs(Math.abs(b) - 1.0) < 1e-4 ? 0 : Math.abs(b) < 1e-6 ? 1 : 2;
    return pa - pb || Math.abs(a) - Math.abs(b);
  });

  for (const v of ticks) {
    const y = ampToY(v);
    if (y < laneTop + 5 || y > laneTop + laneH - 5) continue;
    const isZeroDb = Math.abs(Math.abs(v) - 1.0) < 1e-4;
    const isZero = Math.abs(v) < 1e-6;

    if (showGrid && !isZero && !isZeroDb) {
      const gy = Math.round(y) + 0.5;
      ctx.strokeStyle = "rgba(148, 163, 184, 0.11)";
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.moveTo(plot.x, gy);
      ctx.lineTo(plot.x + plot.w, gy);
      ctx.stroke();
    }

    if (drawnYs.some((py) => Math.abs(py - y) < minLabelGap)) continue;
    drawnYs.push(y);

    ctx.strokeStyle = isZeroDb ? "rgba(239, 68, 68, 0.85)" : "rgba(148, 163, 184, 0.45)";
    ctx.lineWidth = 1;
    ctx.beginPath();
    ctx.moveTo(plot.x - 4, Math.round(y) + 0.5);
    ctx.lineTo(plot.x, Math.round(y) + 0.5);
    ctx.stroke();

    ctx.fillStyle = isZeroDb ? "#f87171" : isZero ? "#cbd5e1" : "#94a3b8";
    const text = isZeroDb ? (v > 0 ? "+0dB" : "−0dB") : isZero ? "0" : formatLinearAmp(v, ampMax);
    ctx.fillText(text, plot.x - 7, y);
  }
}

function drawRightAmplitudeLegend(
  ctx: CanvasRenderingContext2D,
  plot: PlotRect,
  ampMax: number,
  isFloatPcm: boolean,
  frame: WaveformFrame | null,
): void {
  const rx = plot.x + plot.w + 8;
  ctx.font = "10px 'Cascadia Mono', ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
  ctx.textAlign = "left";
  ctx.textBaseline = "top";
  const dbTop = 20 * Math.log10(Math.max(1e-6, ampMax));
  const dbStr = `${dbTop >= 0 ? "+" : ""}${dbTop.toFixed(1)}`;
  ctx.fillStyle = ampMax > 1.01 ? "#fb923c" : "#94a3b8";
  ctx.fillText(dbStr, rx, plot.y + 2);
  ctx.fillStyle = "#64748b";
  ctx.fillText("dBFS", rx, plot.y + 14);

  if (frame) {
    ctx.fillStyle = frame.mode === "raw" ? "#38bdf8" : "#64748b";
    ctx.fillText(frame.mode === "raw" ? "PCM" : "ENV", rx, plot.y + 34);
    if (frame.hasClip) {
      ctx.fillStyle = isFloatPcm ? "#fb923c" : "#f87171";
      ctx.fillText(isFloatPcm ? ">0dB" : "CLIP", rx, plot.y + 48);
    }
  }
}

export function drawWaveformStaticBackground(
  ctx: CanvasRenderingContext2D,
  plot: PlotRect,
  cssWidth: number,
  cssHeight: number,
  dpr: number,
  lanes: 1 | 2,
  laneGap: number,
  laneH: number,
  ampMax: number,
  isFloatPcm: boolean,
  showGrid: boolean,
  hasDoc: boolean,
  frame: WaveformFrame | null,
  transparentPlot = false,
  channelMode: ChannelMode = "mono_mix",
  isStereoDoc = false,
): void {
  ctx.save();
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
  ctx.clearRect(0, 0, cssWidth, cssHeight);

  if (!transparentPlot) {
    ctx.fillStyle = "#070a10";
    ctx.fillRect(plot.x, plot.y, plot.w, plot.h);
  }
  ctx.strokeStyle = "rgba(148, 163, 184, 0.25)";
  ctx.lineWidth = 1;
  ctx.strokeRect(plot.x - 0.5, plot.y - 0.5, plot.w + 1, plot.h + 1);

  if (!hasDoc) {
    ctx.restore();
    return;
  }

  drawRightAmplitudeLegend(ctx, plot, ampMax, isFloatPcm, frame);

  for (let li = 0; li < lanes; li++) {
    const laneTop = plot.y + li * (laneH + laneGap);
    const laneMid = laneTop + laneH * 0.5;
    const halfH = laneH * 0.5;
    const ampToY = (a: number) => laneMid - (a / ampMax) * halfH;

    if (lanes === 2) {
      if (!transparentPlot) {
        ctx.fillStyle = li === 0 ? "rgba(15, 23, 42, 0.35)" : "rgba(15, 23, 42, 0.24)";
        ctx.fillRect(plot.x, laneTop, plot.w, laneH);
      }
      if (li === 1) {
        ctx.strokeStyle = "rgba(148, 163, 184, 0.22)";
        ctx.lineWidth = 1;
        ctx.beginPath();
        ctx.moveTo(plot.x, laneTop - laneGap * 0.5);
        ctx.lineTo(plot.x + plot.w, laneTop - laneGap * 0.5);
        ctx.stroke();
      }
    }

    drawLaneYAxisAndGrid(ctx, plot, laneTop, laneH, ampMax, showGrid, lanes === 2);

    if (ampMax > 1.0) {
      ctx.save();
      ctx.beginPath();
      ctx.rect(plot.x, laneTop, plot.w, laneH);
      ctx.clip();
      const yPos1 = ampToY(1.0);
      const yNeg1 = ampToY(-1.0);
      ctx.fillStyle = isFloatPcm ? "rgba(249, 115, 22, 0.06)" : "rgba(239, 68, 68, 0.07)";
      if (yPos1 > laneTop) {
        ctx.fillRect(plot.x, laneTop, plot.w, yPos1 - laneTop);
      }
      if (yNeg1 < laneTop + laneH) {
        ctx.fillRect(plot.x, yNeg1, plot.w, laneTop + laneH - yNeg1);
      }
      ctx.restore();
    }

    // When WebGL2 renders the waveform underneath on glCanvas, bake the static ±0 dBFS
    // reference lines and L/R badges once into the cached chrome canvas too (0 per-frame work).
    if (transparentPlot) {
      const palette = lanePaletteFor(lanes, li, channelMode, isStereoDoc);
      ctx.save();
      ctx.beginPath();
      ctx.rect(plot.x, laneTop, plot.w, laneH);
      ctx.clip();
      if (ampMax >= 1.0) {
        const yPos1 = Math.round(ampToY(1.0)) + 0.5;
        const yNeg1 = Math.round(ampToY(-1.0)) + 0.5;
        ctx.strokeStyle = "rgba(239, 68, 68, 0.78)";
        ctx.lineWidth = 1;
        ctx.setLineDash([4, 3]);
        if (yPos1 >= laneTop && yPos1 <= laneTop + laneH) {
          ctx.beginPath();
          ctx.moveTo(plot.x, yPos1);
          ctx.lineTo(plot.x + plot.w, yPos1);
          ctx.stroke();
        }
        if (yNeg1 >= laneTop && yNeg1 <= laneTop + laneH) {
          ctx.beginPath();
          ctx.moveTo(plot.x, yNeg1);
          ctx.lineTo(plot.x + plot.w, yNeg1);
          ctx.stroke();
        }
        ctx.setLineDash([]);
      }
      const label = laneLabelFor(lanes, li, channelMode, isStereoDoc);
      ctx.font = "600 10.5px 'Cascadia Mono', ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
      const tw = ctx.measureText(label).width;
      ctx.fillStyle = "rgba(7, 10, 16, 0.72)";
      ctx.beginPath();
      ctx.roundRect(plot.x + 6, laneTop + 5, tw + 10, 16, 4);
      ctx.fill();
      ctx.fillStyle = palette.badgeText;
      ctx.textAlign = "left";
      ctx.textBaseline = "middle";
      ctx.fillText(label, plot.x + 11, laneTop + 13.5);
      ctx.restore();
    }
  }

  ctx.restore();
}

export function drawWaveformForegroundOverlays(
  ctx: CanvasRenderingContext2D,
  plot: PlotRect,
  dpr: number,
  viewport: Viewport,
  lanes: 1 | 2,
  laneGap: number,
  laneH: number,
  ampMax: number,
  channelMode: ChannelMode,
  isStereoDoc: boolean,
  clippedTimesSec?: number[],
  clipsOnly = false,
): void {
  if (clipsOnly) {
    if (!clippedTimesSec || clippedTimesSec.length === 0) return;
    ctx.save();
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.beginPath();
    ctx.rect(plot.x, plot.y, plot.w, laneH);
    ctx.clip();
    ctx.fillStyle = "rgba(239, 68, 68, 0.85)";
    for (let i = 0; i < clippedTimesSec.length; i++) {
      const ct = clippedTimesSec[i]!;
      if (ct < viewport.tStart || ct > viewport.tEnd) continue;
      const cx = plot.x + viewport.timeToPlotX(ct, plot.w);
      ctx.fillRect(cx - 1, plot.y, 2, 5);
    }
    ctx.restore();
    return;
  }

  ctx.save();
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);

  for (let li = 0; li < lanes; li++) {
    const laneTop = plot.y + li * (laneH + laneGap);
    const laneMid = laneTop + laneH * 0.5;
    const halfH = laneH * 0.5;
    const ampToY = (a: number) => laneMid - (a / ampMax) * halfH;
    const palette = lanePaletteFor(lanes, li, channelMode, isStereoDoc);

    ctx.save();
    ctx.beginPath();
    ctx.rect(plot.x, laneTop, plot.w, laneH);
    ctx.clip();

    // Crisp ±1.0 (0 dBFS) crimson dashed reference lines drawn ABOVE waveform so flat-tops stand out
    if (ampMax >= 1.0) {
      const yPos1 = Math.round(ampToY(1.0)) + 0.5;
      const yNeg1 = Math.round(ampToY(-1.0)) + 0.5;
      ctx.strokeStyle = "rgba(239, 68, 68, 0.78)";
      ctx.lineWidth = 1;
      ctx.setLineDash([4, 3]);
      if (yPos1 >= laneTop && yPos1 <= laneTop + laneH) {
        ctx.beginPath();
        ctx.moveTo(plot.x, yPos1);
        ctx.lineTo(plot.x + plot.w, yPos1);
        ctx.stroke();
      }
      if (yNeg1 >= laneTop && yNeg1 <= laneTop + laneH) {
        ctx.beginPath();
        ctx.moveTo(plot.x, yNeg1);
        ctx.lineTo(plot.x + plot.w, yNeg1);
        ctx.stroke();
      }
      ctx.setLineDash([]);
    }

    if (clippedTimesSec && clippedTimesSec.length > 0 && li === 0) {
      ctx.fillStyle = "rgba(239, 68, 68, 0.85)";
      for (let i = 0; i < clippedTimesSec.length; i++) {
        const ct = clippedTimesSec[i]!;
        if (ct < viewport.tStart || ct > viewport.tEnd) continue;
        const cx = plot.x + viewport.timeToPlotX(ct, plot.w);
        ctx.fillRect(cx - 1, laneTop, 2, 5);
      }
    }

    const label = laneLabelFor(lanes, li, channelMode, isStereoDoc);
    ctx.font = "600 10.5px 'Cascadia Mono', ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
    const tw = ctx.measureText(label).width;
    ctx.fillStyle = "rgba(7, 10, 16, 0.72)";
    ctx.beginPath();
    ctx.roundRect(plot.x + 6, laneTop + 5, tw + 10, 16, 4);
    ctx.fill();
    ctx.fillStyle = palette.badgeText;
    ctx.textAlign = "left";
    ctx.textBaseline = "middle";
    ctx.fillText(label, plot.x + 11, laneTop + 13.5);

    ctx.restore();
  }

  ctx.restore();
}

export function sampleWaveformHoverInfo(
  frame: WaveformFrame | null,
  timeSec: number,
  pointerPlotY: number,
  plotH: number,
  channelMode: ChannelMode,
  isStereoDoc: boolean,
): WaveformHoverInfo | null {
  if (!frame || frame.count === 0 || timeSec < frame.startSec || timeSec > frame.endSec + 1e-6) {
    return null;
  }
  const lanes = frame.lanes;
  const laneIdx = lanes === 2 && pointerPlotY > plotH * 0.5 ? 1 : 0;
  const laneLabel = laneLabelFor(lanes, laneIdx, channelMode, isStereoDoc);
  const span = Math.max(1e-9, frame.endSec - frame.startSec);
  const ratio = Math.max(0, Math.min(1, (timeSec - frame.startSec) / span));
  const clipThresh = frame.isFloatPcm ? 1.0001 : 0.9999;

  if (frame.mode === "raw") {
    const arr = frame.samples[laneIdx];
    if (!arr || arr.length === 0) return null;
    const idx = Math.max(0, Math.min(arr.length - 1, Math.round(ratio * (arr.length - 1))));
    const v = arr[idx]!;
    return {
      laneLabel,
      value: v,
      minVal: v,
      maxVal: v,
      rmsVal: Math.abs(v),
      isRaw: true,
      clipped: Math.abs(v) >= clipThresh,
    };
  }

  const env = frame.envelopes[laneIdx];
  if (!env || env.length < 3) return null;
  const idx = Math.max(0, Math.min(frame.count - 1, Math.floor(ratio * frame.count)));
  const mn = env[idx * 3]!;
  const mx = env[idx * 3 + 1]!;
  const rms = env[idx * 3 + 2]!;
  const peak = Math.abs(mx) >= Math.abs(mn) ? mx : mn;
  return {
    laneLabel,
    value: peak,
    minVal: mn,
    maxVal: mx,
    rmsVal: rms,
    isRaw: false,
    clipped: Math.abs(peak) >= clipThresh,
  };
}

export function drawWaveformCrosshairHud(
  ctx: CanvasRenderingContext2D,
  plot: PlotRect,
  dpr: number,
  pointerPlotX: number,
  pointerPlotY: number,
  timeSec: number,
  ampMax: number,
  hover: WaveformHoverInfo | null,
  isFloatPcm: boolean,
): void {
  ctx.save();
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
  ctx.beginPath();
  ctx.rect(plot.x, plot.y, plot.w, plot.h);
  ctx.clip();

  const cx = plot.x + pointerPlotX;
  ctx.strokeStyle = "rgba(226, 232, 240, 0.42)";
  ctx.lineWidth = 1;
  ctx.setLineDash([3, 3]);
  ctx.beginPath();
  ctx.moveTo(cx, plot.y);
  ctx.lineTo(cx, plot.y + plot.h);
  ctx.stroke();
  ctx.setLineDash([]);

  const line1 = `${formatTimeSec(timeSec, true)}${hover ? `  ·  ${hover.laneLabel}` : ""}`;
  let line2 = `±${ampMax.toFixed(ampMax <= 0.2 ? 3 : 2)} (${formatAmpDbfs(ampMax)})`;
  if (hover) {
    if (hover.isRaw) {
      line2 = `${formatLinearAmp(hover.value, ampMax)}  (${formatAmpDbfs(Math.abs(hover.value))})`;
    } else {
      const peakAbs = Math.max(Math.abs(hover.minVal), Math.abs(hover.maxVal));
      line2 = `Pk ${formatAmpDbfs(peakAbs)}  ·  RMS ${formatAmpDbfs(hover.rmsVal)}`;
    }
  }

  ctx.font = "500 11px 'Cascadia Mono', ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
  const padX = 9;
  const boxW = Math.max(ctx.measureText(line1).width, ctx.measureText(line2).width) + padX * 2;
  const boxH = 38;
  let bx = cx + 14;
  let by = plot.y + pointerPlotY - boxH - 10;
  if (bx + boxW > plot.x + plot.w - 6) bx = cx - boxW - 14;
  if (bx < plot.x + 6) bx = plot.x + 6;
  if (by < plot.y + 6) by = plot.y + pointerPlotY + 14;
  if (by + boxH > plot.y + plot.h - 6) by = plot.y + plot.h - boxH - 6;

  ctx.fillStyle = "rgba(11, 13, 18, 0.90)";
  ctx.strokeStyle = hover?.clipped
    ? isFloatPcm
      ? "rgba(249, 115, 22, 0.72)"
      : "rgba(239, 68, 68, 0.78)"
    : "rgba(148, 163, 184, 0.35)";
  ctx.lineWidth = 1;
  ctx.beginPath();
  ctx.roundRect(bx, by, boxW, boxH, 6);
  ctx.fill();
  ctx.stroke();

  ctx.textAlign = "left";
  ctx.textBaseline = "middle";
  ctx.fillStyle = "#e2e8f0";
  ctx.fillText(line1, bx + padX, by + 12.5);
  ctx.fillStyle = hover?.clipped ? (isFloatPcm ? "#fb923c" : "#f87171") : "#7dd3fc";
  ctx.fillText(line2, bx + padX, by + 26.5);

  ctx.restore();
}
