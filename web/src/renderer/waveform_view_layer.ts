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

function laneLabelFor(lanes: 1 | 2, laneIdx: number, channelMode: ChannelMode, isStereoDoc: boolean): string {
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

interface LanePalette {
  rgb: [number, number, number];
  stroke: string;
  rmsCore: string;
  dot: string;
  sinc: string;
  badgeText: string;
}

function rgba(rgb: [number, number, number], a: number): string {
  return `rgba(${rgb[0]}, ${rgb[1]}, ${rgb[2]}, ${a.toFixed(3)})`;
}

function lanePaletteFor(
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

/** 3-lobe Lanczos windowed-sinc kernel for smooth 4x inter-sample true-peak visualization at deep zoom. */
function lanczos3(x: number): number {
  const ax = Math.abs(x);
  if (ax < 1e-6) return 1.0;
  if (ax >= 3.0) return 0.0;
  const pix = Math.PI * x;
  return (Math.sin(pix) / pix) * (Math.sin(pix / 3.0) / (pix / 3.0));
}

function chooseAmpTickStep(ampMax: number): number {
  const target = ampMax / 2.2;
  const candidates = [0.0005, 0.001, 0.002, 0.005, 0.01, 0.02, 0.05, 0.1, 0.2, 0.25, 0.5, 1.0, 2.0, 4.0];
  for (const c of candidates) {
    if (c >= target) return c;
  }
  return 4.0;
}

/**
 * Pure Canvas2D high-precision time-domain waveform renderer for the main stage (`Tab` toggle).
 * - Renders L/R dual lanes or single channel lane (Mono / Left / Right / Mid / Side)
 * - Supports symmetric vertical amplitude zoom (`±0.001` .. `±8.0`) with crisp `±1.0` (`0 dBFS`) red ceiling lines
 * - Highlights over-0 dBFS float excursions (amber-orange) and flat-top hard clipping (crimson)
 * - Transitions smoothly at deep zoom to real PCM sample dots + 4x Lanczos inter-sample true-peak curve
 */
export class WaveformViewLayer {
  private cacheCanvas: HTMLCanvasElement | null = null;
  private cacheCtx: CanvasRenderingContext2D | null = null;
  private cacheKey = "";
  private cacheFrameRef: WaveformFrame | null = null;
  private cacheOverviewRef: WaveformFrame | null = null;
  private scratchCols = 0;
  private colX = new Float32Array(0);
  private colMn = new Float32Array(0);
  private colMx = new Float32Array(0);
  private colRms = new Float32Array(0);

  private ensureScratch(cols: number): void {
    if (this.scratchCols >= cols) return;
    const cap = Math.max(cols, this.scratchCols * 2, 256);
    this.scratchCols = cap;
    this.colX = new Float32Array(cap);
    this.colMn = new Float32Array(cap);
    this.colMx = new Float32Array(cap);
    this.colRms = new Float32Array(cap);
  }

  render(
    ctx: CanvasRenderingContext2D,
    plot: PlotRect,
    cssWidth: number,
    cssHeight: number,
    dpr: number,
    viewport: Viewport,
    frame: WaveformFrame | null,
    ampMax: number,
    channelMode: ChannelMode,
    isStereoDoc: boolean,
    isFloatPcm: boolean,
    showGrid: boolean,
    hasDoc: boolean,
    clippedTimesSec?: number[],
    overviewFrame: WaveformFrame | null = null,
  ): void {
    const pw = Math.max(1, Math.round(cssWidth * dpr));
    const ph = Math.max(1, Math.round(cssHeight * dpr));
    const key =
      `${pw}|${ph}|${viewport.tStart.toFixed(7)}|${viewport.tEnd.toFixed(7)}|` +
      `${ampMax.toFixed(5)}|${channelMode}|${isStereoDoc ? 1 : 0}|${isFloatPcm ? 1 : 0}|` +
      `${showGrid ? 1 : 0}|${hasDoc ? 1 : 0}|${clippedTimesSec?.length ?? 0}`;

    if (typeof document !== "undefined") {
      if (!this.cacheCanvas) {
        this.cacheCanvas = document.createElement("canvas");
        this.cacheCtx = this.cacheCanvas.getContext("2d");
      }
      if (this.cacheCanvas && this.cacheCtx) {
        if (this.cacheCanvas.width !== pw || this.cacheCanvas.height !== ph) {
          this.cacheCanvas.width = pw;
          this.cacheCanvas.height = ph;
          this.cacheKey = "";
        }
        if (
          key !== this.cacheKey ||
          frame !== this.cacheFrameRef ||
          overviewFrame !== this.cacheOverviewRef
        ) {
          this.cacheKey = key;
          this.cacheFrameRef = frame;
          this.cacheOverviewRef = overviewFrame;
          this.renderDirect(
            this.cacheCtx,
            plot,
            cssWidth,
            cssHeight,
            dpr,
            viewport,
            frame,
            ampMax,
            channelMode,
            isStereoDoc,
            isFloatPcm,
            showGrid,
            hasDoc,
            clippedTimesSec,
            overviewFrame,
          );
        }
        ctx.save();
        ctx.setTransform(1, 0, 0, 1, 0, 0);
        ctx.clearRect(0, 0, ctx.canvas.width, ctx.canvas.height);
        ctx.drawImage(this.cacheCanvas, 0, 0);
        ctx.restore();
        return;
      }
    }

    this.renderDirect(
      ctx,
      plot,
      cssWidth,
      cssHeight,
      dpr,
      viewport,
      frame,
      ampMax,
      channelMode,
      isStereoDoc,
      isFloatPcm,
      showGrid,
      hasDoc,
      clippedTimesSec,
      overviewFrame,
    );
  }

  private renderDirect(
    ctx: CanvasRenderingContext2D,
    plot: PlotRect,
    cssWidth: number,
    cssHeight: number,
    dpr: number,
    viewport: Viewport,
    frame: WaveformFrame | null,
    ampMax: number,
    channelMode: ChannelMode,
    isStereoDoc: boolean,
    isFloatPcm: boolean,
    showGrid: boolean,
    hasDoc: boolean,
    clippedTimesSec?: number[],
    overviewFrame: WaveformFrame | null = null,
  ): void {
    ctx.save();
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, cssWidth, cssHeight);

    // Plot background + frame border
    ctx.fillStyle = "#070a10";
    ctx.fillRect(plot.x, plot.y, plot.w, plot.h);
    ctx.strokeStyle = "rgba(148, 163, 184, 0.25)";
    ctx.lineWidth = 1;
    ctx.strokeRect(plot.x - 0.5, plot.y - 0.5, plot.w + 1, plot.h + 1);

    if (!hasDoc) {
      ctx.restore();
      return;
    }

    const activeFrame = frame ?? overviewFrame;
    const lanes: 1 | 2 =
      activeFrame?.lanes ??
      (isStereoDoc && (channelMode === "mono_mix" || channelMode === "stereo_pan") ? 2 : 1);
    const laneGap = lanes === 2 ? 8 : 0;
    const laneH = (plot.h - laneGap) / lanes;

    // Draw right-side compact scale indicator (vertical headroom dBFS)
    this.drawRightAmplitudeLegend(ctx, plot, ampMax, isFloatPcm, frame);

    for (let li = 0; li < lanes; li++) {
      const laneTop = plot.y + li * (laneH + laneGap);
      const laneMid = laneTop + laneH * 0.5;
      const halfH = laneH * 0.5;
      const ampToY = (a: number) => laneMid - (a / ampMax) * halfH;

      // Subtle lane panel background & separator
      if (lanes === 2) {
        ctx.fillStyle = li === 0 ? "rgba(15, 23, 42, 0.35)" : "rgba(15, 23, 42, 0.24)";
        ctx.fillRect(plot.x, laneTop, plot.w, laneH);
        if (li === 1) {
          ctx.strokeStyle = "rgba(148, 163, 184, 0.22)";
          ctx.lineWidth = 1;
          ctx.beginPath();
          ctx.moveTo(plot.x, laneTop - laneGap * 0.5);
          ctx.lineTo(plot.x + plot.w, laneTop - laneGap * 0.5);
          ctx.stroke();
        }
      }

      // Left Y-axis ticks & horizontal amplitude grid
      this.drawLaneYAxisAndGrid(ctx, plot, laneTop, laneH, ampMax, showGrid, lanes === 2);

      // Clip waveform content strictly to lane rectangle
      ctx.save();
      ctx.beginPath();
      ctx.rect(plot.x, laneTop, plot.w, laneH);
      ctx.clip();

      const palette = lanePaletteFor(lanes, li, channelMode, isStereoDoc);

      // Subtle red-tinted over-0 dBFS danger zone above +1.0 and below -1.0
      if (ampMax > 1.0) {
        const yPos1 = ampToY(1.0);
        const yNeg1 = ampToY(-1.0);
        ctx.fillStyle = isFloatPcm ? "rgba(249, 115, 22, 0.06)" : "rgba(239, 68, 68, 0.07)";
        if (yPos1 > laneTop) {
          ctx.fillRect(plot.x, laneTop, plot.w, yPos1 - laneTop);
        }
        if (yNeg1 < laneTop + laneH) {
          ctx.fillRect(plot.x, yNeg1, plot.w, laneTop + laneH - yNeg1);
        }
      }

      // Draw waveform data: exact 1-CSS-px screen-column rasterization (zero overdraw / alpha stacking)
      // with permanent full-song overviewFrame filling any edges exposed during fast zoom-out!
      if (activeFrame) {
        const sr = Math.max(1, activeFrame.sampleRate);
        const samplesPerPx = ((viewport.tEnd - viewport.tStart) * sr) / Math.max(1, plot.w);
        if (frame && frame.mode === "raw" && li < frame.samples.length && samplesPerPx <= 1.5) {
          this.drawRawPolylineLane(
            ctx,
            plot,
            laneTop,
            laneH,
            viewport,
            frame,
            li,
            ampMax,
            palette,
            isFloatPcm,
          );
        } else {
          this.drawPixelColumnsLane(
            ctx,
            plot,
            laneTop,
            laneH,
            dpr,
            viewport,
            frame,
            overviewFrame,
            li,
            ampMax,
            palette,
            isFloatPcm,
          );
        }
      }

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

      // Subtle clip tick indicators along top of lane for known clipped timestamps in viewport
      if (clippedTimesSec && clippedTimesSec.length > 0 && li === 0) {
        ctx.fillStyle = "rgba(239, 68, 68, 0.85)";
        for (let i = 0; i < clippedTimesSec.length; i++) {
          const ct = clippedTimesSec[i]!;
          if (ct < viewport.tStart || ct > viewport.tEnd) continue;
          const cx = plot.x + viewport.timeToPlotX(ct, plot.w);
          ctx.fillRect(cx - 1, laneTop, 2, 5);
        }
      }

      // Lane channel tag badge (top-left inside lane)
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

  private drawLaneYAxisAndGrid(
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

    // 0.0 center line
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
    // Always ensure ±1.0 (0 dBFS) tick appears when inside viewport
    if (ampMax >= 1.0 && !ticks.some((t) => Math.abs(t - 1.0) < step * 0.35)) {
      ticks.push(1.0, -1.0);
    }

    ctx.font = "10.5px 'Cascadia Mono', ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
    ctx.textAlign = "right";
    ctx.textBaseline = "middle";
    const minLabelGap = compact ? 15 : 18;
    const drawnYs: number[] = [];

    // Prioritize ±1.0 and 0.0 labels first so they are never crowded out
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

      // Tick mark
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

  private drawRightAmplitudeLegend(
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

  /**
   * Collects world-locked power-of-2 buckets covering `[viewport.tStart, viewport.tEnd]` (with
   * 1 guard pair on each side) into reusable scratch arrays `[colX, colMn, colMx, colRms]`.
   *
   * Uses continuous trilinear mipmap morphing across `[0.5, 1.0]` device-pixel bucket widths:
   * each pair of world-aligned child buckets `(A, B)` smoothly blends toward their merged parent
   * bucket `P` as `effBucketPxW -> 0.5` (`blend -> 1.0`), making every 2x LOD/stride handoff
   * geometrically identical (zero discrete popping during smooth zoom from overview to deep zoom)
   * while remaining 100% rigid and translation-invariant during playhead-follow scrolling.
   */
  private collectWorldBuckets(
    frame: WaveformFrame | null,
    laneIdx: number,
    viewport: Viewport,
    plotPxX: number,
    colsPx: number,
  ): { count: number; effBucketPxW: number } {
    if (!frame || frame.count === 0) return { count: 0, effBucketPxW: 1 };
    const tStart = viewport.tStart;
    const tEnd = viewport.tEnd;
    const tSpan = tEnd - tStart;
    if (tSpan <= 1e-9) return { count: 0, effBucketPxW: 1 };

    const sr = Math.max(1, frame.sampleRate);
    const invSpanCols = colsPx / tSpan;

    if (frame.mode === "raw") {
      const samples = frame.samples[laneIdx];
      const count = frame.count;
      if (!samples || count === 0) return { count: 0, effBucketPxW: 1 };
      const samplePxW = colsPx / (tSpan * sr);
      let stride = 1;
      while (samplePxW * stride < 0.5 && stride < count) {
        stride <<= 1;
      }
      const effBucketPxW = samplePxW * stride;
      const blend = effBucketPxW < 1.0 ? Math.max(0, Math.min(1, (1.0 - effBucketPxW) / 0.5)) : 0;
      const parentStride = stride << 1;

      const frameStartSample = Math.round(frame.startSec * sr);
      const visWorldS0 = Math.floor(tStart * sr);
      const visWorldS1 = Math.ceil(tEnd * sr);
      const w0 = Math.floor(visWorldS0 / parentStride) * parentStride - parentStride;
      const w1 = Math.ceil(visWorldS1 / parentStride) * parentStride + parentStride;
      const firstW = Math.max(w0, Math.floor(frameStartSample / parentStride) * parentStride);
      const lastW = Math.min(w1, Math.ceil((frameStartSample + count) / parentStride) * parentStride);
      if (lastW <= firstW) return { count: 0, effBucketPxW };

      const maxOut = Math.ceil((lastW - firstW) / stride) + 4;
      this.ensureScratch(maxOut);
      const colX = this.colX;
      const colMn = this.colMn;
      const colMx = this.colMx;
      const colRms = this.colRms;
      const invSr = 1 / sr;

      let n = 0;
      for (let wp = firstW; wp < lastW; wp += parentStride) {
        const a0 = Math.max(0, wp - frameStartSample);
        const a1 = Math.min(count, wp + stride - frameStartSample);
        const hasA = a1 > a0;
        let mnA = 0;
        let mxA = 0;
        let rmsA = 0;
        if (hasA) {
          mnA = 1e9;
          mxA = -1e9;
          let sq = 0;
          for (let i = a0; i < a1; i++) {
            const v = samples[i]!;
            if (v < mnA) mnA = v;
            if (v > mxA) mxA = v;
            sq += v * v;
          }
          rmsA = Math.sqrt(sq / (a1 - a0));
        }

        const b0 = Math.max(0, wp + stride - frameStartSample);
        const b1 = Math.min(count, wp + parentStride - frameStartSample);
        const hasB = b1 > b0;
        let mnB = 0;
        let mxB = 0;
        let rmsB = 0;
        if (hasB) {
          mnB = 1e9;
          mxB = -1e9;
          let sq = 0;
          for (let i = b0; i < b1; i++) {
            const v = samples[i]!;
            if (v < mnB) mnB = v;
            if (v > mxB) mxB = v;
            sq += v * v;
          }
          rmsB = Math.sqrt(sq / (b1 - b0));
        }

        if (hasA && hasB && blend > 0.001) {
          const pMn = Math.min(mnA, mnB);
          const pMx = Math.max(mxA, mxB);
          const pRms = Math.sqrt(0.5 * (rmsA * rmsA + rmsB * rmsB));
          mnA += (pMn - mnA) * blend;
          mxA += (pMx - mxA) * blend;
          rmsA += (pRms - rmsA) * blend;
          mnB += (pMn - mnB) * blend;
          mxB += (pMx - mxB) * blend;
          rmsB += (pRms - rmsB) * blend;
        }

        if (hasA) {
          colX[n] = plotPxX + ((wp + 0.5 * stride) * invSr - tStart) * invSpanCols;
          colMn[n] = mnA;
          colMx[n] = mxA;
          colRms[n] = rmsA;
          n++;
        }
        if (hasB) {
          colX[n] = plotPxX + ((wp + 1.5 * stride) * invSr - tStart) * invSpanCols;
          colMn[n] = mnB;
          colMx[n] = mxB;
          colRms[n] = rmsB;
          n++;
        }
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
    while (rawBucketPxW * stride < 0.5 && stride < count) {
      stride <<= 1;
    }
    const effBucketPxW = rawBucketPxW * stride;
    const blend = effBucketPxW < 1.0 ? Math.max(0, Math.min(1, (1.0 - effBucketPxW) / 0.5)) : 0;
    const parentStride = stride << 1;

    // Align parent pairs strictly to world bucket indices so zoom morphing and scrolling
    // stay 100% deterministic across frame boundaries.
    const binSamples = Math.max(1, Math.round(bucketDur * sr));
    const worldB0 = Math.round((frame.startSec * sr) / binSamples);
    const parentOffset = (parentStride - (worldB0 % parentStride)) % parentStride;

    const visF0 = (tStart - frame.startSec) / bucketDur;
    const visF1 = (tEnd - frame.startSec) / bucketDur;
    const p0 = Math.floor((visF0 - parentOffset) / parentStride) - 1;
    const p1 = Math.ceil((visF1 - parentOffset) / parentStride) + 1;
    const maxOut = Math.max(0, (p1 - p0 + 2) * 2);
    if (maxOut === 0) return { count: 0, effBucketPxW };

    this.ensureScratch(maxOut);
    const colX = this.colX;
    const colMn = this.colMn;
    const colMx = this.colMx;
    const colRms = this.colRms;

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
      const hasA = ac1 > ac0;
      let mnA = 0;
      let mxA = 0;
      let rmsA = 0;
      if (hasA) {
        mnA = 1e9;
        mxA = -1e9;
        let sq = 0;
        for (let b = ac0; b < ac1; b++) {
          const bMn = env[b * 3]!;
          const bMx = env[b * 3 + 1]!;
          const bRms = env[b * 3 + 2]!;
          if (bMn < mnA) mnA = bMn;
          if (bMx > mxA) mxA = bMx;
          sq += bRms * bRms;
        }
        rmsA = Math.sqrt(sq / (ac1 - ac0));
      }

      const bc0 = Math.max(0, bStart);
      const bc1 = Math.min(count, bEnd);
      const hasB = bc1 > bc0;
      let mnB = 0;
      let mxB = 0;
      let rmsB = 0;
      if (hasB) {
        mnB = 1e9;
        mxB = -1e9;
        let sq = 0;
        for (let b = bc0; b < bc1; b++) {
          const bMn = env[b * 3]!;
          const bMx = env[b * 3 + 1]!;
          const bRms = env[b * 3 + 2]!;
          if (bMn < mnB) mnB = bMn;
          if (bMx > mxB) mxB = bMx;
          sq += bRms * bRms;
        }
        rmsB = Math.sqrt(sq / (bc1 - bc0));
      }

      if (hasA && hasB && blend > 0.001) {
        const pMn = Math.min(mnA, mnB);
        const pMx = Math.max(mxA, mxB);
        const pRms = Math.sqrt(0.5 * (rmsA * rmsA + rmsB * rmsB));
        mnA += (pMn - mnA) * blend;
        mxA += (pMx - mxA) * blend;
        rmsA += (pRms - rmsA) * blend;
        mnB += (pMn - mnB) * blend;
        mxB += (pMx - mxB) * blend;
        rmsB += (pRms - rmsB) * blend;
      }

      if (hasA) {
        colX[n] = plotPxX + (frame.startSec + 0.5 * (aStart + aEnd) * bucketDur - tStart) * invSpanCols;
        colMn[n] = mnA;
        colMx[n] = mxA;
        colRms[n] = rmsA;
        n++;
      }
      if (hasB) {
        colX[n] = plotPxX + (frame.startSec + 0.5 * (bStart + bEnd) * bucketDur - tStart) * invSpanCols;
        colMn[n] = mnB;
        colMx[n] = mxB;
        colRms[n] = rmsB;
        n++;
      }
    }
    return { count: n, effBucketPxW };
  }

  private drawWorldLockedPolygon(
    ctx: CanvasRenderingContext2D,
    frame: WaveformFrame | null,
    laneIdx: number,
    viewport: Viewport,
    plotPxX: number,
    colsPx: number,
    ampToYPx: (a: number) => number,
    minPeakH: number,
    clipW: number,
    minClipH: number,
    rmsWeight: number,
    peakFill: string,
    palette: LanePalette,
    isFloatPcm: boolean,
  ): void {
    const { count: n, effBucketPxW } = this.collectWorldBuckets(frame, laneIdx, viewport, plotPxX, colsPx);
    if (n === 0) return;

    const colX = this.colX;
    const colMn = this.colMn;
    const colMx = this.colMx;
    const colRms = this.colRms;
    // Exact 0.5*w half-cap across [0.5, 1.0] makes child pair (A, B) at w=0.5 & blend=1.0
    // geometrically identical to parent P at w=1.0 & blend=0.0 (zero brightness or shape pop!),
    // while capping at 0.5 device px prevents wide flat Lego steps if stretched past w > 1.0.
    const halfCap = Math.min(0.5, 0.5 * effBucketPxW);

    // Pass 1: Continuous world-locked Peak polygon — single fill() pass = zero seams, zero overdraw,
    // and subpixel translation-invariant motion during playhead follow.
    ctx.fillStyle = peakFill;
    ctx.beginPath();
    for (let k = 0; k < n; k++) {
      const xc = colX[k]!;
      let yTop = ampToYPx(colMx[k]!);
      let yBot = ampToYPx(colMn[k]!);
      if (yBot - yTop < minPeakH) {
        const mid = 0.5 * (yTop + yBot);
        yTop = mid - minPeakH * 0.5;
      }
      if (k === 0) {
        ctx.moveTo(xc - halfCap, yTop);
      } else {
        ctx.lineTo(xc - halfCap, yTop);
      }
      ctx.lineTo(xc + halfCap, yTop);
    }
    for (let k = n - 1; k >= 0; k--) {
      const xc = colX[k]!;
      let yTop = ampToYPx(colMx[k]!);
      let yBot = ampToYPx(colMn[k]!);
      if (yBot - yTop < minPeakH) {
        const mid = 0.5 * (yTop + yBot);
        yBot = mid + minPeakH * 0.5;
      }
      ctx.lineTo(xc + halfCap, yBot);
      ctx.lineTo(xc - halfCap, yBot);
    }
    ctx.closePath();
    ctx.fill();

    // Pass 2: Smoothly dissolving RMS core strictly clamped inside [mn, mx]
    if (rmsWeight > 0.01) {
      ctx.save();
      ctx.globalAlpha = rmsWeight;
      ctx.fillStyle = palette.rmsCore;
      ctx.beginPath();
      for (let k = 0; k < n; k++) {
        const xc = colX[k]!;
        const mn = colMn[k]!;
        const mx = colMx[k]!;
        const r = colRms[k]!;
        const top = Math.min(mx, r);
        const bot = Math.max(mn, -r);
        const yTop = top > bot ? ampToYPx(top) : ampToYPx(0.5 * (mn + mx));
        if (k === 0) {
          ctx.moveTo(xc - halfCap, yTop);
        } else {
          ctx.lineTo(xc - halfCap, yTop);
        }
        ctx.lineTo(xc + halfCap, yTop);
      }
      for (let k = n - 1; k >= 0; k--) {
        const xc = colX[k]!;
        const mn = colMn[k]!;
        const mx = colMx[k]!;
        const r = colRms[k]!;
        const top = Math.min(mx, r);
        const bot = Math.max(mn, -r);
        const yBot = top > bot ? ampToYPx(bot) : ampToYPx(0.5 * (mn + mx));
        ctx.lineTo(xc + halfCap, yBot);
        ctx.lineTo(xc - halfCap, yBot);
      }
      ctx.closePath();
      ctx.fill();
      ctx.restore();
    }

    // Pass 3: Over-0 dBFS excursions (> +1.0 / < -1.0) & flat-top hard clips (>= 0.9999)
    const yPos1 = ampToYPx(1.0);
    const yNeg1 = ampToYPx(-1.0);
    const clipThresh = isFloatPcm ? 1.0001 : 0.9999;
    const clipBarW = Math.max(clipW, effBucketPxW);
    ctx.fillStyle = isFloatPcm ? "rgba(249, 115, 22, 0.96)" : "rgba(239, 68, 68, 0.96)";
    for (let k = 0; k < n; k++) {
      const mn = colMn[k]!;
      const mx = colMx[k]!;
      if (mx < clipThresh && mn > -clipThresh) continue;
      const x0 = colX[k]! - clipBarW * 0.5;
      if (mx >= clipThresh) {
        const yTop = ampToYPx(mx);
        ctx.fillRect(x0, yTop, clipBarW, Math.max(minClipH, yPos1 - yTop));
      }
      if (mn <= -clipThresh) {
        const yBot = ampToYPx(mn);
        ctx.fillRect(x0, yNeg1, clipBarW, Math.max(minClipH, yBot - yNeg1));
      }
    }
  }

  private drawPixelColumnsLane(
    ctx: CanvasRenderingContext2D,
    plot: PlotRect,
    laneTop: number,
    laneH: number,
    dpr: number,
    viewport: Viewport,
    frame: WaveformFrame | null,
    overviewFrame: WaveformFrame | null,
    laneIdx: number,
    ampMax: number,
    palette: LanePalette,
    isFloatPcm: boolean,
  ): void {
    const plotPxX = Math.round(plot.x * dpr);
    const colsPx = Math.max(1, Math.round((plot.x + plot.w) * dpr) - plotPxX);
    const activeFrame = frame ?? overviewFrame;
    if (!activeFrame) return;

    const sr = Math.max(1, activeFrame.sampleRate);
    const tSpan = Math.max(1e-9, viewport.tEnd - viewport.tStart);
    const samplesPerCssPx = (tSpan * sr) / Math.max(1, plot.w);
    const rmsWeight = Math.min(1, Math.max(0, (samplesPerCssPx - 6) / 26));
    const peakFill = rgba(palette.rgb, 0.9 - 0.46 * rmsWeight);

    const laneTopPx = laneTop * dpr;
    const laneHPx = laneH * dpr;
    const laneMidPx = laneTopPx + laneHPx * 0.5;
    const halfHPx = laneHPx * 0.5;
    const ampToYPx = (a: number) => laneMidPx - (a / ampMax) * halfHPx;
    const minPeakH = Math.max(1, 1.2 * dpr);
    const clipW = Math.max(1, Math.round(1.5 * dpr));
    const minClipH = Math.max(2, Math.round(2 * dpr));

    ctx.save();
    ctx.setTransform(1, 0, 0, 1, 0, 0);

    const hasBackdrop = overviewFrame !== null && overviewFrame !== frame;
    if (
      !frame ||
      !hasBackdrop ||
      (frame.startSec <= viewport.tStart + 1e-6 && frame.endSec >= viewport.tEnd - 1e-6)
    ) {
      // Fast path (99.9% of frames, including all steady playhead-follow scrolling)
      this.drawWorldLockedPolygon(
        ctx,
        frame ?? overviewFrame,
        laneIdx,
        viewport,
        plotPxX,
        colsPx,
        ampToYPx,
        minPeakH,
        clipW,
        minClipH,
        rmsWeight,
        peakFill,
        palette,
        isFloatPcm,
      );
    } else {
      // Rapid zoom-out / fast pan: split at exact integer device pixels between high-detail
      // `frame` and full-song `overviewFrame` so margins fill seamlessly with zero overlap.
      const splitL = Math.max(
        plotPxX,
        Math.min(
          plotPxX + colsPx,
          Math.round(plotPxX + ((frame.startSec - viewport.tStart) / tSpan) * colsPx),
        ),
      );
      const splitR = Math.max(
        splitL,
        Math.min(plotPxX + colsPx, Math.round(plotPxX + ((frame.endSec - viewport.tStart) / tSpan) * colsPx)),
      );
      const drawClipped = (target: WaveformFrame | null, x0: number, x1: number) => {
        if (!target || x1 <= x0) return;
        ctx.save();
        ctx.beginPath();
        ctx.rect(x0, laneTopPx, x1 - x0, laneHPx);
        ctx.clip();
        this.drawWorldLockedPolygon(
          ctx,
          target,
          laneIdx,
          viewport,
          plotPxX,
          colsPx,
          ampToYPx,
          minPeakH,
          clipW,
          minClipH,
          rmsWeight,
          peakFill,
          palette,
          isFloatPcm,
        );
        ctx.restore();
      };
      drawClipped(overviewFrame, plotPxX, splitL);
      drawClipped(frame, splitL, splitR);
      drawClipped(overviewFrame, splitR, plotPxX + colsPx);
    }

    ctx.restore();
  }

  private drawRawPolylineLane(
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

    // 1) Optional 4x Lanczos-3 reconstructed analog curve when zoomed deep enough (<= 600 visible samples)
    //    Lets users directly see 24-bit inter-sample true peaks arching past the 0 dBFS red line!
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

    // 2) Pure crisp sample polyline (Audition-style: no translucent curtain to 0.0,
    //    matching the single-layer vertical [min, max] envelope seamlessly at all zoom levels)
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

    // 3) Over-0 / clipped segment highlight + sample dots when zoomed in
    const clipThresh = isFloatPcm ? 1.0001 : 0.9999;
    const clipColor = isFloatPcm ? "#fb923c" : "#ef4444";
    const showDots = pxPerSample >= 5.0;
    const dotR = pxPerSample >= 14 ? 3.0 : 2.1;

    for (let i = firstVis; i <= lastVis; i++) {
      const v = samples[i]!;
      const isOver = Math.abs(v) >= clipThresh;
      if (!showDots && !isOver) continue;
      const x = plot.x + viewport.timeToPlotX(frame.startSec + i * dtSample, plot.w);
      const y = ampToY(v);
      ctx.fillStyle = isOver ? clipColor : palette.dot;
      ctx.beginPath();
      ctx.arc(x, y, isOver ? Math.max(dotR, 2.8) : dotR, 0, Math.PI * 2);
      ctx.fill();
    }
  }

  /** Computes cursor telemetry in waveform mode for floating HUD & bottom StatusBar. */
  sampleHoverInfo(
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

  /** Draws the waveform crosshair vertical line + floating amplitude readout HUD pill. */
  drawCrosshairHud(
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
}
