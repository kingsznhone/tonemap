import type { PlotRect } from "./axis_drawing";
import type { DragVisualState } from "./overlay_layer";
import type { SelectionBox } from "./spectrogram_renderer";
import type { Viewport } from "./viewport";
import { WheelGestureClassifier, computePinchZoomFactor, isContinuousPinchDelta } from "./wheel_gesture.ts";

export type ViewportChangeKind = "pan_both" | "pan_time" | "freq_only";

interface InputHost {
  hasDocument(): boolean;
  isWaveformMode?(): boolean;
  getPlotRect(): PlotRect;
  getViewport(): Viewport;
  getActiveSelection(): SelectionBox | null;
  getTimeZoomAnchorSec(): number | null;
  onCancelViewportAnim(axis: "time" | "freq" | "both"): void;
  onViewportChanged(kind?: ViewportChangeKind): void;
  onSmoothPanTime(deltaSec: number): void;
  onSmoothZoomTime(factor: number, anchorSec: number, lockPlayhead: boolean): void;
  onSmoothZoomFreq(factor: number, anchorHz: number): void;
  onDirectZoomTime(factor: number, anchorSec: number, lockPlayhead: boolean): void;
  onDirectZoomFreq(factor: number, anchorHz: number): void;
  onSmoothBoxZoom(t0: number, t1: number, fLo: number, fHi: number): void;
  onPointerHover(plotX: number, plotY: number): void;
  onPointerLeave(): void;
  onSeekClick(timeSec: number): void;
  onShiftClick(freqHz: number): void;
  onSelectionMovePreview(box: SelectionBox, immediate?: boolean): void;
  onLoopBandSelect(box: SelectionBox, isEdit: boolean): void;
  onRightClick(clientX: number, clientY: number, plotX: number, plotY: number): void;
  onZoomToSelection(): void;
  onResetTimeZoom(): void;
  onResetFreqZoom(): void;
  onDirty(): void;
}

type SelectionHit = "none" | "move" | "n" | "s" | "e" | "w" | "nw" | "ne" | "sw" | "se";

/** Minimum A-B selection / Solo duration (seconds), aligned with C++ PlaybackEngine (>= 25 ms). */
export const MIN_SELECTION_SEC = 0.025;

export type PlotDoubleClickMod = "none" | "ctrl" | "alt";

export interface PlotDoubleClickViewport {
  tStart: number;
  tEnd: number;
  durationSec: number;
  fMin: number;
  fMax: number;
  nyquistHz: number;
}

export type PlotDoubleClickAction =
  | { kind: "none" }
  | { kind: "zoom_to_selection" }
  | { kind: "set_selection"; box: SelectionBox; isEdit: boolean };

/**
 * Pure 3x3 double-click decision matrix on the main spectrogram plot:
 *   mod: {none, ctrl, alt} x target: {no selection, outside selection, inside selection}.
 */
