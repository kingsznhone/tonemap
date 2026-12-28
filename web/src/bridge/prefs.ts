import type {
  AdaptiveBias,
  BandpassSlopeDb,
  ChannelMode,
  ColormapId,
  ComputePreference,
  FrequencyScale,
  MeterRangeDb,
  TransformMode,
  VolumeUnit,
  WindowFunction,
} from "./protocol";
import type {
  FollowMode,
  NebulaColorMode,
  NebulaDecayMode,
  OverviewMode,
  SliceLiveMode,
  SlicePeakPinCount,
  SliceTilt,
  SliceViewMode,
  WaveYAxisUnit,
} from "../renderer/spectrogram_renderer";

const PREFS_KEY = "tonemap.prefs.v1";

export type PanelSectionId =
  "audioInfo" | "channel" | "vectorscope" | "health" | "playback" | "tonemap" | "engine";

export type CollapsedPanels = Record<PanelSectionId, boolean>;

export const DEFAULT_COLLAPSED_PANELS: CollapsedPanels = {
  audioInfo: false,
  channel: false,
  vectorscope: false,
  health: false,
  playback: false,
  tonemap: false,
  engine: false,
};

export interface PersistedPrefs {
  colormap: ColormapId;
  floorDb: number;
  ceilingDb: number;
  gamma: number;
  freqScale: FrequencyScale;
  showGrid: boolean;
  showHarmonics: boolean;
  harmonicSnap: boolean;
  showOverview: boolean;
  overviewMode: OverviewMode;
  showOverviewClips: boolean;
  waveYAxisUnit: WaveYAxisUnit;
  showSlice: boolean;
  showInspector: boolean;
  collapsedPanels: CollapsedPanels;
  showEnvelope: boolean;
  showSlicePeak: boolean;
  showSliceAvg: boolean;
  showSliceSide: boolean;
  showSliceLeft: boolean;
  showSliceRight: boolean;
  showSlicePeakPin: boolean;
  slicePeakPinCount: SlicePeakPinCount;
  sliceLiveMode: SliceLiveMode;
  sliceViewMode: SliceViewMode;
  nebulaColorMode: NebulaColorMode;
  nebulaDecay: NebulaDecayMode;
  nebulaShowHalo: boolean;
  sliceTilt: SliceTilt;
  volumePct: number;
  volumeUnit: VolumeUnit;
  clickAutoPlay: boolean;
  bandpassSlopeDb: BandpassSlopeDb;
  meterFollowChannel: boolean;
  meterRangeDb: MeterRangeDb;
  loopEnabled: boolean;
  followEnabled: boolean;
  followMode: FollowMode;
  followLockRatio: number;
  smoothAnimations: boolean;
  computePreference: ComputePreference;
  channelMode: ChannelMode;
  transformMode: TransformMode;
  adaptiveWindow: boolean;
  adaptiveBias: AdaptiveBias;
  waveletReassigned2d: boolean;
  stftReassigned2d: boolean;
  windowFn: WindowFunction;
  kaiserBeta: number;
  zeroPadFactor: 1 | 2 | 4 | 8;
  overlapRatio: number;
  waveletQ: number;
  waveletBinsPerOctave: number;
  waveletVqtGamma: number;
}

export const DEFAULT_PREFS: PersistedPrefs = {
  colormap: "inferno",
  floorDb: -110,
  ceilingDb: 0,
  gamma: 1.0,
  freqScale: "mel",
  showGrid: true,
  showHarmonics: false,
  harmonicSnap: false,
  showOverview: true,
  overviewMode: "all",
  showOverviewClips: true,
  waveYAxisUnit: "linear",
  showSlice: true,
  showInspector: true,
  collapsedPanels: { ...DEFAULT_COLLAPSED_PANELS },
  showEnvelope: true,
  showSlicePeak: true,
  showSliceAvg: true,
  showSliceSide: true,
  showSliceLeft: false,
  showSliceRight: false,
  showSlicePeakPin: true,
  slicePeakPinCount: 1,
  sliceLiveMode: "single",
  sliceViewMode: "rta",
  nebulaColorMode: "freq",
  nebulaDecay: "normal",
  nebulaShowHalo: true,
  sliceTilt: 0,
  volumePct: 100,
  volumeUnit: "pct",
  clickAutoPlay: true,
  bandpassSlopeDb: 24,
  meterFollowChannel: true,
  meterRangeDb: 60,
  loopEnabled: false,
  followEnabled: false,
  followMode: "lock",
  followLockRatio: 0.3,
  smoothAnimations: true,
  computePreference: "auto",
  channelMode: "mono_mix",
  transformMode: "reassigned",
  adaptiveWindow: true,
  adaptiveBias: "balanced",
  waveletReassigned2d: true,
  stftReassigned2d: false,
  windowFn: "hann",
  kaiserBeta: 8.6,
  zeroPadFactor: 1,
  overlapRatio: 0.75,
  waveletQ: 24,
  waveletBinsPerOctave: 72,
  waveletVqtGamma: 12,
};

