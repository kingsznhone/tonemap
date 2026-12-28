import {
  type AudioDocumentMeta,
  type AudioMetrics,
  type ChannelMode,
  type ColormapId,
  type ComputeBackendKind,
  type FrequencyScale,
  type PlaybackClockAnchor,
  type SelectionMetrics,
  type StereoRtaFrame,
  type WaveformFrame,
  formatPitchNote,
  snapFreqToSemitone,
} from "../bridge/protocol";
import { type PlotRect, renderMinimapBitmap } from "./axis_drawing";
import { InputController, type ViewportChangeKind } from "./input_controller";
import { OverlayLayer } from "./overlay_layer";
import { PlaybackClock } from "./playback_clock";
import {
  FOLLOW_LOCK_RATIO_DEFAULT,
  type FollowConfig,
  type FollowMode,
  clampFollowLockRatio,
  computeFollowStep,
} from "./playhead_follow";
import { blobToDataUrl, compositeCanvasToSrgbPngBlob } from "./png_export";
import { RtaFeedController, type RtaFetcher } from "./rta_feed";
import {
  type SliceBandpassAction,
  type SliceBandpassHit,
  SliceInteractionController,
} from "./slice_interaction";
import {
  type NebulaColorMode,
  type NebulaDecayMode,
  SLICE_TILT_OPTIONS,
  SliceLayer,
  type SliceLiveMode,
  type SlicePeakPinCount,
  type SliceTilt,
  type SliceViewMode,
} from "./slice_layer";
import { type TileFetcher, TileManager } from "./tile_manager";
import { MARGIN_LEFT, MARGIN_TOP, Viewport } from "./viewport";
import { ViewportAnimator } from "./viewport_animator";
import { type OverviewMode, OverviewStripLayer } from "./waveform_strip";
import {
  WAVE_RAW_ENTRY_SAMPLES,
  type WaveFetchWindow,
  computeExpectedWaveBin,
  computeWaveFetchWindow,
  computeWaveLookaheadSec,
} from "./waveform_buckets";
import {
  type WaveYAxisUnit,
  WAVE_AMP_DEFAULT,
  WAVE_AMP_MAX,
  WAVE_AMP_MIN,
  WaveformViewLayer,
  computeDefaultWaveAmpMax,
} from "./waveform_view_layer";
import { WebGLLayer } from "./webgl_layer";
import { WebGLWaveformRenderer } from "./webgl_waveform";
import type { WheelSample } from "./wheel_gesture";

export type MainViewMode = "spectrogram" | "waveform";
export type WaveformFetcher = (
  docId: string,
  startSec: number,
  endSec: number,
  maxColumns: number,
  channelMode: ChannelMode,
  signal: AbortSignal,
) => Promise<WaveformFrame | null>;

export { SLICE_TILT_OPTIONS };
export type {
  NebulaColorMode,
  NebulaDecayMode,
  OverviewMode,
  RtaFetcher,
  SliceBandpassAction,
  SliceBandpassHit,
  SliceLiveMode,
  SlicePeakPinCount,
  SliceTilt,
  SliceViewMode,
  WaveYAxisUnit,
};

export interface ToneMapParams {
  floorDb: number;
  ceilingDb: number;
  gamma: number;
  colormap: ColormapId;
  freqScale: FrequencyScale;
  showGrid: boolean;
  showPianoNotes: boolean;
  showEnvelope: boolean;
  showSlicePeak: boolean;
  showSliceAvg: boolean;
  showSliceSide: boolean;
  showSliceLeft: boolean;
  showSliceRight: boolean;
  showSlicePeakPin: boolean;
  slicePeakPinCount: SlicePeakPinCount;
  showSliceCorrStrip: boolean;
  showSliceSelAvg: boolean;
  sliceLiveMode: SliceLiveMode;
  sliceViewMode: SliceViewMode;
  nebulaColorMode: NebulaColorMode;
  nebulaDecay: NebulaDecayMode;
  nebulaShowHalo: boolean;
  channelMode: ChannelMode;
  stereoPanMode: boolean;
  showHarmonics: boolean;
  harmonicSnap: boolean;
  sliceTilt: SliceTilt;
  overviewMode: OverviewMode;
  showOverviewClips: boolean;
  waveYAxisUnit: WaveYAxisUnit;
}

export interface CrosshairReadout {
  active: boolean;
  timeSec: number;
  freqHz: number;
  db: number | null;
  pitch: string;
  pan?: number | null;
  /** Populated when main stage is in Waveform mode (`Tab`). */
  waveAmp?: number | null;
  waveLane?: string;
  waveIsRaw?: boolean;
  waveClipped?: boolean;
}

export interface RendererDiagnostics {
  fps: number;
  targetLod: number;
  cachedTiles: number;
  vramMb: number;
  inflightCount: number;
  isTransitioning?: boolean;
}

export interface SelectionBox {
  t0: number;
  t1: number;
  f0: number;
  f1: number;
  hasFreqBand: boolean;
}

export type { FollowConfig, FollowMode };

export interface RendererCallbacks {
  onCrosshair?: (readout: CrosshairReadout) => void;
  onDiagnostics?: (diag: RendererDiagnostics) => void;
  onSeekClick?: (timeSec: number) => void;
  onShiftClick?: (freqHz: number) => void;
  onSelectionPreview?: (box: SelectionBox, immediate?: boolean) => void;
  onLoopBandSelect?: (box: SelectionBox, isEdit: boolean) => void;
  onContextMenu?: (clientX: number, clientY: number, readout: CrosshairReadout | null) => void;
  onViewportTilesChanged?: (
    docId: string,
    generationId: number,
    lod: number,
    minTx: number,
    maxTx: number,
  ) => void;
  /** Emitted whenever a live playback TMR1 frame arrives, allowing LevelMeter to reuse it with zero extra IPC. */
  onPlaybackRtaFrame?: (docId: string, frame: StereoRtaFrame) => void;
  /** Emitted when user manual navigation (pan, overview drag, zooming away from playhead) exits Follow mode. */
  onFollowYield?: () => void;
}

/**
 * Thin pure-TypeScript orchestrator coordinating WebGL2 tiles, 2D overlay/axes,
 * 2D RTA slice, minimap cache, pointer input, and the 240fps dirty-driven rAF loop.
 */
export class SpectrogramRenderer {
  private readonly glCanvas: HTMLCanvasElement;
  private readonly overlayCanvas: HTMLCanvasElement;
  private readonly sliceCanvas: HTMLCanvasElement | null;
  private readonly minimapCacheCanvas: HTMLCanvasElement;
  private readonly minimapCacheCtx: CanvasRenderingContext2D;

  private readonly viewport = new Viewport();
  private readonly webgl: WebGLLayer;
  private readonly waveGl: WebGLWaveformRenderer;
  private readonly overlay: OverlayLayer;
  private readonly slice: SliceLayer | null;
  private sliceVisible = false;
  private overviewCanvas: HTMLCanvasElement | null = null;
  private overviewStrip: OverviewStripLayer | null = null;
  private overviewWheelHandler: ((ev: WheelEvent) => void) | null = null;
  private readonly tileManager: TileManager;
  private readonly input: InputController;
  private readonly callbacks: RendererCallbacks;
  private readonly clock = new PlaybackClock();
  private readonly rtaFeed: RtaFeedController;
  private readonly sliceInteraction: SliceInteractionController;

  private doc: AudioDocumentMeta | null = null;
  private metrics: AudioMetrics | null = null;
  private selectionMetrics: SelectionMetrics | null = null;
  private params: ToneMapParams = {
    floorDb: -110,
    ceilingDb: 0,
    gamma: 1.0,
    colormap: "inferno",
    freqScale: "mel",
    showGrid: true,
    showPianoNotes: true,
    showEnvelope: true,
    showSlicePeak: true,
    showSliceAvg: true,
    showSliceSide: true,
    showSliceLeft: false,
    showSliceRight: false,
    showSlicePeakPin: true,
    slicePeakPinCount: 1,
    showSliceCorrStrip: true,
    showSliceSelAvg: true,
    sliceLiveMode: "single",
    sliceViewMode: "rta",
    nebulaColorMode: "freq",
    nebulaDecay: "normal",
    nebulaShowHalo: true,
    channelMode: "mono_mix",
    stereoPanMode: false,
    showHarmonics: false,
    harmonicSnap: false,
    sliceTilt: 0,
    overviewMode: "all",
    showOverviewClips: true,
    waveYAxisUnit: "linear",
  };

  private activeSelection: SelectionBox | null = null;
  private bandpassRange: [number, number] | null = null;
  private pinnedHarmonicHz: number | null = null;
  private pinnedHarmonicSnapped = false;
  private followConfig: FollowConfig = {
    enabled: false,
    mode: "lock",
    lockRatio: FOLLOW_LOCK_RATIO_DEFAULT,
  };
  private followCatchup = false;
  private followWheelHoldUntil = 0;
  private lastFollowNow = performance.now();
  private readonly vpAnim = new ViewportAnimator();
  private lastAnimNow = performance.now();
  private smoothAnimations = true;

