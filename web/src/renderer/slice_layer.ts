import type { AudioMetrics } from "../bridge/protocol";
import type { PlotRect } from "./axis_drawing";
import type { TileAxisMeta, TileManager } from "./tile_manager";
import type { Viewport } from "./viewport";

export const SLICE_TILT_OPTIONS = [0, 1.5, 3, 4.5, 6, 7.5] as const;
export type SliceTilt = (typeof SLICE_TILT_OPTIONS)[number];

export interface SliceCurveVisibility {
  peak: boolean;
  avg: boolean;
  side: boolean;
  left: boolean;
  right: boolean;
}

interface FrozenSlice {
  data: Float32Array;
  axisMeta?: TileAxisMeta;
  nyquistHz: number;
}

/**
 * Renders the live 2D vertical spectrum cross-section pane with:
 * - Offscreen static backdrop cache (dB gridlines + Peak/Avg/Side envelopes + Frozen snapshot)
 * - Optional Tilt slope calibration (0 / +1.5 / +3 / +4.5 / +6 / +7.5 dB/oct anchored at 1 kHz, Pro-Q/SPAN style)
 * - Frame-rate-independent RTA ballistic smoothing (14ms attack / 85ms release) during playback
 * - Zero-GC pre-allocated Float32Array working buffers
 */
export class SliceLayer {
  private readonly canvas: HTMLCanvasElement;
  private readonly ctx: CanvasRenderingContext2D;
  private readonly bgCanvas: HTMLCanvasElement;
  private readonly bgCtx: CanvasRenderingContext2D;

  private readonly rawBuf = new Float32Array(65536);
  private readonly smoothBuf = new Float32Array(65536);
  private smoothBins = 0;
  private lastLiveBins = 0;
  private lastLiveAxisMeta: TileAxisMeta | undefined = undefined;
  private lastNyquistHz = 24000;
  private frozen: FrozenSlice | null = null;
  private tiltDbPerOct: SliceTilt = 0;
  private bgDirty = true;

  constructor(canvas: HTMLCanvasElement) {
    this.canvas = canvas;
    const ctx = canvas.getContext("2d");
    if (!ctx) throw new Error("2D slice canvas unavailable");
    this.ctx = ctx;

    this.bgCanvas = document.createElement("canvas");
    const bctx = this.bgCanvas.getContext("2d");
    if (!bctx) throw new Error("2D slice offscreen cache unavailable");
    this.bgCtx = bctx;
  }

  resize(pw: number, ph: number): void {
    if (this.canvas.width !== pw || this.canvas.height !== ph) {
      this.canvas.width = pw;
      this.canvas.height = ph;
      this.bgCanvas.width = pw;
      this.bgCanvas.height = ph;
      this.bgDirty = true;
    }
  }

  invalidateBg(): void {
    this.bgDirty = true;
  }

  resetSmoothing(): void {
    this.smoothBins = 0;
    this.lastLiveBins = 0;
  }

  setTilt(tilt: SliceTilt): void {
    if (this.tiltDbPerOct !== tilt) {
      this.tiltDbPerOct = tilt;
      this.bgDirty = true;
    }
  }

  get hasFrozen(): boolean {
    return this.frozen !== null;
  }

  toggleFreeze(metrics: AudioMetrics | null, nyquistHz: number): boolean {
    if (this.frozen !== null) {
      this.frozen = null;
      this.bgDirty = true;
      return false;
    }
    if (this.lastLiveBins > 1) {
      const src = this.smoothBins === this.lastLiveBins ? this.smoothBuf : this.rawBuf;
      const copy = new Float32Array(this.lastLiveBins);
      copy.set(src.subarray(0, this.lastLiveBins));
      this.frozen = {
        data: copy,
        axisMeta: this.lastLiveAxisMeta ? { ...this.lastLiveAxisMeta } : undefined,
        nyquistHz: this.lastNyquistHz,
      };
      this.bgDirty = true;
      return true;
    }
    if (metrics?.avgSpectrumDb && metrics.avgSpectrumDb.length > 1) {
      this.frozen = {
        data: Float32Array.from(metrics.avgSpectrumDb),
        nyquistHz,
      };
      this.bgDirty = true;
      return true;
    }
    return false;
  }

