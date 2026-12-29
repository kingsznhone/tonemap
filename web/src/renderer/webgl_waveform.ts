import type { ChannelMode, WaveformFrame } from "../bridge/protocol";
import type { PlotRect } from "./axis_drawing";
import type { Viewport } from "./viewport";
import { WaveBucketScratch, lanczos3, prepareSlopeCompensatedRibbon } from "./waveform_buckets";
import { lanePaletteFor } from "./waveform_chrome";

const BUCKET_TEX_W = 2048;

const RIBBON_VS = `#version 300 es
precision highp float;
precision highp int;
uniform vec2 u_canvasSize;
uniform vec4 u_laneRect;
void main() {
  float isRight = float(gl_VertexID & 1);
  float isBot = float((gl_VertexID >> 1) & 1);
  float px = mix(u_laneRect.x, u_laneRect.z, isRight);
  float py = mix(u_laneRect.y, u_laneRect.w, isBot);
  float ndcX = (px / u_canvasSize.x) * 2.0 - 1.0;
  float ndcY = 1.0 - (py / u_canvasSize.y) * 2.0;
  gl_Position = vec4(ndcX, ndcY, 0.0, 1.0);
}
`;

/**
 * Single-pass 1D-texture analytic waveform envelope shader:
 * - Zero dFdx/dFdy (eliminates 2x2 quad parity strobing on sharp spikes)
 * - 8x stratified horizontal subpixel supersampling x exact analytic vertical box integration
 *   over [px-0.5, px+0.5] x [py-0.5, py+0.5], making sub-pixel scrolling luminance & spike height
 *   invariant even at full 0.75 px razor-sharp bucket resolution
 * - Draws Peak + RMS core together in 1 quad draw call with instant early-out for ~90% of pixels
 */
