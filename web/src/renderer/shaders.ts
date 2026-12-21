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

uniform sampler2D u_tileTex;     // RG8 or RGBA8, GL_NEAREST
uniform sampler2D u_nextTileTex; // Adjacent tile (tileX + 1) at same LOD for seamless right-edge stitch
uniform int u_hasNextTile;       // 1 if u_nextTileTex is a valid adjacent tile, else 0
uniform sampler2D u_colormapLut; // 256x1 RGBA8, GL_LINEAR
uniform vec2 u_texSize;          // (width, height)

uniform float u_floorDb;         // e.g. -120.0
uniform float u_ceilingDb;       // e.g. 0.0
uniform float u_gamma;           // e.g. 1.0

uniform int u_freqScale;         // 0 = linear, 1 = log, 2 = mel
uniform float u_fMin;            // visible min Hz
uniform float u_fMax;            // visible max Hz
uniform float u_nyquist;         // sampleRate / 2
uniform int u_tileAxisMode;      // 0 = linear [0..nyquist], 1 = log [u_tileFMin..u_tileFMax], 2 = mel [0..u_tileFMax]
uniform float u_tileFMin;        // tile min Hz (for log/wavelet tiles)
uniform float u_tileFMax;        // tile max Hz (for log/wavelet tiles)
uniform int u_isStereoTile;      // 0 = RG8 mono, 1 = RGBA8 stereo pan (B = L/R pan)

float decodeRG8Db(vec2 rg) {
  float norm = (rg.g * 65280.0 + rg.r * 255.0) / 65535.0;
  return -160.0 + norm * 180.0;
}

vec4 fetchTileTexel(int x, int y, bool fromNext) {
  return fromNext
    ? texelFetch(u_nextTileTex, ivec2(0, y), 0)
    : texelFetch(u_tileTex, ivec2(x, y), 0);
}

vec2 sampleDbPanBilinear(vec2 uv) {
  vec2 clampedUv = clamp(uv, vec2(0.0), vec2(1.0));
  int maxX = max(0, int(u_texSize.x) - 1);
  int maxY = max(0, int(u_texSize.y) - 1);

  // Column k sits at exact timestamp startSec + k * stepSec; tile quad spans [0, width * stepSec].
  // The final interval [width - 1, width] interpolates seamlessly into col 0 of u_nextTileTex.
  float px = clampedUv.x * u_texSize.x;
  int x0 = min(int(floor(px)), maxX);
  float fx = clamp(px - float(x0), 0.0, 1.0);
  bool x1FromNext = (x0 >= maxX) && (u_hasNextTile == 1);
  int x1 = x1FromNext ? 0 : min(x0 + 1, maxX);

  float py = clampedUv.y * float(maxY);
  int y0 = min(int(floor(py)), maxY);
  int y1 = min(y0 + 1, maxY);
  float fy = clamp(py - float(y0), 0.0, 1.0);

  vec4 t00 = fetchTileTexel(x0, y0, false);
  vec4 t10 = fetchTileTexel(x1, y0, x1FromNext);
  vec4 t01 = fetchTileTexel(x0, y1, false);
  vec4 t11 = fetchTileTexel(x1, y1, x1FromNext);

  float d00 = decodeRG8Db(t00.rg);
  float d10 = decodeRG8Db(t10.rg);
  float d01 = decodeRG8Db(t01.rg);
  float d11 = decodeRG8Db(t11.rg);

  float db = mix(mix(d00, d10, fx), mix(d01, d11, fx), fy);
  float pan = mix(mix(t00.b, t10.b, fx), mix(t01.b, t11.b, fx), fy) * 2.0 - 1.0;
  return vec2(db, pan);
}

