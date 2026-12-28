import type { ChannelMode, WaveformFrame } from "../bridge/protocol";
import type { PlotRect } from "./axis_drawing";
import type { Viewport } from "./viewport";
import { WaveBucketScratch, drawRawPolylineLane, drawWorldLockedPolygon } from "./waveform_buckets";
import {
  type LanePalette,
  type WaveYAxisUnit,
  type WaveformHoverInfo,
  type WaveformYAxisTick,
  WAVE_AMP_DEFAULT,
  WAVE_AMP_MAX,
  WAVE_AMP_MIN,
  computeDefaultWaveAmpMax,
  computeWaveformYAxisTicks,
  drawWaveformCrosshairHud,
  drawWaveformForegroundOverlays,
  drawWaveformStaticBackground,
  formatAmpDbfs,
  formatLinearAmp,
  lanePaletteFor,
  rgba,
  sampleWaveformHoverInfo,
} from "./waveform_chrome";

export {
  type WaveYAxisUnit,
  type WaveformHoverInfo,
  type WaveformYAxisTick,
  WAVE_AMP_DEFAULT,
  WAVE_AMP_MAX,
  WAVE_AMP_MIN,
  computeDefaultWaveAmpMax,
  computeWaveformYAxisTicks,
  formatAmpDbfs,
  formatLinearAmp,
};

/**
 * Pure Canvas2D high-precision time-domain waveform renderer for the main stage (`Tab` toggle).
 * - Separates static Y-axis/grid chrome (`staticBgCanvas`) from the scrolling waveform strip
 *   (`waveStripCanvas`) so steady-zoom playhead follow & panning run via 1 GPU `drawImage()`/frame
 * - Delegates trilinear mipmap bucketing & antialiased diagonal ribbon drawing to `waveform_buckets.ts`
 * - Delegates axes, palettes, ±0 dBFS ceiling lines, and cursor HUD to `waveform_chrome.ts`
 */
export class WaveformViewLayer {
  private staticBgCanvas: HTMLCanvasElement | null = null;
  private staticBgCtx: CanvasRenderingContext2D | null = null;
  private staticBgKey = "";

  private waveStripCanvas: HTMLCanvasElement | null = null;
  private waveStripCtx: CanvasRenderingContext2D | null = null;
  private stripKey = "";
  private stripFrameRef: WaveformFrame | null = null;
  private stripSpan = 0;
  private stripT0 = 0;
  private stripT1 = 0;
  private stripW = 0;
  private stripPxPerSec = 0;
  private lastSpan = 0;

  private readonly scratch = new WaveBucketScratch();

