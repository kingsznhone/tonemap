<script lang="ts">
  import {
    type AdaptiveBias,
    MAX_LINEAR_FFT_SIZE,
    MAX_WINDOW_SIZE,
    STFT_WINDOW_SIZES,
    type SpectrogramConfig,
    type WindowFunction,
    clampZeroPadForWindow,
    formatWindowDurationMs,
  } from "../bridge/protocol";
  import { i18n } from "../i18n/i18n.svelte";
  import SectionHeader from "./SectionHeader.svelte";

  interface Props {
    stft: SpectrogramConfig;
    sampleRate: number;
    activeWindowSize: number;
    collapsed: boolean;
    onToggleCollapse: () => void;
    onChange: (patch: Partial<SpectrogramConfig>) => void;
  }

  let { stft, sampleRate, activeWindowSize, collapsed, onToggleCollapse, onChange }: Props = $props();

  const selectCls =
    "w-full px-2.5 py-2 rounded-md border border-slate-400/20 bg-elevated text-slate-100 text-[13px] focus-visible:outline-2 focus-visible:outline-sky-400";

  type WaveletSharpenMode = "smooth" | "sswt" | "2d";

  // Remember each family's independent sub-options when switching between Wavelet and STFT
  let preferWaveletSharpen = $state<WaveletSharpenMode>("2d");
  let preferMultiRes = $state(true);
  let preferStftReassign2d = $state(true);

  const isWaveletFamily = $derived(stft.transformMode === "wavelet" || stft.transformMode === "reassigned");
  const isReassigned2d = $derived(stft.reassigned2d ?? false);
  const waveletSharpen = $derived<WaveletSharpenMode>(
    stft.transformMode === "wavelet" && !isReassigned2d
      ? "smooth"
      : isReassigned2d
        ? "2d"
        : "sswt",
  );
  const isMultiRes = $derived(stft.transformMode === "multires");
  const isAdaptive = $derived(stft.adaptiveWindow ?? false);
  const adaptiveBias = $derived<AdaptiveBias>(stft.adaptiveBias ?? "balanced");

  $effect(() => {
    if (isWaveletFamily) {
      preferWaveletSharpen = waveletSharpen;
    } else {
      preferMultiRes = stft.transformMode === "multires";
      preferStftReassign2d = isReassigned2d;
    }
  });

  const badgeText = $derived(
    isReassigned2d
      ? i18n.t("mode.reassigned2d.badge")
      : stft.transformMode === "reassigned"
        ? i18n.t("mode.reassigned.badge")
        : stft.transformMode === "wavelet"
          ? i18n.t("mode.wavelet.badge")
          : stft.transformMode === "multires"
            ? i18n.t("mode.multires.badge")
            : isAdaptive
              ? i18n.t("mode.stftAuto.badge")
              : i18n.t("mode.stft.badge"),
  );

  const displayWin = $derived(isAdaptive ? (activeWindowSize || stft.windowSize) : stft.windowSize);
  const bandLo = $derived(Math.min(displayWin * 2, MAX_WINDOW_SIZE));
  const bandMid = $derived(displayWin);
  const bandHi = $derived(Math.max(Math.floor(displayWin / 2), 64));

  const waveletSharpenOptions: {
    id: WaveletSharpenMode;
    labelKey: "opt.sharpen.smooth" | "opt.sharpen.sswt" | "opt.sharpen.2d";
    tipKey: "mode.wavelet.tip" | "mode.reassigned.tip" | "mode.reassigned2d.tip";
  }[] = [
    { id: "smooth", labelKey: "opt.sharpen.smooth", tipKey: "mode.wavelet.tip" },
    { id: "sswt", labelKey: "opt.sharpen.sswt", tipKey: "mode.reassigned.tip" },
    { id: "2d", labelKey: "opt.sharpen.2d", tipKey: "mode.reassigned2d.tip" },
  ];

  const biasOptions: {
    id: AdaptiveBias;
    labelKey: "opt.bias.balanced" | "opt.bias.transient" | "opt.bias.frequency";
    tipKey: "opt.bias.balanced.tip" | "opt.bias.transient.tip" | "opt.bias.frequency.tip";
  }[] = [
    { id: "balanced", labelKey: "opt.bias.balanced", tipKey: "opt.bias.balanced.tip" },
    { id: "transient", labelKey: "opt.bias.transient", tipKey: "opt.bias.transient.tip" },
    { id: "frequency", labelKey: "opt.bias.frequency", tipKey: "opt.bias.frequency.tip" },
  ];

  function selectFamily(family: "wavelet" | "stft"): void {
    if (family === "wavelet") {
      if (preferWaveletSharpen === "smooth") {
        onChange({ transformMode: "wavelet", reassigned2d: false });
      } else if (preferWaveletSharpen === "2d") {
        onChange({ transformMode: "reassigned", reassigned2d: true });
      } else {
        onChange({ transformMode: "reassigned", reassigned2d: false });
      }
    } else {
      onChange({
        transformMode: preferMultiRes ? "multires" : "stft",
        reassigned2d: preferStftReassign2d,
      });
    }
  }

  function setWaveletSharpen(mode: WaveletSharpenMode): void {
    preferWaveletSharpen = mode;
    if (mode === "smooth") {
      onChange({ transformMode: "wavelet", reassigned2d: false });
    } else if (mode === "2d") {
      onChange({ transformMode: "reassigned", reassigned2d: true });
    } else {
      onChange({ transformMode: "reassigned", reassigned2d: false });
    }
  }

  function toggleMultiRes(): void {
    const next = !isMultiRes;
    preferMultiRes = next;
    onChange({ transformMode: next ? "multires" : "stft" });
  }

  function toggleAdaptive(): void {
    const next = !isAdaptive;
    if (!next) {
      onChange({
        adaptiveWindow: false,
        zeroPadFactor: clampZeroPadForWindow(stft.windowSize, stft.zeroPadFactor),
      });
    } else {
      onChange({ adaptiveWindow: true });
    }
  }

  function toggleStftReassign2d(): void {
    const next = !isReassigned2d;
    preferStftReassign2d = next;
    onChange({ reassigned2d: next });
  }
