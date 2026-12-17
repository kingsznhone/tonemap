/**
 * WebGL2 Tone Mapping Shaders conforming to docs/dsp-and-rendering.md.
 * Uses RG8 little-endian packing + manual bilinear filtering so no
 * non-core texture extensions are required on Win/macOS/Linux WebViews.
 */

export const VERTEX_SHADER_SRC = `#version 300 es
precision highp float;

const vec2 UNIT[4] = vec2[4](
  vec2(0.0, 0.0),
  vec2(1.0, 0.0),
  vec2(0.0, 1.0),
  vec2(1.0, 1.0)
);

// Normalized viewport rectangle for this tile: (x0, y0, x1, y1) in [0, 1] viewport space
uniform vec4 u_tileRect;

out vec2 v_uv;

void main() {
  vec2 uv = UNIT[gl_VertexID];
  v_uv = uv;
  float x = mix(u_tileRect.x, u_tileRect.z, uv.x);
  float y = mix(u_tileRect.y, u_tileRect.w, uv.y);
  gl_Position = vec4(x * 2.0 - 1.0, y * 2.0 - 1.0, 0.0, 1.0);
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
uniform int u_tileAxisMode;      // 0 = linear [0..nyquist], 1 = log [u_tileFMin..u_tileFMax]
uniform float u_tileFMin;        // tile min Hz (for log/wavelet tiles)
uniform float u_tileFMax;        // tile max Hz (for log/wavelet tiles)

float decodeRG8Db(vec2 rg) {
  float norm = (rg.g * 65280.0 + rg.r * 255.0) / 65535.0;
  return -160.0 + norm * 180.0;
}

float sampleDbBilinear(vec2 uv) {
  vec2 clampedUv = clamp(uv, vec2(0.0), vec2(1.0));
  vec2 p = clampedUv * (u_texSize - vec2(1.0));
  vec2 p0 = floor(p);
  vec2 p1 = min(p0 + vec2(1.0), u_texSize - vec2(1.0));
  vec2 f = p - p0;

  vec2 invSize = 1.0 / u_texSize;
  vec2 uv00 = (p0 + vec2(0.5)) * invSize;
  vec2 uv10 = (vec2(p1.x, p0.y) + vec2(0.5)) * invSize;
  vec2 uv01 = (vec2(p0.x, p1.y) + vec2(0.5)) * invSize;
  vec2 uv11 = (p1 + vec2(0.5)) * invSize;

  float d00 = decodeRG8Db(texture(u_tileTex, uv00).rg);
  float d10 = decodeRG8Db(texture(u_tileTex, uv10).rg);
  float d01 = decodeRG8Db(texture(u_tileTex, uv01).rg);
  float d11 = decodeRG8Db(texture(u_tileTex, uv11).rg);

  return mix(mix(d00, d10, f.x), mix(d01, d11, f.x), f.y);
}

float hzToMel(float hz) {
  return 2595.0 * log(1.0 + hz / 700.0) / log(10.0);
}

float melToHz(float mel) {
  return 700.0 * (pow(10.0, mel / 2595.0) - 1.0);
}

float mapScreenYToHz(float y) {
  if (u_freqScale == 1) {
    float lo = max(u_fMin, 20.0);
    return lo * pow(max(u_fMax, lo + 1.0) / lo, y);
  } else if (u_freqScale == 2) {
    float m0 = hzToMel(u_fMin);
    float m1 = hzToMel(u_fMax);
    return melToHz(mix(m0, m1, y));
  } else {
    return mix(u_fMin, u_fMax, y);
  }
}

void main() {
  float hz = mapScreenYToHz(v_uv.y);
  float db = -160.0;

  if (u_tileAxisMode == 1) {
    float tLo = max(u_tileFMin, 1.0);
    float tHi = max(u_tileFMax, tLo + 1.0);
    if (hz >= tLo * 0.98 && hz <= tHi * 1.02) {
      float normV = clamp(log(max(hz, tLo) / tLo) / log(tHi / tLo), 0.0, 1.0);
      db = sampleDbBilinear(vec2(v_uv.x, normV));
    }
  } else {
    float normFreq = clamp(hz / max(u_nyquist, 1.0), 0.0, 1.0);
    db = sampleDbBilinear(vec2(v_uv.x, normFreq));
  }

  float t = clamp((db - u_floorDb) / max(u_ceilingDb - u_floorDb, 1.0), 0.0, 1.0);
  t = pow(t, u_gamma);

  fragColor = texture(u_colormapLut, vec2(t, 0.5));
}
`;
