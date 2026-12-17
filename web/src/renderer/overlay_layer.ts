import { type ColormapId, formatFreqHz, formatTimeSec } from "../bridge/protocol";
import { type PlotRect, drawColorbar, drawFrequencyAxis, drawTimeAxis } from "./axis_drawing";
import type { CrosshairReadout } from "./spectrogram_renderer";
import type { Viewport } from "./viewport";

export interface DragVisualState {
  active: boolean;
  isZoom: boolean;
  startX: number;
  startY: number;
  curX: number;
  curY: number;
}

/**
 * Manages the 2D spectrogram overlay canvas:
 * - Offscreen static cache (axes, gridlines, piano markers, colorbar) for zero-overhead 240fps playback
 * - Dynamic layer (playhead cursor, A-B loop/bandpass box, rubberband drag box, floating crosshair HUD)
 */
export class OverlayLayer {
  readonly staticCanvas: HTMLCanvasElement;
  private readonly canvas: HTMLCanvasElement;
  private readonly ctx: CanvasRenderingContext2D;
  private readonly staticCtx: CanvasRenderingContext2D;
  private staticDirty = true;

  constructor(canvas: HTMLCanvasElement) {
    this.canvas = canvas;
    const ctx = canvas.getContext("2d");
    if (!ctx) throw new Error("2D overlay canvas unavailable");
    this.ctx = ctx;

    this.staticCanvas = document.createElement("canvas");
    const sctx = this.staticCanvas.getContext("2d");
    if (!sctx) throw new Error("Static overlay offscreen canvas unavailable");
    this.staticCtx = sctx;
  }

  resize(pw: number, ph: number): void {
    if (this.canvas.width !== pw || this.canvas.height !== ph) {
      this.canvas.width = pw;
      this.canvas.height = ph;
    }
    if (this.staticCanvas.width !== pw || this.staticCanvas.height !== ph) {
      this.staticCanvas.width = pw;
      this.staticCanvas.height = ph;
    }
    this.staticDirty = true;
  }

  invalidateStatic(): void {
    this.staticDirty = true;
  }

  rebuildStatic(
    plot: PlotRect,
    cssWidth: number,
    cssHeight: number,
    dpr: number,
    viewport: Viewport,
    colormap: ColormapId,
    floorDb: number,
    ceilingDb: number,
    gamma: number,
    showGrid: boolean,
    showPianoNotes: boolean,
    hasDoc: boolean,
    stereoPanMode = false,
  ): void {
    this.staticDirty = false;
    const ctx = this.staticCtx;
    ctx.save();
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, cssWidth, cssHeight);

    ctx.strokeStyle = "rgba(148, 163, 184, 0.25)";
    ctx.lineWidth = 1;
    ctx.strokeRect(plot.x - 0.5, plot.y - 0.5, plot.w + 1, plot.h + 1);

