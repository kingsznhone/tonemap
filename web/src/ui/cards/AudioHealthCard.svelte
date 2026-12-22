<script lang="ts">
  import type { AudioMetrics, AuthenticityVerdict } from "../../bridge/protocol";
  import { i18n } from "../../i18n/i18n.svelte";
  import SectionHeader from "./SectionHeader.svelte";

  interface Props {
    hasDoc: boolean;
    metrics: AudioMetrics | null;
    decodeProgress: number | null;
    clipIdx: number;
    showOverviewClips: boolean;
    collapsed: boolean;
    onToggleCollapse: () => void;
    onToggleOverviewClips: () => void;
    onJumpClip: (delta: -1 | 1) => void;
  }

  let {
    hasDoc,
    metrics,
    decodeProgress,
    clipIdx,
    showOverviewClips,
    collapsed,
    onToggleCollapse,
    onToggleOverviewClips,
    onJumpClip,
  }: Props = $props();
  const clipCount = $derived(metrics?.clippedTimesSec?.length ?? 0);
  const channelRows = $derived.by(() => {
    const cm = metrics?.channelMetrics;
    if (!cm || cm.length === 0) return [];
    if (cm.length === 1) {
      const m = cm[0]!;
      return [
        {
          label: "M",
          colorCls: "text-slate-200",
          truePeakDbfs: m.truePeakDbfs,
          samplePeakDbfs: m.samplePeakDbfs,
          clippedSamples: m.clippedSamples,
        },
      ];
    }
    return cm.slice(0, 2).map((row, idx) => ({
      label: idx === 0 ? "L" : "R",
      colorCls: idx === 0 ? "text-sky-300" : "text-pink-300",
      truePeakDbfs: row.truePeakDbfs,
      samplePeakDbfs: row.samplePeakDbfs,
      clippedSamples: row.clippedSamples,
    }));
  });

  const statusBadge = $derived(
    !hasDoc ? i18n.t("metrics.idle") : metrics ? i18n.t("metrics.ready") : i18n.t("metrics.scanning"),
  );

  const auth = $derived(metrics?.authenticity ?? null);

  function verdictTone(v: AuthenticityVerdict): string {
    switch (v) {
      case "verified_hires":
      case "verified_lossless":
        return "border-emerald-400/45 bg-emerald-400/12 text-emerald-200";
      case "suspect_upsampled":
      case "suspect_transcode":
      case "suspect_padded_bits":
      case "low_sample_rate":
        return "border-amber-400/55 bg-amber-500/15 text-amber-200";
      case "lossy_native":
        return "border-sky-400/40 bg-sky-400/12 text-sky-200";
      default:
        return "border-slate-400/25 bg-elevated text-slate-300";
    }
  }

  const verdictLabel = $derived.by(() => {
    if (!auth) return "";
    const key = `auth.verdict.${auth.verdict}` as
      | "auth.verdict.verified_hires"
      | "auth.verdict.verified_lossless"
      | "auth.verdict.suspect_upsampled"
      | "auth.verdict.suspect_transcode"
      | "auth.verdict.suspect_padded_bits"
      | "auth.verdict.lossy_native"
      | "auth.verdict.low_sample_rate"
      | "auth.verdict.inconclusive";
    return i18n.t(key);
  });

  const bitDepthLabel = $derived.by(() => {
    if (!auth) return "—";
    if (!auth.isLosslessCodec) return i18n.t("auth.bitDepthLossy");
    if (
      auth.reportedBitDepth >= 24 &&
      auth.effectiveBitDepth > 0 &&
      auth.effectiveBitDepth < auth.reportedBitDepth &&
      auth.unusedLsbBits >= 4
    ) {
      return i18n.t("auth.bitDepthPadded", {
        eff: auth.effectiveBitDepth,
        rep: auth.reportedBitDepth,
        pad: auth.unusedLsbBits,
      });
    }
    return auth.effectiveBitDepth > 0 ? i18n.t("auth.bitDepthExact", { eff: auth.effectiveBitDepth }) : "—";
  });

  const cutoffLabel = $derived.by(() => {
    if (!auth) return "—";
    if (auth.brickwallCutoffHz > 0) {
      return i18n.t("auth.cutoffVal", {
        khz: (auth.brickwallCutoffHz / 1000).toFixed(1),
        drop: Math.round(auth.brickwallDropDb),
      });
    }
    return i18n.t("auth.cutoffNone");
  });
</script>

