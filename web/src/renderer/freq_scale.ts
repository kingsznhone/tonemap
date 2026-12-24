import type { FrequencyScale } from "../bridge/protocol";

/** Converts frequency in Hz (>= 0) to the O'Shaughnessy Mel scale. */
export function hzToMel(hz: number): number {
  return 2595.0 * Math.log10(1.0 + Math.max(0, hz) / 700.0);
}

/** Converts a Mel-scale coordinate back to frequency in Hz. */
export function melToHz(mel: number): number {
  return 700.0 * (Math.pow(10.0, mel / 2595.0) - 1.0);
}

/** Minimum allowed lower frequency bound (Hz) for a given frequency scale. */
export function minFreqForScale(scale: FrequencyScale): number {
  return scale === "log" ? 20 : 0;
}

/** Minimum allowed span in scale-coordinate units for zooming and clamping. */
export function minSpanForScale(scale: FrequencyScale): number {
  if (scale === "log") return 0.15;
  if (scale === "mel") return 40;
  return 50;
}

/** Maps frequency in Hz to a linear-in-screen-space coordinate for `linear` / `log` / `mel` scales. */
export function hzToScaleCoord(hz: number, scale: FrequencyScale): number {
  if (scale === "log") return Math.log(Math.max(20, hz));
  if (scale === "mel") return hzToMel(hz);
  return Math.max(0, hz);
}

/** Inverse of `hzToScaleCoord`: maps a scale coordinate back to Hz. */
export function scaleCoordToHz(coord: number, scale: FrequencyScale): number {
  if (scale === "log") return Math.exp(coord);
  if (scale === "mel") return melToHz(coord);
  return coord;
}
