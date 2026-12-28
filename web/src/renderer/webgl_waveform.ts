import type { ChannelMode, WaveformFrame } from "../bridge/protocol";
import type { PlotRect } from "./axis_drawing";
import type { Viewport } from "./viewport";
import { WaveBucketScratch, lanczos3, prepareSlopeCompensatedRibbon } from "./waveform_buckets";
import { lanePaletteFor } from "./waveform_chrome";

const RIBBON_VS = `#version 300 es
precision highp float;
precision highp int;
layout(location = 0) in vec4 a_p0;
layout(location = 1) in vec2 a_p1;
uniform vec2 u_canvasSize;
out vec2 v_bounds;
flat out vec4 v_aa;
void main() {
  float x0 = a_p0.x;
  float yT0 = a_p0.y;
  float yB0 = a_p0.z;
  float x1 = a_p0.w;
  float yT1 = a_p1.x;
  float yB1 = a_p1.y;
  float dx = max(1e-4, x1 - x0);
  float gTop = length(vec2(1.0, (yT1 - yT0) / dx));
  float gBot = length(vec2(1.0, (yB1 - yB0) / dx));
  float minYT = min(yT0, yT1);
  float maxYB = max(yB0, yB1);

  float isRight = float(gl_VertexID & 1);
  float isBot = float((gl_VertexID >> 1) & 1);
  float px = mix(x0, x1, isRight);
  float py = mix(minYT - 1.0, maxYB + 1.0, isBot);

  v_bounds = vec2(mix(yT0, yT1, isRight), mix(yB0, yB1, isRight));
  v_aa = vec4(gTop, gBot, minYT, maxYB);

  float ndcX = (px / u_canvasSize.x) * 2.0 - 1.0;
  float ndcY = 1.0 - (py / u_canvasSize.y) * 2.0;
  gl_Position = vec4(ndcX, ndcY, 0.0, 1.0);
}
`;

const RIBBON_FS = `#version 300 es
precision highp float;
precision highp int;
in vec2 v_bounds;
flat in vec4 v_aa;
uniform float u_canvasH;
uniform vec4 u_color;
out vec4 fragColor;
void main() {
  float py = u_canvasH - gl_FragCoord.y;
  float cTopEdge = clamp((py - v_bounds.x) / v_aa.x + 0.5, 0.0, 1.0);
  float cBotEdge = clamp((v_bounds.y - py) / v_aa.y + 0.5, 0.0, 1.0);
  float cTopPeak = clamp(py - v_aa.z + 0.5, 0.0, 1.0);
  float cBotPeak = clamp(v_aa.w - py + 0.5, 0.0, 1.0);
  float cTop = min(cTopEdge, cTopPeak);
  float cBot = min(cBotEdge, cBotPeak);
  float cov = max(0.0, cTop + cBot - 1.0);
  if (cov <= 0.001) discard;
  fragColor = vec4(u_color.rgb, u_color.a * cov);
}
`;

const CAPSULE_VS = `#version 300 es
precision highp float;
precision highp int;
layout(location = 0) in vec4 a_seg;
uniform vec2 u_canvasSize;
uniform float u_halfWidth;
uniform int u_isRect;
out vec2 v_px;
out vec2 v_a;
out vec2 v_b;
void main() {
  vec2 corner = vec2((gl_VertexID & 1) == 0 ? -1.0 : 1.0, (gl_VertexID & 2) == 0 ? -1.0 : 1.0);
  vec2 p;
  if (u_isRect != 0) {
    vec2 lo = min(a_seg.xy, a_seg.zw);
    vec2 hi = max(a_seg.xy, a_seg.zw);
    p = mix(lo, hi, corner * 0.5 + 0.5);
    v_a = lo;
    v_b = hi;
  } else {
    vec2 a = a_seg.xy;
    vec2 b = a_seg.zw;
    vec2 ab = b - a;
    float len = length(ab);
    vec2 dir = len > 1e-4 ? ab / len : vec2(1.0, 0.0);
    vec2 nrm = vec2(-dir.y, dir.x);
    float pad = u_halfWidth + 1.0;
    vec2 along = corner.x < 0.0 ? a - dir * pad : b + dir * pad;
    p = along + nrm * (corner.y * pad);
    v_a = a;
    v_b = b;
  }
  v_px = p;
  float ndcX = (p.x / u_canvasSize.x) * 2.0 - 1.0;
  float ndcY = 1.0 - (p.y / u_canvasSize.y) * 2.0;
  gl_Position = vec4(ndcX, ndcY, 0.0, 1.0);
}
`;

