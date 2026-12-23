<script lang="ts">
  import type { ChannelMode, MeterRangeDb, StereoRtaFrame } from "../../bridge/protocol";
  import { i18n } from "../../i18n/i18n.svelte";
  import type { NebulaColorMode, SliceTilt, SliceViewMode } from "../../renderer/spectrogram_renderer";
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
    sliceViewMode: SliceViewMode;
    sliceTilt: SliceTilt;
    nebulaColorMode: NebulaColorMode;
    sliceFrozen: boolean;
    getSampleTime: () => number;
    fetchRta: (docId: string, timeSec: number, signal?: AbortSignal) => Promise<StereoRtaFrame | null>;
    onToggleFollowChannel: () => void;
    onSetRangeDb: (range: MeterRangeDb) => void;
    onToggleSliceViewMode: () => void;
    onCycleSliceTilt: () => void;
    onToggleNebulaColorMode: () => void;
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
    sliceViewMode,
    sliceTilt,
    nebulaColorMode,
    sliceFrozen,
    getSampleTime,
    fetchRta,
    onToggleFollowChannel,
    onSetRangeDb,
    onToggleSliceViewMode,
    onCycleSliceTilt,
    onToggleNebulaColorMode,
    onToggleSliceFreeze,
    onSliceContextMenu,
  }: Props = $props();

  let levelMeterRef: LevelMeter;

  export function pushPlaybackRtaFrame(frameDocId: string, frame: StereoRtaFrame): void {
    levelMeterRef?.pushPlaybackFrame(frameDocId, frame);
  }
</script>

<!-- Bottom dock row: [1] Horizontal Mono/Stereo Level Meter | [2] 2D Slice Legend & Controls -->
<div class="flex h-10 bg-[#090c13] border-t border-slate-400/15 shrink-0">
  <LevelMeter
    bind:this={levelMeterRef}
    {docId}
    {channels}
    {channelMode}
    {followChannel}
    {rangeDb}
    {playing}
    externalRtaDriven={showSlice}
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
      <button
        type="button"
        class={`inline-flex items-center gap-1.5 px-1.5 py-0.5 rounded border text-[10.5px] font-medium truncate min-w-0 transition-colors ${
          channels <= 1
            ? "border-slate-400/15 bg-elevated/70 text-slate-300 cursor-default"
            : sliceViewMode === "nebula"
              ? "border-fuchsia-400/55 bg-fuchsia-500/18 text-fuchsia-100 cursor-pointer"
              : "border-slate-400/20 bg-elevated text-slate-200 hover:text-white hover:border-slate-400/35 cursor-pointer"
        }`}
        disabled={channels <= 1}
        aria-pressed={channels > 1 && sliceViewMode === "nebula"}
        title={channels > 1 ? i18n.t("slice.viewMode.tip") : i18n.t("slice.title")}
        onclick={onToggleSliceViewMode}
      >
        <span
          class={`w-1.5 h-1.5 rounded-full shrink-0 ${
            sliceViewMode === "nebula"
              ? "bg-gradient-to-tr from-amber-400 via-cyan-400 to-fuchsia-400 shadow-[0_0_6px_rgba(232,121,249,0.7)]"
              : "bg-sky-400/80"
          }`}
          aria-hidden="true"
        ></span>
        <span class="truncate">
          {sliceViewMode === "nebula" ? i18n.t("slice.view.nebula") : i18n.t("slice.title")}
        </span>
      </button>
      <span class="inline-flex items-center gap-1 shrink-0">
        {#if sliceViewMode === "nebula"}
          <button
            type="button"
            class={`w-10.5 py-0.5 rounded border text-[10.5px] font-medium text-center truncate cursor-pointer transition-colors ${
              nebulaColorMode === "pan"
                ? "border-sky-400/60 bg-sky-500/18 text-sky-100"
                : "border-fuchsia-400/50 bg-fuchsia-500/15 text-fuchsia-200 hover:text-white"
            }`}
            title={i18n.t("nebula.color.tip")}
            onclick={onToggleNebulaColorMode}
          >
            {nebulaColorMode === "pan" ? i18n.t("nebula.color.pan") : i18n.t("nebula.color.freqShort")}
          </button>
        {:else}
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
        {/if}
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
