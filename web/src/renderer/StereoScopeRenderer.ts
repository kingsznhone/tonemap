import type { StereoScopeFrame } from "../bridge/protocol";

const BACKGROUND = "#0b0e15";
const HALF_LIFE_MS = 90;
const FRAME_MS = 1000 / 60;

/** Fixed-gain goniometer with a separate, time-decaying trace layer. */
export class StereoScopeRenderer {
  private readonly canvas: HTMLCanvasElement;
  private readonly trace: HTMLCanvasElement;
  private readonly backdrop: HTMLCanvasElement;
  private readonly ctx: CanvasRenderingContext2D | null;
  private readonly traceCtx: CanvasRenderingContext2D | null;
  private readonly backdropCtx: CanvasRenderingContext2D | null;
  private hasExplicitSize = false;
  private cssW = 0;
  private cssH = 0;
  private dpr = 1;
  private resizedSinceRender = false;
  private backdropDirty = true;
  private lastDrawMs: number | null = null;

  constructor(canvas: HTMLCanvasElement) {
    this.canvas = canvas;
    this.trace = canvas.ownerDocument.createElement("canvas");
    this.backdrop = canvas.ownerDocument.createElement("canvas");
    this.ctx = canvas.getContext("2d");
    this.traceCtx = this.trace.getContext("2d");
    this.backdropCtx = this.backdrop.getContext("2d");
  }

  resize(cssW: number, cssH: number, dpr: number): void {
    this.hasExplicitSize = true;
    this.cssW = Math.max(80, cssW);
    this.cssH = Math.max(80, cssH);
    this.dpr = Math.min(Math.max(1, dpr || 1), 3);
    const pw = Math.round(this.cssW * this.dpr);
    const ph = Math.round(this.cssH * this.dpr);
    if (
      this.canvas.width !== pw ||
      this.canvas.height !== ph ||
      this.trace.width !== pw ||
      this.trace.height !== ph
    ) {
      this.canvas.width = this.trace.width = this.backdrop.width = pw;
      this.canvas.height = this.trace.height = this.backdrop.height = ph;
      this.backdropDirty = true;
      this.resizedSinceRender = true;
    }
  }

