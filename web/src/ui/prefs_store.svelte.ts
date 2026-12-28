import {
  type CollapsedPanels,
  DEFAULT_COLLAPSED_PANELS,
  DEFAULT_PREFS,
  type PanelSectionId,
  type PersistedPrefs,
  loadPrefs,
} from "../bridge/prefs";
import {
  type BandpassSlopeDb,
  type ColormapId,
  type ComputePreference,
  type FrequencyScale,
  type MeterRangeDb,
  type SpectrogramConfig,
  type VolumeUnit,
  clampZeroPadForWindow,
  defaultStftWindowSize,
} from "../bridge/protocol";
import type {
  FollowMode,
  NebulaColorMode,
  NebulaDecayMode,
  OverviewMode,
  SliceLiveMode,
  SlicePeakPinCount,
  SliceTilt,
  SliceViewMode,
  ToneMapParams,
  WaveYAxisUnit,
} from "../renderer/spectrogram_renderer";

export interface PrefsResetOptions {
  streamIndex?: number;
  sampleRate?: number;
}

export type SliceCurveKey =
  "showSlicePeak" | "showSliceAvg" | "showSliceSide" | "showSliceLeft" | "showSliceRight";

function buildStftConfig(loaded: PersistedPrefs, options?: PrefsResetOptions): SpectrogramConfig {
  const isWavelet = loaded.transformMode === "wavelet" || loaded.transformMode === "reassigned";
  const windowSize = options?.sampleRate ? defaultStftWindowSize(options.sampleRate) : 4096;
  return {
    streamIndex: options?.streamIndex ?? 0,
    channelMode: loaded.channelMode,
    transformMode: loaded.transformMode,
    windowSize,
    zeroPadFactor: clampZeroPadForWindow(windowSize, loaded.zeroPadFactor),
    adaptiveWindow: loaded.adaptiveWindow,
    adaptiveBias: loaded.adaptiveBias,
    reassigned2d: isWavelet ? loaded.waveletReassigned2d : loaded.stftReassigned2d,
    windowFn: loaded.windowFn,
    kaiserBeta: loaded.kaiserBeta,
    overlapRatio: loaded.overlapRatio,
    waveletQ: loaded.waveletQ,
    waveletBinsPerOctave: loaded.waveletBinsPerOctave,
    waveletVqtGamma: loaded.waveletVqtGamma,
  };
}

/**
 * Reactive Svelte 5 runes store owning all persisted UI & DSP preferences.
 * Matches the `i18n.svelte.ts` universal reactive store pattern.
 */
export class PrefsStore {
  colormap = $state<ColormapId>(DEFAULT_PREFS.colormap);
  floorDb = $state(DEFAULT_PREFS.floorDb);
  ceilingDb = $state(DEFAULT_PREFS.ceilingDb);
  gamma = $state(DEFAULT_PREFS.gamma);
  freqScale = $state<FrequencyScale>(DEFAULT_PREFS.freqScale);
  showGrid = $state(DEFAULT_PREFS.showGrid);
  showHarmonics = $state(DEFAULT_PREFS.showHarmonics);
  harmonicSnap = $state(DEFAULT_PREFS.harmonicSnap);
  showOverview = $state(DEFAULT_PREFS.showOverview);
  overviewMode = $state<OverviewMode>(DEFAULT_PREFS.overviewMode);
  showOverviewClips = $state(DEFAULT_PREFS.showOverviewClips);
  waveYAxisUnit = $state<WaveYAxisUnit>(DEFAULT_PREFS.waveYAxisUnit);
  showSlice = $state(DEFAULT_PREFS.showSlice);
  showInspector = $state(DEFAULT_PREFS.showInspector);
  collapsedPanels = $state<CollapsedPanels>({ ...DEFAULT_COLLAPSED_PANELS });
  showEnvelope = $state(DEFAULT_PREFS.showEnvelope);
  showSlicePeak = $state(DEFAULT_PREFS.showSlicePeak);
  showSliceAvg = $state(DEFAULT_PREFS.showSliceAvg);
  showSliceSide = $state(DEFAULT_PREFS.showSliceSide);
  showSliceLeft = $state(DEFAULT_PREFS.showSliceLeft);
  showSliceRight = $state(DEFAULT_PREFS.showSliceRight);
  showSlicePeakPin = $state(DEFAULT_PREFS.showSlicePeakPin);
  slicePeakPinCount = $state<SlicePeakPinCount>(DEFAULT_PREFS.slicePeakPinCount);
  sliceLiveMode = $state<SliceLiveMode>(DEFAULT_PREFS.sliceLiveMode);
  sliceViewMode = $state<SliceViewMode>(DEFAULT_PREFS.sliceViewMode);
  nebulaColorMode = $state<NebulaColorMode>(DEFAULT_PREFS.nebulaColorMode);
  nebulaDecay = $state<NebulaDecayMode>(DEFAULT_PREFS.nebulaDecay);
  nebulaShowHalo = $state(DEFAULT_PREFS.nebulaShowHalo);
  sliceTilt = $state<SliceTilt>(DEFAULT_PREFS.sliceTilt);
  volumePct = $state(DEFAULT_PREFS.volumePct);
  volumeUnit = $state<VolumeUnit>(DEFAULT_PREFS.volumeUnit);
  clickAutoPlay = $state(DEFAULT_PREFS.clickAutoPlay);
  bandpassSlopeDb = $state<BandpassSlopeDb>(DEFAULT_PREFS.bandpassSlopeDb);
  meterFollowChannel = $state(DEFAULT_PREFS.meterFollowChannel);
  meterRangeDb = $state<MeterRangeDb>(DEFAULT_PREFS.meterRangeDb);
  loopEnabled = $state(DEFAULT_PREFS.loopEnabled);
  followEnabled = $state(DEFAULT_PREFS.followEnabled);
  followMode = $state<FollowMode>(DEFAULT_PREFS.followMode);
  followLockRatio = $state(DEFAULT_PREFS.followLockRatio);
  smoothAnimations = $state(DEFAULT_PREFS.smoothAnimations);
  computePreference = $state<ComputePreference>(DEFAULT_PREFS.computePreference);

