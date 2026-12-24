import type { ColormapId } from "../bridge/protocol";
import type { PlotRect } from "./axis_drawing";
import { COLORMAPS } from "./colormaps";
import { FRAGMENT_SHADER_SRC, VERTEX_SHADER_SRC } from "./shaders";
import type { GpuTile } from "./tile_manager";
import type { Viewport } from "./viewport";

function compileShader(gl: WebGL2RenderingContext, type: number, src: string): WebGLShader {
  const shader = gl.createShader(type);
  if (!shader) throw new Error("Failed to create WebGL shader");
  gl.shaderSource(shader, src);
  gl.compileShader(shader);
  if (!gl.getShaderParameter(shader, gl.COMPILE_STATUS)) {
    const log = gl.getShaderInfoLog(shader) ?? "Unknown shader compile error";
    gl.deleteShader(shader);
    throw new Error(log);
  }
  return shader;
}

function createProgram(gl: WebGL2RenderingContext): WebGLProgram {
  const vs = compileShader(gl, gl.VERTEX_SHADER, VERTEX_SHADER_SRC);
  const fs = compileShader(gl, gl.FRAGMENT_SHADER, FRAGMENT_SHADER_SRC);
  const prog = gl.createProgram();
  if (!prog) throw new Error("Failed to create WebGL program");
  gl.attachShader(prog, vs);
  gl.attachShader(prog, fs);
  gl.linkProgram(prog);
  gl.deleteShader(vs);
  gl.deleteShader(fs);
  if (!gl.getProgramParameter(prog, gl.LINK_STATUS)) {
    const log = gl.getProgramInfoLog(prog) ?? "Unknown link error";
    gl.deleteProgram(prog);
    throw new Error(log);
  }
  return prog;
}

/**
 * Pure WebGL2 spectrogram renderer (RG8 manual bilinear decoding + 1D LUT tone mapping).
 */
export class WebGLLayer {
  readonly gl: WebGL2RenderingContext;
  private readonly canvas: HTMLCanvasElement;
  private readonly listenerAbort = new AbortController();
  private currentColormap: ColormapId;
  private contextLost = false;
  private program: WebGLProgram | null = null;
  private vao: WebGLVertexArrayObject | null = null;
  private lutTex: WebGLTexture | null = null;

  private uTileRect: WebGLUniformLocation | null = null;
  private uTileTex: WebGLUniformLocation | null = null;
  private uNextTileTex: WebGLUniformLocation | null = null;
  private uHasNextTile: WebGLUniformLocation | null = null;
  private uColormapLut: WebGLUniformLocation | null = null;
  private uTexSize: WebGLUniformLocation | null = null;
  private uFloorDb: WebGLUniformLocation | null = null;
  private uCeilingDb: WebGLUniformLocation | null = null;
  private uGamma: WebGLUniformLocation | null = null;
  private uFreqScale: WebGLUniformLocation | null = null;
  private uFMin: WebGLUniformLocation | null = null;
  private uFMax: WebGLUniformLocation | null = null;
  private uNyquist: WebGLUniformLocation | null = null;
  private uTileAxisMode: WebGLUniformLocation | null = null;
  private uTileFMin: WebGLUniformLocation | null = null;
  private uTileFMax: WebGLUniformLocation | null = null;
  private uIsStereoTile: WebGLUniformLocation | null = null;

  constructor(
    canvas: HTMLCanvasElement,
    initialColormap: ColormapId,
    onContextLost?: () => void,
    onContextRestored?: () => void,
  ) {
    this.canvas = canvas;
    this.currentColormap = initialColormap;
    const gl = canvas.getContext("webgl2", {
      antialias: false,
      alpha: false,
      preserveDrawingBuffer: true,
      powerPreference: "high-performance",
    });
    if (!gl) throw new Error("WebGL2 is not available in this WebView.");
    this.gl = gl;

    this.initGpuResources();

    const { signal } = this.listenerAbort;
    canvas.addEventListener(
      "webglcontextlost",
      (ev) => {
        ev.preventDefault();
        this.contextLost = true;
        this.program = null;
        this.vao = null;
        this.lutTex = null;
        onContextLost?.();
      },
      { signal },
    );
    canvas.addEventListener(
      "webglcontextrestored",
      () => {
        this.contextLost = false;
        this.initGpuResources();
        onContextRestored?.();
      },
      { signal },
    );
  }

