import {
  type AudioDocumentMeta,
  type AudioMetrics,
  type ColormapId,
  type FrequencyScale,
  type PlaybackClockAnchor,
  formatPitchNote,
} from "../bridge/protocol";
import { type PlotRect, renderMinimapBitmap } from "./axis_drawing";
import { InputController } from "./input_controller";
import { OverlayLayer } from "./overlay_layer";
import { blobToDataUrl, compositeCanvasToSrgbPngBlob } from "./png_export";
import { SliceLayer } from "./slice_layer";
import { type TileFetcher, TileManager } from "./tile_manager";
import { MARGIN_LEFT, MARGIN_TOP, Viewport } from "./viewport";
import { WebGLLayer } from "./webgl_layer";

export interface ToneMapParams {
  floorDb: number;
  ceilingDb: number;
  gamma: number;
  colormap: ColormapId;
  freqScale: FrequencyScale;
  showGrid: boolean;
  showPianoNotes: boolean;
  showEnvelope: boolean;
  stereoPanMode: boolean;
  showHarmonics: boolean;
}

export interface CrosshairReadout {
  active: boolean;
  timeSec: number;
  freqHz: number;
  db: number | null;
  pitch: string;
  pan?: number | null;
}

export interface RendererDiagnostics {
  fps: number;
  targetLod: number;
  cachedTiles: number;
  vramMb: number;
  inflightCount: number;
}

export interface SelectionBox {
  t0: number;
  t1: number;
  f0: number;
  f1: number;
}

export interface RendererCallbacks {
  onCrosshair?: (readout: CrosshairReadout) => void;
  onDiagnostics?: (diag: RendererDiagnostics) => void;
  onSeekClick?: (timeSec: number) => void;
  onLoopBandSelect?: (box: SelectionBox) => void;
  onContextMenu?: (clientX: number, clientY: number, readout: CrosshairReadout | null) => void;
}

/**
 * Thin pure-TypeScript orchestrator coordinating WebGL2 tiles, 2D overlay/axes,
 * 2D RTA slice, minimap cache, pointer input, and the 240fps dirty-driven rAF loop.
 */
export class SpectrogramRenderer {
  private readonly glCanvas: HTMLCanvasElement;
  private readonly overlayCanvas: HTMLCanvasElement;
  private readonly sliceCanvas: HTMLCanvasElement | null;
  private readonly minimapCanvas: HTMLCanvasElement | null;
  private readonly minimapCtx: CanvasRenderingContext2D | null;
  private readonly minimapCacheCanvas: HTMLCanvasElement;
  private readonly minimapCacheCtx: CanvasRenderingContext2D;

  private readonly viewport = new Viewport();
  private readonly webgl: WebGLLayer;
  private readonly overlay: OverlayLayer;
  private readonly slice: SliceLayer | null;
  private readonly tileManager: TileManager;
  private readonly input: InputController;
  private readonly callbacks: RendererCallbacks;

  private doc: AudioDocumentMeta | null = null;
  private metrics: AudioMetrics | null = null;
  private params: ToneMapParams = {
    floorDb: -110,
    ceilingDb: 0,
    gamma: 1.0,
    colormap: "inferno",
    freqScale: "mel",
    showGrid: true,
    showPianoNotes: true,
    showEnvelope: true,
    stereoPanMode: false,
    showHarmonics: false,
  };

  private anchor: PlaybackClockAnchor | null = null;
  private localAnchorMs = 0;
  private playheadSec = 0;
  private loopRange: [number, number] | null = null;
  private bandpassRange: [number, number] | null = null;

  // Pre-allocated hot-path objects (Zero-GC)
  private readonly crosshair: CrosshairReadout = {
    active: false,
    timeSec: 0,
    freqHz: 0,
    db: null,
    pitch: "—",
  };
  private readonly diagOut: RendererDiagnostics = {
    fps: 0,
    targetLod: 0,
    cachedTiles: 0,
    vramMb: 0,
    inflightCount: 0,
  };
  private pointerPlotX = -1;
  private pointerPlotY = -1;

