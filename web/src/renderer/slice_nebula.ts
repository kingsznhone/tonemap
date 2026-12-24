import { type StereoRtaFrame } from "../bridge/protocol";
import type { PlotRect } from "./axis_drawing";
import {
  formatFreqHzTabular,
  formatPitchNoteTabular,
  sampleCurveRawDb,
  sampleLinearSpectrum,
} from "./slice_overlays";
import type { Viewport } from "./viewport";

export type NebulaColorMode = "freq" | "pan";
export type NebulaDecayMode = "fast" | "normal" | "slow";

export interface NebulaRenderParams {
  plot: PlotRect;
  dpr: number;
  padX: number;
  innerW: number;
  viewport: Viewport;
  floorDb: number;
  ceilingDb: number;
  rtaFrame: StereoRtaFrame | null;
  isPlaying: boolean;
  hovering: boolean;
  frozen: boolean;
  dtSec: number;
  sampleTimeSec: number;
  hover: { x: number; y: number } | null;
  colorMode: NebulaColorMode;
  decay: NebulaDecayMode;
  showHalo: boolean;
  corrData?: ArrayLike<number> | null;
  corrBins?: number;
  corrNyquistHz?: number;
}

/** Maps stereo pan (-1 Left -> 0 Center -> +1 Right) matching the main Stereo Pan heatmap (shaders.ts). */
export function panToNebulaRgb(pan: number): [number, number, number] {
  const clamped = Math.max(-1, Math.min(1, pan));
  const p = Math.sign(clamped) * Math.pow(Math.abs(clamped), 0.72);
  // Left (-1): Electric Cyan-Blue | Center (0): Warm Gold-Amber | Right (+1): Vivid Coral-Magenta
  const cLeft: readonly [number, number, number] = [26, 204, 250];
  const cCenter: readonly [number, number, number] = [250, 184, 41];
  const cRight: readonly [number, number, number] = [250, 71, 143];
  const dst = p < 0 ? cLeft : cRight;
  const t = Math.abs(p);
  return [
    Math.round(cCenter[0] + (dst[0] - cCenter[0]) * t),
    Math.round(cCenter[1] + (dst[1] - cCenter[1]) * t),
    Math.round(cCenter[2] + (dst[2] - cCenter[2]) * t),
  ];
}

function decayTiming(decay: NebulaDecayMode): { epochSec: number; tauSec: number; fadeStepSec: number } {
  if (decay === "fast") return { epochSec: 0.12, tauSec: 0.08, fadeStepSec: 0.022 };
  if (decay === "slow") return { epochSec: 0.42, tauSec: 0.3, fadeStepSec: 0.036 };
  return { epochSec: 0.2, tauSec: 0.14, fadeStepSec: 0.028 };
}

/** Maps acoustic frequency (20 Hz -> 20 kHz, log scale) to Aurora rainbow RGB. */
export function freqToNebulaRgb(hz: number): [number, number, number] {
  const f = Math.max(20, Math.min(20000, hz));
  const t = Math.log2(f / 20) / Math.log2(20000 / 20); // 0..1 across ~10 octaves
  // Stops: 0.00 Red -> 0.22 Orange -> 0.38 Yellow -> 0.54 Green -> 0.72 Cyan -> 0.86 Indigo -> 1.00 Magenta
  const stops: readonly [number, number, number, number][] = [
    [0.0, 244, 63, 78],
    [0.2, 249, 115, 22],
    [0.36, 250, 204, 21],
    [0.52, 34, 197, 94],
    [0.68, 6, 214, 224],
    [0.84, 99, 102, 241],
    [1.0, 217, 70, 239],
  ];
  for (let i = 0; i < stops.length - 1; i++) {
    const s0 = stops[i]!;
    const s1 = stops[i + 1]!;
    if (t <= s1[0]) {
      const u = Math.max(0, Math.min(1, (t - s0[0]) / Math.max(1e-6, s1[0] - s0[0])));
      return [
        Math.round(s0[1] + (s1[1] - s0[1]) * u),
        Math.round(s0[2] + (s1[2] - s0[2]) * u),
        Math.round(s0[3] + (s1[3] - s0[3]) * u),
      ];
    }
  }
  return [217, 70, 239];
}

