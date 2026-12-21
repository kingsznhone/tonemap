<script lang="ts">
  import type { CollapsedPanels, PanelSectionId } from "../bridge/prefs";
  import {
    type AudioDocumentMeta,
    type AudioMetrics,
    type BandpassSlopeDb,
    type ColormapId,
    type SpectrogramConfig,
    type StereoScopeFrame,
    type VolumeUnit,
    formatFreqHz,
    formatTimeSec,
  } from "../bridge/protocol";
  import { i18n } from "../i18n/i18n.svelte";
  import type { SelectionBox } from "../renderer/spectrogram_renderer";
  import AudioHealthCard from "./AudioHealthCard.svelte";
  import SectionHeader from "./SectionHeader.svelte";
  import StftConfigCard from "./StftConfigCard.svelte";
  import ToneMappingCard from "./ToneMappingCard.svelte";
  import Vectorscope from "./Vectorscope.svelte";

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
    metrics: AudioMetrics | null;
    decodeProgress: number | null;
    clipIdx: number;
    showOverviewClips: boolean;
    collapsedPanels: CollapsedPanels;
    volumePct: number;
    volumeUnit: VolumeUnit;
    bandpassSlopeDb: BandpassSlopeDb;
    soloBox: SelectionBox | null;
    getSampleTime: () => number;
    fetchScope: (docId: string, timeSec: number, signal?: AbortSignal) => Promise<StereoScopeFrame | null>;
    onToneChange: (
      patch: Partial<{ colormap: ColormapId; floorDb: number; ceilingDb: number; gamma: number }>,
    ) => void;
    onResetTone: () => void;
    onStftChange: (patch: Partial<SpectrogramConfig>) => void;
    onSelectChannelMonitor: (mode: "mono_mix" | "left" | "right" | "mid" | "side") => void;
    onToggleOverviewClips: () => void;
    onTogglePanelCollapse: (id: PanelSectionId) => void;
    onJumpClip: (delta: -1 | 1) => void;
    onVolumeChange: (pct: number) => void;
    onToggleVolumeUnit: () => void;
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
    metrics,
    decodeProgress,
    clipIdx,
    showOverviewClips,
    collapsedPanels,
    volumePct,
    volumeUnit,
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
    onToggleVolumeUnit,
    onSetBandpassSlope,
    onExitSolo,
  }: Props = $props();

  const docFileName = $derived(
    doc ? (doc.filePath.split(/[\\/]/).pop() ?? doc.filePath) : i18n.t("file.none"),
  );

  const soloLabel = $derived(
    soloBox
      ? soloBox.hasFreqBand
        ? i18n.t("status.bandpassActive", {
            f0: formatFreqHz(soloBox.f0),
            f1: formatFreqHz(soloBox.f1),
            t0: formatTimeSec(soloBox.t0, true),
            t1: formatTimeSec(soloBox.t1, true),
          })
        : i18n.t("status.timeSelectActive", {
            t0: formatTimeSec(soloBox.t0, true),
            t1: formatTimeSec(soloBox.t1, true),
          })
      : i18n.t("bandpass.hint"),
  );

  const isMonoDoc = $derived(Boolean(doc && doc.channels <= 1));
  const isMixActive = $derived(stft.channelMode === "mono_mix" || stft.channelMode === "stereo_pan");
  const channelBadgeText = $derived(
    isMonoDoc
      ? "Mono"
      : stft.channelMode === "left"
        ? "L → L+R"
        : stft.channelMode === "right"
          ? "R → L+R"
          : stft.channelMode === "mid"
            ? "Mid (M)"
            : stft.channelMode === "side"
              ? "Side (S)"
              : "L / R",
  );
  const channelBadgeCls = $derived(
    isMonoDoc
      ? "border-slate-400/20 bg-elevated text-slate-400"
      : stft.channelMode === "left"
        ? "border-sky-400/50 bg-sky-500/15 text-sky-200"
        : stft.channelMode === "right"
          ? "border-pink-400/50 bg-pink-500/15 text-pink-200"
          : stft.channelMode === "mid"
            ? "border-emerald-400/50 bg-emerald-500/15 text-emerald-200"
            : stft.channelMode === "side"
              ? "border-red-400/55 bg-red-500/15 text-red-200"
              : "border-amber-500/50 bg-amber-500/15 text-amber-200",
  );

  const SLOPE_OPTIONS: readonly BandpassSlopeDb[] = [12, 24, 48];
  const volumeLabel = $derived.by(() => {
    if (volumeUnit === "pct") return `${volumePct}%`;
    if (volumePct <= 0) return "-∞ dB";
    const db = 20 * Math.log10(volumePct / 100);
    return `${db >= 0 ? "+" : ""}${db.toFixed(1)} dB`;
  });

  const kbdCls =
    "px-1.5 py-0.5 rounded border border-slate-400/30 bg-elevated text-slate-100 font-mono text-[11.5px]";