  clearFrozen(): void {
    if (this.frozen !== null) {
      this.frozen = null;
      this.bgDirty = true;
    }
  }

  render(
    plot: PlotRect,
    dpr: number,
    viewport: Viewport,
    tileManager: TileManager,
    metrics: AudioMetrics | null,
    floorDb: number,
    ceilingDb: number,
    curves: SliceCurveVisibility,
    hasDoc: boolean,
    isPlaying: boolean,
    hovering: boolean,
    sampleTimeSec: number,
    pointerPlotY: number,
    dtSec: number,
  ): void {
    if (this.bgDirty) {
      this.bgDirty = false;
      this.rebuildBg(plot, dpr, viewport, metrics, floorDb, ceilingDb, curves, hasDoc);
    }

    const ctx = this.ctx;
    const cw = this.canvas.width / dpr;

    ctx.save();
    ctx.setTransform(1, 0, 0, 1, 0, 0);
    ctx.drawImage(this.bgCanvas, 0, 0);

    if (!hasDoc) {
      ctx.restore();
      return;
    }

    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    const padX = 8;
    const innerW = Math.max(10, cw - padX * 2);
    const spanDb = Math.max(1, ceilingDb - floorDb);
    const dbToX = (db: number): number => padX + Math.min(1, Math.max(0, (db - floorDb) / spanDb)) * innerW;

    ctx.save();
    ctx.beginPath();
    ctx.rect(padX, plot.y, innerW, plot.h);
    ctx.clip();

    const sampledMeta: TileAxisMeta = {
      freqAxis: "linear",
      freqMinHz: 0,
      freqMaxHz: viewport.nyquistHz,
    };
    const bins = tileManager.sampleColumnSlice(sampleTimeSec, this.rawBuf, sampledMeta);
    if (bins > 1) {
      let curveData = this.rawBuf;
      if (isPlaying && !hovering) {
        const alphaAttack = 1.0 - Math.exp(-dtSec / 0.014);
        const alphaRelease = 1.0 - Math.exp(-dtSec / 0.085);
        if (this.smoothBins !== bins) {
          this.smoothBuf.set(this.rawBuf.subarray(0, bins));
          this.smoothBins = bins;
        } else {
          for (let i = 0; i < bins; i++) {
            const target = this.rawBuf[i]!;
            const prev = this.smoothBuf[i]!;
            const alpha = target >= prev ? alphaAttack : alphaRelease;
            this.smoothBuf[i] = prev + (target - prev) * alpha;
          }
        }
        curveData = this.smoothBuf;
      } else {
        this.smoothBins = 0;
      }

      const axisMeta: TileAxisMeta =
        sampledMeta.freqMaxHz > 0
          ? sampledMeta
          : tileManager.getTileAxisMeta(viewport.nyquistHz);
      this.lastLiveBins = bins;
      this.lastLiveAxisMeta = axisMeta;
      this.lastNyquistHz = viewport.nyquistHz;
      this.traceCurve(
        ctx,
        curveData,
        viewport,
        plot,
        floorDb,
        dbToX,
        "#f8fafc",
        1.4,
        true,
        bins,
        axisMeta,
        viewport.nyquistHz,
      );
    }

    if (hovering) {
      const cy = plot.y + pointerPlotY;
      ctx.strokeStyle = "rgba(251, 191, 36, 0.6)";
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.moveTo(padX, cy);
      ctx.lineTo(padX + innerW, cy);
      ctx.stroke();
    }

    ctx.restore();
    ctx.restore();
  }