  private initGpuResources(): void {
    const gl = this.gl;
    if (gl.isContextLost()) return;

    const program = createProgram(gl);
    const vao = gl.createVertexArray();
    if (!vao) throw new Error("Failed to create VAO");
    const lutTex = gl.createTexture();
    if (!lutTex) throw new Error("Failed to create LUT texture");

    this.program = program;
    this.vao = vao;
    this.lutTex = lutTex;

    this.uTileRect = gl.getUniformLocation(program, "u_tileRect");
    this.uTileTex = gl.getUniformLocation(program, "u_tileTex");
    this.uNextTileTex = gl.getUniformLocation(program, "u_nextTileTex");
    this.uHasNextTile = gl.getUniformLocation(program, "u_hasNextTile");
    this.uColormapLut = gl.getUniformLocation(program, "u_colormapLut");
    this.uTexSize = gl.getUniformLocation(program, "u_texSize");
    this.uFloorDb = gl.getUniformLocation(program, "u_floorDb");
    this.uCeilingDb = gl.getUniformLocation(program, "u_ceilingDb");
    this.uGamma = gl.getUniformLocation(program, "u_gamma");
    this.uFreqScale = gl.getUniformLocation(program, "u_freqScale");
    this.uFMin = gl.getUniformLocation(program, "u_fMin");
    this.uFMax = gl.getUniformLocation(program, "u_fMax");
    this.uNyquist = gl.getUniformLocation(program, "u_nyquist");
    this.uTileAxisMode = gl.getUniformLocation(program, "u_tileAxisMode");
    this.uTileFMin = gl.getUniformLocation(program, "u_tileFMin");
    this.uTileFMax = gl.getUniformLocation(program, "u_tileFMax");
    this.uIsStereoTile = gl.getUniformLocation(program, "u_isStereoTile");

    this.uploadColormapLut(this.currentColormap);
  }