const CAPSULE_FS = `#version 300 es
precision highp float;
precision highp int;
in vec2 v_px;
in vec2 v_a;
in vec2 v_b;
uniform float u_halfWidth;
uniform vec4 u_color;
uniform float u_dashOn;
uniform int u_isRect;
out vec4 fragColor;
void main() {
  if (u_isRect != 0) {
    fragColor = u_color;
    return;
  }
  if (u_dashOn > 0.0) {
    float phase = mod(v_px.x + v_px.y, u_dashOn * 2.0);
    if (phase > u_dashOn) discard;
  }
  vec2 pa = v_px - v_a;
  vec2 ba = v_b - v_a;
  float ba2 = dot(ba, ba);
  float h = ba2 > 1e-6 ? clamp(dot(pa, ba) / ba2, 0.0, 1.0) : 0.0;
  float dist = length(pa - ba * h);
  float cov = clamp(u_halfWidth - dist + 0.5, 0.0, 1.0);
  if (cov <= 0.001) discard;
  fragColor = vec4(u_color.rgb, u_color.a * cov);
}
`;

function compile(gl: WebGL2RenderingContext, type: number, src: string): WebGLShader {
  const sh = gl.createShader(type);
  if (!sh) throw new Error("Failed to allocate WebGL shader");
  gl.shaderSource(sh, src);
  gl.compileShader(sh);
  if (!gl.getShaderParameter(sh, gl.COMPILE_STATUS)) {
    const msg = gl.getShaderInfoLog(sh) ?? "Shader compile error";
    gl.deleteShader(sh);
    throw new Error(msg);
  }
  return sh;
}

function link(gl: WebGL2RenderingContext, vsSrc: string, fsSrc: string): WebGLProgram {
  const vs = compile(gl, gl.VERTEX_SHADER, vsSrc);
  const fs = compile(gl, gl.FRAGMENT_SHADER, fsSrc);
  const prog = gl.createProgram();
  if (!prog) throw new Error("Failed to allocate WebGL program");
  gl.attachShader(prog, vs);
  gl.attachShader(prog, fs);
  gl.linkProgram(prog);
  gl.deleteShader(vs);
  gl.deleteShader(fs);
  if (!gl.getProgramParameter(prog, gl.LINK_STATUS)) {
    const msg = gl.getProgramInfoLog(prog) ?? "Program link error";
    gl.deleteProgram(prog);
    throw new Error(msg);
  }
  return prog;
}

/** Mixes straight RGB against the dark lane backdrop so opaque alpha=1.0 strokes never double-brighten at joins. */
function premixColor(
  rgb: [number, number, number],
  alpha: number,
  bg: [number, number, number],
): [number, number, number, number] {
  return [
    (bg[0] + (rgb[0] - bg[0]) * alpha) / 255,
    (bg[1] + (rgb[1] - bg[1]) * alpha) / 255,
    (bg[2] + (rgb[2] - bg[2]) * alpha) / 255,
    1.0,
  ];
}

/**
 * Hardware-accelerated WebGL2 waveform renderer sharing `WebGLLayer.gl`.
 * Eliminates Chromium Skia's CPU concave-polygon triangulation (`GrTriangulator`) and
 * `lineJoin="round"` stroke tessellation stalls on 4K HiDPI and integrated-GPU laptops:
 * - Envelope ribbons: single O(N) `TRIANGLE_STRIP` with analytic `dFdx/dFdy` subpixel AA
 * - Deep-zoom raw PCM / 4x Lanczos / sample dots / clip bars: single `drawArraysInstanced` SDF pass
 */
export class WebGLWaveformRenderer {
  private readonly gl: WebGL2RenderingContext;
  private readonly scratch = new WaveBucketScratch();

  private ribbonProg: WebGLProgram | null = null;
  private ribbonVao: WebGLVertexArrayObject | null = null;
  private ribbonVbo: WebGLBuffer | null = null;
  private ribbonVboFloats = 0;
  private uRibCanvasSize: WebGLUniformLocation | null = null;
  private uRibCanvasH: WebGLUniformLocation | null = null;
  private uRibColor: WebGLUniformLocation | null = null;

  private capsuleProg: WebGLProgram | null = null;
  private capsuleVao: WebGLVertexArrayObject | null = null;
  private capsuleVbo: WebGLBuffer | null = null;
  private capsuleVboFloats = 0;
  private uCapCanvasSize: WebGLUniformLocation | null = null;
  private uCapHalfWidth: WebGLUniformLocation | null = null;
  private uCapColor: WebGLUniformLocation | null = null;
  private uCapDashOn: WebGLUniformLocation | null = null;
  private uCapIsRect: WebGLUniformLocation | null = null;

  private ribbonBuf = new Float32Array(0);
  private segBuf = new Float32Array(0);
  private dotBuf = new Float32Array(0);
  private clipBuf = new Float32Array(0);
  private contextLost = false;