export function resolvePlotDoubleClick(
  mod: PlotDoubleClickMod,
  sel: SelectionBox | null,
  inSelection: boolean,
  vp: PlotDoubleClickViewport,
): PlotDoubleClickAction {
  const inside = sel !== null && inSelection;

  if (mod === "none") {
    return inside ? { kind: "zoom_to_selection" } : { kind: "none" };
  }

  const vt0 = Math.max(0, vp.tStart);
  const vt1 = Math.min(vp.durationSec, vp.tEnd);
  const vf0 = Math.max(20, vp.fMin);
  const vf1 = Math.min(vp.nyquistHz, vp.fMax);

  if (mod === "ctrl") {
    if (inside) {
      if (sel.hasFreqBand) {
        // Downgrade Solo bandpass -> pure time A-B selection, preserving [t0, t1] seamlessly
        return {
          kind: "set_selection",
          box: { t0: sel.t0, t1: sel.t1, f0: 0, f1: vp.nyquistHz, hasFreqBand: false },
          isEdit: true,
        };
      }
      // Already pure time A-B: tighten only if current viewport is strictly narrower than selection
      if (vt1 - vt0 >= MIN_SELECTION_SEC && vt1 - vt0 < sel.t1 - sel.t0 - 0.005) {
        return {
          kind: "set_selection",
          box: { t0: vt0, t1: vt1, f0: 0, f1: vp.nyquistHz, hasFreqBand: false },
          isEdit: false,
        };
      }
      return { kind: "none" };
    }
    if (vt1 - vt0 >= MIN_SELECTION_SEC) {
      return {
        kind: "set_selection",
        box: { t0: vt0, t1: vt1, f0: 0, f1: vp.nyquistHz, hasFreqBand: false },
        isEdit: false,
      };
    }
    return { kind: "none" };
  }

  // mod === "alt"
  if (inside) {
    // Preserve [t0, t1] and apply/update bandpass to current visible frequency range seamlessly
    if (vf1 - vf0 >= 20) {
      return {
        kind: "set_selection",
        box: { t0: sel.t0, t1: sel.t1, f0: vf0, f1: vf1, hasFreqBand: true },
        isEdit: true,
      };
    }
    return { kind: "none" };
  }
  if (vt1 - vt0 >= MIN_SELECTION_SEC && vf1 - vf0 >= 20) {
    return {
      kind: "set_selection",
      box: { t0: vt0, t1: vt1, f0: vf0, f1: vf1, hasFreqBand: true },
      isEdit: false,
    };
  }
  return { kind: "none" };
}

/**
 * Handles all mouse/pointer/wheel gestures on the spectrogram & axis canvases.
 */
export class InputController {
  private readonly overlay: HTMLCanvasElement;
  private readonly host: InputHost;

  private dragMode:
    | "none"
    | "pan"
    | "pan_time"
    | "pan_freq"
    | "box_zoom"
    | "loop_band"
    | "time_select"
    | "move_selection"
    | "resize_selection" = "none";
  private resizeHandle: SelectionHit = "none";
  private dragStartX = 0;
  private dragStartY = 0;
  private dragRectLeft = 0;
  private dragRectTop = 0;
  private dragCurX = 0;
  private dragCurY = 0;
  private lastCursor = "";
  private origTStart = 0;
  private origTEnd = 0;
  private origFMin = 0;
  private origFMax = 0;
  private moveOrigSel: SelectionBox | null = null;
  private moveStartTime = 0;
  private moveStartFreq = 0;
  private moveCurSel: SelectionBox | null = null;
  private dragMoved = false;
  private selectionModHeld = false;
  private altKeyHeld = false;
  private readonly wheelClassifier = new WheelGestureClassifier();
  private readonly listenerAbort = new AbortController();

  readonly dragVisual: DragVisualState = {
    active: false,
    isZoom: false,
    isTimeOnly: false,
    startX: 0,
    startY: 0,
    curX: 0,
    curY: 0,
    editSelection: null,
  };

  constructor(overlay: HTMLCanvasElement, host: InputHost) {
    this.overlay = overlay;
    this.host = host;
    this.bindWindowModifiers();
    this.bind();
  }

  destroy(): void {
    this.listenerAbort.abort();
  }

  /** True while holding Ctrl/Alt (or actively dragging a selection) so 2D slice stays on A-B AVG instead of mouse instant. */
  get isSelectionModOrDrag(): boolean {
    return (
      this.selectionModHeld ||
      this.dragMode === "move_selection" ||
      this.dragMode === "resize_selection" ||
      this.dragMode === "time_select" ||
      this.dragMode === "loop_band"
    );
  }

  private setSelectionModHeld(held: boolean): void {
    if (this.selectionModHeld !== held) {
      this.selectionModHeld = held;
      this.host.onDirty();
    }
  }

  private bindWindowModifiers(): void {
    const { signal } = this.listenerAbort;
    const syncFromKey = (ev: KeyboardEvent) => {
      this.altKeyHeld = ev.altKey;
      this.setSelectionModHeld(ev.ctrlKey || ev.metaKey || ev.altKey);
    };
    const clearMod = () => {
      this.altKeyHeld = false;
      this.setSelectionModHeld(false);
    };
    window.addEventListener("keydown", syncFromKey, { signal });
    window.addEventListener("keyup", syncFromKey, { signal });
    window.addEventListener("blur", clearMod, { signal });
  }

