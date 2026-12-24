<script lang="ts">
  import {
    type AudioMetrics,
    type BandpassSlopeDb,
    type SelectionMetrics,
    type VolumeUnit,
    formatFreqHz,
    formatTimeSec,
  } from "../../bridge/protocol";
  import { i18n } from "../../i18n/i18n.svelte";
  import type { FollowMode, SelectionBox } from "../../renderer/spectrogram_renderer";
  import SectionHeader from "./SectionHeader.svelte";

  interface Props {
    collapsed: boolean;
    volumePct: number;
    volumeUnit: VolumeUnit;
    isFloatPcm: boolean;
    metrics: AudioMetrics | null;
    selectionMetrics: SelectionMetrics | null;
    clickAutoPlay: boolean;
    followMode: FollowMode;
    followLockRatio: number;
    bandpassSlopeDb: BandpassSlopeDb;
    soloBox: SelectionBox | null;
    onToggleCollapse: () => void;
    onVolumeChange: (pct: number) => void;
    onTrimVolume: (pct: number) => void;
    onToggleVolumeUnit: () => void;
    onToggleClickAutoPlay: () => void;
    onSetFollowMode: (mode: FollowMode) => void;
    onSetFollowLockRatio: (ratio: number) => void;
    onSetBandpassSlope: (slope: BandpassSlopeDb) => void;
    onExitSolo: () => void;
  }

  let {
    collapsed,
    volumePct,
    volumeUnit,
    isFloatPcm,
    metrics,
    selectionMetrics,
    clickAutoPlay,
    followMode,
    followLockRatio,
    bandpassSlopeDb,
    soloBox,
    onToggleCollapse,
    onVolumeChange,
    onTrimVolume,
    onToggleVolumeUnit,
    onToggleClickAutoPlay,
    onSetFollowMode,
    onSetFollowLockRatio,
    onSetBandpassSlope,
    onExitSolo,
  }: Props = $props();

  const SLOPE_OPTIONS: readonly BandpassSlopeDb[] = [12, 24, 48];
  const followPosPct = $derived(Math.round(followLockRatio * 100));

  // Piece-wise slider mapping (0..150): 0..100 is 1:1 (0..100%), 100..150 is 2:1 (100..200%, +6 dB)
  // so 100% stays at the exact same physical thumb position while extending headroom to 200%.
  const volumeSliderPos = $derived(
    volumePct <= 100 ? volumePct : Math.min(150, 100 + Math.round((volumePct - 100) / 2)),
  );
  function sliderPosToPct(pos: number): number {
    return pos <= 100 ? pos : 100 + (pos - 100) * 2;
  }

  const volumeLabel = $derived.by(() => {
    if (volumeUnit === "pct") return `${volumePct}%`;
    if (volumePct <= 0) return "-∞ dB";
    const db = 20 * Math.log10(volumePct / 100);
    return `${db >= 0 ? "+" : ""}${db.toFixed(1)} dB`;
  });

  const effectiveFloatPcm = $derived(
    Boolean(isFloatPcm || metrics?.isFloatPcm || selectionMetrics?.isFloatPcm),
  );

  const outputGuard = $derived.by(() => {
    let activePeakDb = -160;
    if (
      soloBox?.hasFreqBand &&
      selectionMetrics?.hasFreqBand &&
      (selectionMetrics.bandTruePeakDbfs ?? -160) > -159
    ) {
      activePeakDb = selectionMetrics.bandTruePeakDbfs;
    } else if (soloBox && selectionMetrics) {
      activePeakDb = Math.max(selectionMetrics.truePeakDbfs ?? -160, selectionMetrics.samplePeakDbfs ?? -160);
    } else if (metrics) {
      activePeakDb = Math.max(metrics.truePeakDbfs ?? -160, metrics.samplePeakDbfs ?? -160);
    }
    if (activePeakDb <= -159) return null;

    const gainDb = volumePct > 0 ? 20 * Math.log10(volumePct / 100) : -160;
    const outputPeakDb = activePeakDb + gainDb;
    const isFloatHot = effectiveFloatPcm && activePeakDb > 0.05;
    const rawSafePct = Math.floor(100 * Math.pow(10, -(activePeakDb + 0.1) / 20));
    const safePct = isFloatHot
      ? Math.max(1, Math.min(99, rawSafePct))
      : Math.max(1, Math.min(200, rawSafePct));
    const isOverexposed = isFloatHot ? outputPeakDb > 0.05 : volumePct > 100 && outputPeakDb > 0.05;
    if (!isFloatHot && !isOverexposed) return null;

    const safeDb = 20 * Math.log10(safePct / 100);
    const safeTarget =
      volumeUnit === "db" ? `${safeDb >= 0 ? "+" : ""}${safeDb.toFixed(1)} dB` : `${safePct}%`;
    return {
      isFloatHot,
      isOverexposed,
      outputPeakDb,
      safePct,
      safeTarget,
      atExactCeiling: volumePct === safePct,
    };
  });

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
</script>