function formatPanLabel(pan: number): string {
  const pct = Math.min(100, Math.round(Math.abs(pan) * 100));
  if (pct < 3) return "  C  ";
  const num = String(pct).padStart(3, " ");
  return pan < 0 ? `L${num}%` : `R${num}%`;
}

/**
 * Renders a real-time Aurora Spatial Spectrogram (Frequency Y x Stereo Pan X)
 * aligned 1:1 vertically with the main spectrogram plot:
 * - Soft blurred persistent aurora glow trail (dual-buffer ping-pong zero-ghosting decay)
 * - Phase-decorrelation-driven particle bloom (mono locks tight to center; wide stereo blooms)
 * - Crisp frequency-rainbow or L/C/R pan-colored core ribbon + interactive hover readout
 */
export class NebulaLayer {
  /** Dual offscreen ping-pong trail canvases so 8-bit alpha quantization never leaves permanent gray ghosts. */
  private readonly trailCanvases: [HTMLCanvasElement, HTMLCanvasElement];
  private readonly trailCtxs: [CanvasRenderingContext2D, CanvasRenderingContext2D];
  private activeTrail = 0;
  private epochAgeSec = 0;
  private fadeAccumSec = 0;
  private readonly panRawBuf = new Float32Array(320);
  private readonly intRawBuf = new Float32Array(320);
  private readonly panSmooth = new Float32Array(320);
  private readonly intSmooth = new Float32Array(320);
  private readonly widthSmooth = new Float32Array(320);
  private smoothRows = 0;
  private lastSampleTimeSec = -1;
  private lastViewportSig = "";
  private lastColorMode: NebulaColorMode = "freq";
  private lastShowHalo = true;
  private frameSeed = 1;

  constructor() {
    const c0 = document.createElement("canvas");
    const c1 = document.createElement("canvas");
    const ctx0 = c0.getContext("2d");
    const ctx1 = c1.getContext("2d");
    if (!ctx0 || !ctx1) throw new Error("Nebula offscreen trail canvas unavailable");
    this.trailCanvases = [c0, c1];
    this.trailCtxs = [ctx0, ctx1];
  }

  resize(pw: number, ph: number): void {
    const w = Math.max(1, pw);
    const h = Math.max(1, ph);
    if (this.trailCanvases[0].width !== w || this.trailCanvases[0].height !== h) {
      this.trailCanvases[0].width = w;
      this.trailCanvases[0].height = h;
      this.trailCanvases[1].width = w;
      this.trailCanvases[1].height = h;
      this.clearTrail();
    }
  }

  clearTrail(): void {
    for (let k = 0; k < 2; k++) {
      this.trailCtxs[k]!.setTransform(1, 0, 0, 1, 0, 0);
      this.trailCtxs[k]!.clearRect(0, 0, this.trailCanvases[k]!.width, this.trailCanvases[k]!.height);
    }
    this.activeTrail = 0;
    this.epochAgeSec = 0;
    this.fadeAccumSec = 0;
    this.smoothRows = 0;
    this.lastSampleTimeSec = -1;
  }