  // High-precision Tab Waveform view state
  private mainViewMode: MainViewMode = "spectrogram";
  private readonly waveLayer = new WaveformViewLayer();
  private waveFetcher: WaveformFetcher | null = null;
  private waveFrame: WaveformFrame | null = null;
  private waveFrameDocId = "";
  private waveFrameChannelMode: ChannelMode = "mono_mix";
  private waveOverviewFrame: WaveformFrame | null = null;
  private waveOverviewKey = "";
  private waveOverviewAbort: AbortController | null = null;
  private waveAmpMax = WAVE_AMP_DEFAULT;
  private waveAmpTarget = WAVE_AMP_DEFAULT;
  private waveAmpAnimActive = false;
  private waveAmpUserAdjusted = false;
  private waveAbort: AbortController | null = null;
  private waveInflight = false;
  private wavePendingRefetch = false;
  private waveLastFetchKey = "";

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
    isTransitioning: false,
  };
  private pointerPlotX = -1;
  private pointerPlotY = -1;
  private crosshairDirty = false;
  private crosshairPendingEmit = false;
  private lastCrosshairEmitMs = 0;

  private cssWidth = 800;
  private cssHeight = 500;
  private dpr = 1;
  private _dirty = true;
  private glDirty = true;
  private minimapDirty = true;
  private hasRenderedOnce = false;
  private destroyed = false;
  private rafId = 0;
  private lastRenderNow = performance.now();
  private fpsFrames = 0;
  private fpsLastTime = performance.now();
  private lastDiagEmit = performance.now();

  private get dirty(): boolean {
    return this._dirty;
  }

  private set dirty(v: boolean) {
    this._dirty = v;
    if (v && !this.destroyed) {
      this.ensureLoopRunning();
    }
  }

  constructor(
    glCanvas: HTMLCanvasElement,
    overlayCanvas: HTMLCanvasElement,
    sliceCanvas: HTMLCanvasElement | null,
    tileFetcher: TileFetcher,
    callbacks: RendererCallbacks = {},
  ) {
    this.glCanvas = glCanvas;
    this.overlayCanvas = overlayCanvas;
    this.sliceCanvas = sliceCanvas;
    this.minimapCacheCanvas = document.createElement("canvas");
    this.minimapCacheCtx = this.minimapCacheCanvas.getContext("2d")!;
    this.callbacks = callbacks;

    this.webgl = new WebGLLayer(
      glCanvas,
      this.params.colormap,
      () => {
        this.tileManager.clearAll();
        this.waveGl?.onContextLost();
      },
      () => {
        this.tileManager.clearAll();
        this.waveGl?.onContextRestored();
        this.glDirty = true;
        this.minimapDirty = true;
        this.dirty = true;
      },
    );
    this.waveGl = new WebGLWaveformRenderer(this.webgl.gl);
    this.overlay = new OverlayLayer(overlayCanvas);
    this.slice = sliceCanvas ? new SliceLayer(sliceCanvas) : null;

    this.tileManager = new TileManager(
      this.webgl.gl,
      tileFetcher,
      (lod) => {
        if (lod === 0) {
          this.minimapDirty = true;
          this.glDirty = true;
        } else if (lod <= this.diagOut.targetLod) {
          this.glDirty = true;
        }
        this.dirty = true;
      },
      callbacks.onViewportTilesChanged,
    );

    this.rtaFeed = new RtaFeedController({
      getActiveDocId: () => this.doc?.docId ?? null,
      isSliceVisible: () => this.sliceVisible,
      isPlaying: () => this.clock.isPlaying,
      onFrameReady: (docId, frame, isPlaying) => {
        this.dirty = true;
        if (isPlaying) {
          this.callbacks.onPlaybackRtaFrame?.(docId, frame);
        }
      },
    });

    this.sliceInteraction = new SliceInteractionController({
      getDurationSec: () => this.doc?.durationSec ?? null,
      getOverlayRect: () => this.overlayCanvas.getBoundingClientRect(),
      getPlotRect: () => this.getPlotRect(),
      getViewport: () => this.viewport,
      getActiveSelection: () => this.activeSelection,
      isPlaying: () => this.clock.isPlaying,
      setActiveSelection: (box) => this.setActiveSelection(box),
      onSelectionPreview: (box, immediate) => this.callbacks.onSelectionPreview?.(box, immediate),
      onLoopBandSelect: (box, isEdit) => this.callbacks.onLoopBandSelect?.(box, isEdit),
      onCancelFreqAnim: () => this.vpAnim.cancelFreq(),
      onSmoothZoomFreq: (factor, anchorHz) => this.handleSmoothZoomFreq(factor, anchorHz, true),
      onDirectZoomFreq: (factor, anchorHz) => this.handleDirectZoomFreq(factor, anchorHz, true),
      onViewportChanged: () => this.invalidateViewport(),
    });

    this.input = new InputController(overlayCanvas, {
      hasDocument: () => this.doc !== null,
      isWaveformMode: () => this.isWaveformView(),
      getPlotRect: () => this.getPlotRect(),
      getViewport: () => this.viewport,
      getActiveSelection: () => this.activeSelection,
      getTimeZoomAnchorSec: () => (this.isSmoothLockEngaged() ? this.clock.playheadSec : null),
      onCancelViewportAnim: (axis) => {
        if (axis === "both") this.vpAnim.cancelAll();
        else if (axis === "time") this.vpAnim.cancelTime();
        else this.vpAnim.cancelFreq();
      },
      onViewportChanged: (kind) => this.handleInputViewportChanged(kind),
      onSmoothPanTime: (deltaSec) => this.handleSmoothPanTime(deltaSec),
      onSmoothZoomTime: (factor, anchorSec, lockPlayhead) =>
        this.handleSmoothZoomTime(factor, anchorSec, lockPlayhead),
      onSmoothZoomFreq: (factor, anchorHz) => this.handleSmoothZoomFreq(factor, anchorHz, false),
      onDirectZoomTime: (factor, anchorSec, lockPlayhead) =>
        this.handleDirectZoomTime(factor, anchorSec, lockPlayhead),
      onDirectZoomFreq: (factor, anchorHz) => this.handleDirectZoomFreq(factor, anchorHz, false),
      onSmoothBoxZoom: (t0, t1, fLo, fHi) => this.handleSmoothBoxZoom(t0, t1, fLo, fHi),
      onPointerHover: (mx, my) => {
        this.pointerPlotX = mx;
        this.pointerPlotY = my;
        this.crosshairDirty = true;
        this.dirty = true;
      },
      onPointerLeave: () => {
        this.pointerPlotX = -1;
        this.pointerPlotY = -1;
        this.crosshairDirty = false;
        this.crosshairPendingEmit = false;
        this.crosshair.active = false;
        this.lastCrosshairEmitMs = 0;
        this.callbacks.onCrosshair?.(this.crosshair);
        this.dirty = true;
      },
      onSeekClick: (tSec) => {
        const effectiveT = this.clock.holdAt(tSec, performance.now());
        this.callbacks.onSeekClick?.(effectiveT);
        this.dirty = true;
      },
      onShiftClick: (freqHz) => {
        this.callbacks.onShiftClick?.(freqHz);
      },
      onSelectionMovePreview: (box, immediate) => {
        this.activeSelection = box;
        this.clock.setLoopRange([box.t0, box.t1]);
        this.bandpassRange = box.hasFreqBand ? [box.f0, box.f1] : null;
        this.callbacks.onSelectionPreview?.(box, immediate);
        this.dirty = true;
      },
      onLoopBandSelect: (box, isEdit) => {
        this.activeSelection = box;
        this.clock.setLoopRange([box.t0, box.t1]);
        this.bandpassRange = box.hasFreqBand ? [box.f0, box.f1] : null;
        this.callbacks.onLoopBandSelect?.(box, isEdit);
        this.dirty = true;
      },
      onRightClick: (cx, cy, mx, my) => {
        const plot = this.getPlotRect();
        let snap: CrosshairReadout | null = null;
        if (this.doc && mx >= 0 && mx <= plot.w && my >= 0 && my <= plot.h) {
          const t = this.viewport.plotXToTime(mx, plot.w);
          if (this.isWaveformView()) {
            const isStereoDoc = this.doc.channels >= 2;
            const wh = this.waveLayer.sampleHoverInfo(
              this.waveFrame ?? this.waveOverviewFrame,
              t,
              my,
              plot.h,
              this.params.channelMode,
              isStereoDoc,
            );
            const absVal = wh ? Math.abs(wh.value) : null;
            snap = {
              active: true,
              timeSec: t,
              freqHz: 0,
              db: absVal !== null && absVal > 1e-7 ? 20 * Math.log10(absVal) : null,
              pitch: "—",
              waveAmp: wh ? wh.value : null,
              waveLane: wh?.laneLabel,
              waveIsRaw: wh?.isRaw,
              waveClipped: wh?.clipped,
            };
          } else {
            const hz = this.viewport.screenYToFreq(my, plot.h);
            snap = {
              active: true,
              timeSec: t,
              freqHz: hz,
              db: this.tileManager.sampleDbAt(t, hz, this.viewport.nyquistHz),
              pitch: formatPitchNote(hz),
            };
          }
        }
        this.callbacks.onContextMenu?.(cx, cy, snap);
      },
      onZoomToSelection: () => this.zoomToSelection(),
      onResetTimeZoom: () => this.resetTimeZoom(),
      onResetFreqZoom: () => this.resetFreqZoom(),
      onDirty: () => {
        this.dirty = true;
      },
    });

    this.viewport.setFreqScale(this.params.freqScale);
    this.resize();
    this.ensureLoopRunning();
  }

  destroy(): void {
    this.destroyed = true;
    this.cancelWaveformFetch();
    this.rtaFeed.destroy();
    this.sliceInteraction.reset();
    this.vpAnim.cancelAll();
    cancelAnimationFrame(this.rafId);
    this.rafId = 0;
    this.input.destroy();
    this.setOverviewCanvas(null);
    this.tileManager.clearAll();
    this.waveGl.destroy();
    this.webgl.destroy();
  }

  resize(): void {
    const nextDpr = Math.min(window.devicePixelRatio || 1, 3);
    const rect = this.overlayCanvas.getBoundingClientRect();
    const nextCssW = Math.max(100, rect.width);
    const nextCssH = Math.max(100, rect.height);
    const pw = Math.round(nextCssW * nextDpr);
    const ph = Math.round(nextCssH * nextDpr);

    const dprChanged = nextDpr !== this.dpr;
    const mainChanged =
      dprChanged ||
      nextCssW !== this.cssWidth ||
      nextCssH !== this.cssHeight ||
      this.glCanvas.width !== pw ||
      this.glCanvas.height !== ph;

    let sliceChanged = false;
    let spw = 1;
    let sph = 1;
    let nextSliceVisible = this.sliceVisible;
    if (this.sliceCanvas && this.slice) {
      const sr = this.sliceCanvas.getBoundingClientRect();
      nextSliceVisible = sr.width > 0 && sr.height > 0;
      spw = Math.max(1, Math.round(sr.width * nextDpr));
      sph = Math.max(1, Math.round(sr.height * nextDpr));
      sliceChanged =
        dprChanged ||
        nextSliceVisible !== this.sliceVisible ||
        this.sliceCanvas.width !== spw ||
        this.sliceCanvas.height !== sph;
    }

    let overviewChanged = false;
    let opw = 1;
    let oph = 1;
    if (this.overviewCanvas && this.overviewStrip) {
      const or = this.overviewCanvas.getBoundingClientRect();
      opw = Math.max(1, Math.round(or.width * nextDpr));
      oph = Math.max(1, Math.round(or.height * nextDpr));
      overviewChanged = dprChanged || this.overviewCanvas.width !== opw || this.overviewCanvas.height !== oph;
    }

    if (!mainChanged && !sliceChanged && !overviewChanged && this.hasRenderedOnce && !this._dirty) {
      return;
    }

    this.dpr = nextDpr;
    this.cssWidth = nextCssW;
    this.cssHeight = nextCssH;

    if (this.glCanvas.width !== pw || this.glCanvas.height !== ph) {
      this.glCanvas.width = pw;
      this.glCanvas.height = ph;
    }
    this.overlay.resize(pw, ph);

    if (this.sliceCanvas && this.slice) {
      this.sliceVisible = nextSliceVisible;
      if (!this.sliceVisible) {
        this.tileManager.clearPlayheadPrefetch();
        this.slice.resetSmoothing();
      }
      this.slice.resize(spw, sph);
    }
    if (this.overviewCanvas && this.overviewStrip) {
      this.overviewStrip.resize(opw, oph);
    }

    // Mutating canvas width/height inside ResizeObserver synchronously clears the WebGL2 & 2D
    // backing stores right before the browser's Paint step. Redraw synchronously in the same
    // frame instead of deferring to the next rAF so window resizing never flashes blank frames.
    this.glDirty = true;
    this.overlay.invalidateStatic();
    this.slice?.invalidateBg();
    this.overviewStrip?.invalidateBackground();

    const now = performance.now();
    this.clock.advance(now, this.doc?.durationSec ?? 0);
    this._dirty = false;
    this.hasRenderedOnce = true;
    this.renderFrame(now);
    this.webgl.flush();

    if (this.clock.isPlaying || this.tileManager.stats.inflightCount > 0 || this.rtaFeed.hasPendingWork) {
      this.ensureLoopRunning();
    }
  }

  setOverviewCanvas(canvas: HTMLCanvasElement | null): void {
    if (this.overviewCanvas === canvas) return;
    if (this.overviewCanvas && this.overviewWheelHandler) {
      this.overviewCanvas.removeEventListener("wheel", this.overviewWheelHandler);
      this.overviewWheelHandler = null;
    }
    this.overviewCanvas = canvas;
    this.overviewStrip = canvas ? new OverviewStripLayer(canvas) : null;
    if (canvas && this.overviewStrip) {
      const or = canvas.getBoundingClientRect();
      this.overviewStrip.resize(
        Math.max(1, Math.round(or.width * this.dpr)),
        Math.max(1, Math.round(or.height * this.dpr)),
      );
      this.overviewWheelHandler = (ev: WheelEvent) => {
        if (!this.doc) return;
        ev.preventDefault();
        this.handleOverviewWheel(ev.clientX, ev.deltaY, ev.shiftKey);
      };
      canvas.addEventListener("wheel", this.overviewWheelHandler, { passive: false });
    }
    this.dirty = true;
  }

  private handleOverviewWheel(clientX: number, deltaY: number, shiftKey: boolean): void {
    if (!this.overviewCanvas || !this.doc) return;
    const vp = this.viewport;
    if (shiftKey) {
      const span = this.vpAnim.getTargetTimeSpan(vp);
      const delta = (deltaY > 0 ? 1 : -1) * span * 0.14;
      this.handleSmoothPanTime(delta);
      return;
    }

    const rect = this.overviewCanvas.getBoundingClientRect();
    const plot = this.getPlotRect();
    const mx = clientX - rect.left - plot.x;
    const factor = deltaY > 0 ? 1.28 : 1 / 1.28;
    const centerT = 0.5 * (vp.tStart + vp.tEnd);

    if (mx >= 0 && mx <= plot.w) {
      const hoverT = (mx / Math.max(1, plot.w)) * vp.durationSec;
      if (hoverT >= vp.tStart && hoverT <= vp.tEnd) {
        this.handleSmoothZoomTime(factor, hoverT, false);
        return;
      }
      if (factor < 1) {
        // Zooming in while pointing outside current amber box: smoothly focus onto pointed region
        const baseSpan = this.vpAnim.getTargetTimeSpan(vp);
        const newSpan = Math.min(vp.durationSec, Math.max(vp.minTimeSpanSec, baseSpan * factor));
        const nextStart = Math.max(0, Math.min(vp.durationSec - newSpan, hoverT - newSpan * 0.5));
        const nextEnd = nextStart + newSpan;
        const ph = this.clock.playheadSec;
        if (this.followConfig.enabled && (ph < nextStart - 1e-4 || ph > nextEnd + 1e-4)) {
          this.yieldFollow();
        }
        this.vpAnim.animateTimeTo(vp, nextStart, nextEnd, 0.036);
        this.lastAnimNow = performance.now();
        this.invalidateTimeViewport();
        return;
      }
    }
    this.handleSmoothZoomTime(factor, centerT, false);
  }

  isTimeZoomed(): boolean {
    return this.doc !== null && this.viewport.tEnd - this.viewport.tStart < this.viewport.durationSec * 0.995;
  }

  panOverviewToClientX(clientX: number): boolean {
    if (!this.overviewCanvas || !this.doc) return false;
    const rect = this.overviewCanvas.getBoundingClientRect();
    const plot = this.getPlotRect();
    const mx = clientX - rect.left - plot.x;
    if (mx < -12 || mx > plot.w + 12) return false;
    const frac = Math.min(1, Math.max(0, mx / Math.max(1, plot.w)));
    const centerT = frac * this.viewport.durationSec;
    const span = this.viewport.tEnd - this.viewport.tStart;
    this.viewport.tStart = centerT - span * 0.5;
    this.viewport.tEnd = centerT + span * 0.5;
    this.viewport.clamp();
    this.vpAnim.cancelTime();
    this.yieldFollow();
    this.invalidateTimeViewport();
    return true;
  }

  hitTestOverview(clientX: number): { timeSec: number; isClip: boolean } | null {
    if (!this.overviewStrip || !this.doc) return null;
    return this.overviewStrip.hitTest(clientX, this.getPlotRect(), this.viewport, this.metrics);
  }

  isSliceFrozen(viewMode?: SliceViewMode): boolean {
    return this.slice?.isFrozen(viewMode ?? this.params.sliceViewMode) ?? false;
  }

  toggleSliceFreeze(): boolean {
    if (!this.slice || !this.doc) return false;
    const frozen = this.slice.toggleFreeze(this.metrics, this.viewport.nyquistHz, this.params.sliceViewMode);
    this.dirty = true;
    return frozen;
  }

  focusTimePoint(timeSec: number, defaultHalfSpanSec = 0.45): void {
    if (!this.doc) return;
    const dur = this.viewport.durationSec;
    const currentSpan = Math.max(this.viewport.minTimeSpanSec, this.viewport.tEnd - this.viewport.tStart);
    const isFullOverview = currentSpan >= dur * 0.98;
    const span = isFullOverview
      ? Math.min(dur, Math.max(this.viewport.minTimeSpanSec, defaultHalfSpanSec * 2))
      : Math.min(dur, currentSpan);
    let t0 = timeSec - span * 0.5;
    let t1 = timeSec + span * 0.5;
    if (t0 < 0) {
      t1 -= t0;
      t0 = 0;
    }
    if (t1 > dur) {
      t0 = Math.max(0, t0 - (t1 - dur));
      t1 = dur;
    }
    this.clock.playheadSec = timeSec;
    this.vpAnim.animateTimeTo(this.viewport, t0, t1);
    this.lastAnimNow = performance.now();
    this.invalidateTimeViewport();
  }

  setRtaFetcher(fetcher: RtaFetcher | null): void {
    this.rtaFeed.setFetcher(fetcher);
    if (fetcher) {
      this.tileManager.clearPlayheadPrefetch();
    }
    this.dirty = true;
  }

  private isWaveformView(): boolean {
    return this.mainViewMode !== "spectrogram";
  }

  setWaveformFetcher(fetcher: WaveformFetcher | null): void {
    this.waveFetcher = fetcher;
    this.waveLastFetchKey = "";
    if (this.isWaveformView() && this.doc) {
      this.scheduleWaveformFetch(true);
    }
  }

  getMainViewMode(): MainViewMode {
    return this.mainViewMode;
  }

  getWaveAmpMax(): number {
    return this.waveAmpMax;
  }

  private computeMinTimeSpanSec(): number {
    if (!this.isWaveformView()) return 0.02;
    const sr = Math.max(1000, this.doc?.sampleRate ?? 48000);
    // Zoom down to ~32 visible PCM samples regardless of sample rate (48 kHz -> 0.67 ms,
    // 192 kHz -> 0.17 ms, 384 kHz -> 0.083 ms) so high-sample-rate audio always reaches
    // individual sample dots & 4x Lanczos inter-sample curves cleanly.
    return Math.max(2e-5, 32 / sr);
  }

  setMainViewMode(mode: MainViewMode): void {
    if (this.mainViewMode === mode) return;
    const wasWave = this.isWaveformView();
    const isWave = mode !== "spectrogram";
    this.mainViewMode = mode;
    this.input.cancelActiveDrag();
    this.viewport.minTimeSpanSec = this.computeMinTimeSpanSec();
    this.viewport.clamp();

    if (isWave) {
      if (!wasWave && !this.waveAmpUserAdjusted) {
        const defAmp = this.computeDefaultWaveAmp();
        this.waveAmpMax = defAmp;
        this.waveAmpTarget = defAmp;
        this.waveAmpAnimActive = false;
      }
      if (!wasWave || !this.waveFrame) {
        this.scheduleWaveformFetch(true);
      }
    } else {
      this.cancelWaveformFetch();
      this.waveAmpAnimActive = false;
    }

    this.crosshairDirty = true;
    this.emitDiagnosticsNow();
    this.invalidateViewport();
  }

  private isWaveformViewportCovered(): boolean {
    const f = this.waveFrame;
    if (!f || !this.doc || this.waveFrameDocId !== this.doc.docId) return false;
    if (this.waveFrameChannelMode !== this.params.channelMode) return false;
    const span = Math.max(1e-6, this.viewport.tEnd - this.viewport.tStart);
    const tol = Math.min(1e-4, span * 0.02);
    return f.startSec <= this.viewport.tStart + tol && f.endSec >= this.viewport.tEnd - tol;
  }

  private computeStageTransitioning(tileTransitioning: boolean): boolean {
    if (this.isWaveformView()) {
      return this.waveInflight && !this.isWaveformViewportCovered();
    }
    return tileTransitioning;
  }

  private emitDiagnosticsNow(): void {
    const st = this.tileManager.stats;
    this.diagOut.cachedTiles = st.cachedTiles;
    this.diagOut.vramMb = st.vramMb;
    this.diagOut.inflightCount = this.isWaveformView() ? (this.waveInflight ? 1 : 0) : st.inflightCount;
    this.diagOut.isTransitioning = this.computeStageTransitioning(st.isTransitioning);
    this.callbacks.onDiagnostics?.(this.diagOut);
  }

  private computeDefaultWaveAmp(): number {
    const isFloat = Boolean(this.metrics?.isFloatPcm ?? this.doc?.isFloatPcm);
    const peakDb = this.metrics?.samplePeakDbfs ?? this.metrics?.truePeakDbfs ?? null;
    return computeDefaultWaveAmpMax(isFloat, peakDb);
  }

  private cancelWaveformFetch(): void {
    this.waveAbort?.abort();
    this.waveAbort = null;
    this.waveOverviewAbort?.abort();
    this.waveOverviewAbort = null;
    this.waveInflight = false;
    this.wavePendingRefetch = false;
  }

  private ensureWaveformOverview(): void {
    if (this.destroyed || !this.doc || !this.waveFetcher) return;
    const docId = this.doc.docId;
    const ch = this.params.channelMode;
    const ovKey = `${docId}|${ch}`;
    if (this.waveOverviewKey === ovKey && this.waveOverviewFrame) return;
    this.waveOverviewKey = ovKey;
    this.waveOverviewAbort?.abort();
    const ac = new AbortController();
    this.waveOverviewAbort = ac;
    const dur = this.viewport.durationSec;
    void this.waveFetcher(docId, 0, dur, 8192, ch, ac.signal)
      .then((frame) => {
        if (ac.signal.aborted || this.destroyed || this.doc?.docId !== docId) return;
        if (frame) {
          this.waveOverviewFrame = frame;
          if (!this.waveFrame || this.waveFrameDocId !== docId) {
            this.waveFrame = frame;
            this.waveFrameDocId = docId;
            this.waveFrameChannelMode = ch;
          }
          this.dirty = true;
        }
      })
      .catch(() => {});
  }

  private getWaveFetchWindow(): WaveFetchWindow {
    const plot = this.getPlotRect();
    const effDpr = Math.min(this.dpr, 2);
    const plotPxW = Math.max(1, plot.w * effDpr);
    return computeWaveFetchWindow({
      tStart: this.viewport.tStart,
      tEnd: this.viewport.tEnd,
      durationSec: this.viewport.durationSec,
      sampleRate: this.doc?.sampleRate ?? 48000,
      plotPxW,
      playing: this.clock.isPlaying,
      pageFollow: this.followConfig.enabled && this.followConfig.mode === "page",
    });
  }

  private scheduleWaveformFetch(immediate = false): void {
    if (this.destroyed || !this.isWaveformView() || !this.doc || !this.waveFetcher) {
      return;
    }
    const docId = this.doc.docId;
    const {
      t0: reqT0,
      t1: reqT1,
      cols,
      visSamples,
      span,
      rightPad,
      plotPxW,
      dur,
    } = this.getWaveFetchWindow();
    const ch = this.params.channelMode;

    // Skip refetch when current frame already covers [tStart, tEnd] (plus forward playback
    // lookahead margin) at matching or finer power-of-2 bucket resolution. Comparing against the
    // exact `expectedBin` C++ would return guarantees zero perpetual refetch / strip-rebake storms
    // at any zoom level or HiDPI monitor width (e.g. 2.8K / 4K).
    if (!immediate && this.waveFrame && this.waveFrameDocId === docId && this.waveFrameChannelMode === ch) {
      const f = this.waveFrame;
      const fSpan = Math.max(1e-9, f.endSec - f.startSec);
      const coverTol = Math.min(1e-4, span * 0.02);
      const lookaheadSec = computeWaveLookaheadSec({
        playing: this.clock.isPlaying,
        pageFollow: this.followConfig.enabled && this.followConfig.mode === "page",
        visSamples,
        span,
        rightPad,
      });
      const needEnd = Math.min(dur, this.viewport.tEnd + lookaheadSec);
      const covers = f.startSec <= this.viewport.tStart + coverTol && f.endSec >= needEnd - coverTol;
      const pxPerBucket = (plotPxW * (fSpan / Math.max(1, f.count))) / Math.max(1e-9, span);
      const wantsRaw = visSamples <= WAVE_RAW_ENTRY_SAMPLES && f.mode !== "raw";
      const sr = Math.max(1, this.doc.sampleRate);
      const curBin = Math.max(1, Math.round((fSpan / Math.max(1, f.count)) * sr));
      const expectedBin = computeExpectedWaveBin(reqT0, reqT1, sr, cols);
      const resolutionOk = curBin <= expectedBin && pxPerBucket >= 0.25;
      if (covers && !wantsRaw && (f.mode === "raw" || resolutionOk)) {
        if (!this.waveInflight) {
          this.ensureWaveformOverview();
        }
        return;
      }
    }

    const key = `${docId}|${ch}|${reqT0.toFixed(7)}|${reqT1.toFixed(7)}|${cols}`;
    if (!immediate && key === this.waveLastFetchKey) return;

    // Single-flight coalescing: NEVER abort an in-flight fetch for the same doc/channel during
    // continuous 240 fps zoom animation (aborting every 16 ms starves every response until the
    // animation finishes!). Instead let the in-flight request land (~2–4 ms via C++ mipmap)
    // and immediately chain a fresh request for the latest viewport if `wavePendingRefetch` is set.
    if (this.waveInflight) {
      if (immediate && (this.waveFrameDocId !== docId || this.waveFrameChannelMode !== ch)) {
        this.waveAbort?.abort();
        this.waveAbort = null;
        this.waveInflight = false;
        this.wavePendingRefetch = false;
      } else {
        this.wavePendingRefetch = true;
        return;
      }
    }

    this.dispatchWaveformFetch(docId, ch);
  }

  private dispatchWaveformFetch(docId: string, ch: ChannelMode): void {
    if (this.destroyed || !this.isWaveformView() || !this.doc || this.doc.docId !== docId) {
      return;
    }
    const fetcher = this.waveFetcher;
    if (!fetcher) return;

    const { t0, t1, cols: liveCols } = this.getWaveFetchWindow();

    const ac = new AbortController();
    this.waveAbort = ac;
    this.waveInflight = true;
    this.wavePendingRefetch = false;
    this.waveLastFetchKey = `${docId}|${ch}|${t0.toFixed(7)}|${t1.toFixed(7)}|${liveCols}`;
    if (!this.isWaveformViewportCovered()) {
      this.emitDiagnosticsNow();
    }

    void fetcher(docId, t0, t1, liveCols, ch, ac.signal)
      .then((frame) => {
        if (ac.signal.aborted || this.destroyed) return;
        this.waveInflight = false;
        if (this.doc?.docId !== docId) return;
        if (frame) {
          this.waveFrame = frame;
          this.waveFrameDocId = docId;
          this.waveFrameChannelMode = ch;
          if (
            frame.mode === "envelope" &&
            frame.startSec <= 1e-4 &&
            frame.endSec >= this.viewport.durationSec - 1e-4
          ) {
            this.waveOverviewFrame = frame;
            this.waveOverviewKey = `${docId}|${ch}`;
          }
          this.crosshairDirty = true;
          this.dirty = true;
        }
        if (this.wavePendingRefetch && this.isWaveformView()) {
          this.wavePendingRefetch = false;
          this.scheduleWaveformFetch(false);
        } else if (this.isWaveformView()) {
          // Fetch full-song overview backdrop after live slot finishes so host latest_wave_seq
          // never drops the overview request behind a concurrent live viewport fetch.
          this.ensureWaveformOverview();
        }
        this.emitDiagnosticsNow();
      })
      .catch(() => {
        if (!ac.signal.aborted) {
          this.waveInflight = false;
          if (this.wavePendingRefetch && this.isWaveformView()) {
            this.wavePendingRefetch = false;
            this.scheduleWaveformFetch(false);
          }
          this.emitDiagnosticsNow();
        }
      });
  }

  private zoomWaveAmp(factor: number): void {
    const base = this.waveAmpAnimActive ? this.waveAmpTarget : this.waveAmpMax;
    const next = Math.max(WAVE_AMP_MIN, Math.min(WAVE_AMP_MAX, base * factor));
    this.waveAmpUserAdjusted = true;
    this.animateWaveAmpTo(next);
  }

  private animateWaveAmpTo(target: number): void {
    const clamped = Math.max(WAVE_AMP_MIN, Math.min(WAVE_AMP_MAX, target));
    if (!this.smoothAnimations) {
      this.waveAmpMax = clamped;
      this.waveAmpTarget = clamped;
      this.waveAmpAnimActive = false;
      this.dirty = true;
      return;
    }
    this.waveAmpTarget = clamped;
    this.waveAmpAnimActive =
      Math.abs(Math.log(clamped) - Math.log(Math.max(WAVE_AMP_MIN, this.waveAmpMax))) > 0.002;
    this.lastAnimNow = performance.now();
    this.dirty = true;
  }

  clearDocument(): void {
    this.input.cancelActiveDrag();
    this.sliceInteraction.reset();
    this.vpAnim.cancelAll();
    this.followCatchup = false;
    this.followWheelHoldUntil = 0;
    this.doc = null;
    this.metrics = null;
    this.selectionMetrics = null;
    this.cancelWaveformFetch();
    this.waveFrame = null;
    this.waveFrameDocId = "";
    this.waveOverviewFrame = null;
    this.waveOverviewKey = "";
    this.waveLastFetchKey = "";
    this.waveAmpUserAdjusted = false;
    this.waveAmpMax = WAVE_AMP_DEFAULT;
    this.waveAmpTarget = WAVE_AMP_DEFAULT;
    this.waveAmpAnimActive = false;
    this.rtaFeed.reset();
    this.clock.reset();
    this.activeSelection = null;
    this.bandpassRange = null;
    this.pinnedHarmonicHz = null;
    this.pinnedHarmonicSnapped = false;
    this.pointerPlotX = -1;
    this.pointerPlotY = -1;
    this.crosshairDirty = false;
    this.crosshairPendingEmit = false;
    this.crosshair.active = false;
    this.slice?.clearFrozen();
    this.slice?.clearSliceHover();
    this.slice?.resetSmoothing();
    this.tileManager.setDocument("", 0, []);
    this.overviewStrip?.invalidateBackground();
    this.invalidateAll();
    if (!this.destroyed) {
      this._dirty = false;
      this.renderFrame(performance.now());
      this.webgl.flush();
    }
  }

  setDocument(meta: AudioDocumentMeta): void {
    this.input.cancelActiveDrag();
    this.sliceInteraction.reset();
    this.vpAnim.cancelAll();
    this.doc = meta;
    this.metrics = null;
    this.selectionMetrics = null;
    this.cancelWaveformFetch();
    this.waveFrame = null;
    this.waveFrameDocId = "";
    this.waveOverviewFrame = null;
    this.waveOverviewKey = "";
    this.waveLastFetchKey = "";
    this.waveAmpUserAdjusted = false;
    this.waveAmpMax = WAVE_AMP_DEFAULT;
    this.waveAmpTarget = WAVE_AMP_DEFAULT;
    this.waveAmpAnimActive = false;
    this.rtaFeed.reset();
    this.viewport.minTimeSpanSec = this.computeMinTimeSpanSec();
    this.viewport.setBounds(meta.durationSec, meta.sampleRate);
    this.clock.reset();
    this.activeSelection = null;
    this.bandpassRange = null;
    this.pinnedHarmonicHz = null;
    this.pinnedHarmonicSnapped = false;
    this.pointerPlotX = -1;
    this.pointerPlotY = -1;
    this.crosshair.active = false;
    this.slice?.clearFrozen();
    this.slice?.clearSliceHover();
    this.slice?.resetSmoothing();
    this.tileManager.setDocument(meta.docId, meta.initialGenerationId, meta.lodLevels);
    if (this.isWaveformView()) {
      this.scheduleWaveformFetch(true);
    }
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
    if (!this.waveAmpUserAdjusted) {
      const defAmp = this.computeDefaultWaveAmp();
      this.waveAmpMax = defAmp;
      this.waveAmpTarget = defAmp;
      this.waveAmpAnimActive = false;
    }
    this.slice?.invalidateBg();
    this.dirty = true;
  }

  setSelectionMetrics(metrics: SelectionMetrics | null): void {
    if (metrics && (!this.doc || this.doc.docId !== metrics.docId)) return;
    this.selectionMetrics = metrics;
    this.slice?.invalidateBg();
    this.dirty = true;
  }

  setPlaybackAnchor(anchor: PlaybackClockAnchor): void {
    if (!this.doc || anchor.docId !== this.doc.docId) return;
    const wasPlaying = this.clock.isPlaying;
    const result = this.clock.setAnchor(anchor, this.doc.durationSec, performance.now());
    if (result === "ignored") return;
    if (result === "updated") {
      if (anchor.playing && this.sliceVisible && !this.rtaFeed.hasFetcher) {
        this.tileManager.prefetchPlayheadTile(this.clock.playheadSec);
      } else {
        this.tileManager.clearPlayheadPrefetch();
      }
      // When playback starts (e.g. pressing Space while paused on Page 1), immediately prefetch
      // the forward page lookahead before the playhead reaches the 98.5% page-turn trigger.
      if (anchor.playing && !wasPlaying && this.isWaveformView()) {
        this.scheduleWaveformFetch(false);
      }
    }
    this.dirty = true;
  }

  setLoopEnabled(enabled: boolean): void {
    this.clock.setLoopEnabled(enabled);
    this.dirty = true;
  }

  setSmoothAnimations(enabled: boolean): void {
    this.smoothAnimations = enabled;
    this.vpAnim.setEnabled(enabled);
  }

  setComputeBackend(kind: ComputeBackendKind): void {
    // On hardware Vulkan GPUs tiles recompute in a few ms, so use a leaner frontend cache budget
    // to keep total WebView2 RAM compact without sacrificing scroll smoothness.
    const budgetMb = kind === "vulkan_discrete" ? 256 : kind === "vulkan_integrated" ? 320 : 512;
    this.tileManager.setBudgetBytes(budgetMb * 1024 * 1024);
  }

  private handleSmoothPanTime(deltaSec: number): void {
    if (!this.doc) return;
    this.yieldFollow();
    if (this.vpAnim.panTimeBy(this.viewport, deltaSec)) {
      this.lastAnimNow = performance.now();
      this.invalidateTimeViewport();
    }
  }

  setFollowConfig(config: FollowConfig): void {
    const next: FollowConfig = {
      enabled: config.enabled,
      mode: config.mode,
      lockRatio: clampFollowLockRatio(config.lockRatio),
    };
    const changed =
      next.enabled !== this.followConfig.enabled ||
      next.mode !== this.followConfig.mode ||
      Math.abs(next.lockRatio - this.followConfig.lockRatio) > 1e-4;
    this.followConfig = next;
    if (next.enabled && changed) {
      if (this.vpAnim.isTimeBoundsActive) {
        this.vpAnim.cancelTime();
      }
      this.followCatchup = true;
      this.followWheelHoldUntil = 0;
      this.lastFollowNow = performance.now();
      if (this.isWaveformView() && this.clock.isPlaying) {
        this.scheduleWaveformFetch(false);
      }
      this.dirty = true;
      this.ensureLoopRunning();
    } else if (!next.enabled) {
      this.followCatchup = false;
      this.followWheelHoldUntil = 0;
    }
  }

  private isSmoothLockEngaged(): boolean {
    if (!this.doc || !this.followConfig.enabled || this.followConfig.mode !== "lock") return false;
    if (!this.clock.isPlaying) return false;
    const loopRange = this.clock.loopRange;
    if (
      loopRange &&
      loopRange[1] > loopRange[0] &&
      loopRange[0] >= this.viewport.tStart - 1e-4 &&
      loopRange[1] <= this.viewport.tEnd + 1e-4
    ) {
      return false;
    }
    return true;
  }

  private yieldFollow(): void {
    if (!this.followConfig.enabled) return;
    this.followConfig = { ...this.followConfig, enabled: false };
    this.followCatchup = false;
    this.followWheelHoldUntil = 0;
    this.callbacks.onFollowYield?.();
  }

  private handleSmoothZoomTime(factor: number, anchorSec: number, lockPlayhead: boolean): void {
    if (!this.doc) return;
    let effectiveAnchor = anchorSec;
    let effectiveLock = lockPlayhead;
    let effectiveLockRatio: number | undefined = lockPlayhead ? this.followConfig.lockRatio : undefined;
    let forceLockRatio = false;

    if (!lockPlayhead && this.followConfig.enabled) {
      const minSpan = this.viewport.minTimeSpanSec;
      const curSpan = Math.max(minSpan, this.viewport.tEnd - this.viewport.tStart);
      const baseSpan = this.vpAnim.getTargetTimeSpan(this.viewport);
      const nextSpan = Math.min(this.viewport.durationSec, Math.max(minSpan, baseSpan * factor));
      const ratio = (anchorSec - this.viewport.tStart) / Math.max(1e-9, curSpan);
      const nextStart = Math.max(
        0,
        Math.min(this.viewport.durationSec - nextSpan, anchorSec - ratio * nextSpan),
      );
      const nextEnd = nextStart + nextSpan;
      const ph = this.clock.playheadSec;
      const playheadOutOfView = ph < nextStart - 1e-4 || ph > nextEnd + 1e-4;
      if (playheadOutOfView) {
        if (this.followConfig.mode === "page" && this.clock.isPlaying) {
          // In active Page Follow mode, zooming the time axis should never kill follow:
          // align the newly zoomed page to the live playhead (8% leading margin) and keep tracking.
          effectiveAnchor = ph;
          effectiveLock = true;
          effectiveLockRatio = 0.08;
          forceLockRatio = true;
          this.followWheelHoldUntil = 0;
          this.followCatchup = false;
          this.lastFollowNow = performance.now();
        } else {
          this.yieldFollow();
        }
      } else if (this.followConfig.mode !== "page") {
        this.followWheelHoldUntil = performance.now() + 140;
        this.followCatchup = true;
        this.lastFollowNow = performance.now();
      }
    } else if (lockPlayhead) {
      this.followWheelHoldUntil = 0;
      this.followCatchup = false;
      this.lastFollowNow = performance.now();
    }
    this.vpAnim.zoomTime(
      this.viewport,
      factor,
      effectiveAnchor,
      effectiveLock,
      effectiveLockRatio,
      forceLockRatio,
    );
    this.lastAnimNow = performance.now();
    this.invalidateTimeViewport();
  }

  private handleSmoothZoomFreq(factor: number, anchorHz: number, forceFreqAxis = false): void {
    if (!this.doc) return;
    if (this.isWaveformView() && !forceFreqAxis) {
      this.zoomWaveAmp(factor);
      return;
    }
    this.vpAnim.zoomFreq(this.viewport, factor, anchorHz);
    this.lastAnimNow = performance.now();
    this.invalidateViewport();
  }

  private handleDirectZoomTime(factor: number, anchorSec: number, lockPlayhead: boolean): void {
    if (!this.doc) return;
    this.vpAnim.cancelTime();
    let effectiveAnchor = anchorSec;
    if (!lockPlayhead && this.followConfig.enabled) {
      const minSpan = this.viewport.minTimeSpanSec;
      const curSpan = Math.max(minSpan, this.viewport.tEnd - this.viewport.tStart);
      const nextSpan = Math.min(this.viewport.durationSec, Math.max(minSpan, curSpan * factor));
      const ratio = (anchorSec - this.viewport.tStart) / Math.max(1e-9, curSpan);
      const nextStart = Math.max(
        0,
        Math.min(this.viewport.durationSec - nextSpan, anchorSec - ratio * nextSpan),
      );
      const nextEnd = nextStart + nextSpan;
      const ph = this.clock.playheadSec;
      const playheadOutOfView = ph < nextStart - 1e-4 || ph > nextEnd + 1e-4;
      if (playheadOutOfView) {
        if (this.followConfig.mode === "page" && this.clock.isPlaying) {
          const alignedStart = Math.max(
            0,
            Math.min(this.viewport.durationSec - nextSpan, ph - nextSpan * 0.08),
          );
          this.viewport.tStart = alignedStart;
          this.viewport.tEnd = alignedStart + nextSpan;
          this.viewport.clamp();
          this.followWheelHoldUntil = 0;
          this.followCatchup = false;
          this.lastFollowNow = performance.now();
          this.invalidateTimeViewport();
          return;
        }
        this.yieldFollow();
      } else if (this.followConfig.mode !== "page") {
        this.followWheelHoldUntil = performance.now() + 140;
        this.followCatchup = true;
        this.lastFollowNow = performance.now();
      }
    } else if (lockPlayhead) {
      const minSpan = this.viewport.minTimeSpanSec;
      const curSpan = Math.max(minSpan, this.viewport.tEnd - this.viewport.tStart);
      const nextSpan = Math.min(this.viewport.durationSec, Math.max(minSpan, curSpan * factor));
      const lockedStart = Math.max(
        0,
        Math.min(
          this.viewport.durationSec - nextSpan,
          effectiveAnchor - this.followConfig.lockRatio * nextSpan,
        ),
      );
      this.viewport.tStart = lockedStart;
      this.viewport.tEnd = lockedStart + nextSpan;
      this.viewport.clamp();
      this.followWheelHoldUntil = 0;
      this.followCatchup = false;
      this.lastFollowNow = performance.now();
      this.invalidateTimeViewport();
      return;
    }
    this.viewport.zoomTime(factor, effectiveAnchor);
    this.invalidateTimeViewport();
  }

  private handleDirectZoomFreq(factor: number, anchorHz: number, forceFreqAxis = false): void {
    if (!this.doc) return;
    if (this.isWaveformView() && !forceFreqAxis) {
      const next = Math.max(WAVE_AMP_MIN, Math.min(WAVE_AMP_MAX, this.waveAmpMax * factor));
      this.waveAmpUserAdjusted = true;
      this.waveAmpMax = next;
      this.waveAmpTarget = next;
      this.waveAmpAnimActive = false;
      this.dirty = true;
      return;
    }
    this.vpAnim.cancelFreq();
    this.viewport.zoomFreq(factor, anchorHz);
    this.invalidateViewport();
  }

  private handleSmoothBoxZoom(t0: number, t1: number, fLo: number, fHi: number): void {
    if (!this.doc) return;
    if (this.followConfig.enabled) {
      const ph = this.clock.playheadSec;
      if (ph < t0 - 1e-4 || ph > t1 + 1e-4) {
        this.yieldFollow();
      } else {
        this.followCatchup = true;
        this.lastFollowNow = performance.now();
      }
    }
    this.vpAnim.animateTimeTo(this.viewport, t0, t1);
    if (!this.isWaveformView()) {
      this.vpAnim.animateFreqTo(this.viewport, fLo, fHi);
    }
    this.lastAnimNow = performance.now();
    this.invalidateViewport();
  }

  private handleInputViewportChanged(kind?: ViewportChangeKind): void {
    if (kind === "pan_both") {
      this.vpAnim.cancelAll();
      this.yieldFollow();
      this.invalidateViewport();
      return;
    }
    if (kind === "pan_time") {
      this.vpAnim.cancelTime();
      this.yieldFollow();
      this.invalidateTimeViewport();
      return;
    }
    if (kind === "freq_only") {
      this.vpAnim.cancelFreq();
      this.invalidateViewport();
      return;
    }
    this.invalidateViewport();
  }

  setLoopRange(range: [number, number] | null): void {
    this.clock.setLoopRange(range);
    if (!range) this.activeSelection = null;
    this.dirty = true;
  }

  setBandpassRange(range: [number, number] | null): void {
    this.bandpassRange = range;
    this.dirty = true;
  }

  setActiveSelection(box: SelectionBox | null): void {
    this.activeSelection = box;
    this.clock.setLoopRange(box ? [box.t0, box.t1] : null);
    this.bandpassRange = box && box.hasFreqBand ? [box.f0, box.f1] : null;
    this.dirty = true;
  }

  cancelActiveDrag(): boolean {
    return this.input.cancelActiveDrag();
  }

  getActiveSampleTime(): number {
    return !this.clock.isPlaying && this.crosshair.active ? this.crosshair.timeSec : this.clock.playheadSec;
  }

  getPlayheadTime(): number {
    return this.clock.playheadSec;
  }

  setPlayheadTime(timeSec: number): void {
    if (!this.doc) return;
    this.clock.holdAt(timeSec, performance.now(), this.viewport.durationSec);
    if (this.followConfig.enabled) {
      this.followCatchup = true;
      this.followWheelHoldUntil = 0;
      this.lastFollowNow = performance.now();
    }
    this.dirty = true;
  }

  updateParams(patch: Partial<ToneMapParams>): void {
    const prevMap = this.params.colormap;
    const prevScale = this.params.freqScale;
    const prevChannel = this.params.channelMode;
    this.params = { ...this.params, ...patch };
    if (patch.showHarmonics === false) {
      this.pinnedHarmonicHz = null;
      this.pinnedHarmonicSnapped = false;
    }
    if (this.params.colormap !== prevMap) this.webgl.uploadColormapLut(this.params.colormap);
    if (this.params.freqScale !== prevScale) {
      this.vpAnim.cancelFreq();
      this.viewport.setFreqScale(this.params.freqScale);
    }
    if (patch.sliceTilt !== undefined) this.slice?.setTilt(patch.sliceTilt);
    if (this.params.channelMode !== prevChannel && this.isWaveformView() && this.doc) {
      this.scheduleWaveformFetch(true);
    }
    this.invalidateAll();
  }

  togglePinHarmonic(explicitHz?: number): number | null {
    if (!this.doc) return null;
    const useSnap = this.params.harmonicSnap;
    if (explicitHz !== undefined && Number.isFinite(explicitHz) && explicitHz >= 20) {
      const target = useSnap ? snapFreqToSemitone(explicitHz) : explicitHz;
      if (
        this.pinnedHarmonicHz !== null &&
        Math.abs(this.pinnedHarmonicHz - target) / Math.max(target, 1) < 0.005
      ) {
        this.pinnedHarmonicHz = null;
        this.pinnedHarmonicSnapped = false;
      } else {
        this.pinnedHarmonicHz = target;
        this.pinnedHarmonicSnapped = useSnap;
      }
      this.dirty = true;
      return this.pinnedHarmonicHz;
    }
    if (this.crosshair.active && this.crosshair.freqHz >= 20) {
      const target = useSnap ? snapFreqToSemitone(this.crosshair.freqHz) : this.crosshair.freqHz;
      if (
        this.pinnedHarmonicHz !== null &&
        Math.abs(this.pinnedHarmonicHz - target) / Math.max(target, 1) < 0.005
      ) {
        this.pinnedHarmonicHz = null;
        this.pinnedHarmonicSnapped = false;
      } else {
        this.pinnedHarmonicHz = target;
        this.pinnedHarmonicSnapped = useSnap;
      }
      this.dirty = true;
      return this.pinnedHarmonicHz;
    }
    if (this.pinnedHarmonicHz !== null) {
      this.pinnedHarmonicHz = null;
      this.pinnedHarmonicSnapped = false;
      this.dirty = true;
    }
    return null;
  }

  clearPinnedHarmonic(): boolean {
    if (this.pinnedHarmonicHz === null) return false;
    this.pinnedHarmonicHz = null;
    this.pinnedHarmonicSnapped = false;
    this.dirty = true;
    return true;
  }

  setSliceHover(cssX: number, cssY: number): void {
    if (!this.slice) return;
    this.slice.setSliceHover(cssX, cssY);
    this.dirty = true;
  }

  clearSliceHover(): void {
    if (!this.slice) return;
    this.slice.clearSliceHover();
    this.dirty = true;
  }

  resetZoom(): void {
    if (!this.doc) return;
    const minF = this.viewport.freqScale === "log" ? 20 : 0;
    this.vpAnim.animateTimeTo(this.viewport, 0, this.viewport.durationSec);
    if (this.isWaveformView()) {
      this.waveAmpUserAdjusted = false;
      this.animateWaveAmpTo(this.computeDefaultWaveAmp());
    } else {
      this.vpAnim.animateFreqTo(this.viewport, minF, this.viewport.nyquistHz);
    }
    this.lastAnimNow = performance.now();
    this.invalidateViewport();
  }

  private resetTimeZoom(): void {
    if (!this.doc) return;
    this.vpAnim.animateTimeTo(this.viewport, 0, this.viewport.durationSec);
    this.lastAnimNow = performance.now();
    this.invalidateTimeViewport();
  }

  resetFreqZoom(forceFreqAxis = false): void {
    if (!this.doc) return;
    if (this.isWaveformView() && !forceFreqAxis) {
      this.waveAmpUserAdjusted = false;
      this.animateWaveAmpTo(this.computeDefaultWaveAmp());
      return;
    }
    const minF = this.viewport.freqScale === "log" ? 20 : 0;
    this.vpAnim.animateFreqTo(this.viewport, minF, this.viewport.nyquistHz);
    this.lastAnimNow = performance.now();
    this.invalidateViewport();
  }

  hitTestSliceBandpass(clientY: number): SliceBandpassHit {
    return this.sliceInteraction.hitTestBandpass(clientY);
  }

  beginSliceBandpass(startClientY: number, action: SliceBandpassAction): void {
    this.sliceInteraction.beginBandpass(startClientY, action);
  }

  previewSliceBandpass(curClientY: number): void {
    this.sliceInteraction.previewBandpass(curClientY);
  }

  commitSliceBandpass(endClientY: number): void {
    this.sliceInteraction.commitBandpass(endClientY);
  }

  cancelSliceBandpass(): void {
    this.sliceInteraction.cancelBandpass();
  }

  beginSliceFreqPan(): void {
    this.sliceInteraction.beginFreqPan();
  }

  dragSliceFreqPan(dyPx: number): void {
    this.sliceInteraction.dragFreqPan(dyPx);
  }

  zoomFreqAtClientY(clientY: number, deltaY: number, wheelSample?: WheelSample): void {
    this.sliceInteraction.zoomFreqAtClientY(clientY, deltaY, wheelSample);
  }

  zoomToSelection(): void {
    if (!this.doc || !this.activeSelection) return;
    const sel = this.activeSelection;
    const tSpan = Math.max(0.01, sel.t1 - sel.t0);
    const tPad = tSpan * 0.08;
    this.vpAnim.animateTimeTo(this.viewport, sel.t0 - tPad, sel.t1 + tPad);
    if (sel.hasFreqBand && sel.f1 > sel.f0) {
      const fSpan = sel.f1 - sel.f0;
      const fPad = fSpan * 0.08;
      this.vpAnim.animateFreqTo(
        this.viewport,
        Math.max(0, sel.f0 - fPad),
        Math.min(this.viewport.nyquistHz, sel.f1 + fPad),
      );
    }
    this.lastAnimNow = performance.now();
    this.invalidateViewport();
  }

  panTimeByFraction(fraction: number): void {
    if (!this.doc) return;
    const span = this.vpAnim.getTargetTimeSpan(this.viewport);
    this.handleSmoothPanTime(span * fraction);
  }

  panFreqByFraction(fraction: number): void {
    if (!this.doc) return;
    if (this.vpAnim.panFreqByFraction(this.viewport, fraction)) {
      this.lastAnimNow = performance.now();
      this.invalidateViewport();
    }
  }

  zoomTimeBy(factor: number): void {
    if (!this.doc) return;
    const locked = this.isSmoothLockEngaged();
    const anchor =
      locked || (this.followConfig.enabled && this.clock.isPlaying)
        ? this.clock.playheadSec
        : 0.5 * (this.viewport.tStart + this.viewport.tEnd);
    this.handleSmoothZoomTime(factor, anchor, locked);
  }

  zoomFreqBy(factor: number): void {
    if (!this.doc) return;
    this.handleSmoothZoomFreq(factor, this.viewport.screenYToFreq(0.5, 1));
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
    const plot = this.getPlotRect();
    if (this.isWaveformView()) {
      const gpuWave = this.waveGl.isReady;
      return compositeCanvasToSrgbPngBlob(
        this.glCanvas,
        null,
        this.doc,
        this.dpr,
        MARGIN_LEFT,
        MARGIN_TOP,
        (ctx) => {
          this.waveLayer.render(
            ctx,
            plot,
            this.cssWidth,
            this.cssHeight,
            this.dpr,
            this.viewport,
            this.waveFrame,
            this.waveAmpMax,
            this.params.channelMode,
            Boolean(this.doc && this.doc.channels >= 2),
            Boolean(this.metrics?.isFloatPcm ?? this.doc?.isFloatPcm),
            this.params.showGrid,
            this.doc !== null,
            this.params.showOverviewClips,
            this.waveOverviewFrame,
            gpuWave,
            !gpuWave,
            this.params.waveYAxisUnit,
          );
          if (this.doc) {
            this.overlay.drawTimeAxisForExport(ctx, plot, this.dpr, this.viewport, this.params.showGrid);
          }
        },
      );
    }
    return compositeCanvasToSrgbPngBlob(
      this.glCanvas,
      this.overlay.staticCanvas,
      this.doc,
      this.dpr,
      MARGIN_LEFT,
      MARGIN_TOP,
      this.doc
        ? (ctx) => {
            this.overlay.drawTimeAxisForExport(ctx, plot, this.dpr, this.viewport, this.params.showGrid);
          }
        : undefined,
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

  /** Fast path for horizontal-only time scroll/zoom: skips static colorbar, Y-axis, and 2D slice bg rebuilds. */
  private invalidateTimeViewport(): void {
    this.glDirty = true;
    this.dirty = true;
  }

  private updateCrosshair(plot: PlotRect, nowMs: number): void {
    const wasActive = this.crosshair.active;
    if (
      !this.doc ||
      this.pointerPlotX < 0 ||
      this.pointerPlotX > plot.w ||
      this.pointerPlotY < 0 ||
      this.pointerPlotY > plot.h
    ) {
      this.crosshair.active = false;
      this.crosshairPendingEmit = false;
      if (wasActive) {
        this.lastCrosshairEmitMs = nowMs;
        this.callbacks.onCrosshair?.(this.crosshair);
      }
      return;
    }
    const t = this.viewport.plotXToTime(this.pointerPlotX, plot.w);
    const hz = this.viewport.screenYToFreq(this.pointerPlotY, plot.h);
    this.crosshair.active = true;
    this.crosshair.timeSec = t;
    this.crosshair.freqHz = hz;
    if (this.isWaveformView()) {
      const hover = this.waveLayer.sampleHoverInfo(
        this.waveFrame,
        t,
        this.pointerPlotY,
        plot.h,
        this.params.channelMode,
        Boolean(this.doc && this.doc.channels >= 2),
      );
      this.crosshair.db =
        hover !== null && Math.abs(hover.value) > 1e-7 ? 20 * Math.log10(Math.abs(hover.value)) : null;
      this.crosshair.pan = null;
      this.crosshair.pitch = "—";
      this.crosshair.waveAmp = hover ? hover.value : null;
      this.crosshair.waveLane = hover?.laneLabel;
      this.crosshair.waveIsRaw = hover?.isRaw;
      this.crosshair.waveClipped = hover?.clipped;
    } else {
      this.crosshair.db = this.tileManager.sampleDbAt(t, hz, this.viewport.nyquistHz);
      this.crosshair.pan = this.params.stereoPanMode
        ? this.tileManager.samplePanAt(t, hz, this.viewport.nyquistHz)
        : null;
      this.crosshair.pitch = formatPitchNote(hz);
      this.crosshair.waveAmp = null;
      this.crosshair.waveLane = undefined;
      this.crosshair.waveIsRaw = undefined;
      this.crosshair.waveClipped = undefined;
    }
    if (!wasActive || nowMs - this.lastCrosshairEmitMs >= 33) {
      this.lastCrosshairEmitMs = nowMs;
      this.crosshairPendingEmit = false;
      this.callbacks.onCrosshair?.(this.crosshair);
    } else {
      this.crosshairPendingEmit = true;
    }
  }

  private readonly onRafTick = (now: number): void => {
    this.rafId = 0;
    if (this.destroyed) return;

    const isPlaying = this.clock.isPlaying;
    if (isPlaying) {
      this.clock.advance(now, this.doc?.durationSec ?? 0);
      // Native playback feeds the 2D Slice from live /api/rta frames; only prefetch finest-LOD
      // spectrogram tiles as a fallback when no RTA fetcher is attached (e.g. web demo mode).
      if (this.sliceVisible && !this.rtaFeed.hasFetcher) {
        this.tileManager.prefetchPlayheadTile(this.clock.playheadSec);
      }
      this._dirty = true;
    }

    if (this.doc && (this.vpAnim.isActive || this.waveAmpAnimActive)) {
      const animDt = Math.min(0.08, Math.max(0.001, (now - this.lastAnimNow) / 1000.0));
      this.lastAnimNow = now;
      if (this.vpAnim.isActive) {
        const anim = this.vpAnim.step(this.viewport, animDt, this.clock.playheadSec);
        if (anim.freqChanged) {
          this.glDirty = true;
          this.overlay.invalidateStatic();
          this.slice?.invalidateBg();
          this._dirty = true;
        } else if (anim.timeChanged) {
          this.glDirty = true;
          this._dirty = true;
        }
        if ((anim.timeChanged || anim.freqChanged) && this.crosshair.active) {
          this.crosshairDirty = true;
        }
      }
      if (this.waveAmpAnimActive) {
        const alpha = 1 - Math.exp(-animDt / 0.036);
        const logCur = Math.log(Math.max(WAVE_AMP_MIN, this.waveAmpMax));
        const logTgt = Math.log(Math.max(WAVE_AMP_MIN, this.waveAmpTarget));
        if (Math.abs(logTgt - logCur) < 0.0015) {
          this.waveAmpMax = this.waveAmpTarget;
          this.waveAmpAnimActive = false;
        } else {
          this.waveAmpMax = Math.exp(logCur + (logTgt - logCur) * alpha);
        }
        this._dirty = true;
      }
    } else {
      this.lastAnimNow = now;
    }

    if (this.doc && this.followConfig.enabled && !this.vpAnim.isTimeBoundsActive) {
      const followDt = Math.min(0.1, Math.max(0.001, (now - this.lastFollowNow) / 1000.0));
      this.lastFollowNow = now;
      const wheelHoldActive = this.followWheelHoldUntil > now;
      const step = computeFollowStep({
        tStart: this.viewport.tStart,
        tEnd: this.viewport.tEnd,
        durationSec: this.viewport.durationSec,
        playheadSec: this.clock.playheadSec,
        config: this.followConfig,
        loopRange: this.clock.loopRange,
        dtSec: followDt,
        catchupActive: this.followCatchup,
        wheelHoldActive,
        playing: isPlaying,
        smoothMotion: this.smoothAnimations,
      });
      this.followCatchup = step.catchupActive;
      if (step.moved) {
        this.viewport.tStart = step.tStart;
        this.viewport.tEnd = step.tEnd;
        this.glDirty = true;
        this._dirty = true;
        if (this.crosshair.active) {
          this.crosshairDirty = true;
        }
      }
    } else {
      this.lastFollowNow = now;
    }

    this.rtaFeed.flushPending(now);

    if (this._dirty) {
      this._dirty = false;
      this.renderFrame(now);
    } else if (this.crosshairPendingEmit && now - this.lastCrosshairEmitMs >= 33) {
      this.lastCrosshairEmitMs = now;
      this.crosshairPendingEmit = false;
      this.callbacks.onCrosshair?.(this.crosshair);
    }

    this.fpsFrames++;
    if (now - this.fpsLastTime >= 500) {
      this.diagOut.fps = Math.round((this.fpsFrames * 1000) / (now - this.fpsLastTime));
      this.fpsFrames = 0;
      this.fpsLastTime = now;
    }
    if (now - this.lastDiagEmit >= 250) {
      this.lastDiagEmit = now;
      this.emitDiagnosticsNow();
    }

    // Idle sleep: only schedule the next animation frame when playback, dirty rendering,
    // pending RTA throttling, or in-flight tile loads require continuous ticks.
    const st = this.tileManager.stats;
    const followPending =
      this.followConfig.enabled && (this.followCatchup || this.followWheelHoldUntil > now);
    const activeInflight = this.isWaveformView() ? this.waveInflight : st.inflightCount > 0;
    const needsNextFrame =
      this._dirty ||
      this.crosshairPendingEmit ||
      this.clock.isPlaying ||
      this.vpAnim.isActive ||
      this.waveAmpAnimActive ||
      followPending ||
      this.rtaFeed.hasPendingWork ||
      activeInflight;
    if (needsNextFrame) {
      this.ensureLoopRunning();
    } else {
      this.diagOut.fps = 0;
      this.emitDiagnosticsNow();
      this.fpsFrames = 0;
      this.fpsLastTime = now;
    }
  };

  private ensureLoopRunning(): void {
    if (this.destroyed || this.rafId !== 0) return;
    if (this.fpsFrames === 0) {
      this.fpsLastTime = performance.now();
    }
    this.rafId = requestAnimationFrame(this.onRafTick);
  }

  private renderFrame(now: number): void {
    const dtSec = Math.min(0.1, Math.max(0.001, (now - this.lastRenderNow) / 1000.0));
    this.lastRenderNow = now;
    const plot = this.getPlotRect();
    const hasDoc = this.doc !== null;

    if (this.crosshairDirty) {
      this.crosshairDirty = false;
      this.updateCrosshair(plot, now);
    }

    if (this.isWaveformView()) {
      if (this.glDirty) {
        this.glDirty = false;
        if (hasDoc) {
          this.scheduleWaveformFetch(false);
        }
      }
      const isStereoDoc = Boolean(this.doc && this.doc.channels >= 2);
      const isFloatPcm = Boolean(this.metrics?.isFloatPcm ?? this.doc?.isFloatPcm);
      const gpuWave = this.waveGl.isReady;
      if (gpuWave) {
        this.waveGl.render(
          plot,
          this.dpr,
          this.viewport,
          this.waveFrame,
          this.waveAmpMax,
          this.params.channelMode,
          isStereoDoc,
          isFloatPcm,
          hasDoc,
          this.waveOverviewFrame,
          this.params.showOverviewClips,
        );
      }
      const waveHover =
        this.crosshair.active && hasDoc
          ? this.waveLayer.sampleHoverInfo(
              this.waveFrame,
              this.crosshair.timeSec,
              this.pointerPlotY,
              plot.h,
              this.params.channelMode,
              isStereoDoc,
            )
          : null;
      this.overlay.renderWaveformMode(
        plot,
        this.cssWidth,
        this.cssHeight,
        this.dpr,
        this.viewport,
        this.waveLayer,
        this.waveFrame,
        this.waveAmpMax,
        this.params.channelMode,
        isStereoDoc,
        isFloatPcm,
        this.params.showGrid,
        hasDoc,
        this.clock.playheadSec,
        this.clock.loopRange,
        this.input.dragVisual,
        this.crosshair.active,
        this.pointerPlotX,
        this.pointerPlotY,
        waveHover,
        this.params.showOverviewClips,
        false,
        this.waveOverviewFrame,
        gpuWave,
        this.params.waveYAxisUnit,
      );
    } else {
      if (this.glDirty) {
        this.glDirty = false;
        const plotCssW = Math.max(1, Math.round(plot.w));
        const plotPxW = Math.max(1, Math.round(plot.w * this.dpr));
        const lookaheadTiles = this.followConfig.enabled && this.clock.isPlaying ? 2 : 1;
        const { targetLod, drawTiles } = hasDoc
          ? this.tileManager.requestVisibleTiles(
              this.viewport.tStart,
              this.viewport.tEnd,
              plotPxW,
              plotCssW,
              lookaheadTiles,
            )
          : { targetLod: 0, drawTiles: [] };
        const st = this.tileManager.stats;
        const lodChanged = targetLod !== this.diagOut.targetLod;
        const transChanged = st.isTransitioning !== this.diagOut.isTransitioning;
        this.diagOut.targetLod = targetLod;
        this.diagOut.isTransitioning = st.isTransitioning;
        if (lodChanged || transChanged) {
          this.callbacks.onDiagnostics?.(this.diagOut);
        }
        this.webgl.render(
          plot,
          this.dpr,
          this.viewport,
          drawTiles,
          this.params.floorDb,
          this.params.ceilingDb,
          this.params.gamma,
          hasDoc,
          (tile) => this.tileManager.getNextTile(tile),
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
        this.clock.playheadSec,
        this.clock.loopRange,
        this.bandpassRange,
        this.input.dragVisual,
        this.crosshair,
        this.pointerPlotX,
        this.pointerPlotY,
        this.params.stereoPanMode,
        this.params.showHarmonics,
        this.pinnedHarmonicHz,
        this.params.harmonicSnap,
        this.pinnedHarmonicSnapped,
      );
    }

    // Lock 2D slice & ST LUFS strictly to the playhead while playing so passing the mouse
    // over the spectrogram never hijacks live metering; hovering probes freely when paused,
    // except while holding Ctrl/Alt (or dragging a selection) where 2D slice stays on A-B AVG.
    const isPlaying = this.clock.isPlaying;
    const suppressHoverForSelection = this.selectionMetrics !== null && this.input.isSelectionModOrDrag;
    const sliceHovering = !isPlaying && this.crosshair.active && !suppressHoverForSelection;
    const sampleT = sliceHovering ? this.crosshair.timeSec : this.clock.playheadSec;
    if (this.sliceVisible && hasDoc && this.rtaFeed.hasFetcher) {
      this.rtaFeed.schedule(sampleT, now);
    }
    let effectiveBandpass: [number, number] | null = this.bandpassRange;
    const dv = this.input.dragVisual;
    if (dv.active && !dv.isZoom && !dv.isTimeOnly) {
      const fHi = this.viewport.screenYToFreq(Math.min(dv.startY, dv.curY), plot.h);
      const fLo = this.viewport.screenYToFreq(Math.max(dv.startY, dv.curY), plot.h);
      if (fHi > fLo + 1.0) effectiveBandpass = [fLo, fHi];
    }
    if (this.sliceVisible)
      this.slice?.render(
        plot,
        this.dpr,
        this.viewport,
        this.tileManager,
        this.metrics,
        this.params.floorDb,
        this.params.ceilingDb,
        {
          peak: this.params.showEnvelope && this.params.showSlicePeak,
          avg: this.params.showEnvelope && this.params.showSliceAvg,
          side: this.params.showEnvelope && this.params.showSliceSide,
          left: this.params.showEnvelope && this.params.showSliceLeft,
          right: this.params.showEnvelope && this.params.showSliceRight,
          selAvg: this.params.showSliceSelAvg,
        },
        this.params.sliceLiveMode,
        this.params.channelMode,
        this.rtaFeed.getFrameForDoc(this.doc?.docId ?? null),
        hasDoc,
        isPlaying,
        sliceHovering,
        sampleT,
        this.pointerPlotY,
        dtSec,
        this.params.showSlicePeakPin,
        this.params.showSliceCorrStrip,
        Boolean(this.doc && this.doc.channels >= 2),
        this.selectionMetrics,
        effectiveBandpass,
        this.params.sliceViewMode,
        this.params.nebulaColorMode,
        this.params.nebulaDecay,
        this.params.nebulaShowHalo,
        this.params.slicePeakPinCount,
      );

    this.drawOverview(plot, hasDoc, sampleT);
  }

  private drawOverview(plot: PlotRect, hasDoc: boolean, sampleT: number): void {
    if (!this.overviewStrip) return;
    if (this.minimapDirty) {
      this.minimapDirty = false;
      this.overviewStrip.invalidateBackground();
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

    this.overviewStrip.render(
      plot,
      this.dpr,
      this.viewport,
      this.metrics,
      this.minimapCacheCanvas,
      this.params.overviewMode,
      hasDoc,
      this.clock.playheadSec,
      this.clock.loopRange,
      this.crosshair.active,
      this.crosshair.timeSec,
      sampleT,
      this.params.showOverviewClips,
    );
  }
}