  private cssWidth = 800;
  private cssHeight = 500;
  private dpr = 1;
  private dirty = true;
  private glDirty = true;
  private minimapDirty = true;
  private rafId = 0;
  private lastRenderNow = performance.now();
  private fpsFrames = 0;
  private fpsLastTime = performance.now();
  private lastDiagEmit = performance.now();

  constructor(
    glCanvas: HTMLCanvasElement,
    overlayCanvas: HTMLCanvasElement,
    sliceCanvas: HTMLCanvasElement | null,
    minimapCanvas: HTMLCanvasElement | null,
    tileFetcher: TileFetcher,
    callbacks: RendererCallbacks = {},
  ) {
    this.glCanvas = glCanvas;
    this.overlayCanvas = overlayCanvas;
    this.sliceCanvas = sliceCanvas;
    this.minimapCanvas = minimapCanvas;
    this.minimapCtx = minimapCanvas ? minimapCanvas.getContext("2d") : null;
    this.minimapCacheCanvas = document.createElement("canvas");
    this.minimapCacheCtx = this.minimapCacheCanvas.getContext("2d")!;
    this.callbacks = callbacks;

    this.webgl = new WebGLLayer(glCanvas, this.params.colormap);
    this.overlay = new OverlayLayer(overlayCanvas);
    this.slice = sliceCanvas ? new SliceLayer(sliceCanvas) : null;

    this.tileManager = new TileManager(this.webgl.gl, tileFetcher, (lod) => {
      if (lod === 0) {
        this.minimapDirty = true;
        this.glDirty = true;
      } else if (lod <= this.diagOut.targetLod) {
        this.glDirty = true;
      }
      this.dirty = true;
    });

    this.input = new InputController(overlayCanvas, minimapCanvas, {
      hasDocument: () => this.doc !== null,
      getPlotRect: () => this.getPlotRect(),
      getViewport: () => this.viewport,
      onViewportChanged: () => this.invalidateViewport(),
      onPointerHover: (mx, my) => {
        this.pointerPlotX = mx;
        this.pointerPlotY = my;
        this.updateCrosshair(this.getPlotRect());
        this.dirty = true;
      },
      onPointerLeave: () => {
        this.pointerPlotX = -1;
        this.pointerPlotY = -1;
        this.crosshair.active = false;
        this.callbacks.onCrosshair?.(this.crosshair);
        this.dirty = true;
      },
      onSeekClick: (tSec) => {
        this.playheadSec = tSec;
        this.callbacks.onSeekClick?.(tSec);
        this.dirty = true;
      },
      onLoopBandSelect: (box) => {
        this.loopRange = [box.t0, box.t1];
        this.bandpassRange = [box.f0, box.f1];
        this.callbacks.onLoopBandSelect?.(box);
        this.dirty = true;
      },
      onRightClick: (cx, cy, mx, my) => {
        const plot = this.getPlotRect();
        let snap: CrosshairReadout | null = null;
        if (this.doc && mx >= 0 && mx <= plot.w && my >= 0 && my <= plot.h) {
          const t = this.viewport.plotXToTime(mx, plot.w);
          const hz = this.viewport.screenYToFreq(my, plot.h);
          snap = {
            active: true,
            timeSec: t,
            freqHz: hz,
            db: this.tileManager.sampleDbAt(t, hz, this.viewport.nyquistHz),
            pitch: formatPitchNote(hz),
          };
        }
        this.callbacks.onContextMenu?.(cx, cy, snap);
      },
      onResetZoom: () => this.resetZoom(),
      onDirty: () => {
        this.dirty = true;
      },
    });

    this.viewport.setFreqScale(this.params.freqScale);
    this.resize();
    this.startLoop();
  }

  destroy(): void {
    cancelAnimationFrame(this.rafId);
    this.tileManager.clearAll();
    this.webgl.destroy();
  }