</script>

<section class={`border-b border-slate-400/15 ${collapsed ? "pb-2.5 mb-2.5" : "pb-3.5 mb-3.5"}`}>
  <div class={collapsed ? "" : "mb-3"}>
    <SectionHeader title={i18n.t("sec.stft")} {collapsed} onToggle={onToggleCollapse}>
      {#snippet badge()}
        <span class={`text-[11px] font-semibold px-2 py-0.5 rounded border ${
          isReassigned2d
            ? "border-violet-400/55 bg-violet-500/20 text-violet-200"
            : stft.transformMode === "reassigned"
              ? "border-fuchsia-400/50 bg-fuchsia-400/15 text-fuchsia-200"
              : stft.transformMode === "wavelet"
                ? "border-sky-400/45 bg-sky-400/15 text-sky-200"
                : stft.transformMode === "multires"
                  ? "border-emerald-400/45 bg-emerald-400/15 text-emerald-200"
                  : isAdaptive
                    ? "border-cyan-400/45 bg-cyan-400/15 text-cyan-200"
                    : "border-slate-400/20 bg-elevated text-slate-400"
        }`}>
          {badgeText}
        </span>
      {/snippet}
    </SectionHeader>
  </div>

  {#if !collapsed}

  <!-- 2-Family Transform Engine Switcher: Wavelet | STFT -->
  <div class="mb-2.5">
    <div class="text-[13px] text-slate-300 mb-1.5">{i18n.t("lbl.transformMode")}</div>
    <div class="grid grid-cols-2 gap-1 p-1 rounded-lg bg-[#0d1119] border border-slate-400/15" role="group" aria-label={i18n.t("lbl.transformMode")}>
      <button
        type="button"
        class={`min-w-0 truncate py-1.5 px-2 rounded-md text-[12.5px] font-medium cursor-pointer transition-colors whitespace-nowrap ${
          isWaveletFamily
            ? "bg-amber-500/25 border border-amber-500/70 text-amber-100 shadow-xs"
            : "border border-transparent text-slate-400 hover:text-slate-100 hover:bg-hover/60"
        }`}
        aria-pressed={isWaveletFamily}
        title={i18n.t("mode.wavelet.tip")}
        onclick={() => selectFamily("wavelet")}
      >
        {i18n.t("mode.wavelet")}
      </button>
      <button
        type="button"
        class={`min-w-0 truncate py-1.5 px-2 rounded-md text-[12.5px] font-medium cursor-pointer transition-colors whitespace-nowrap ${
          !isWaveletFamily
            ? "bg-amber-500/25 border border-amber-500/70 text-amber-100 shadow-xs"
            : "border border-transparent text-slate-400 hover:text-slate-100 hover:bg-hover/60"
        }`}
        aria-pressed={!isWaveletFamily}
        title={i18n.t("mode.stft.tip")}
        onclick={() => selectFamily("stft")}
      >
        {i18n.t("mode.stft")}
      </button>
    </div>
  </div>

  {#if isWaveletFamily}
    <!-- Wavelet Sharpening Mode: Smooth | SSWT 1D (Default) | 2D Reassign -->
    <div class="mb-3">
      <div class="text-[13px] text-slate-300 mb-1.5">{i18n.t("lbl.waveletSharpen")}</div>
      <div class="grid grid-cols-3 gap-1 p-1 rounded-lg bg-[#0d1119] border border-slate-400/15" role="group" aria-label={i18n.t("lbl.waveletSharpen")}>
        {#each waveletSharpenOptions as opt (opt.id)}
          <button
            type="button"
            class={`min-w-0 truncate py-1.5 px-1.5 rounded-md text-[12px] font-medium cursor-pointer transition-colors whitespace-nowrap ${
              waveletSharpen === opt.id
                ? opt.id === "2d"
                  ? "bg-violet-500/25 border border-violet-400/70 text-violet-100 shadow-xs"
                  : opt.id === "sswt"
                    ? "bg-fuchsia-500/25 border border-fuchsia-400/70 text-fuchsia-100 shadow-xs"
                    : "bg-sky-500/25 border border-sky-400/70 text-sky-100 shadow-xs"
                : "border border-transparent text-slate-400 hover:text-slate-100 hover:bg-hover/60"
            }`}
            aria-pressed={waveletSharpen === opt.id}
            title={i18n.t(opt.tipKey)}
            onclick={() => setWaveletSharpen(opt.id)}
          >
            {i18n.t(opt.labelKey)}
          </button>
        {/each}
      </div>
      <p class={`mt-1.5 mb-0 text-[11.5px] leading-relaxed ${
        waveletSharpen === "2d"
          ? "text-violet-300/85"
          : waveletSharpen === "sswt"
            ? "text-fuchsia-300/85"
            : "text-sky-300/85"
      }`}>
        {waveletSharpen === "2d"
          ? i18n.t("mode.reassigned2d.desc")
          : waveletSharpen === "sswt"
            ? i18n.t("mode.reassigned.desc")
            : i18n.t("mode.wavelet.desc")}
      </p>
    </div>

    <div class="mb-2.5">
      <label class="block text-[13px] text-slate-300 mb-1.5" for="sel-wq">{i18n.t("lbl.waveletQ")}</label>
      <select
        id="sel-wq"
        class={selectCls}
        value={stft.waveletQ ?? 24}
        onchange={(e) => onChange({ waveletQ: Number((e.currentTarget as HTMLSelectElement).value) })}
      >
        <option value={12}>{i18n.t("opt.q.12")}</option>
        <option value={24}>{i18n.t("opt.q.24")}</option>
        <option value={36}>{i18n.t("opt.q.36")}</option>
      </select>
    </div>

    <div class="mb-2.5">
      <label class="block text-[13px] text-slate-300 mb-1.5" for="sel-wbpo">{i18n.t("lbl.waveletBpo")}</label>
      <select
        id="sel-wbpo"
        class={selectCls}
        value={stft.waveletBinsPerOctave ?? 48}
        onchange={(e) => onChange({ waveletBinsPerOctave: Number((e.currentTarget as HTMLSelectElement).value) })}
      >
        <option value={24}>{i18n.t("opt.bpo.24")}</option>
        <option value={48}>{i18n.t("opt.bpo.48")}</option>
        <option value={72}>{i18n.t("opt.bpo.72")}</option>
      </select>
    </div>

    <div class="mb-2.5">
      <label class="block text-[13px] text-slate-300 mb-1.5" for="sel-vqt">{i18n.t("lbl.waveletVqt")}</label>
      <select
        id="sel-vqt"
        class={selectCls}
        value={stft.waveletVqtGamma ?? 12}
        onchange={(e) => onChange({ waveletVqtGamma: Number((e.currentTarget as HTMLSelectElement).value) })}
      >
        <option value={12}>{i18n.t("opt.vqt.12")}</option>
        <option value={20}>{i18n.t("opt.vqt.20")}</option>
        <option value={0}>{i18n.t("opt.vqt.0")}</option>
      </select>
    </div>
  {:else}
    <!-- STFT Enhancement Toggle 1: 3-Band Multi-Resolution -->
    <div class="mb-2">
      <button
        type="button"
        class={`w-full flex items-center justify-between gap-2 px-2.5 py-2 rounded-md border text-[12.5px] font-medium cursor-pointer transition-colors ${
          isMultiRes
            ? "border-emerald-400/50 bg-emerald-400/12 text-emerald-100"
            : "border-slate-400/20 bg-elevated text-slate-300 hover:bg-hover/70"
        }`}
        aria-pressed={isMultiRes}
        title={i18n.t("mode.multires.tip")}
        onclick={toggleMultiRes}
      >
        <span class="truncate">{i18n.t("lbl.multiresOption")}</span>
        <span class={`inline-flex items-center w-8 h-4.5 rounded-full p-0.5 shrink-0 transition-colors ${
          isMultiRes ? "bg-emerald-400/75 justify-end" : "bg-slate-600/80 justify-start"
        }`}>
          <span class="w-3.5 h-3.5 rounded-full bg-white shadow-xs"></span>
        </span>
      </button>
    </div>

    <!-- STFT Enhancement Toggle 2: Per-LOD Adaptive Window -->
    <div class="mb-2">
      <button
        type="button"
        class={`w-full flex items-center justify-between gap-2 px-2.5 py-2 rounded-md border text-[12.5px] font-medium cursor-pointer transition-colors ${
          isAdaptive
            ? "border-cyan-400/50 bg-cyan-400/12 text-cyan-100"
            : "border-slate-400/20 bg-elevated text-slate-300 hover:bg-hover/70"
        }`}
        aria-pressed={isAdaptive}
        title={i18n.t("lbl.adaptiveOption.tip")}
        onclick={toggleAdaptive}
      >
        <span class="truncate">{i18n.t("lbl.adaptiveOption")}</span>
        <span class={`inline-flex items-center w-8 h-4.5 rounded-full p-0.5 shrink-0 transition-colors ${
          isAdaptive ? "bg-cyan-400/75 justify-end" : "bg-slate-600/80 justify-start"
        }`}>
          <span class="w-3.5 h-3.5 rounded-full bg-white shadow-xs"></span>
        </span>
      </button>
    </div>

    <!-- STFT Enhancement Toggle 3: 2D Time-Frequency Reassignment (OFF by default) -->
    <div class="mb-2.5">
      <button
        type="button"
        class={`w-full flex items-center justify-between gap-2 px-2.5 py-2 rounded-md border text-[12.5px] font-medium cursor-pointer transition-colors ${
          isReassigned2d
            ? "border-violet-400/55 bg-violet-500/15 text-violet-100"
            : "border-slate-400/20 bg-elevated text-slate-300 hover:bg-hover/70"
        }`}
        aria-pressed={isReassigned2d}
        title={i18n.t("lbl.stftReassign2d.tip")}
        onclick={toggleStftReassign2d}
      >
        <span class="truncate">{i18n.t("lbl.stftReassign2d")}</span>
        <span class={`inline-flex items-center w-8 h-4.5 rounded-full p-0.5 shrink-0 transition-colors ${
          isReassigned2d ? "bg-violet-400/80 justify-end" : "bg-slate-600/80 justify-start"
        }`}>
          <span class="w-3.5 h-3.5 rounded-full bg-white shadow-xs"></span>
        </span>
      </button>

      {#if isReassigned2d}
        <p class="mt-1.5 mb-0 text-[11.5px] leading-relaxed text-violet-300/85">{i18n.t("mode.stftReassign2d.desc")}</p>
      {/if}

      {#if isMultiRes}
        <div class="mt-1.5 px-2 py-1 rounded bg-[#0d1119] border border-emerald-400/20 text-[11px] font-mono text-emerald-200/90 truncate">
          {i18n.t("lbl.bandSplit", { lo: bandLo, mid: bandMid, hi: bandHi })}
        </div>
        <p class="mt-1.5 mb-0 text-[11.5px] leading-relaxed text-slate-400">{i18n.t("mode.multires.desc")}</p>
      {/if}
    </div>

    {#if isAdaptive}
      <!-- Adaptive Priority Switcher (replaces manual Window Size dropdown) -->
      <div class="mb-2.5">
        <div class="flex items-center justify-between gap-2 mb-1.5">
          <span class="text-[13px] text-slate-300">{i18n.t("lbl.adaptiveBias")}</span>
          <span class="text-[11px] font-mono text-cyan-200/90">
            {i18n.t("lbl.activeWindow")}: {displayWin} ({formatWindowDurationMs(displayWin, sampleRate)})
          </span>
        </div>
        <div class="grid grid-cols-3 gap-1 p-1 rounded-lg bg-[#0d1119] border border-slate-400/15" role="group" aria-label={i18n.t("lbl.adaptiveBias")}>
          {#each biasOptions as opt (opt.id)}
            <button
              type="button"
              class={`min-w-0 truncate py-1.5 px-1.5 rounded-md text-[12px] font-medium cursor-pointer transition-colors whitespace-nowrap ${
                adaptiveBias === opt.id
                  ? "bg-cyan-500/25 border border-cyan-400/70 text-cyan-100 shadow-xs"
                  : "border border-transparent text-slate-400 hover:text-slate-100 hover:bg-hover/60"
              }`}
              aria-pressed={adaptiveBias === opt.id}
              title={i18n.t(opt.tipKey)}
              onclick={() => onChange({ adaptiveBias: opt.id })}
            >
              {i18n.t(opt.labelKey)}
            </button>
          {/each}
        </div>
      </div>

      <div class="mb-2.5">
        <label class="block text-[13px] text-slate-300 mb-1.5" for="sel-zp">{i18n.t("lbl.zeroPad")}</label>
        <select
          id="sel-zp"
          class={selectCls}
          value={stft.zeroPadFactor}
          onchange={(e) => onChange({ zeroPadFactor: Number((e.currentTarget as HTMLSelectElement).value) as 1 | 2 | 4 | 8 })}
        >
          <option value={1}>{i18n.t("opt.zeroPad1")}</option>
          <option value={2}>2×</option>
          <option value={4}>4×</option>
          <option value={8}>8×</option>
        </select>
      </div>
    {:else}
      <div class="grid grid-cols-[1.35fr_1fr] gap-2 mb-2.5">
        <div>
          <label class="block text-[13px] text-slate-300 mb-1.5" for="sel-ws">{i18n.t("lbl.windowSize")}</label>
          <select
            id="sel-ws"
            class={selectCls}
            value={stft.windowSize}
            onchange={(e) => {
              const ws = Number((e.currentTarget as HTMLSelectElement).value);
              onChange({ windowSize: ws, zeroPadFactor: clampZeroPadForWindow(ws, stft.zeroPadFactor) });
            }}
          >
            {#each STFT_WINDOW_SIZES as ws (ws)}
              <option value={ws}>{ws} ({formatWindowDurationMs(ws, sampleRate)})</option>
            {/each}
          </select>
        </div>
        <div>
          <label class="block text-[13px] text-slate-300 mb-1.5" for="sel-zp">{i18n.t("lbl.zeroPad")}</label>
          <select
            id="sel-zp"
            class={selectCls}
            value={stft.zeroPadFactor}
            onchange={(e) => onChange({ zeroPadFactor: Number((e.currentTarget as HTMLSelectElement).value) as 1 | 2 | 4 | 8 })}
          >
            <option value={1}>{i18n.t("opt.zeroPad1")}</option>
            <option value={2} disabled={stft.windowSize * 2 > MAX_LINEAR_FFT_SIZE}>2×</option>
            <option value={4} disabled={stft.windowSize * 4 > MAX_LINEAR_FFT_SIZE}>4×</option>
            <option value={8} disabled={stft.windowSize * 8 > MAX_LINEAR_FFT_SIZE}>8×</option>
          </select>
        </div>
      </div>
    {/if}

    <div class="mb-2.5">
      <label class="block text-[13px] text-slate-300 mb-1.5" for="sel-wf">{i18n.t("lbl.windowFn")}</label>
      <select
        id="sel-wf"
        class={selectCls}
        value={stft.windowFn}
        onchange={(e) => onChange({ windowFn: (e.currentTarget as HTMLSelectElement).value as WindowFunction })}
      >
        <option value="hann">{i18n.t("opt.win.hann")}</option>
        <option value="blackman_harris">{i18n.t("opt.win.bh")}</option>
        <option value="kaiser">{i18n.t("opt.win.kaiser")}</option>
        <option value="hamming">{i18n.t("opt.win.hamming")}</option>
        <option value="flat_top">{i18n.t("opt.win.flattop")}</option>
      </select>
    </div>

    {#if stft.windowFn === "kaiser"}
      <div class="mb-2.5">
        <div class="flex justify-between items-baseline mb-1">
          <label class="text-[13px] text-slate-300" for="rng-kaiser">{i18n.t("lbl.kaiserBeta")}</label>
          <output class="text-[12.5px] font-mono text-slate-100" for="rng-kaiser">{(stft.kaiserBeta ?? 8.6).toFixed(1)}</output>
        </div>
        <input
          type="range"
          id="rng-kaiser"
          class="w-full cursor-pointer"
          min="2.0"
          max="16.0"
          step="0.2"
          value={stft.kaiserBeta ?? 8.6}
          oninput={(e) => onChange({ kaiserBeta: Number((e.currentTarget as HTMLInputElement).value) })}
        />
      </div>
    {/if}
  {/if}

  <div>
    <label class="block text-[13px] text-slate-300 mb-1.5" for="sel-ov">{i18n.t("lbl.overlap")}</label>
    <select
      id="sel-ov"
      class={selectCls}
      value={stft.overlapRatio}
      onchange={(e) => onChange({ overlapRatio: Number((e.currentTarget as HTMLSelectElement).value) })}
    >
      <option value={0.5}>50%</option>
      <option value={0.75}>{i18n.t("opt.overlap75")}</option>
      <option value={0.875}>87.5%</option>
      <option value={0.9375}>{i18n.t("opt.overlap9375")}</option>
    </select>
  </div>
  {/if}
</section>