  render(frame: StereoScopeFrame | null, trailFade: boolean, nowMs: number): void {
    const ctx = this.ctx;
    const traceCtx = this.traceCtx;
    const backdropCtx = this.backdropCtx;
    if (!ctx || !traceCtx || !backdropCtx) return;

    let dpr: number;
    let w: number;
    let h: number;
    if (this.hasExplicitSize) {
      dpr = this.dpr;
      w = this.cssW;
      h = this.cssH;
    } else {
      dpr = Math.min(this.canvas.ownerDocument.defaultView?.devicePixelRatio || 1, 3);
      const rect = this.canvas.getBoundingClientRect();
      w = Math.max(80, rect.width);
      h = Math.max(80, rect.height);
    }
    const pw = Math.round(w * dpr);
    const ph = Math.round(h * dpr);
    if (
      this.canvas.width !== pw ||
      this.canvas.height !== ph ||
      this.trace.width !== pw ||
      this.trace.height !== ph
    ) {
      this.canvas.width = this.trace.width = this.backdrop.width = pw;
      this.canvas.height = this.trace.height = this.backdrop.height = ph;
      this.backdropDirty = true;
      trailFade = false;
    } else if (this.resizedSinceRender) {
      trailFade = false;
    }
    this.resizedSinceRender = false;
    if (this.backdropDirty) {
      this.backdropDirty = false;
      backdropCtx.save();
      backdropCtx.setTransform(dpr, 0, 0, dpr, 0, 0);
      backdropCtx.fillStyle = BACKGROUND;
      backdropCtx.fillRect(0, 0, w, h);
      this.drawGraticule(backdropCtx, w, h);
      backdropCtx.restore();
    }

    const elapsed = this.lastDrawMs === null ? FRAME_MS : Math.max(0, nowMs - this.lastDrawMs);
    const persist = trailFade && this.lastDrawMs !== null && elapsed < 250;
    this.lastDrawMs = nowMs;
    const cx = w * 0.5;
    const cy = h * 0.5;
    const radius = Math.min(cx, cy) - 12;

    traceCtx.save();
    traceCtx.setTransform(dpr, 0, 0, dpr, 0, 0);
    if (persist) {
      traceCtx.globalCompositeOperation = "destination-out";
      traceCtx.fillStyle = `rgba(0, 0, 0, ${1 - Math.pow(0.5, elapsed / HALF_LIFE_MS)})`;
      traceCtx.fillRect(0, 0, w, h);
      traceCtx.globalCompositeOperation = "source-over";
    } else {
      traceCtx.clearRect(0, 0, w, h);
    }

    if (frame && frame.count > 1) {
      let color = "251, 191, 36";
      if (frame.correlation < -0.25) color = "244, 63, 94";
      else if (frame.balance < -0.18) color = "34, 211, 238";
      else if (frame.balance > 0.18) color = "251, 113, 133";

      // Normalize exposure to elapsed time as well as fading, so slower requests
      // do not make a persistent trace systematically dimmer.
      const opacity = persist ? 1 - Math.pow(0.78, elapsed / FRAME_MS) : 0.55;
      traceCtx.strokeStyle = `rgba(${color}, ${opacity})`;
      traceCtx.lineWidth = 0.75;
      traceCtx.lineJoin = "round";
      traceCtx.lineCap = "round";
      traceCtx.beginPath();
      traceCtx.arc(cx, cy, radius, 0, Math.PI * 2);
      traceCtx.clip();
      traceCtx.beginPath();
      let connected = false;
      for (let i = 0; i < frame.count; i++) {
        const l = frame.samples[i * 2];
        const r = frame.samples[i * 2 + 1];
        if (l === undefined || r === undefined || !Number.isFinite(l) || !Number.isFinite(r)) {
          connected = false;
          continue;
        }
        // Fixed half-sum/difference scaling fits full-scale PCM inside the ring.
        // Never clamp axes independently, which flattens valid mono peaks.
        const x = cx + (r - l) * 0.5 * radius;
        const y = cy - (l + r) * 0.5 * radius;
        if (connected) traceCtx.lineTo(x, y);
        else traceCtx.moveTo(x, y);
        connected = true;
      }
      traceCtx.stroke();
    }
    traceCtx.restore();

    ctx.save();
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.drawImage(this.backdrop, 0, 0, w, h);
    ctx.drawImage(this.trace, 0, 0, w, h);
    ctx.restore();
  }

  private drawGraticule(ctx: CanvasRenderingContext2D, w: number, h: number): void {
    const cx = w * 0.5;
    const cy = h * 0.5;
    const r = Math.min(cx, cy) - 10;
    ctx.strokeStyle = "rgba(148, 163, 184, 0.14)";
    ctx.lineWidth = 1;
    ctx.beginPath();
    ctx.arc(cx, cy, r, 0, Math.PI * 2);
    ctx.stroke();
    ctx.beginPath();
    ctx.arc(cx, cy, r * 0.5, 0, Math.PI * 2);
    ctx.stroke();
    ctx.beginPath();
    ctx.moveTo(cx, cy - r);
    ctx.lineTo(cx, cy + r);
    ctx.moveTo(cx - r, cy);
    ctx.lineTo(cx + r, cy);
    ctx.stroke();

    const diag = r * Math.SQRT1_2;
    ctx.strokeStyle = "rgba(56, 189, 248, 0.18)";
    ctx.beginPath();
    ctx.moveTo(cx - diag, cy - diag);
    ctx.lineTo(cx + diag, cy + diag);
    ctx.stroke();
    ctx.strokeStyle = "rgba(251, 113, 133, 0.18)";
    ctx.beginPath();
    ctx.moveTo(cx + diag, cy - diag);
    ctx.lineTo(cx - diag, cy + diag);
    ctx.stroke();
    ctx.font = "600 9px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
    ctx.textAlign = "center";
    ctx.textBaseline = "middle";
    ctx.fillStyle = "rgba(56, 189, 248, 0.75)";
    ctx.fillText("L", cx - diag - 4, cy - diag - 3);
    ctx.fillStyle = "rgba(251, 113, 133, 0.75)";
    ctx.fillText("R", cx + diag + 4, cy - diag - 3);
    ctx.fillStyle = "rgba(251, 191, 36, 0.7)";
    ctx.fillText("M", cx, cy - r - 4);
  }
}