  waveletReassigned2d = $state(DEFAULT_PREFS.waveletReassigned2d);
  stftReassigned2d = $state(DEFAULT_PREFS.stftReassigned2d);
  preferStereoPan = $state(DEFAULT_PREFS.channelMode === "stereo_pan");
  lastStftBase = $state<"stft" | "multires">(DEFAULT_PREFS.transformMode === "stft" ? "stft" : "multires");
  stft = $state<SpectrogramConfig>(buildStftConfig(DEFAULT_PREFS));
  windowSizeCustomized = false;

  constructor(initial?: PersistedPrefs) {
    this.applyLoadedPrefs(initial ?? loadPrefs());
  }

  applyLoadedPrefs(loaded: PersistedPrefs, options?: PrefsResetOptions): SpectrogramConfig {
    this.colormap = loaded.colormap;
    this.floorDb = loaded.floorDb;
    this.ceilingDb = loaded.ceilingDb;
    this.gamma = loaded.gamma;
    this.freqScale = loaded.freqScale;
    this.showGrid = loaded.showGrid;
    this.showHarmonics = loaded.showHarmonics;
    this.harmonicSnap = loaded.harmonicSnap;
    this.showOverview = loaded.showOverview;
    this.overviewMode = loaded.overviewMode;
    this.showOverviewClips = loaded.showOverviewClips;
    this.waveYAxisUnit = loaded.waveYAxisUnit;
    this.showSlice = loaded.showSlice;
    this.showInspector = loaded.showInspector;
    this.collapsedPanels = { ...loaded.collapsedPanels };
    this.showEnvelope = loaded.showEnvelope;
    this.showSlicePeak = loaded.showSlicePeak;
    this.showSliceAvg = loaded.showSliceAvg;
    this.showSliceSide = loaded.showSliceSide;
    this.showSliceLeft = loaded.showSliceLeft;
    this.showSliceRight = loaded.showSliceRight;
    this.showSlicePeakPin = loaded.showSlicePeakPin;
    this.slicePeakPinCount = loaded.slicePeakPinCount;
    this.sliceLiveMode = loaded.sliceLiveMode;
    this.sliceViewMode = loaded.sliceViewMode;
    this.nebulaColorMode = loaded.nebulaColorMode;
    this.nebulaDecay = loaded.nebulaDecay;
    this.nebulaShowHalo = loaded.nebulaShowHalo;
    this.sliceTilt = loaded.sliceTilt;
    this.volumePct = loaded.volumePct;
    this.volumeUnit = loaded.volumeUnit;
    this.clickAutoPlay = loaded.clickAutoPlay;
    this.bandpassSlopeDb = loaded.bandpassSlopeDb;
    this.meterFollowChannel = loaded.meterFollowChannel;
    this.meterRangeDb = loaded.meterRangeDb;
    this.loopEnabled = loaded.loopEnabled;
    this.followEnabled = loaded.followEnabled;
    this.followMode = loaded.followMode;
    this.followLockRatio = loaded.followLockRatio;
    this.smoothAnimations = loaded.smoothAnimations;
    this.computePreference = loaded.computePreference;

    this.waveletReassigned2d = loaded.waveletReassigned2d;
    this.stftReassigned2d = loaded.stftReassigned2d;
    this.preferStereoPan = loaded.channelMode === "stereo_pan";
    this.lastStftBase = loaded.transformMode === "stft" ? "stft" : "multires";
    this.windowSizeCustomized = false;

    const nextStft = buildStftConfig(loaded, options);
    this.stft = nextStft;
    return nextStft;
  }

