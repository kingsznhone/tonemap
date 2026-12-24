import type { AudioMetrics } from "../bridge/protocol";
import type { PlotRect } from "./axis_drawing";
import type { Viewport } from "./viewport";

export type OverviewMode = "all" | "wave" | "lufs" | "spec";

const LUFS_MIN = -36.0;
const LUFS_MAX = 0.0;
const LUFS_SPAN = LUFS_MAX - LUFS_MIN;

function lufsToY(lufs: number, top: number, h: number): number {
  const norm = Math.min(1, Math.max(0, (lufs - LUFS_MIN) / LUFS_SPAN));
  return top + (1 - norm) * h;
}

/**
 * Unified 48px full-song Overview Strip:
 * Combines dimmed spectrogram minimap + Peak/RMS waveform + EBU R128 Short-Term LUFS curve
 * + -14 LUFS target line + clipped transient pins + draggable amber viewport frame + playhead.
 * Active track geometry is horizontally locked to [plot.x, plot.x + plot.w].
 */
export class OverviewStripLayer {
  private readonly canvas: HTMLCanvasElement;
  private readonly ctx: CanvasRenderingContext2D;
  private readonly bgCanvas: HTMLCanvasElement;
  private readonly bgCtx: CanvasRenderingContext2D;
  private backgroundState: {
    metrics: AudioMetrics | null;
    spec: HTMLCanvasElement;
    mode: OverviewMode;
    hasDoc: boolean;
    duration: number;
    loopStart: number | undefined;
    loopEnd: number | undefined;
    showClips: boolean;
    plotX: number;
    plotW: number;
    dpr: number;
  } | null = null;
  private lastDrawState: {
    bgVersion: number;
    hasDoc: boolean;
    isZoomed: boolean;
    vx0Half: number;
    vx1Half: number;
    pxHalf: number;
    hxHalf: number;
    hovering: boolean;
    stLabel: string;
    cw: number;
    ch: number;
  } | null = null;
  private bgVersion = 0;
  private lastShowClips = true;

  constructor(canvas: HTMLCanvasElement) {
    this.canvas = canvas;
    const ctx = canvas.getContext("2d");
    if (!ctx) throw new Error("Overview strip 2D canvas unavailable");
    this.ctx = ctx;
    this.bgCanvas = canvas.ownerDocument.createElement("canvas");
    const bgCtx = this.bgCanvas.getContext("2d");
    if (!bgCtx) throw new Error("Overview strip background canvas unavailable");
    this.bgCtx = bgCtx;
  }

  resize(pw: number, ph: number): void {
    if (this.canvas.width !== pw || this.canvas.height !== ph) {
      this.canvas.width = pw;
      this.canvas.height = ph;
      this.bgCanvas.width = pw;
      this.bgCanvas.height = ph;
      this.invalidateBackground();
    }
  }

  invalidateBackground(): void {
    this.backgroundState = null;
    this.lastDrawState = null;
  }

  private sampleShortTermLufsAt(metrics: AudioMetrics | null, timeSec: number): number | null {
    const arr = metrics?.shortTermLufs;
    if (!arr || arr.length === 0) return null;
    const step = metrics?.shortTermStepSec ?? 0.5;
    if (step <= 0) return null;
    const idxF = Math.min(arr.length - 1, Math.max(0, timeSec / step));
    const i0 = Math.floor(idxF);
    const i1 = Math.min(arr.length - 1, i0 + 1);
    const frac = idxF - i0;
    const v0 = arr[i0] ?? -70;
    const v1 = arr[i1] ?? -70;
    return v0 * (1 - frac) + v1 * frac;
  }

