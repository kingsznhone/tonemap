<script lang="ts">
  import { type BandpassSlopeDb, type VolumeUnit, formatFreqHz, formatTimeSec } from "../../bridge/protocol";
  import { i18n } from "../../i18n/i18n.svelte";
  import type { SelectionBox } from "../../renderer/spectrogram_renderer";
  import SectionHeader from "./SectionHeader.svelte";

  interface Props {
    collapsed: boolean;
    volumePct: number;
    volumeUnit: VolumeUnit;
    bandpassSlopeDb: BandpassSlopeDb;
    soloBox: SelectionBox | null;
    onToggleCollapse: () => void;
    onVolumeChange: (pct: number) => void;
    onToggleVolumeUnit: () => void;
    onSetBandpassSlope: (slope: BandpassSlopeDb) => void;
    onExitSolo: () => void;
  }

  let {
    collapsed,
    volumePct,
    volumeUnit,
    bandpassSlopeDb,
    soloBox,
    onToggleCollapse,
    onVolumeChange,
    onToggleVolumeUnit,
    onSetBandpassSlope,
    onExitSolo,
  }: Props = $props();

  const SLOPE_OPTIONS: readonly BandpassSlopeDb[] = [12, 24, 48];

  const volumeLabel = $derived.by(() => {
    if (volumeUnit === "pct") return `${volumePct}%`;
    if (volumePct <= 0) return "-∞ dB";
    const db = 20 * Math.log10(volumePct / 100);
    return `${db >= 0 ? "+" : ""}${db.toFixed(1)} dB`;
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
    <SectionHeader title={i18n.t("sec.playback")} {collapsed} onToggle={onToggleCollapse} />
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