  drawBackdrop(
    ctx: CanvasRenderingContext2D,
    plot: PlotRect,
    padX: number,
    innerW: number,
    colorMode: NebulaColorMode = "freq",
  ): void {
    const cx = padX + innerW * 0.5;
    // Vertical L / -50% / C / +50% / R spatial guides
    ctx.strokeStyle = "rgba(148, 163, 184, 0.11)";
    ctx.lineWidth = 1;
    ctx.setLineDash([2, 3]);
    for (const frac of [0.0, 0.25, 0.75, 1.0]) {
      const x = padX + frac * innerW;
      ctx.beginPath();
      ctx.moveTo(x, plot.y);
      ctx.lineTo(x, plot.y + plot.h);
      ctx.stroke();
    }
    ctx.setLineDash([]);

    ctx.strokeStyle = colorMode === "pan" ? "rgba(250, 184, 41, 0.26)" : "rgba(148, 163, 184, 0.28)";
    ctx.beginPath();
    ctx.moveTo(cx, plot.y);
    ctx.lineTo(cx, plot.y + plot.h);
    ctx.stroke();

    // Footer L / C / R axis labels aligned identically to the dB axis labels in RTA mode
    ctx.font = "600 9.5px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
    ctx.textBaseline = "top";
    ctx.fillStyle = colorMode === "pan" ? "#1accfa" : "#7dd3fc";
    ctx.textAlign = "left";
    ctx.fillText("L", padX, plot.y + plot.h + 8);
    ctx.fillStyle = colorMode === "pan" ? "#fab829" : "#94a3b8";
    ctx.textAlign = "center";
    ctx.fillText("C", cx, plot.y + plot.h + 8);
    ctx.fillStyle = colorMode === "pan" ? "#fa478f" : "#f9a8d4";
    ctx.textAlign = "right";
    ctx.fillText("R", padX + innerW, plot.y + plot.h + 8);
  }

