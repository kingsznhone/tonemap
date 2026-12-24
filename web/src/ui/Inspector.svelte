<script lang="ts">
  import type { CollapsedPanels, PanelSectionId } from "../bridge/prefs";
  import type {
    AudioDocumentMeta,
    AudioMetrics,
    BandpassSlopeDb,
    ColormapId,
    SelectionMetrics,
    SpectrogramConfig,
    StereoScopeFrame,
    VolumeUnit,
  } from "../bridge/protocol";
  import type { FollowMode, SelectionBox } from "../renderer/spectrogram_renderer";
  import AudioHealthCard from "./cards/AudioHealthCard.svelte";
  import AudioInfoCard from "./cards/AudioInfoCard.svelte";
  import ChannelMonitorCard from "./cards/ChannelMonitorCard.svelte";
  import PlaybackCard from "./cards/PlaybackCard.svelte";
  import StftConfigCard from "./cards/StftConfigCard.svelte";
  import ToneMappingCard from "./cards/ToneMappingCard.svelte";
  import Vectorscope, { type ScopeBandpassFilter } from "./cards/Vectorscope.svelte";
  import type { ChannelMonitorTarget } from "./shortcuts";

  interface Props {
    doc: AudioDocumentMeta | null;
    hasDoc: boolean;
    docId: string | null;
    sampleRate: number;
    activeWindowSize: number;
    playing: boolean;
    colormap: ColormapId;
    floorDb: number;
    ceilingDb: number;
    gamma: number;
    stft: SpectrogramConfig;
    lastStftBase: "stft" | "multires";
    metrics: AudioMetrics | null;
    selectionMetrics: SelectionMetrics | null;
    selectionAnalyzing: boolean;
    decodeProgress: number | null;
    clipIdx: number;
    showOverviewClips: boolean;
    collapsedPanels: CollapsedPanels;
    volumePct: number;
    volumeUnit: VolumeUnit;
    clickAutoPlay: boolean;
    followMode: FollowMode;
    followLockRatio: number;
    bandpassSlopeDb: BandpassSlopeDb;
    soloBox: SelectionBox | null;
    getSampleTime: () => number;
    fetchScope: (
      docId: string,
      timeSec: number,
      signal?: AbortSignal,
      bandpass?: ScopeBandpassFilter | null,
    ) => Promise<StereoScopeFrame | null>;
    onToneChange: (
      patch: Partial<{ colormap: ColormapId; floorDb: number; ceilingDb: number; gamma: number }>,
    ) => void;
    onResetTone: () => void;
    onStftChange: (patch: Partial<SpectrogramConfig>) => void;
    onSelectChannelMonitor: (mode: ChannelMonitorTarget) => void;
    onToggleOverviewClips: () => void;
    onTogglePanelCollapse: (id: PanelSectionId) => void;
    onJumpClip: (delta: -1 | 1) => void;
    onVolumeChange: (pct: number) => void;
    onTrimVolume?: (pct: number) => void;
    onToggleVolumeUnit: () => void;
    onToggleClickAutoPlay: () => void;
    onSetFollowMode: (mode: FollowMode) => void;
    onSetFollowLockRatio: (ratio: number) => void;
    onSetBandpassSlope: (slope: BandpassSlopeDb) => void;
    onExitSolo: () => void;
  }

  let {
    doc,
    hasDoc,
    docId,
    sampleRate,
    activeWindowSize,
    playing,
    colormap,
    floorDb,
    ceilingDb,
    gamma,
    stft,
    lastStftBase,
    metrics,
    selectionMetrics,
    selectionAnalyzing,
    decodeProgress,
    clipIdx,
    showOverviewClips,
    collapsedPanels,
    volumePct,
    volumeUnit,
    clickAutoPlay,
    followMode,
    followLockRatio,
    bandpassSlopeDb,
    soloBox,
    getSampleTime,
    fetchScope,
    onToneChange,
    onResetTone,
    onStftChange,
    onSelectChannelMonitor,
    onToggleOverviewClips,
    onTogglePanelCollapse,
    onJumpClip,
    onVolumeChange,
    onTrimVolume,
    onToggleVolumeUnit,
    onToggleClickAutoPlay,
    onSetFollowMode,
    onSetFollowLockRatio,
    onSetBandpassSlope,
    onExitSolo,
  }: Props = $props();

  const isMonoDoc = $derived(Boolean(doc && doc.channels <= 1));
  const scopeBandpassFilter = $derived<ScopeBandpassFilter | null>(
    soloBox && soloBox.hasFreqBand
      ? { lowHz: soloBox.f0, highHz: soloBox.f1, slopeDb: bandpassSlopeDb }
      : null,
  );
</script>

<aside
  class="w-74 shrink-0 overflow-y-auto bg-surface border-l border-slate-400/15 px-3.5 py-3 pb-6 scroller"
  aria-label="Analysis settings"
>
  <AudioInfoCard
    {doc}
    collapsed={collapsedPanels.audioInfo}
    onToggleCollapse={() => onTogglePanelCollapse("audioInfo")}
  />

  <ChannelMonitorCard
    {isMonoDoc}
    channelMode={stft.channelMode}
    collapsed={collapsedPanels.channel}
    onToggleCollapse={() => onTogglePanelCollapse("channel")}
    {onSelectChannelMonitor}
  />

  <Vectorscope
    {docId}
    {playing}
    collapsed={collapsedPanels.vectorscope}
    bandpassFilter={scopeBandpassFilter}
    onToggleCollapse={() => onTogglePanelCollapse("vectorscope")}
    {getSampleTime}
    {fetchScope}
  />

  <AudioHealthCard
    {hasDoc}
    {sampleRate}
    isFloatPcm={Boolean(doc?.isFloatPcm)}
    {metrics}
    {selectionMetrics}
    {selectionAnalyzing}
    {soloBox}
    {decodeProgress}
    {clipIdx}
    {showOverviewClips}
    collapsed={collapsedPanels.health}
    onToggleCollapse={() => onTogglePanelCollapse("health")}
    {onToggleOverviewClips}
    {onJumpClip}
    {onExitSolo}
  />

  <PlaybackCard
    collapsed={collapsedPanels.playback}
    {volumePct}
    {volumeUnit}
    isFloatPcm={Boolean(doc?.isFloatPcm)}
    {metrics}
    {selectionMetrics}
    {clickAutoPlay}
    {followMode}
    {followLockRatio}
    {bandpassSlopeDb}
    {soloBox}
    onToggleCollapse={() => onTogglePanelCollapse("playback")}
    {onVolumeChange}
    onTrimVolume={onTrimVolume ?? onVolumeChange}
    {onToggleVolumeUnit}
    {onToggleClickAutoPlay}
    {onSetFollowMode}
    {onSetFollowLockRatio}
    {onSetBandpassSlope}
    {onExitSolo}
  />

  <ToneMappingCard
    {colormap}
    {floorDb}
    {ceilingDb}
    {gamma}
    collapsed={collapsedPanels.tonemap}
    onToggleCollapse={() => onTogglePanelCollapse("tonemap")}
    onChange={onToneChange}
    onReset={onResetTone}
  />

  <StftConfigCard
    {stft}
    {lastStftBase}
    {sampleRate}
    {activeWindowSize}
    collapsed={collapsedPanels.engine}
    onToggleCollapse={() => onTogglePanelCollapse("engine")}
    onChange={onStftChange}
  />
</aside>