vec3 stereoPanColor(float t, float pan) {
  // Left (-1): Electric Cyan-Blue | Center (0): Warm Gold-Amber | Right (+1): Vivid Coral-Magenta
  vec3 cLeft   = vec3(0.10, 0.80, 0.98);
  vec3 cCenter = vec3(0.98, 0.72, 0.16);
  vec3 cRight  = vec3(0.98, 0.28, 0.56);

  // Enhance subtle stereo separation near center with smooth perceptual curve
  float p = sign(pan) * pow(clamp(abs(pan), 0.0, 1.0), 0.72);
  vec3 hue = p < 0.0 ? mix(cCenter, cLeft, -p) : mix(cCenter, cRight, p);

  // Deep obsidian background -> rich mid-tone hue -> glowing incandescent peak
  vec3 bg = vec3(0.024, 0.028, 0.046);
  vec3 mid = mix(bg, hue, smoothstep(0.0, 0.78, t));
  float hot = smoothstep(0.72, 1.0, t);
  return mix(mid, mix(hue, vec3(1.0, 0.98, 0.94), 0.72), hot * 0.85);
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

vec2 sampleDbPanHorizLinear(float u, float v) {
  float cu = clamp(u, 0.0, 1.0);
  float cv = clamp(v, 0.0, 1.0);
  int maxX = max(0, int(u_texSize.x) - 1);
  int maxY = max(0, int(u_texSize.y) - 1);

  float px = cu * u_texSize.x;
  int x0 = min(int(floor(px)), maxX);
  float fx = clamp(px - float(x0), 0.0, 1.0);
  bool x1FromNext = (x0 >= maxX) && (u_hasNextTile == 1);
  int x1 = x1FromNext ? 0 : min(x0 + 1, maxX);

  int py = clamp(int(floor(cv * float(maxY) + 0.5)), 0, maxY);
  vec4 t0 = fetchTileTexel(x0, py, false);
  vec4 t1 = fetchTileTexel(x1, py, x1FromNext);

  float db = mix(decodeRG8Db(t0.rg), decodeRG8Db(t1.rg), fx);
  float pan = mix(t0.b, t1.b, fx) * 2.0 - 1.0;
  return vec2(db, pan);
}

vec2 sampleDbPanPeakFiltered(float u, float v, float dv) {
  float texelSpan = dv * u_texSize.y;
  if (texelSpan <= 1.5) {
    return sampleDbPanBilinear(vec2(u, v));
  }
  // Peak-preserving multi-tap vertical filter using 2-tap horizontal interpolation (<= 10 fetches/px)
  // prevents 1-bin reassigned ridges from flickering while staying fast during 120-240 fps dragging.
  int taps = clamp(int(ceil(texelSpan)), 2, 5);
  vec2 best = vec2(-160.0, 0.0);
  for (int i = 0; i < 5; i++) {
    if (i >= taps) break;
    float frac = (float(i) + 0.5) / float(taps) - 0.5;
    vec2 sp = sampleDbPanHorizLinear(u, clamp(v + frac * dv, 0.0, 1.0));
    if (sp.x > best.x) {
      best = sp;
    }
  }
  return best;
}

void main() {
  float hz = mapScreenYToHz(v_uv.y);
  float db = -160.0;
  float pan = 0.0;

  if (u_tileAxisMode == 1) {
    float tLo = max(u_tileFMin, 1.0);
    float tHi = max(u_tileFMax, tLo + 1.0);
    float normV = clamp(log(max(hz, tLo) / tLo) / log(tHi / tLo), 0.0, 1.0);
    float dv = abs(dFdy(normV));
    if (hz >= tLo * 0.98 && hz <= tHi * 1.02) {
      vec2 sp = sampleDbPanPeakFiltered(v_uv.x, normV, dv);
      db = sp.x;
      pan = sp.y;
    }
  } else if (u_tileAxisMode == 2) {
    float tHi = max(u_tileFMax > 0.0 ? u_tileFMax : u_nyquist, 1.0);
    float mHi = max(hzToMel(tHi), 1e-6);
    float normV = clamp(hzToMel(max(hz, 0.0)) / mHi, 0.0, 1.0);
    float dv = abs(dFdy(normV));
    if (hz >= 0.0 && hz <= tHi * 1.02) {
      vec2 sp = sampleDbPanPeakFiltered(v_uv.x, normV, dv);
      db = sp.x;
      pan = sp.y;
    }
  } else {
    float normFreq = clamp(hz / max(u_nyquist, 1.0), 0.0, 1.0);
    float dv = abs(dFdy(normFreq));
    vec2 sp = sampleDbPanPeakFiltered(v_uv.x, normFreq, dv);
    db = sp.x;
    pan = sp.y;
  }

  float t = clamp((db - u_floorDb) / max(u_ceilingDb - u_floorDb, 1.0), 0.0, 1.0);
  t = pow(t, u_gamma);

  if (u_isStereoTile == 1) {
    fragColor = vec4(stereoPanColor(t, pan), 1.0);
  } else {
    fragColor = texture(u_colormapLut, vec2(t, 0.5));
  }
}
`;