    drawColorbar(ctx, plot, colormap, floorDb, ceilingDb, gamma, stereoPanMode);
    if (hasDoc) {
      drawFrequencyAxis(
        ctx,
        plot,
        viewport.fMin,
        viewport.fMax,
        viewport.freqScale,
        showGrid,
        showPianoNotes,
        (hz, h) => viewport.freqToPlotY(hz, h),
      );
      drawTimeAxis(ctx, plot, viewport.tStart, viewport.tEnd, showGrid, (t, w) =>
        viewport.timeToPlotX(t, w),
      );
    }
    ctx.restore();
  }

  render(
    plot: PlotRect,
    cssWidth: number,
    cssHeight: number,
    dpr: number,
    viewport: Viewport,
    colormap: ColormapId,
    floorDb: number,
    ceilingDb: number,
    gamma: number,
    showGrid: boolean,
    showPianoNotes: boolean,
    hasDoc: boolean,
    playheadSec: number,
    loopRange: [number, number] | null,
    bandpassRange: [number, number] | null,
    drag: DragVisualState,
    crosshair: CrosshairReadout,
    pointerPlotX: number,
    pointerPlotY: number,
    stereoPanMode = false,
    showHarmonics = false,
  ): void {
    if (this.staticDirty) {
      this.rebuildStatic(
        plot,
        cssWidth,
        cssHeight,
        dpr,
        viewport,
        colormap,
        floorDb,
        ceilingDb,
        gamma,
        showGrid,
        showPianoNotes,
        hasDoc,
        stereoPanMode,
      );
    }

    const ctx = this.ctx;
    ctx.save();
    ctx.setTransform(1, 0, 0, 1, 0, 0);
    ctx.clearRect(0, 0, this.canvas.width, this.canvas.height);
    ctx.drawImage(this.staticCanvas, 0, 0);

    if (!hasDoc) {
      ctx.restore();
      return;
    }

    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.save();
    ctx.beginPath();
    ctx.rect(plot.x, plot.y, plot.w, plot.h);
    ctx.clip();

    // A-B Loop & Bandpass Solo highlight
    if (loopRange) {
      const lx0 = plot.x + viewport.timeToPlotX(loopRange[0], plot.w);
      const lx1 = plot.x + viewport.timeToPlotX(loopRange[1], plot.w);
      const ly0 = bandpassRange ? plot.y + viewport.freqToPlotY(bandpassRange[1], plot.h) : plot.y;
      const ly1 = bandpassRange ? plot.y + viewport.freqToPlotY(bandpassRange[0], plot.h) : plot.y + plot.h;
      ctx.fillStyle = "rgba(56, 189, 248, 0.12)";
      ctx.fillRect(lx0, ly0, lx1 - lx0, ly1 - ly0);
      ctx.strokeStyle = "rgba(56, 189, 248, 0.85)";
      ctx.lineWidth = 1.5;
      ctx.setLineDash([5, 3]);
      ctx.strokeRect(lx0, ly0, lx1 - lx0, ly1 - ly0);
      ctx.setLineDash([]);
    }

    // Active drag selection rectangle (Shift+Drag box zoom or Alt+Drag solo/loop)
    if (drag.active) {
      const rx = plot.x + Math.min(drag.startX, drag.curX);
      const ry = plot.y + Math.min(drag.startY, drag.curY);
      const rw = Math.abs(drag.curX - drag.startX);
      const rh = Math.abs(drag.curY - drag.startY);
      ctx.fillStyle = drag.isZoom ? "rgba(245, 158, 11, 0.15)" : "rgba(56, 189, 248, 0.16)";
      ctx.strokeStyle = drag.isZoom ? "#f59e0b" : "#38bdf8";
      ctx.lineWidth = 1.5;
      ctx.fillRect(rx, ry, rw, rh);
      ctx.strokeRect(rx, ry, rw, rh);
    }

    // Playhead cursor
    if (playheadSec >= viewport.tStart && playheadSec <= viewport.tEnd) {
      const px = plot.x + viewport.timeToPlotX(playheadSec, plot.w);
      ctx.strokeStyle = "#22d3ee";
      ctx.lineWidth = 1.5;
      ctx.beginPath();
      ctx.moveTo(px, plot.y);
      ctx.lineTo(px, plot.y + plot.h);
      ctx.stroke();

      ctx.fillStyle = "#22d3ee";
      ctx.beginPath();
      ctx.moveTo(px - 5, plot.y);
      ctx.lineTo(px + 5, plot.y);
      ctx.lineTo(px, plot.y + 7);
      ctx.closePath();
      ctx.fill();
    }

    // Crosshair lines + optional Harmonic Cursor (1/2f, 2f..8f) + floating HUD pill
    if (crosshair.active) {
      const cx = plot.x + pointerPlotX;
      const cy = plot.y + pointerPlotY;

      if (showHarmonics && crosshair.freqHz >= 20) {
        const f0 = crosshair.freqHz;
        ctx.save();
        ctx.beginPath();
        ctx.rect(plot.x, plot.y, plot.w, plot.h);
        ctx.clip();

        ctx.font = "600 9.5px 'Cascadia Mono', ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
        ctx.textAlign = "right";
        ctx.textBaseline = "middle";

        const partials: { mult: number; label: string; color: string; labelBg: string }[] = [
          { mult: 0.5, label: "½f", color: "rgba(56, 189, 248, 0.36)", labelBg: "rgba(14, 116, 144, 0.72)" },
        ];
        for (let k = 2; k <= 8; k++) {
          const alpha = Math.max(0.22, 0.68 - (k - 2) * 0.075);
          partials.push({
            mult: k,
            label: `${k}f`,
            color: `rgba(251, 191, 36, ${alpha.toFixed(2)})`,
            labelBg: "rgba(120, 53, 15, 0.78)",
          });
        }

        let lastLabelY = -1e9;
        for (let i = 0; i < partials.length; i++) {
          const p = partials[i]!;
          const fh = f0 * p.mult;
          if (fh < viewport.fMin || fh > viewport.fMax) continue;
          const hy = plot.y + viewport.freqToPlotY(fh, plot.h);
          if (hy < plot.y + 1 || hy > plot.y + plot.h - 1) continue;

          // Harmonic horizontal reference line
          ctx.strokeStyle = p.color;
          ctx.lineWidth = p.mult === 2 ? 1.15 : 0.9;
          ctx.setLineDash(p.mult < 1 ? [2, 4] : [4, 4]);
          ctx.beginPath();
          ctx.moveTo(plot.x, hy);
          ctx.lineTo(plot.x + plot.w, hy);
          ctx.stroke();

          // Small diamond marker along the cursor X vertical line
          ctx.setLineDash([]);
          ctx.fillStyle = p.color;
          ctx.beginPath();
          ctx.moveTo(cx, hy - 3);
          ctx.lineTo(cx + 3, hy);
          ctx.lineTo(cx, hy + 3);
          ctx.lineTo(cx - 3, hy);
          ctx.closePath();
          ctx.fill();

          // Right-edge harmonic badge (skip if too close to previous badge)
          if (Math.abs(hy - lastLabelY) >= 14) {
            lastLabelY = hy;
            const lw = ctx.measureText(p.label).width + 8;
            const lx = plot.x + plot.w - lw - 4;
            ctx.fillStyle = p.labelBg;
            ctx.beginPath();
            ctx.roundRect(lx, hy - 7, lw, 14, 3);
            ctx.fill();
            ctx.fillStyle = p.mult < 1 ? "#bae6fd" : "#fef3c7";
            ctx.fillText(p.label, plot.x + plot.w - 8, hy + 0.5);
          }
        }
        ctx.restore();
      }

      ctx.strokeStyle = "rgba(248, 250, 252, 0.45)";
      ctx.lineWidth = 1;
      ctx.setLineDash([3, 3]);
      ctx.beginPath();
      ctx.moveTo(cx, plot.y);
      ctx.lineTo(cx, plot.y + plot.h);
      ctx.moveTo(plot.x, cy);
      ctx.lineTo(plot.x + plot.w, cy);
      ctx.stroke();
      ctx.setLineDash([]);

      const dbText = crosshair.db !== null ? `${crosshair.db.toFixed(1)} dBFS` : "— dBFS";
      const panText =
        crosshair.pan !== undefined && crosshair.pan !== null
          ? Math.abs(crosshair.pan) < 0.04
            ? "  •  C"
            : crosshair.pan < 0
              ? `  •  L ${Math.round(-crosshair.pan * 100)}%`
              : `  •  R ${Math.round(crosshair.pan * 100)}%`
          : "";
      const line1 = `${formatTimeSec(crosshair.timeSec, true)}  •  ${formatFreqHz(crosshair.freqHz)}`;
      const line2 = `${dbText}  •  ${crosshair.pitch}${panText}`;
      ctx.font = "500 11px 'Cascadia Mono', ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
      ctx.textAlign = "left";
      ctx.textBaseline = "middle";
      const padX = 10;
      const boxW = Math.max(ctx.measureText(line1).width, ctx.measureText(line2).width) + padX * 2;
      const boxH = 40;
      let bx = cx + 14;
      let by = cy - boxH - 10;
      if (bx + boxW > plot.x + plot.w - 6) bx = cx - boxW - 14;
      if (bx < plot.x + 6) bx = plot.x + 6;
      if (by < plot.y + 6) by = cy + 14;
      if (by + boxH > plot.y + plot.h - 6) by = plot.y + plot.h - boxH - 6;

      ctx.fillStyle = "rgba(11, 13, 18, 0.9)";
      ctx.strokeStyle = "rgba(148, 163, 184, 0.35)";
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.roundRect(bx, by, boxW, boxH, 6);
      ctx.fill();
      ctx.stroke();

      ctx.fillStyle = "#f8fafc";
      ctx.fillText(line1, bx + padX, by + 13);
      ctx.fillStyle = "#fbbf24";
      ctx.fillText(line2, bx + padX, by + 28);
    }

    ctx.restore();
    ctx.restore();
  }
}