<!-- Playback & Solo -->
<section class={`border-b border-slate-400/15 ${collapsed ? "pb-2.5 mb-2.5" : "pb-3.5 mb-3.5"}`}>
  <div class={collapsed ? "" : "mb-2.5"}>
    <SectionHeader title={i18n.t("sec.playback")} {collapsed} onToggle={onToggleCollapse}>
      {#snippet badge()}
        {#if collapsed}
          <span class="inline-flex items-center gap-1 font-mono text-[10.5px]">
            {#if soloBox?.hasFreqBand}
              <span class="px-1.5 py-0.5 rounded border border-sky-400/50 bg-sky-400/15 text-sky-200">
                BP {formatFreqHz(soloBox.f0)}–{formatFreqHz(soloBox.f1)}
              </span>
            {:else if soloBox}
              <span
                class="px-1.5 py-0.5 rounded border border-emerald-400/45 bg-emerald-400/15 text-emerald-200"
              >
                A–B
              </span>
            {/if}
            <span
              class={`px-1.5 py-0.5 rounded border ${
                outputGuard?.isOverexposed
                  ? "border-rose-400/65 bg-rose-500/20 text-rose-200 font-semibold"
                  : volumePct > 100
                    ? "border-amber-400/60 bg-amber-500/20 text-amber-200 font-semibold"
                    : volumePct === 0
                      ? "border-rose-400/50 bg-rose-500/15 text-rose-200"
                      : "border-slate-400/20 bg-elevated text-slate-300"
              }`}
            >
              {volumeLabel}
            </span>
          </span>
        {/if}
      {/snippet}
    </SectionHeader>
  </div>
  {#if !collapsed}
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
        value={volumeSliderPos}
        title={i18n.t("tip.dblClickReset")}
        oninput={(e) => onVolumeChange(sliderPosToPct(Number((e.currentTarget as HTMLInputElement).value)))}
        ondblclick={() => onVolumeChange(100)}
      />
      {#if outputGuard}
        <div
          class={`mt-1.5 px-2.5 py-1.5 rounded-md border flex items-center justify-between gap-2 text-[11px] ${
            outputGuard.isOverexposed
              ? "border-rose-400/55 bg-rose-500/12"
              : "border-emerald-400/40 bg-emerald-500/10"
          }`}
        >
          <div
            class={`min-w-0 font-medium truncate ${
              outputGuard.isOverexposed ? "text-rose-200" : "text-emerald-200"
            }`}
          >
            {outputGuard.isOverexposed
              ? i18n.t("playback.outputClip", { db: `+${outputGuard.outputPeakDb.toFixed(1)}` })
              : i18n.t("playback.floatSafe", { target: outputGuard.safeTarget })}
          </div>
          <button
            type="button"
            class={`shrink-0 px-2 py-0.5 rounded border font-mono text-[10.5px] font-medium cursor-pointer transition-colors ${
              outputGuard.isOverexposed
                ? "border-rose-400/65 bg-rose-500/22 text-rose-100 hover:bg-rose-500/35"
                : "border-emerald-400/50 bg-emerald-500/15 text-emerald-200 hover:bg-emerald-500/25"
            }`}
            onclick={() => onTrimVolume(outputGuard.safePct)}
          >
            {outputGuard.isOverexposed
              ? i18n.t("playback.setSafeLimit", { target: outputGuard.safeTarget })
              : outputGuard.atExactCeiling
                ? i18n.t("metrics.floatTrimmed")
                : i18n.t("playback.setSafeLimit", { target: outputGuard.safeTarget })}
          </button>
        </div>
      {/if}
    </div>
    <label class="flex items-center justify-between gap-2 mb-2.5 cursor-pointer select-none">
      <span class="text-[12px] text-slate-300">{i18n.t("lbl.clickAutoPlay")}</span>
      <button
        type="button"
        role="switch"
        aria-checked={clickAutoPlay}
        aria-label={i18n.t("lbl.clickAutoPlay")}
        class={`relative inline-flex h-4.5 w-8 shrink-0 items-center rounded-full border transition-colors cursor-pointer ${
          clickAutoPlay ? "bg-sky-500/35 border-sky-400/70" : "bg-[#0d1119] border-slate-400/25"
        }`}
        onclick={onToggleClickAutoPlay}
      >
        <span
          class={`inline-block h-3 w-3 rounded-full transition-transform ${
            clickAutoPlay ? "translate-x-4 bg-sky-300" : "translate-x-0.5 bg-slate-500"
          }`}
        ></span>
      </button>
    </label>
    <div class="mb-2.5">
      <div class="text-[12px] text-slate-400 mb-1">{i18n.t("lbl.followMode")}</div>
      <div
        class="grid grid-cols-2 gap-1 p-1 rounded-lg bg-[#0d1119] border border-slate-400/15"
        role="group"
        aria-label={i18n.t("lbl.followMode")}
      >
        <button
          type="button"
          class={`py-1 rounded-md text-[11.5px] font-medium cursor-pointer transition-colors ${
            followMode === "lock"
              ? "bg-violet-500/25 border border-violet-400/75 text-violet-100 shadow-xs"
              : "border border-transparent text-slate-400 hover:text-slate-100 hover:bg-hover/60"
          }`}
          aria-pressed={followMode === "lock"}
          onclick={() => onSetFollowMode("lock")}
        >
          {i18n.t("opt.follow.lock")}
        </button>
        <button
          type="button"
          class={`py-1 rounded-md text-[11.5px] font-medium cursor-pointer transition-colors ${
            followMode === "page"
              ? "bg-violet-500/25 border border-violet-400/75 text-violet-100 shadow-xs"
              : "border border-transparent text-slate-400 hover:text-slate-100 hover:bg-hover/60"
          }`}
          aria-pressed={followMode === "page"}
          onclick={() => onSetFollowMode("page")}
        >
          {i18n.t("opt.follow.page")}
        </button>
      </div>
      {#if followMode === "lock"}
        <div class="mt-2">
          <div class="flex justify-between items-baseline mb-0.5">
            <label class="text-[11.5px] text-slate-400" for="rng-follow-pos">
              {i18n.t("lbl.followPos")}
            </label>
            <span class="text-[11.5px] font-mono tabular-nums text-slate-300">{followPosPct}%</span>
          </div>
          <input
            type="range"
            id="rng-follow-pos"
            class="w-full cursor-pointer"
            min="10"
            max="90"
            step="1"
            value={followPosPct}
            title={i18n.t("tip.dblClickReset")}
            oninput={(e) => onSetFollowLockRatio(Number((e.currentTarget as HTMLInputElement).value) / 100)}
            ondblclick={() => onSetFollowLockRatio(0.3)}
          />
        </div>
      {/if}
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