  constructor(gl: WebGL2RenderingContext) {
    this.gl = gl;
    this.initGpuResources();
  }

  get isReady(): boolean {
    return (
      !this.contextLost && this.ribbonProg !== null && this.capsuleProg !== null && !this.gl.isContextLost()
    );
  }

  onContextLost(): void {
    this.contextLost = true;
    this.ribbonProg = null;
    this.ribbonVao = null;
    this.ribbonVbo = null;
    this.ribbonVboFloats = 0;
    this.capsuleProg = null;
    this.capsuleVao = null;
    this.capsuleVbo = null;
    this.capsuleVboFloats = 0;
  }

  onContextRestored(): void {
    this.contextLost = false;
    this.initGpuResources();
  }

  private initGpuResources(): void {
    const gl = this.gl;
    if (gl.isContextLost()) return;
    try {
      this.ribbonProg = link(gl, RIBBON_VS, RIBBON_FS);
      this.uRibCanvasSize = gl.getUniformLocation(this.ribbonProg, "u_canvasSize");
      this.uRibCanvasH = gl.getUniformLocation(this.ribbonProg, "u_canvasH");
      this.uRibColor = gl.getUniformLocation(this.ribbonProg, "u_color");

      this.ribbonVao = gl.createVertexArray();
      this.ribbonVbo = gl.createBuffer();
      gl.bindVertexArray(this.ribbonVao);
      gl.bindBuffer(gl.ARRAY_BUFFER, this.ribbonVbo);
      gl.enableVertexAttribArray(0);
      gl.vertexAttribPointer(0, 4, gl.FLOAT, false, 24, 0);
      gl.vertexAttribDivisor(0, 1);
      gl.enableVertexAttribArray(1);
      gl.vertexAttribPointer(1, 2, gl.FLOAT, false, 24, 16);
      gl.vertexAttribDivisor(1, 1);
      gl.bindVertexArray(null);

      this.capsuleProg = link(gl, CAPSULE_VS, CAPSULE_FS);
      this.uCapCanvasSize = gl.getUniformLocation(this.capsuleProg, "u_canvasSize");
      this.uCapHalfWidth = gl.getUniformLocation(this.capsuleProg, "u_halfWidth");
      this.uCapColor = gl.getUniformLocation(this.capsuleProg, "u_color");
      this.uCapDashOn = gl.getUniformLocation(this.capsuleProg, "u_dashOn");
      this.uCapIsRect = gl.getUniformLocation(this.capsuleProg, "u_isRect");

      this.capsuleVao = gl.createVertexArray();
      this.capsuleVbo = gl.createBuffer();
      gl.bindVertexArray(this.capsuleVao);
      gl.bindBuffer(gl.ARRAY_BUFFER, this.capsuleVbo);
      gl.enableVertexAttribArray(0);
      gl.vertexAttribPointer(0, 4, gl.FLOAT, false, 16, 0);
      gl.vertexAttribDivisor(0, 1);
      gl.bindVertexArray(null);
    } catch (err) {
      // Never allow waveform shader init errors to abort SpectrogramRenderer construction;
      // fall back cleanly to Canvas2D WaveformViewLayer.
      console.error("[Tonemap] WebGLWaveformRenderer init failed, falling back to Canvas2D:", err);
      this.destroy();
    }
  }

  private ensureRibbonBuf(floats: number): Float32Array {
    if (this.ribbonBuf.length < floats) {
      this.ribbonBuf = new Float32Array(Math.max(floats, this.ribbonBuf.length * 2, 4096));
    }
    return this.ribbonBuf;
  }

  private ensureSegBuf(floats: number): Float32Array {
    if (this.segBuf.length < floats) {
      this.segBuf = new Float32Array(Math.max(floats, this.segBuf.length * 2, 4096));
    }
    return this.segBuf;
  }

  private ensureDotBuf(floats: number): Float32Array {
    if (this.dotBuf.length < floats) {
      this.dotBuf = new Float32Array(Math.max(floats, this.dotBuf.length * 2, 1024));
    }
    return this.dotBuf;
  }

  private ensureClipBuf(floats: number): Float32Array {
    if (this.clipBuf.length < floats) {
      this.clipBuf = new Float32Array(Math.max(floats, this.clipBuf.length * 2, 1024));
    }
    return this.clipBuf;
  }