  cancelActiveDrag(): boolean {
    if (this.dragMode === "none") return false;
    if ((this.dragMode === "move_selection" || this.dragMode === "resize_selection") && this.moveOrigSel) {
      this.host.onSelectionMovePreview(this.moveOrigSel, true);
    }
    this.dragMode = "none";
    this.resizeHandle = "none";
    this.moveOrigSel = null;
    this.moveCurSel = null;
    this.dragMoved = false;
    this.syncDragVisual();
    this.setCursor("crosshair");
    this.host.onDirty();
    return true;
  }

  private syncDragVisual(): void {
    this.dragVisual.active =
      this.dragMoved &&
      (this.dragMode === "box_zoom" || this.dragMode === "loop_band" || this.dragMode === "time_select");
    this.dragVisual.isZoom = this.dragMode === "box_zoom";
    this.dragVisual.isTimeOnly = this.dragMode === "time_select";
    this.dragVisual.startX = this.dragStartX;
    this.dragVisual.startY = this.dragStartY;
    this.dragVisual.curX = this.dragCurX;
    this.dragVisual.curY = this.dragCurY;
    this.dragVisual.editSelection =
      this.dragMoved &&
      (this.dragMode === "move_selection" || this.dragMode === "resize_selection") &&
      this.moveCurSel
        ? this.moveCurSel
        : null;
  }

  private hitTestSelection(sel: SelectionBox, mx: number, my: number, plot: PlotRect): SelectionHit {
    const vp = this.host.getViewport();
    const isWave = Boolean(this.host.isWaveformMode?.());
    const hasFreq = sel.hasFreqBand && !isWave;
    const x0 = vp.timeToPlotX(sel.t0, plot.w);
    const x1 = vp.timeToPlotX(sel.t1, plot.w);
    const y0 = hasFreq ? vp.freqToPlotY(sel.f1, plot.h) : 0;
    const y1 = hasFreq ? vp.freqToPlotY(sel.f0, plot.h) : plot.h;
    const pad = 8;

    if (mx < x0 - pad || mx > x1 + pad || my < y0 - pad || my > y1 + pad) {
      return "none";
    }
    const nearW = Math.abs(mx - x0) <= pad;
    const nearE = Math.abs(mx - x1) <= pad;
    const nearN = hasFreq && Math.abs(my - y0) <= pad;
    const nearS = hasFreq && Math.abs(my - y1) <= pad;

    if (nearN && nearW) return "nw";
    if (nearN && nearE) return "ne";
    if (nearS && nearW) return "sw";
    if (nearS && nearE) return "se";
    if (nearN) return "n";
    if (nearS) return "s";
    if (nearW) return "w";
    if (nearE) return "e";
    if (mx >= x0 && mx <= x1 && my >= y0 && my <= y1) return "move";
    return "none";
  }

  private static cursorForHit(hit: SelectionHit): string {
    switch (hit) {
      case "nw":
      case "se":
        return "nwse-resize";
      case "ne":
      case "sw":
        return "nesw-resize";
      case "n":
      case "s":
        return "ns-resize";
      case "e":
      case "w":
        return "ew-resize";
      case "move":
        return "grab";
      default:
        return "crosshair";
    }
  }

  private computeResizedSelection(curT: number, curHz: number): SelectionBox | null {
    const orig = this.moveOrigSel;
    if (!orig) return null;
    const vp = this.host.getViewport();
    const h = this.resizeHandle;
    const minDt = MIN_SELECTION_SEC;
    const minDf = 20;

    let t0 = orig.t0;
    let t1 = orig.t1;
    let f0 = orig.f0;
    let f1 = orig.f1;

    if (h === "w" || h === "nw" || h === "sw") {
      t0 = Math.max(0, Math.min(orig.t1 - minDt, curT));
    }
    if (h === "e" || h === "ne" || h === "se") {
      t1 = Math.min(vp.durationSec, Math.max(orig.t0 + minDt, curT));
    }
    if (orig.hasFreqBand) {
      if (h === "n" || h === "nw" || h === "ne") {
        f1 = Math.min(vp.nyquistHz, Math.max(orig.f0 + minDf, curHz));
      }
      if (h === "s" || h === "sw" || h === "se") {
        f0 = Math.max(20, Math.min(orig.f1 - minDf, curHz));
      }
    }
    return { t0, t1, f0, f1, hasFreqBand: orig.hasFreqBand };
  }