  private rebuildBg(
    plot: PlotRect,
    dpr: number,
    viewport: Viewport,
    metrics: AudioMetrics | null,
    floorDb: number,
    ceilingDb: number,
    curves: SliceCurveVisibility,
    hasDoc: boolean,
  ): void {
    const ctx = this.bgCtx;
    const cw = this.canvas.width / dpr;
    const ch = this.canvas.height / dpr;

    ctx.save();
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.fillStyle = "#0b0e15";
    ctx.fillRect(0, 0, cw, ch);

    if (!hasDoc) {
      ctx.restore();
      return;
    }

    const padX = 8;
    const innerW = Math.max(10, cw - padX * 2);
    const spanDb = Math.max(1, ceilingDb - floorDb);
    const dbToX = (db: number): number => padX + Math.min(1, Math.max(0, (db - floorDb) / spanDb)) * innerW;

    ctx.strokeStyle = "rgba(148, 163, 184, 0.14)";
    ctx.lineWidth = 1;
    for (let i = 0; i <= 4; i++) {
      const x = padX + (i / 4) * innerW;
      ctx.beginPath();
      ctx.moveTo(x, plot.y);
      ctx.lineTo(x, plot.y + plot.h);
      ctx.stroke();
    }

    // Subtle 1 kHz tilt pivot line when slope calibration is active
    if (this.tiltDbPerOct > 0 && viewport.fMin < 1000 && viewport.fMax > 1000) {
      const py1k = plot.y + viewport.freqToPlotY(1000, plot.h);
      ctx.strokeStyle = "rgba(167, 139, 250, 0.25)";
      ctx.setLineDash([2, 3]);
      ctx.beginPath();
      ctx.moveTo(padX, py1k);
      ctx.lineTo(padX + innerW, py1k);
      ctx.stroke();
      ctx.setLineDash([]);
    }

    ctx.save();
    ctx.beginPath();
    ctx.rect(padX, plot.y, innerW, plot.h);
    ctx.clip();

    if (curves.peak && metrics?.peakSpectrumDb && metrics.peakSpectrumDb.length > 1) {
      this.traceCurve(
        ctx,
        metrics.peakSpectrumDb,
        viewport,
        plot,
        floorDb,
        dbToX,
        "rgba(245, 158, 11, 0.5)",
        1.1,
        false,
      );
    }
    if (curves.avg && metrics?.avgSpectrumDb && metrics.avgSpectrumDb.length > 1) {
      this.traceCurve(
        ctx,
        metrics.avgSpectrumDb,
        viewport,
        plot,
        floorDb,
        dbToX,
        "rgba(56, 189, 248, 0.48)",
        1.05,
        false,
      );
    }
    if (curves.side && metrics?.sideSpectrumDb && metrics.sideSpectrumDb.length > 1) {
      ctx.setLineDash([3, 3]);
      this.traceCurve(
        ctx,
        metrics.sideSpectrumDb,
        viewport,
        plot,
        floorDb,
        dbToX,
        "rgba(244, 114, 182, 0.62)",
        1.05,
        false,
      );
      ctx.setLineDash([]);
    }
    if (curves.left && metrics?.leftSpectrumDb && metrics.leftSpectrumDb.length > 1) {
      ctx.setLineDash([4, 2]);
      this.traceCurve(
        ctx,
        metrics.leftSpectrumDb,
        viewport,
        plot,
        floorDb,
        dbToX,
        "rgba(52, 211, 153, 0.72)",
        1.1,
        false,
      );
      ctx.setLineDash([]);
    }
    if (curves.right && metrics?.rightSpectrumDb && metrics.rightSpectrumDb.length > 1) {
      ctx.setLineDash([4, 2]);
      this.traceCurve(
        ctx,
        metrics.rightSpectrumDb,
        viewport,
        plot,
        floorDb,
        dbToX,
        "rgba(248, 113, 113, 0.72)",
        1.1,
        false,
      );
      ctx.setLineDash([]);
    }
    if (this.frozen && this.frozen.data.length > 1) {
      ctx.setLineDash([5, 3]);
      this.traceCurve(
        ctx,
        this.frozen.data,
        viewport,
        plot,
        floorDb,
        dbToX,
        "rgba(192, 132, 252, 0.92)",
        1.35,
        false,
        this.frozen.data.length,
        this.frozen.axisMeta,
        this.frozen.nyquistHz,
      );
      ctx.setLineDash([]);
    }
    ctx.restore();

    ctx.font = "500 9.5px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
    ctx.fillStyle = "#94a3b8";
    ctx.textBaseline = "top";
    ctx.textAlign = "left";
    ctx.fillText(`${Math.round(floorDb)} dB`, padX, plot.y + plot.h + 8);
    if (this.tiltDbPerOct > 0) {
      ctx.fillStyle = "#c4b5fd";
      ctx.textAlign = "center";
      ctx.fillText(`+${this.tiltDbPerOct}/oct`, padX + innerW * 0.5, plot.y + plot.h + 8);
      ctx.fillStyle = "#94a3b8";
    }
    ctx.textAlign = "right";
    ctx.fillText(`${Math.round(ceilingDb)} dB`, padX + innerW, plot.y + plot.h + 8);

    ctx.restore();
  }

