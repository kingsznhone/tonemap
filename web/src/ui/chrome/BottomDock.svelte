<script lang="ts">
  import type { ChannelMode, MeterRangeDb, StereoRtaFrame } from "../../bridge/protocol";
  import { i18n } from "../../i18n/i18n.svelte";
  import type { SliceLiveMode, SliceTilt } from "../../renderer/spectrogram_renderer";
  import LevelMeter from "./LevelMeter.svelte";

  interface Props {
    hasDoc: boolean;
    docId: string | null;
    channels: number;
    channelMode: ChannelMode;
    followChannel: boolean;
    rangeDb: MeterRangeDb;
    playing: boolean;
    showSlice: boolean;
    isStereoDoc: boolean;
    hasSideSpectrum: boolean;
    hasLrSpectrum: boolean;
    sliceLiveMode: SliceLiveMode;
    showEnvelope: boolean;
    showSlicePeak: boolean;
    showSliceAvg: boolean;
    showSliceSide: boolean;
    showSliceLeft: boolean;
    showSliceRight: boolean;
    sliceTilt: SliceTilt;
    sliceFrozen: boolean;
    getSampleTime: () => number;
    fetchRta: (docId: string, timeSec: number, signal?: AbortSignal) => Promise<StereoRtaFrame | null>;
    onToggleFollowChannel: () => void;
    onSetRangeDb: (range: MeterRangeDb) => void;
    onCycleSliceTilt: () => void;
    onToggleSliceFreeze: () => void;
    onSliceContextMenu: (clientX: number, clientY: number) => void;
  }

  let {
    hasDoc,
    docId,
    channels,
    channelMode,
    followChannel,
    rangeDb,
    playing,
    showSlice,
    isStereoDoc,
    hasSideSpectrum,
    hasLrSpectrum,
    sliceLiveMode,
    showEnvelope,
    showSlicePeak,
    showSliceAvg,
    showSliceSide,
    showSliceLeft,
    showSliceRight,
    sliceTilt,
    sliceFrozen,
    getSampleTime,
    fetchRta,
    onToggleFollowChannel,
    onSetRangeDb,
    onCycleSliceTilt,
    onToggleSliceFreeze,
    onSliceContextMenu,
  }: Props = $props();
</script>

<!-- Bottom dock row: [1] Horizontal Mono/Stereo Level Meter | [2] 2D Slice Legend & Controls -->
<div class="flex h-10 bg-[#090c13] border-t border-slate-400/15 shrink-0">
  <LevelMeter
    {docId}
    {channels}
    {channelMode}
    {followChannel}
    {rangeDb}
    {playing}
    {getSampleTime}
    {fetchRta}
    {onToggleFollowChannel}
    {onSetRangeDb}
  />
  {#if showSlice}
    <div
      role="region"
      aria-label={i18n.t("slice.title")}
      class="w-56 shrink-0 flex items-center justify-between gap-1 px-2 bg-[#0b0e15] border-l border-slate-400/15 text-[11px] text-slate-400"
      oncontextmenu={(ev) => {
        ev.preventDefault();
        ev.stopPropagation();
        onSliceContextMenu(ev.clientX, ev.clientY);
      }}
    >
      <span class="inline-flex items-center gap-1.5 shrink-0">
        {#if isStereoDoc && sliceLiveMode === "lr"}
          <span class="inline-flex items-center gap-0.5" title="L / R">
            <span class="w-1.5 h-1.5 rounded-full bg-sky-400 inline-block"></span>
            <span class="w-1.5 h-1.5 rounded-full bg-pink-400 inline-block"></span>
          </span>
        {:else if isStereoDoc && sliceLiveMode === "ms"}
          <span class="inline-flex items-center gap-0.5" title="M / S">
            <span class="w-1.5 h-1.5 rounded-full bg-emerald-400 inline-block"></span>
            <span class="w-1.5 h-1.5 rounded-full bg-red-400 inline-block"></span>
          </span>
        {:else}
          <span class="w-1.5 h-1.5 rounded-full bg-slate-50 inline-block" title={i18n.t("slice.live")}></span>
        {/if}
        <span
          class={`w-1.5 h-1.5 rounded-full bg-amber-500 inline-block transition-opacity ${showEnvelope && showSlicePeak ? "" : "opacity-25"}`}
          title={i18n.t("slice.peak")}
        ></span>
        <span
          class={`w-1.5 h-1.5 rounded-full bg-emerald-400 inline-block transition-opacity ${showEnvelope && showSliceAvg ? "" : "opacity-25"}`}
          title={hasSideSpectrum ? "Mid (L+R)" : i18n.t("slice.avg")}
        ></span>
        {#if hasSideSpectrum}
          <span
            class={`w-1.5 h-1.5 rounded-full bg-red-400 inline-block transition-opacity ${showEnvelope && showSliceSide ? "" : "opacity-25"}`}
            title={`${i18n.t("slice.side")} (L−R)`}
          ></span>
        {/if}
        {#if hasLrSpectrum && showEnvelope && showSliceLeft}
          <span class="w-1.5 h-1.5 rounded-full bg-sky-400 inline-block" title={i18n.t("slice.left")}></span>
        {/if}
        {#if hasLrSpectrum && showEnvelope && showSliceRight}
          <span class="w-1.5 h-1.5 rounded-full bg-pink-400 inline-block" title={i18n.t("slice.right")}
          ></span>
        {/if}
        <span class="text-slate-300 font-medium">{i18n.t("slice.title")}</span>
      </span>
      <span class="inline-flex items-center gap-1 shrink-0">
        <button
          type="button"
          class={`w-10.5 py-0.5 rounded border text-[10.5px] font-mono text-center cursor-pointer transition-colors ${
            sliceTilt > 0
              ? "border-violet-400/60 bg-violet-500/20 text-violet-200"
              : "border-slate-400/20 bg-elevated text-slate-400 hover:text-slate-100"
          }`}
          title={i18n.t("slice.tilt.tip")}
          onclick={onCycleSliceTilt}
        >
          {sliceTilt > 0 ? `+${sliceTilt}` : "0 dB"}
        </button>
        <button
          type="button"
          class={`w-12.5 py-0.5 rounded border text-[10.5px] font-medium text-center truncate cursor-pointer transition-colors disabled:opacity-40 disabled:cursor-not-allowed ${
            sliceFrozen
              ? "border-fuchsia-400/70 bg-fuchsia-500/20 text-fuchsia-200"
              : "border-slate-400/20 bg-elevated text-slate-300 hover:text-white"
          }`}
          disabled={!hasDoc && !sliceFrozen}
          aria-pressed={sliceFrozen}
          title={i18n.t("slice.freeze.tip")}
          onclick={onToggleSliceFreeze}
        >
          {sliceFrozen ? i18n.t("slice.frozen") : i18n.t("slice.freeze")}
        </button>
      </span>
    </div>
  {/if}
</div>
