import { VERTEX_SHADER_SRC, FRAGMENT_SHADER_SRC } from "./renderer/shaders";

function boot(): void {
  const canvas = document.getElementById("spectrogram-canvas") as HTMLCanvasElement | null;
  if (!canvas) return;

  const gl = canvas.getContext("webgl2", { antialias: false, alpha: false });
  if (!gl) {
    console.error("WebGL2 is unavailable in this WebView context.");
    return;
  }

  gl.clearColor(0.043, 0.051, 0.071, 1.0);
  gl.clear(gl.COLOR_BUFFER_BIT);
  console.info("Tonemap WebGL2 prototype ready.", {
    vertexShaderLines: VERTEX_SHADER_SRC.split("\n").length,
    fragmentShaderLines: FRAGMENT_SHADER_SRC.split("\n").length,
  });
}

boot();
