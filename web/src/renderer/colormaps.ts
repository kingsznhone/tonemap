import type { ColormapId } from "../bridge/protocol";

interface ColormapPreset {
  id: ColormapId;
  label: string;
  lut: Uint8Array; // 256 * 4 RGBA8
  cssGradient: string;
}

type ColorStop = readonly [t: number, r: number, g: number, b: number];

const STOPS: Record<ColormapId, readonly ColorStop[]> = {
  inferno: [
    [0.0, 0, 0, 4],
    [0.14, 27, 12, 65],
    [0.29, 74, 12, 107],
    [0.43, 120, 28, 109],
    [0.57, 165, 44, 96],
    [0.71, 207, 68, 70],
    [0.86, 237, 105, 37],
    [0.94, 251, 155, 6],
    [1.0, 252, 255, 164],
  ],
  magma: [
    [0.0, 0, 0, 4],
    [0.14, 24, 15, 61],
    [0.29, 68, 15, 118],
    [0.43, 114, 31, 129],
    [0.57, 158, 47, 127],
    [0.71, 205, 64, 113],
    [0.86, 241, 96, 93],
    [0.94, 253, 154, 106],
    [1.0, 252, 253, 191],
  ],
  plasma: [
    [0.0, 13, 8, 135],
    [0.14, 70, 3, 159],
    [0.29, 114, 1, 168],
    [0.43, 156, 23, 158],
    [0.57, 189, 55, 134],
    [0.71, 216, 87, 107],
    [0.86, 237, 121, 83],
    [0.94, 251, 159, 58],
    [1.0, 240, 249, 33],
  ],
  rx_classic: [
    [0.0, 4, 6, 14],
    [0.16, 14, 18, 52],
    [0.32, 48, 22, 92],
    [0.48, 114, 28, 110],
    [0.64, 184, 52, 54],
    [0.78, 236, 110, 22],
    [0.9, 252, 184, 48],
    [0.97, 255, 236, 160],
    [1.0, 255, 255, 245],
  ],
  viridis: [
    [0.0, 68, 1, 84],
    [0.17, 72, 40, 120],
    [0.33, 62, 74, 137],
    [0.5, 49, 104, 142],
    [0.67, 38, 130, 142],
    [0.83, 53, 183, 121],
    [0.93, 144, 215, 67],
    [1.0, 253, 231, 37],
  ],
  turbo: [
    [0.0, 48, 18, 59],
    [0.1, 67, 79, 188],
    [0.2, 70, 145, 254],
    [0.3, 27, 208, 213],
    [0.4, 49, 237, 148],
    [0.5, 138, 254, 79],
    [0.6, 216, 230, 50],
    [0.7, 253, 174, 53],
    [0.8, 246, 107, 24],
    [0.9, 212, 49, 5],
    [1.0, 122, 4, 3],
  ],
  ice: [
    [0.0, 2, 4, 12],
    [0.16, 8, 20, 52],
    [0.32, 12, 48, 102],
    [0.48, 14, 92, 158],
    [0.64, 18, 148, 206],
    [0.78, 56, 204, 238],
    [0.9, 152, 238, 252],
    [1.0, 244, 252, 255],
  ],
  sox: [
    [0.0, 0, 0, 0],
    [0.18, 24, 0, 72],
    [0.36, 96, 0, 136],
    [0.54, 180, 18, 92],
    [0.72, 232, 82, 18],
    [0.88, 252, 196, 24],
    [1.0, 255, 255, 255],
  ],
  grayscale: [
    [0.0, 0, 0, 0],
    [1.0, 255, 255, 255],
  ],
};

function buildLut(stops: readonly ColorStop[]): Uint8Array {
  const lut = new Uint8Array(256 * 4);
  for (let i = 0; i < 256; i++) {
    const t = i / 255;
    let s0 = stops[0]!;
    let s1 = stops[stops.length - 1]!;
    for (let j = 0; j < stops.length - 1; j++) {
      const a = stops[j]!;
      const b = stops[j + 1]!;
      if (t >= a[0] && t <= b[0]) {
        s0 = a;
        s1 = b;
        break;
      }
    }
    const span = Math.max(1e-6, s1[0] - s0[0]);
    const u = Math.min(1, Math.max(0, (t - s0[0]) / span));
    lut[i * 4 + 0] = Math.round(s0[1] + (s1[1] - s0[1]) * u);
    lut[i * 4 + 1] = Math.round(s0[2] + (s1[2] - s0[2]) * u);
    lut[i * 4 + 2] = Math.round(s0[3] + (s1[3] - s0[3]) * u);
    lut[i * 4 + 3] = 255;
  }
  return lut;
}

function buildCssGradient(stops: readonly ColorStop[]): string {
  const parts = stops.map(([t, r, g, b]) => `rgb(${r} ${g} ${b}) ${(t * 100).toFixed(1)}%`);
  return `linear-gradient(to top, ${parts.join(", ")})`;
}

export const COLORMAPS: Record<ColormapId, ColormapPreset> = {
  inferno: {
    id: "inferno",
    label: "Inferno",
    lut: buildLut(STOPS.inferno),
    cssGradient: buildCssGradient(STOPS.inferno),
  },
  magma: {
    id: "magma",
    label: "Magma",
    lut: buildLut(STOPS.magma),
    cssGradient: buildCssGradient(STOPS.magma),
  },
  plasma: {
    id: "plasma",
    label: "Plasma",
    lut: buildLut(STOPS.plasma),
    cssGradient: buildCssGradient(STOPS.plasma),
  },
  rx_classic: {
    id: "rx_classic",
    label: "RX Classic",
    lut: buildLut(STOPS.rx_classic),
    cssGradient: buildCssGradient(STOPS.rx_classic),
  },
  viridis: {
    id: "viridis",
    label: "Viridis",
    lut: buildLut(STOPS.viridis),
    cssGradient: buildCssGradient(STOPS.viridis),
  },
  turbo: {
    id: "turbo",
    label: "Turbo",
    lut: buildLut(STOPS.turbo),
    cssGradient: buildCssGradient(STOPS.turbo),
  },
  ice: {
    id: "ice",
    label: "Ice",
    lut: buildLut(STOPS.ice),
    cssGradient: buildCssGradient(STOPS.ice),
  },
  sox: {
    id: "sox",
    label: "SoX / Spek",
    lut: buildLut(STOPS.sox),
    cssGradient: buildCssGradient(STOPS.sox),
  },
  grayscale: {
    id: "grayscale",
    label: "Grayscale",
    lut: buildLut(STOPS.grayscale),
    cssGradient: buildCssGradient(STOPS.grayscale),
  },
};

export const COLORMAP_LIST: readonly ColormapPreset[] = [
  COLORMAPS.inferno,
  COLORMAPS.rx_classic,
  COLORMAPS.magma,
  COLORMAPS.plasma,
  COLORMAPS.viridis,
  COLORMAPS.turbo,
  COLORMAPS.ice,
  COLORMAPS.sox,
  COLORMAPS.grayscale,
];
