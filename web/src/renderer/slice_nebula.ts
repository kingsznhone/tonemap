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

const SPRITE_COUNT = 32;
const SPRITE_SIZE = 32;
const SPRITE_HALF = SPRITE_SIZE * 0.5;
const MAX_DUST_PARTICLES = 768;
const KERNEL_WEIGHTS = [0.1, 0.22, 0.36, 0.22, 0.1] as const;
const INV_LOG2_1000 = 1 / Math.log2(1000);
const FREQ_COLOR_STOPS: readonly [number, number, number, number][] = [
  [0.0, 244, 63, 78],
  [0.2, 249, 115, 22],
  [0.36, 250, 204, 21],
  [0.52, 34, 197, 94],
  [0.68, 6, 214, 224],
  [0.84, 99, 102, 241],
  [1.0, 217, 70, 239],
];

function freqNormToRgb(t: number): [number, number, number] {
  const clamped = Math.max(0, Math.min(1, t));
  for (let i = 0; i < FREQ_COLOR_STOPS.length - 1; i++) {
    const s0 = FREQ_COLOR_STOPS[i]!;
    const s1 = FREQ_COLOR_STOPS[i + 1]!;
    if (clamped <= s1[0]) {
      const u = Math.max(0, Math.min(1, (clamped - s0[0]) / Math.max(1e-6, s1[0] - s0[0])));
      return [
        Math.round(s0[1] + (s1[1] - s0[1]) * u),
        Math.round(s0[2] + (s1[2] - s0[2]) * u),
        Math.round(s0[3] + (s1[3] - s0[3]) * u),
      ];
    }
  }
  return [217, 70, 239];
}

/** Maps acoustic frequency (20 Hz -> 20 kHz, log scale) to Aurora rainbow RGB. */
export function freqToNebulaRgb(hz: number): [number, number, number] {
  const f = Math.max(20, Math.min(20000, hz));
  const t = Math.log2(f / 20) * INV_LOG2_1000; // 0..1 across ~10 octaves
  return freqNormToRgb(t);
}

interface NebulaSpriteAtlas {
  canvas: HTMLCanvasElement;
  dustColors: string[];
}

