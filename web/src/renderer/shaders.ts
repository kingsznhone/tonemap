/**
 * WebGL2 Tone Mapping Shaders conforming to docs/dsp-and-rendering.md.
 * Uses RG8 little-endian packing + manual bilinear filtering so no
 * non-core texture extensions are required on Win/macOS/Linux WebViews.
 */

export const VERTEX_SHADER_SRC = `#version 300 es
precision highp float;

const vec2 POS[4] = vec2[4](
  vec2(-1.0, -1.0),
  vec2( 1.0, -1.0),
  vec2(-1.0,  1.0),
  vec2( 1.0,  1.0)
);

out vec2 v_uv;

void main() {
  vec2 p = POS[gl_VertexID];
  v_uv = p * 0.5 + 0.5;
  gl_Position = vec4(p, 0.0, 1.0);
}
`;

export const FRAGMENT_SHADER_SRC = `#version 300 es
precision highp float;

in vec2 v_uv;
out vec4 fragColor;

uniform sampler2D u_tileTex;     // RG8, GL_NEAREST
uniform sampler2D u_colormapLut; // 256x1 RGBA8, GL_LINEAR
uniform vec2 u_texSize;          // (width, height)

uniform float u_floorDb;         // e.g. -120.0
uniform float u_ceilingDb;       // e.g. 0.0
uniform float u_gamma;           // e.g. 1.0

uniform int u_freqScale;         // 0 = linear, 1 = log, 2 = mel
uniform float u_fMin;            // visible min Hz
uniform float u_fMax;            // visible max Hz
uniform float u_nyquist;         // sampleRate / 2

float decodeRG8Db(vec2 rg) {
  float norm = (rg.g * 65280.0 + rg.r * 255.0) / 65535.0;
  return -160.0 + norm * 180.0;
}

float sampleDbBilinear(vec2 uv) {
  vec2 p = uv * u_texSize - 0.5;
  vec2 f = fract(p);
  vec2 base = (floor(p) + 0.5) / u_texSize;
  vec2 step = 1.0 / u_texSize;

  float d00 = decodeRG8Db(texture(u_tileTex, base).rg);
  float d10 = decodeRG8Db(texture(u_tileTex, base + vec2(step.x, 0.0)).rg);
  float d01 = decodeRG8Db(texture(u_tileTex, base + vec2(0.0, step.y)).rg);
  float d11 = decodeRG8Db(texture(u_tileTex, base + step).rg);

  return mix(mix(d00, d10, f.x), mix(d01, d11, f.x), f.y);
}

float hzToMel(float hz) {
  return 2595.0 * log(1.0 + hz / 700.0) / log(10.0);
}

float melToHz(float mel) {
  return 700.0 * (pow(10.0, mel / 2595.0) - 1.0);
}

float mapScreenYToNormFreq(float y) {
  float hz;
  if (u_freqScale == 1) {
    float lo = max(u_fMin, 20.0);
    hz = lo * pow(max(u_fMax, lo + 1.0) / lo, y);
  } else if (u_freqScale == 2) {
    float m0 = hzToMel(u_fMin);
    float m1 = hzToMel(u_fMax);
    hz = melToHz(mix(m0, m1, y));
  } else {
    hz = mix(u_fMin, u_fMax, y);
  }
  return clamp(hz / max(u_nyquist, 1.0), 0.0, 1.0);
}

void main() {
  float normFreq = mapScreenYToNormFreq(v_uv.y);
  float db = sampleDbBilinear(vec2(v_uv.x, normFreq));

  float t = clamp((db - u_floorDb) / max(u_ceilingDb - u_floorDb, 1.0), 0.0, 1.0);
  t = pow(t, u_gamma);

  fragColor = texture(u_colormapLut, vec2(t, 0.5));
}
`;
