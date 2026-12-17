/**
 * Type definitions and binary tile parser mirroring docs/protocol.md.
 */

export const DB_MIN = -160.0;
export const DB_MAX = 20.0;
export const DB_RANGE = DB_MAX - DB_MIN;
export const TILE_HEADER_BYTES = 32;

export type TransformMode = "stft" | "multires" | "wavelet" | "reassigned";
export type TileFreqAxis = "linear" | "log";

export type WindowFunction =
  | "hann"
  | "hamming"
  | "blackman_harris"
  | "kaiser"
  | "flat_top";

export type ChannelMode =
  | "mono_mix"
  | "left"
  | "right"
  | "mid"
  | "side"
  | "channel_index";

export type FrequencyScale = "linear" | "log" | "mel";

export type ColormapId =
  | "inferno"
  | "magma"
  | "rx_classic"
  | "viridis"
  | "sox"
  | "grayscale";

export interface SpectrogramConfig {
  streamIndex: number;
  channelMode: ChannelMode;
  channelIndex?: number;
  transformMode: TransformMode;
  windowSize: number;
  zeroPadFactor: 1 | 2 | 4;
  windowFn: WindowFunction;
  kaiserBeta?: number;
  overlapRatio: number;
  waveletQ?: number;
  waveletBinsPerOctave?: number;
}

export interface StreamInfo {
  index: number;
  codec: string;
  sampleRate: number;
  channels: number;
  bitDepth: number;
  bitrate: number;
  language: string;
  title: string;
}

export interface LodInfo {
  lod: number;
  tileWidth: number;
  tileHeight: number;
  numTiles: number;
  totalColumns: number;
  stepSec: number;
  freqAxis?: TileFreqAxis;
  freqMinHz?: number;
  freqMaxHz?: number;
}

export interface AudioDocumentMeta {
  docId: string;
  filePath: string;
  title: string;
  artist: string;
  album: string;
  durationSec: number;
  sampleRate: number;
  channels: number;
  bitDepth: number;
  bitrate: number;
  codec: string;
  streams: StreamInfo[];
  initialGenerationId: number;
  lodLevels: LodInfo[];
}

export type AuthenticityVerdict =
  | "inconclusive"
  | "verified_hires"
  | "verified_lossless"
  | "suspect_upsampled"
  | "suspect_transcode"
  | "suspect_padded_bits"
  | "lossy_native";

export interface AudioAuthenticity {
  verdict: AuthenticityVerdict;
  isLosslessCodec: boolean;
  reportedBitDepth: number;
  effectiveBitDepth: number;
  unusedLsbBits: number;
  bandwidthHz: number;
  brickwallCutoffHz: number;
  brickwallDropDb: number;
  ultrasonicPeakDb: number;
}

export interface AudioMetrics {
  docId: string;
  integratedLufs: number;
  truePeakDbfs: number;
  drScore: number;
  clippedSamples: number;
  peakSpectrumDb?: number[];
  avgSpectrumDb?: number[];
  authenticity?: AudioAuthenticity;
}

export interface PlaybackClockAnchor {
  docId: string;
  playing: boolean;
  audioTimeSec: number;
  hostMonoMs: number;
  playbackRate: number;
}

export interface ParsedTile {
  generationId: number;
  width: number;
  height: number;
  startSec: number;
  stepSec: number;
  /** Raw little-endian bytes for direct WebGL2 RG8 upload (zero-copy slice). */
  rg8Bytes: Uint8Array;
  /** 16-bit view for zero-IPC crosshair dBFS lookup. */
  quantizedDb: Uint16Array;
}

export function parseTileBuffer(buffer: ArrayBuffer): ParsedTile {
  if (buffer.byteLength < TILE_HEADER_BYTES) {
    throw new Error(`Tile buffer too small: ${buffer.byteLength} bytes`);
  }

  const view = new DataView(buffer);
  const magic = String.fromCharCode(
    view.getUint8(0),
    view.getUint8(1),
    view.getUint8(2),
    view.getUint8(3),
  );
  if (magic !== "TMT1") {
    throw new Error(`Invalid tile magic: ${magic}`);
  }

  const generationId = view.getUint32(4, true);
  const width = view.getUint32(8, true);
  const height = view.getUint32(12, true);
  const startSec = view.getFloat64(16, true);
  const stepSec = view.getFloat64(24, true);

  const expectedPayload = width * height * 2;
  if (buffer.byteLength < TILE_HEADER_BYTES + expectedPayload) {
    throw new Error("Truncated tile payload");
  }

  return {
    generationId,
    width,
    height,
    startSec,
    stepSec,
    rg8Bytes: new Uint8Array(buffer, TILE_HEADER_BYTES, expectedPayload),
    quantizedDb: new Uint16Array(buffer, TILE_HEADER_BYTES, width * height),
  };
}

export function decodeQuantizedDb(q: number): number {
  return DB_MIN + (q / 65535.0) * DB_RANGE;
}

export function encodeQuantizedDb(db: number): number {
  const norm = Math.min(1.0, Math.max(0.0, (db - DB_MIN) / DB_RANGE));
  return Math.round(norm * 65535.0);
}

const NOTE_NAMES = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"] as const;

export function formatPitchNote(hz: number): string {
  if (hz < 16.35 || hz > 16744.0) return "—";
  const midiFloat = 69.0 + 12.0 * Math.log2(hz / 440.0);
  const midi = Math.round(midiFloat);
  const cents = Math.round((midiFloat - midi) * 100);
  const name = NOTE_NAMES[((midi % 12) + 12) % 12] ?? "C";
  const octave = Math.floor(midi / 12) - 1;
  const sign = cents >= 0 ? "+" : "";
  return `${name}${octave} ${sign}${cents}¢`;
}

export function formatTimeSec(sec: number, showMillis = false): string {
  const s = Math.max(0, sec);
  const mins = Math.floor(s / 60);
  const rem = s - mins * 60;
  if (showMillis) {
    const whole = Math.floor(rem);
    const ms = Math.floor((rem - whole) * 1000);
    return `${String(mins).padStart(2, "0")}:${String(whole).padStart(2, "0")}.${String(ms).padStart(3, "0")}`;
  }
  const whole = Math.floor(rem);
  return `${String(mins).padStart(2, "0")}:${String(whole).padStart(2, "0")}`;
}

export function formatFreqHz(hz: number): string {
  if (hz >= 1000) {
    return hz >= 10000 ? `${(hz / 1000).toFixed(2)} kHz` : `${(hz / 1000).toFixed(2)} kHz`;
  }
  return `${hz.toFixed(1)} Hz`;
}