  private computeMovedSelection(curT: number, curHz: number): SelectionBox | null {
    const orig = this.moveOrigSel;
    if (!orig) return null;
    const vp = this.host.getViewport();

    const tSpan = orig.t1 - orig.t0;
    const dt = curT - this.moveStartTime;
    const t0 = Math.max(0, Math.min(Math.max(0, vp.durationSec - tSpan), orig.t0 + dt));
    const t1 = t0 + tSpan;

    if (!orig.hasFreqBand || this.host.isWaveformMode?.()) {
      return { t0, t1, f0: orig.f0, f1: orig.f1, hasFreqBand: orig.hasFreqBand };
    }

    // Preserve exact frequency span in Hz even when dragging on Log or Mel scales
    const fSpan = orig.f1 - orig.f0;
    const df = curHz - this.moveStartFreq;
    const minF = 20;
    const maxF0 = Math.max(minF, vp.nyquistHz - fSpan);
    const f0 = Math.max(minF, Math.min(maxF0, orig.f0 + df));
    const f1 = Math.min(vp.nyquistHz, f0 + fSpan);
    return { t0, t1, f0, f1, hasFreqBand: true };
  }

  private setCursor(next: string): void {
    if (this.lastCursor !== next) {
      this.lastCursor = next;
      this.overlay.style.cursor = next;
    }
  }

  private updateCursor(mx: number, my: number, plot: PlotRect, altOrCtrl: boolean): void {
    if (this.dragMode === "pan_freq") {
      this.setCursor("ns-resize");
      return;
    }
    if (this.dragMode === "pan_time") {
      this.setCursor("ew-resize");
      return;
    }
    if (this.dragMode === "move_selection") {
      this.setCursor("grabbing");
      return;
    }
    if (this.dragMode === "resize_selection") {
      this.setCursor(InputController.cursorForHit(this.resizeHandle));
      return;
    }
    if (!this.host.hasDocument()) {
      this.setCursor("crosshair");
      return;
    }
    const onFreqAxis = mx < 0 && mx >= -plot.x && my >= 0 && my <= plot.h;
    const onTimeAxis = my > plot.h && mx >= 0 && mx <= plot.w;
    if (onFreqAxis) {
      this.setCursor("ns-resize");
      return;
    }
    if (onTimeAxis) {
      this.setCursor("ew-resize");
      return;
    }
    if (altOrCtrl && mx >= 0 && mx <= plot.w && my >= 0 && my <= plot.h) {
      const sel = this.host.getActiveSelection();
      if (sel) {
        const hit = this.hitTestSelection(sel, mx, my, plot);
        if (hit !== "none") {
          this.setCursor(InputController.cursorForHit(hit));
          return;
        }
      }
    }
    this.setCursor("crosshair");
  }

