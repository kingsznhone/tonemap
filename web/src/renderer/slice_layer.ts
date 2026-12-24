import type { AudioMetrics, ChannelMode, SelectionMetrics, StereoRtaFrame } from "../bridge/protocol";
import type { PlotRect } from "./axis_drawing";
import { hzToMel } from "./freq_scale";
import { type NebulaColorMode, type NebulaDecayMode, NebulaLayer } from "./slice_nebula";
import {
  type SliceActiveCurveData,
  drawBandpassHighlightOverlay,
  drawCorrelationStrip,
  drawPeakAnnotation,
  drawRefSlopeOverlay,
  drawSliceHoverOverlay,
} from "./slice_overlays";
import type { TileAxisMeta, TileManager } from "./tile_manager";
import type { Viewport } from "./viewport";

export const SLICE_TILT_OPTIONS = [0, 1.5, 3, 4.5, 6, 7.5] as const;
export type SliceTilt = (typeof SLICE_TILT_OPTIONS)[number];
export type SliceLiveMode = "single" | "lr" | "ms";
export type SliceViewMode = "rta" | "nebula";
export type SlicePeakPinCount = 1 | 2 | 3;
export type { NebulaColorMode, NebulaDecayMode };

export interface SliceCurveVisibility {
  peak: boolean;
  avg: boolean;
  side: boolean;
  left: boolean;
  right: boolean;
  selAvg: boolean;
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
  private readonly nebula = new NebulaLayer();