<section class={`border-b border-slate-400/15 ${collapsed ? "pb-2.5 mb-2.5" : "pb-3.5 mb-3.5"}`}>
  <div class={collapsed ? "" : "mb-2.5"}>
    <SectionHeader title={i18n.t("sec.health")} {collapsed} onToggle={onToggleCollapse}>
      {#snippet badge()}
        <span
          class="text-[11px] font-semibold px-2 py-0.5 rounded border border-slate-400/20 bg-elevated text-slate-400"
        >
          {statusBadge}
        </span>
      {/snippet}
    </SectionHeader>
  </div>

  {#if !collapsed}
    {#if decodeProgress !== null && decodeProgress < 1}
      <progress class="w-full h-1.5 mb-2.5" max="100" value={Math.round(decodeProgress * 100)}></progress>
    {/if}

    <!-- Row 1: Integrated LUFS, EBU R128 LRA, and Dynamic Range (DR) -->
    <dl class="grid grid-cols-3 gap-1.5 m-0 mb-2">
      <div class="px-2 py-2 rounded-md bg-elevated border border-slate-400/15">
        <dt class="text-[10.5px] text-slate-400 mb-0.5 truncate">{i18n.t("metrics.lufs")}</dt>
        <dd class="m-0 text-[12.5px] font-semibold font-mono whitespace-nowrap">
          {metrics ? `${metrics.integratedLufs.toFixed(1)}` : "—"}
          <span class="text-[10px] font-normal text-slate-400">LUFS</span>
        </dd>
      </div>
      <div class="px-2 py-2 rounded-md bg-elevated border border-slate-400/15">
        <dt class="text-[10.5px] text-slate-400 mb-0.5 truncate">{i18n.t("metrics.lra")}</dt>
        <dd class="m-0 text-[12.5px] font-semibold font-mono whitespace-nowrap">
          {metrics && metrics.loudnessRangeLu !== undefined ? `${metrics.loudnessRangeLu.toFixed(1)}` : "—"}
          <span class="text-[10px] font-normal text-slate-400">LU</span>
        </dd>
      </div>
      <div class="px-2 py-2 rounded-md bg-elevated border border-slate-400/15">
        <dt class="text-[10.5px] text-slate-400 mb-0.5 truncate">{i18n.t("metrics.dr")}</dt>
        <dd class="m-0 text-[12.5px] font-semibold font-mono whitespace-nowrap">
          {metrics ? `DR ${metrics.drScore.toFixed(1)}` : "DR —"}
        </dd>
      </div>
    </dl>

    <!-- Row 2: Per-channel True Peak / Sample Peak / Clipped table + Overview Clip Pins switch -->
    <div class="rounded-md bg-elevated border border-slate-400/15 overflow-hidden">
      <div
        class="flex items-center justify-between gap-2 px-2.5 py-1.5 border-b border-slate-400/15 bg-[#0d111a] text-[10.5px] text-slate-400"
      >
        <span class="font-medium truncate">{i18n.t("metrics.chTable")}</span>
        <span class="inline-flex items-center gap-2 shrink-0">
          {#if clipCount > 0}
            <span class="inline-flex items-center gap-1">
              <span class="text-rose-300 font-mono">
                {clipIdx >= 0 ? `${clipIdx + 1}/${clipCount}` : `${clipCount}`}
              </span>
              <button
                type="button"
                class="w-4 h-4 p-0 inline-flex items-center justify-center rounded border border-rose-400/40 bg-rose-500/15 text-rose-200 cursor-pointer hover:bg-rose-500/30"
                title={i18n.t("wave.clipPrev")}
                aria-label={i18n.t("wave.clipPrev")}
                onclick={() => onJumpClip(-1)}
              >
                <svg width="10" height="10" viewBox="0 0 16 16" fill="none" aria-hidden="true">
                  <path
                    d="M10.25 3.25L5.5 8l4.75 4.75"
                    stroke="currentColor"
                    stroke-width="2"
                    stroke-linecap="round"
                    stroke-linejoin="round"
                  />
                </svg>
              </button>
              <button
                type="button"
                class="w-4 h-4 p-0 inline-flex items-center justify-center rounded border border-rose-400/40 bg-rose-500/15 text-rose-200 cursor-pointer hover:bg-rose-500/30"
                title={i18n.t("wave.clipNext")}
                aria-label={i18n.t("wave.clipNext")}
                onclick={() => onJumpClip(1)}
              >
                <svg width="10" height="10" viewBox="0 0 16 16" fill="none" aria-hidden="true">
                  <path
                    d="M5.75 3.25L10.5 8l-4.75 4.75"
                    stroke="currentColor"
                    stroke-width="2"
                    stroke-linecap="round"
                    stroke-linejoin="round"
                  />
                </svg>
              </button>
            </span>
          {/if}
          <button
            type="button"
            role="switch"
            aria-checked={showOverviewClips}
            class="inline-flex items-center gap-1 bg-transparent border-0 p-0 text-[10.5px] text-slate-300 hover:text-white cursor-pointer"
            title={i18n.t("metrics.clipPins.tip")}
            onclick={onToggleOverviewClips}
          >
            <span class="text-slate-400">{i18n.t("metrics.clipPins")}</span>
            <span
              class={`relative inline-block w-6.5 h-3.5 rounded-full transition-colors ${
                showOverviewClips ? "bg-rose-500/80" : "bg-slate-600/70"
              }`}
            >
              <span
                class={`absolute top-0.5 left-0.5 w-2.5 h-2.5 rounded-full bg-white transition-transform ${
                  showOverviewClips ? "translate-x-3" : ""
                }`}
              ></span>
            </span>
          </button>
        </span>
      </div>

      <table class="w-full border-collapse text-[11px] font-mono">
        <thead>
          <tr class="text-[10px] text-slate-500 border-b border-slate-400/10">
            <th class="text-left font-medium py-1 pl-2.5 pr-1">CH</th>
            <th class="text-right font-medium py-1 px-1">{i18n.t("metrics.tpShort")}</th>
            <th class="text-right font-medium py-1 px-1">{i18n.t("metrics.spShort")}</th>
            <th class="text-right font-medium py-1 pl-1 pr-2.5">{i18n.t("metrics.clipShort")}</th>
          </tr>
        </thead>
        <tbody>
          {#if channelRows.length > 0}
            {#each channelRows as row (row.label)}
              <tr class="border-t border-slate-400/10">
                <td class={`py-1.5 pl-2.5 pr-1 font-semibold ${row.colorCls}`}>{row.label}</td>
                <td
                  class={`py-1.5 px-1 text-right ${row.truePeakDbfs > -0.1 ? "text-rose-400 font-semibold" : "text-emerald-400"}`}
                >
                  {row.truePeakDbfs.toFixed(2)}
                </td>
                <td
                  class={`py-1.5 px-1 text-right ${row.samplePeakDbfs > -0.1 ? "text-amber-300" : "text-slate-200"}`}
                >
                  {row.samplePeakDbfs.toFixed(2)}
                </td>
                <td
                  class={`py-1.5 pl-1 pr-2.5 text-right ${row.clippedSamples > 0 ? "text-rose-400 font-semibold" : "text-slate-400"}`}
                >
                  {row.clippedSamples.toLocaleString()}
                </td>
              </tr>
            {/each}
          {:else}
            <tr>
              <td class="py-1.5 pl-2.5 pr-1 text-slate-500">—</td>
              <td class="py-1.5 px-1 text-right text-slate-500">
                {metrics ? metrics.truePeakDbfs.toFixed(2) : "—"}
              </td>
              <td class="py-1.5 px-1 text-right text-slate-500">—</td>
              <td class="py-1.5 pl-1 pr-2.5 text-right text-slate-500">
                {metrics ? metrics.clippedSamples.toLocaleString() : "—"}
              </td>
            </tr>
          {/if}
        </tbody>
      </table>
    </div>

    {#if auth}
      <div class="mt-2.5 p-2.5 rounded-md bg-[#0d111a] border border-slate-400/15">
        <div class="flex items-center justify-between gap-2 mb-2">
          <span class="text-[11px] font-semibold text-slate-400">{i18n.t("auth.title")}</span>
        </div>

        <div
          class={`px-2.5 py-1.5 rounded-md border text-[12.5px] font-semibold mb-2 ${verdictTone(auth.verdict)}`}
        >
          {verdictLabel}
        </div>

        <dl class="m-0 grid gap-1.5 text-[12px]">
          <div class="flex justify-between items-baseline gap-2">
            <dt class="text-slate-400 shrink-0">{i18n.t("auth.bitDepth")}</dt>
            <dd
              class={`m-0 font-mono text-right ${auth.reportedBitDepth >= 24 && auth.effectiveBitDepth > 0 && auth.effectiveBitDepth <= 16 ? "text-amber-300 font-semibold" : "text-slate-200"}`}
            >
              {bitDepthLabel}
            </dd>
          </div>
          <div class="flex justify-between items-baseline gap-2">
            <dt class="text-slate-400 shrink-0">{i18n.t("auth.bandwidth")}</dt>
            <dd class="m-0 font-mono text-slate-200">{(auth.bandwidthHz / 1000).toFixed(1)} kHz</dd>
          </div>
          <div class="flex justify-between items-baseline gap-2">
            <dt class="text-slate-400 shrink-0">{i18n.t("auth.cutoff")}</dt>
            <dd
              class={`m-0 font-mono text-right ${auth.brickwallCutoffHz > 0 ? "text-amber-300 font-semibold" : "text-slate-300"}`}
            >
              {cutoffLabel}
            </dd>
          </div>
          {#if auth.ultrasonicPeakDb > -159.5}
            <div class="flex justify-between items-baseline gap-2">
              <dt class="text-slate-400 shrink-0">{i18n.t("auth.ultrasonic")}</dt>
              <dd
                class={`m-0 font-mono ${auth.ultrasonicPeakDb < -104 ? "text-amber-300" : "text-emerald-300"}`}
              >
                {auth.ultrasonicPeakDb.toFixed(1)} dBFS
              </dd>
            </div>
          {/if}
        </dl>

        <p class="mt-2 mb-0 text-[11px] leading-snug text-slate-500">{i18n.t("auth.note")}</p>
      </div>
    {/if}
  {/if}
</section>