  private bind(): void {
    const el = this.overlay;
    const { signal } = this.listenerAbort;

    el.addEventListener(
      "wheel",
      (ev: WheelEvent) => {
        if (!this.host.hasDocument()) return;
        ev.preventDefault();
        const rect = el.getBoundingClientRect();
        const plot = this.host.getPlotRect();
        const vp = this.host.getViewport();
        const mx = ev.clientX - rect.left - plot.x;
        const my = ev.clientY - rect.top - plot.y;
        const isWave = Boolean(this.host.isWaveformMode?.());

        const legacyEv = ev as WheelEvent & { wheelDeltaX?: number; wheelDeltaY?: number };
        const kind = this.wheelClassifier.classify(
          {
            deltaX: ev.deltaX,
            deltaY: ev.deltaY,
            deltaMode: ev.deltaMode,
            ctrlKey: ev.ctrlKey,
            wheelDeltaX: legacyEv.wheelDeltaX,
            wheelDeltaY: legacyEv.wheelDeltaY,
          },
          performance.now(),
        );

        // Windows DirectManipulation synthetic touchpad pinch events often strip `ev.altKey`
        // (hardcoding only `ctrlKey: true`), so combine with physically tracked `altKeyHeld`.
        const altActive = ev.altKey || this.altKeyHeld;

        // 1) Precision Touchpad 2-finger pinch (ctrlKey: true) or physical Ctrl+wheel
        if (kind === "pinch") {
          if (Math.abs(ev.deltaY) < 1e-4) return;
          const continuous = isContinuousPinchDelta(ev);
          const factor = continuous ? computePinchZoomFactor(ev.deltaY) : ev.deltaY > 0 ? 1.22 : 1 / 1.22;
          if (altActive || mx < 0) {
            const anchorHz = vp.screenYToFreq(Math.min(plot.h, Math.max(0, my)), plot.h);
            if (continuous) this.host.onDirectZoomFreq(factor, anchorHz);
            else this.host.onSmoothZoomFreq(factor, anchorHz);
          } else {
            const lockedAnchor = this.host.getTimeZoomAnchorSec();
            const anchorT =
              lockedAnchor !== null
                ? lockedAnchor
                : vp.plotXToTime(Math.min(plot.w, Math.max(0, mx)), plot.w);
            if (continuous) this.host.onDirectZoomTime(factor, anchorT, lockedAnchor !== null);
            else this.host.onSmoothZoomTime(factor, anchorT, lockedAnchor !== null);
          }
          return;
        }

        // 2) Precision Touchpad 2-finger horizontal / vertical / omnidirectional pan
        if (kind === "touchpad_pan") {
          const panX = ev.deltaX;
          const panY = isWave ? 0 : ev.deltaY;
          if (Math.abs(panX) < 1e-4 && Math.abs(panY) < 1e-4) return;
          vp.panFromOrigin(vp.tStart, vp.tEnd, vp.fMin, vp.fMax, -panX, -panY, plot.w, plot.h);
          const changeKind: ViewportChangeKind =
            Math.abs(panX) > 1e-4 && Math.abs(panY) > 1e-4
              ? "pan_both"
              : Math.abs(panX) > 1e-4
                ? "pan_time"
                : "freq_only";
          this.host.onViewportChanged(changeKind);
          return;
        }

        // 3) Discrete physical mouse wheel (unchanged: Shift=pan time, Alt/Y-axis=zoom Y, bare=zoom time)
        if (ev.shiftKey && !altActive && !ev.ctrlKey) {
          const delta = (ev.deltaY > 0 ? 1 : -1) * (vp.tEnd - vp.tStart) * 0.12;
          this.host.onSmoothPanTime(delta);
          return;
        }

        const factor = ev.deltaY > 0 ? 1.22 : 1 / 1.22;
        if (altActive || mx < 0) {
          const anchorHz = vp.screenYToFreq(Math.min(plot.h, Math.max(0, my)), plot.h);
          this.host.onSmoothZoomFreq(factor, anchorHz);
        } else {
          const lockedAnchor = this.host.getTimeZoomAnchorSec();
          const anchorT =
            lockedAnchor !== null ? lockedAnchor : vp.plotXToTime(Math.min(plot.w, Math.max(0, mx)), plot.w);
          this.host.onSmoothZoomTime(factor, anchorT, lockedAnchor !== null);
        }
      },
      { passive: false, signal },
    );

    el.addEventListener(
      "pointerdown",
      (ev: PointerEvent) => {
        if (!this.host.hasDocument() || ev.button !== 0) return;
        const rect = el.getBoundingClientRect();
        this.dragRectLeft = rect.left;
        this.dragRectTop = rect.top;
        const plot = this.host.getPlotRect();
        const mx = ev.clientX - rect.left - plot.x;
        const my = ev.clientY - rect.top - plot.y;

        const onFreqAxis = mx < 0 && mx >= -plot.x && my >= 0 && my <= plot.h;
        const onTimeAxis = my > plot.h && mx >= 0 && mx <= plot.w;
        const inPlot = mx >= 0 && mx <= plot.w && my >= 0 && my <= plot.h;
        if (!inPlot && !onFreqAxis && !onTimeAxis) return;

        const vp = this.host.getViewport();
        el.setPointerCapture(ev.pointerId);
        if (onFreqAxis) {
          this.host.onCancelViewportAnim("freq");
        } else if (onTimeAxis) {
          this.host.onCancelViewportAnim("time");
        } else if (!ev.shiftKey && !ev.altKey && !ev.ctrlKey && !ev.metaKey) {
          this.host.onCancelViewportAnim("both");
        }
        this.dragStartX = mx;
        this.dragStartY = my;
        this.dragCurX = Math.min(plot.w, Math.max(0, mx));
        this.dragCurY = Math.min(plot.h, Math.max(0, my));
        this.origTStart = vp.tStart;
        this.origTEnd = vp.tEnd;
        this.origFMin = vp.fMin;
        this.origFMax = vp.fMax;
        this.moveOrigSel = null;
        this.moveCurSel = null;
        this.dragMoved = false;

        const isWave = Boolean(this.host.isWaveformMode?.());
        if (onFreqAxis) {
          this.dragMode = isWave ? "none" : "pan_freq";
        } else if (onTimeAxis) {
          this.dragMode = "pan_time";
        } else if (ev.shiftKey) {
          this.dragMode = "box_zoom";
        } else if (ev.altKey || ev.ctrlKey || ev.metaKey) {
          const sel = this.host.getActiveSelection();
          const clickT = vp.plotXToTime(mx, plot.w);
          const clickHz = vp.screenYToFreq(my, plot.h);
          const hit = sel ? this.hitTestSelection(sel, mx, my, plot) : "none";
          if (sel && hit !== "none") {
            this.dragMode = hit === "move" ? "move_selection" : "resize_selection";
            this.resizeHandle = hit;
            this.moveOrigSel = { ...sel };
            this.moveCurSel = { ...sel };
            this.moveStartTime = clickT;
            this.moveStartFreq = clickHz;
          } else if (ev.altKey && !isWave) {
            this.dragMode = "loop_band";
          } else {
            this.dragMode = "time_select";
          }
        } else {
          this.dragMode = "pan";
        }

        this.syncDragVisual();
        this.setSelectionModHeld(ev.altKey || ev.ctrlKey || ev.metaKey);
        this.updateCursor(mx, my, plot, ev.altKey || ev.ctrlKey || ev.metaKey);
        this.host.onDirty();
      },
      { signal },
    );

    el.addEventListener(
      "pointermove",
      (ev: PointerEvent) => {
        const plot = this.host.getPlotRect();
        // Avoid calling getBoundingClientRect() on high-rate pointermove (500-1000 Hz)
        // to prevent forced synchronous layout thrashing against DOM updates.
        const mx = this.dragMode !== "none" ? ev.clientX - this.dragRectLeft - plot.x : ev.offsetX - plot.x;
        const my = this.dragMode !== "none" ? ev.clientY - this.dragRectTop - plot.y : ev.offsetY - plot.y;

        if (this.dragMode !== "none" && this.host.hasDocument()) {
          const dx = mx - this.dragStartX;
          const dy = my - this.dragStartY;
          if (Math.abs(dx) > 3 || Math.abs(dy) > 3) this.dragMoved = true;
          this.dragCurX = Math.min(plot.w, Math.max(0, mx));
          this.dragCurY = Math.min(plot.h, Math.max(0, my));
          this.syncDragVisual();

          if (this.dragMoved) {
            if (this.dragMode === "pan") {
              const isWave = Boolean(this.host.isWaveformMode?.());
              this.host
                .getViewport()
                .panFromOrigin(
                  this.origTStart,
                  this.origTEnd,
                  this.origFMin,
                  this.origFMax,
                  dx,
                  isWave ? 0 : dy,
                  plot.w,
                  plot.h,
                );
              this.host.onViewportChanged(isWave ? "pan_time" : "pan_both");
            } else if (this.dragMode === "pan_time") {
              this.host
                .getViewport()
                .panFromOrigin(
                  this.origTStart,
                  this.origTEnd,
                  this.origFMin,
                  this.origFMax,
                  dx,
                  0,
                  plot.w,
                  plot.h,
                );
              this.host.onViewportChanged("pan_time");
            } else if (this.dragMode === "pan_freq") {
              this.host
                .getViewport()
                .panFromOrigin(
                  this.origTStart,
                  this.origTEnd,
                  this.origFMin,
                  this.origFMax,
                  0,
                  dy,
                  plot.w,
                  plot.h,
                );
              this.host.onViewportChanged("freq_only");
            } else if (this.dragMode === "move_selection" || this.dragMode === "resize_selection") {
              const vp = this.host.getViewport();
              const curT = vp.plotXToTime(this.dragCurX, plot.w);
              const curHz = vp.screenYToFreq(this.dragCurY, plot.h);
              const nextBox =
                this.dragMode === "move_selection"
                  ? this.computeMovedSelection(curT, curHz)
                  : this.computeResizedSelection(curT, curHz);
              if (nextBox) {
                this.moveCurSel = nextBox;
                this.syncDragVisual();
                this.host.onSelectionMovePreview(nextBox);
              }
            }
          }
        }

        this.setSelectionModHeld(ev.altKey || ev.ctrlKey || ev.metaKey);
        this.updateCursor(mx, my, plot, ev.altKey || ev.ctrlKey || ev.metaKey);
        this.host.onPointerHover(mx, my);
      },
      { signal },
    );

    el.addEventListener(
      "pointerup",
      (ev: PointerEvent) => {
        if (ev.button === 2 && this.host.hasDocument()) {
          const rect = el.getBoundingClientRect();
          const plot = this.host.getPlotRect();
          this.host.onRightClick(
            ev.clientX,
            ev.clientY,
            ev.clientX - rect.left - plot.x,
            ev.clientY - rect.top - plot.y,
          );
          return;
        }

        if (this.dragMode === "none" || !this.host.hasDocument()) return;
        const plot = this.host.getPlotRect();
        const vp = this.host.getViewport();
        const mode = this.dragMode;
        const moved = this.dragMoved;
        const movedSelection = this.moveCurSel;
        this.dragMode = "none";
        this.resizeHandle = "none";
        this.moveOrigSel = null;
        this.moveCurSel = null;
        this.dragMoved = false;
        this.syncDragVisual();
        if (el.hasPointerCapture(ev.pointerId)) el.releasePointerCapture(ev.pointerId);
        const rect = el.getBoundingClientRect();
        this.setSelectionModHeld(ev.altKey || ev.ctrlKey || ev.metaKey);
        this.updateCursor(
          ev.clientX - rect.left - plot.x,
          ev.clientY - rect.top - plot.y,
          plot,
          ev.altKey || ev.ctrlKey || ev.metaKey,
        );

        if (!moved && mode === "pan") {
          this.host.onSeekClick(vp.plotXToTime(this.dragStartX, plot.w));
          return;
        }

        if (!moved && mode === "box_zoom") {
          if (!this.host.isWaveformMode?.()) {
            this.host.onShiftClick(vp.screenYToFreq(this.dragStartY, plot.h));
          }
          return;
        }

        if (moved && (mode === "move_selection" || mode === "resize_selection") && movedSelection) {
          this.host.onLoopBandSelect(movedSelection, true);
          this.host.onDirty();
          return;
        }

        if (moved && mode === "time_select") {
          const x0 = Math.min(this.dragStartX, this.dragCurX);
          const x1 = Math.max(this.dragStartX, this.dragCurX);
          if (x1 - x0 > 6) {
            const t0 = vp.plotXToTime(x0, plot.w);
            const t1 = vp.plotXToTime(x1, plot.w);
            if (t1 - t0 >= MIN_SELECTION_SEC) {
              this.host.onLoopBandSelect({ t0, t1, f0: 0, f1: vp.nyquistHz, hasFreqBand: false }, false);
            }
          }
          this.host.onDirty();
          return;
        }

        if (moved && (mode === "box_zoom" || mode === "loop_band")) {
          const isWave = Boolean(this.host.isWaveformMode?.());
          const x0 = Math.min(this.dragStartX, this.dragCurX);
          const x1 = Math.max(this.dragStartX, this.dragCurX);
          const y0 = Math.min(this.dragStartY, this.dragCurY);
          const y1 = Math.max(this.dragStartY, this.dragCurY);
          if (x1 - x0 > 6 && (isWave || y1 - y0 > 6)) {
            const t0 = vp.plotXToTime(x0, plot.w);
            const t1 = vp.plotXToTime(x1, plot.w);
            const fHi = vp.screenYToFreq(y0, plot.h);
            const fLo = vp.screenYToFreq(y1, plot.h);
            if (mode === "box_zoom") {
              this.host.onSmoothBoxZoom(t0, t1, fLo, fHi);
            } else if (t1 - t0 >= MIN_SELECTION_SEC) {
              this.host.onLoopBandSelect({ t0, t1, f0: fLo, f1: fHi, hasFreqBand: true }, false);
            }
          }
        }
        this.host.onDirty();
      },
      { signal },
    );

    el.addEventListener(
      "pointercancel",
      () => {
        this.cancelActiveDrag();
      },
      { signal },
    );
    el.addEventListener(
      "lostpointercapture",
      () => {
        this.cancelActiveDrag();
      },
      { signal },
    );
    el.addEventListener("pointerleave", () => this.host.onPointerLeave(), { signal });
    el.addEventListener(
      "dblclick",
      (ev: MouseEvent) => {
        if (!this.host.hasDocument()) return;
        const rect = el.getBoundingClientRect();
        const plot = this.host.getPlotRect();
        const mx = ev.clientX - rect.left - plot.x;
        const my = ev.clientY - rect.top - plot.y;

        // Double-clicking an axis resets only that axis (full 2D reset lives on the Overview strip / 0 key)
        if (mx < 0 && mx >= -plot.x && my >= 0 && my <= plot.h) {
          this.host.onResetFreqZoom();
          return;
        }
        if (my > plot.h && mx >= 0 && mx <= plot.w) {
          this.host.onResetTimeZoom();
          return;
        }

        if (mx >= 0 && mx <= plot.w && my >= 0 && my <= plot.h) {
          const vp = this.host.getViewport();
          const sel = this.host.getActiveSelection();
          let inSelection = false;
          if (sel) {
            const x0 = vp.timeToPlotX(sel.t0, plot.w);
            const x1 = vp.timeToPlotX(sel.t1, plot.w);
            const pad = 10;
            const inX = mx >= Math.min(x0, x1) - pad && mx <= Math.max(x0, x1) + pad;
            let inY = true;
            if (sel.hasFreqBand) {
              const y0 = vp.freqToPlotY(sel.f1, plot.h);
              const y1 = vp.freqToPlotY(sel.f0, plot.h);
              inY = my >= Math.min(y0, y1) - pad && my <= Math.max(y0, y1) + pad;
            }
            inSelection = inX && inY;
          }

          const isWave = Boolean(this.host.isWaveformMode?.());
          const mod: PlotDoubleClickMod =
            ev.altKey && !isWave ? "alt" : ev.ctrlKey || ev.metaKey ? "ctrl" : "none";
          const action = resolvePlotDoubleClick(mod, sel, inSelection, vp);
          if (action.kind === "zoom_to_selection") {
            this.host.onZoomToSelection();
          } else if (action.kind === "set_selection") {
            this.host.onLoopBandSelect(action.box, action.isEdit);
            this.host.onDirty();
          }
        }
      },
      { signal },
    );
    el.addEventListener("contextmenu", (ev: MouseEvent) => ev.preventDefault(), { signal });
  }
}