  private readonly rawBuf = new Float32Array(65536);
  private readonly rawBufB = new Float32Array(65536);
  private readonly smoothBuf = new Float32Array(65536);
  private readonly smoothBufB = new Float32Array(65536);
  private readonly corrSmoothBuf = new Float32Array(8192);
  private readonly peakComboBuf = new Float32Array(16384);
  private readonly curveLutPy = new Float32Array(261);
  private readonly curveLutHz = new Float32Array(261);
  private readonly curveLutLog2 = new Float32Array(261);
  private curveLutSig = "";
  private smoothBins = 0;
  private smoothBinsB = 0;
  private corrSmoothBins = 0;
  private lastLiveMode: SliceLiveMode = "single";
  private lastBgLiveMode: SliceLiveMode = "single";
  private lastBgChannelMode: ChannelMode = "mono_mix";
  private lastBgHasCorrStrip = false;
  private lastBgViewMode: SliceViewMode = "rta";
  private lastBgNebulaColorMode: NebulaColorMode = "freq";
  private lastLiveBins = 0;
  private lastLiveHasSecondary = false;
  private lastLiveAxisMeta: TileAxisMeta | undefined = undefined;
  private lastNyquistHz = 24000;
  private frozen: FrozenSlice | null = null;
  private nebulaFrozen = false;
  private tiltDbPerOct: SliceTilt = 0;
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
      this.nebula.resize(pw, ph, this.nebulaFrozen);
      this.bgDirty = true;
    }
  }

  invalidateBg(): void {
    this.bgDirty = true;
  }

  resetSmoothing(): void {
    this.smoothBins = 0;
    this.smoothBinsB = 0;
    this.corrSmoothBins = 0;
    this.lastLiveBins = 0;
    this.lastLiveHasSecondary = false;
    this.nebula.clearTrail(this.nebulaFrozen);
  }

  setTilt(tilt: SliceTilt): void {
    if (this.tiltDbPerOct !== tilt) {
      this.tiltDbPerOct = tilt;
      this.bgDirty = true;
    }
  }

  setSliceHover(cssX: number, cssY: number): void {
    this.sliceHover = { x: cssX, y: cssY };
  }

  clearSliceHover(): void {
    this.sliceHover = null;
  }

  isFrozen(viewMode: SliceViewMode = "rta"): boolean {
    return viewMode === "nebula" ? this.nebulaFrozen : this.frozen !== null;
  }

  toggleFreeze(metrics: AudioMetrics | null, nyquistHz: number, viewMode: SliceViewMode = "rta"): boolean {
    if (viewMode === "nebula") {
      this.nebulaFrozen = !this.nebulaFrozen;
      return this.nebulaFrozen;
    }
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
    this.nebulaFrozen = false;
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
    showPeakPin = true,
    showCorrStrip = true,
    isStereoDoc = false,
    selectionMetrics: SelectionMetrics | null = null,
    bandpassRange: [number, number] | null = null,
    viewMode: SliceViewMode = "rta",
    nebulaColorMode: NebulaColorMode = "freq",
    nebulaDecay: NebulaDecayMode = "normal",
    nebulaShowHalo = true,
    peakPinCount: SlicePeakPinCount = 1,
  ): void {
    const hasCorrStrip = hasDoc && showCorrStrip && isStereoDoc;
    if (
      liveMode !== this.lastBgLiveMode ||
      channelMode !== this.lastBgChannelMode ||
      hasCorrStrip !== this.lastBgHasCorrStrip ||
      viewMode !== this.lastBgViewMode ||
      nebulaColorMode !== this.lastBgNebulaColorMode
    ) {
      if (viewMode !== this.lastBgViewMode) {
        this.nebula.clearTrail(this.nebulaFrozen);
      }
      this.lastBgLiveMode = liveMode;
      this.lastBgChannelMode = channelMode;
      this.lastBgHasCorrStrip = hasCorrStrip;
      this.lastBgViewMode = viewMode;
      this.lastBgNebulaColorMode = nebulaColorMode;
      this.bgDirty = true;
    }
    if (this.bgDirty) {
      this.bgDirty = false;
      this.rebuildBg(
        plot,
        dpr,
        viewport,
        metrics,
        floorDb,
        ceilingDb,
        curves,
        liveMode,
        channelMode,
        hasDoc,
        hasCorrStrip,
        viewMode,
        nebulaColorMode,
      );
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
    const corrStripW = 8;
    const corrStripGap = 5;
    const corrReserve = hasCorrStrip ? corrStripW + corrStripGap : 0;
    const innerW = Math.max(10, cw - padX * 2 - corrReserve);
    const spanDb = Math.max(1, ceilingDb - floorDb);
    const dbToX = (db: number): number => padX + Math.min(1, Math.max(0, (db - floorDb) / spanDb)) * innerW;

    ctx.save();
    ctx.beginPath();
    ctx.rect(padX, plot.y, innerW, plot.h);
    ctx.clip();

    if (bandpassRange && bandpassRange[1] > bandpassRange[0] + 0.5) {
      drawBandpassHighlightOverlay(ctx, {
        plot,
        padX,
        innerW,
        viewport,
        bpLowHz: bandpassRange[0],
        bpHighHz: bandpassRange[1],
      });
    }

    // Smooth per-frequency stereo phase correlation spectrum when active
    let corrData: ArrayLike<number> | null = null;
    let corrBins = 0;
    let corrNyq = viewport.nyquistHz;
    if (hasCorrStrip && rtaFrame?.corrSpectrum && rtaFrame.bins > 1) {
      const n = Math.min(rtaFrame.bins, rtaFrame.corrSpectrum.length, this.corrSmoothBuf.length);
      corrBins = n;
      corrNyq = Math.max(1, rtaFrame.nyquistHz || viewport.nyquistHz);
      if (isPlaying && !hovering) {
        const alpha = 1.0 - Math.exp(-dtSec / 0.045);
        if (this.corrSmoothBins !== n) {
          this.corrSmoothBuf.set(rtaFrame.corrSpectrum.subarray(0, n));
          this.corrSmoothBins = n;
        } else {
          for (let i = 0; i < n; i++) {
            const prev = this.corrSmoothBuf[i]!;
            this.corrSmoothBuf[i] = prev + (rtaFrame.corrSpectrum[i]! - prev) * alpha;
          }
        }
        corrData = this.corrSmoothBuf;
      } else {
        this.corrSmoothBins = 0;
        corrData = rtaFrame.corrSpectrum;
      }
    }

    if (viewMode === "nebula") {
      this.nebula.render(ctx, {
        plot,
        dpr,
        padX,
        innerW,
        viewport,
        floorDb,
        ceilingDb,
        rtaFrame,
        isPlaying,
        hovering,
        frozen: this.nebulaFrozen,
        dtSec,
        sampleTimeSec,
        hover: this.sliceHover,
        colorMode: nebulaColorMode,
        decay: nebulaDecay,
        showHalo: nebulaShowHalo,
        corrData,
        corrBins,
        corrNyquistHz: corrNyq,
      });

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

      if (hasCorrStrip) {
        const stripX = padX + innerW + corrStripGap;
        const stripHoverY = this.sliceHover ? this.sliceHover.y : hovering ? plot.y + pointerPlotY : null;
        drawCorrelationStrip(ctx, {
          plot,
          stripX,
          stripW: corrStripW,
          viewport,
          floorDb,
          corrData,
          energyA: rtaFrame?.leftDb ?? rtaFrame?.midDb ?? null,
          energyB: rtaFrame?.rightDb ?? null,
          bins: corrBins,
          nyquistHz: corrNyq,
          hoverY: stripHoverY,
        });
      }

      ctx.restore();
      return;
    }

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

    const useSelectionAvg = Boolean(
      !isPlaying &&
      !hovering &&
      curves.selAvg &&
      selectionMetrics &&
      selectionMetrics.avgSpectrumDb.length > 1,
    );
    const useLiveRta = Boolean(
      !useSelectionAvg && rtaFrame && rtaFrame.hasSpectrum && rtaFrame.bins > 1 && rtaFrame.midDb,
    );

    if (useSelectionAvg && selectionMetrics) {
      const bins = Math.min(selectionMetrics.avgSpectrumDb.length, this.rawBuf.length);
      const nyq = Math.max(1, selectionMetrics.nyquistHz || viewport.nyquistHz);
      const axisMeta: TileAxisMeta = {
        freqAxis: "linear",
        freqMinHz: 0,
        freqMaxHz: nyq,
      };
      this.lastLiveBins = bins;
      this.lastLiveAxisMeta = axisMeta;
      this.lastNyquistHz = nyq;
      this.smoothBins = 0;
      this.smoothBinsB = 0;
      activeBins = bins;
      activeAxisMeta = axisMeta;
      activeNyq = nyq;

      const selLeft = selectionMetrics.leftSpectrumDb;
      const selRight = selectionMetrics.rightSpectrumDb;
      const selSide = selectionMetrics.sideSpectrumDb;

      if (liveMode === "lr" && selLeft && selRight && selLeft.length >= bins && selRight.length >= bins) {
        SliceLayer.copyIntoBuf(selLeft, this.rawBuf, bins);
        SliceLayer.copyIntoBuf(selRight, this.rawBufB, bins);
        this.lastLiveHasSecondary = true;
        activeData = this.rawBuf;
        activeDataB = this.rawBufB;

        this.traceCurve(
          ctx,
          this.rawBufB,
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
          this.rawBuf,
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
      } else if (liveMode === "ms" && selSide && selSide.length >= bins) {
        SliceLayer.copyIntoBuf(selectionMetrics.avgSpectrumDb, this.rawBuf, bins);
        SliceLayer.copyIntoBuf(selSide, this.rawBufB, bins);
        this.lastLiveHasSecondary = true;
        activeData = this.rawBuf;
        activeDataB = this.rawBufB;

        this.traceCurve(
          ctx,
          this.rawBufB,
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
          this.rawBuf,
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
          channelMode === "left" && selLeft && selLeft.length >= bins
            ? selLeft
            : channelMode === "right" && selRight && selRight.length >= bins
              ? selRight
              : channelMode === "side" && selSide && selSide.length >= bins
                ? selSide
                : selectionMetrics.avgSpectrumDb;
        SliceLayer.copyIntoBuf(singleSrc, this.rawBuf, bins);
        this.lastLiveHasSecondary = false;
        activeData = this.rawBuf;

        this.traceCurve(
          ctx,
          this.rawBuf,
          viewport,
          plot,
          floorDb,
          dbToX,
          "#f8fafc",
          1.45,
          true,
          bins,
          axisMeta,
          nyq,
          "rgba(248, 250, 252, 0.08)",
        );
      }

      if (plot.h >= 36) {
        const tag = "A-B AVG";
        ctx.font = "600 8.5px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
        const tw = ctx.measureText(tag).width + 8;
        const bx = padX + innerW - tw - 2;
        const by = plot.y + plot.h - 17;
        ctx.fillStyle = "rgba(8, 25, 38, 0.84)";
        ctx.strokeStyle = "rgba(56, 189, 248, 0.55)";
        ctx.lineWidth = 1;
        ctx.beginPath();
        ctx.roundRect(bx, by, tw, 13, 3);
        ctx.fill();
        ctx.stroke();
        ctx.fillStyle = "#7dd3fc";
        ctx.textAlign = "right";
        ctx.textBaseline = "middle";
        ctx.fillText(tag, bx + tw - 4, by + 7);
      }
    } else if (useLiveRta && rtaFrame && rtaFrame.midDb) {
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

    const activeCurves: SliceActiveCurveData | null =
      activeData && activeBins > 1
        ? {
            primary: activeData,
            secondary: activeDataB,
            bins: activeBins,
            nyquistHz: activeNyq,
            axisMeta: activeAxisMeta,
          }
        : null;

    // Peak frequency pin & compact label along the active curve
    // Shown only during static inspection (paused, frozen, or hovering) when enabled by user
    const showPeakAnnotation = showPeakPin && (!isPlaying || hovering || this.sliceHover !== null);
    if (showPeakAnnotation && activeCurves && plot.h > 20) {
      drawPeakAnnotation(ctx, {
        plot,
        padX,
        innerW,
        viewport,
        floorDb,
        tiltDbPerOct: this.tiltDbPerOct,
        curves: activeCurves,
        dbToX,
        maxPeaks: peakPinCount,
      });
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

    // 2D Slice direct hover crosshair & readout pill (Freq · Pitch · dBFS · φ)
    if (this.sliceHover) {
      drawSliceHoverOverlay(ctx, {
        plot,
        padX,
        innerW,
        floorDb,
        spanDb,
        viewport,
        tiltDbPerOct: this.tiltDbPerOct,
        hover: this.sliceHover,
        curves: activeCurves,
        dbToX,
        corrData,
        corrBins,
        corrNyquistHz: corrNyq,
      });
    }

    ctx.restore();

    // Per-frequency stereo phase correlation heatmap strip aligned 1:1 along the right edge
    if (hasCorrStrip) {
      const stripX = padX + innerW + corrStripGap;
      const stripHoverY = this.sliceHover ? this.sliceHover.y : hovering ? plot.y + pointerPlotY : null;
      drawCorrelationStrip(ctx, {
        plot,
        stripX,
        stripW: corrStripW,
        viewport,
        floorDb,
        corrData,
        energyA: rtaFrame?.leftDb ?? rtaFrame?.midDb ?? null,
        energyB: rtaFrame?.rightDb ?? null,
        bins: corrBins,
        nyquistHz: corrNyq,
        hoverY: stripHoverY,
      });
    }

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
    hasCorrStrip: boolean,
    viewMode: SliceViewMode,
    nebulaColorMode: NebulaColorMode,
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
    const corrReserve = hasCorrStrip ? 13 : 0;
    const innerW = Math.max(10, cw - padX * 2 - corrReserve);

    if (viewMode === "nebula") {
      this.nebula.drawBackdrop(ctx, plot, padX, innerW, nebulaColorMode);
      ctx.restore();
      return;
    }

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

    // Auto target tonal-balance reference corridor: whenever Tilt > 0, display the matching
    // -Tilt dB/oct vertical reference centerline and +/- 3 dB corridor anchored at 500 Hz - 2 kHz avg.
    if (this.tiltDbPerOct > 0) {
      drawRefSlopeOverlay(ctx, {
        plot,
        padX,
        innerW,
        viewport,
        metrics,
        refSlopeDbPerOct: -this.tiltDbPerOct,
        tiltDbPerOct: this.tiltDbPerOct,
        dbToX,
      });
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

  private static copyIntoBuf(src: ArrayLike<number>, dst: Float32Array, bins: number): void {
    for (let i = 0; i < bins; i++) {
      dst[i] = src[i] ?? -160;
    }
  }

  private ensureCurveLut(viewport: Viewport, plotH: number, samples: number): void {
    const sig = `${viewport.freqScale}:${viewport.fMin.toFixed(2)}:${viewport.fMax.toFixed(2)}:${plotH.toFixed(1)}:${samples}`;
    if (this.curveLutSig === sig) return;
    this.curveLutSig = sig;
    const invSamples = samples > 0 ? 1 / samples : 0;
    for (let i = 0; i <= samples; i++) {
      const py = i * invSamples * plotH;
      const hz = viewport.screenYToFreq(py, plotH);
      this.curveLutPy[i] = py;
      this.curveLutHz[i] = hz;
      this.curveLutLog2[i] = Math.log2(Math.max(20, hz) * 0.001);
    }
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
    this.ensureCurveLut(viewport, plot.h, samples);
    const nyq = Math.max(1, sourceNyquistHz ?? viewport.nyquistHz);
    const isLogTile = axisMeta?.freqAxis === "log" && axisMeta.freqMaxHz > axisMeta.freqMinHz;
    const isMelTile = axisMeta?.freqAxis === "mel";
    const tLo = isLogTile ? Math.max(1, axisMeta.freqMinHz) : 0;
    const tHi = isLogTile || isMelTile ? Math.max(1, axisMeta.freqMaxHz || nyq) : nyq;
    const invLogSpan = isLogTile ? 1 / Math.log(tHi / tLo) : 1;
    const invMelMax = isMelTile ? 1 / Math.max(1e-6, hzToMel(tHi)) : 1;
    const maxBin = len - 1;
    const linearScale = maxBin / nyq;
    const tilt = this.tiltDbPerOct;
    const plotY = plot.y;
    const lutPy = this.curveLutPy;
    const lutHz = this.curveLutHz;
    const lutLog2 = this.curveLutLog2;

    ctx.beginPath();
    for (let i = 0; i <= samples; i++) {
      const py = lutPy[i]!;
      const hz = lutHz[i]!;
      let db = -160;
      if (isLogTile) {
        if (hz >= tLo * 0.98 && hz <= tHi * 1.02) {
          const norm = Math.min(1, Math.max(0, Math.log(Math.max(hz, tLo) / tLo) * invLogSpan));
          const binF = norm * maxBin;
          const b0 = binF | 0;
          const b1 = b0 < maxBin ? b0 + 1 : maxBin;
          const frac = binF - b0;
          db = (data[b0] ?? -160) * (1 - frac) + (data[b1] ?? -160) * frac;
        }
      } else if (isMelTile) {
        if (hz >= 0 && hz <= tHi * 1.02) {
          const norm = Math.min(1, Math.max(0, hzToMel(hz) * invMelMax));
          const binF = norm * maxBin;
          const b0 = binF | 0;
          const b1 = b0 < maxBin ? b0 + 1 : maxBin;
          const frac = binF - b0;
          db = (data[b0] ?? -160) * (1 - frac) + (data[b1] ?? -160) * frac;
        }
      } else if (hz <= nyq) {
        const binF = Math.min(maxBin, Math.max(0, hz * linearScale));
        const b0 = binF | 0;
        const b1 = b0 < maxBin ? b0 + 1 : maxBin;
        const frac = binF - b0;
        db = (data[b0] ?? -160) * (1 - frac) + (data[b1] ?? -160) * frac;
      }
      if (tilt > 0 && db > -159) {
        db += tilt * lutLog2[i]!;
      }
      const x = dbToX(db);
      const y = plotY + py;
      if (i === 0) ctx.moveTo(x, y);
      else ctx.lineTo(x, y);
    }

    ctx.strokeStyle = strokeColor;
    ctx.lineWidth = lineWidth;
    ctx.stroke();

    if (fillUnder) {
      ctx.lineTo(dbToX(floorDb), plotY + plot.h);
      ctx.lineTo(dbToX(floorDb), plotY);
      ctx.closePath();
      ctx.fillStyle = fillColor;
      ctx.fill();
    }
  }
}
