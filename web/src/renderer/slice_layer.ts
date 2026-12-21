import {
  type AudioMetrics,
  type ChannelMode,
  type StereoRtaFrame,
  formatFreqHz,
  formatPitchNote,
} from "../bridge/protocol";
import type { PlotRect } from "./axis_drawing";
import type { TileAxisMeta, TileManager } from "./tile_manager";
import type { Viewport } from "./viewport";

export const SLICE_TILT_OPTIONS = [0, 1.5, 3, 4.5, 6, 7.5] as const;
export type SliceTilt = (typeof SLICE_TILT_OPTIONS)[number];
export const SLICE_REF_SLOPE_OPTIONS = [0, -3, -4.5, -6] as const;
export type SliceRefSlope = (typeof SLICE_REF_SLOPE_OPTIONS)[number];
export type SliceLiveMode = "single" | "lr" | "ms";

export interface SliceCurveVisibility {
  peak: boolean;
  avg: boolean;
  side: boolean;
  left: boolean;
  right: boolean;
}

interface FrozenSlice {
  data: Float32Array;
  secondary?: Float32Array;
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
  private readonly rawBufB = new Float32Array(65536);
  private readonly smoothBuf = new Float32Array(65536);
  private readonly smoothBufB = new Float32Array(65536);
  private readonly peakComboBuf = new Float32Array(16384);
  private smoothBins = 0;
  private smoothBinsB = 0;
  private lastLiveMode: SliceLiveMode = "single";
  private lastBgLiveMode: SliceLiveMode = "single";
  private lastBgChannelMode: ChannelMode = "mono_mix";
  private lastLiveBins = 0;
  private lastLiveHasSecondary = false;
  private lastLiveAxisMeta: TileAxisMeta | undefined = undefined;
  private lastNyquistHz = 24000;
  private frozen: FrozenSlice | null = null;
  private tiltDbPerOct: SliceTilt = 0;
  private refSlopeDbPerOct: SliceRefSlope = 0;
  private bgDirty = true;
  private sliceHover: { x: number; y: number } | null = null;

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
    this.smoothBinsB = 0;
    this.lastLiveBins = 0;
    this.lastLiveHasSecondary = false;
  }

  setTilt(tilt: SliceTilt): void {
    if (this.tiltDbPerOct !== tilt) {
      this.tiltDbPerOct = tilt;
      this.bgDirty = true;
    }
  }

  setRefSlope(slope: SliceRefSlope): void {
    if (this.refSlopeDbPerOct !== slope) {
      this.refSlopeDbPerOct = slope;
      this.bgDirty = true;
    }
  }

  setSliceHover(cssX: number, cssY: number): void {
    this.sliceHover = { x: cssX, y: cssY };
  }

  clearSliceHover(): void {
    this.sliceHover = null;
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
      let secondary: Float32Array | undefined;
      if (this.lastLiveHasSecondary) {
        const srcB = this.smoothBinsB === this.lastLiveBins ? this.smoothBufB : this.rawBufB;
        secondary = new Float32Array(this.lastLiveBins);
        secondary.set(srcB.subarray(0, this.lastLiveBins));
      }
      this.frozen = {
        data: copy,
        secondary,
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
    liveMode: SliceLiveMode,
    channelMode: ChannelMode,
    rtaFrame: StereoRtaFrame | null,
    hasDoc: boolean,
    isPlaying: boolean,
    hovering: boolean,
    sampleTimeSec: number,
    pointerPlotY: number,
    dtSec: number,
  ): void {
    if (liveMode !== this.lastBgLiveMode || channelMode !== this.lastBgChannelMode) {
      this.lastBgLiveMode = liveMode;
      this.lastBgChannelMode = channelMode;
      this.bgDirty = true;
    }
    if (this.bgDirty) {
      this.bgDirty = false;
      this.rebuildBg(plot, dpr, viewport, metrics, floorDb, ceilingDb, curves, liveMode, channelMode, hasDoc);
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

    if (liveMode !== this.lastLiveMode) {
      this.lastLiveMode = liveMode;
      this.smoothBins = 0;
      this.smoothBinsB = 0;
    }

    const applySmoothing = (
      src: Float32Array,
      dst: Float32Array,
      bins: number,
      prevBins: number,
    ): { data: Float32Array; nextBins: number } => {
      if (isPlaying && !hovering) {
        const alphaAttack = 1.0 - Math.exp(-dtSec / 0.014);
        const alphaRelease = 1.0 - Math.exp(-dtSec / 0.085);
        if (prevBins !== bins) {
          dst.set(src.subarray(0, bins));
        } else {
          for (let i = 0; i < bins; i++) {
            const target = src[i]!;
            const prev = dst[i]!;
            const alpha = target >= prev ? alphaAttack : alphaRelease;
            dst[i] = prev + (target - prev) * alpha;
          }
        }
        return { data: dst, nextBins: bins };
      }
      return { data: src, nextBins: 0 };
    };

    let activeData: ArrayLike<number> | null = null;
    let activeDataB: ArrayLike<number> | null = null;
    let activeBins = 0;
    let activeAxisMeta: TileAxisMeta | undefined = undefined;
    let activeNyq = viewport.nyquistHz;

    const useLiveRta = Boolean(rtaFrame && rtaFrame.hasSpectrum && rtaFrame.bins > 1 && rtaFrame.midDb);
    if (useLiveRta && rtaFrame && rtaFrame.midDb) {
      const bins = Math.min(rtaFrame.bins, this.rawBuf.length);
      const nyq = Math.max(1, rtaFrame.nyquistHz || viewport.nyquistHz);
      const axisMeta: TileAxisMeta = {
        freqAxis: "linear",
        freqMinHz: 0,
        freqMaxHz: nyq,
      };
      this.lastLiveBins = bins;
      this.lastLiveAxisMeta = axisMeta;
      this.lastNyquistHz = nyq;
      activeBins = bins;
      activeAxisMeta = axisMeta;
      activeNyq = nyq;

      if (liveMode === "lr" && rtaFrame.isStereo && rtaFrame.leftDb && rtaFrame.rightDb) {
        this.rawBuf.set(rtaFrame.leftDb.subarray(0, bins));
        this.rawBufB.set(rtaFrame.rightDb.subarray(0, bins));
        this.lastLiveHasSecondary = true;
        const smA = applySmoothing(this.rawBuf, this.smoothBuf, bins, this.smoothBins);
        const smB = applySmoothing(this.rawBufB, this.smoothBufB, bins, this.smoothBinsB);
        this.smoothBins = smA.nextBins;
        this.smoothBinsB = smB.nextBins;
        activeData = smA.data;
        activeDataB = smB.data;

        this.traceCurve(
          ctx,
          smB.data,
          viewport,
          plot,
          floorDb,
          dbToX,
          "#f472b6",
          1.4,
          true,
          bins,
          axisMeta,
          nyq,
          "rgba(244, 114, 182, 0.07)",
        );
        this.traceCurve(
          ctx,
          smA.data,
          viewport,
          plot,
          floorDb,
          dbToX,
          "#38bdf8",
          1.45,
          true,
          bins,
          axisMeta,
          nyq,
          "rgba(56, 189, 248, 0.08)",
        );
      } else if (liveMode === "ms" && rtaFrame.isStereo && rtaFrame.sideDb) {
        this.rawBuf.set(rtaFrame.midDb.subarray(0, bins));
        this.rawBufB.set(rtaFrame.sideDb.subarray(0, bins));
        this.lastLiveHasSecondary = true;
        const smA = applySmoothing(this.rawBuf, this.smoothBuf, bins, this.smoothBins);
        const smB = applySmoothing(this.rawBufB, this.smoothBufB, bins, this.smoothBinsB);
        this.smoothBins = smA.nextBins;
        this.smoothBinsB = smB.nextBins;
        activeData = smA.data;
        activeDataB = smB.data;

        this.traceCurve(
          ctx,
          smB.data,
          viewport,
          plot,
          floorDb,
          dbToX,
          "#f87171",
          1.35,
          true,
          bins,
          axisMeta,
          nyq,
          "rgba(248, 113, 113, 0.07)",
        );
        this.traceCurve(
          ctx,
          smA.data,
          viewport,
          plot,
          floorDb,
          dbToX,
          "#34d399",
          1.45,
          true,
          bins,
          axisMeta,
          nyq,
          "rgba(52, 211, 153, 0.08)",
        );
      } else {
        const singleSrc =
          channelMode === "left" && rtaFrame.leftDb
            ? rtaFrame.leftDb
            : channelMode === "right" && rtaFrame.rightDb
              ? rtaFrame.rightDb
              : channelMode === "side" && rtaFrame.sideDb
                ? rtaFrame.sideDb
                : rtaFrame.midDb;
        this.rawBuf.set(singleSrc.subarray(0, bins));
        this.lastLiveHasSecondary = false;
        const smA = applySmoothing(this.rawBuf, this.smoothBuf, bins, this.smoothBins);
        this.smoothBins = smA.nextBins;
        this.smoothBinsB = 0;
        activeData = smA.data;

        this.traceCurve(
          ctx,
          smA.data,
          viewport,
          plot,
          floorDb,
          dbToX,
          "#f8fafc",
          1.4,
          true,
          bins,
          axisMeta,
          nyq,
          "rgba(248, 250, 252, 0.08)",
        );
      }
    } else {
      const sampledMeta: TileAxisMeta = {
        freqAxis: "linear",
        freqMinHz: 0,
        freqMaxHz: viewport.nyquistHz,
      };
      const bins = tileManager.sampleColumnSlice(sampleTimeSec, this.rawBuf, sampledMeta);
      if (bins > 1) {
        const smA = applySmoothing(this.rawBuf, this.smoothBuf, bins, this.smoothBins);
        this.smoothBins = smA.nextBins;
        this.smoothBinsB = 0;
        this.lastLiveHasSecondary = false;

        const axisMeta: TileAxisMeta =
          sampledMeta.freqMaxHz > 0 ? sampledMeta : tileManager.getTileAxisMeta(viewport.nyquistHz);
        this.lastLiveBins = bins;
        this.lastLiveAxisMeta = axisMeta;
        this.lastNyquistHz = viewport.nyquistHz;
        activeData = smA.data;
        activeBins = bins;
        activeAxisMeta = axisMeta;
        activeNyq = viewport.nyquistHz;
        this.traceCurve(
          ctx,
          smA.data,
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
          "rgba(248, 250, 252, 0.08)",
        );
      }
    }

    // Fallback reference curve for peak annotation / hover when idle
    if (!activeData || activeBins < 2) {
      if (this.frozen && this.frozen.data.length > 1) {
        activeData = this.frozen.data;
        activeDataB = this.frozen.secondary ?? null;
        activeBins = this.frozen.data.length;
        activeAxisMeta = this.frozen.axisMeta;
        activeNyq = this.frozen.nyquistHz;
      } else if (metrics?.peakSpectrumDb && metrics.peakSpectrumDb.length > 1) {
        activeData = metrics.peakSpectrumDb;
        activeBins = metrics.peakSpectrumDb.length;
        activeAxisMeta = undefined;
        activeNyq = viewport.nyquistHz;
      }
    }

    // Peak frequency pin & compact label along the active curve
    // Shown only during static inspection (paused, frozen, or hovering) so it never jumps wildly during playback
    const showPeakAnnotation = !isPlaying || hovering || this.sliceHover !== null;
    if (showPeakAnnotation && activeData && activeBins > 1 && plot.h > 20) {
      const scanN = Math.min(Math.round(plot.h), 240);
      let bestRawDb = -160;
      let bestTiltedDb = -160;
      let bestHz = 0;
      let bestPy = 0;
      for (let i = 0; i <= scanN; i++) {
        const py = (i / scanN) * plot.h;
        const hz = viewport.screenYToFreq(py, plot.h);
        if (hz < 20) continue;
        let rawDb = this.sampleCurveRawDb(activeData, activeBins, hz, activeNyq, activeAxisMeta);
        if (activeDataB) {
          rawDb = Math.max(
            rawDb,
            this.sampleCurveRawDb(activeDataB, activeBins, hz, activeNyq, activeAxisMeta),
          );
        }
        if (rawDb > bestRawDb) {
          bestRawDb = rawDb;
          bestHz = hz;
          bestPy = py;
          bestTiltedDb =
            this.tiltDbPerOct > 0 && rawDb > -159
              ? rawDb + this.tiltDbPerOct * Math.log2(Math.max(20, hz) / 1000.0)
              : rawDb;
        }
      }

      if (bestRawDb > floorDb + 10) {
        const px = dbToX(bestTiltedDb);
        const py = plot.y + bestPy;

        ctx.fillStyle = "#fbbf24";
        ctx.beginPath();
        ctx.arc(px, py, 2.8, 0, Math.PI * 2);
        ctx.fill();
        ctx.strokeStyle = "rgba(11, 14, 21, 0.9)";
        ctx.lineWidth = 1;
        ctx.stroke();

        const pkLabel = `${formatFreqHz(bestHz)} · ${bestRawDb.toFixed(1)} dB`;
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

    // 2D Slice direct hover crosshair & readout pill (Freq · Pitch · dBFS)
    if (this.sliceHover && this.sliceHover.y >= plot.y && this.sliceHover.y <= plot.y + plot.h) {
      const hy = this.sliceHover.y;
      const hx = Math.max(padX, Math.min(padX + innerW, this.sliceHover.x));
      const hoverPy = hy - plot.y;
      const hoverHz = viewport.screenYToFreq(hoverPy, plot.h);
      const pitch = formatPitchNote(hoverHz);
      const cursorDb = floorDb + ((hx - padX) / innerW) * spanDb;

      let curveRawDb: number | null = null;
      let curveX: number | null = null;
      if (activeData && activeBins > 1) {
        let raw = this.sampleCurveRawDb(activeData, activeBins, hoverHz, activeNyq, activeAxisMeta);
        if (activeDataB) {
          raw = Math.max(
            raw,
            this.sampleCurveRawDb(activeDataB, activeBins, hoverHz, activeNyq, activeAxisMeta),
          );
        }
        if (raw > -158) {
          curveRawDb = raw;
          const tilted =
            this.tiltDbPerOct > 0 ? raw + this.tiltDbPerOct * Math.log2(Math.max(20, hoverHz) / 1000.0) : raw;
          curveX = dbToX(tilted);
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
    liveMode: SliceLiveMode,
    channelMode: ChannelMode,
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

    // Target tonal-balance reference slope curve with +/- 3 dB corridor (anchored to track 500 Hz - 2 kHz avg)
    if (this.refSlopeDbPerOct < 0) {
      let anchorDb = -48;
      const avg = metrics?.avgSpectrumDb;
      if (avg && avg.length > 8) {
        const nyq = Math.max(1, viewport.nyquistHz);
        const bLo = Math.max(1, Math.floor((500 / nyq) * (avg.length - 1)));
        const bHi = Math.min(avg.length - 1, Math.ceil((2000 / nyq) * (avg.length - 1)));
        let sum = 0;
        let cnt = 0;
        for (let b = bLo; b <= bHi; b++) {
          const v = avg[b] ?? -160;
          if (v > -140) {
            sum += v;
            cnt++;
          }
        }
        if (cnt > 0) anchorDb = sum / cnt;
      }

      const effSlope = this.refSlopeDbPerOct + this.tiltDbPerOct;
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
      const refTag = `REF ${this.refSlopeDbPerOct}/oct ±3dB`;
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

    if (curves.peak && metrics) {
      let peakData: ArrayLike<number> | null = null;
      let peakLen = 0;
      const pMid = metrics.peakSpectrumDb;
      const pSide = metrics.peakSideSpectrumDb;
      const pLeft = metrics.peakLeftSpectrumDb;
      const pRight = metrics.peakRightSpectrumDb;

      if (liveMode === "lr" && pLeft && pRight && pLeft.length > 1 && pRight.length === pLeft.length) {
        const n = Math.min(pLeft.length, this.peakComboBuf.length);
        for (let i = 0; i < n; i++) {
          this.peakComboBuf[i] = Math.max(pLeft[i] ?? -160, pRight[i] ?? -160);
        }
        peakData = this.peakComboBuf;
        peakLen = n;
      } else if (liveMode === "ms" && pMid && pSide && pMid.length > 1 && pSide.length === pMid.length) {
        const n = Math.min(pMid.length, this.peakComboBuf.length);
        for (let i = 0; i < n; i++) {
          this.peakComboBuf[i] = Math.max(pMid[i] ?? -160, pSide[i] ?? -160);
        }
        peakData = this.peakComboBuf;
        peakLen = n;
      } else if (liveMode === "single" && channelMode === "left" && pLeft && pLeft.length > 1) {
        peakData = pLeft;
        peakLen = pLeft.length;
      } else if (liveMode === "single" && channelMode === "right" && pRight && pRight.length > 1) {
        peakData = pRight;
        peakLen = pRight.length;
      } else if (liveMode === "single" && channelMode === "side" && pSide && pSide.length > 1) {
        peakData = pSide;
        peakLen = pSide.length;
      } else if (pMid && pMid.length > 1) {
        peakData = pMid;
        peakLen = pMid.length;
      }

      if (peakData && peakLen > 1) {
        this.traceCurve(
          ctx,
          peakData,
          viewport,
          plot,
          floorDb,
          dbToX,
          "rgba(245, 158, 11, 0.5)",
          1.1,
          false,
          peakLen,
        );
      }
    }
    if (curves.avg && metrics?.avgSpectrumDb && metrics.avgSpectrumDb.length > 1) {
      this.traceCurve(
        ctx,
        metrics.avgSpectrumDb,
        viewport,
        plot,
        floorDb,
        dbToX,
        "rgba(52, 211, 153, 0.56)",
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
        "rgba(248, 113, 113, 0.64)",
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
        "rgba(56, 189, 248, 0.72)",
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
        "rgba(244, 114, 182, 0.72)",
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
      if (this.frozen.secondary && this.frozen.secondary.length > 1) {
        this.traceCurve(
          ctx,
          this.frozen.secondary,
          viewport,
          plot,
          floorDb,
          dbToX,
          "rgba(232, 121, 249, 0.78)",
          1.25,
          false,
          this.frozen.secondary.length,
          this.frozen.axisMeta,
          this.frozen.nyquistHz,
        );
      }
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

  private sampleCurveRawDb(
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
    fillColor = "rgba(248, 250, 252, 0.08)",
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
          const norm = Math.min(
            1,
            Math.max(0, (2595.0 * Math.log10(1.0 + Math.max(0, hz) / 700.0)) / melMax),
          );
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
      ctx.fillStyle = fillColor;
      ctx.fill();
    }
  }
}