</script>

<aside
  class="w-74 shrink-0 overflow-y-auto bg-surface border-l border-slate-400/15 px-3.5 py-3 pb-6 scroller"
  aria-label="Analysis settings"
>
  <!-- Audio Info card -->
  <section
    class={`border-b border-slate-400/15 ${collapsedPanels.audioInfo ? "pb-2.5 mb-2.5" : "pb-3 mb-3.5"}`}
  >
    <div class={collapsedPanels.audioInfo ? "" : "mb-1.5"}>
      <SectionHeader
        title={i18n.t("sec.audioInfo")}
        collapsed={collapsedPanels.audioInfo}
        onToggle={() => onTogglePanelCollapse("audioInfo")}
      />
    </div>
    {#if !collapsedPanels.audioInfo}
      <div
        class="text-[12.5px] font-medium text-slate-100 break-all leading-snug"
        title={doc?.filePath ?? ""}
      >
        {docFileName}
      </div>
      {#if doc}
        <div class="flex flex-wrap gap-1.5 mt-1.5 text-[11px] font-mono text-slate-300">
          <span class="px-1.5 py-0.5 rounded bg-elevated border border-slate-400/15">
            {doc.codec.toUpperCase()}
          </span>
          <span class="px-1.5 py-0.5 rounded bg-elevated border border-slate-400/15">
            {(doc.sampleRate / 1000).toFixed(1)} kHz
          </span>
          <span class="px-1.5 py-0.5 rounded bg-elevated border border-slate-400/15">{doc.channels}ch</span>
          {#if doc.bitDepth > 0}
            <span class="px-1.5 py-0.5 rounded bg-elevated border border-slate-400/15">
              {doc.bitDepth}-bit
            </span>
          {/if}
          {#if doc.bitrate > 0}
            <span class="px-1.5 py-0.5 rounded bg-elevated border border-slate-400/15">
              {Math.round(doc.bitrate / 1000)} kbps
            </span>
          {/if}
          <span class="px-1.5 py-0.5 rounded bg-elevated border border-slate-400/15">
            {formatTimeSec(doc.durationSec)}
          </span>
        </div>
      {/if}
    {/if}
  </section>

  <!-- Channel Analysis & Live Monitor Matrix (3-column spatial layout: L | Mid / Mix / Side | R) -->
  <section
    class={`border-b border-slate-400/15 ${collapsedPanels.channel ? "pb-2.5 mb-2.5" : "pb-3.5 mb-3.5"}`}
  >
    <div class={collapsedPanels.channel ? "" : "mb-2"}>
      <SectionHeader
        title={i18n.t("lbl.channel")}
        collapsed={collapsedPanels.channel}
        onToggle={() => onTogglePanelCollapse("channel")}
      >
        {#snippet badge()}
          <span
            class={`text-[10.5px] font-mono font-semibold px-1.5 py-0.5 rounded border ${channelBadgeCls}`}
          >
            {channelBadgeText}
          </span>
        {/snippet}
      </SectionHeader>
    </div>
    {#if !collapsedPanels.channel}
      <div
        class="grid grid-cols-[1fr_1.5fr_1fr] grid-rows-3 gap-1.5 p-1.5 rounded-lg bg-[#0a0e16] border border-slate-400/15"
        role="group"
        aria-label={i18n.t("lbl.channel")}
      >
        <!-- Left column: full-height L solo (center-panned L -> L+R) -->
        <button
          type="button"
          class={`col-start-1 row-start-1 row-span-3 min-w-0 flex flex-col items-center justify-center rounded-md border text-[13px] font-bold cursor-pointer transition-colors disabled:opacity-35 disabled:cursor-not-allowed ${
            !isMonoDoc && stft.channelMode === "left"
              ? "bg-sky-500/20 border-sky-400/75 text-sky-100 shadow-xs"
              : "bg-[#141a27] border-slate-400/18 text-slate-300 hover:text-sky-200 hover:border-sky-400/40 hover:bg-[#192132]"
          }`}
          disabled={isMonoDoc}
          aria-pressed={!isMonoDoc && stft.channelMode === "left"}
          title={`${i18n.t("opt.ch.left")} (A)`}
          onclick={() => onSelectChannelMonitor("left")}
        >
          <span>{i18n.t("opt.ch.short.left")}</span>
          <span class="text-[9.5px] font-mono font-normal opacity-40 leading-none mt-1">A</span>
        </button>

        <!-- Center top: Mid (M = (L+R)/2 -> L+R) -->
        <button
          type="button"
          class={`relative col-start-2 row-start-1 min-w-0 truncate py-1 px-4 rounded-md border text-[12px] font-medium cursor-pointer transition-colors disabled:opacity-35 disabled:cursor-not-allowed ${
            !isMonoDoc && stft.channelMode === "mid"
              ? "bg-emerald-500/20 border-emerald-400/75 text-emerald-100 shadow-xs"
              : "bg-[#141a27] border-slate-400/18 text-slate-300 hover:text-emerald-200 hover:border-emerald-400/40 hover:bg-[#192132]"
          }`}
          disabled={isMonoDoc}
          aria-pressed={!isMonoDoc && stft.channelMode === "mid"}
          title={`${i18n.t("opt.ch.mid")} (W)`}
          onclick={() => onSelectChannelMonitor("mid")}
        >
          {i18n.t("opt.ch.short.mid")}
          <span
            class="absolute right-1.5 top-1/2 -translate-y-1/2 text-[9.5px] font-mono font-normal opacity-35 pointer-events-none"
          >
            W
          </span>
        </button>

        <!-- Center middle: Stereo Mix (original L, R) -->
        <button
          type="button"
          class={`relative col-start-2 row-start-2 min-w-0 truncate py-1 px-4 rounded-md border text-[12px] font-medium cursor-pointer transition-colors ${
            isMixActive || isMonoDoc
              ? "bg-amber-500/25 border-amber-500/75 text-amber-100 shadow-xs"
              : "bg-[#141a27] border-slate-400/18 text-slate-300 hover:text-slate-100 hover:border-amber-400/40 hover:bg-[#192132]"
          }`}
          aria-pressed={isMixActive || isMonoDoc}
          title={`${i18n.t("opt.ch.mono")} (S)`}
          onclick={() => onSelectChannelMonitor("mono_mix")}
        >
          {i18n.t("opt.ch.short.mono")}
          <span
            class="absolute right-1.5 top-1/2 -translate-y-1/2 text-[9.5px] font-mono font-normal opacity-35 pointer-events-none"
          >
            S
          </span>
        </button>

        <!-- Center bottom: Side (S = (L-R)/2 -> L+R) -->
        <button
          type="button"
          class={`relative col-start-2 row-start-3 min-w-0 truncate py-1 px-4 rounded-md border text-[12px] font-medium cursor-pointer transition-colors disabled:opacity-35 disabled:cursor-not-allowed ${
            !isMonoDoc && stft.channelMode === "side"
              ? "bg-red-500/20 border-red-400/75 text-red-100 shadow-xs"
              : "bg-[#141a27] border-slate-400/18 text-slate-300 hover:text-red-200 hover:border-red-400/40 hover:bg-[#192132]"
          }`}
          disabled={isMonoDoc}
          aria-pressed={!isMonoDoc && stft.channelMode === "side"}
          title={`${i18n.t("opt.ch.side")} (X)`}
          onclick={() => onSelectChannelMonitor("side")}
        >
          {i18n.t("opt.ch.short.side")}
          <span
            class="absolute right-1.5 top-1/2 -translate-y-1/2 text-[9.5px] font-mono font-normal opacity-35 pointer-events-none"
          >
            X
          </span>
        </button>

        <!-- Right column: full-height R solo (center-panned R -> L+R) -->
        <button
          type="button"
          class={`col-start-3 row-start-1 row-span-3 min-w-0 flex flex-col items-center justify-center rounded-md border text-[13px] font-bold cursor-pointer transition-colors disabled:opacity-35 disabled:cursor-not-allowed ${
            !isMonoDoc && stft.channelMode === "right"
              ? "bg-pink-500/20 border-pink-400/75 text-pink-100 shadow-xs"
              : "bg-[#141a27] border-slate-400/18 text-slate-300 hover:text-pink-200 hover:border-pink-400/40 hover:bg-[#192132]"
          }`}
          disabled={isMonoDoc}
          aria-pressed={!isMonoDoc && stft.channelMode === "right"}
          title={`${i18n.t("opt.ch.right")} (D)`}
          onclick={() => onSelectChannelMonitor("right")}
        >
          <span>{i18n.t("opt.ch.short.right")}</span>
          <span class="text-[9.5px] font-mono font-normal opacity-40 leading-none mt-1">D</span>
        </button>
      </div>
    {/if}
  </section>

  <Vectorscope
    {docId}
    {playing}
    collapsed={collapsedPanels.vectorscope}
    onToggleCollapse={() => onTogglePanelCollapse("vectorscope")}
    {getSampleTime}
    {fetchScope}
  />
  <AudioHealthCard
    {hasDoc}
    {metrics}
    {decodeProgress}
    {clipIdx}
    {showOverviewClips}
    collapsed={collapsedPanels.health}
    onToggleCollapse={() => onTogglePanelCollapse("health")}
    {onToggleOverviewClips}
    {onJumpClip}
  />

  <!-- Playback & Solo -->
  <section
    class={`border-b border-slate-400/15 ${collapsedPanels.playback ? "pb-2.5 mb-2.5" : "pb-3.5 mb-3.5"}`}
  >
    <div class={collapsedPanels.playback ? "" : "mb-2.5"}>
      <SectionHeader
        title={i18n.t("sec.playback")}
        collapsed={collapsedPanels.playback}
        onToggle={() => onTogglePanelCollapse("playback")}
      />
    </div>
    {#if !collapsedPanels.playback}
      <div class="mb-2.5">
        <div class="flex justify-between items-baseline mb-1">
          <label class="text-[13px] text-slate-300" for="rng-vol">{i18n.t("lbl.volume")}</label>
          <button
            type="button"
            class="px-1.5 py-0.5 rounded border border-slate-400/20 bg-elevated text-[12px] font-mono text-slate-100 hover:border-sky-400/50 hover:text-sky-200 cursor-pointer transition-colors"
            title={i18n.t("lbl.volumeUnitTip")}
            onclick={onToggleVolumeUnit}
          >
            {volumeLabel}
          </button>
        </div>
        <input
          type="range"
          id="rng-vol"
          class="w-full cursor-pointer"
          min="0"
          max="150"
          step="1"
          value={volumePct}
          title={i18n.t("tip.dblClickReset")}
          oninput={(e) => onVolumeChange(Number((e.currentTarget as HTMLInputElement).value))}
          ondblclick={() => onVolumeChange(100)}
        />
      </div>
      <div class="mb-2.5">
        <div class="text-[12px] text-slate-400 mb-1">{i18n.t("lbl.bandpassSlope")}</div>
        <div
          class="grid grid-cols-3 gap-1 p-1 rounded-lg bg-[#0d1119] border border-slate-400/15"
          role="group"
          aria-label={i18n.t("lbl.bandpassSlope")}
        >
          {#each SLOPE_OPTIONS as s (s)}
            <button
              type="button"
              class={`py-1 rounded-md text-[11.5px] font-mono font-medium cursor-pointer transition-colors ${
                bandpassSlopeDb === s
                  ? "bg-sky-500/25 border border-sky-400/70 text-sky-100 shadow-xs"
                  : "border border-transparent text-slate-400 hover:text-slate-100 hover:bg-hover/60"
              }`}
              aria-pressed={bandpassSlopeDb === s}
              onclick={() => onSetBandpassSlope(s)}
            >
              {s} dB/oct
            </button>
          {/each}
        </div>
      </div>
      <div
        class={`text-xs px-2.5 py-2 rounded-md border leading-relaxed ${soloBox ? "text-sky-300 border-sky-400/45 bg-sky-400/10" : "text-slate-400 border-slate-400/15 bg-elevated"}`}
      >
        {soloLabel}
      </div>
      {#if soloBox}
        <button
          type="button"
          class="w-full mt-2 py-2 px-3 rounded-md border border-sky-400/50 bg-sky-400/15 text-sky-200 text-[13px] font-medium cursor-pointer hover:bg-sky-400/25 hover:text-white"
          onclick={onExitSolo}
        >
          {i18n.t("bandpass.exit")}
        </button>
      {/if}
    {/if}
  </section>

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
    {sampleRate}
    {activeWindowSize}
    collapsed={collapsedPanels.engine}
    onToggleCollapse={() => onTogglePanelCollapse("engine")}
    onChange={onStftChange}
  />

  <!-- Shortcuts -->
  <section>
    <div class={collapsedPanels.controls ? "" : "mb-2.5"}>
      <SectionHeader
        title={i18n.t("sec.controls")}
        collapsed={collapsedPanels.controls}
        onToggle={() => onTogglePanelCollapse("controls")}
      />
    </div>
    {#if !collapsedPanels.controls}
      <ul class="list-none m-0 p-0 grid gap-2 text-[12.5px] text-slate-400">
        <li class="flex justify-between items-center">
          <kbd class={kbdCls}>1 / 2 / 3</kbd><span>{i18n.t("sc.scale")}</span>
        </li>
        <li class="flex justify-between items-center">
          <kbd class={kbdCls}>T</kbd><span>{i18n.t("sc.transform")}</span>
        </li>
        <li class="flex justify-between items-center">
          <kbd class={kbdCls}>H</kbd><span>{i18n.t("sc.harmonics")}</span>
        </li>
        <li class="flex justify-between items-center">
          <kbd class={kbdCls}>Ctrl+H / Shift+H</kbd><span>{i18n.t("sc.harmonicSnapPin")}</span>
        </li>
        <li class="flex justify-between items-center">
          <kbd class={kbdCls}>R</kbd><span>{i18n.t("sc.loop")}</span>
        </li>
        <li class="flex justify-between items-center">
          <kbd class={kbdCls}>W A S D X</kbd><span>{i18n.t("sc.channel")}</span>
        </li>
        <li class="flex justify-between items-center">
          <kbd class={kbdCls}>← / →</kbd><span>{i18n.t("sc.panTime")}</span>
        </li>
        <li class="flex justify-between items-center">
          <kbd class={kbdCls}>Esc</kbd><span>{i18n.t("sc.esc")}</span>
        </li>
        <li class="flex justify-between items-center">
          <kbd class={kbdCls}>Wheel</kbd><span>{i18n.t("sc.wheel")}</span>
        </li>
        <li class="flex justify-between items-center">
          <kbd class={kbdCls}>Ctrl+Wheel / ↑↓</kbd><span>{i18n.t("sc.ctrlWheel")}</span>
        </li>
        <li class="flex justify-between items-center">
          <kbd class={kbdCls}>Drag</kbd><span>{i18n.t("sc.drag")}</span>
        </li>
        <li class="flex justify-between items-center">
          <kbd class={kbdCls}>Shift+Drag</kbd><span>{i18n.t("sc.shiftDrag")}</span>
        </li>
        <li class="flex justify-between items-center">
          <kbd class={kbdCls}>Ctrl+Drag</kbd><span>{i18n.t("sc.ctrlDrag")}</span>
        </li>
        <li class="flex justify-between items-center">
          <kbd class={kbdCls}>Alt+Drag</kbd><span>{i18n.t("sc.altDrag")}</span>
        </li>
        <li class="flex justify-between items-center">
          <kbd class={kbdCls}>Click</kbd><span>{i18n.t("sc.click")}</span>
        </li>
        <li class="flex justify-between items-center">
          <kbd class={kbdCls}>Dbl-Click</kbd><span>{i18n.t("sc.dblClick")}</span>
        </li>
      </ul>
    {/if}
  </section>
</aside>