  /** Atomically resets all persisted preferences and STFT defaults back to factory values. */
  resetAll(options?: PrefsResetOptions): SpectrogramConfig {
    return this.applyLoadedPrefs(
      {
        ...DEFAULT_PREFS,
        collapsedPanels: { ...DEFAULT_COLLAPSED_PANELS },
      },
      options,
    );
  }

  /** Produces a plain serializable snapshot for `savePrefs()` (reads all reactive pref fields). */
  snapshot(inspectorAutoHidden = false): PersistedPrefs {
    return {
      colormap: this.colormap,
      floorDb: this.floorDb,
      ceilingDb: this.ceilingDb,
      gamma: this.gamma,
      freqScale: this.freqScale,
      showGrid: this.showGrid,
      showHarmonics: this.showHarmonics,
      harmonicSnap: this.harmonicSnap,
      showOverview: this.showOverview,
      overviewMode: this.overviewMode,
      showOverviewClips: this.showOverviewClips,
      waveYAxisUnit: this.waveYAxisUnit,
      showSlice: this.showSlice,
      showInspector: this.showInspector || inspectorAutoHidden,
      collapsedPanels: { ...this.collapsedPanels },
      showEnvelope: this.showEnvelope,
      showSlicePeak: this.showSlicePeak,
      showSliceAvg: this.showSliceAvg,
      showSliceSide: this.showSliceSide,
      showSliceLeft: this.showSliceLeft,
      showSliceRight: this.showSliceRight,
      showSlicePeakPin: this.showSlicePeakPin,
      slicePeakPinCount: this.slicePeakPinCount,
      sliceLiveMode: this.sliceLiveMode,
      sliceViewMode: this.sliceViewMode,
      nebulaColorMode: this.nebulaColorMode,
      nebulaDecay: this.nebulaDecay,
      nebulaShowHalo: this.nebulaShowHalo,
      sliceTilt: this.sliceTilt,
      volumePct: this.volumePct,
      volumeUnit: this.volumeUnit,
      clickAutoPlay: this.clickAutoPlay,
      bandpassSlopeDb: this.bandpassSlopeDb,
      meterFollowChannel: this.meterFollowChannel,
      meterRangeDb: this.meterRangeDb,
      loopEnabled: this.loopEnabled,
      followEnabled: this.followEnabled,
      followMode: this.followMode,
      followLockRatio: this.followLockRatio,
      smoothAnimations: this.smoothAnimations,
      computePreference: this.computePreference,
      channelMode: this.stft.channelMode,
      transformMode: this.stft.transformMode,
      adaptiveWindow: Boolean(this.stft.adaptiveWindow),
      adaptiveBias: this.stft.adaptiveBias ?? "balanced",
      waveletReassigned2d: this.waveletReassigned2d,
      stftReassigned2d: this.stftReassigned2d,
      windowFn: this.stft.windowFn,
      kaiserBeta: this.stft.kaiserBeta ?? 8.6,
      zeroPadFactor: this.stft.zeroPadFactor,
      overlapRatio: this.stft.overlapRatio,
      waveletQ: this.stft.waveletQ ?? 24,
      waveletBinsPerOctave: this.stft.waveletBinsPerOctave ?? 72,
      waveletVqtGamma: this.stft.waveletVqtGamma ?? 12,
    };
  }