  private drawRibbon(
    cw: number,
    ch: number,
    segmentCount: number,
    data: Float32Array,
    color: [number, number, number, number],
  ): void {
    if (segmentCount <= 0) return;
    const gl = this.gl;
    const needed = segmentCount * 6;
    gl.useProgram(this.ribbonProg);
    gl.bindVertexArray(this.ribbonVao);
    gl.bindBuffer(gl.ARRAY_BUFFER, this.ribbonVbo);
    if (needed > this.ribbonVboFloats) {
      const cap = Math.max(needed, this.ribbonVboFloats * 2, 4096);
      gl.bufferData(gl.ARRAY_BUFFER, cap * 4, gl.DYNAMIC_DRAW);
      this.ribbonVboFloats = cap;
    }
    gl.bufferSubData(gl.ARRAY_BUFFER, 0, data.subarray(0, needed));
    gl.uniform2f(this.uRibCanvasSize, cw, ch);
    gl.uniform1f(this.uRibCanvasH, ch);
    gl.uniform4f(this.uRibColor, color[0], color[1], color[2], color[3]);
    gl.drawArraysInstanced(gl.TRIANGLE_STRIP, 0, 4, segmentCount);
    gl.bindVertexArray(null);
  }

  private drawInstancedCapsules(
    cw: number,
    ch: number,
    instanceCount: number,
    data: Float32Array,
    halfWidth: number,
    color: [number, number, number, number],
    dashOn = 0,
    isRect = false,
  ): void {
    if (instanceCount <= 0) return;
    const gl = this.gl;
    const needed = instanceCount * 4;
    gl.useProgram(this.capsuleProg);
    gl.bindVertexArray(this.capsuleVao);
    gl.bindBuffer(gl.ARRAY_BUFFER, this.capsuleVbo);
    if (needed > this.capsuleVboFloats) {
      const cap = Math.max(needed, this.capsuleVboFloats * 2, 4096);
      gl.bufferData(gl.ARRAY_BUFFER, cap * 4, gl.DYNAMIC_DRAW);
      this.capsuleVboFloats = cap;
    }
    gl.bufferSubData(gl.ARRAY_BUFFER, 0, data.subarray(0, needed));
    gl.uniform2f(this.uCapCanvasSize, cw, ch);
    gl.uniform1f(this.uCapHalfWidth, halfWidth);
    gl.uniform4f(this.uCapColor, color[0], color[1], color[2], color[3]);
    gl.uniform1f(this.uCapDashOn, dashOn);
    gl.uniform1i(this.uCapIsRect, isRect ? 1 : 0);
    gl.drawArraysInstanced(gl.TRIANGLE_STRIP, 0, 4, instanceCount);
    gl.bindVertexArray(null);
  }