const VALID_COLORMAPS = new Set<ColormapId>([
  "inferno",
  "magma",
  "plasma",
  "rx_classic",
  "viridis",
  "turbo",
  "ice",
  "sox",
  "grayscale",
]);
const VALID_SCALES = new Set<FrequencyScale>(["linear", "log", "mel"]);
const VALID_OVERVIEW = new Set<OverviewMode>(["all", "wave", "lufs", "spec"]);
const VALID_WAVE_Y_UNIT = new Set<WaveYAxisUnit>(["linear", "dbfs"]);
const VALID_LIVE_MODE = new Set<SliceLiveMode>(["single", "lr", "ms"]);
const VALID_VIEW_MODE = new Set<SliceViewMode>(["rta", "nebula"]);
const VALID_NEBULA_COLOR = new Set<NebulaColorMode>(["freq", "pan"]);
const VALID_NEBULA_DECAY = new Set<NebulaDecayMode>(["fast", "normal", "slow"]);
const VALID_PEAK_PIN_COUNT = new Set<SlicePeakPinCount>([1, 2, 3]);
const VALID_TRANSFORM = new Set<TransformMode>(["stft", "multires", "wavelet", "reassigned"]);
const VALID_BIAS = new Set<AdaptiveBias>(["balanced", "transient", "frequency"]);
const VALID_WIN_FN = new Set<WindowFunction>(["hann", "hamming", "blackman_harris", "kaiser", "flat_top"]);
const VALID_ZPAD = new Set<1 | 2 | 4 | 8>([1, 2, 4, 8]);
const VALID_TILT = new Set<number>([0, 1.5, 3, 4.5, 6, 7.5]);
const VALID_SLOPE = new Set<BandpassSlopeDb>([12, 24, 48]);
const VALID_METER_RANGE = new Set<MeterRangeDb>([48, 60, 96]);
const VALID_VOL_UNIT = new Set<VolumeUnit>(["pct", "db"]);
const VALID_FOLLOW_MODE = new Set<FollowMode>(["lock", "page"]);
const VALID_COMPUTE_PREF = new Set<ComputePreference>([
  "auto",
  "vulkan_discrete",
  "vulkan_integrated",
  "cpu",
]);

function num(v: unknown, fallback: number, min: number, max: number): number {
  return typeof v === "number" && Number.isFinite(v) ? Math.min(max, Math.max(min, v)) : fallback;
}

function bool(v: unknown, fallback: boolean): boolean {
  return typeof v === "boolean" ? v : fallback;
}

function cloneDefaultPrefs(): PersistedPrefs {
  return {
    ...DEFAULT_PREFS,
    collapsedPanels: { ...DEFAULT_COLLAPSED_PANELS },
  };
}

