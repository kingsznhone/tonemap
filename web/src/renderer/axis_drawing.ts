import { type ColormapId, type FrequencyScale, decodeQuantizedDb, formatTimeSec } from "../bridge/protocol";
import { COLORMAPS } from "./colormaps";
import type { GpuTile } from "./tile_manager";

export interface PlotRect {
  x: number;
  y: number;
  w: number;
  h: number;
}

const PIANO_OCTAVE_CS = [
  { label: "C1", hz: 32.703 },
  { label: "C2", hz: 65.406 },
  { label: "C3", hz: 130.813 },
  { label: "C4", hz: 261.626 },
  { label: "C5", hz: 523.251 },
  { label: "C6", hz: 1046.502 },
  { label: "C7", hz: 2093.005 },
  { label: "C8", hz: 4186.009 },
] as const;

const LOG_FREQ_CANDIDATES = [
  20, 30, 40, 50, 60, 80, 100, 150, 200, 300, 400, 500, 700, 1000, 1500, 2000, 3000, 4000, 5000, 6000, 8000,
  10000, 12000, 16000, 20000, 24000, 32000, 40000, 48000, 64000, 80000, 96000, 128000, 160000, 192000,
] as const;

const MEL_FREQ_CANDIDATES = [
  0, 50, 100, 150, 200, 250, 300, 400, 500, 600, 700, 800, 1000, 1200, 1500, 2000, 2500, 3000, 3500, 4000,
  5000, 6000, 7000, 8000, 10000, 12000, 14000, 16000, 18000, 20000, 22000, 25000, 30000, 35000, 40000, 45000,
  50000, 60000, 70000, 80000, 96000, 120000, 160000, 192000,
] as const;

const NICE_TIME_STEPS = [
  0.00001, 0.00002, 0.00005, 0.0001, 0.0002, 0.0005, 0.001, 0.002, 0.005, 0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1,
  2, 5, 10, 15, 30, 60, 120, 300, 600, 900, 1200, 1800, 3600, 7200, 10800, 14400, 21600, 43200, 86400,
] as const;

function formatAxisTimeLabel(sec: number, step: number): string {
  if (step >= 0.001) {
    return formatTimeSec(sec, step < 1);
  }
  const decimals = step < 0.0001 ? 5 : 4;
  const s = Math.max(0, Number.isFinite(sec) ? sec : 0);
  const scale = Math.pow(10, decimals);
  const totalUnits = Math.round(s * scale);
  const totalWhole = Math.floor(totalUnits / scale);
  const frac = totalUnits % scale;
  const hours = Math.floor(totalWhole / 3600);
  const mins = Math.floor((totalWhole % 3600) / 60);
  const whole = totalWhole % 60;
  const fracStr = String(frac).padStart(decimals, "0");
  if (hours > 0) {
    return `${hours}:${String(mins).padStart(2, "0")}:${String(whole).padStart(2, "0")}.${fracStr}`;
  }
  return `${String(mins).padStart(2, "0")}:${String(whole).padStart(2, "0")}.${fracStr}`;
}

