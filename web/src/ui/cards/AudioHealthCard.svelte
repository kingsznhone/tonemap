<script lang="ts">
  import {
    type AudioMetrics,
    type AuthenticityVerdict,
    type SelectionMetrics,
    formatFreqHz,
    formatTimeSec,
  } from "../../bridge/protocol";
  import { i18n } from "../../i18n/i18n.svelte";
  import type { SelectionBox } from "../../renderer/spectrogram_renderer";
  import { isEffectiveFloatPcm } from "../formatters";
  import SectionHeader from "./SectionHeader.svelte";

  interface Props {
    hasDoc: boolean;
    sampleRate: number;
    isFloatPcm: boolean;
    metrics: AudioMetrics | null;
    selectionMetrics: SelectionMetrics | null;
    selectionAnalyzing: boolean;
    soloBox: SelectionBox | null;
    decodeProgress: number | null;
    clipIdx: number;
    showOverviewClips: boolean;
    collapsed: boolean;
    onToggleCollapse: () => void;
    onToggleOverviewClips: () => void;
    onJumpClip: (delta: -1 | 1) => void;
    onExitSolo: () => void;
  }

  let {
    hasDoc,
    sampleRate,
    isFloatPcm,
    metrics,
    selectionMetrics,
    selectionAnalyzing,
    soloBox,
    decodeProgress,
    clipIdx,
    showOverviewClips,
    collapsed,
    onToggleCollapse,
    onToggleOverviewClips,
    onJumpClip,
    onExitSolo,
  }: Props = $props();

  const ENERGY_BANDS = [
    {
      key: "sub",
      label: "Sub",
      range: "20–60 Hz",
      loHz: 20,
      hiHz: 60,
      color: "bg-indigo-400",
      textCls: "text-indigo-300",
    },
    {
      key: "bass",
      label: "Bass",
      range: "60–250 Hz",
      loHz: 60,
      hiHz: 250,
      color: "bg-sky-400",
      textCls: "text-sky-300",
    },
    {
      key: "mid",
      label: "Mid",
      range: "250–2k Hz",
      loHz: 250,
      hiHz: 2000,
      color: "bg-emerald-400",
      textCls: "text-emerald-300",
    },
    {
      key: "high",
      label: "High",
      range: "2k–8k Hz",
      loHz: 2000,
      hiHz: 8000,
      color: "bg-amber-400",
      textCls: "text-amber-300",
    },
    {
      key: "air",
      label: "Air",
      range: "8k–20k Hz",
      loHz: 8000,
      hiHz: 20000,
      color: "bg-pink-400",
      textCls: "text-pink-300",
    },
  ] as const;

  const fullTrackBands = $derived.by(() => {
    const m = metrics;
    if (!m || !m.avgSpectrumDb || m.avgSpectrumDb.length < 2) return null;
    const bins = m.avgSpectrumDb.length;
    const nyq = Math.max(1, sampleRate * 0.5);
    const hasLR = Boolean(
      m.leftSpectrumDb &&
      m.rightSpectrumDb &&
      m.leftSpectrumDb.length === bins &&
      m.rightSpectrumDb.length === bins,
    );
    const bandPow = [0, 0, 0, 0, 0];
    for (let k = 1; k < bins; k++) {
      const hz = (k / (bins - 1)) * nyq;
      if (hz < 20 || hz >= 20000) continue;
      let pwr: number;
      if (hasLR) {
        const lDb = m.leftSpectrumDb![k]!;
        const rDb = m.rightSpectrumDb![k]!;
        const pL = lDb > -158 ? Math.pow(10, lDb * 0.1) : 0;
        const pR = rDb > -158 ? Math.pow(10, rDb * 0.1) : 0;
        pwr = 0.5 * (pL + pR);
      } else {
        const db = m.avgSpectrumDb[k]!;
        pwr = db > -158 ? Math.pow(10, db * 0.1) : 0;
      }
      if (hz < 60) bandPow[0]! += pwr;
      else if (hz < 250) bandPow[1]! += pwr;
      else if (hz < 2000) bandPow[2]! += pwr;
      else if (hz < 8000) bandPow[3]! += pwr;
      else bandPow[4]! += pwr;
    }
    const sum = bandPow[0]! + bandPow[1]! + bandPow[2]! + bandPow[3]! + bandPow[4]!;
    const pct = bandPow.map((p) => (sum > 1e-16 ? (100 * p) / sum : 0));
    const db = bandPow.map((p) => (p > 1e-16 ? 10 * Math.log10(p) : -160));
    return { pct, db };
  });

  const hasBandData = $derived(Boolean(soloBox ? selectionMetrics : fullTrackBands));

  const energyBandRows = $derived(
    ENERGY_BANDS.map((band, idx) => ({
      key: band.key,
      label: band.label,
      range: band.range,
      color: band.color,
      textCls: band.textCls,
      pct: soloBox ? (selectionMetrics?.bandEnergyPct?.[idx] ?? 0) : (fullTrackBands?.pct[idx] ?? 0),
      db: soloBox ? (selectionMetrics?.bandEnergyDb?.[idx] ?? -160) : (fullTrackBands?.db[idx] ?? -160),
      inBp: !soloBox?.hasFreqBand || (soloBox.f1 > band.loHz && soloBox.f0 < band.hiHz),
    })),
  );

  let peakDisplayMode = $state<"tp" | "sp">("tp");

  function togglePeakDisplayMode(): void {
    peakDisplayMode = peakDisplayMode === "tp" ? "sp" : "tp";
  }

  function formatSelectionSpan(sec: number): string {
    if (sec >= 3600) {
      const h = Math.floor(sec / 3600);
      const m = Math.floor((sec % 3600) / 60);
      const s = Math.floor(sec % 60);
      return `${h}:${String(m).padStart(2, "0")}:${String(s).padStart(2, "0")}`;
    }
    if (sec >= 60) {
      const m = Math.floor(sec / 60);
      const s = (sec % 60).toFixed(1);
      return `${m}m ${s}s`;
    }
    return `${sec.toFixed(2)}s`;
  }

  const selDeltaLufs = $derived.by(() => {
    if (!selectionMetrics || !metrics) return null;
    if (selectionMetrics.integratedLufs <= -69.5 || metrics.integratedLufs <= -69.5) return null;
    return selectionMetrics.integratedLufs - metrics.integratedLufs;
  });
  const clipCount = $derived(metrics?.clippedTimesSec?.length ?? 0);
  const activeClipSec = $derived(
    clipIdx >= 0 && metrics?.clippedTimesSec ? metrics.clippedTimesSec[clipIdx] : undefined,
  );
  const channelRows = $derived.by(() => {
    const cm = soloBox ? selectionMetrics?.channelMetrics : metrics?.channelMetrics;
    if (!cm || cm.length === 0) return [];
    if (cm.length === 1) {
      const m = cm[0]!;
      return [
        {
          label: "M",
          colorCls: "text-slate-200",
          rmsDbfs: m.rmsDbfs ?? (soloBox ? selectionMetrics?.rmsDbfs : metrics?.rmsDbfs) ?? -160,
          truePeakDbfs: m.truePeakDbfs,
          samplePeakDbfs: m.samplePeakDbfs,
          clippedSamples: m.clippedSamples,
        },
      ];
    }
    return cm.slice(0, 2).map((row, idx) => ({
      label: idx === 0 ? "L" : "R",
      colorCls: idx === 0 ? "text-sky-300" : "text-pink-300",
      rmsDbfs: row.rmsDbfs ?? -160,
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

  const effectiveFloatPcm = $derived(isEffectiveFloatPcm(isFloatPcm, metrics, selectionMetrics));
  const nonfiniteCount = $derived(metrics?.nonfiniteSamples ?? 0);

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
    if (effectiveFloatPcm && auth.effectiveBitDepth >= 32) {
      return `${auth.effectiveBitDepth}-bit float`;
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
        {#if soloBox}
          <span
            class="inline-flex items-center gap-1.5 text-[11px] font-semibold px-2 py-0.5 rounded border border-cyan-400/45 bg-cyan-500/15 text-cyan-200"
          >
            <span
              class={`w-1.5 h-1.5 rounded-full bg-cyan-400 shrink-0 ${selectionAnalyzing ? "animate-pulse" : ""}`}
            ></span>
            {i18n.t("sel.title")}
          </span>
        {:else}
          <span
            class="text-[11px] font-semibold px-2 py-0.5 rounded border border-slate-400/20 bg-elevated text-slate-400"
          >
            {statusBadge}
          </span>
        {/if}
      {/snippet}
    </SectionHeader>
  </div>

  {#if !collapsed}
    {#if decodeProgress !== null && decodeProgress < 1}
      <progress class="w-full h-1.5 mb-2.5" max="100" value={Math.round(decodeProgress * 100)}></progress>
    {/if}

    {#if soloBox}
      <div
        class="mb-2 px-2 py-1 rounded-md bg-cyan-950/30 border border-cyan-400/35 flex items-center justify-between gap-1.5 font-mono text-[10.5px]"
      >
        <span class="text-cyan-200 min-w-0 truncate">
          {formatTimeSec(soloBox.t0, soloBox.t1 < 3600)} – {formatTimeSec(soloBox.t1, soloBox.t1 < 3600)}
        </span>
        <span class="inline-flex items-center gap-1 shrink-0">
          <span class="px-1.5 py-px rounded bg-cyan-400/15 text-cyan-200 text-[10px]">
            {formatSelectionSpan(soloBox.t1 - soloBox.t0)}
          </span>
          <button
            type="button"
            class="w-4 h-4 p-0 inline-flex items-center justify-center rounded border-0 bg-transparent text-cyan-300/75 hover:text-white hover:bg-cyan-400/20 cursor-pointer text-[12px] leading-none"
            title={i18n.t("bandpass.exit")}
            aria-label={i18n.t("bandpass.exit")}
            onclick={onExitSolo}
          >
            ×
          </button>
        </span>
      </div>
    {/if}

    <!-- Row 1: Unified 2x2 core metrics grid (full track normally; overridden in-place when A-B selection is active) -->
    <dl class="grid grid-cols-2 gap-1.5 m-0 mb-2">
      <div
        class={`px-2.5 py-2 rounded-md border min-w-0 ${
          soloBox ? "bg-[#0c1420] border-cyan-400/30" : "bg-elevated border-slate-400/15"
        }`}
      >
        <dt class="flex items-baseline justify-between gap-1 text-[10.5px] text-slate-400 mb-0.5">
          <span class="truncate">{i18n.t("metrics.lufs")}</span>
          {#if soloBox && selDeltaLufs !== null}
            <span
              class={`font-mono text-[10px] shrink-0 ${
                selDeltaLufs >= 0.5
                  ? "text-amber-300"
                  : selDeltaLufs <= -0.5
                    ? "text-sky-300"
                    : "text-slate-500"
              }`}
              title={i18n.t("sel.deltaTip")}
            >
              {selDeltaLufs >= 0 ? `+${selDeltaLufs.toFixed(1)}` : selDeltaLufs.toFixed(1)}
            </span>
          {/if}
        </dt>
        <dd class="m-0 text-[13px] font-semibold font-mono whitespace-nowrap text-slate-100">
          {#if soloBox}
            {selectionMetrics ? selectionMetrics.integratedLufs.toFixed(1) : "—"}
          {:else}
            {metrics ? metrics.integratedLufs.toFixed(1) : "—"}
          {/if}
          <span class="text-[10px] font-normal text-slate-400">LUFS</span>
        </dd>
      </div>

      <div
        class={`px-2.5 py-2 rounded-md border min-w-0 ${
          soloBox ? "bg-[#0c1420] border-cyan-400/30" : "bg-elevated border-slate-400/15"
        }`}
      >
        <dt class="text-[10.5px] text-slate-400 mb-0.5 truncate">{i18n.t("metrics.lra")}</dt>
        <dd class="m-0 text-[13px] font-semibold font-mono whitespace-nowrap text-slate-100">
          {#if soloBox}
            {selectionMetrics &&
            selectionMetrics.loudnessRangeLu !== undefined &&
            selectionMetrics.loudnessRangeLu >= 0
              ? selectionMetrics.loudnessRangeLu.toFixed(1)
              : "—"}
          {:else}
            {metrics && metrics.loudnessRangeLu !== undefined ? metrics.loudnessRangeLu.toFixed(1) : "—"}
          {/if}
          <span class="text-[10px] font-normal text-slate-400">LU</span>
        </dd>
      </div>

      <div
        class={`px-2.5 py-2 rounded-md border min-w-0 ${
          soloBox ? "bg-[#0c1420] border-cyan-400/30" : "bg-elevated border-slate-400/15"
        }`}
      >
        <dt class="text-[10.5px] text-slate-400 mb-0.5 truncate">{i18n.t("sel.crest")}</dt>
        <dd class="m-0 text-[13px] font-semibold font-mono whitespace-nowrap text-slate-100">
          {#if soloBox}
            {selectionMetrics ? selectionMetrics.crestDb.toFixed(1) : "—"}
          {:else}
            {metrics && metrics.crestDb !== undefined ? metrics.crestDb.toFixed(1) : "—"}
          {/if}
          <span class="text-[10px] font-normal text-slate-400">dB</span>
        </dd>
      </div>

      <div
        class={`px-2.5 py-2 rounded-md border min-w-0 ${
          soloBox ? "bg-[#0c1420] border-cyan-400/30" : "bg-elevated border-slate-400/15"
        }`}
      >
        <dt class="text-[10.5px] text-slate-400 mb-0.5 truncate">{i18n.t("metrics.dr")}</dt>
        <dd class="m-0 text-[13px] font-semibold font-mono whitespace-nowrap text-slate-100">
          {#if soloBox}
            {selectionMetrics && selectionMetrics.drScore !== undefined && selectionMetrics.drScore >= 0
              ? `DR ${selectionMetrics.drScore.toFixed(1)}`
              : "DR —"}
          {:else}
            {metrics ? `DR ${metrics.drScore.toFixed(1)}` : "DR —"}
          {/if}
        </dd>
      </div>
    </dl>

    <!-- Row 2: Always-on 5-Band Spectral Energy Distribution (full track normally; A-B selection + BP highlight when selected) -->
    <div
      class={`mb-2 px-2 py-2 rounded-md border ${
        soloBox ? "bg-[#0c1420] border-cyan-400/30" : "bg-elevated border-slate-400/15"
      }`}
    >
      <div class="flex items-center justify-between text-[10px] text-slate-400 mb-1.5">
        <span>{i18n.t("sel.bandEnergy")}</span>
        {#if soloBox && selectionMetrics}
          <span class="font-mono text-slate-400">RMS {selectionMetrics.rmsDbfs.toFixed(1)} dB</span>
        {:else if fullTrackBands}
          <span class="font-mono text-slate-500">20 Hz–20 kHz</span>
        {/if}
      </div>
      <div class="flex h-2 w-full rounded-full overflow-hidden bg-slate-900/90 border border-slate-400/15">
        {#each energyBandRows as band (band.key)}
          {#if band.pct > 0.2}
            <div
              class={`${band.color} h-full transition-all duration-150 ${band.inBp ? "opacity-100" : "opacity-25"}`}
              style={`width: ${band.pct.toFixed(2)}%`}
              title={`${band.label} (${band.range}): ${band.pct.toFixed(1)}% · ${band.db.toFixed(1)} dBFS`}
            ></div>
          {/if}
        {/each}
      </div>
      <div class="grid grid-cols-5 gap-0.5 mt-1 text-center font-mono">
        {#each energyBandRows as band (band.key)}
          <div
            class={`leading-tight py-0.5 rounded transition-opacity ${
              soloBox?.hasFreqBand
                ? band.inBp
                  ? "bg-cyan-400/12 ring-1 ring-cyan-400/30"
                  : "opacity-40"
                : ""
            }`}
            title={`${band.label} (${band.range}): ${band.pct.toFixed(1)}% · ${band.db.toFixed(1)} dBFS`}
          >
            <div class={`text-[9px] font-semibold ${band.textCls}`}>{band.label}</div>
            <div class="text-[10px] text-slate-200">
              {hasBandData ? `${band.pct >= 9.95 ? Math.round(band.pct) : band.pct.toFixed(1)}%` : "—"}
            </div>
          </div>
        {/each}
      </div>

      {#if soloBox?.hasFreqBand}
        <div class="mt-2 pt-1.5 border-t border-cyan-400/20 font-mono">
          <div class="flex items-center justify-between gap-2 text-[10.5px]">
            <span class="text-cyan-300 font-semibold whitespace-nowrap">
              BP {formatFreqHz(soloBox.f0)}–{formatFreqHz(soloBox.f1)}
            </span>
            <span class="text-cyan-200 font-semibold shrink-0" title={i18n.t("sel.bpShareTip")}>
              {selectionMetrics?.hasFreqBand ? `${selectionMetrics.bandEnergyPctBox.toFixed(1)}%` : "—"}
            </span>
          </div>
          {#if selectionMetrics?.hasFreqBand}
            <div class="flex items-center justify-between gap-2 mt-1 text-[10px] text-slate-300">
              <span title={i18n.t("sel.bpLufsTip")}>
                <span class="text-slate-500">LUFS</span>
                {selectionMetrics.bandLufs.toFixed(1)}
              </span>
              <span
                class={selectionMetrics.bandTruePeakDbfs > -0.1
                  ? "text-rose-400 font-semibold"
                  : "text-emerald-300"}
                title={i18n.t("sel.bpTpTip")}
              >
                <span class="text-slate-500 font-normal">TP</span>
                {selectionMetrics.bandTruePeakDbfs.toFixed(1)} dB
              </span>
              <span class="text-slate-400">
                <span class="text-slate-500">RMS</span>
                {selectionMetrics.bandRmsDbfs.toFixed(1)}
              </span>
            </div>
          {/if}
        </div>
      {/if}
    </div>

    <!-- Row 3: Peaks & Clips table (CH | RMS | True Peak <-> Peak | Clips) + Overview Clip Pins switch -->
    <div
      class={`rounded-md border overflow-hidden ${
        soloBox ? "bg-[#0c1420] border-cyan-400/30" : "bg-elevated border-slate-400/15"
      }`}
    >
      <div
        class={`flex items-center justify-between gap-2 px-2.5 py-1.5 border-b text-[10.5px] text-slate-400 ${
          soloBox ? "border-cyan-400/20 bg-cyan-950/25" : "border-slate-400/15 bg-[#0d111a]"
        }`}
      >
        <span class="font-medium whitespace-nowrap">{i18n.t("metrics.chTable")}</span>
        <button
          type="button"
          role="switch"
          aria-checked={showOverviewClips}
          class="inline-flex items-center gap-1.5 shrink-0 bg-transparent border-0 p-0 text-[10.5px] text-slate-300 hover:text-white cursor-pointer"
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
      </div>
      {#if !soloBox && clipCount > 0}
        <div
          class="flex items-center justify-between gap-2 px-2.5 py-1 border-b border-rose-400/15 bg-rose-500/8 text-[10.5px]"
        >
          <span
            class="inline-flex items-center gap-1.5 min-w-0 text-rose-200 font-mono tabular-nums truncate"
          >
            <span>
              {clipIdx >= 0
                ? i18n.t("wave.clipJump", { idx: clipIdx + 1, total: clipCount })
                : `${i18n.t("metrics.clipShort")} (${clipCount})`}
            </span>
            {#if activeClipSec !== undefined}
              <span class="text-rose-300/80">· {formatTimeSec(activeClipSec, true)}</span>
            {/if}
          </span>
          <span class="inline-flex items-center gap-1 shrink-0">
            <button
              type="button"
              class="w-4.5 h-4.5 p-0 inline-flex items-center justify-center rounded border border-rose-400/40 bg-rose-500/15 text-rose-200 cursor-pointer hover:bg-rose-500/30"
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
              class="w-4.5 h-4.5 p-0 inline-flex items-center justify-center rounded border border-rose-400/40 bg-rose-500/15 text-rose-200 cursor-pointer hover:bg-rose-500/30"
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
        </div>
      {/if}

      <table class="w-full table-fixed border-collapse text-[11px] font-mono tabular-nums">
        <colgroup>
          <col class="w-9" />
          <col class="w-[24%]" />
          <col class="w-[38%]" />
          <col class="w-[24%]" />
        </colgroup>
        <thead>
          <tr class="text-[10px] text-slate-500 border-b border-slate-400/10">
            <th class="text-left font-medium py-1 pl-2.5 pr-1">CH</th>
            <th class="text-right font-medium py-1 px-1">RMS</th>
            <th class="text-right font-medium py-1 px-1">
              <button
                type="button"
                class="inline-flex items-center justify-end gap-0.5 max-w-full bg-transparent border-0 p-0 text-[10px] font-medium font-mono text-slate-300 hover:text-cyan-300 cursor-pointer transition-colors whitespace-nowrap"
                title={i18n.t("metrics.peakToggle.tip")}
                onclick={togglePeakDisplayMode}
              >
                <span class="truncate">
                  {peakDisplayMode === "tp" ? i18n.t("metrics.tpShort") : i18n.t("metrics.spShort")}
                </span>
                <span class="text-[9px] text-slate-500 shrink-0" aria-hidden="true">⇄</span>
              </button>
            </th>
            <th class="text-right font-medium py-1 pl-1 pr-2.5 truncate">
              {effectiveFloatPcm ? i18n.t("metrics.over0Short") : i18n.t("metrics.clipShort")}
            </th>
          </tr>
        </thead>
        <tbody>
          {#if channelRows.length > 0}
            {#each channelRows as row (row.label)}
              <tr class="border-t border-slate-400/10">
                <td class={`py-1.5 pl-2.5 pr-1 font-semibold ${row.colorCls}`}>{row.label}</td>
                <td class="py-1.5 px-1 text-right text-slate-300">
                  {row.rmsDbfs > -159.5 ? row.rmsDbfs.toFixed(1) : "—"}
                </td>
                <td class="py-1.5 px-1 text-right">
                  <button
                    type="button"
                    class={`bg-transparent border-0 p-0 font-mono text-[11px] cursor-pointer hover:underline ${
                      peakDisplayMode === "tp"
                        ? row.truePeakDbfs > -0.1
                          ? "text-rose-400 font-semibold"
                          : "text-emerald-400"
                        : row.samplePeakDbfs > -0.1
                          ? "text-amber-300 font-semibold"
                          : "text-slate-200"
                    }`}
                    title={`${i18n.t("metrics.tpShort")}: ${row.truePeakDbfs.toFixed(2)} dBTP · ${i18n.t("metrics.spShort")}: ${row.samplePeakDbfs.toFixed(2)} dBFS (${i18n.t("metrics.peakToggle.tip")})`}
                    onclick={togglePeakDisplayMode}
                  >
                    {peakDisplayMode === "tp" ? row.truePeakDbfs.toFixed(2) : row.samplePeakDbfs.toFixed(2)}
                  </button>
                </td>
                <td
                  class={`py-1.5 pl-1 pr-2.5 text-right ${
                    row.clippedSamples > 0
                      ? effectiveFloatPcm
                        ? "text-amber-300 font-semibold"
                        : "text-rose-400 font-semibold"
                      : "text-slate-400"
                  }`}
                >
                  {row.clippedSamples.toLocaleString()}
                </td>
              </tr>
            {/each}
          {:else}
            <tr>
              <td class="py-1.5 pl-2.5 pr-1 text-slate-500">—</td>
              <td class="py-1.5 px-1 text-right text-slate-500">—</td>
              <td class="py-1.5 px-1 text-right text-slate-500">
                {metrics ? metrics.truePeakDbfs.toFixed(2) : "—"}
              </td>
              <td class="py-1.5 pl-1 pr-2.5 text-right text-slate-500">
                {metrics ? metrics.clippedSamples.toLocaleString() : "—"}
              </td>
            </tr>
          {/if}
        </tbody>
      </table>
    </div>

    {#if nonfiniteCount > 0}
      <div
        class="mt-2 px-2.5 py-1.5 rounded-md border border-rose-400/40 bg-rose-500/10 text-rose-200 text-[11px] leading-snug"
      >
        {i18n.t("metrics.nonfiniteRepaired", { count: nonfiniteCount.toLocaleString() })}
      </div>
    {/if}

    {#if auth}
      <div class="mt-2.5 p-2.5 rounded-md bg-[#0d111a] border border-slate-400/15">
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
      </div>
    {/if}
  {/if}
</section>
