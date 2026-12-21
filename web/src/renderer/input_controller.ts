import type { PlotRect } from "./axis_drawing";
import type { DragVisualState } from "./overlay_layer";
import type { SelectionBox } from "./spectrogram_renderer";
import type { Viewport } from "./viewport";

interface InputHost {
  hasDocument(): boolean;
  getPlotRect(): PlotRect;
  getViewport(): Viewport;
  getActiveSelection(): SelectionBox | null;
  onViewportChanged(): void;
  onPointerHover(plotX: number, plotY: number): void;
  onPointerLeave(): void;
  onSeekClick(timeSec: number): void;
  onSelectionMovePreview(box: SelectionBox): void;
  onLoopBandSelect(box: SelectionBox): void;
  onRightClick(clientX: number, clientY: number, plotX: number, plotY: number): void;
  onZoomToSelection(): void;
  onResetZoom(): void;
  onDirty(): void;
}

/**
 * Handles all mouse/pointer/wheel gestures on the spectrogram & axis canvases.
 */
export class InputController {
  private readonly overlay: HTMLCanvasElement;
  private readonly host: InputHost;

  private dragMode:
    "none" | "pan" | "pan_time" | "pan_freq" | "box_zoom" | "loop_band" | "time_select" | "move_selection" =
    "none";
  private dragStartX = 0;
  private dragStartY = 0;
  private dragCurX = 0;
  private dragCurY = 0;
  private origTStart = 0;
  private origTEnd = 0;
  private origFMin = 0;
  private origFMax = 0;
  private moveOrigSel: SelectionBox | null = null;
  private moveStartTime = 0;
  private moveStartFreq = 0;
  private moveCurSel: SelectionBox | null = null;
  private dragMoved = false;

  readonly dragVisual: DragVisualState = {
    active: false,
    isZoom: false,
    isTimeOnly: false,
    startX: 0,
    startY: 0,
    curX: 0,
    curY: 0,
  };

  constructor(overlay: HTMLCanvasElement, host: InputHost) {
    this.overlay = overlay;
    this.host = host;
    this.bind();
  }

  cancelActiveDrag(): boolean {
    if (this.dragMode === "none") return false;
    if (this.dragMode === "move_selection" && this.moveOrigSel) {
      this.host.onSelectionMovePreview(this.moveOrigSel);
    }
    this.dragMode = "none";
    this.moveOrigSel = null;
    this.moveCurSel = null;
    this.dragMoved = false;
    this.syncDragVisual();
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
  }

  private isInsideSelection(sel: SelectionBox, t: number, hz: number): boolean {
    if (t < sel.t0 || t > sel.t1) return false;
    if (!sel.hasFreqBand) return true;
    return hz >= sel.f0 && hz <= sel.f1;
  }