export function drawFrequencyAxis(
  ctx: CanvasRenderingContext2D,
  plot: PlotRect,
  fMin: number,
  fMax: number,
  freqScale: FrequencyScale,
  showGrid: boolean,
  showPianoNotes: boolean,
  freqToPlotY: (hz: number, plotH: number) => number,
): void {
  ctx.font = "500 10.5px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
  ctx.textAlign = "right";
  ctx.textBaseline = "middle";

  const ticks: { hz: number; label: string }[] = [];
  const formatHzTick = (hz: number, decimals = 1): string => {
    if (hz >= 1000) {
      const k = hz / 1000;
      return `${Number.isInteger(k) ? k.toFixed(0) : k.toFixed(decimals)}k`;
    }
    return `${Math.round(hz)}`;
  };

  const pushLinearTicks = () => {
    const span = fMax - fMin;
    const targetTicks = Math.max(4, Math.floor(plot.h / 44));
    const rawStep = span / targetTicks;
    const mag = Math.pow(10, Math.floor(Math.log10(Math.max(1, rawStep))));
    const norm = rawStep / mag;
    const nice = norm < 1.5 ? 1 : norm < 3 ? 2 : norm < 7 ? 5 : 10;
    const step = nice * mag;
    const start = Math.ceil(fMin / step) * step;
    for (let hz = start; hz <= fMax + 0.01; hz += step) {
      ticks.push({
        hz,
        label: hz >= 1000 ? `${(hz / 1000).toFixed(step < 1000 ? 1 : 0)}k` : `${Math.round(hz)}`,
      });
    }
  };

  if (freqScale === "log") {
    let lastY = Infinity;
    for (const hz of LOG_FREQ_CANDIDATES) {
      if (hz < fMin || hz > fMax) continue;
      const py = freqToPlotY(hz, plot.h);
      if (Math.abs(py - lastY) < 22) continue;
      lastY = py;
      ticks.push({ hz, label: formatHzTick(hz) });
    }
    if (ticks.length < 4) {
      ticks.length = 0;
      pushLinearTicks();
    }
  } else if (freqScale === "mel") {
    const minSpacingPx = Math.max(26, Math.min(42, plot.h / 14));
    let lastY = Infinity;
    for (const hz of MEL_FREQ_CANDIDATES) {
      if (hz < fMin || hz > fMax) continue;
      const py = freqToPlotY(hz, plot.h);
      if (Math.abs(py - lastY) < minSpacingPx) continue;
      lastY = py;
      ticks.push({ hz, label: formatHzTick(hz) });
    }
    if (ticks.length < 4) {
      ticks.length = 0;
      pushLinearTicks();
    }
  } else {
    pushLinearTicks();
  }

  for (const tk of ticks) {
    const y = plot.y + freqToPlotY(tk.hz, plot.h);
    if (y < plot.y - 2 || y > plot.y + plot.h + 2) continue;

    if (showGrid) {
      ctx.strokeStyle = "rgba(148, 163, 184, 0.13)";
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.moveTo(plot.x, y);
      ctx.lineTo(plot.x + plot.w, y);
      ctx.stroke();
    }

    ctx.strokeStyle = "rgba(148, 163, 184, 0.45)";
    ctx.beginPath();
    ctx.moveTo(plot.x - 5, y);
    ctx.lineTo(plot.x, y);
    ctx.stroke();

    ctx.fillStyle = "#94a3b8";
    ctx.fillText(tk.label, plot.x - 8, y);
  }

  if (freqScale === "log" && showPianoNotes) {
    ctx.textAlign = "left";
    ctx.font = "600 9.5px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
    for (const note of PIANO_OCTAVE_CS) {
      if (note.hz < fMin || note.hz > fMax) continue;
      const y = plot.y + freqToPlotY(note.hz, plot.h);
      ctx.fillStyle = "rgba(251, 191, 36, 0.85)";
      ctx.fillText(note.label, plot.x + 5, y - 5);
      ctx.strokeStyle = "rgba(251, 191, 36, 0.25)";
      ctx.beginPath();
      ctx.moveTo(plot.x, y);
      ctx.lineTo(plot.x + 28, y);
      ctx.stroke();
    }
  }
}

export function drawTimeAxis(
  ctx: CanvasRenderingContext2D,
  plot: PlotRect,
  tStart: number,
  tEnd: number,
  showGrid: boolean,
  timeToPlotX: (t: number, plotW: number) => number,
): void {
  const span = Math.max(1e-6, tEnd - tStart);

  ctx.font = "500 10.5px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
  ctx.textAlign = "center";
  ctx.textBaseline = "top";

  // Adapt minimum tick spacing to actual formatted label width (handles H:MM:SS and sub-ms labels cleanly)
  const roughStep = span < 0.001 ? 0.00005 : span < 0.008 ? 0.0002 : span < 8 ? 0.01 : 1;
  const sampleLabel = formatAxisTimeLabel(Math.max(tEnd, span), roughStep);
  const minLabelSpacingPx = Math.max(76, Math.ceil(ctx.measureText(sampleLabel).width) + 26);
  const targetTicks = Math.max(2, Math.floor(plot.w / minLabelSpacingPx));

  let step: number | null = null;
  for (const s of NICE_TIME_STEPS) {
    if (span / s <= targetTicks) {
      step = s;
      break;
    }
  }
  if (step === null) {
    const rawHours = Math.max(1, span / targetTicks / 3600);
    const mag = Math.pow(10, Math.floor(Math.log10(rawHours)));
    const norm = rawHours / mag;
    const niceH = norm <= 1 ? 1 : norm <= 2 ? 2 : norm <= 5 ? 5 : 10;
    step = niceH * mag * 3600;
  }

  const start = Math.ceil(tStart / step) * step;
  let lastLabelRight = -Infinity;

  for (let t = start; t <= tEnd + step * 1e-6; t += step) {
    const x = plot.x + timeToPlotX(t, plot.w);
    if (x < plot.x - 1 || x > plot.x + plot.w + 1) continue;

    if (showGrid) {
      ctx.strokeStyle = "rgba(148, 163, 184, 0.13)";
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.moveTo(x, plot.y);
      ctx.lineTo(x, plot.y + plot.h);
      ctx.stroke();
    }

    ctx.strokeStyle = "rgba(148, 163, 184, 0.45)";
    ctx.beginPath();
    ctx.moveTo(x, plot.y + plot.h);
    ctx.lineTo(x, plot.y + plot.h + 5);
    ctx.stroke();

    const label = formatAxisTimeLabel(t, step);
    const halfW = ctx.measureText(label).width * 0.5;
    if (x - halfW >= lastLabelRight + 8) {
      ctx.fillStyle = "#94a3b8";
      ctx.fillText(label, x, plot.y + plot.h + 8);
      lastLabelRight = x + halfW;
    }
  }
}

