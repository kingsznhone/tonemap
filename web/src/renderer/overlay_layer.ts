import {
  type ChannelMode,
  type ColormapId,
  type WaveformFrame,
  formatFreqHz,
  formatNoteNameOnly,
  formatPitchNote,
  formatTimeSec,
  snapFreqToSemitone,
} from "../bridge/protocol";
import { type PlotRect, drawColorbar, drawFrequencyAxis, drawTimeAxis } from "./axis_drawing";
import type { CrosshairReadout } from "./spectrogram_renderer";
import type { Viewport } from "./viewport";
import type { WaveYAxisUnit, WaveformHoverInfo, WaveformViewLayer } from "./waveform_view_layer";

export interface DragVisualState {
  active: boolean;
  isZoom: boolean;
  isTimeOnly: boolean;
  startX: number;
  startY: number;
  curX: number;
  curY: number;
  editSelection: {
    t0: number;
    t1: number;
    f0: number;
    f1: number;
    hasFreqBand: boolean;
  } | null;
}

function formatDeltaSec(dt: number): string {
  if (dt < 1.0) return `${(dt * 1000).toFixed(1)} ms`;
  if (dt < 60.0) return `${dt.toFixed(3)} s`;
  return formatTimeSec(dt, true);
}

function formatIntervalSpan(fLo: number, fHi: number): string {
  if (fLo < 16 || fHi <= fLo * 1.003) return "";
  const st = 12 * Math.log2(fHi / fLo);
  return st >= 12 ? `  •  ${(st / 12).toFixed(2)} oct` : `  •  ${st.toFixed(1)} st`;
}

/**
 * Formats musical tempo readout with 0.1 BPM precision across 1 / 2 / 4 / 8 / 16 beat selections
 * (extending down to slow tempos & full multi-bar loops up to 32 seconds).
 * In full HUD mode (`compact = false`), displays half-time / double-time pairs (e.g. `8b 70.0 / 16b 140.0 BPM`)
 * whenever the 2x/0.5x neighbor also lies within the common musical tempo range (50–190 BPM).
 */