  resize(): void {
    this.dpr = Math.min(window.devicePixelRatio || 1, 3);
    const rect = this.overlayCanvas.getBoundingClientRect();
    this.cssWidth = Math.max(100, rect.width);
    this.cssHeight = Math.max(100, rect.height);

    const pw = Math.round(this.cssWidth * this.dpr);
    const ph = Math.round(this.cssHeight * this.dpr);
    if (this.glCanvas.width !== pw || this.glCanvas.height !== ph) {
      this.glCanvas.width = pw;
      this.glCanvas.height = ph;
    }
    this.overlay.resize(pw, ph);

    if (this.sliceCanvas && this.slice) {
      const sr = this.sliceCanvas.getBoundingClientRect();
      this.slice.resize(Math.max(1, Math.round(sr.width * this.dpr)), Math.max(1, Math.round(sr.height * this.dpr)));
    }
    if (this.minimapCanvas) {
      const mr = this.minimapCanvas.getBoundingClientRect();
      const mpw = Math.max(1, Math.round(mr.width * this.dpr));
      const mph = Math.max(1, Math.round(mr.height * this.dpr));
      if (this.minimapCanvas.width !== mpw || this.minimapCanvas.height !== mph) {
        this.minimapCanvas.width = mpw;
        this.minimapCanvas.height = mph;
      }
    }
    this.invalidateAll();
  }

  setDocument(meta: AudioDocumentMeta): void {
    this.doc = meta;
    this.metrics = null;
    this.viewport.setBounds(meta.durationSec, meta.sampleRate);
    this.anchor = null;
    this.playheadSec = 0;
    this.loopRange = null;
    this.bandpassRange = null;
    this.slice?.resetSmoothing();
    this.tileManager.setDocument(meta.docId, meta.initialGenerationId, meta.lodLevels);
    this.invalidateAll();
  }

  updateGeneration(generationId: number, lodLevels: AudioDocumentMeta["lodLevels"]): void {
    if (!this.doc) return;
    this.doc = { ...this.doc, initialGenerationId: generationId, lodLevels };
    this.slice?.resetSmoothing();
    this.tileManager.setDocument(this.doc.docId, generationId, lodLevels);
    this.invalidateAll();
  }

  setMetrics(metrics: AudioMetrics): void {
    if (!this.doc || this.doc.docId !== metrics.docId) return;
    this.metrics = metrics;
    this.slice?.invalidateBg();
    this.dirty = true;
  }

  setPlaybackAnchor(anchor: PlaybackClockAnchor): void {
    if (!this.doc || anchor.docId !== this.doc.docId) return;
    const now = performance.now();
    if (this.anchor?.playing && anchor.playing) {
      const extrapolated = this.getExtrapolatedPlayhead(now);
      if (Math.abs(extrapolated - anchor.audioTimeSec) < 0.015) {
        this.anchor = { ...anchor, audioTimeSec: (extrapolated + anchor.audioTimeSec) * 0.5 };
        this.localAnchorMs = now;
        this.dirty = true;
        return;
      }
    }
    this.anchor = anchor;
    this.localAnchorMs = now;
    this.playheadSec = anchor.audioTimeSec;
    if (anchor.playing) this.tileManager.prefetchPlayheadTile(this.playheadSec);
    else this.tileManager.clearPlayheadPrefetch();
    this.dirty = true;
  }

  setLoopRange(range: [number, number] | null): void {
    this.loopRange = range;
    this.dirty = true;
  }

  setBandpassRange(range: [number, number] | null): void {
    this.bandpassRange = range;
    this.dirty = true;
  }

  cancelActiveDrag(): boolean {
    return this.input.cancelActiveDrag();
  }

  getActiveSampleTime(): number {
    return this.crosshair.active ? this.crosshair.timeSec : this.playheadSec;
  }

  updateParams(patch: Partial<ToneMapParams>): void {
    const prevMap = this.params.colormap;
    const prevScale = this.params.freqScale;
    this.params = { ...this.params, ...patch };
    if (this.params.colormap !== prevMap) this.webgl.uploadColormapLut(this.params.colormap);
    if (this.params.freqScale !== prevScale) this.viewport.setFreqScale(this.params.freqScale);
    this.invalidateAll();
  }

  resetZoom(): void {
    if (!this.doc) return;
    this.viewport.reset();
    this.invalidateViewport();
  }