  render(
    plot: PlotRect,
    dpr: number,
    viewport: Viewport,
    metrics: AudioMetrics | null,
    specCacheCanvas: HTMLCanvasElement,
    mode: OverviewMode,
    hasDoc: boolean,
    playheadSec: number,
    loopRange: [number, number] | null,
    hovering: boolean,
    hoverTimeSec: number,
    sampleTimeSec: number,
    showClips = true,
  ): void {
    this.lastShowClips = showClips;
    const previous = this.backgroundState;
    if (
      !previous ||
      previous.metrics !== metrics ||
      previous.spec !== specCacheCanvas ||
      previous.mode !== mode ||
      previous.hasDoc !== hasDoc ||
      previous.duration !== viewport.durationSec ||
      previous.loopStart !== loopRange?.[0] ||
      previous.loopEnd !== loopRange?.[1] ||
      previous.showClips !== showClips ||
      previous.plotX !== plot.x ||
      previous.plotW !== plot.w ||
      previous.dpr !== dpr
    ) {
      this.rebuildBackground(
        plot,
        dpr,
        viewport,
        metrics,
        specCacheCanvas,
        mode,
        hasDoc,
        loopRange,
        showClips,
      );
      this.backgroundState = {
        metrics,
        spec: specCacheCanvas,
        mode,
        hasDoc,
        duration: viewport.durationSec,
        loopStart: loopRange?.[0],
        loopEnd: loopRange?.[1],
        showClips,
        plotX: plot.x,
        plotW: plot.w,
        dpr,
      };
      this.bgVersion++;
      this.lastDrawState = null;
    }

    const cw = this.canvas.width / dpr;
    const ch = this.canvas.height / dpr;
    const dur = Math.max(0.05, viewport.durationSec);
    const timeToX = (t: number): number => plot.x + Math.min(1, Math.max(0, t / dur)) * plot.w;
    const isZoomed = hasDoc && viewport.tEnd - viewport.tStart < dur * 0.995;
    const vx0 = isZoomed ? timeToX(viewport.tStart) : -1;
    const vx1 = isZoomed ? timeToX(viewport.tEnd) : -1;
    const vx0Half = isZoomed ? Math.round(vx0 * 2) : -1;
    const vx1Half = isZoomed ? Math.round(vx1 * 2) : -1;
    const px = hasDoc ? timeToX(playheadSec) : -1;
    const hx = hasDoc && hovering ? timeToX(hoverTimeSec) : -1;
    const liveSt = hasDoc ? this.sampleShortTermLufsAt(metrics, sampleTimeSec) : null;
    const stLabel = liveSt !== null && liveSt > -69.5 ? liveSt.toFixed(1) : "—";
    const pxHalf = hasDoc ? Math.round(px * 2) : -1;
    const hxHalf = hasDoc && hovering ? Math.round(hx * 2) : -1;

    const prevDraw = this.lastDrawState;
    if (
      prevDraw &&
      prevDraw.bgVersion === this.bgVersion &&
      prevDraw.hasDoc === hasDoc &&
      prevDraw.isZoomed === isZoomed &&
      prevDraw.vx0Half === vx0Half &&
      prevDraw.vx1Half === vx1Half &&
      prevDraw.pxHalf === pxHalf &&
      prevDraw.hxHalf === hxHalf &&
      prevDraw.hovering === hovering &&
      prevDraw.stLabel === stLabel &&
      prevDraw.cw === cw &&
      prevDraw.ch === ch
    ) {
      return;
    }
    this.lastDrawState = {
      bgVersion: this.bgVersion,
      hasDoc,
      isZoomed,
      vx0Half,
      vx1Half,
      pxHalf,
      hxHalf,
      hovering,
      stLabel,
      cw,
      ch,
    };

    const ctx = this.ctx;
    ctx.save();
    ctx.setTransform(1, 0, 0, 1, 0, 0);
    ctx.drawImage(this.bgCanvas, 0, 0);
    if (!hasDoc) {
      ctx.restore();
      return;
    }
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.save();
    ctx.beginPath();
    ctx.rect(plot.x, 1, plot.w, ch - 2);
    ctx.clip();

    // 6. Dimmed outer regions + draggable amber viewport frame (dynamic so scroll/zoom skips bg rebuild)
    if (isZoomed) {
      ctx.fillStyle = "rgba(4, 6, 12, 0.58)";
      ctx.fillRect(plot.x, 1, Math.max(0, vx0 - plot.x), ch - 2);
      ctx.fillRect(vx1, 1, Math.max(0, plot.x + plot.w - vx1), ch - 2);

      ctx.strokeStyle = "#f59e0b";
      ctx.lineWidth = 1.5;
      ctx.strokeRect(vx0 + 0.5, 1.5, Math.max(5, vx1 - vx0 - 1), ch - 3);
    }

    // 7. Playhead & hover hairline
    ctx.strokeStyle = "#22d3ee";
    ctx.lineWidth = 1.5;
    ctx.beginPath();
    ctx.moveTo(px, 1);
    ctx.lineTo(px, ch - 1);
    ctx.stroke();

    if (hovering) {
      ctx.strokeStyle = "rgba(248, 250, 252, 0.42)";
      ctx.lineWidth = 1;
      ctx.setLineDash([2, 2]);
      ctx.beginPath();
      ctx.moveTo(hx, 1);
      ctx.lineTo(hx, ch - 1);
      ctx.stroke();
      ctx.setLineDash([]);
    }

    ctx.restore();

    // Outer subtle border around track area
    ctx.strokeStyle = "rgba(148, 163, 184, 0.22)";
    ctx.lineWidth = 1;
    ctx.strokeRect(plot.x - 0.5, 0.5, plot.w + 1, ch - 1);

    // Right gutter (above colorbar): Live Short-Term LUFS readout
    const gutterX = plot.x + plot.w + 4;
    const gutterW = Math.max(20, cw - gutterX - 2);
    ctx.font = "600 10px 'Cascadia Mono', ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
    ctx.textAlign = "center";
    ctx.textBaseline = "middle";
    const gx = gutterX + gutterW * 0.5;
    ctx.fillStyle = "#64748b";
    ctx.fillText("ST", gx, ch * 0.3);
    if (liveSt !== null && liveSt > -69.5) {
      ctx.fillStyle = liveSt > -8 ? "#fb7185" : liveSt > -13 ? "#fbbf24" : "#34d399";
      ctx.fillText(stLabel, gx, ch * 0.68);
    } else {
      ctx.fillStyle = "#64748b";
      ctx.fillText("—", gx, ch * 0.68);
    }

    ctx.restore();
  }