  private computeMovedSelection(curT: number, curHz: number): SelectionBox | null {
    const orig = this.moveOrigSel;
    if (!orig) return null;
    const vp = this.host.getViewport();

    const tSpan = orig.t1 - orig.t0;
    const dt = curT - this.moveStartTime;
    const t0 = Math.max(0, Math.min(Math.max(0, vp.durationSec - tSpan), orig.t0 + dt));
    const t1 = t0 + tSpan;

    if (!orig.hasFreqBand) {
      return { t0, t1, f0: orig.f0, f1: orig.f1, hasFreqBand: false };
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

  private updateCursor(mx: number, my: number, plot: PlotRect, altOrCtrl: boolean): void {
    if (this.dragMode === "pan_freq") {
      this.overlay.style.cursor = "ns-resize";
      return;
    }
    if (this.dragMode === "pan_time") {
      this.overlay.style.cursor = "ew-resize";
      return;
    }
    if (this.dragMode === "move_selection") {
      this.overlay.style.cursor = "grabbing";
      return;
    }
    if (!this.host.hasDocument()) {
      this.overlay.style.cursor = "crosshair";
      return;
    }
    const onFreqAxis = mx < 0 && mx >= -plot.x && my >= 0 && my <= plot.h;
    const onTimeAxis = my > plot.h && mx >= 0 && mx <= plot.w;
    if (onFreqAxis) {
      this.overlay.style.cursor = "ns-resize";
      return;
    }
    if (onTimeAxis) {
      this.overlay.style.cursor = "ew-resize";
      return;
    }
    if (altOrCtrl && mx >= 0 && mx <= plot.w && my >= 0 && my <= plot.h) {
      const sel = this.host.getActiveSelection();
      if (sel) {
        const vp = this.host.getViewport();
        if (this.isInsideSelection(sel, vp.plotXToTime(mx, plot.w), vp.screenYToFreq(my, plot.h))) {
          this.overlay.style.cursor = "grab";
          return;
        }
      }
    }
    this.overlay.style.cursor = "crosshair";
  }

  private bind(): void {
    const el = this.overlay;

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

        if (ev.shiftKey && !ev.ctrlKey) {
          const delta = (ev.deltaY > 0 ? 1 : -1) * (vp.tEnd - vp.tStart) * 0.12;
          vp.tStart += delta;
          vp.tEnd += delta;
          vp.clamp();
          this.host.onViewportChanged();
          return;
        }

        const factor = ev.deltaY > 0 ? 1.22 : 1 / 1.22;
        if (ev.ctrlKey || mx < 0) {
          const anchorHz = vp.screenYToFreq(Math.min(plot.h, Math.max(0, my)), plot.h);
          vp.zoomFreq(factor, anchorHz);
        } else {
          const anchorT = vp.plotXToTime(Math.min(plot.w, Math.max(0, mx)), plot.w);
          vp.zoomTime(factor, anchorT);
        }
        this.host.onViewportChanged();
      },
      { passive: false },
    );

    el.addEventListener("pointerdown", (ev: PointerEvent) => {
      if (!this.host.hasDocument() || ev.button !== 0) return;
      const rect = el.getBoundingClientRect();
      const plot = this.host.getPlotRect();
      const mx = ev.clientX - rect.left - plot.x;
      const my = ev.clientY - rect.top - plot.y;

      const onFreqAxis = mx < 0 && mx >= -plot.x && my >= 0 && my <= plot.h;
      const onTimeAxis = my > plot.h && mx >= 0 && mx <= plot.w;
      const inPlot = mx >= 0 && mx <= plot.w && my >= 0 && my <= plot.h;
      if (!inPlot && !onFreqAxis && !onTimeAxis) return;

      const vp = this.host.getViewport();
      el.setPointerCapture(ev.pointerId);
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

      if (onFreqAxis) {
        this.dragMode = "pan_freq";
      } else if (onTimeAxis) {
        this.dragMode = "pan_time";
      } else if (ev.shiftKey) {
        this.dragMode = "box_zoom";
      } else if (ev.altKey || ev.ctrlKey || ev.metaKey) {
        const sel = this.host.getActiveSelection();
        const clickT = vp.plotXToTime(mx, plot.w);
        const clickHz = vp.screenYToFreq(my, plot.h);
        if (sel && this.isInsideSelection(sel, clickT, clickHz)) {
          this.dragMode = "move_selection";
          this.moveOrigSel = { ...sel };
          this.moveCurSel = { ...sel };
          this.moveStartTime = clickT;
          this.moveStartFreq = clickHz;
        } else if (ev.altKey) {
          this.dragMode = "loop_band";
        } else {
          this.dragMode = "time_select";
        }
      } else {
        this.dragMode = "pan";
      }

      this.syncDragVisual();
      this.updateCursor(mx, my, plot, ev.altKey || ev.ctrlKey || ev.metaKey);
      this.host.onDirty();
    });

    el.addEventListener("pointermove", (ev: PointerEvent) => {
      const rect = el.getBoundingClientRect();
      const plot = this.host.getPlotRect();
      const mx = ev.clientX - rect.left - plot.x;
      const my = ev.clientY - rect.top - plot.y;

      if (this.dragMode !== "none" && this.host.hasDocument()) {
        const dx = mx - this.dragStartX;
        const dy = my - this.dragStartY;
        if (Math.abs(dx) > 3 || Math.abs(dy) > 3) this.dragMoved = true;
        this.dragCurX = Math.min(plot.w, Math.max(0, mx));
        this.dragCurY = Math.min(plot.h, Math.max(0, my));
        this.syncDragVisual();

        if (this.dragMoved) {
          if (this.dragMode === "pan") {
            this.host
              .getViewport()
              .panFromOrigin(
                this.origTStart,
                this.origTEnd,
                this.origFMin,
                this.origFMax,
                dx,
                dy,
                plot.w,
                plot.h,
              );
            this.host.onViewportChanged();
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
            this.host.onViewportChanged();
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
            this.host.onViewportChanged();
          } else if (this.dragMode === "move_selection") {
            const vp = this.host.getViewport();
            const movedBox = this.computeMovedSelection(
              vp.plotXToTime(this.dragCurX, plot.w),
              vp.screenYToFreq(this.dragCurY, plot.h),
            );
            if (movedBox) {
              this.moveCurSel = movedBox;
              this.host.onSelectionMovePreview(movedBox);
            }
          }
        }
      }

      this.updateCursor(mx, my, plot, ev.altKey || ev.ctrlKey || ev.metaKey);
      this.host.onPointerHover(mx, my);
    });

    el.addEventListener("pointerup", (ev: PointerEvent) => {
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
      this.moveOrigSel = null;
      this.moveCurSel = null;
      this.dragMoved = false;
      this.syncDragVisual();
      if (el.hasPointerCapture(ev.pointerId)) el.releasePointerCapture(ev.pointerId);
      const rect = el.getBoundingClientRect();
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

      if (moved && mode === "move_selection" && movedSelection) {
        this.host.onLoopBandSelect(movedSelection);
        this.host.onDirty();
        return;
      }

      if (moved && mode === "time_select") {
        const x0 = Math.min(this.dragStartX, this.dragCurX);
        const x1 = Math.max(this.dragStartX, this.dragCurX);
        if (x1 - x0 > 6) {
          const t0 = vp.plotXToTime(x0, plot.w);
          const t1 = vp.plotXToTime(x1, plot.w);
          this.host.onLoopBandSelect({ t0, t1, f0: 0, f1: vp.nyquistHz, hasFreqBand: false });
        }
        this.host.onDirty();
        return;
      }

      if (moved && (mode === "box_zoom" || mode === "loop_band")) {
        const x0 = Math.min(this.dragStartX, this.dragCurX);
        const x1 = Math.max(this.dragStartX, this.dragCurX);
        const y0 = Math.min(this.dragStartY, this.dragCurY);
        const y1 = Math.max(this.dragStartY, this.dragCurY);
        if (x1 - x0 > 6 && y1 - y0 > 6) {
          const t0 = vp.plotXToTime(x0, plot.w);
          const t1 = vp.plotXToTime(x1, plot.w);
          const fHi = vp.screenYToFreq(y0, plot.h);
          const fLo = vp.screenYToFreq(y1, plot.h);
          if (mode === "box_zoom") {
            vp.tStart = t0;
            vp.tEnd = t1;
            vp.fMin = fLo;
            vp.fMax = fHi;
            vp.clamp();
            this.host.onViewportChanged();
          } else {
            this.host.onLoopBandSelect({ t0, t1, f0: fLo, f1: fHi, hasFreqBand: true });
          }
        }
      }
      this.host.onDirty();
    });

    el.addEventListener("pointerleave", () => this.host.onPointerLeave());
    el.addEventListener("dblclick", (ev: MouseEvent) => {
      const sel = this.host.getActiveSelection();
      if (sel && this.host.hasDocument()) {
        const rect = el.getBoundingClientRect();
        const plot = this.host.getPlotRect();
        const mx = ev.clientX - rect.left - plot.x;
        const my = ev.clientY - rect.top - plot.y;
        const vp = this.host.getViewport();
        if (mx >= 0 && mx <= plot.w && my >= 0 && my <= plot.h) {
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
          if (inX && inY) {
            this.host.onZoomToSelection();
            return;
          }
        }
      }
      this.host.onResetZoom();
    });
    el.addEventListener("contextmenu", (ev: MouseEvent) => ev.preventDefault());
  }
}