  zoomTimeBy(factor: number): void {
    if (!this.doc) return;
    this.viewport.zoomTime(factor, 0.5 * (this.viewport.tStart + this.viewport.tEnd));
    this.invalidateViewport();
  }

  zoomFreqBy(factor: number): void {
    if (!this.doc) return;
    this.viewport.zoomFreq(factor, this.viewport.screenYToFreq(0.5, 1));
    this.invalidateViewport();
  }

  async exportCompositePng(): Promise<string> {
    const blob = await this.exportCompositeBlob();
    return blob ? blobToDataUrl(blob) : "";
  }

  async exportCompositeBlob(): Promise<Blob | null> {
    this.glDirty = true;
    this.overlay.invalidateStatic();
    this.renderFrame(performance.now());
    this.webgl.flush();
    return compositeCanvasToSrgbPngBlob(
      this.glCanvas,
      this.overlay.staticCanvas,
      this.doc,
      this.dpr,
      MARGIN_LEFT,
      MARGIN_TOP,
    );
  }

  private getPlotRect(): PlotRect {
    return Viewport.getPlotRect(this.cssWidth, this.cssHeight);
  }

  private invalidateAll(): void {
    this.glDirty = true;
    this.minimapDirty = true;
    this.overlay.invalidateStatic();
    this.slice?.invalidateBg();
    this.dirty = true;
  }

  private invalidateViewport(): void {
    this.glDirty = true;
    this.overlay.invalidateStatic();
    this.slice?.invalidateBg();
    this.dirty = true;
  }

  private getExtrapolatedPlayhead(nowMs: number): number {
    if (!this.anchor) return this.playheadSec;
    if (!this.anchor.playing) return this.anchor.audioTimeSec;
    const dt = Math.max(0, (nowMs - this.localAnchorMs) / 1000.0);
    let t = this.anchor.audioTimeSec + dt * this.anchor.playbackRate;
    if (this.loopRange && this.loopRange[1] > this.loopRange[0]) {
      const span = this.loopRange[1] - this.loopRange[0];
      if (t >= this.loopRange[1]) t = this.loopRange[0] + ((t - this.loopRange[0]) % span);
    } else if (this.doc && t > this.doc.durationSec) {
      t = this.doc.durationSec;
    }
    return t;
  }

  private updateCrosshair(plot: PlotRect): void {
    if (
      !this.doc ||
      this.pointerPlotX < 0 ||
      this.pointerPlotX > plot.w ||
      this.pointerPlotY < 0 ||
      this.pointerPlotY > plot.h
    ) {
      this.crosshair.active = false;
      this.callbacks.onCrosshair?.(this.crosshair);
      return;
    }
    const t = this.viewport.plotXToTime(this.pointerPlotX, plot.w);
    const hz = this.viewport.screenYToFreq(this.pointerPlotY, plot.h);
    this.crosshair.active = true;
    this.crosshair.timeSec = t;
    this.crosshair.freqHz = hz;
    this.crosshair.db = this.tileManager.sampleDbAt(t, hz, this.viewport.nyquistHz);
    this.crosshair.pan = this.params.stereoPanMode
      ? this.tileManager.samplePanAt(t, hz, this.viewport.nyquistHz)
      : null;
    this.crosshair.pitch = formatPitchNote(hz);
    this.callbacks.onCrosshair?.(this.crosshair);
  }

  private startLoop(): void {
    const tick = (now: number): void => {
      this.rafId = requestAnimationFrame(tick);

      if (this.anchor?.playing) {
        this.playheadSec = this.getExtrapolatedPlayhead(now);
        this.tileManager.prefetchPlayheadTile(this.playheadSec);
        this.dirty = true;
      }

      if (this.dirty) {
        this.dirty = false;
        this.renderFrame(now);
      }

      this.fpsFrames++;
      if (now - this.fpsLastTime >= 500) {
        this.diagOut.fps = Math.round((this.fpsFrames * 1000) / (now - this.fpsLastTime));
        this.fpsFrames = 0;
        this.fpsLastTime = now;
      }
      if (now - this.lastDiagEmit >= 250) {
        this.lastDiagEmit = now;
        const st = this.tileManager.stats;
        this.diagOut.cachedTiles = st.cachedTiles;
        this.diagOut.vramMb = st.vramMb;
        this.diagOut.inflightCount = st.inflightCount;
        this.callbacks.onDiagnostics?.(this.diagOut);
      }
    };
    this.rafId = requestAnimationFrame(tick);
  }