  private rebuildBackground(
    plot: PlotRect,
    dpr: number,
    viewport: Viewport,
    metrics: AudioMetrics | null,
    specCacheCanvas: HTMLCanvasElement,
    mode: OverviewMode,
    hasDoc: boolean,
    loopRange: [number, number] | null,
    showClips: boolean,
  ): void {
    const ctx = this.bgCtx;
    const cw = this.canvas.width / dpr;
    const ch = this.canvas.height / dpr;

    ctx.save();
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.fillStyle = "#090c13";
    ctx.fillRect(0, 0, cw, ch);

    if (!hasDoc) {
      ctx.restore();
      return;
    }

    const dur = Math.max(0.05, viewport.durationSec);
    const timeToX = (t: number): number => plot.x + Math.min(1, Math.max(0, t / dur)) * plot.w;
    const padY = 4;
    const innerH = Math.max(8, ch - padY * 2);
    const midY = padY + innerH * 0.5;

    // Track background box
    ctx.fillStyle = "#0b0f18";
    ctx.fillRect(plot.x, 1, plot.w, ch - 2);

    ctx.save();
    ctx.beginPath();
    ctx.rect(plot.x, 1, plot.w, ch - 2);
    ctx.clip();

    // 1. Spectrogram overview backdrop (full brightness in "spec", dimmed in "all")
    if (mode === "spec" || mode === "all") {
      ctx.save();
      ctx.globalAlpha = mode === "spec" ? 1.0 : 0.34;
      ctx.drawImage(specCacheCanvas, plot.x, 1, plot.w, ch - 2);
      ctx.restore();
    }

    // Center zero line for waveform
    if (mode === "all" || mode === "wave") {
      ctx.strokeStyle = "rgba(148, 163, 184, 0.14)";
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.moveTo(plot.x, midY);
      ctx.lineTo(plot.x + plot.w, midY);
      ctx.stroke();
    }

    // 2. Full-song Peak + RMS Waveform
    const wavePeak = metrics?.waveformPeak;
    const waveRms = metrics?.waveformRms;
    if ((mode === "all" || mode === "wave") && wavePeak && wavePeak.length > 1) {
      const n = wavePeak.length;
      const halfH = innerH * 0.48;
      const cols = Math.min(Math.round(plot.w), 900);
      const alphaScale = mode === "all" ? 0.72 : 1.0;

      const fillEnvelopePolygon = (samples: number[], fillStyle: string): void => {
        ctx.beginPath();
        for (let c = 0; c <= cols; c++) {
          const frac = c / cols;
          const bin = Math.min(n - 1, Math.floor(frac * n));
          const v = samples[bin] ?? 0;
          const x = plot.x + frac * plot.w;
          const y = midY - v * halfH;
          if (c === 0) ctx.moveTo(x, y);
          else ctx.lineTo(x, y);
        }
        for (let c = cols; c >= 0; c--) {
          const frac = c / cols;
          const bin = Math.min(n - 1, Math.floor(frac * n));
          const v = samples[bin] ?? 0;
          ctx.lineTo(plot.x + frac * plot.w, midY + v * halfH);
        }
        ctx.closePath();
        ctx.fillStyle = fillStyle;
        ctx.fill();
      };

      fillEnvelopePolygon(wavePeak, `rgba(56, 189, 248, ${(0.28 * alphaScale).toFixed(2)})`);
      if (waveRms && waveRms.length === n) {
        fillEnvelopePolygon(waveRms, `rgba(125, 211, 252, ${(0.45 * alphaScale).toFixed(2)})`);
      }
    }

    // 3. EBU R128 Short-Term LUFS (3s window) curve + -14 LUFS reference line
    const stLufs = metrics?.shortTermLufs;
    if ((mode === "all" || mode === "lufs") && stLufs && stLufs.length > 1) {
      const step = metrics?.shortTermStepSec ?? 0.5;
      const y14 = lufsToY(-14, padY, innerH);
      ctx.strokeStyle = "rgba(16, 185, 129, 0.38)";
      ctx.lineWidth = 1;
      ctx.setLineDash([4, 3]);
      ctx.beginPath();
      ctx.moveTo(plot.x, y14);
      ctx.lineTo(plot.x + plot.w, y14);
      ctx.stroke();

      if (mode === "lufs") {
        const y23 = lufsToY(-23, padY, innerH);
        const y6 = lufsToY(-6, padY, innerH);
        ctx.strokeStyle = "rgba(148, 163, 184, 0.2)";
        ctx.beginPath();
        ctx.moveTo(plot.x, y23);
        ctx.lineTo(plot.x + plot.w, y23);
        ctx.moveTo(plot.x, y6);
        ctx.lineTo(plot.x + plot.w, y6);
        ctx.stroke();
      }
      ctx.setLineDash([]);

      ctx.lineWidth = 1.5;
      ctx.beginPath();
      for (let i = 0; i < stLufs.length; i++) {
        const x = timeToX(i * step);
        const y = lufsToY(stLufs[i] ?? -70, padY, innerH);
        if (i === 0) ctx.moveTo(x, y);
        else ctx.lineTo(x, y);
      }
      ctx.strokeStyle = "#fbbf24";
      ctx.stroke();

      ctx.font = "500 9px 'Cascadia Mono', ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
      ctx.fillStyle = "rgba(52, 211, 153, 0.78)";
      ctx.textAlign = "right";
      ctx.textBaseline = "bottom";
      ctx.fillText("-14", plot.x + plot.w - 4, y14 - 1);
    }

    // 4. Active A-B Loop highlight
    if (loopRange) {
      const lx0 = timeToX(loopRange[0]);
      const lx1 = timeToX(loopRange[1]);
      ctx.fillStyle = "rgba(56, 189, 248, 0.16)";
      ctx.fillRect(lx0, 1, Math.max(2, lx1 - lx0), ch - 2);
    }

    // 5. Clipped transient pins (stereo: L = cyan, R = pink, L+R = white; mono: crimson)
    const clips = showClips ? metrics?.clippedTimesSec : undefined;
    if (clips && clips.length > 0) {
      const masks = metrics?.clippedChannelMasks;
      const isStereo = (metrics?.channelMetrics?.length ?? 2) >= 2;
      ctx.lineWidth = 1.15;
      for (let i = 0; i < clips.length; i++) {
        const cx = timeToX(clips[i]!);
        const mask = masks && i < masks.length ? masks[i]! : 3;
        if (isStereo && mask === 1) {
          ctx.strokeStyle = "rgba(56, 189, 248, 0.95)";
          ctx.fillStyle = "#38bdf8";
        } else if (isStereo && mask === 2) {
          ctx.strokeStyle = "rgba(244, 114, 182, 0.95)";
          ctx.fillStyle = "#f472b6";
        } else if (isStereo) {
          ctx.strokeStyle = "rgba(248, 250, 252, 0.92)";
          ctx.fillStyle = "#f8fafc";
        } else {
          ctx.strokeStyle = "rgba(244, 63, 94, 0.92)";
          ctx.fillStyle = "#f43f5e";
        }
        ctx.beginPath();
        ctx.moveTo(cx, 1);
        ctx.lineTo(cx, ch - 1);
        ctx.stroke();
        ctx.beginPath();
        ctx.moveTo(cx - 2.5, 1);
        ctx.lineTo(cx + 2.5, 1);
        ctx.lineTo(cx, 5.5);
        ctx.closePath();
        ctx.fill();
      }
    }

    ctx.restore();
    ctx.restore();
  }

  /** Hit-test click inside [plot.x, plot.x + plot.w]: returns nearest clip pin within 7px, or raw full-song time. */
  hitTest(
    clientX: number,
    plot: PlotRect,
    viewport: Viewport,
    metrics: AudioMetrics | null,
  ): { timeSec: number; isClip: boolean } | null {
    const rect = this.canvas.getBoundingClientRect();
    const mx = clientX - rect.left - plot.x;
    if (mx < 0 || mx > plot.w) return null;

    const dur = Math.max(0.05, viewport.durationSec);
    const clips = this.lastShowClips ? metrics?.clippedTimesSec : undefined;
    if (clips && clips.length > 0) {
      let bestDist = 7;
      let bestClip: number | null = null;
      for (let i = 0; i < clips.length; i++) {
        const ct = clips[i]!;
        const cx = (ct / dur) * plot.w;
        const d = Math.abs(mx - cx);
        if (d < bestDist) {
          bestDist = d;
          bestClip = ct;
        }
      }
      if (bestClip !== null) return { timeSec: bestClip, isClip: true };
    }

    const frac = Math.min(1, Math.max(0, mx / Math.max(1, plot.w)));
    return { timeSec: frac * dur, isClip: false };
  }
}
