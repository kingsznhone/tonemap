import type { PlotRect } from "./axis_drawing";
import type { DragVisualState } from "./overlay_layer";
import type { SelectionBox } from "./spectrogram_renderer";
import type { Viewport } from "./viewport";

export interface InputHost {
  hasDocument(): boolean;
  getPlotRect(): PlotRect;
  getViewport(): Viewport;
  onViewportChanged(): void;
  onPointerHover(plotX: number, plotY: number): void;
  onPointerLeave(): void;
  onSeekClick(timeSec: number): void;
  onLoopBandSelect(box: SelectionBox): void;
  onRightClick(clientX: number, clientY: number, plotX: number, plotY: number): void;
  onResetZoom(): void;
  onDirty(): void;
}

/**
 * Handles all mouse/pointer/wheel/minimap gestures on the spectrogram & minimap canvases.
 */
export class InputController {
  private readonly overlay: HTMLCanvasElement;
  private readonly minimap: HTMLCanvasElement | null;
  private readonly host: InputHost;

  private dragMode: "none" | "pan" | "box_zoom" | "loop_band" = "none";
  private dragStartX = 0;
  private dragStartY = 0;
  private dragCurX = 0;
  private dragCurY = 0;
  private origTStart = 0;
  private origTEnd = 0;
  private origFMin = 0;
  private origFMax = 0;
  private dragMoved = false;
  private minimapDragging = false;

  readonly dragVisual: DragVisualState = {
    active: false,
    isZoom: false,
    startX: 0,
    startY: 0,
    curX: 0,
    curY: 0,
  };

  constructor(overlay: HTMLCanvasElement, minimap: HTMLCanvasElement | null, host: InputHost) {
    this.overlay = overlay;
    this.minimap = minimap;
    this.host = host;
    this.bind();
  }

  cancelActiveDrag(): boolean {
    if (this.dragMode === "none") return false;
    this.dragMode = "none";
    this.dragMoved = false;
    this.syncDragVisual();
    this.host.onDirty();
    return true;
  }

  private syncDragVisual(): void {
    this.dragVisual.active =
      this.dragMoved && (this.dragMode === "box_zoom" || this.dragMode === "loop_band");
    this.dragVisual.isZoom = this.dragMode === "box_zoom";
    this.dragVisual.startX = this.dragStartX;
    this.dragVisual.startY = this.dragStartY;
    this.dragVisual.curX = this.dragCurX;
    this.dragVisual.curY = this.dragCurY;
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
      if (mx < 0 || mx > plot.w || my < 0 || my > plot.h) return;

      const vp = this.host.getViewport();
      el.setPointerCapture(ev.pointerId);
      this.dragStartX = mx;
      this.dragStartY = my;
      this.dragCurX = mx;
      this.dragCurY = my;
      this.origTStart = vp.tStart;
      this.origTEnd = vp.tEnd;
      this.origFMin = vp.fMin;
      this.origFMax = vp.fMax;
      this.dragMoved = false;
      this.dragMode = ev.shiftKey ? "box_zoom" : ev.altKey ? "loop_band" : "pan";
      this.syncDragVisual();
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

        if (this.dragMode === "pan" && this.dragMoved) {
          this.host.getViewport().panFromOrigin(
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
        }
      }

      this.host.onPointerHover(mx, my);
    });

    el.addEventListener("pointerup", (ev: PointerEvent) => {
      if (ev.button === 2 && this.host.hasDocument()) {
        const rect = el.getBoundingClientRect();
        const plot = this.host.getPlotRect();
        this.host.onRightClick(ev.clientX, ev.clientY, ev.clientX - rect.left - plot.x, ev.clientY - rect.top - plot.y);
        return;
      }

      if (this.dragMode === "none" || !this.host.hasDocument()) return;
      const plot = this.host.getPlotRect();
      const vp = this.host.getViewport();
      const mode = this.dragMode;
      const moved = this.dragMoved;
      this.dragMode = "none";
      this.dragMoved = false;
      this.syncDragVisual();
      if (el.hasPointerCapture(ev.pointerId)) el.releasePointerCapture(ev.pointerId);

      if (!moved && mode === "pan") {
        this.host.onSeekClick(vp.plotXToTime(this.dragStartX, plot.w));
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
            this.host.onLoopBandSelect({ t0, t1, f0: fLo, f1: fHi });
          }
        }
      }
      this.host.onDirty();
    });

    el.addEventListener("pointerleave", () => this.host.onPointerLeave());
    el.addEventListener("dblclick", () => this.host.onResetZoom());
    el.addEventListener("contextmenu", (ev: MouseEvent) => ev.preventDefault());

    if (this.minimap) {
      const mm = this.minimap;
      const panMinimap = (clientX: number): void => {
        if (!this.host.hasDocument()) return;
        const rect = mm.getBoundingClientRect();
        const vp = this.host.getViewport();
        const frac = Math.min(1, Math.max(0, (clientX - rect.left) / Math.max(1, rect.width)));
        const centerT = frac * vp.durationSec;
        const span = vp.tEnd - vp.tStart;
        vp.tStart = centerT - span * 0.5;
        vp.tEnd = centerT + span * 0.5;
        vp.clamp();
        this.host.onViewportChanged();
      };
      mm.addEventListener("pointerdown", (ev: PointerEvent) => {
        if (!this.host.hasDocument()) return;
        this.minimapDragging = true;
        mm.setPointerCapture(ev.pointerId);
        panMinimap(ev.clientX);
      });
      mm.addEventListener("pointermove", (ev: PointerEvent) => {
        if (this.minimapDragging) panMinimap(ev.clientX);
      });
      mm.addEventListener("pointerup", (ev: PointerEvent) => {
        this.minimapDragging = false;
        if (mm.hasPointerCapture(ev.pointerId)) mm.releasePointerCapture(ev.pointerId);
      });
    }
  }
}
