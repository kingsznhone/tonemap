/**
 * Type definitions and binary tile parser mirroring docs/protocol.md.
 */

const DB_MIN = -160.0;
const DB_MAX = 20.0;
const DB_RANGE = DB_MAX - DB_MIN;
export const MAX_WINDOW_SIZE = 32768;
export const MAX_LINEAR_FFT_SIZE = 262144;
export const STFT_WINDOW_SIZES = [128, 256, 512, 1024, 2048, 4096, 8192, 16384, 32768] as const;
const TILE_HEADER_BYTES = 32;

/** Sample-rate-normalized default STFT window size (~85 ms physical window across rates). */
export function defaultStftWindowSize(sampleRate: number): number {
  if (sampleRate <= 12000) return 1024;
  if (sampleRate <= 24000) return 2048;
  if (sampleRate <= 48000) return 4096;
  if (sampleRate <= 96000) return 8192;
  if (sampleRate <= 192000) return 16384;
  return 32768;
}

/** Clamps zero-padding factor so FFT size never exceeds MAX_LINEAR_FFT_SIZE (262144). */
export function clampZeroPadForWindow(windowSize: number, zp: 1 | 2 | 4 | 8): 1 | 2 | 4 | 8 {
  let out: 1 | 2 | 4 | 8 = zp;
  while (out > 1 && windowSize * out > MAX_LINEAR_FFT_SIZE) {
    out = (out / 2) as 1 | 2 | 4 | 8;
  }
  return out;
}

/** Formats physical STFT window length in ms (or s when >= 1000 ms) for display in dropdowns. */
export function formatWindowDurationMs(windowSize: number, sampleRate: number): string {
  const sr = Math.max(1, sampleRate);
  const ms = (windowSize / sr) * 1000;
  if (ms >= 1000) return `${(ms / 1000).toFixed(2)} s`;
  if (ms >= 10) return `${Math.round(ms)} ms`;
  return `${ms.toFixed(1)} ms`;
}

export type TransformMode = "stft" | "multires" | "wavelet" | "reassigned";
export type AdaptiveBias = "balanced" | "transient" | "frequency";
export type TileFreqAxis = "linear" | "log" | "mel";

export type WindowFunction = "hann" | "hamming" | "blackman_harris" | "kaiser" | "flat_top";

export type ChannelMode = "mono_mix" | "left" | "right" | "mid" | "side" | "channel_index" | "stereo_pan";

export type FrequencyScale = "linear" | "log" | "mel";

export type ColormapId =
  "inferno" | "magma" | "plasma" | "rx_classic" | "viridis" | "turbo" | "ice" | "sox" | "grayscale";

export interface SpectrogramConfig {
  streamIndex: number;
  channelMode: ChannelMode;
  channelIndex?: number;
  transformMode: TransformMode;
  windowSize: number;
  zeroPadFactor: 1 | 2 | 4 | 8;
  adaptiveWindow?: boolean;
  adaptiveBias?: AdaptiveBias;
  reassigned2d?: boolean;
  windowFn: WindowFunction;
  kaiserBeta?: number;
  overlapRatio: number;
  waveletQ?: number;
  waveletBinsPerOctave?: number;
  waveletVqtGamma?: number;
}