  render(
    plot: PlotRect,
    dpr: number,
    viewport: Viewport,
    frame: WaveformFrame | null,
    ampMax: number,
    channelMode: ChannelMode,
    isStereoDoc: boolean,
    isFloatPcm: boolean,
    hasDoc: boolean,
    overviewFrame: WaveformFrame | null = null,
    showClipHighlights = true,
  ): void {
    if (!this.isReady) return;
    const gl = this.gl;
    const cw = gl.canvas.width;
    const ch = gl.canvas.height;
    if (cw <= 0 || ch <= 0) return;

    gl.viewport(0, 0, cw, ch);
    gl.disable(gl.SCISSOR_TEST);
    gl.disable(gl.BLEND);
    gl.clearColor(11 / 255, 13 / 255, 18 / 255, 1.0);
    gl.clear(gl.COLOR_BUFFER_BIT);

    const plotPxX = Math.round(plot.x * dpr);
    const plotPxY = Math.round(plot.y * dpr);
    const colsPx = Math.max(1, Math.round((plot.x + plot.w) * dpr) - plotPxX);
    const plotPxH = Math.max(1, Math.round((plot.y + plot.h) * dpr) - plotPxY);
    const plotGlY = Math.max(0, ch - (plotPxY + plotPxH));

    gl.enable(gl.SCISSOR_TEST);
    gl.scissor(plotPxX, plotGlY, colsPx, plotPxH);
    gl.clearColor(7 / 255, 10 / 255, 16 / 255, 1.0);
    gl.clear(gl.COLOR_BUFFER_BIT);

    if (!hasDoc) {
      gl.disable(gl.SCISSOR_TEST);
      return;
    }

    const activeFrame = frame ?? overviewFrame;
    const lanes: 1 | 2 =
      activeFrame?.lanes ??
      (isStereoDoc && (channelMode === "mono_mix" || channelMode === "stereo_pan") ? 2 : 1);
    const laneGap = lanes === 2 ? 8 : 0;
    const laneH = (plot.h - laneGap) / lanes;

    if (lanes === 2) {
      for (let li = 0; li < 2; li++) {
        const lTop = Math.round((plot.y + li * (laneH + laneGap)) * dpr);
        const lBot = Math.round((plot.y + li * (laneH + laneGap) + laneH) * dpr);
        gl.scissor(plotPxX, Math.max(0, ch - lBot), colsPx, Math.max(1, lBot - lTop));
        if (li === 0) {
          gl.clearColor(9.8 / 255, 14.55 / 255, 25.1 / 255, 1.0);
        } else {
          gl.clearColor(8.92 / 255, 13.12 / 255, 22.24 / 255, 1.0);
        }
        gl.clear(gl.COLOR_BUFFER_BIT);
      }
    }

    if (!activeFrame) {
      gl.disable(gl.SCISSOR_TEST);
      return;
    }

    const span = Math.max(1e-9, viewport.tEnd - viewport.tStart);
    const sr = Math.max(1, activeFrame.sampleRate);
    const samplesPerCssPx = (span * sr) / Math.max(1, plot.w);
    const useRawPolyline = frame !== null && frame.mode === "raw" && samplesPerCssPx <= 6.0;

    gl.enable(gl.BLEND);
    gl.blendFunc(gl.SRC_ALPHA, gl.ONE_MINUS_SRC_ALPHA);

    const minPeakH = Math.max(1, 1.2 * dpr);
    const clipW = Math.max(1, Math.round(1.5 * dpr));
    const minClipH = Math.max(2, Math.round(2 * dpr));
    // Keep bucket width >= 1.5 physical px (>= 1.0 CSS px) to eliminate sub-pixel Nyquist
    // picket-fence tooth shimmering during continuous playhead-follow scrolling.
    const minBucketPx = Math.max(1.5, 1.0 * dpr);
    const rmsWeight = Math.min(1, Math.max(0, (samplesPerCssPx - 6) / 26));

    for (let li = 0; li < lanes; li++) {
      const laneTopCss = plot.y + li * (laneH + laneGap);
      const laneTopPx = laneTopCss * dpr;
      const laneHPx = laneH * dpr;
      const scTop = Math.round(laneTopPx);
      const scBot = Math.round(laneTopPx + laneHPx);
      gl.scissor(plotPxX, Math.max(0, ch - scBot), colsPx, Math.max(1, scBot - scTop));

      const palette = lanePaletteFor(lanes, li, channelMode, isStereoDoc);
      const laneBg: [number, number, number] =
        lanes === 2 ? (li === 0 ? [9.8, 14.55, 25.1] : [8.92, 13.12, 22.24]) : [7, 10, 16];

      if (useRawPolyline && frame) {
        this.renderRawLane(
          cw,
          ch,
          plotPxX,
          colsPx,
          laneTopPx,
          laneHPx,
          dpr,
          plot.w,
          viewport,
          frame,
          li,
          ampMax,
          palette.rgb,
          laneBg,
          isFloatPcm,
          showClipHighlights,
        );
      } else {
        const coveredByPrimary =
          frame !== null && frame.startSec <= viewport.tStart + 1e-6 && frame.endSec >= viewport.tEnd - 1e-6;
        const primaryAlpha = 0.9 - 0.46 * rmsWeight;
        const peakColor: [number, number, number, number] = [
          palette.rgb[0] / 255,
          palette.rgb[1] / 255,
          palette.rgb[2] / 255,
          primaryAlpha,
        ];
        const rmsAlpha = (lanes === 2 && li === 1 ? 0.92 : 0.94) * rmsWeight;
        const rmsColor: [number, number, number, number] = [
          palette.rgb[0] / 255,
          palette.rgb[1] / 255,
          palette.rgb[2] / 255,
          rmsAlpha,
        ];

        // If primary frame hasn't caught up to full viewport edges, fill missing wings from overview
        if (!coveredByPrimary && overviewFrame && overviewFrame !== frame) {
          const ovAlpha = Math.max(0.28, primaryAlpha * 0.72);
          const ovColor: [number, number, number, number] = [
            palette.rgb[0] / 255,
            palette.rgb[1] / 255,
            palette.rgb[2] / 255,
            ovAlpha,
          ];
          if (!frame || frame.endSec <= viewport.tStart || frame.startSec >= viewport.tEnd) {
            this.renderEnvelopeLane(
              cw,
              ch,
              overviewFrame,
              li,
              viewport.tStart,
              viewport.tEnd,
              plotPxX,
              colsPx,
              laneTopPx,
              laneHPx,
              ampMax,
              minPeakH,
              clipW,
              minClipH,
              minBucketPx,
              rmsWeight,
              ovColor,
              rmsColor,
              isFloatPcm,
              showClipHighlights,
            );
            continue;
          }
          // Draw overview backdrop across entire lane first, then crisp primary frame over its covered span
          this.renderEnvelopeLane(
            cw,
            ch,
            overviewFrame,
            li,
            viewport.tStart,
            viewport.tEnd,
            plotPxX,
            colsPx,
            laneTopPx,
            laneHPx,
            ampMax,
            minPeakH,
            clipW,
            minClipH,
            minBucketPx,
            rmsWeight,
            ovColor,
            rmsColor,
            isFloatPcm,
            showClipHighlights,
          );
          const covX0 = Math.max(
            plotPxX,
            Math.floor(plotPxX + ((frame.startSec - viewport.tStart) / span) * colsPx),
          );
          const covX1 = Math.min(
            plotPxX + colsPx,
            Math.ceil(plotPxX + ((frame.endSec - viewport.tStart) / span) * colsPx),
          );
          if (covX1 > covX0) {
            gl.scissor(covX0, Math.max(0, ch - scBot), covX1 - covX0, Math.max(1, scBot - scTop));
            gl.clearColor(laneBg[0] / 255, laneBg[1] / 255, laneBg[2] / 255, 1.0);
            gl.clear(gl.COLOR_BUFFER_BIT);
          }
        }

        if (frame) {
          this.renderEnvelopeLane(
            cw,
            ch,
            frame,
            li,
            viewport.tStart,
            viewport.tEnd,
            plotPxX,
            colsPx,
            laneTopPx,
            laneHPx,
            ampMax,
            minPeakH,
            clipW,
            minClipH,
            minBucketPx,
            rmsWeight,
            peakColor,
            rmsColor,
            isFloatPcm,
            showClipHighlights,
          );
        }
      }
    }

    gl.disable(gl.BLEND);
    gl.disable(gl.SCISSOR_TEST);
  }