function buildSpriteAtlas(sampleColor: (bucketNorm: number) => [number, number, number]): NebulaSpriteAtlas {
  const canvas = document.createElement("canvas");
  canvas.width = SPRITE_COUNT * SPRITE_SIZE;
  canvas.height = SPRITE_SIZE;
  const ctx = canvas.getContext("2d");
  const dustColors: string[] = [];
  for (let b = 0; b < SPRITE_COUNT; b++) {
    const [r, g, bl] = sampleColor(b / (SPRITE_COUNT - 1));
    dustColors.push(`rgb(${Math.min(255, r + 60)}, ${Math.min(255, g + 60)}, ${Math.min(255, bl + 60)})`);
    if (ctx) {
      const cx = b * SPRITE_SIZE + SPRITE_HALF;
      const rg = ctx.createRadialGradient(cx, SPRITE_HALF, 0, cx, SPRITE_HALF, SPRITE_HALF);
      rg.addColorStop(0, `rgba(${r}, ${g}, ${bl}, 1)`);
      rg.addColorStop(0.45, `rgba(${r}, ${g}, ${bl}, 0.4)`);
      rg.addColorStop(1, `rgba(${r}, ${g}, ${bl}, 0)`);
      ctx.fillStyle = rg;
      ctx.fillRect(b * SPRITE_SIZE, 0, SPRITE_SIZE, SPRITE_SIZE);
    }
  }
  return { canvas, dustColors };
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
  private readonly rowPy = new Float32Array(320);
  private readonly rowHz = new Float32Array(320);
  private readonly rowPinkTilt = new Float32Array(320);
  private readonly rowFreqIdx = new Uint8Array(320);
  private readonly ribbonX = new Float32Array(320);
  private readonly ribbonY = new Float32Array(320);
  private readonly dustX = new Float32Array(MAX_DUST_PARTICLES);
  private readonly dustY = new Float32Array(MAX_DUST_PARTICLES);
  private readonly dustSize = new Float32Array(MAX_DUST_PARTICLES);
  private readonly dustNext = new Int16Array(MAX_DUST_PARTICLES);
  private readonly bucketHead = new Int16Array(SPRITE_COUNT);
  private readonly bucketAlphaSum = new Float32Array(SPRITE_COUNT);
  private readonly bucketCount = new Uint16Array(SPRITE_COUNT);
  private rowLutSig = "";
  private freqAtlas: NebulaSpriteAtlas | null = null;
  private panAtlas: NebulaSpriteAtlas | null = null;
  private gradCtx: CanvasRenderingContext2D | null = null;
  private freqGradSig = "";
  private freqGlowGrad: CanvasGradient | null = null;
  private freqCoreGrad: CanvasGradient | null = null;
  private panGradSig = "";
  private panGlowGrad: CanvasGradient | null = null;
  private panCoreGrad: CanvasGradient | null = null;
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

  private ensureRowLut(viewport: Viewport, plotH: number, rows: number): void {
    const sig = `${viewport.freqScale}:${viewport.fMin.toFixed(2)}:${viewport.fMax.toFixed(2)}:${plotH.toFixed(1)}:${rows}`;
    if (this.rowLutSig === sig) return;
    this.rowLutSig = sig;
    const invRows = 1 / rows;
    for (let i = 0; i < rows; i++) {
      const py = (i + 0.5) * invRows * plotH;
      const hz = viewport.screenYToFreq(py, plotH);
      this.rowPy[i] = py;
      this.rowHz[i] = hz;
      this.rowPinkTilt[i] = 3.0 * Math.log2(Math.max(20, hz) * 0.001);
      const clampedF = Math.max(20, Math.min(20000, hz));
      const t = Math.log2(clampedF / 20) * INV_LOG2_1000;
      this.rowFreqIdx[i] = Math.min(SPRITE_COUNT - 1, Math.max(0, Math.round(t * (SPRITE_COUNT - 1))));
    }
  }

  private getSpriteAtlas(colorMode: NebulaColorMode): NebulaSpriteAtlas {
    if (colorMode === "pan") {
      if (!this.panAtlas) {
        this.panAtlas = buildSpriteAtlas((t) => panToNebulaRgb(t * 2 - 1));
      }
      return this.panAtlas;
    }
    if (!this.freqAtlas) {
      this.freqAtlas = buildSpriteAtlas((t) => freqNormToRgb(t));
    }
    return this.freqAtlas;
  }

  private getRibbonGradients(
    ctx: CanvasRenderingContext2D,
    colorMode: NebulaColorMode,
    plot: PlotRect,
    viewport: Viewport,
    cx: number,
    halfW: number,
  ): { glow: CanvasGradient; core: CanvasGradient } {
    if (this.gradCtx !== ctx) {
      this.gradCtx = ctx;
      this.freqGradSig = "";
      this.panGradSig = "";
    }
    if (colorMode === "pan") {
      const sig = `${cx.toFixed(1)}:${halfW.toFixed(1)}`;
      if (this.panGradSig !== sig || !this.panGlowGrad || !this.panCoreGrad) {
        const glow = ctx.createLinearGradient(cx - halfW, 0, cx + halfW, 0);
        const core = ctx.createLinearGradient(cx - halfW, 0, cx + halfW, 0);
        const stops = 16;
        for (let s = 0; s <= stops; s++) {
          const u = s / stops;
          const [r, g, b] = panToNebulaRgb(u * 2 - 1);
          glow.addColorStop(u, `rgb(${r}, ${g}, ${b})`);
          core.addColorStop(
            u,
            `rgb(${Math.min(255, r + 45)}, ${Math.min(255, g + 45)}, ${Math.min(255, b + 45)})`,
          );
        }
        this.panGlowGrad = glow;
        this.panCoreGrad = core;
        this.panGradSig = sig;
      }
      return { glow: this.panGlowGrad, core: this.panCoreGrad };
    }

    const sig = `${viewport.freqScale}:${viewport.fMin.toFixed(2)}:${viewport.fMax.toFixed(2)}:${plot.y.toFixed(1)}:${plot.h.toFixed(1)}`;
    if (this.freqGradSig !== sig || !this.freqGlowGrad || !this.freqCoreGrad) {
      const glow = ctx.createLinearGradient(0, plot.y, 0, plot.y + plot.h);
      const core = ctx.createLinearGradient(0, plot.y, 0, plot.y + plot.h);
      const stops = 16;
      for (let s = 0; s <= stops; s++) {
        const u = s / stops;
        const hz = viewport.screenYToFreq(u * plot.h, plot.h);
        const [r, g, b] = freqToNebulaRgb(hz);
        glow.addColorStop(u, `rgb(${r}, ${g}, ${b})`);
        core.addColorStop(
          u,
          `rgb(${Math.min(255, r + 45)}, ${Math.min(255, g + 45)}, ${Math.min(255, b + 45)})`,
        );
      }
      this.freqGlowGrad = glow;
      this.freqCoreGrad = core;
      this.freqGradSig = sig;
    }
    return { glow: this.freqGlowGrad, core: this.freqCoreGrad };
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
    const invSpanDb = 1 / spanDb;
    const cx = padX + innerW * 0.5;
    const halfW = innerW * 0.48;
    const rows = Math.max(48, Math.min(240, Math.round(plot.h / 2)));
    this.ensureRowLut(viewport, plot.h, rows);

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

      // Pass 1: Sample raw per-row stereo pan & energy using cached Y -> Hz & pink-tilt LUT
      for (let i = 0; i < rows; i++) {
        const hz = this.rowHz[i]!;
        const lDb = sampleCurveRawDb(lCurve, bins, hz, nyq);
        const rDb = sampleCurveRawDb(rCurve, bins, hz, nyq);

        const aL = lDb > -158 ? Math.pow(10, lDb * 0.05) : 0;
        const aR = rDb > -158 ? Math.pow(10, rDb * 0.05) : 0;
        const sumA = aL + aR;
        const panRaw = hasStereo && sumA > 1e-10 ? (aR - aL) / sumA : 0;
        const pwr = 0.5 * (aL * aL + aR * aR);
        const eDb = pwr > 1e-16 ? 10 * Math.log10(pwr) : -160;
        // Apply +3 dB/oct pink-noise perceptual tilt (anchored at 1 kHz) so highs & air glow evenly with bass
        const tiltedDb = eDb > -158 ? eDb + this.rowPinkTilt[i]! : -160;
        const normInt = Math.max(0, Math.min(1, (tiltedDb - floorDb) * invSpanDb));
        // Smoothly pull pan back to center (0) as energy drops toward noise floor so cutoff/silent bands stay centered
        const pullT = Math.max(0, Math.min(1, (normInt - 0.02) / 0.14));
        const panWeight = pullT * pullT * (3 - 2 * pullT);
        this.panRawBuf[i] = panRaw * panWeight;
        this.intRawBuf[i] = normInt;
      }

      // Pass 2: Energy-weighted 5-tap vertical smoothing for a silky ribbon without harsh sawtooth
      const corrLen = hasStereo && corrArr && corrArr.length > 1 ? Math.min(bins, corrArr.length) : 0;
      for (let i = 0; i < rows; i++) {
        let wSum = 0;
        let pSum = 0;
        let iSum = 0;
        let kSum = 0;
        for (let d = -2; d <= 2; d++) {
          const j = Math.max(0, Math.min(rows - 1, i + d));
          const kw = KERNEL_WEIGHTS[d + 2]!;
          const ij = this.intRawBuf[j]!;
          const ew = kw * (0.05 + ij * ij);
          pSum += this.panRawBuf[j]! * ew;
          wSum += ew;
          iSum += ij * kw;
          kSum += kw;
        }
        const panFiltered = wSum > 0 ? pSum / wSum : this.panRawBuf[i]!;
        const intFiltered = kSum > 0 ? iSum / kSum : this.intRawBuf[i]!;

        let spreadRaw = 0.06;
        if (corrLen > 1 && corrArr) {
          const cVal = sampleLinearSpectrum(corrArr, corrLen, this.rowHz[i]!, nyq);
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

        const atlas = this.getSpriteAtlas(colorMode);
        const spriteSheet = atlas.canvas;
        const dustPalette = atlas.dustColors;
        const isPanMode = colorMode === "pan";
        const haloStep = rows > 120 ? 2 : 1;
        const haloGain = haloStep === 2 ? 1.8 : 1.0;
        const baseHaloScale = (isPlaying && !hovering ? 0.085 * rateScale : 0.24) * haloGain;
        const baseDustScale = isPlaying && !hovering ? 0.48 * rateScale : 0.72;
        const stepPx = plot.h / rows;
        const minX = padX + 1;
        const maxX = padX + innerW - 1;

        this.bucketHead.fill(-1);
        this.bucketAlphaSum.fill(0);
        this.bucketCount.fill(0);
        let dustLen = 0;

        for (let i = 0; i < rows; i++) {
          const inten = this.intSmooth[i]!;
          if (inten < 0.1) continue;

          const y = plot.y + this.rowPy[i]!;
          const pan = this.panSmooth[i]!;
          const colorIdx = isPanMode
            ? Math.min(SPRITE_COUNT - 1, Math.max(0, Math.round((pan * 0.5 + 0.5) * (SPRITE_COUNT - 1))))
            : this.rowFreqIdx[i]!;
          const x = cx + pan * halfW;
          const spread = this.widthSmooth[i]!;
          const energy = Math.pow(inten, 1.45);

          // 1. Pre-baked radial halo sprite blit (0 createRadialGradient allocations per frame)
          if ((i & (haloStep - 1)) === 0) {
            const rad = Math.max(5, Math.min(20, (5 + spread * halfW * 0.28) * (0.45 + 0.65 * inten)));
            const centerAlpha = Math.min(1, baseHaloScale * energy);
            if (centerAlpha > 0.004) {
              tctx.globalAlpha = centerAlpha;
              tctx.drawImage(
                spriteSheet,
                colorIdx * SPRITE_SIZE,
                0,
                SPRITE_SIZE,
                SPRITE_SIZE,
                x - rad,
                y - rad,
                rad * 2,
                rad * 2,
              );
            }
          }

          // 2. Collect stardust specks into 32 quantized color buckets for batched path fill
          const specks = inten > 0.45 ? 3 : inten > 0.22 ? 2 : 1;
          const spAlpha = Math.min(1, baseDustScale * energy);
          const size = 1.0 + inten * 1.05;
          const halfSize = size * 0.5;
          const spreadRange = 2.5 + spread * halfW * 0.42;
          const ySpread = stepPx * 1.4;
          for (let s = 0; s < specks && dustLen < MAX_DUST_PARTICLES; s++) {
            const jitter = (nextRand() + nextRand() - 1.0) * spreadRange;
            const sx = Math.max(minX, Math.min(maxX, x + jitter));
            const sy = y + (nextRand() - 0.5) * ySpread;
            const idx = dustLen++;
            this.dustX[idx] = sx - halfSize;
            this.dustY[idx] = sy - halfSize;
            this.dustSize[idx] = size;
            this.dustNext[idx] = this.bucketHead[colorIdx]!;
            this.bucketHead[colorIdx] = idx;
            this.bucketAlphaSum[colorIdx] = this.bucketAlphaSum[colorIdx]! + spAlpha;
            this.bucketCount[colorIdx] = this.bucketCount[colorIdx]! + 1;
          }
        }

        // Flush at most 32 color-batched stardust fills instead of up to 720 individual fillRects
        for (let b = 0; b < SPRITE_COUNT; b++) {
          const cnt = this.bucketCount[b]!;
          if (cnt === 0) continue;
          tctx.fillStyle = dustPalette[b]!;
          tctx.globalAlpha = Math.min(1, this.bucketAlphaSum[b]! / cnt);
          tctx.beginPath();
          let idx = this.bucketHead[b]!;
          while (idx !== -1) {
            const s = this.dustSize[idx]!;
            tctx.rect(this.dustX[idx]!, this.dustY[idx]!, s, s);
            idx = this.dustNext[idx]!;
          }
          tctx.fill();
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

    // Draw crisp luminous frequency-rainbow / pan-colored core ribbon in ~6 batched gradient strokes
    // (replaces ~480 per-segment strokes + CSS string parses with cached LinearGradient tiers)
    if (this.smoothRows > 2) {
      const n = this.smoothRows;
      if (this.rowLutSig === "" || n !== rows) {
        this.ensureRowLut(viewport, plot.h, n);
      }
      const rx = this.ribbonX;
      const ry = this.ribbonY;
      for (let i = 0; i < n; i++) {
        rx[i] = cx + this.panSmooth[i]! * halfW;
        ry[i] = plot.y + (i === 0 ? 0 : i === n - 1 ? plot.h : this.rowPy[i]!);
      }

      const grads = this.getRibbonGradients(ctx, colorMode, plot, viewport, cx, halfW);
      ctx.save();
      ctx.globalCompositeOperation = "lighter";
      ctx.lineCap = "round";
      ctx.lineJoin = "round";

      const strokeTier = (
        lo: number,
        hi: number,
        lineWidth: number,
        alpha: number,
        style: CanvasGradient,
      ): void => {
        let hasAny = false;
        let inRun = false;
        ctx.beginPath();
        for (let i = 1; i < n; i++) {
          const segInt = 0.5 * (this.intSmooth[i - 1]! + this.intSmooth[i]!);
          if (segInt > lo && segInt <= hi) {
            if (!inRun) {
              ctx.moveTo(rx[i - 1]!, ry[i - 1]!);
              inRun = true;
            }
            ctx.lineTo(rx[i]!, ry[i]!);
            hasAny = true;
          } else {
            inRun = false;
          }
        }
        if (hasAny) {
          ctx.strokeStyle = style;
          ctx.lineWidth = lineWidth;
          ctx.globalAlpha = alpha;
          ctx.stroke();
        }
      };

      // Soft colored halo underlay along active spine regions (3 intensity tiers)
      strokeTier(0.06, 0.34, 3.2, 0.16, grads.glow);
      strokeTier(0.34, 0.66, 3.2, 0.29, grads.glow);
      strokeTier(0.66, Infinity, 3.2, 0.42, grads.glow);

      // Continuous full-height bright core spine (3 intensity tiers)
      strokeTier(-Infinity, 0.14, 1.0, 0.28, grads.core);
      strokeTier(0.14, 0.48, 1.25, 0.66, grads.core);
      strokeTier(0.48, Infinity, 1.5, 0.96, grads.core);

      // Bright white-hot pinpoint sparkles on strong tonal peaks (single batched fill)
      let hasPeaks = false;
      ctx.beginPath();
      for (let i = 1; i < n; i++) {
        if (this.intSmooth[i]! > 0.52) {
          ctx.rect(rx[i]! - 1.0, ry[i]! - 1.0, 2.0, 2.0);
          hasPeaks = true;
        }
      }
      if (hasPeaks) {
        ctx.fillStyle = "#ffffff";
        ctx.globalAlpha = 0.78;
        ctx.fill();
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
