import type { PlotRect } from "./axis_drawing";
import type { SelectionBox } from "./spectrogram_renderer";
import type { Viewport } from "./viewport";
import {
  WheelGestureClassifier,
  type WheelSample,
  computePinchZoomFactor,
  isContinuousPinchDelta,
} from "./wheel_gesture.ts";

export type SliceBandpassHit = "none" | "top" | "bottom" | "move";
export type SliceBandpassAction = "create" | "top" | "bottom" | "move";

export interface SliceInteractionHost {
  getDurationSec(): number | null;
  getOverlayRect(): Pick<DOMRect, "top">;
  getPlotRect(): PlotRect;
  getViewport(): Viewport;
  getActiveSelection(): SelectionBox | null;
  isPlaying(): boolean;
  setActiveSelection(box: SelectionBox | null): void;
  onSelectionPreview(box: SelectionBox, immediate: boolean): void;
  onLoopBandSelect(box: SelectionBox, isEdit: boolean): void;
  onCancelFreqAnim(): void;
  onSmoothZoomFreq(factor: number, anchorHz: number): void;
  onDirectZoomFreq?(factor: number, anchorHz: number): void;
  onViewportChanged(): void;
}

/**
 * Owns 2D Slice pane pointer interactions: bandpass edge/body hit-testing,
 * bandpass creation/resize/move drag state, vertical frequency panning, and wheel zoom.
 */
export class SliceInteractionController {
  private readonly host: SliceInteractionHost;

  private panOrigFMin = 0;
  private panOrigFMax = 0;
  private bandOrigSelection: SelectionBox | null = null;
  private bandAction: SliceBandpassAction = "create";
  private bandStartHz = 0;
  private bandStartClientY = 0;
  private bandOrigYTop = 0;
  private bandOrigYBot = 0;
  private readonly wheelClassifier = new WheelGestureClassifier();

  constructor(host: SliceInteractionHost) {
    this.host = host;
  }

  reset(): void {
    this.bandOrigSelection = null;
    this.bandAction = "create";
  }

  private clientYToFreqHz(clientY: number): number {
    const rect = this.host.getOverlayRect();
    const plot = this.host.getPlotRect();
    if (plot.h <= 1) return 20;
    const my = Math.min(plot.h, Math.max(0, clientY - rect.top - plot.y));
    return this.host.getViewport().screenYToFreq(my, plot.h);
  }

  hitTestBandpass(clientY: number): SliceBandpassHit {
    const sel = this.host.getActiveSelection();
    if (this.host.getDurationSec() === null || !sel || !sel.hasFreqBand) return "none";
    const rect = this.host.getOverlayRect();
    const plot = this.host.getPlotRect();
    if (plot.h <= 1) return "none";
    const my = clientY - rect.top - plot.y;
    if (my < -8 || my > plot.h + 8) return "none";
    const vp = this.host.getViewport();
    const yTop = vp.freqToPlotY(sel.f1, plot.h);
    const yBot = vp.freqToPlotY(sel.f0, plot.h);
    const EDGE_PX = 7;
    const distTop = Math.abs(my - yTop);
    const distBot = Math.abs(my - yBot);
    if (distTop <= EDGE_PX && distTop <= distBot) return "top";
    if (distBot <= EDGE_PX) return "bottom";
    if (my > yTop && my < yBot) return "move";
    return "none";
  }

  private buildBandpassBox(curClientY: number): SelectionBox | null {
    const durationSec = this.host.getDurationSec();
    if (durationSec === null) return null;
    const vp = this.host.getViewport();
    const nyq = Math.max(40, vp.nyquistHz);
    const orig = this.bandOrigSelection;
    const t0 = orig ? orig.t0 : 0;
    const t1 = orig ? orig.t1 : durationSec;

    if (this.bandAction === "move" && orig) {
      const plot = this.host.getPlotRect();
      if (plot.h <= 1) return orig;
      const dy = curClientY - this.bandStartClientY;
      const bandH = Math.max(1, this.bandOrigYBot - this.bandOrigYTop);
      let newYTop = this.bandOrigYTop + dy;
      let newYBot = this.bandOrigYBot + dy;
      if (newYTop < 0) {
        newYTop = 0;
        newYBot = Math.min(plot.h, bandH);
      }
      if (newYBot > plot.h) {
        newYBot = plot.h;
        newYTop = Math.max(0, plot.h - bandH);
      }
      const fHi = vp.screenYToFreq(newYTop, plot.h);
      const fLo = vp.screenYToFreq(newYBot, plot.h);
      const f0 = Math.max(20, Math.min(nyq - 10, Math.min(fLo, fHi)));
      const f1 = Math.min(nyq, Math.max(f0 + 10, Math.max(fLo, fHi)));
      return { t0, t1, f0, f1, hasFreqBand: true };
    }

    const curHz = this.clientYToFreqHz(curClientY);
    const anchorHz =
      this.bandAction === "top" && orig
        ? orig.f0
        : this.bandAction === "bottom" && orig
          ? orig.f1
          : this.bandStartHz;
    const f0 = Math.max(20, Math.min(nyq - 10, Math.min(anchorHz, curHz)));
    const f1 = Math.min(nyq, Math.max(f0 + 10, Math.max(anchorHz, curHz)));
    return { t0, t1, f0, f1, hasFreqBand: true };
  }

