<script lang="ts">
  import type { CollapsedPanels, PanelSectionId } from "../bridge/prefs";
  import {
    type AudioDocumentMeta,
    type AudioMetrics,
    type ChannelMode,
    type ColormapId,
    type SpectrogramConfig,
    type StereoScopeFrame,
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
    soloBox: SelectionBox | null;
    getSampleTime: () => number;
    fetchScope: (docId: string, timeSec: number, signal?: AbortSignal) => Promise<StereoScopeFrame | null>;
    onToneChange: (patch: Partial<{ colormap: ColormapId; floorDb: number; ceilingDb: number; gamma: number }>) => void;
    onResetTone: () => void;
    onStftChange: (patch: Partial<SpectrogramConfig>) => void;
    onToggleOverviewClips: () => void;
    onTogglePanelCollapse: (id: PanelSectionId) => void;
    onJumpClip: (delta: -1 | 1) => void;
    onVolumeChange: (pct: number) => void;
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
    soloBox,
    getSampleTime,
    fetchScope,
    onToneChange,
    onResetTone,
    onStftChange,
    onToggleOverviewClips,
    onTogglePanelCollapse,
    onJumpClip,
    onVolumeChange,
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

  const kbdCls =
    "px-1.5 py-0.5 rounded border border-slate-400/30 bg-elevated text-slate-100 font-mono text-[11.5px]";
</script>

<aside class="w-74 shrink-0 overflow-y-auto bg-surface border-l border-slate-400/15 px-3.5 py-3 pb-6 scroller" aria-label="Analysis settings">
  <!-- Audio Info card -->
  <section class={`border-b border-slate-400/15 ${collapsedPanels.audioInfo ? "pb-2.5 mb-2.5" : "pb-3 mb-3.5"}`}>
    <div class={collapsedPanels.audioInfo ? "" : "mb-1.5"}>
      <SectionHeader
        title={i18n.t("sec.audioInfo")}
        collapsed={collapsedPanels.audioInfo}
        onToggle={() => onTogglePanelCollapse("audioInfo")}
      />
    </div>
    {#if !collapsedPanels.audioInfo}
      <div class="text-[12.5px] font-medium text-slate-100 break-all leading-snug" title={doc?.filePath ?? ""}>
        {docFileName}
      </div>
      {#if doc}
        <div class="flex flex-wrap gap-1.5 mt-1.5 text-[11px] font-mono text-slate-300">
          <span class="px-1.5 py-0.5 rounded bg-elevated border border-slate-400/15">{doc.codec.toUpperCase()}</span>
          <span class="px-1.5 py-0.5 rounded bg-elevated border border-slate-400/15">{(doc.sampleRate / 1000).toFixed(1)} kHz</span>
          <span class="px-1.5 py-0.5 rounded bg-elevated border border-slate-400/15">{doc.channels}ch</span>
          {#if doc.bitDepth > 0}
            <span class="px-1.5 py-0.5 rounded bg-elevated border border-slate-400/15">{doc.bitDepth}-bit</span>
          {/if}
          {#if doc.bitrate > 0}
            <span class="px-1.5 py-0.5 rounded bg-elevated border border-slate-400/15">{Math.round(doc.bitrate / 1000)} kbps</span>
          {/if}
          <span class="px-1.5 py-0.5 rounded bg-elevated border border-slate-400/15">{formatTimeSec(doc.durationSec)}</span>
        </div>
      {/if}
    {/if}
  </section>

  <!-- Channel Mode directly above Phase Scope -->
  <section class={`border-b border-slate-400/15 ${collapsedPanels.channel ? "pb-2.5 mb-2.5" : "pb-3.5 mb-3.5"}`}>
    <div class={collapsedPanels.channel ? "" : "mb-2"}>
      <SectionHeader
        title={i18n.t("lbl.channel")}
        collapsed={collapsedPanels.channel}
        onToggle={() => onTogglePanelCollapse("channel")}
      />
    </div>
    {#if !collapsedPanels.channel}
      <div class="grid grid-cols-3 gap-1 p-1 rounded-lg bg-[#0d1119] border border-slate-400/15" role="group" aria-label={i18n.t("lbl.channel")}>
        {#each [
          { id: "mono_mix" as ChannelMode, shortKey: "opt.ch.short.mono" as const, tipKey: "opt.ch.mono" as const },
          { id: "stereo_pan" as ChannelMode, shortKey: "opt.ch.short.stereoPan" as const, tipKey: "opt.ch.stereoPan" as const },
          { id: "mid" as ChannelMode, shortKey: "opt.ch.short.mid" as const, tipKey: "opt.ch.mid" as const },
          { id: "side" as ChannelMode, shortKey: "opt.ch.short.side" as const, tipKey: "opt.ch.side" as const },
          { id: "left" as ChannelMode, shortKey: "opt.ch.short.left" as const, tipKey: "opt.ch.left" as const },
          { id: "right" as ChannelMode, shortKey: "opt.ch.short.right" as const, tipKey: "opt.ch.right" as const },
        ] as ch (ch.id)}
          <button
            type="button"
            class={`min-w-0 truncate py-1 px-1.5 rounded-md text-[12px] font-medium cursor-pointer transition-colors ${
              stft.channelMode === ch.id
                ? ch.id === "side"
                  ? "bg-red-500/20 border border-red-400/70 text-red-100"
                  : ch.id === "stereo_pan"
                    ? "bg-cyan-500/20 border border-cyan-400/70 text-cyan-100"
                    : "bg-amber-500/25 border border-amber-500/70 text-amber-100"
                : "border border-transparent text-slate-400 hover:text-slate-100 hover:bg-hover/60"
            }`}
            aria-pressed={stft.channelMode === ch.id}
            title={i18n.t(ch.tipKey)}
            onclick={() => onStftChange({ channelMode: ch.id })}
          >
            {i18n.t(ch.shortKey)}
          </button>
        {/each}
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
  <section class={`border-b border-slate-400/15 ${collapsedPanels.playback ? "pb-2.5 mb-2.5" : "pb-3.5 mb-3.5"}`}>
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
          <output class="text-[12.5px] font-mono text-slate-100" for="rng-vol">{volumePct}%</output>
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
      <div class={`text-xs px-2.5 py-2 rounded-md border leading-relaxed ${soloBox ? "text-sky-300 border-sky-400/45 bg-sky-400/10" : "text-slate-400 border-slate-400/15 bg-elevated"}`}>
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
        <li class="flex justify-between items-center"><kbd class={kbdCls}>1 / 2 / 3</kbd><span>{i18n.t("sc.scale")}</span></li>
        <li class="flex justify-between items-center"><kbd class={kbdCls}>T</kbd><span>{i18n.t("sc.transform")}</span></li>
        <li class="flex justify-between items-center"><kbd class={kbdCls}>H</kbd><span>{i18n.t("sc.harmonics")}</span></li>
        <li class="flex justify-between items-center"><kbd class={kbdCls}>R</kbd><span>{i18n.t("sc.loop")}</span></li>
        <li class="flex justify-between items-center"><kbd class={kbdCls}>Esc</kbd><span>{i18n.t("sc.esc")}</span></li>
        <li class="flex justify-between items-center"><kbd class={kbdCls}>Wheel</kbd><span>{i18n.t("sc.wheel")}</span></li>
        <li class="flex justify-between items-center"><kbd class={kbdCls}>Ctrl+Wheel / ↑↓</kbd><span>{i18n.t("sc.ctrlWheel")}</span></li>
        <li class="flex justify-between items-center"><kbd class={kbdCls}>Drag</kbd><span>{i18n.t("sc.drag")}</span></li>
        <li class="flex justify-between items-center"><kbd class={kbdCls}>Shift+Drag</kbd><span>{i18n.t("sc.shiftDrag")}</span></li>
        <li class="flex justify-between items-center"><kbd class={kbdCls}>Ctrl+Drag</kbd><span>{i18n.t("sc.ctrlDrag")}</span></li>
        <li class="flex justify-between items-center"><kbd class={kbdCls}>Alt+Drag</kbd><span>{i18n.t("sc.altDrag")}</span></li>
        <li class="flex justify-between items-center"><kbd class={kbdCls}>Click</kbd><span>{i18n.t("sc.click")}</span></li>
        <li class="flex justify-between items-center"><kbd class={kbdCls}>Dbl-Click</kbd><span>{i18n.t("sc.dblClick")}</span></li>
      </ul>
    {/if}
  </section>
</aside>