  private renderEnvelopeLane(
    cw: number,
    ch: number,
    frame: WaveformFrame,
    laneIdx: number,
    tStart: number,
    tEnd: number,
    plotPxX: number,
    colsPx: number,
    laneTopPx: number,
    laneHPx: number,
    ampMax: number,
    minPeakH: number,
    clipW: number,
    minClipH: number,
    minBucketPx: number,
    rmsWeight: number,
    peakColor: [number, number, number, number],
    rmsColor: [number, number, number, number],
    isFloatPcm: boolean,
    showClipHighlights: boolean,
  ): void {
    const { count: n, effBucketPxW } = prepareSlopeCompensatedRibbon(
      this.scratch,
      frame,
      laneIdx,
      tStart,
      tEnd,
      plotPxX,
      colsPx,
      laneTopPx,
      laneHPx,
      ampMax,
      minPeakH,
      minBucketPx,
    );
    if (n < 2) return;

    const { colX, colMn, colMx, colRms, colYTop, colYBot } = this.scratch;
    const laneMidPx = laneTopPx + laneHPx * 0.5;
    const scaleY = (laneHPx * 0.5) / ampMax;
    const segCount = n - 1;

    // Pass 1: Peak analytic instanced-trapezoid ribbon (zero dFdx 2x2 quad flicker)
    const rib = this.ensureRibbonBuf(segCount * 6);
    let o = 0;
    for (let k = 0; k < segCount; k++) {
      rib[o++] = colX[k]!;
      rib[o++] = colYTop[k]!;
      rib[o++] = colYBot[k]!;
      rib[o++] = colX[k + 1]!;
      rib[o++] = colYTop[k + 1]!;
      rib[o++] = colYBot[k + 1]!;
    }
    this.drawRibbon(cw, ch, segCount, rib, peakColor);

    // Pass 2: Smoothly dissolving RMS core strictly clamped inside [mn, mx]
    if (rmsWeight > 0.01) {
      for (let k = 0; k < n; k++) {
        const mn = colMn[k]!;
        const mx = colMx[k]!;
        const r = colRms[k]!;
        const top = mx < r ? mx : r;
        const bot = mn > -r ? mn : -r;
        if (top > bot) {
          colYTop[k] = laneMidPx - top * scaleY;
          colYBot[k] = laneMidPx - bot * scaleY;
        } else {
          const yMid = laneMidPx - 0.5 * (mn + mx) * scaleY;
          colYTop[k] = yMid;
          colYBot[k] = yMid;
        }
      }
      o = 0;
      for (let k = 0; k < segCount; k++) {
        rib[o++] = colX[k]!;
        rib[o++] = colYTop[k]!;
        rib[o++] = colYBot[k]!;
        rib[o++] = colX[k + 1]!;
        rib[o++] = colYTop[k + 1]!;
        rib[o++] = colYBot[k + 1]!;
      }
      this.drawRibbon(cw, ch, segCount, rib, rmsColor);
    }

    // Pass 3: Over-0 dBFS excursions (> +1.0 / < -1.0) & hard clips (>= 0.9999)
    if (!showClipHighlights) return;
    const yPos1 = laneMidPx - scaleY;
    const yNeg1 = laneMidPx + scaleY;
    const clipThresh = isFloatPcm ? 1.0001 : 0.9999;
    const halfBarW = Math.max(clipW, effBucketPxW) * 0.5;
    let clipCount = 0;
    let cBuf = this.ensureClipBuf(256 * 4);
    for (let k = 0; k < n; k++) {
      const mn = colMn[k]!;
      const mx = colMx[k]!;
      if (mx < clipThresh && mn > -clipThresh) continue;
      if ((clipCount + 2) * 4 > cBuf.length) {
        cBuf = this.ensureClipBuf((clipCount + 64) * 8);
      }
      const x = colX[k]!;
      if (mx >= clipThresh) {
        const yTop = laneMidPx - mx * scaleY;
        const h = Math.max(minClipH, yPos1 - yTop);
        const co = clipCount * 4;
        cBuf[co] = x - halfBarW;
        cBuf[co + 1] = yTop;
        cBuf[co + 2] = x + halfBarW;
        cBuf[co + 3] = yTop + h;
        clipCount++;
      }
      if (mn <= -clipThresh) {
        const yBot = laneMidPx - mn * scaleY;
        const h = Math.max(minClipH, yBot - yNeg1);
        const co = clipCount * 4;
        cBuf[co] = x - halfBarW;
        cBuf[co + 1] = yNeg1;
        cBuf[co + 2] = x + halfBarW;
        cBuf[co + 3] = yNeg1 + h;
        clipCount++;
      }
    }
    if (clipCount > 0) {
      const clipColor: [number, number, number, number] = isFloatPcm
        ? [249 / 255, 115 / 255, 22 / 255, 0.96]
        : [239 / 255, 68 / 255, 68 / 255, 0.96];
      this.drawInstancedCapsules(cw, ch, clipCount, cBuf, 0, clipColor, 0, true);
    }
  }