  private renderFrame(now: number): void {
    const dtSec = Math.min(0.1, Math.max(0.001, (now - this.lastRenderNow) / 1000.0));
    this.lastRenderNow = now;
    const plot = this.getPlotRect();
    const hasDoc = this.doc !== null;

    if (this.glDirty) {
      this.glDirty = false;
      const plotPxW = Math.max(1, Math.round(plot.w * this.dpr));
      const { targetLod, drawTiles } = hasDoc
        ? this.tileManager.requestVisibleTiles(this.viewport.tStart, this.viewport.tEnd, plotPxW)
        : { targetLod: 0, drawTiles: [] };
      this.diagOut.targetLod = targetLod;
      this.webgl.render(
        plot,
        this.dpr,
        this.viewport,
        drawTiles,
        this.params.floorDb,
        this.params.ceilingDb,
        this.params.gamma,
        hasDoc,
      );
    }

    this.overlay.render(
      plot,
      this.cssWidth,
      this.cssHeight,
      this.dpr,
      this.viewport,
      this.params.colormap,
      this.params.floorDb,
      this.params.ceilingDb,
      this.params.gamma,
      this.params.showGrid,
      this.params.showPianoNotes,
      hasDoc,
      this.playheadSec,
      this.loopRange,
      this.bandpassRange,
      this.input.dragVisual,
      this.crosshair,
      this.pointerPlotX,
      this.pointerPlotY,
      this.params.stereoPanMode,
      this.params.showHarmonics,
    );

    const sampleT = this.crosshair.active ? this.crosshair.timeSec : this.playheadSec;
    this.slice?.render(
      plot,
      this.dpr,
      this.viewport,
      this.tileManager,
      this.metrics,
      this.params.floorDb,
      this.params.ceilingDb,
      this.params.showEnvelope,
      hasDoc,
      this.anchor?.playing ?? false,
      this.crosshair.active,
      sampleT,
      this.pointerPlotY,
      dtSec,
    );

    this.drawMinimap();
  }

  private drawMinimap(): void {
    if (!this.minimapCanvas || !this.minimapCtx) return;
    if (this.minimapDirty) {
      this.minimapDirty = false;
      renderMinimapBitmap(
        this.minimapCacheCanvas,
        this.minimapCacheCtx,
        this.doc?.durationSec ?? 0,
        this.tileManager.getOverviewTiles(),
        this.params.colormap,
        this.params.floorDb,
        this.params.ceilingDb,
        this.params.gamma,
      );
    }

    const ctx = this.minimapCtx;
    const cw = this.minimapCanvas.width / this.dpr;
    const ch = this.minimapCanvas.height / this.dpr;
    ctx.save();
    ctx.setTransform(this.dpr, 0, 0, this.dpr, 0, 0);
    ctx.drawImage(this.minimapCacheCanvas, 0, 0, cw, ch);

    if (this.doc) {
      const dur = this.viewport.durationSec;
      const vx0 = (this.viewport.tStart / dur) * cw;
      const vx1 = (this.viewport.tEnd / dur) * cw;
      ctx.fillStyle = "rgba(4, 6, 12, 0.62)";
      ctx.fillRect(0, 0, vx0, ch);
      ctx.fillRect(vx1, 0, cw - vx1, ch);

      ctx.strokeStyle = "#f59e0b";
      ctx.lineWidth = 1.5;
      ctx.strokeRect(vx0 + 0.5, 1, Math.max(4, vx1 - vx0 - 1), ch - 2);

      const px = (this.playheadSec / dur) * cw;
      ctx.strokeStyle = "#22d3ee";
      ctx.lineWidth = 1.5;
      ctx.beginPath();
      ctx.moveTo(px, 0);
      ctx.lineTo(px, ch);
      ctx.stroke();
    }
    ctx.restore();
  }
}