function formatBeatBpm(dt: number, compact = false): string {
  if (dt < 0.2 || dt > 32.0) return "";
  const bpm1 = 60 / dt;
  if (bpm1 >= 60 && bpm1 <= 240) {
    if (compact) return `${bpm1.toFixed(1)} BPM`;
    if (bpm1 <= 95) {
      return `1b ${bpm1.toFixed(1)} / 2b ${(bpm1 * 2).toFixed(1)} BPM`;
    }
    return `${(1 / dt).toFixed(2)} Hz (${bpm1.toFixed(1)} BPM)`;
  }

  const candidates = [2, 4, 8, 16] as const;
  let bestBeats = 4;
  let bestDist = Infinity;
  for (const beats of candidates) {
    const b = bpm1 * beats;
    if (b >= 30 && b <= 240) {
      const dist = Math.abs(Math.log2(b / 115));
      if (dist < bestDist) {
        bestDist = dist;
        bestBeats = beats;
      }
    }
  }
  const multiBpm = bpm1 * bestBeats;
  if (multiBpm < 20 || multiBpm > 300) {
    return bpm1 >= 15 ? `${bpm1.toFixed(1)} BPM` : "";
  }
  if (compact) {
    return `${bestBeats}b ${multiBpm.toFixed(1)} BPM`;
  }

  // Pair with the nearest half-time or double-time octave when it is also musically plausible
  const halfBeats = bestBeats / 2;
  const halfBpm = multiBpm / 2;
  const doubleBeats = bestBeats * 2;
  const doubleBpm = multiBpm * 2;
  const hasHalf = halfBeats >= 1 && halfBpm >= 50 && halfBpm <= 190;
  const hasDouble = doubleBeats <= 16 && doubleBpm >= 50 && doubleBpm <= 190;

  let altBeats: number | null = null;
  let altBpm = 0;
  if (hasHalf && hasDouble) {
    if (Math.abs(Math.log2(halfBpm / 115)) <= Math.abs(Math.log2(doubleBpm / 115))) {
      altBeats = halfBeats;
      altBpm = halfBpm;
    } else {
      altBeats = doubleBeats;
      altBpm = doubleBpm;
    }
  } else if (hasHalf) {
    altBeats = halfBeats;
    altBpm = halfBpm;
  } else if (hasDouble) {
    altBeats = doubleBeats;
    altBpm = doubleBpm;
  }

  if (altBeats !== null) {
    const loBeats = Math.min(bestBeats, altBeats);
    const loBpm = Math.min(multiBpm, altBpm);
    const hiBeats = Math.max(bestBeats, altBeats);
    const hiBpm = Math.max(multiBpm, altBpm);
    return `${loBeats}b ${loBpm.toFixed(1)} / ${hiBeats}b ${hiBpm.toFixed(1)} BPM`;
  }
  if (bpm1 >= 15 && bpm1 < 60) {
    return `1b ${bpm1.toFixed(1)} / ${bestBeats}b ${multiBpm.toFixed(1)} BPM`;
  }
  return `${bestBeats}b ${multiBpm.toFixed(1)} BPM`;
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

  /** Draws dynamic X-axis time ticks & vertical grid onto an export canvas without dirtying `staticCanvas`. */
  drawTimeAxisForExport(
    ctx: CanvasRenderingContext2D,
    plot: PlotRect,
    dpr: number,
    viewport: Viewport,
    showGrid: boolean,
  ): void {
    ctx.save();
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    drawTimeAxis(ctx, plot, viewport.tStart, viewport.tEnd, showGrid, (t, w) => viewport.timeToPlotX(t, w));
    ctx.restore();
  }

  private rebuildStatic(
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
    pinnedHarmonicHz: number | null = null,
    snapHarmonics = false,
    pinnedHarmonicSnapped = false,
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
    // Draw X-axis time ticks & vertical grid dynamically so 240 fps continuous horizontal
    // scrolling never invalidates the static colorbar / frequency-axis offscreen cache.
    drawTimeAxis(ctx, plot, viewport.tStart, viewport.tEnd, showGrid, (t, w) => viewport.timeToPlotX(t, w));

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
      const lw = lx1 - lx0;
      const lh = ly1 - ly0;
      ctx.fillStyle = "rgba(56, 189, 248, 0.12)";
      ctx.fillRect(lx0, ly0, lw, lh);
      ctx.strokeStyle = "rgba(56, 189, 248, 0.85)";
      ctx.lineWidth = 1.5;
      ctx.setLineDash([5, 3]);
      ctx.strokeRect(lx0, ly0, lw, lh);
      ctx.setLineDash([]);

      // Compact corner badge showing locked loop duration, BPM & bandpass span
      if (!drag.active && lw >= 96 && lh >= 24) {
        const dt = Math.max(0, loopRange[1] - loopRange[0]);
        const bpmStr = formatBeatBpm(dt, true);
        const dtPart = bpmStr ? `${formatDeltaSec(dt)} (${bpmStr})` : formatDeltaSec(dt);
        const badge = bandpassRange
          ? `${dtPart}  •  ${formatFreqHz(bandpassRange[0])}–${formatFreqHz(bandpassRange[1])}`
          : dtPart;
        ctx.font = "500 10px 'Cascadia Mono', ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
        ctx.textAlign = "left";
        ctx.textBaseline = "middle";
        const bw = ctx.measureText(badge).width + 12;
        if (bw + 8 <= lw) {
          const bx = Math.max(plot.x + 4, lx0 + 4);
          const by = Math.max(plot.y + 4, ly0 + 4);
          ctx.fillStyle = "rgba(8, 15, 28, 0.56)";
          ctx.beginPath();
          ctx.roundRect(bx, by, bw, 17, 4);
          ctx.fill();
          ctx.fillStyle = "#7dd3fc";
          ctx.fillText(badge, bx + 6, by + 9);
        }
      }
    }

    // Active drag selection rectangle (Shift+Drag box zoom, Alt+Drag solo/loop, or Ctrl+Drag time-only)
    if (drag.active) {
      const rx = plot.x + Math.min(drag.startX, drag.curX);
      const ry = drag.isTimeOnly ? plot.y : plot.y + Math.min(drag.startY, drag.curY);
      const rw = Math.abs(drag.curX - drag.startX);
      const rh = drag.isTimeOnly ? plot.h : Math.abs(drag.curY - drag.startY);
      ctx.fillStyle = drag.isZoom
        ? "rgba(245, 158, 11, 0.15)"
        : drag.isTimeOnly
          ? "rgba(52, 211, 153, 0.14)"
          : "rgba(56, 189, 248, 0.16)";
      ctx.strokeStyle = drag.isZoom ? "#f59e0b" : drag.isTimeOnly ? "#34d399" : "#38bdf8";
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

    // Measurement Ruler HUD while creating, moving, or resizing a selection box (drawn above playhead)
    const activeSelectionHud = drag.active || drag.editSelection !== null;
    if (activeSelectionHud) {
      let t0: number;
      let t1: number;
      let fLo: number;
      let fHi: number;
      let isTimeOnly: boolean;
      let isZoom: boolean;

      if (drag.active) {
        const x0 = Math.min(drag.startX, drag.curX);
        const x1 = Math.max(drag.startX, drag.curX);
        const y0 = Math.min(drag.startY, drag.curY);
        const y1 = Math.max(drag.startY, drag.curY);
        t0 = viewport.plotXToTime(x0, plot.w);
        t1 = viewport.plotXToTime(x1, plot.w);
        fHi = viewport.screenYToFreq(y0, plot.h);
        fLo = viewport.screenYToFreq(y1, plot.h);
        isTimeOnly = drag.isTimeOnly;
        isZoom = drag.isZoom;
      } else {
        const edit = drag.editSelection!;
        t0 = edit.t0;
        t1 = edit.t1;
        fLo = edit.f0;
        fHi = edit.f1;
        isTimeOnly = !edit.hasFreqBand;
        isZoom = false;
      }

      const dt = Math.max(0, t1 - t0);
      const df = Math.max(0, fHi - fLo);

      let timeExtra = "";
      const bpmLabel = formatBeatBpm(dt, false);
      if (bpmLabel) {
        timeExtra = `  •  ${bpmLabel}`;
      } else if (dt >= 0.002 && dt < 0.2) {
        timeExtra = `  •  ${(1 / dt).toFixed(1)} Hz`;
      } else if (dt > 32.0 && !isTimeOnly) {
        timeExtra = `  •  ${formatTimeSec(t0, false)}–${formatTimeSec(t1, false)}`;
      }
      const rangeSuffix =
        !drag.active && !isTimeOnly && dt <= 32.0
          ? `  •  ${formatTimeSec(t0, false)}–${formatTimeSec(t1, false)}`
          : "";
      const line1 = `Δt ${formatDeltaSec(dt)}${timeExtra}${rangeSuffix}`;
      const line2 = isTimeOnly
        ? `${formatTimeSec(t0, true)} – ${formatTimeSec(t1, true)}`
        : `Δf ${formatFreqHz(df)}${formatIntervalSpan(fLo, fHi)}  (${formatFreqHz(fLo)}–${formatFreqHz(fHi)})`;

      ctx.font = "500 11px 'Cascadia Mono', ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
      ctx.textAlign = "left";
      ctx.textBaseline = "middle";
      const padX = 10;
      const boxW = Math.max(ctx.measureText(line1).width, ctx.measureText(line2).width) + padX * 2;
      const boxH = 40;
      const anchorX = plot.x + drag.curX;
      const anchorY = plot.y + drag.curY;
      let bx = drag.active && drag.curX < drag.startX ? anchorX - boxW - 12 : anchorX + 14;
      let by = drag.active && drag.curY > drag.startY ? anchorY + 12 : anchorY - boxH - 10;
      if (bx + boxW > plot.x + plot.w - 6) bx = anchorX - boxW - 14;
      if (bx < plot.x + 6) bx = plot.x + 6;
      if (by < plot.y + 6) by = anchorY + 14;
      if (by + boxH > plot.y + plot.h - 6) by = plot.y + plot.h - boxH - 6;

      ctx.fillStyle = "rgba(11, 13, 18, 0.92)";
      ctx.strokeStyle = isZoom
        ? "rgba(245, 158, 11, 0.6)"
        : isTimeOnly
          ? "rgba(52, 211, 153, 0.6)"
          : "rgba(56, 189, 248, 0.6)";
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.roundRect(bx, by, boxW, boxH, 6);
      ctx.fill();
      ctx.stroke();

      ctx.fillStyle = isZoom ? "#fbbf24" : isTimeOnly ? "#34d399" : "#38bdf8";
      ctx.fillText(line1, bx + padX, by + 13);
      ctx.fillStyle = "#f8fafc";
      ctx.fillText(line2, bx + padX, by + 28);
    }

    // Pinned Harmonic Ruler (remains anchored across full plot even when cursor leaves or during playback)
    if (pinnedHarmonicHz !== null && pinnedHarmonicHz >= 20) {
      this.drawHarmonicSeries(ctx, plot, viewport, pinnedHarmonicHz, null, true, pinnedHarmonicSnapped);
    }

    // Crosshair lines + optional Harmonic Cursor (1/2f, 2f..8f) + floating HUD pill (hidden while dragging/editing selection)
    if (crosshair.active && !activeSelectionHud) {
      const cx = plot.x + pointerPlotX;
      const shouldSnap = showHarmonics && snapHarmonics && crosshair.freqHz >= 20;
      const effectiveFreqHz = shouldSnap ? snapFreqToSemitone(crosshair.freqHz) : crosshair.freqHz;
      const cy = shouldSnap ? plot.y + viewport.freqToPlotY(effectiveFreqHz, plot.h) : plot.y + pointerPlotY;

      if (showHarmonics && effectiveFreqHz >= 20 && pinnedHarmonicHz === null) {
        this.drawHarmonicSeries(ctx, plot, viewport, effectiveFreqHz, cx, false, shouldSnap);
      }

      ctx.strokeStyle = shouldSnap ? "rgba(56, 189, 248, 0.72)" : "rgba(248, 250, 252, 0.45)";
      ctx.lineWidth = 1;
      ctx.setLineDash([3, 3]);
      ctx.beginPath();
      ctx.moveTo(cx, plot.y);
      ctx.lineTo(cx, plot.y + plot.h);
      ctx.moveTo(plot.x, cy);
      ctx.lineTo(plot.x + plot.w, cy);
      ctx.stroke();
      ctx.setLineDash([]);

      const timeText = formatTimeSec(crosshair.timeSec, true);
      const freqText = formatFreqHz(effectiveFreqHz);
      const dbText = crosshair.db !== null ? `${crosshair.db.toFixed(1)} dBFS` : "— dBFS";
      const panText =
        crosshair.pan !== undefined && crosshair.pan !== null
          ? Math.abs(crosshair.pan) < 0.04
            ? "  •  C"
            : crosshair.pan < 0
              ? `  •  L ${Math.round(-crosshair.pan * 100)}%`
              : `  •  R ${Math.round(crosshair.pan * 100)}%`
          : "";
      const snapNote = shouldSnap ? formatNoteNameOnly(effectiveFreqHz) : "";
      const pitchText = shouldSnap && snapNote ? `♪ ${snapNote} (SNAP)` : crosshair.pitch;
      const right2Text = `${pitchText}${panText}`;
      const sepText = "  •  ";
      ctx.font = "500 11px 'Cascadia Mono', ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
      ctx.textAlign = "left";
      ctx.textBaseline = "middle";
      const padX = 10;
      const sepW = ctx.measureText(sepText).width;
      const leftColW = Math.max(ctx.measureText(timeText).width, ctx.measureText(dbText).width);
      const rightColW = Math.max(ctx.measureText(freqText).width, ctx.measureText(right2Text).width);
      const boxW = leftColW + sepW + rightColW + padX * 2;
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

      const colLeftX = bx + padX;
      const colSepX = colLeftX + leftColW;
      const colRightX = colSepX + sepW;

      ctx.fillStyle = "#f8fafc";
      ctx.fillText(timeText, colLeftX, by + 13);
      ctx.fillText(sepText, colSepX, by + 13);
      ctx.fillText(freqText, colRightX, by + 13);

      ctx.fillStyle = "#fbbf24";
      ctx.fillText(dbText, colLeftX, by + 28);
      ctx.fillText(sepText, colSepX, by + 28);
      ctx.fillText(right2Text, colRightX, by + 28);
    }

    ctx.restore();
    ctx.restore();
  }

  private drawHarmonicSeries(
    ctx: CanvasRenderingContext2D,
    plot: PlotRect,
    viewport: Viewport,
    f0: number,
    cx: number | null,
    isPinned: boolean,
    isSnapped: boolean,
  ): void {
    ctx.save();
    ctx.beginPath();
    ctx.rect(plot.x, plot.y, plot.w, plot.h);
    ctx.clip();

    ctx.font = "600 9.5px 'Cascadia Mono', ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
    ctx.textBaseline = "middle";

    const partials: { mult: number; label: string; color: string; labelBg: string; isBase?: boolean }[] = [
      {
        mult: 0.5,
        label: "½f",
        color: isPinned ? "rgba(56, 189, 248, 0.48)" : "rgba(56, 189, 248, 0.36)",
        labelBg: "rgba(14, 116, 144, 0.78)",
      },
    ];
    if (isPinned || isSnapped) {
      partials.push({
        mult: 1,
        label: "f₀",
        color: isPinned ? "rgba(251, 191, 36, 0.92)" : "rgba(56, 189, 248, 0.85)",
        labelBg: isPinned ? "rgba(180, 83, 9, 0.92)" : "rgba(3, 105, 161, 0.9)",
        isBase: true,
      });
    }
    for (let k = 2; k <= 8; k++) {
      const alpha = isPinned ? Math.max(0.28, 0.78 - (k - 2) * 0.08) : Math.max(0.22, 0.68 - (k - 2) * 0.075);
      partials.push({
        mult: k,
        label: `${k}f`,
        color:
          isSnapped && !isPinned
            ? `rgba(56, 189, 248, ${alpha.toFixed(2)})`
            : `rgba(251, 191, 36, ${alpha.toFixed(2)})`,
        labelBg: isSnapped && !isPinned ? "rgba(12, 74, 110, 0.82)" : "rgba(120, 53, 15, 0.82)",
      });
    }

    let lastLabelY = -1e9;
    for (let i = 0; i < partials.length; i++) {
      const p = partials[i]!;
      const fh = f0 * p.mult;
      if (fh < viewport.fMin || fh > viewport.fMax) continue;
      const hy = plot.y + viewport.freqToPlotY(fh, plot.h);
      if (hy < plot.y + 1 || hy > plot.y + plot.h - 1) continue;

      ctx.strokeStyle = p.color;
      ctx.lineWidth = p.isBase ? 1.4 : p.mult === 2 ? 1.15 : 0.9;
      ctx.setLineDash(p.isBase ? [] : p.mult < 1 ? [2, 4] : [4, 4]);
      ctx.beginPath();
      ctx.moveTo(plot.x, hy);
      ctx.lineTo(plot.x + plot.w, hy);
      ctx.stroke();

      if (cx !== null && !p.isBase) {
        ctx.setLineDash([]);
        ctx.fillStyle = p.color;
        ctx.beginPath();
        ctx.moveTo(cx, hy - 3);
        ctx.lineTo(cx + 3, hy);
        ctx.lineTo(cx, hy + 3);
        ctx.lineTo(cx - 3, hy);
        ctx.closePath();
        ctx.fill();
      }

      if (isPinned && p.isBase) {
        const note = isSnapped ? formatNoteNameOnly(f0) : formatPitchNote(f0);
        const pinText =
          note && note !== "—" ? `PIN ${note} · ${formatFreqHz(f0)}` : `PIN ${formatFreqHz(f0)}`;
        const tw = ctx.measureText(pinText).width + 10;
        const py = Math.max(plot.y + 9, Math.min(plot.y + plot.h - 9, hy));
        ctx.fillStyle = "rgba(15, 23, 42, 0.9)";
        ctx.strokeStyle = "rgba(251, 191, 36, 0.75)";
        ctx.lineWidth = 1;
        ctx.beginPath();
        ctx.roundRect(plot.x + 6, py - 8, tw, 16, 4);
        ctx.fill();
        ctx.stroke();
        ctx.textAlign = "left";
        ctx.fillStyle = "#fde68a";
        ctx.fillText(pinText, plot.x + 11, py + 0.5);
      }

      if (Math.abs(hy - lastLabelY) >= 14) {
        lastLabelY = hy;
        ctx.textAlign = "right";
        const lw = ctx.measureText(p.label).width + 8;
        const lx = plot.x + plot.w - lw - 4;
        ctx.fillStyle = p.labelBg;
        ctx.beginPath();
        ctx.roundRect(lx, hy - 7, lw, 14, 3);
        ctx.fill();
        ctx.fillStyle = p.mult < 1 || (isSnapped && !isPinned) ? "#bae6fd" : "#fef3c7";
        ctx.fillText(p.label, plot.x + plot.w - 8, hy + 0.5);
      }
    }
    ctx.restore();
  }

  /** Renders the full main-stage high-precision Waveform view onto the overlay canvas. */
  renderWaveformMode(
    plot: PlotRect,
    cssWidth: number,
    cssHeight: number,
    dpr: number,
    viewport: Viewport,
    waveLayer: WaveformViewLayer,
    frame: WaveformFrame | null,
    ampMax: number,
    channelMode: ChannelMode,
    isStereoDoc: boolean,
    isFloatPcm: boolean,
    showGrid: boolean,
    hasDoc: boolean,
    playheadSec: number,
    loopRange: [number, number] | null,
    drag: DragVisualState,
    crosshairActive: boolean,
    pointerPlotX: number,
    pointerPlotY: number,
    hoverInfo: WaveformHoverInfo | null,
    showClipHighlights = true,
    forExport = false,
    overviewFrame: WaveformFrame | null = null,
    gpuWaveform = false,
    waveYAxisUnit: WaveYAxisUnit = "linear",
  ): void {
    const ctx = this.ctx;
    waveLayer.render(
      ctx,
      plot,
      cssWidth,
      cssHeight,
      dpr,
      viewport,
      frame,
      ampMax,
      channelMode,
      isStereoDoc,
      isFloatPcm,
      showGrid,
      hasDoc,
      showClipHighlights,
      overviewFrame,
      gpuWaveform,
      true,
      waveYAxisUnit,
    );
    if (!hasDoc) return;

    ctx.save();
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    drawTimeAxis(ctx, plot, viewport.tStart, viewport.tEnd, showGrid, (t, w) => viewport.timeToPlotX(t, w));

    if (!forExport) {
      ctx.save();
      ctx.beginPath();
      ctx.rect(plot.x, plot.y, plot.w, plot.h);
      ctx.clip();

      // Full-height A-B selection highlight
      if (loopRange) {
        const lx0 = plot.x + viewport.timeToPlotX(loopRange[0], plot.w);
        const lx1 = plot.x + viewport.timeToPlotX(loopRange[1], plot.w);
        const lw = lx1 - lx0;
        ctx.fillStyle = "rgba(56, 189, 248, 0.12)";
        ctx.fillRect(lx0, plot.y, lw, plot.h);
        ctx.strokeStyle = "rgba(56, 189, 248, 0.85)";
        ctx.lineWidth = 1.5;
        ctx.setLineDash([5, 3]);
        ctx.strokeRect(lx0, plot.y, lw, plot.h);
        ctx.setLineDash([]);
      }

      // Active time drag box (Shift+Drag zoom or Ctrl+Drag time selection)
      if (drag.active) {
        const rx = plot.x + Math.min(drag.startX, drag.curX);
        const rw = Math.abs(drag.curX - drag.startX);
        ctx.fillStyle = drag.isZoom ? "rgba(245, 158, 11, 0.15)" : "rgba(52, 211, 153, 0.14)";
        ctx.strokeStyle = drag.isZoom ? "#f59e0b" : "#34d399";
        ctx.lineWidth = 1.5;
        ctx.fillRect(rx, plot.y, rw, plot.h);
        ctx.strokeRect(rx, plot.y, rw, plot.h);

        // Compact time delta measurement HUD
        const t0 = viewport.plotXToTime(Math.min(drag.startX, drag.curX), plot.w);
        const t1 = viewport.plotXToTime(Math.max(drag.startX, drag.curX), plot.w);
        const dt = Math.max(0, t1 - t0);
        const bpmLabel = formatBeatBpm(dt, false);
        const extra = bpmLabel
          ? `  •  ${bpmLabel}`
          : dt >= 0.0005 && dt < 0.2
            ? `  •  ${(1 / dt).toFixed(1)} Hz`
            : "";
        const line1 = `Δt ${formatDeltaSec(dt)}${extra}`;
        const line2 = `${formatTimeSec(t0, true)} – ${formatTimeSec(t1, true)}`;
        ctx.font = "500 11px 'Cascadia Mono', ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
        const padX = 10;
        const boxW = Math.max(ctx.measureText(line1).width, ctx.measureText(line2).width) + padX * 2;
        const boxH = 40;
        let bx = plot.x + drag.curX + 14;
        let by = plot.y + drag.curY - boxH - 10;
        if (bx + boxW > plot.x + plot.w - 6) bx = plot.x + drag.curX - boxW - 14;
        if (bx < plot.x + 6) bx = plot.x + 6;
        if (by < plot.y + 6) by = plot.y + drag.curY + 14;
        if (by + boxH > plot.y + plot.h - 6) by = plot.y + plot.h - boxH - 6;
        ctx.fillStyle = "rgba(11, 13, 18, 0.92)";
        ctx.strokeStyle = drag.isZoom ? "rgba(245, 158, 11, 0.6)" : "rgba(52, 211, 153, 0.6)";
        ctx.lineWidth = 1;
        ctx.beginPath();
        ctx.roundRect(bx, by, boxW, boxH, 6);
        ctx.fill();
        ctx.stroke();
        ctx.textAlign = "left";
        ctx.textBaseline = "middle";
        ctx.fillStyle = drag.isZoom ? "#fbbf24" : "#34d399";
        ctx.fillText(line1, bx + padX, by + 13);
        ctx.fillStyle = "#f8fafc";
        ctx.fillText(line2, bx + padX, by + 28);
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

      ctx.restore();

      if (crosshairActive && !drag.active) {
        waveLayer.drawCrosshairHud(
          ctx,
          plot,
          dpr,
          pointerPlotX,
          pointerPlotY,
          viewport.plotXToTime(pointerPlotX, plot.w),
          ampMax,
          hoverInfo,
          isFloatPcm,
        );
      }
    }

    ctx.restore();
  }
}