export interface StreamInfo {
  index: number;
  codec: string;
  sampleRate: number;
  channels: number;
  bitDepth: number;
  isFloatPcm?: boolean;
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
  windowSize?: number;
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
  isFloatPcm?: boolean;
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
  | "lossy_native"
  | "low_sample_rate";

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

export interface ChannelAudioMetrics {
  truePeakDbfs: number;
  samplePeakDbfs: number;
  rmsDbfs?: number;
  clippedSamples: number;
}

export interface AudioMetrics {
  docId: string;
  integratedLufs: number;
  loudnessRangeLu?: number;
  truePeakDbfs: number;
  samplePeakDbfs?: number;
  rmsDbfs?: number;
  crestDb?: number;
  drScore: number;
  isFloatPcm?: boolean;
  clippedSamples: number;
  nonfiniteSamples?: number;
  channelMetrics?: ChannelAudioMetrics[];
  peakSpectrumDb?: number[];
  peakSideSpectrumDb?: number[];
  peakLeftSpectrumDb?: number[];
  peakRightSpectrumDb?: number[];
  avgSpectrumDb?: number[];
  sideSpectrumDb?: number[];
  leftSpectrumDb?: number[];
  rightSpectrumDb?: number[];
  waveformPeak?: number[];
  waveformRms?: number[];
  shortTermLufs?: number[];
  shortTermStepSec?: number;
  clippedTimesSec?: number[];
  clippedChannelMasks?: number[];
  authenticity?: AudioAuthenticity;
}

export interface SelectionMetrics {
  docId: string;
  startSec: number;
  endSec: number;
  durationSec: number;
  sampleRate: number;
  channels: number;
  nyquistHz: number;
  integratedLufs: number;
  loudnessRangeLu?: number;
  truePeakDbfs: number;
  samplePeakDbfs: number;
  rmsDbfs: number;
  crestDb: number;
  drScore?: number;
  isFloatPcm?: boolean;
  clippedSamples: number;
  channelMetrics?: ChannelAudioMetrics[];
  /** 5-band Parseval energy %: [Sub 20-60, Bass 60-250, Mid 250-2k, High 2k-8k, Air 8k-20k] */
  bandEnergyPct: number[];
  /** 5-band Parseval RMS level in dBFS */
  bandEnergyDb: number[];
  hasFreqBand: boolean;
  bpLowHz: number;
  bpHighHz: number;
  bandEnergyPctBox: number;
  bandLufs: number;
  bandTruePeakDbfs: number;
  bandRmsDbfs: number;
  avgSpectrumDb: number[];
  sideSpectrumDb?: number[];
  leftSpectrumDb?: number[];
  rightSpectrumDb?: number[];
}

export type ComputeBackendKind = "cpu" | "vulkan_discrete" | "vulkan_integrated";
export type ComputePreference = "auto" | "vulkan_discrete" | "vulkan_integrated" | "cpu";

export interface ComputeDeviceEntry {
  kind: ComputeBackendKind;
  deviceName: string;
  apiVersion: string;
}

export interface ComputeBackendInfo {
  kind: ComputeBackendKind;
  deviceName: string;
  apiVersion: string;
  preference?: ComputePreference;
  availableDevices?: ComputeDeviceEntry[];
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
  /** True when payload is TMT2 RGBA8 stereo pan tile; false for TMT1 RG8 mono tile. */
  isStereo: boolean;
  /** Raw bytes for direct WebGL2 upload (RG8 if !isStereo, RGBA8 if isStereo). */
  rg8Bytes: Uint8Array;
  /** 16-bit view for zero-IPC crosshair dBFS lookup. */
  quantizedDb: Uint16Array;
  /** Optional L/R pan byte per pixel (0=Left, 128=Center, 255=Right) when isStereo. */
  stereoPan?: Uint8Array;
}

export interface StereoScopeFrame {
  count: number;
  correlation: number; // -1 (out-of-phase) .. +1 (mono/in-phase)
  balance: number; // -1 (hard Left) .. +1 (hard Right)
  samples: Float32Array; // interleaved [L0, R0, L1, R1, ...]
}

export type BandpassSlopeDb = 12 | 24 | 48;
export type MeterRangeDb = 48 | 60 | 96;
export type VolumeUnit = "pct" | "db";

export interface StereoRtaFrame {
  isStereo: boolean;
  hasSpectrum: boolean;
  bins: number;
  nyquistHz: number;
  peakL: number;
  peakR: number;
  rmsL: number;
  rmsR: number;
  peakM: number;
  rmsM: number;
  peakS: number;
  rmsS: number;
  correlation: number;
  balance: number;
  midDb?: Float32Array;
  sideDb?: Float32Array;
  leftDb?: Float32Array;
  rightDb?: Float32Array;
  /** Per-bin real cross-spectral correlation in [-1, +1] when stereo spectrum is present. */
  corrSpectrum?: Float32Array;
}

export function parseRtaBuffer(buffer: ArrayBuffer): StereoRtaFrame | null {
  if (buffer.byteLength < 48) return null;
  const view = new DataView(buffer);
  const magic = String.fromCharCode(view.getUint8(0), view.getUint8(1), view.getUint8(2), view.getUint8(3));
  if (magic !== "TMR1") return null;

  const flags = view.getUint32(4, true);
  const isStereo = (flags & 0x01) !== 0;
  const hasSpectrum = (flags & 0x02) !== 0;
  const hasSideMeter = (flags & 0x04) !== 0;
  const hasCorr = (flags & 0x08) !== 0;
  const headerBytes = hasSideMeter ? 56 : 48;
  if (buffer.byteLength < headerBytes) return null;

  const bins = view.getUint32(8, true);
  const nyquistHz = view.getFloat32(12, true);
  const peakL = view.getFloat32(16, true);
  const peakR = view.getFloat32(20, true);
  const rmsL = view.getFloat32(24, true);
  const rmsR = view.getFloat32(28, true);
  const peakM = view.getFloat32(32, true);
  const rmsM = view.getFloat32(36, true);
  const correlation = view.getFloat32(40, true);
  const balance = view.getFloat32(44, true);
  const peakS = hasSideMeter ? view.getFloat32(48, true) : 0;
  const rmsS = hasSideMeter ? view.getFloat32(52, true) : 0;

  const out: StereoRtaFrame = {
    isStereo,
    hasSpectrum,
    bins,
    nyquistHz,
    peakL,
    peakR,
    rmsL,
    rmsR,
    peakM,
    rmsM,
    peakS,
    rmsS,
    correlation,
    balance,
  };

  if (hasSpectrum && bins > 0) {
    const curveCount = isStereo ? 4 : 1;
    const expected = headerBytes + curveCount * bins * 2;
    if (buffer.byteLength < expected) return null;

    const decodeCurve = (curveIdx: number): Float32Array => {
      const arr = new Float32Array(bins);
      const base = headerBytes + curveIdx * bins * 2;
      for (let i = 0; i < bins; i++) {
        arr[i] = decodeQuantizedDb(view.getUint16(base + i * 2, true));
      }
      return arr;
    };

    out.midDb = decodeCurve(0);
    if (isStereo) {
      out.sideDb = decodeCurve(1);
      out.leftDb = decodeCurve(2);
      out.rightDb = decodeCurve(3);
      if (hasCorr && buffer.byteLength >= expected + bins) {
        const corr = new Float32Array(bins);
        const bytes = new Uint8Array(buffer, expected, bins);
        for (let i = 0; i < bins; i++) {
          corr[i] = bytes[i]! / 127.5 - 1.0;
        }
        out.corrSpectrum = corr;
      }
    }
  }

  return out;
}

export function parseScopeBuffer(buffer: ArrayBuffer): StereoScopeFrame | null {
  if (buffer.byteLength < 16) return null;
  const view = new DataView(buffer);
  const magic = String.fromCharCode(view.getUint8(0), view.getUint8(1), view.getUint8(2), view.getUint8(3));
  if (magic !== "TMS1") return null;
  const count = view.getUint32(4, true);
  const correlation = view.getFloat32(8, true);
  const balance = view.getFloat32(12, true);
  if (buffer.byteLength < 16 + count * 8) return null;
  return {
    count,
    correlation,
    balance,
    samples: new Float32Array(buffer, 16, count * 2),
  };
}

export function parseTileBuffer(buffer: ArrayBuffer): ParsedTile {
  if (buffer.byteLength < TILE_HEADER_BYTES) {
    throw new Error(`Tile buffer too small: ${buffer.byteLength} bytes`);
  }

  const view = new DataView(buffer);
  const magic = String.fromCharCode(view.getUint8(0), view.getUint8(1), view.getUint8(2), view.getUint8(3));
  if (magic !== "TMT1" && magic !== "TMT2") {
    throw new Error(`Invalid tile magic: ${magic}`);
  }

  const isStereo = magic === "TMT2";
  const generationId = view.getUint32(4, true);
  const width = view.getUint32(8, true);
  const height = view.getUint32(12, true);
  const startSec = view.getFloat64(16, true);
  const stepSec = view.getFloat64(24, true);

  const pixels = width * height;
  const expectedPayload = pixels * (isStereo ? 4 : 2);
  if (buffer.byteLength < TILE_HEADER_BYTES + expectedPayload) {
    throw new Error("Truncated tile payload");
  }

  if (isStereo) {
    const rgba = new Uint8Array(buffer, TILE_HEADER_BYTES, expectedPayload);
    const quantizedDb = new Uint16Array(pixels);
    const stereoPan = new Uint8Array(pixels);
    for (let i = 0; i < pixels; i++) {
      const off = i * 4;
      quantizedDb[i] = (rgba[off] ?? 0) | ((rgba[off + 1] ?? 0) << 8);
      stereoPan[i] = rgba[off + 2] ?? 128;
    }
    return {
      generationId,
      width,
      height,
      startSec,
      stepSec,
      isStereo: true,
      rg8Bytes: rgba,
      quantizedDb,
      stereoPan,
    };
  }

  return {
    generationId,
    width,
    height,
    startSec,
    stepSec,
    isStereo: false,
    rg8Bytes: new Uint8Array(buffer, TILE_HEADER_BYTES, expectedPayload),
    quantizedDb: new Uint16Array(buffer, TILE_HEADER_BYTES, pixels),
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

export interface MidiPitchParts {
  midi: number;
  name: (typeof NOTE_NAMES)[number];
  octave: number;
  cents: number;
}

/** Decomposes a frequency in Hz (C0..C10) into nearest 12-TET MIDI note, name, octave, and cents deviation. */
export function decomposeMidiPitch(hz: number): MidiPitchParts | null {
  if (!Number.isFinite(hz) || hz < 16.35 || hz > 16744.0) return null;
  const midiFloat = 69.0 + 12.0 * Math.log2(hz / 440.0);
  const midi = Math.round(midiFloat);
  const cents = Math.round((midiFloat - midi) * 100);
  const name = NOTE_NAMES[((midi % 12) + 12) % 12] ?? "C";
  const octave = Math.floor(midi / 12) - 1;
  return { midi, name, octave, cents };
}

export function formatPitchNote(hz: number): string {
  const parts = decomposeMidiPitch(hz);
  if (!parts) return "—";
  const sign = parts.cents >= 0 ? "+" : "";
  return `${parts.name}${parts.octave} ${sign}${parts.cents}¢`;
}

export function snapFreqToSemitone(hz: number): number {
  const parts = decomposeMidiPitch(hz);
  if (!parts) return hz;
  return 440.0 * Math.pow(2.0, (parts.midi - 69) / 12.0);
}

export function formatNoteNameOnly(hz: number): string {
  const parts = decomposeMidiPitch(hz);
  if (!parts) return "";
  return `${parts.name}${parts.octave}`;
}

export function formatTimeSec(sec: number, showMillis = false): string {
  const s = Math.max(0, Number.isFinite(sec) ? sec : 0);
  const totalMs = showMillis ? Math.round(s * 1000) : Math.floor(s) * 1000;
  const totalWhole = Math.floor(totalMs / 1000);
  const hours = Math.floor(totalWhole / 3600);
  const mins = Math.floor((totalWhole % 3600) / 60);
  const whole = totalWhole % 60;
  const ms = totalMs % 1000;

  if (hours > 0) {
    const base = `${hours}:${String(mins).padStart(2, "0")}:${String(whole).padStart(2, "0")}`;
    return showMillis ? `${base}.${String(ms).padStart(3, "0")}` : base;
  }
  const base = `${String(mins).padStart(2, "0")}:${String(whole).padStart(2, "0")}`;
  return showMillis ? `${base}.${String(ms).padStart(3, "0")}` : base;
}

export function formatTimestampFull(sec: number): string {
  const s = Math.max(0, Number.isFinite(sec) ? sec : 0);
  const totalMs = Math.round(s * 1000);
  const totalWhole = Math.floor(totalMs / 1000);
  const hours = Math.floor(totalWhole / 3600);
  const mins = Math.floor((totalWhole % 3600) / 60);
  const whole = totalWhole % 60;
  const ms = totalMs % 1000;
  return `${String(hours).padStart(2, "0")}:${String(mins).padStart(2, "0")}:${String(whole).padStart(2, "0")}.${String(ms).padStart(3, "0")}`;
}

export interface WaveformFrame {
  mode: "envelope" | "raw";
  lanes: 1 | 2;
  isFloatPcm: boolean;
  hasClip: boolean;
  count: number;
  sampleRate: number;
  startSec: number;
  endSec: number;
  maxAbsPeak: number;
  /** Envelope mode (`mode === "envelope"`): per-lane Float32Array of `[min, max, rms]` triplets (length = count * 3). */
  envelopes: Float32Array[];
  /** Raw sample mode (`mode === "raw"`): per-lane Float32Array of consecutive PCM samples (length = count). */
  samples: Float32Array[];
}

export function parseWaveBuffer(buf: ArrayBuffer): WaveformFrame | null {
  if (buf.byteLength < 36) return null;
  const view = new DataView(buf);
  const magic =
    String.fromCharCode(view.getUint8(0)) +
    String.fromCharCode(view.getUint8(1)) +
    String.fromCharCode(view.getUint8(2)) +
    String.fromCharCode(view.getUint8(3));
  if (magic !== "TMW1") return null;

  const modeByte = view.getUint8(4);
  const lanesByte = view.getUint8(5);
  const flags = view.getUint8(6);
  const count = view.getUint32(8, true);
  const sampleRate = view.getUint32(12, true);
  const startSec = view.getFloat64(16, true);
  const endSec = view.getFloat64(24, true);
  const maxAbsPeak = view.getFloat32(32, true);
  if ((lanesByte !== 1 && lanesByte !== 2) || count === 0) return null;

  const lanes = lanesByte as 1 | 2;
  const isFloatPcm = (flags & 0x01) !== 0;
  const hasClip = (flags & 0x02) !== 0;

  if (modeByte === 1) {
    const expected = 36 + lanes * count * 4;
    if (buf.byteLength < expected) return null;
    const samples: Float32Array[] = [];
    for (let l = 0; l < lanes; l++) {
      samples.push(new Float32Array(buf, 36 + l * count * 4, count));
    }
    return {
      mode: "raw",
      lanes,
      isFloatPcm,
      hasClip,
      count,
      sampleRate,
      startSec,
      endSec,
      maxAbsPeak,
      envelopes: [],
      samples,
    };
  }

  const expected = 36 + lanes * count * 12;
  if (buf.byteLength < expected) return null;
  const envelopes: Float32Array[] = [];
  for (let l = 0; l < lanes; l++) {
    envelopes.push(new Float32Array(buf, 36 + l * count * 12, count * 3));
  }
  return {
    mode: "envelope",
    lanes,
    isFloatPcm,
    hasClip,
    count,
    sampleRate,
    startSec,
    endSec,
    maxAbsPeak,
    envelopes,
    samples: [],
  };
}

export function formatFreqHz(hz: number): string {
  if (hz >= 1000) {
    return `${(hz / 1000).toFixed(2)} kHz`;
  }
  return `${hz.toFixed(1)} Hz`;
}