  private traceCurve(
    ctx: CanvasRenderingContext2D,
    data: ArrayLike<number>,
    viewport: Viewport,
    plot: PlotRect,
    floorDb: number,
    dbToX: (db: number) => number,
    strokeColor: string,
    lineWidth: number,
    fillUnder: boolean,
    explicitLen?: number,
    axisMeta?: TileAxisMeta,
    sourceNyquistHz?: number,
  ): void {
    const len = explicitLen ?? data.length;
    if (len < 2) return;

    const samples = Math.min(Math.round(plot.h), 260);
    const nyq = Math.max(1, sourceNyquistHz ?? viewport.nyquistHz);
    const isLogTile = axisMeta?.freqAxis === "log" && axisMeta.freqMaxHz > axisMeta.freqMinHz;
    const isMelTile = axisMeta?.freqAxis === "mel";
    const tLo = isLogTile ? Math.max(1, axisMeta.freqMinHz) : 0;
    const tHi = isLogTile || isMelTile ? Math.max(1, axisMeta.freqMaxHz || nyq) : nyq;
    const logSpan = isLogTile ? Math.log(tHi / tLo) : 1;
    const melMax = isMelTile ? Math.max(1e-6, 2595.0 * Math.log10(1.0 + tHi / 700.0)) : 1;
    const tilt = this.tiltDbPerOct;

    ctx.beginPath();
    for (let i = 0; i <= samples; i++) {
      const py = (i / samples) * plot.h;
      const hz = viewport.screenYToFreq(py, plot.h);
      let db = -160;
      if (isLogTile) {
        if (hz >= tLo * 0.98 && hz <= tHi * 1.02) {
          const norm = Math.min(1, Math.max(0, Math.log(Math.max(hz, tLo) / tLo) / logSpan));
          const binF = norm * (len - 1);
          const b0 = Math.floor(binF);
          const b1 = Math.min(len - 1, b0 + 1);
          const frac = binF - b0;
          db = (data[b0] ?? -160) * (1 - frac) + (data[b1] ?? -160) * frac;
        }
      } else if (isMelTile) {
        if (hz >= 0 && hz <= tHi * 1.02) {
          const norm = Math.min(1, Math.max(0, (2595.0 * Math.log10(1.0 + Math.max(0, hz) / 700.0)) / melMax));
          const binF = norm * (len - 1);
          const b0 = Math.floor(binF);
          const b1 = Math.min(len - 1, b0 + 1);
          const frac = binF - b0;
          db = (data[b0] ?? -160) * (1 - frac) + (data[b1] ?? -160) * frac;
        }
      } else if (hz <= nyq) {
        const binF = Math.min(len - 1, Math.max(0, (hz / nyq) * (len - 1)));
        const b0 = Math.floor(binF);
        const b1 = Math.min(len - 1, b0 + 1);
        const frac = binF - b0;
        db = (data[b0] ?? -160) * (1 - frac) + (data[b1] ?? -160) * frac;
      }
      if (tilt > 0 && db > -159) {
        db += tilt * Math.log2(Math.max(20, hz) / 1000.0);
      }
      const x = dbToX(db);
      const y = plot.y + py;
      if (i === 0) ctx.moveTo(x, y);
      else ctx.lineTo(x, y);
    }

    ctx.strokeStyle = strokeColor;
    ctx.lineWidth = lineWidth;
    ctx.stroke();

    if (fillUnder) {
      ctx.lineTo(dbToX(floorDb), plot.y + plot.h);
      ctx.lineTo(dbToX(floorDb), plot.y);
      ctx.closePath();
      ctx.fillStyle = "rgba(248, 250, 252, 0.08)";
      ctx.fill();
    }
  }
}