  beginBandpass(startClientY: number, action: SliceBandpassAction): void {
    if (this.host.getDurationSec() === null) return;
    const sel = this.host.getActiveSelection();
    this.bandAction = action;
    this.bandOrigSelection = sel ? { ...sel } : null;
    this.bandStartHz = this.clientYToFreqHz(startClientY);
    this.bandStartClientY = startClientY;
    if (action === "move" && sel) {
      const plot = this.host.getPlotRect();
      const vp = this.host.getViewport();
      this.bandOrigYTop = vp.freqToPlotY(sel.f1, plot.h);
      this.bandOrigYBot = vp.freqToPlotY(sel.f0, plot.h);
    }
  }

  previewBandpass(curClientY: number): void {
    const box = this.buildBandpassBox(curClientY);
    if (!box) return;
    this.host.setActiveSelection(box);
    this.host.onSelectionPreview(box, false);
  }

  commitBandpass(endClientY: number): void {
    const action = this.bandAction;
    const box = this.buildBandpassBox(endClientY);
    this.bandOrigSelection = null;
    if (!box) return;
    this.host.setActiveSelection(box);
    // Editing an existing bandpass (move/top/bottom) or pulling a new band while playing
    // always uses isEdit=true so playback applies seamlessly without jumping back to t0.
    const isEdit = action !== "create" || this.host.isPlaying();
    this.host.onLoopBandSelect(box, isEdit);
  }

  cancelBandpass(): void {
    const orig = this.bandOrigSelection;
    this.bandOrigSelection = null;
    this.host.setActiveSelection(orig);
    if (orig) {
      this.host.onSelectionPreview(orig, true);
    }
  }

  beginFreqPan(): void {
    this.host.onCancelFreqAnim();
    const vp = this.host.getViewport();
    this.panOrigFMin = vp.fMin;
    this.panOrigFMax = vp.fMax;
  }

  dragFreqPan(dyPx: number): void {
    if (this.host.getDurationSec() === null) return;
    const plot = this.host.getPlotRect();
    if (plot.h <= 1) return;
    const vp = this.host.getViewport();
    vp.panFromOrigin(vp.tStart, vp.tEnd, this.panOrigFMin, this.panOrigFMax, 0, dyPx, plot.w, plot.h);
    this.host.onViewportChanged();
  }

  zoomFreqAtClientY(clientY: number, deltaY: number, wheelSample?: WheelSample): void {
    if (this.host.getDurationSec() === null) return;
    const rect = this.host.getOverlayRect();
    const plot = this.host.getPlotRect();
    const my = Math.min(plot.h, Math.max(0, clientY - rect.top - plot.y));
    const vp = this.host.getViewport();

    if (wheelSample) {
      const kind = this.wheelClassifier.classify(wheelSample, performance.now());
      if (kind === "touchpad_pan") {
        if (Math.abs(wheelSample.deltaY) < 1e-4 || plot.h <= 1) return;
        this.host.onCancelFreqAnim();
        vp.panFromOrigin(vp.tStart, vp.tEnd, vp.fMin, vp.fMax, 0, -wheelSample.deltaY, plot.w, plot.h);
        this.host.onViewportChanged();
        return;
      }
      if (kind === "pinch" && isContinuousPinchDelta(wheelSample)) {
        if (Math.abs(wheelSample.deltaY) < 1e-4) return;
        const anchorHz = vp.screenYToFreq(my, plot.h);
        const factor = computePinchZoomFactor(wheelSample.deltaY);
        if (this.host.onDirectZoomFreq) this.host.onDirectZoomFreq(factor, anchorHz);
        else this.host.onSmoothZoomFreq(factor, anchorHz);
        return;
      }
    }

    const anchorHz = vp.screenYToFreq(my, plot.h);
    const factor = deltaY > 0 ? 1.22 : 1 / 1.22;
    this.host.onSmoothZoomFreq(factor, anchorHz);
  }
}