  uploadColormapLut(id: ColormapId): void {
    this.currentColormap = id;
    const gl = this.gl;
    if (this.contextLost || !this.lutTex || gl.isContextLost()) return;
    gl.bindTexture(gl.TEXTURE_2D, this.lutTex);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA8, 256, 1, 0, gl.RGBA, gl.UNSIGNED_BYTE, COLORMAPS[id].lut);
    gl.bindTexture(gl.TEXTURE_2D, null);
  }

  render(
    plot: PlotRect,
    dpr: number,
    viewport: Viewport,
    tiles: readonly GpuTile[],
    floorDb: number,
    ceilingDb: number,
    gamma: number,
    hasDoc: boolean,
    getNextTile?: (tile: GpuTile) => GpuTile | null,
  ): void {
    const gl = this.gl;
    if (this.contextLost || !this.program || !this.vao || !this.lutTex || gl.isContextLost()) {
      return;
    }
    gl.viewport(0, 0, this.canvas.width, this.canvas.height);
    gl.disable(gl.SCISSOR_TEST);
    gl.clearColor(0.043, 0.051, 0.071, 1.0);
    gl.clear(gl.COLOR_BUFFER_BIT);

    if (!hasDoc) return;

    const plotPxX = Math.round(plot.x * dpr);
    const plotPxRight = Math.round((plot.x + plot.w) * dpr);
    const plotPxTop = Math.round(plot.y * dpr);
    const plotPxBottom = Math.round((plot.y + plot.h) * dpr);
    const plotPxW = Math.max(1, plotPxRight - plotPxX);
    const plotPxH = Math.max(1, plotPxBottom - plotPxTop);
    const plotPxY = Math.max(0, this.canvas.height - plotPxBottom);

    gl.viewport(plotPxX, plotPxY, plotPxW, plotPxH);
    gl.enable(gl.SCISSOR_TEST);
    gl.scissor(plotPxX, plotPxY, plotPxW, plotPxH);
    gl.clearColor(0.02, 0.024, 0.036, 1.0);
    gl.clear(gl.COLOR_BUFFER_BIT);

    if (tiles.length > 0) {
      const tSpan = Math.max(1e-9, viewport.tEnd - viewport.tStart);
      const scaleInt = viewport.freqScale === "log" ? 1 : viewport.freqScale === "mel" ? 2 : 0;

      gl.useProgram(this.program);
      gl.bindVertexArray(this.vao);

      gl.activeTexture(gl.TEXTURE1);
      gl.bindTexture(gl.TEXTURE_2D, this.lutTex);
      gl.uniform1i(this.uColormapLut, 1);

      gl.uniform1i(this.uTileTex, 0);
      gl.uniform1i(this.uNextTileTex, 2);
      gl.uniform1f(this.uFloorDb, floorDb);
      gl.uniform1f(this.uCeilingDb, ceilingDb);
      gl.uniform1f(this.uGamma, gamma);
      gl.uniform1i(this.uFreqScale, scaleInt);
      gl.uniform1f(this.uFMin, viewport.fMin);
      gl.uniform1f(this.uFMax, viewport.fMax);
      gl.uniform1f(this.uNyquist, viewport.nyquistHz);

      for (let i = 0; i < tiles.length; i++) {
        const tile = tiles[i]!;
        const x0 = (tile.startSec - viewport.tStart) / tSpan;
        const x1 = (tile.endSec - viewport.tStart) / tSpan;
        if (x1 <= 0 || x0 >= 1) continue;

        const nextCand = getNextTile ? getNextTile(tile) : null;
        const hasNext =
          nextCand !== null &&
          nextCand.generationId === tile.generationId &&
          nextCand.lod === tile.lod &&
          nextCand.texHeight === tile.texHeight &&
          nextCand.isStereo === tile.isStereo &&
          nextCand.width > 0;

        gl.activeTexture(gl.TEXTURE0);
        gl.bindTexture(gl.TEXTURE_2D, tile.texture);
        gl.activeTexture(gl.TEXTURE2);
        gl.bindTexture(gl.TEXTURE_2D, hasNext ? nextCand.texture : tile.texture);
        gl.uniform1i(this.uHasNextTile, hasNext ? 1 : 0);
        gl.uniform4f(this.uTileRect, x0, 0.0, x1, 1.0);
        gl.uniform2f(this.uTexSize, tile.width, tile.texHeight);
        gl.uniform1i(this.uTileAxisMode, tile.freqAxis === "log" ? 1 : tile.freqAxis === "mel" ? 2 : 0);
        gl.uniform1f(this.uTileFMin, tile.freqMinHz);
        gl.uniform1f(this.uTileFMax, tile.freqMaxHz);
        gl.uniform1i(this.uIsStereoTile, tile.isStereo ? 1 : 0);
        gl.drawArrays(gl.TRIANGLE_STRIP, 0, 4);
      }
      gl.bindVertexArray(null);
    }

    gl.disable(gl.SCISSOR_TEST);
  }

  flush(): void {
    if (this.contextLost || this.gl.isContextLost()) return;
    this.gl.flush();
  }

  destroy(): void {
    this.listenerAbort.abort();
    if (!this.contextLost && !this.gl.isContextLost()) {
      if (this.lutTex) this.gl.deleteTexture(this.lutTex);
      if (this.vao) this.gl.deleteVertexArray(this.vao);
      if (this.program) this.gl.deleteProgram(this.program);
    }
    this.lutTex = null;
    this.vao = null;
    this.program = null;
  }
}