  render(ctx: CanvasRenderingContext2D, params: NebulaRenderParams): void {
    const {
      plot,
      dpr,
      padX,
      innerW,
      viewport,
      floorDb,
      ceilingDb,
      rtaFrame,
      isPlaying,
      hovering,
      frozen,
      dtSec,
      sampleTimeSec,
      hover,
      colorMode,
      decay,
      showHalo,
      corrData,
      corrBins,
      corrNyquistHz,
    } = params;

    if (plot.h < 12 || innerW < 12) return;

    const vpSig = `${viewport.freqScale}:${viewport.fMin.toFixed(1)}:${viewport.fMax.toFixed(1)}:${Math.round(plot.h)}:${Math.round(innerW)}`;
    if (
      vpSig !== this.lastViewportSig ||
      colorMode !== this.lastColorMode ||
      showHalo !== this.lastShowHalo
    ) {
      this.lastViewportSig = vpSig;
      this.lastColorMode = colorMode;
      this.lastShowHalo = showHalo;
      this.clearTrail();
    }

    const timing = decayTiming(decay);
    const sampleRgb = (hz: number, pan: number): [number, number, number] =>
      colorMode === "pan" ? panToNebulaRgb(pan) : freqToNebulaRgb(hz);

    // Clear trail on large jumps/seeks (> 0.35s) while playing so clouds never ghost across distant sections
    if (!frozen && this.lastSampleTimeSec >= 0 && Math.abs(sampleTimeSec - this.lastSampleTimeSec) > 0.35) {
      this.clearTrail();
    }
    if (!frozen) {
      this.lastSampleTimeSec = sampleTimeSec;
    }

    const spanDb = Math.max(12, ceilingDb - floorDb);
    const cx = padX + innerW * 0.5;
    const halfW = innerW * 0.48;
    const rows = Math.max(48, Math.min(240, Math.round(plot.h / 2)));

    const hasSpectrum = Boolean(rtaFrame && rtaFrame.hasSpectrum && rtaFrame.bins > 1 && rtaFrame.midDb);
    const hasStereo = Boolean(hasSpectrum && rtaFrame?.isStereo && rtaFrame.leftDb && rtaFrame.rightDb);
    const bins = rtaFrame?.bins ?? 0;
    const nyq = Math.max(1, rtaFrame?.nyquistHz || viewport.nyquistHz);

    if (!frozen && hasSpectrum && rtaFrame) {
      const lCurve = hasStereo ? rtaFrame.leftDb! : rtaFrame.midDb!;
      const rCurve = hasStereo ? rtaFrame.rightDb! : rtaFrame.midDb!;
      const corrArr = rtaFrame.corrSpectrum;

      const alphaPan = isPlaying && !hovering ? 1.0 - Math.exp(-dtSec / 0.036) : 1.0;
      const alphaAtk = isPlaying && !hovering ? 1.0 - Math.exp(-dtSec / 0.018) : 1.0;
      const alphaRel = isPlaying && !hovering ? 1.0 - Math.exp(-dtSec / 0.085) : 1.0;
      const resetSmooth = this.smoothRows !== rows || !isPlaying || hovering;

      // Pass 1: Sample raw per-row stereo pan & energy
      for (let i = 0; i < rows; i++) {
        const py = ((i + 0.5) / rows) * plot.h;
        const hz = viewport.screenYToFreq(py, plot.h);
        const lDb = sampleCurveRawDb(lCurve, bins, hz, nyq);
        const rDb = sampleCurveRawDb(rCurve, bins, hz, nyq);

        const aL = lDb > -158 ? Math.pow(10, lDb * 0.05) : 0;
        const aR = rDb > -158 ? Math.pow(10, rDb * 0.05) : 0;
        const sumA = aL + aR;
        const panRaw = hasStereo && sumA > 1e-10 ? (aR - aL) / sumA : 0;
        const pwr = 0.5 * (aL * aL + aR * aR);
        const eDb = pwr > 1e-16 ? 10 * Math.log10(pwr) : -160;
        // Apply +3 dB/oct pink-noise perceptual tilt (anchored at 1 kHz) so highs & air glow evenly with bass
        const tiltedDb = eDb > -158 ? eDb + 3.0 * Math.log2(Math.max(20, hz) / 1000.0) : -160;
        const normInt = Math.max(0, Math.min(1, (tiltedDb - floorDb) / spanDb));
        // Smoothly pull pan back to center (0) as energy drops toward noise floor so cutoff/silent bands stay centered
        const pullT = Math.max(0, Math.min(1, (normInt - 0.02) / 0.14));
        const panWeight = pullT * pullT * (3 - 2 * pullT);
        this.panRawBuf[i] = panRaw * panWeight;
        this.intRawBuf[i] = normInt;
      }

      // Pass 2: Energy-weighted 5-tap vertical smoothing for a silky ribbon without harsh sawtooth
      for (let i = 0; i < rows; i++) {
        let wSum = 0;
        let pSum = 0;
        let iSum = 0;
        let kSum = 0;
        const kWeights = [0.1, 0.22, 0.36, 0.22, 0.1];
        for (let d = -2; d <= 2; d++) {
          const j = Math.max(0, Math.min(rows - 1, i + d));
          const kw = kWeights[d + 2]!;
          const ij = this.intRawBuf[j]!;
          const ew = kw * (0.05 + ij * ij);
          pSum += this.panRawBuf[j]! * ew;
          wSum += ew;
          iSum += ij * kw;
          kSum += kw;
        }
        const panFiltered = wSum > 0 ? pSum / wSum : this.panRawBuf[i]!;
        const intFiltered = kSum > 0 ? iSum / kSum : this.intRawBuf[i]!;

        const py = ((i + 0.5) / rows) * plot.h;
        const hz = viewport.screenYToFreq(py, plot.h);
        let spreadRaw = 0.06;
        if (hasStereo && corrArr && corrArr.length > 1) {
          const cVal = sampleLinearSpectrum(corrArr, Math.min(bins, corrArr.length), hz, nyq);
          spreadRaw = Math.max(0.05, Math.min(0.85, (1.0 - Math.max(-1, Math.min(1, cVal))) * 0.45));
        }

        if (resetSmooth) {
          this.panSmooth[i] = panFiltered;
          this.intSmooth[i] = intFiltered;
          this.widthSmooth[i] = spreadRaw;
        } else {
          this.panSmooth[i] = this.panSmooth[i]! + (panFiltered - this.panSmooth[i]!) * alphaPan;
          const prevI = this.intSmooth[i]!;
          const aI = intFiltered >= prevI ? alphaAtk : alphaRel;
          this.intSmooth[i] = prevI + (intFiltered - prevI) * aI;
          this.widthSmooth[i] = this.widthSmooth[i]! + (spreadRaw - this.widthSmooth[i]!) * alphaPan;
        }
      }
      this.smoothRows = rows;

      if (showHalo) {
        // Dual-buffer ping-pong trail update:
        // Each half-epoch, the retiring buffer smoothly fades its composite alpha to exact 0.0
        // and is hard-cleared, guaranteeing zero permanent 8-bit alpha quantization gray shadows on 240 Hz displays.
        const kEpochSec = timing.epochSec;
        if (isPlaying && !hovering) {
          this.epochAgeSec += dtSec;
          if (this.epochAgeSec >= kEpochSec) {
            this.epochAgeSec %= kEpochSec;
            this.activeTrail = 1 - this.activeTrail;
            const freshCtx = this.trailCtxs[this.activeTrail]!;
            const freshCanvas = this.trailCanvases[this.activeTrail]!;
            freshCtx.setTransform(1, 0, 0, 1, 0, 0);
            freshCtx.clearRect(0, 0, freshCanvas.width, freshCanvas.height);
          }
        } else {
          this.epochAgeSec = 0;
          this.fadeAccumSec = 0;
          for (let k = 0; k < 2; k++) {
            this.trailCtxs[k]!.setTransform(1, 0, 0, 1, 0, 0);
            this.trailCtxs[k]!.clearRect(0, 0, this.trailCanvases[k]!.width, this.trailCanvases[k]!.height);
          }
        }

        const tctx = this.trailCtxs[this.activeTrail]!;
        const tCanvas = this.trailCanvases[this.activeTrail]!;
        tctx.save();
        tctx.setTransform(1, 0, 0, 1, 0, 0);
        if (isPlaying && !hovering) {
          // Quantized fade steps (alpha >= 0.14) avoid 8-bit rounding stalls while active
          this.fadeAccumSec += dtSec;
          if (this.fadeAccumSec >= timing.fadeStepSec) {
            const fadeAlpha = Math.min(0.6, 1.0 - Math.exp(-this.fadeAccumSec / timing.tauSec));
            this.fadeAccumSec = 0;
            tctx.globalCompositeOperation = "destination-out";
            tctx.fillStyle = `rgba(0, 0, 0, ${fadeAlpha.toFixed(4)})`;
            tctx.fillRect(0, 0, tCanvas.width, tCanvas.height);
          }
        }

        tctx.setTransform(dpr, 0, 0, dpr, 0, 0);
        tctx.globalCompositeOperation = "lighter";

        // Scale additive per-frame deposit by dtSec * 60 so 240 Hz matches 60 Hz equilibrium brightness
        const rateScale = isPlaying && !hovering ? Math.min(1.25, Math.max(0.18, dtSec * 60.0)) : 1.0;

        let seed = (this.frameSeed = (this.frameSeed * 1664525 + 1013904223) >>> 0);
        const nextRand = (): number => {
          seed = (seed * 1664525 + 1013904223) >>> 0;
          return ((seed >>> 8) & 0xffffff) / 0x1000000;
        };

        const stepPx = plot.h / rows;
        for (let i = 0; i < rows; i++) {
          const inten = this.intSmooth[i]!;
          if (inten < 0.1) continue;

          const py = ((i + 0.5) / rows) * plot.h;
          const y = plot.y + py;
          const hz = viewport.screenYToFreq(py, plot.h);
          const pan = this.panSmooth[i]!;
          const [r, g, b] = sampleRgb(hz, pan);
          const x = cx + pan * halfW;
          const spread = this.widthSmooth[i]!;
          const energy = Math.pow(inten, 1.45);

          // 1. Soft radial-gradient nebula halo (translucent cosmic glow around the ribbon)
          const rad = Math.max(5, Math.min(20, (5 + spread * halfW * 0.28) * (0.45 + 0.65 * inten)));
          const centerAlpha = (isPlaying && !hovering ? 0.085 * rateScale : 0.24) * energy;
          if (centerAlpha > 0.004) {
            const rg = tctx.createRadialGradient(x, y, 0, x, y, rad);
            rg.addColorStop(0, `rgba(${r}, ${g}, ${b}, ${centerAlpha.toFixed(4)})`);
            rg.addColorStop(0.45, `rgba(${r}, ${g}, ${b}, ${(centerAlpha * 0.4).toFixed(4)})`);
            rg.addColorStop(1, `rgba(${r}, ${g}, ${b}, 0)`);
            tctx.fillStyle = rg;
            tctx.fillRect(x - rad, y - rad, rad * 2, rad * 2);
          }

          // 2. Sparkling nebula stardust particles scattered across stereo spread
          const specks = inten > 0.45 ? 3 : inten > 0.22 ? 2 : 1;
          for (let s = 0; s < specks; s++) {
            const jitter = (nextRand() + nextRand() - 1.0) * (2.5 + spread * halfW * 0.42);
            const sx = Math.max(padX + 1, Math.min(padX + innerW - 1, x + jitter));
            const sy = y + (nextRand() - 0.5) * stepPx * 1.4;
            const size = 1.0 + inten * 1.05;
            const spAlpha = (isPlaying && !hovering ? 0.48 * rateScale : 0.72) * energy;
            tctx.fillStyle = `rgba(${Math.min(255, r + 60)}, ${Math.min(255, g + 60)}, ${Math.min(255, b + 60)}, ${Math.min(1, spAlpha).toFixed(3)})`;
            tctx.fillRect(sx - size * 0.5, sy - size * 0.5, size, size);
          }
        }
        tctx.restore();
      }
    }

    // Composite both ping-pong nebula trail layers (retiring buffer smoothly decays to exact 0)
    if (showHalo) {
      ctx.save();
      ctx.setTransform(1, 0, 0, 1, 0, 0);
      const retiringIdx = 1 - this.activeTrail;
      const retireProgress = Math.min(1, Math.max(0, this.epochAgeSec / timing.epochSec));
      const retireAlpha = (1 - retireProgress) * Math.exp(-this.epochAgeSec / timing.tauSec);
      if (retireAlpha > 0.01) {
        ctx.globalAlpha = retireAlpha;
        ctx.drawImage(this.trailCanvases[retiringIdx]!, 0, 0);
      }
      ctx.globalAlpha = 1.0;
      ctx.drawImage(this.trailCanvases[this.activeTrail]!, 0, 0);
      ctx.restore();
    }

    // Draw crisp luminous frequency-rainbow core ribbon (soft glow underlay + sharp bright spine)
    if (this.smoothRows > 2) {
      const n = this.smoothRows;
      ctx.save();
      ctx.globalCompositeOperation = "lighter";
      ctx.lineCap = "round";
      ctx.lineJoin = "round";

      for (let i = 1; i < n; i++) {
        const i0 = this.intSmooth[i - 1]!;
        const i1 = this.intSmooth[i]!;
        const segInt = 0.5 * (i0 + i1);

        const py0 = i === 1 ? 0 : ((i - 0.5) / n) * plot.h;
        const py1 = i === n - 1 ? plot.h : ((i + 0.5) / n) * plot.h;
        const hz = viewport.screenYToFreq(0.5 * (py0 + py1), plot.h);
        const segPan = 0.5 * (this.panSmooth[i - 1]! + this.panSmooth[i]!);
        const [r, g, b] = sampleRgb(hz, segPan);
        const x0 = cx + this.panSmooth[i - 1]! * halfW;
        const x1 = cx + this.panSmooth[i]! * halfW;

        // Soft colored halo stroke along the spine (fades out cleanly in silent/cutoff regions)
        if (segInt > 0.06) {
          const glowA = Math.min(0.42, ((segInt - 0.06) / 0.94) * 0.44);
          ctx.strokeStyle = `rgba(${r}, ${g}, ${b}, ${glowA.toFixed(3)})`;
          ctx.lineWidth = 3.2;
          ctx.beginPath();
          ctx.moveTo(x0, plot.y + py0);
          ctx.lineTo(x1, plot.y + py1);
          ctx.stroke();
        }

        // Continuous full-height core ribbon: vibrant bright spine on active bands, subtle center filament in silence
        const activeT = Math.min(1, segInt / 0.14);
        const coreA = Math.min(0.96, 0.16 + activeT * 0.24 + segInt * 0.62);
        const lift = Math.round(55 * Math.min(1, segInt * 3.0));
        ctx.strokeStyle = `rgba(${Math.min(255, r + lift)}, ${Math.min(255, g + lift)}, ${Math.min(255, b + lift)}, ${coreA.toFixed(3)})`;
        ctx.lineWidth = 0.95 + Math.min(1, segInt * 2.5) * 0.55;
        ctx.beginPath();
        ctx.moveTo(x0, plot.y + py0);
        ctx.lineTo(x1, plot.y + py1);
        ctx.stroke();

        // Bright white-hot pinpoint sparkles on strong tonal peaks
        if (i1 > 0.52) {
          const pa = Math.min(0.9, (i1 - 0.45) * 1.65);
          ctx.fillStyle = `rgba(255, 255, 255, ${pa.toFixed(3)})`;
          ctx.fillRect(x1 - 1.0, plot.y + py1 - 1.0, 2.0, 2.0);
        }
      }
      ctx.restore();
    }

    // Frozen badge indicator in Nebula mode
    if (frozen && plot.h >= 28) {
      const tag = "FROZEN";
      ctx.save();
      ctx.font = "600 8.5px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
      const tw = ctx.measureText(tag).width + 8;
      const bx = padX + innerW - tw - 2;
      const by = plot.y + 4;
      ctx.fillStyle = "rgba(42, 12, 46, 0.86)";
      ctx.strokeStyle = "rgba(232, 121, 249, 0.65)";
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.roundRect(bx, by, tw, 13, 3);
      ctx.fill();
      ctx.stroke();
      ctx.fillStyle = "#f5d0fe";
      ctx.textAlign = "right";
      ctx.textBaseline = "middle";
      ctx.fillText(tag, bx + tw - 4, by + 7);
      ctx.restore();
    }

    // Interactive hover crosshair & spatial readout pill (Freq · Pitch · Pan · dBFS · φ)
    if (hover && hover.y >= plot.y && hover.y <= plot.y + plot.h) {
      const hy = hover.y;
      const hx = Math.max(padX, Math.min(padX + innerW, hover.x));
      const hoverPy = hy - plot.y;
      const hoverHz = viewport.screenYToFreq(hoverPy, plot.h);
      const pitch = formatPitchNoteTabular(hoverHz);
      const cursorPan = Math.max(-1, Math.min(1, (hx - cx) / Math.max(1, halfW)));

      let measuredPan: number | null = null;
      let measuredDb: number | null = null;
      let dotX: number | null = null;
      if (this.smoothRows > 1) {
        const rowIdx = Math.max(
          0,
          Math.min(this.smoothRows - 1, Math.floor((hoverPy / plot.h) * this.smoothRows)),
        );
        const inten = this.intSmooth[rowIdx]!;
        if (inten > 0.05) {
          measuredPan = this.panSmooth[rowIdx]!;
          measuredDb = floorDb + inten * spanDb;
          dotX = cx + measuredPan * halfW;
        }
      }

      let hoverCorr: number | null = null;
      if (corrData && corrBins && corrBins > 1 && corrNyquistHz && corrNyquistHz > 0) {
        hoverCorr = Math.min(
          1,
          Math.max(-1, sampleLinearSpectrum(corrData, corrBins, hoverHz, corrNyquistHz)),
        );
      }

      ctx.save();
      ctx.setLineDash([3, 3]);
      ctx.strokeStyle = "rgba(56, 189, 248, 0.62)";
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.moveTo(padX, hy);
      ctx.lineTo(padX + innerW, hy);
      ctx.moveTo(hx, plot.y);
      ctx.lineTo(hx, plot.y + plot.h);
      ctx.stroke();
      ctx.setLineDash([]);

      if (dotX !== null) {
        const [r, g, b] = sampleRgb(hoverHz, measuredPan ?? cursorPan);
        ctx.fillStyle = `rgb(${r}, ${g}, ${b})`;
        ctx.beginPath();
        ctx.arc(dotX, hy, 3.3, 0, Math.PI * 2);
        ctx.fill();
        ctx.strokeStyle = "#f8fafc";
        ctx.lineWidth = 1.2;
        ctx.stroke();
      }

      const fontRow1 = "600 10px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
      const fontRow2 = "500 9.5px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
      const freqStr = formatFreqHzTabular(hoverHz);
      const panText = formatPanLabel(measuredPan ?? cursorPan);
      const dbText = measuredDb !== null ? `${measuredDb.toFixed(1).padStart(6, " ")} dB` : "";
      const left2 = dbText ? `${panText} ${dbText}` : panText;
      const corrStr = hoverCorr !== null ? `φ ${hoverCorr >= 0 ? "+" : ""}${hoverCorr.toFixed(2)}` : "";

      ctx.font = fontRow1;
      const col1W1 = ctx.measureText("99.99 kHz").width;
      const col2W1 = ctx.measureText("C#9 +50¢").width;
      ctx.font = fontRow2;
      const col1W2 = ctx.measureText("L 100% -140.0 dB").width;
      const col2W2 = ctx.measureText("φ +1.00").width;

      // Fixed 2-column layout so all 4 fields and card width stay dead steady while sweeping vertically
      const padInner = 6;
      const colGap = 8;
      const leftColW = Math.max(col1W1, col1W2);
      const rightColW = Math.max(col2W1, col2W2);
      const cardW = Math.min(innerW - 4, Math.ceil(padInner * 2 + leftColW + colGap + rightColW));
      const cardH = 31;
      const cardX = padX + 2;
      const nearTop = hoverPy < 52;
      const cardY = nearTop ? plot.y + plot.h - cardH - 4 : plot.y + 4;

      ctx.fillStyle = "rgba(9, 12, 19, 0.92)";
      ctx.strokeStyle = "rgba(167, 139, 250, 0.55)";
      ctx.lineWidth = 1;
      ctx.beginPath();
      ctx.roundRect(cardX, cardY, cardW, cardH, 4);
      ctx.fill();
      ctx.stroke();

      ctx.save();
      ctx.beginPath();
      ctx.roundRect(cardX, cardY, cardW, cardH, 4);
      ctx.clip();

      const col1X = cardX + padInner;
      const col2X = col1X + leftColW + colGap;

      ctx.textAlign = "left";
      ctx.textBaseline = "top";
      ctx.font = fontRow1;
      ctx.fillStyle = "#e0f2fe";
      ctx.fillText(freqStr, col1X, cardY + 4);
      ctx.fillText(pitch, col2X, cardY + 4);

      ctx.font = fontRow2;
      ctx.fillStyle = "#cbd5e1";
      ctx.fillText(left2, col1X, cardY + 17);
      if (hoverCorr !== null) {
        ctx.fillStyle = hoverCorr < -0.2 ? "#fb7185" : hoverCorr < 0.2 ? "#fbbf24" : "#34d399";
        ctx.fillText(corrStr, col2X, cardY + 17);
      }
      ctx.restore();
      ctx.restore();
    }
  }
}
