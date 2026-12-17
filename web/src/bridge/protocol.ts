/**
 * Type definitions mirroring docs/protocol.md.
 */

export const DB_MIN = -160.0;
export const DB_MAX = 20.0;
export const DB_RANGE = DB_MAX - DB_MIN;
export const TILE_HEADER_BYTES = 32;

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

export interface SpectrogramConfig {
  streamIndex: number;
  channelMode: ChannelMode;
  channelIndex?: number;
  windowSize: number;
  zeroPadFactor: 1 | 2 | 4;
  windowFn: WindowFunction;
  kaiserBeta?: number;
  overlapRatio: number;
}

export interface AudioDocumentMeta {
  docId: string;
  filePath: string;
  durationSec: number;
  sampleRate: number;
  channels: number;
  bitDepth: number;
  bitrate: number;
  codec: string;
  initialGenerationId: number;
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