interface ColorbarStripCache {
  canvas: HTMLCanvasElement;
  ctx: CanvasRenderingContext2D;
  imgData: ImageData;
  key: string;
}

let colorbarStripCache: ColorbarStripCache | null = null;

function getCachedColorbarStrip(
  colormap: ColormapId,
  floorDb: number,
  ceilingDb: number,
  gamma: number,
  stereoPanMode: boolean,
): HTMLCanvasElement | null {
  if (typeof document === "undefined") return null;
  if (!colorbarStripCache) {
    const canvas = document.createElement("canvas");
    canvas.width = 1;
    canvas.height = 256;
    const ctx = canvas.getContext("2d");
    if (!ctx) return null;
    colorbarStripCache = {
      canvas,
      ctx,
      imgData: ctx.createImageData(1, 256),
      key: "",
    };
  }
  const key = `${colormap}:${floorDb}:${ceilingDb}:${gamma}:${stereoPanMode ? 1 : 0}`;
  if (colorbarStripCache.key !== key) {
    colorbarStripCache.key = key;
    const data = colorbarStripCache.imgData.data;
    if (stereoPanMode) {
      // Top = Right (#fa478f), Middle = Center (#fab829), Bottom = Left (#1accfa)
      for (let i = 0; i < 256; i++) {
        const u = i / 255;
        let r: number;
        let g: number;
        let b: number;
        if (u <= 0.5) {
          const t = u * 2;
          r = 250 + (250 - 250) * t;
          g = 71 + (184 - 71) * t;
          b = 143 + (41 - 143) * t;
        } else {
          const t = (u - 0.5) * 2;
          r = 250 + (26 - 250) * t;
          g = 184 + (204 - 184) * t;
          b = 41 + (250 - 41) * t;
        }
        const o = i * 4;
        data[o] = (r + 0.5) | 0;
        data[o + 1] = (g + 0.5) | 0;
        data[o + 2] = (b + 0.5) | 0;
        data[o + 3] = 255;
      }
    } else {
      const lut = COLORMAPS[colormap].lut;
      for (let i = 0; i < 256; i++) {
        const norm = 1.0 - i / 255;
        const t = gamma === 1.0 ? norm : Math.pow(norm, gamma);
        const li = Math.min(255, Math.max(0, Math.round(t * 255))) * 4;
        const o = i * 4;
        data[o] = lut[li] ?? 0;
        data[o + 1] = lut[li + 1] ?? 0;
        data[o + 2] = lut[li + 2] ?? 0;
        data[o + 3] = 255;
      }
    }
    colorbarStripCache.ctx.putImageData(colorbarStripCache.imgData, 0, 0);
  }
  return colorbarStripCache.canvas;
}