export function parsePrefsJson(raw: string | null): PersistedPrefs {
  if (!raw) return cloneDefaultPrefs();
  try {
    const p = JSON.parse(raw) as Record<string, unknown>;
    if (!p || typeof p !== "object") return cloneDefaultPrefs();

    const floorDb = num(p["floorDb"], DEFAULT_PREFS.floorDb, -160, -30);
    const ceilingDb = Math.max(floorDb + 6, num(p["ceilingDb"], DEFAULT_PREFS.ceilingDb, -40, 12));
    // Preserve Stereo Pan across sessions, but always reset isolated L/R/Mid/Side channels back to MonoMix
    const channelMode: ChannelMode = p["channelMode"] === "stereo_pan" ? "stereo_pan" : "mono_mix";

    const rawCollapsed =
      p["collapsedPanels"] && typeof p["collapsedPanels"] === "object"
        ? (p["collapsedPanels"] as Record<string, unknown>)
        : {};
    const collapsedPanels: CollapsedPanels = {
      audioInfo: bool(rawCollapsed["audioInfo"], false),
      channel: bool(rawCollapsed["channel"], false),
      vectorscope: bool(rawCollapsed["vectorscope"], false),
      health: bool(rawCollapsed["health"], false),
      playback: bool(rawCollapsed["playback"], false),
      tonemap: bool(rawCollapsed["tonemap"], false),
      engine: bool(rawCollapsed["engine"], false),
    };

    const transformMode = VALID_TRANSFORM.has(p["transformMode"] as TransformMode)
      ? (p["transformMode"] as TransformMode)
      : DEFAULT_PREFS.transformMode;
    const legacyReassigned = typeof p["reassigned2d"] === "boolean" ? p["reassigned2d"] : undefined;
    const waveletReassigned2d =
      transformMode === "reassigned"
        ? true
        : transformMode === "wavelet"
          ? false
          : bool(p["waveletReassigned2d"], legacyReassigned ?? DEFAULT_PREFS.waveletReassigned2d);
    const stftReassigned2d =
      transformMode === "stft" || transformMode === "multires"
        ? bool(p["stftReassigned2d"], legacyReassigned ?? DEFAULT_PREFS.stftReassigned2d)
        : bool(p["stftReassigned2d"], DEFAULT_PREFS.stftReassigned2d);

    return {
      colormap: VALID_COLORMAPS.has(p["colormap"] as ColormapId)
        ? (p["colormap"] as ColormapId)
        : DEFAULT_PREFS.colormap,
      floorDb,
      ceilingDb,
      gamma: num(p["gamma"], DEFAULT_PREFS.gamma, 0.3, 3.0),
      freqScale: VALID_SCALES.has(p["freqScale"] as FrequencyScale)
        ? (p["freqScale"] as FrequencyScale)
        : DEFAULT_PREFS.freqScale,
      showGrid: bool(p["showGrid"], DEFAULT_PREFS.showGrid),
      showHarmonics: bool(p["showHarmonics"], DEFAULT_PREFS.showHarmonics),
      harmonicSnap: bool(p["harmonicSnap"], DEFAULT_PREFS.harmonicSnap),
      showOverview: bool(p["showOverview"], DEFAULT_PREFS.showOverview),
      overviewMode: VALID_OVERVIEW.has(p["overviewMode"] as OverviewMode)
        ? (p["overviewMode"] as OverviewMode)
        : DEFAULT_PREFS.overviewMode,
      showOverviewClips: bool(p["showOverviewClips"], DEFAULT_PREFS.showOverviewClips),
      waveYAxisUnit: VALID_WAVE_Y_UNIT.has(p["waveYAxisUnit"] as WaveYAxisUnit)
        ? (p["waveYAxisUnit"] as WaveYAxisUnit)
        : DEFAULT_PREFS.waveYAxisUnit,
      showSlice: bool(p["showSlice"], DEFAULT_PREFS.showSlice),
      showInspector: bool(p["showInspector"], DEFAULT_PREFS.showInspector),
      collapsedPanels,
      showEnvelope: bool(p["showEnvelope"], DEFAULT_PREFS.showEnvelope),
      showSlicePeak: bool(p["showSlicePeak"], DEFAULT_PREFS.showSlicePeak),
      showSliceAvg: bool(p["showSliceAvg"], DEFAULT_PREFS.showSliceAvg),
      showSliceSide: bool(p["showSliceSide"], DEFAULT_PREFS.showSliceSide),
      showSliceLeft: bool(p["showSliceLeft"], DEFAULT_PREFS.showSliceLeft),
      showSliceRight: bool(p["showSliceRight"], DEFAULT_PREFS.showSliceRight),
      showSlicePeakPin: bool(p["showSlicePeakPin"], DEFAULT_PREFS.showSlicePeakPin),
      slicePeakPinCount: VALID_PEAK_PIN_COUNT.has(p["slicePeakPinCount"] as SlicePeakPinCount)
        ? (p["slicePeakPinCount"] as SlicePeakPinCount)
        : DEFAULT_PREFS.slicePeakPinCount,
      sliceLiveMode: VALID_LIVE_MODE.has(p["sliceLiveMode"] as SliceLiveMode)
        ? (p["sliceLiveMode"] as SliceLiveMode)
        : DEFAULT_PREFS.sliceLiveMode,
      sliceViewMode: VALID_VIEW_MODE.has(p["sliceViewMode"] as SliceViewMode)
        ? (p["sliceViewMode"] as SliceViewMode)
        : DEFAULT_PREFS.sliceViewMode,
      nebulaColorMode: VALID_NEBULA_COLOR.has(p["nebulaColorMode"] as NebulaColorMode)
        ? (p["nebulaColorMode"] as NebulaColorMode)
        : DEFAULT_PREFS.nebulaColorMode,
      nebulaDecay: VALID_NEBULA_DECAY.has(p["nebulaDecay"] as NebulaDecayMode)
        ? (p["nebulaDecay"] as NebulaDecayMode)
        : DEFAULT_PREFS.nebulaDecay,
      nebulaShowHalo: bool(p["nebulaShowHalo"], DEFAULT_PREFS.nebulaShowHalo),
      sliceTilt: VALID_TILT.has(p["sliceTilt"] as number)
        ? (p["sliceTilt"] as SliceTilt)
        : DEFAULT_PREFS.sliceTilt,
      volumePct: Math.round(num(p["volumePct"], DEFAULT_PREFS.volumePct, 0, 200)),
      volumeUnit: VALID_VOL_UNIT.has(p["volumeUnit"] as VolumeUnit)
        ? (p["volumeUnit"] as VolumeUnit)
        : DEFAULT_PREFS.volumeUnit,
      clickAutoPlay: bool(p["clickAutoPlay"], DEFAULT_PREFS.clickAutoPlay),
      bandpassSlopeDb: VALID_SLOPE.has(p["bandpassSlopeDb"] as BandpassSlopeDb)
        ? (p["bandpassSlopeDb"] as BandpassSlopeDb)
        : DEFAULT_PREFS.bandpassSlopeDb,
      meterFollowChannel: bool(p["meterFollowChannel"], DEFAULT_PREFS.meterFollowChannel),
      meterRangeDb: VALID_METER_RANGE.has(p["meterRangeDb"] as MeterRangeDb)
        ? (p["meterRangeDb"] as MeterRangeDb)
        : DEFAULT_PREFS.meterRangeDb,
      loopEnabled: bool(p["loopEnabled"], DEFAULT_PREFS.loopEnabled),
      followEnabled: bool(p["followEnabled"], DEFAULT_PREFS.followEnabled),
      followMode: VALID_FOLLOW_MODE.has(p["followMode"] as FollowMode)
        ? (p["followMode"] as FollowMode)
        : DEFAULT_PREFS.followMode,
      followLockRatio: num(p["followLockRatio"], DEFAULT_PREFS.followLockRatio, 0.1, 0.9),
      smoothAnimations: bool(p["smoothAnimations"], DEFAULT_PREFS.smoothAnimations),
      computePreference: VALID_COMPUTE_PREF.has(p["computePreference"] as ComputePreference)
        ? (p["computePreference"] as ComputePreference)
        : DEFAULT_PREFS.computePreference,
      channelMode,
      transformMode,
      adaptiveWindow: bool(p["adaptiveWindow"], DEFAULT_PREFS.adaptiveWindow),
      adaptiveBias: VALID_BIAS.has(p["adaptiveBias"] as AdaptiveBias)
        ? (p["adaptiveBias"] as AdaptiveBias)
        : DEFAULT_PREFS.adaptiveBias,
      waveletReassigned2d,
      stftReassigned2d,
      windowFn: VALID_WIN_FN.has(p["windowFn"] as WindowFunction)
        ? (p["windowFn"] as WindowFunction)
        : DEFAULT_PREFS.windowFn,
      kaiserBeta: num(p["kaiserBeta"], DEFAULT_PREFS.kaiserBeta, 0.5, 20.0),
      zeroPadFactor: VALID_ZPAD.has(p["zeroPadFactor"] as 1 | 2 | 4 | 8)
        ? (p["zeroPadFactor"] as 1 | 2 | 4 | 8)
        : DEFAULT_PREFS.zeroPadFactor,
      overlapRatio: num(p["overlapRatio"], DEFAULT_PREFS.overlapRatio, 0.5, 0.9375),
      waveletQ: num(p["waveletQ"], DEFAULT_PREFS.waveletQ, 4, 48),
      waveletBinsPerOctave: Math.round(
        num(p["waveletBinsPerOctave"], DEFAULT_PREFS.waveletBinsPerOctave, 48, 96),
      ),
      waveletVqtGamma: num(p["waveletVqtGamma"], DEFAULT_PREFS.waveletVqtGamma, 0, 40),
    };
  } catch {
    return cloneDefaultPrefs();
  }
}

export function loadPrefs(): PersistedPrefs {
  try {
    return parsePrefsJson(window.localStorage.getItem(PREFS_KEY));
  } catch {
    return cloneDefaultPrefs();
  }
}

export function savePrefs(prefs: PersistedPrefs): void {
  try {
    window.localStorage.setItem(PREFS_KEY, JSON.stringify(prefs));
  } catch {
    // Ignore storage quota or private-mode errors
  }
}
