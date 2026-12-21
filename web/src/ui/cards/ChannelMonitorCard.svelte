<script lang="ts">
  import type { ChannelMode } from "../../bridge/protocol";
  import { i18n } from "../../i18n/i18n.svelte";
  import type { ChannelMonitorTarget } from "../shortcuts";
  import SectionHeader from "./SectionHeader.svelte";

  interface Props {
    isMonoDoc: boolean;
    channelMode: ChannelMode;
    collapsed: boolean;
    onToggleCollapse: () => void;
    onSelectChannelMonitor: (mode: ChannelMonitorTarget) => void;
  }

  let { isMonoDoc, channelMode, collapsed, onToggleCollapse, onSelectChannelMonitor }: Props = $props();

  const isMixActive = $derived(channelMode === "mono_mix" || channelMode === "stereo_pan");
  const channelBadgeText = $derived(
    isMonoDoc
      ? "Mono"
      : channelMode === "left"
        ? "L → L+R"
        : channelMode === "right"
          ? "R → L+R"
          : channelMode === "mid"
            ? "Mid (M)"
            : channelMode === "side"
              ? "Side (S)"
              : "L / R",
  );
  const channelBadgeCls = $derived(
    isMonoDoc
      ? "border-slate-400/20 bg-elevated text-slate-400"
      : channelMode === "left"
        ? "border-sky-400/50 bg-sky-500/15 text-sky-200"
        : channelMode === "right"
          ? "border-pink-400/50 bg-pink-500/15 text-pink-200"
          : channelMode === "mid"
            ? "border-emerald-400/50 bg-emerald-500/15 text-emerald-200"
            : channelMode === "side"
              ? "border-red-400/55 bg-red-500/15 text-red-200"
              : "border-amber-500/50 bg-amber-500/15 text-amber-200",
  );
</script>

<!-- Channel Analysis & Live Monitor Matrix (3-column spatial layout: L | Mid / Mix / Side | R) -->
<section class={`border-b border-slate-400/15 ${collapsed ? "pb-2.5 mb-2.5" : "pb-3.5 mb-3.5"}`}>
  <div class={collapsed ? "" : "mb-2"}>
    <SectionHeader title={i18n.t("lbl.channel")} {collapsed} onToggle={onToggleCollapse}>
      {#snippet badge()}
        <span class={`text-[10.5px] font-mono font-semibold px-1.5 py-0.5 rounded border ${channelBadgeCls}`}>
          {channelBadgeText}
        </span>
      {/snippet}
    </SectionHeader>
  </div>
  {#if !collapsed}
    <div
      class="grid grid-cols-[1fr_1.5fr_1fr] grid-rows-3 gap-1.5 p-1.5 rounded-lg bg-[#0a0e16] border border-slate-400/15"
      role="group"
      aria-label={i18n.t("lbl.channel")}
    >
      <!-- Left column: full-height L solo (center-panned L -> L+R) -->
      <button
        type="button"
        class={`col-start-1 row-start-1 row-span-3 min-w-0 flex flex-col items-center justify-center rounded-md border text-[13px] font-bold cursor-pointer transition-colors disabled:opacity-35 disabled:cursor-not-allowed ${
          !isMonoDoc && channelMode === "left"
            ? "bg-sky-500/20 border-sky-400/75 text-sky-100 shadow-xs"
            : "bg-[#141a27] border-slate-400/18 text-slate-300 hover:text-sky-200 hover:border-sky-400/40 hover:bg-[#192132]"
        }`}
        disabled={isMonoDoc}
        aria-pressed={!isMonoDoc && channelMode === "left"}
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
          !isMonoDoc && channelMode === "mid"
            ? "bg-emerald-500/20 border-emerald-400/75 text-emerald-100 shadow-xs"
            : "bg-[#141a27] border-slate-400/18 text-slate-300 hover:text-emerald-200 hover:border-emerald-400/40 hover:bg-[#192132]"
        }`}
        disabled={isMonoDoc}
        aria-pressed={!isMonoDoc && channelMode === "mid"}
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
          !isMonoDoc && channelMode === "side"
            ? "bg-red-500/20 border-red-400/75 text-red-100 shadow-xs"
            : "bg-[#141a27] border-slate-400/18 text-slate-300 hover:text-red-200 hover:border-red-400/40 hover:bg-[#192132]"
        }`}
        disabled={isMonoDoc}
        aria-pressed={!isMonoDoc && channelMode === "side"}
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
          !isMonoDoc && channelMode === "right"
            ? "bg-pink-500/20 border-pink-400/75 text-pink-100 shadow-xs"
            : "bg-[#141a27] border-slate-400/18 text-slate-300 hover:text-pink-200 hover:border-pink-400/40 hover:bg-[#192132]"
        }`}
        disabled={isMonoDoc}
        aria-pressed={!isMonoDoc && channelMode === "right"}
        title={`${i18n.t("opt.ch.right")} (D)`}
        onclick={() => onSelectChannelMonitor("right")}
      >
        <span>{i18n.t("opt.ch.short.right")}</span>
        <span class="text-[9.5px] font-mono font-normal opacity-40 leading-none mt-1">D</span>
      </button>
    </div>
  {/if}
</section>