export function drawColorbar(
  ctx: CanvasRenderingContext2D,
  plot: PlotRect,
  colormap: ColormapId,
  floorDb: number,
  ceilingDb: number,
  gamma: number,
  stereoPanMode = false,
): void {
  const barX = plot.x + plot.w + 10;
  const barW = 12;
  const cachedStrip = getCachedColorbarStrip(colormap, floorDb, ceilingDb, gamma, stereoPanMode);

  if (stereoPanMode) {
    if (cachedStrip) {
      ctx.drawImage(cachedStrip, barX, plot.y, barW, plot.h);
    } else {
      const grad = ctx.createLinearGradient(0, plot.y, 0, plot.y + plot.h);
      grad.addColorStop(0.0, "#fa478f");
      grad.addColorStop(0.5, "#fab829");
      grad.addColorStop(1.0, "#1accfa");
      ctx.fillStyle = grad;
      ctx.fillRect(barX, plot.y, barW, plot.h);
    }

    ctx.strokeStyle = "rgba(148, 163, 184, 0.35)";
    ctx.lineWidth = 1;
    ctx.strokeRect(barX - 0.5, plot.y - 0.5, barW + 1, plot.h + 1);

    ctx.font = "600 10px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
    ctx.textAlign = "left";
    ctx.textBaseline = "middle";
    ctx.fillStyle = "#fb7185";
    ctx.fillText("R", barX + barW + 5, plot.y + 6);
    ctx.fillStyle = "#fbbf24";
    ctx.fillText("C", barX + barW + 5, plot.y + plot.h * 0.5);
    ctx.fillStyle = "#38bdf8";
    ctx.fillText("L", barX + barW + 5, plot.y + plot.h - 6);
    return;
  }

  if (cachedStrip) {
    ctx.drawImage(cachedStrip, barX, plot.y, barW, plot.h);
  } else {
    const lut = COLORMAPS[colormap].lut;
    const steps = Math.max(32, Math.min(256, Math.round(plot.h)));
    const stepH = plot.h / steps;
    for (let i = 0; i < steps; i++) {
      const norm = 1.0 - i / (steps - 1);
      const t = Math.pow(norm, gamma);
      const idx = Math.min(255, Math.max(0, Math.round(t * 255))) * 4;
      ctx.fillStyle = `rgb(${lut[idx]}, ${lut[idx + 1]}, ${lut[idx + 2]})`;
      ctx.fillRect(barX, plot.y + i * stepH, barW, stepH + 0.75);
    }
  }

  ctx.strokeStyle = "rgba(148, 163, 184, 0.35)";
  ctx.lineWidth = 1;
  ctx.strokeRect(barX - 0.5, plot.y - 0.5, barW + 1, plot.h + 1);

  ctx.font = "500 9.5px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
  ctx.fillStyle = "#94a3b8";
  ctx.textAlign = "left";
  ctx.textBaseline = "middle";
  const dbTicks = 6;
  for (let i = 0; i <= dbTicks; i++) {
    const frac = i / dbTicks;
    const db = ceilingDb - frac * (ceilingDb - floorDb);
    const y = plot.y + frac * plot.h;
    ctx.fillText(`${Math.round(db)}`, barX + barW + 4, y);
  }
}

/** Renders the cached minimap spectrogram bitmap via direct Uint32Array ImageData writes. */
export function renderMinimapBitmap(
  canvas: HTMLCanvasElement,
  ctx: CanvasRenderingContext2D,
  durationSec: number,
  tiles: readonly GpuTile[],
  colormap: ColormapId,
  floorDb: number,
  ceilingDb: number,
  gamma: number,
): void {
  const w = 512;
  const h = 32;
  if (canvas.width !== w || canvas.height !== h) {
    canvas.width = w;
    canvas.height = h;
  }
  const img = ctx.createImageData(w, h);
  const px = new Uint32Array(img.data.buffer);
  px.fill(0xff100a08);

  if (tiles.length > 0 && durationSec > 0) {
    const dur = Math.max(0.05, durationSec);
    const lut = COLORMAPS[colormap].lut;
    const invSpan = 1.0 / Math.max(1, ceilingDb - floorDb);

    for (let x = 0; x < w; x++) {
      const t = ((x + 0.5) / w) * dur;
      let tile: GpuTile | undefined;
      for (let ti = 0; ti < tiles.length; ti++) {
        const cand = tiles[ti]!;
        if (t >= cand.startSec && t <= cand.endSec) {
          tile = cand;
          break;
        }
      }
      if (!tile || tile.width === 0 || tile.height === 0) continue;
      const col = Math.min(tile.width - 1, Math.max(0, Math.floor((t - tile.startSec) / tile.stepSec)));
      const tw = tile.width;
      const th = tile.height;
      const qArr = tile.quantizedDb;

      for (let y = 0; y < h; y++) {
        const bin = Math.min(th - 1, Math.floor(((h - 1 - y + 0.5) / h) * th));
        const q = qArr[bin * tw + col] ?? 0;
        const db = decodeQuantizedDb(q);
        const norm = Math.min(1, Math.max(0, (db - floorDb) * invSpan));
        const mapped = gamma === 1.0 ? norm : Math.pow(norm, gamma);
        const li = Math.min(255, Math.max(0, Math.round(mapped * 255))) * 4;
        const r = lut[li] ?? 0;
        const g = lut[li + 1] ?? 0;
        const b = lut[li + 2] ?? 0;
        px[y * w + x] = (0xff << 24) | (b << 16) | (g << 8) | r;
      }
    }
  }

  ctx.putImageData(img, 0, 0);
}