const RIBBON_FS = `#version 300 es
precision highp float;
precision highp int;
precision highp sampler2D;
uniform sampler2D u_buckets;
uniform float u_canvasH;
uniform float u_xStart;
uniform float u_invStepX;
uniform int u_maxBucketIdx;
uniform vec4 u_peakColor;
uniform vec4 u_rmsColor;
out vec4 fragColor;

vec4 fetchBucket(int idx) {
  int c = clamp(idx, 0, u_maxBucketIdx);
  return texelFetch(u_buckets, ivec2(c & 2047, c >> 11), 0);
}

void main() {
  float px = gl_FragCoord.x;
  float py = u_canvasH - gl_FragCoord.y;
  float pyLo = py - 0.5;
  float pyHi = py + 0.5;

  float maxF = float(u_maxBucketIdx);
  float fL = (px - 0.5 - u_xStart) * u_invStepX;
  float fR = (px + 0.5 - u_xStart) * u_invStepX;
  if (fR < 0.0 || fL > maxF) discard;

  int k0 = int(floor(max(0.0, fL)));
  vec4 v0 = fetchBucket(k0);
  vec4 v1 = fetchBucket(k0 + 1);
  vec4 v2 = fetchBucket(k0 + 2);
  vec4 v3 = fetchBucket(k0 + 3);

  float minPeakT = min(min(v0.x, v1.x), min(v2.x, v3.x));
  float maxPeakB = max(max(v0.y, v1.y), max(v2.y, v3.y));
  if (pyHi <= minPeakT || pyLo >= maxPeakB) discard;

  bool hasRms = u_rmsColor.a > 0.001;
  float maxPeakT = max(max(v0.x, v1.x), max(v2.x, v3.x));
  float minPeakB = min(min(v0.y, v1.y), min(v2.y, v3.y));

  float covPeak = 0.0;
  float covRms = 0.0;

  if (fL >= 0.0 && fR <= maxF && pyLo >= maxPeakT && pyHi <= minPeakB) {
    covPeak = 1.0;
    if (hasRms) {
      float minRmsT = min(min(v0.z, v1.z), min(v2.z, v3.z));
      float maxRmsB = max(max(v0.w, v1.w), max(v2.w, v3.w));
      if (pyHi <= minRmsT || pyLo >= maxRmsB) {
        covRms = 0.0;
      } else {
        float maxRmsT = max(max(v0.z, v1.z), max(v2.z, v3.z));
        float minRmsB = min(min(v0.w, v1.w), min(v2.w, v3.w));
        if (pyLo >= maxRmsT && pyHi <= minRmsB) {
          covRms = 1.0;
        } else {
          float fBase = fL + 0.0625 * u_invStepX;
          float fStep = 0.125 * u_invStepX;
          float fk0 = float(k0);
          for (int s = 0; s < 8; s++) {
            float u = (fBase + float(s) * fStep) - fk0;
            vec2 rms = (u < 1.0) ? mix(v0.zw, v1.zw, u)
                     : (u < 2.0) ? mix(v1.zw, v2.zw, u - 1.0)
                                 : mix(v2.zw, v3.zw, min(1.0, u - 2.0));
            covRms += clamp(min(pyHi, rms.y) - max(pyLo, rms.x), 0.0, 1.0);
          }
          covRms *= 0.125;
        }
      }
    }
  } else {
    float fBase = fL + 0.0625 * u_invStepX;
    float fStep = 0.125 * u_invStepX;
    float fk0 = float(k0);
    for (int s = 0; s < 8; s++) {
      float fs = fBase + float(s) * fStep;
      if (fs < 0.0 || fs > maxF) continue;
      float u = fs - fk0;
      vec4 b = (u < 1.0) ? mix(v0, v1, u)
             : (u < 2.0) ? mix(v1, v2, u - 1.0)
                         : mix(v2, v3, min(1.0, u - 2.0));
      covPeak += clamp(min(pyHi, b.y) - max(pyLo, b.x), 0.0, 1.0);
      if (hasRms) {
        covRms += clamp(min(pyHi, b.w) - max(pyLo, b.z), 0.0, 1.0);
      }
    }
    covPeak *= 0.125;
    covRms *= 0.125;
  }

  float a1 = u_peakColor.a * covPeak;
  float a2 = u_rmsColor.a * covRms;
  float aOut = a1 + a2 * (1.0 - a1);
  if (aOut <= 0.001) discard;
  vec3 rgbOut = (u_peakColor.rgb * a1 * (1.0 - a2) + u_rmsColor.rgb * a2) / aOut;
  fragColor = vec4(rgbOut, aOut);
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
 * - Envelope ribbons: single-pass 1D-texture 8x horizontal x analytic vertical supersampled quad (Peak + RMS)
 * - Deep-zoom raw PCM / 4x Lanczos / sample dots / clip bars: single `drawArraysInstanced` SDF pass
 */
export class WebGLWaveformRenderer {
  private readonly gl: WebGL2RenderingContext;
  private readonly scratch = new WaveBucketScratch();

  private ribbonProg: WebGLProgram | null = null;
  private ribbonVao: WebGLVertexArrayObject | null = null;
  private bucketTex: WebGLTexture | null = null;
  private bucketTexH = 0;
  private uRibCanvasSize: WebGLUniformLocation | null = null;
  private uRibLaneRect: WebGLUniformLocation | null = null;
  private uRibBuckets: WebGLUniformLocation | null = null;
  private uRibCanvasH: WebGLUniformLocation | null = null;
  private uRibXStart: WebGLUniformLocation | null = null;
  private uRibInvStepX: WebGLUniformLocation | null = null;
  private uRibMaxBucketIdx: WebGLUniformLocation | null = null;
  private uRibPeakColor: WebGLUniformLocation | null = null;
  private uRibRmsColor: WebGLUniformLocation | null = null;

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
      !this.contextLost &&
      this.ribbonProg !== null &&
      this.bucketTex !== null &&
      this.capsuleProg !== null &&
      !this.gl.isContextLost()
    );
  }

  onContextLost(): void {
    this.contextLost = true;
    this.ribbonProg = null;
    this.ribbonVao = null;
    this.bucketTex = null;
    this.bucketTexH = 0;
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
      this.uRibLaneRect = gl.getUniformLocation(this.ribbonProg, "u_laneRect");
      this.uRibBuckets = gl.getUniformLocation(this.ribbonProg, "u_buckets");
      this.uRibCanvasH = gl.getUniformLocation(this.ribbonProg, "u_canvasH");
      this.uRibXStart = gl.getUniformLocation(this.ribbonProg, "u_xStart");
      this.uRibInvStepX = gl.getUniformLocation(this.ribbonProg, "u_invStepX");
      this.uRibMaxBucketIdx = gl.getUniformLocation(this.ribbonProg, "u_maxBucketIdx");
      this.uRibPeakColor = gl.getUniformLocation(this.ribbonProg, "u_peakColor");
      this.uRibRmsColor = gl.getUniformLocation(this.ribbonProg, "u_rmsColor");

      this.ribbonVao = gl.createVertexArray();
      this.bucketTex = gl.createTexture();
      this.bucketTexH = 0;
      if (this.bucketTex) {
        gl.activeTexture(gl.TEXTURE0);
        gl.bindTexture(gl.TEXTURE_2D, this.bucketTex);
        gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.NEAREST);
        gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.NEAREST);
        gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
        gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
        gl.bindTexture(gl.TEXTURE_2D, null);
      }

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
    plotPxX: number,
    colsPx: number,
    laneTopPx: number,
    laneHPx: number,
    bucketCount: number,
    data: Float32Array,
    xStart: number,
    stepX: number,
    peakColor: [number, number, number, number],
    rmsColor: [number, number, number, number],
  ): void {
    if (bucketCount < 2 || !this.bucketTex) return;
    const gl = this.gl;
    const rows = Math.ceil(bucketCount / BUCKET_TEX_W);

    gl.activeTexture(gl.TEXTURE0);
    gl.bindTexture(gl.TEXTURE_2D, this.bucketTex);
    if (rows > this.bucketTexH) {
      const allocH = Math.max(rows, this.bucketTexH * 2, 2);
      gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA32F, BUCKET_TEX_W, allocH, 0, gl.RGBA, gl.FLOAT, null);
      this.bucketTexH = allocH;
    }
    if (rows === 1) {
      gl.texSubImage2D(
        gl.TEXTURE_2D,
        0,
        0,
        0,
        bucketCount,
        1,
        gl.RGBA,
        gl.FLOAT,
        data.subarray(0, bucketCount * 4),
      );
    } else {
      gl.texSubImage2D(
        gl.TEXTURE_2D,
        0,
        0,
        0,
        BUCKET_TEX_W,
        rows,
        gl.RGBA,
        gl.FLOAT,
        data.subarray(0, BUCKET_TEX_W * rows * 4),
      );
    }

    gl.useProgram(this.ribbonProg);
    gl.bindVertexArray(this.ribbonVao);
    gl.uniform2f(this.uRibCanvasSize, cw, ch);
    gl.uniform4f(this.uRibLaneRect, plotPxX, laneTopPx, plotPxX + colsPx, laneTopPx + laneHPx);
    gl.uniform1i(this.uRibBuckets, 0);
    gl.uniform1f(this.uRibCanvasH, ch);
    gl.uniform1f(this.uRibXStart, xStart);
    gl.uniform1f(this.uRibInvStepX, 1.0 / Math.max(1e-4, stepX));
    gl.uniform1i(this.uRibMaxBucketIdx, bucketCount - 1);
    gl.uniform4f(this.uRibPeakColor, peakColor[0], peakColor[1], peakColor[2], peakColor[3]);
    gl.uniform4f(this.uRibRmsColor, rmsColor[0], rmsColor[1], rmsColor[2], rmsColor[3]);
    gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4);
    gl.bindVertexArray(null);
    gl.bindTexture(gl.TEXTURE_2D, null);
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
    // Full razor-sharp 0.75..1.0 physical-px bucket density; 8x horizontal supersampling in
    // RIBBON_FS eliminates sub-pixel scrolling shimmer without coarsening horizontal peaks.
    const minBucketPx = Math.max(0.75, 0.5 * dpr);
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

    // Pack Peak (r,g) + RMS (b,a) into one RGBA32F 1D bucket texture and render in 1 quad pass
    const rows = Math.ceil(n / BUCKET_TEX_W);
    const packFloats = (rows === 1 ? n : rows * BUCKET_TEX_W) * 4;
    const rib = this.ensureRibbonBuf(packFloats);
    const hasRms = rmsWeight > 0.01;
    let o = 0;
    for (let k = 0; k < n; k++) {
      rib[o++] = colYTop[k]!;
      rib[o++] = colYBot[k]!;
      if (hasRms) {
        const mn = colMn[k]!;
        const mx = colMx[k]!;
        const r = colRms[k]!;
        const top = mx < r ? mx : r;
        const bot = mn > -r ? mn : -r;
        if (top > bot) {
          rib[o++] = laneMidPx - top * scaleY;
          rib[o++] = laneMidPx - bot * scaleY;
        } else {
          const yMid = laneMidPx - 0.5 * (mn + mx) * scaleY;
          rib[o++] = yMid;
          rib[o++] = yMid;
        }
      } else {
        rib[o++] = laneMidPx;
        rib[o++] = laneMidPx;
      }
    }
    const xStart = colX[0]!;
    const stepX = n >= 2 ? (colX[n - 1]! - xStart) / (n - 1) : effBucketPxW;
    const activeRmsColor: [number, number, number, number] = hasRms ? rmsColor : [0, 0, 0, 0];
    this.drawRibbon(
      cw,
      ch,
      plotPxX,
      colsPx,
      laneTopPx,
      laneHPx,
      n,
      rib,
      xStart,
      stepX,
      peakColor,
      activeRmsColor,
    );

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
    if (this.bucketTex) gl.deleteTexture(this.bucketTex);
    if (this.ribbonVao) gl.deleteVertexArray(this.ribbonVao);
    if (this.ribbonProg) gl.deleteProgram(this.ribbonProg);
    if (this.capsuleVbo) gl.deleteBuffer(this.capsuleVbo);
    if (this.capsuleVao) gl.deleteVertexArray(this.capsuleVao);
    if (this.capsuleProg) gl.deleteProgram(this.capsuleProg);
    this.bucketTex = null;
    this.bucketTexH = 0;
    this.ribbonVao = null;
    this.ribbonProg = null;
    this.capsuleVbo = null;
    this.capsuleVao = null;
    this.capsuleProg = null;
  }
}