  /** Returns the current slice envelope curve visibility flags for `renderer.updateParams()`. */
  sliceCurvesParams(): Pick<
    ToneMapParams,
    "showEnvelope" | "showSlicePeak" | "showSliceAvg" | "showSliceSide" | "showSliceLeft" | "showSliceRight"
  > {
    return {
      showEnvelope: this.showEnvelope,
      showSlicePeak: this.showSlicePeak,
      showSliceAvg: this.showSliceAvg,
      showSliceSide: this.showSliceSide,
      showSliceLeft: this.showSliceLeft,
      showSliceRight: this.showSliceRight,
    };
  }

  /** Builds the full `ToneMapParams` sync payload for initial mount or settings reset. */
  toRendererParams(isMonoDoc: boolean): Partial<ToneMapParams> {
    return {
      colormap: this.colormap,
      floorDb: this.floorDb,
      ceilingDb: this.ceilingDb,
      gamma: this.gamma,
      freqScale: this.freqScale,
      showGrid: this.showGrid,
      showHarmonics: this.showHarmonics,
      harmonicSnap: this.harmonicSnap,
      ...this.sliceCurvesParams(),
      showSlicePeakPin: this.showSlicePeakPin,
      slicePeakPinCount: this.slicePeakPinCount,
      showSliceCorrStrip: true,
      showSliceSelAvg: true,
      sliceLiveMode: this.sliceLiveMode,
      sliceViewMode: isMonoDoc ? "rta" : this.sliceViewMode,
      nebulaColorMode: this.nebulaColorMode,
      nebulaDecay: this.nebulaDecay,
      nebulaShowHalo: this.nebulaShowHalo,
      sliceTilt: this.sliceTilt,
      overviewMode: this.overviewMode,
      showOverviewClips: this.showOverviewClips,
      waveYAxisUnit: this.waveYAxisUnit,
      channelMode: this.stft.channelMode,
      stereoPanMode: this.stft.channelMode === "stereo_pan",
    };
  }

  togglePanelCollapse(id: PanelSectionId): void {
    this.collapsedPanels = { ...this.collapsedPanels, [id]: !this.collapsedPanels[id] };
  }

  /**
   * Merges a partial STFT/Wavelet config patch while preserving per-family 2D reassignment
   * preferences, clamping zero-padding, and updating `lastStftBase`.
   */
  applyStftPatch(patch: Partial<SpectrogramConfig>): {
    stft: SpectrogramConfig;
    switchedToLogScale: boolean;
  } {
    const prevMode = this.stft.transformMode;
    const prevIsWavelet = prevMode === "wavelet" || prevMode === "reassigned";
    if (patch.windowSize !== undefined) {
      this.windowSizeCustomized = true;
    }
    const merged: SpectrogramConfig = { ...this.stft, ...patch };
    const nextIsWavelet = merged.transformMode === "wavelet" || merged.transformMode === "reassigned";
    if (prevIsWavelet !== nextIsWavelet) {
      // Restore each transform family's independent 2D reassignment preference
      if (nextIsWavelet) {
        merged.reassigned2d = this.waveletReassigned2d;
        merged.transformMode = this.waveletReassigned2d ? "reassigned" : "wavelet";
      } else {
        merged.reassigned2d = this.stftReassigned2d;
      }
    } else if (nextIsWavelet) {
      this.waveletReassigned2d =
        patch.reassigned2d !== undefined
          ? Boolean(patch.reassigned2d)
          : merged.transformMode === "reassigned";
      merged.reassigned2d = this.waveletReassigned2d;
      merged.transformMode = this.waveletReassigned2d ? "reassigned" : "wavelet";
    } else if (patch.reassigned2d !== undefined) {
      this.stftReassigned2d = Boolean(patch.reassigned2d);
    }
    if (!merged.adaptiveWindow) {
      merged.zeroPadFactor = clampZeroPadForWindow(merged.windowSize, merged.zeroPadFactor);
    }
    this.stft = merged;
    if (merged.transformMode === "stft" || merged.transformMode === "multires") {
      this.lastStftBase = merged.transformMode;
    }
    // Auto-switch from Linear to Log when entering Wavelet / Synchrosqueezed mode
    let switchedToLogScale = false;
    if (
      (patch.transformMode === "wavelet" || patch.transformMode === "reassigned") &&
      prevMode !== patch.transformMode &&
      this.freqScale === "linear"
    ) {
      this.freqScale = "log";
      switchedToLogScale = true;
    }
    return { stft: merged, switchedToLogScale };
  }
}

export const prefs = new PrefsStore();