  /** Counters exposed for unit/perf regression tests. */
  bgBuildCount = 0;
  stripBakeCount = 0;
  directDrawCount = 0;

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
    showClipHighlights = true,
    overviewFrame: WaveformFrame | null = null,
    gpuWaveform = false,
    clearTarget = true,
    yAxisUnit: WaveYAxisUnit = "linear",
  ): void {
    const pw = Math.max(1, Math.round(cssWidth * dpr));
    const ph = Math.max(1, Math.round(cssHeight * dpr));
    const activeFrame = frame ?? overviewFrame;
    const lanes: 1 | 2 =
      activeFrame?.lanes ??
      (isStereoDoc && (channelMode === "mono_mix" || channelMode === "stereo_pan") ? 2 : 1);
    const laneGap = lanes === 2 ? 8 : 0;
    const laneH = (plot.h - laneGap) / lanes;

    // 1) Static chrome layer (background/axes/grid/legend, plus ±0 dBFS red lines & L/R badges
    //    when WebGL2 renders the waveform on glCanvas underneath): 0 rebuilds while scrolling.
    const bgKey =
      `${pw}|${ph}|${plot.x}|${plot.y}|${plot.w}|${plot.h}|${ampMax.toFixed(5)}|` +
      `${lanes}|${channelMode}|${isStereoDoc ? 1 : 0}|${isFloatPcm ? 1 : 0}|` +
      `${showGrid ? 1 : 0}|${hasDoc ? 1 : 0}|${frame?.mode ?? "none"}|${frame?.hasClip ? 1 : 0}|` +
      `${gpuWaveform ? 1 : 0}|${yAxisUnit}`;

    let drewBgFromCache = false;
    if (typeof document !== "undefined") {
      if (!this.staticBgCanvas) {
        this.staticBgCanvas = document.createElement("canvas");
        this.staticBgCtx = this.staticBgCanvas.getContext("2d");
      }
      if (this.staticBgCanvas && this.staticBgCtx) {
        if (this.staticBgCanvas.width !== pw || this.staticBgCanvas.height !== ph) {
          this.staticBgCanvas.width = pw;
          this.staticBgCanvas.height = ph;
          this.staticBgKey = "";
        }
        if (bgKey !== this.staticBgKey) {
          this.staticBgKey = bgKey;
          this.bgBuildCount++;
          drawWaveformStaticBackground(
            this.staticBgCtx,
            plot,
            cssWidth,
            cssHeight,
            dpr,
            lanes,
            laneGap,
            laneH,
            ampMax,
            isFloatPcm,
            showGrid,
            hasDoc,
            frame,
            gpuWaveform,
            channelMode,
            isStereoDoc,
            yAxisUnit,
          );
        }
        ctx.save();
        ctx.setTransform(1, 0, 0, 1, 0, 0);
        if (clearTarget) {
          ctx.clearRect(0, 0, ctx.canvas.width, ctx.canvas.height);
        }
        ctx.drawImage(this.staticBgCanvas, 0, 0);
        ctx.restore();
        drewBgFromCache = true;
      }
    }
    if (!drewBgFromCache) {
      drawWaveformStaticBackground(
        ctx,
        plot,
        cssWidth,
        cssHeight,
        dpr,
        lanes,
        laneGap,
        laneH,
        ampMax,
        isFloatPcm,
        showGrid,
        hasDoc,
        frame,
        gpuWaveform,
        channelMode,
        isStereoDoc,
        yAxisUnit,
      );
    }

    if (!hasDoc) return;

    if (gpuWaveform) {
      // Waveform geometry + clip highlights are rendered at full 4K/240Hz speed by WebGLWaveformRenderer
      // onto glCanvas underneath; static transparent chrome (±0 dBFS lines, L/R badges) is already blitted above.
      return;
    }

    // 2) Waveform data layer: bake current frame once into a world-locked offscreen strip during
    //    steady-zoom scrolling/playback and blit with 1 GPU drawImage() per frame.
    const span = Math.max(1e-9, viewport.tEnd - viewport.tStart);
    const isSteadySpan = this.lastSpan > 0 && Math.abs(span - this.lastSpan) <= span * 5e-4;
    this.lastSpan = span;

    const plotPxX = Math.round(plot.x * dpr);
    const plotPxY = Math.round(plot.y * dpr);
    const colsPx = Math.max(1, Math.round((plot.x + plot.w) * dpr) - plotPxX);
    const plotPxH = Math.max(1, Math.round((plot.y + plot.h) * dpr) - plotPxY);

    let drewFromStrip = false;
    if (activeFrame && typeof document !== "undefined") {
      const sr = Math.max(1, activeFrame.sampleRate);
      const samplesPerCssPx = (span * sr) / Math.max(1, plot.w);
      const canUseStrip =
        frame !== null &&
        !(frame.mode === "raw" && samplesPerCssPx <= 6.0) &&
        frame.startSec <= viewport.tStart + 1e-6 &&
        frame.endSec >= viewport.tEnd - 1e-6;

      if (canUseStrip && frame) {
        drewFromStrip = this.renderViaOffscreenStrip(
          ctx,
          frame,
          viewport,
          span,
          isSteadySpan,
          samplesPerCssPx,
          plotPxX,
          plotPxY,
          colsPx,
          plotPxH,
          lanes,
          laneGap,
          laneH,
          ampMax,
          dpr,
          channelMode,
          isStereoDoc,
          isFloatPcm,
          showClipHighlights,
        );
      }
    }

    if (!drewFromStrip && activeFrame) {
      this.directDrawCount++;
      this.renderDirectWaveform(
        ctx,
        plot,
        dpr,
        viewport,
        span,
        frame,
        overviewFrame,
        activeFrame,
        lanes,
        laneGap,
        laneH,
        ampMax,
        channelMode,
        isStereoDoc,
        isFloatPcm,
        showClipHighlights,
      );
    }

    // 3) Lightweight foreground overlays above waveform (±0 dBFS red lines, L/R badges)
    drawWaveformForegroundOverlays(ctx, plot, dpr, lanes, laneGap, laneH, ampMax, channelMode, isStereoDoc);
  }

  private renderViaOffscreenStrip(
    ctx: CanvasRenderingContext2D,
    frame: WaveformFrame,
    viewport: Viewport,
    span: number,
    isSteadySpan: boolean,
    samplesPerCssPx: number,
    plotPxX: number,
    plotPxY: number,
    colsPx: number,
    plotPxH: number,
    lanes: 1 | 2,
    laneGap: number,
    laneH: number,
    ampMax: number,
    dpr: number,
    channelMode: ChannelMode,
    isStereoDoc: boolean,
    isFloatPcm: boolean,
    showClipHighlights: boolean,
  ): boolean {
    const stripKey =
      `${colsPx}|${plotPxH}|${ampMax.toFixed(5)}|${lanes}|${channelMode}|` +
      `${isStereoDoc ? 1 : 0}|${isFloatPcm ? 1 : 0}|${showClipHighlights ? 1 : 0}|${dpr.toFixed(3)}`;

    let stripHit =
      this.waveStripCanvas !== null &&
      this.stripFrameRef === frame &&
      this.stripKey === stripKey &&
      Math.abs(span - this.stripSpan) <= span * 5e-4 &&
      viewport.tStart >= this.stripT0 - 1e-6 &&
      viewport.tEnd <= this.stripT1 + 1e-6;

    if (!stripHit && isSteadySpan) {
      if (!this.waveStripCanvas) {
        this.waveStripCanvas = document.createElement("canvas");
        this.waveStripCtx = this.waveStripCanvas.getContext("2d");
      }
      if (this.waveStripCanvas && this.waveStripCtx) {
        // Scale strip cap up to 8192 px on HiDPI/4K displays (all D3D11/Skia GPUs support >= 8192)
        // so steady-zoom playback always retains generous forward runway (~0.85x span) instead of
        // collapsing to 0 ms forward margin when colsPx approaches 4096.
        const maxStripPx = Math.min(8192, Math.max(4096, Math.ceil(colsPx * 2.0)));
        const pxPerSec = colsPx / span;
        const maxStripDur = maxStripPx / pxPerSec;
        const extraDur = Math.max(0, maxStripDur - span);
        const backPad = Math.min(span * 0.15, extraDur * 0.15);
        let stripT0 = Math.max(frame.startSec, viewport.tStart - backPad);
        let stripT1 = Math.min(frame.endSec, stripT0 + maxStripDur);
        if (stripT1 < viewport.tEnd) {
          stripT1 = Math.min(frame.endSec, viewport.tEnd);
          stripT0 = Math.max(frame.startSec, stripT1 - maxStripDur);
        }
        const stripW = Math.max(colsPx, Math.min(maxStripPx, Math.ceil((stripT1 - stripT0) * pxPerSec)));
        stripT1 = stripT0 + stripW / pxPerSec;

        if (this.waveStripCanvas.width !== stripW || this.waveStripCanvas.height !== plotPxH) {
          this.waveStripCanvas.width = stripW;
          this.waveStripCanvas.height = plotPxH;
        }
        const sctx = this.waveStripCtx;
        sctx.save();
        sctx.setTransform(1, 0, 0, 1, 0, 0);
        sctx.clearRect(0, 0, stripW, plotPxH);

        const rmsWeight = Math.min(1, Math.max(0, (samplesPerCssPx - 6) / 26));
        const minPeakH = Math.max(1, 1.2 * dpr);
        const clipW = Math.max(1, Math.round(1.5 * dpr));
        const minClipH = Math.max(2, Math.round(2 * dpr));
        const minBucketPx = Math.max(0.75, 0.5 * dpr);

        for (let li = 0; li < lanes; li++) {
          const localLaneTopPx = li * (laneH + laneGap) * dpr;
          const localLaneHPx = laneH * dpr;
          const palette = lanePaletteFor(lanes, li, channelMode, isStereoDoc);
          const peakFill = rgba(palette.rgb, 0.9 - 0.46 * rmsWeight);
          sctx.save();
          sctx.beginPath();
          sctx.rect(0, localLaneTopPx, stripW, localLaneHPx);
          sctx.clip();
          drawWorldLockedPolygon(
            sctx,
            this.scratch,
            frame,
            li,
            stripT0,
            stripT1,
            0,
            stripW,
            localLaneTopPx,
            localLaneHPx,
            ampMax,
            minPeakH,
            clipW,
            minClipH,
            minBucketPx,
            rmsWeight,
            peakFill,
            palette,
            isFloatPcm,
            showClipHighlights,
          );
          sctx.restore();
        }
        sctx.restore();

        this.stripFrameRef = frame;
        this.stripKey = stripKey;
        this.stripSpan = span;
        this.stripT0 = stripT0;
        this.stripT1 = stripT1;
        this.stripW = stripW;
        this.stripPxPerSec = pxPerSec;
        this.stripBakeCount++;
        stripHit = true;
      }
    }

    if (!stripHit || !this.waveStripCanvas) return false;

    const srcX = Math.max(
      0,
      Math.min(this.stripW - colsPx, (viewport.tStart - this.stripT0) * this.stripPxPerSec),
    );
    ctx.save();
    ctx.setTransform(1, 0, 0, 1, 0, 0);
    ctx.beginPath();
    ctx.rect(plotPxX, plotPxY, colsPx, plotPxH);
    ctx.clip();
    ctx.drawImage(this.waveStripCanvas, srcX, 0, colsPx, plotPxH, plotPxX, plotPxY, colsPx, plotPxH);
    ctx.restore();
    return true;
  }

  private renderDirectWaveform(
    ctx: CanvasRenderingContext2D,
    plot: PlotRect,
    dpr: number,
    viewport: Viewport,
    span: number,
    frame: WaveformFrame | null,
    overviewFrame: WaveformFrame | null,
    activeFrame: WaveformFrame,
    lanes: 1 | 2,
    laneGap: number,
    laneH: number,
    ampMax: number,
    channelMode: ChannelMode,
    isStereoDoc: boolean,
    isFloatPcm: boolean,
    showClipHighlights: boolean,
  ): void {
    ctx.save();
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    const sr = Math.max(1, activeFrame.sampleRate);
    const samplesPerCssPx = (span * sr) / Math.max(1, plot.w);
    for (let li = 0; li < lanes; li++) {
      const laneTop = plot.y + li * (laneH + laneGap);
      const palette = lanePaletteFor(lanes, li, channelMode, isStereoDoc);
      ctx.save();
      ctx.beginPath();
      ctx.rect(plot.x, laneTop, plot.w, laneH);
      ctx.clip();
      if (frame && frame.mode === "raw" && li < frame.samples.length && samplesPerCssPx <= 6.0) {
        drawRawPolylineLane(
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
          showClipHighlights,
        );
      } else {
        this.drawEnvelopeLaneWithBackdrop(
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
          showClipHighlights,
        );
      }
      ctx.restore();
    }
    ctx.restore();
  }

  private drawEnvelopeLaneWithBackdrop(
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
    showClipHighlights: boolean,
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
    const minPeakH = Math.max(1, 1.2 * dpr);
    const clipW = Math.max(1, Math.round(1.5 * dpr));
    const minClipH = Math.max(2, Math.round(2 * dpr));
    const minBucketPx = Math.max(0.75, 0.5 * dpr);

    ctx.save();
    ctx.setTransform(1, 0, 0, 1, 0, 0);

    const hasBackdrop = overviewFrame !== null && overviewFrame !== frame;
    if (
      !frame ||
      !hasBackdrop ||
      (frame.startSec <= viewport.tStart + 1e-6 && frame.endSec >= viewport.tEnd - 1e-6)
    ) {
      drawWorldLockedPolygon(
        ctx,
        this.scratch,
        frame ?? overviewFrame,
        laneIdx,
        viewport.tStart,
        viewport.tEnd,
        plotPxX,
        colsPx,
        laneTopPx,
        laneHPx,
        ampMax,
        minPeakH,
        clipW,
        minClipH,
        minBucketPx,
        rmsWeight,
        peakFill,
        palette,
        isFloatPcm,
        showClipHighlights,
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
        drawWorldLockedPolygon(
          ctx,
          this.scratch,
          target,
          laneIdx,
          viewport.tStart,
          viewport.tEnd,
          plotPxX,
          colsPx,
          laneTopPx,
          laneHPx,
          ampMax,
          minPeakH,
          clipW,
          minClipH,
          minBucketPx,
          rmsWeight,
          peakFill,
          palette,
          isFloatPcm,
          showClipHighlights,
        );
        ctx.restore();
      };
      drawClipped(overviewFrame, plotPxX, splitL);
      drawClipped(frame, splitL, splitR);
      drawClipped(overviewFrame, splitR, plotPxX + colsPx);
    }

    ctx.restore();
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
    return sampleWaveformHoverInfo(frame, timeSec, pointerPlotY, plotH, channelMode, isStereoDoc);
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
    drawWaveformCrosshairHud(ctx, plot, dpr, pointerPlotX, pointerPlotY, timeSec, ampMax, hover, isFloatPcm);
  }
}