  private renderRawLane(
    cw: number,
    ch: number,
    plotPxX: number,
    colsPx: number,
    laneTopPx: number,
    laneHPx: number,
    dpr: number,
    plotCssW: number,
    viewport: Viewport,
    frame: WaveformFrame,
    laneIdx: number,
    ampMax: number,
    rgb: [number, number, number],
    laneBg: [number, number, number],
    isFloatPcm: boolean,
    showClipHighlights: boolean,
  ): void {
    const samples = frame.samples[laneIdx];
    const count = frame.count;
    if (!samples || count === 0) return;

    const laneMidPx = laneTopPx + laneHPx * 0.5;
    const scaleY = (laneHPx * 0.5) / ampMax;
    const sr = Math.max(1, frame.sampleRate);
    const dtSample = 1.0 / sr;
    const span = Math.max(1e-9, viewport.tEnd - viewport.tStart);
    const invSpanCols = colsPx / span;
    const pxPerSample = plotCssW / Math.max(1e-6, span * sr);

    const firstVis = Math.max(0, Math.floor((viewport.tStart - frame.startSec) * sr) - 2);
    const lastVis = Math.min(count - 1, Math.ceil((viewport.tEnd - frame.startSec) * sr) + 2);
    if (lastVis < firstVis) return;

    const visCount = lastVis - firstVis + 1;

    // 1) Optional 4x Lanczos-3 reconstructed analog curve (<= 600 visible samples)
    if (pxPerSample >= 3.5 && visCount <= 600 && lastVis > firstVis) {
      const subSteps = 4;
      const totalSegs = (lastVis - firstVis) * subSteps;
      const sBuf = this.ensureSegBuf(totalSegs * 4);
      let segIdx = 0;
      let prevX = 0;
      let prevY = 0;
      let hasPrev = false;
      for (let i = firstVis; i <= lastVis; i++) {
        const stepsHere = i < lastVis ? subSteps : 1;
        for (let s = 0; s < stepsHere; s++) {
          const frac = s / subSteps;
          const idxF = i + frac;
          let val = 0;
          if (s === 0) {
            val = samples[i]!;
          } else {
            for (let k = -2; k <= 3; k++) {
              const si = Math.max(0, Math.min(count - 1, i + k));
              val += samples[si]! * lanczos3(frac - k);
            }
          }
          const x = plotPxX + (frame.startSec + idxF * dtSample - viewport.tStart) * invSpanCols;
          const y = laneMidPx - val * scaleY;
          if (hasPrev) {
            const so = segIdx * 4;
            sBuf[so] = prevX;
            sBuf[so + 1] = prevY;
            sBuf[so + 2] = x;
            sBuf[so + 3] = y;
            segIdx++;
          }
          prevX = x;
          prevY = y;
          hasPrev = true;
        }
      }
      const sincTint: [number, number, number] = [
        Math.min(255, rgb[0] + 115),
        Math.min(255, rgb[1] + 70),
        Math.min(255, rgb[2] + 55),
      ];
      this.drawInstancedCapsules(
        cw,
        ch,
        segIdx,
        sBuf,
        0.55 * dpr,
        premixColor(sincTint, 0.65, laneBg),
        2.0 * dpr,
        false,
      );
    }

    // 2) Crisp sample polyline (1 instanced GPU call even for 10,000+ samples!)
    if (lastVis > firstVis) {
      const segCount = lastVis - firstVis;
      const sBuf = this.ensureSegBuf(segCount * 4);
      let prevX = plotPxX + (frame.startSec + firstVis * dtSample - viewport.tStart) * invSpanCols;
      let prevY = laneMidPx - samples[firstVis]! * scaleY;
      for (let i = firstVis + 1, si = 0; i <= lastVis; i++, si++) {
        const x = plotPxX + (frame.startSec + i * dtSample - viewport.tStart) * invSpanCols;
        const y = laneMidPx - samples[i]! * scaleY;
        const so = si * 4;
        sBuf[so] = prevX;
        sBuf[so + 1] = prevY;
        sBuf[so + 2] = x;
        sBuf[so + 3] = y;
        prevX = x;
        prevY = y;
      }
      const halfW = (pxPerSample >= 4 ? 0.75 : 0.625) * dpr;
      this.drawInstancedCapsules(cw, ch, segCount, sBuf, halfW, premixColor(rgb, 0.9, laneBg), 0, false);
    }

    // 3) Sample dots & over-0 dBFS clipped markers (instanced SDF circles)
    const clipThresh = isFloatPcm ? 1.0001 : 0.9999;
    const showDots = pxPerSample >= 5.0;
    const dotR = (pxPerSample >= 14 ? 3.0 : 2.1) * dpr;
    const clipR = Math.max(dotR, 2.8 * dpr);

    let dCount = 0;
    let cCount = 0;
    let dBuf = showDots ? this.ensureDotBuf(visCount * 4) : this.dotBuf;
    let cBuf = this.ensureClipBuf(Math.min(visCount, 256) * 4);

    for (let i = firstVis; i <= lastVis; i++) {
      const v = samples[i]!;
      const isOver = showClipHighlights && Math.abs(v) >= clipThresh;
      if (!showDots && !isOver) continue;
      const x = plotPxX + (frame.startSec + i * dtSample - viewport.tStart) * invSpanCols;
      const y = laneMidPx - v * scaleY;
      if (isOver) {
        if ((cCount + 1) * 4 > cBuf.length) {
          cBuf = this.ensureClipBuf((cCount + 64) * 8);
        }
        const co = cCount * 4;
        cBuf[co] = x;
        cBuf[co + 1] = y;
        cBuf[co + 2] = x;
        cBuf[co + 3] = y;
        cCount++;
      } else {
        const dOff = dCount * 4;
        dBuf[dOff] = x;
        dBuf[dOff + 1] = y;
        dBuf[dOff + 2] = x;
        dBuf[dOff + 3] = y;
        dCount++;
      }
    }

    if (dCount > 0) {
      const dotTint: [number, number, number, number] = [
        Math.min(255, rgb[0] + 65) / 255,
        Math.min(255, rgb[1] + 50) / 255,
        Math.min(255, rgb[2] + 35) / 255,
        1.0,
      ];
      this.drawInstancedCapsules(cw, ch, dCount, dBuf, dotR, dotTint, 0, false);
    }
    if (cCount > 0) {
      const clipColor: [number, number, number, number] = isFloatPcm
        ? [251 / 255, 146 / 255, 60 / 255, 1.0]
        : [239 / 255, 68 / 255, 68 / 255, 1.0];
      this.drawInstancedCapsules(cw, ch, cCount, cBuf, clipR, clipColor, 0, false);
    }
  }

  destroy(): void {
    const gl = this.gl;
    if (this.ribbonVbo) gl.deleteBuffer(this.ribbonVbo);
    if (this.ribbonVao) gl.deleteVertexArray(this.ribbonVao);
    if (this.ribbonProg) gl.deleteProgram(this.ribbonProg);
    if (this.capsuleVbo) gl.deleteBuffer(this.capsuleVbo);
    if (this.capsuleVao) gl.deleteVertexArray(this.capsuleVao);
    if (this.capsuleProg) gl.deleteProgram(this.capsuleProg);
    this.ribbonVbo = null;
    this.ribbonVao = null;
    this.ribbonProg = null;
    this.capsuleVbo = null;
    this.capsuleVao = null;
    this.capsuleProg = null;
  }
}
