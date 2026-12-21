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
  } from "../../bridge/protocol";
  import { i18n } from "../../i18n/i18n.svelte";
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

  // Remember STFT multi-res preference when switching between Wavelet and STFT
  let preferMultiRes = $state(true);

  const isWaveletFamily = $derived(stft.transformMode === "wavelet" || stft.transformMode === "reassigned");
  const isReassigned2d = $derived(Boolean(stft.reassigned2d) || stft.transformMode === "reassigned");
  const isMultiRes = $derived(stft.transformMode === "multires");
  const isAdaptive = $derived(stft.adaptiveWindow ?? false);
  const adaptiveBias = $derived<AdaptiveBias>(stft.adaptiveBias ?? "balanced");

  $effect(() => {
    if (!isWaveletFamily) {
      preferMultiRes = stft.transformMode === "multires";
    }
  });

  const badgeText = $derived(
    isReassigned2d
      ? i18n.t("mode.reassigned2d.badge")
      : isWaveletFamily
        ? i18n.t("mode.wavelet.badge")
        : isMultiRes
          ? i18n.t("mode.multires.badge")
          : isAdaptive
            ? i18n.t("mode.stftAuto.badge")
            : i18n.t("mode.stft.badge"),
  );

  const displayWin = $derived(isAdaptive ? activeWindowSize || stft.windowSize : stft.windowSize);
  const bandLo = $derived(Math.min(displayWin * 2, MAX_WINDOW_SIZE));
  const bandMid = $derived(displayWin);
  const bandHi = $derived(Math.max(Math.floor(displayWin / 2), 64));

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
      onChange({
        transformMode: isReassigned2d ? "reassigned" : "wavelet",
        reassigned2d: isReassigned2d,
      });
    } else {
      onChange({
        transformMode: preferMultiRes ? "multires" : "stft",
        reassigned2d: isReassigned2d,
      });
    }
  }

  function setSharpenMode(enable2d: boolean): void {
    if (isWaveletFamily) {
      onChange({
        transformMode: enable2d ? "reassigned" : "wavelet",
        reassigned2d: enable2d,
      });
    } else {
      onChange({ reassigned2d: enable2d });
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
</script>

<section class={`border-b border-slate-400/15 ${collapsed ? "pb-2.5 mb-2.5" : "pb-3.5 mb-3.5"}`}>
  <div class={collapsed ? "" : "mb-3"}>
    <SectionHeader title={i18n.t("sec.stft")} {collapsed} onToggle={onToggleCollapse}>
      {#snippet badge()}
        <span
          class={`text-[11px] font-semibold px-2 py-0.5 rounded border ${
            isReassigned2d
              ? "border-violet-400/55 bg-violet-500/20 text-violet-200"
              : isWaveletFamily
                ? "border-sky-400/45 bg-sky-400/15 text-sky-200"
                : isMultiRes
                  ? "border-emerald-400/45 bg-emerald-400/15 text-emerald-200"
                  : isAdaptive
                    ? "border-cyan-400/45 bg-cyan-400/15 text-cyan-200"
                    : "border-slate-400/20 bg-elevated text-slate-400"
          }`}
        >
          {badgeText}
        </span>
      {/snippet}
    </SectionHeader>
  </div>

  {#if !collapsed}
    <!-- 2-Family Transform Engine Switcher: Wavelet | STFT -->
    <div class="mb-2.5">
      <div class="text-[13px] text-slate-300 mb-1.5">{i18n.t("lbl.transformMode")}</div>
      <div
        class="grid grid-cols-2 gap-1 p-1 rounded-lg bg-[#0d1119] border border-slate-400/15"
        role="group"
        aria-label={i18n.t("lbl.transformMode")}
      >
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

    <!-- Unified Time-Frequency Sharpening Switcher: Smooth | 2D Reassign (Shared across Wavelet & STFT) -->
    <div class="mb-2.5">
      <div class="text-[13px] text-slate-300 mb-1.5">{i18n.t("lbl.waveletSharpen")}</div>
      <div
        class="grid grid-cols-2 gap-1 p-1 rounded-lg bg-[#0d1119] border border-slate-400/15"
        role="group"
        aria-label={i18n.t("lbl.waveletSharpen")}
      >
        <button
          type="button"
          class={`min-w-0 truncate py-1.5 px-2 rounded-md text-[12.5px] font-medium cursor-pointer transition-colors whitespace-nowrap ${
            !isReassigned2d
              ? "bg-sky-500/25 border border-sky-400/70 text-sky-100 shadow-xs"
              : "border border-transparent text-slate-400 hover:text-slate-100 hover:bg-hover/60"
          }`}
          aria-pressed={!isReassigned2d}
          title={isWaveletFamily ? i18n.t("mode.wavelet.desc") : i18n.t("mode.stft.tip")}
          onclick={() => setSharpenMode(false)}
        >
          {i18n.t("opt.sharpen.smooth")}
        </button>
        <button
          type="button"
          class={`min-w-0 truncate py-1.5 px-2 rounded-md text-[12.5px] font-medium cursor-pointer transition-colors whitespace-nowrap ${
            isReassigned2d
              ? "bg-violet-500/25 border border-violet-400/70 text-violet-100 shadow-xs"
              : "border border-transparent text-slate-400 hover:text-slate-100 hover:bg-hover/60"
          }`}
          aria-pressed={isReassigned2d}
          title={isWaveletFamily ? i18n.t("mode.reassigned2d.desc") : i18n.t("mode.stftReassign2d.desc")}
          onclick={() => setSharpenMode(true)}
        >
          {i18n.t("opt.sharpen.2d")}
        </button>
      </div>
    </div>

    {#if isWaveletFamily}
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
          <option value={48}>{i18n.t("opt.q.48")}</option>
        </select>
      </div>

      <div class="mb-2.5">
        <label class="block text-[13px] text-slate-300 mb-1.5" for="sel-wbpo">
          {i18n.t("lbl.waveletBpo")}
        </label>
        <select
          id="sel-wbpo"
          class={selectCls}
          value={stft.waveletBinsPerOctave ?? 72}
          onchange={(e) =>
            onChange({ waveletBinsPerOctave: Number((e.currentTarget as HTMLSelectElement).value) })}
        >
          <option value={48}>{i18n.t("opt.bpo.48")}</option>
          <option value={72}>{i18n.t("opt.bpo.72")}</option>
          <option value={96}>{i18n.t("opt.bpo.96")}</option>
        </select>
      </div>

      <div class="mb-2.5">
        <label class="block text-[13px] text-slate-300 mb-1.5" for="sel-vqt">
          {i18n.t("lbl.waveletVqt")}
        </label>
        <select
          id="sel-vqt"
          class={selectCls}
          value={stft.waveletVqtGamma ?? 12}
          onchange={(e) =>
            onChange({ waveletVqtGamma: Number((e.currentTarget as HTMLSelectElement).value) })}
        >
          <option value={0}>{i18n.t("opt.vqt.0")}</option>
          <option value={6}>{i18n.t("opt.vqt.6")}</option>
          <option value={12}>{i18n.t("opt.vqt.12")}</option>
          <option value={20}>{i18n.t("opt.vqt.20")}</option>
        </select>
      </div>
    {:else}
      <!-- STFT Window Strategy: compact unified 2-row card (Multi-Resolution + Adaptive Zoom Window) -->
      <div
        class="mb-2.5 rounded-lg bg-[#0d1119] border border-slate-400/15 divide-y divide-slate-400/10 overflow-hidden"
      >
        <button
          type="button"
          class="w-full flex items-center justify-between gap-2 px-2.5 py-2 text-[12.5px] font-medium cursor-pointer transition-colors text-slate-200 hover:bg-hover/50"
          aria-pressed={isMultiRes}
          title={i18n.t("mode.multires.desc")}
          onclick={toggleMultiRes}
        >
          <span class={`truncate ${isMultiRes ? "text-slate-100" : "text-slate-400"}`}>
            {i18n.t("lbl.multiresOption")}
          </span>
          <span
            class={`inline-flex items-center w-7 h-4 rounded-full p-0.5 shrink-0 transition-colors ${
              isMultiRes ? "bg-emerald-400/75 justify-end" : "bg-slate-600/80 justify-start"
            }`}
          >
            <span class="w-3 h-3 rounded-full bg-white shadow-xs"></span>
          </span>
        </button>
        <button
          type="button"
          class="w-full flex items-center justify-between gap-2 px-2.5 py-2 text-[12.5px] font-medium cursor-pointer transition-colors text-slate-200 hover:bg-hover/50"
          aria-pressed={isAdaptive}
          title={i18n.t("lbl.adaptiveOption.tip")}
          onclick={toggleAdaptive}
        >
          <span class={`truncate ${isAdaptive ? "text-slate-100" : "text-slate-400"}`}>
            {i18n.t("lbl.adaptiveOption")}
          </span>
          <span
            class={`inline-flex items-center w-7 h-4 rounded-full p-0.5 shrink-0 transition-colors ${
              isAdaptive ? "bg-cyan-400/75 justify-end" : "bg-slate-600/80 justify-start"
            }`}
          >
            <span class="w-3 h-3 rounded-full bg-white shadow-xs"></span>
          </span>
        </button>
        {#if isMultiRes}
          <div class="grid grid-cols-3 divide-x divide-emerald-400/15 bg-emerald-400/5 text-center font-mono">
            <div class="py-1.5 px-1">
              <div class="text-[10px] text-slate-400 leading-tight">&lt;750 Hz</div>
              <div class="text-[11px] text-emerald-300 font-medium leading-tight mt-0.5">{bandLo}</div>
            </div>
            <div class="py-1.5 px-1">
              <div class="text-[10px] text-slate-400 leading-tight">750–3 kHz</div>
              <div class="text-[11px] text-emerald-300 font-medium leading-tight mt-0.5">{bandMid}</div>
            </div>
            <div class="py-1.5 px-1">
              <div class="text-[10px] text-slate-400 leading-tight">&gt;3 kHz</div>
              <div class="text-[11px] text-emerald-300 font-medium leading-tight mt-0.5">{bandHi}</div>
            </div>
          </div>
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
          <div
            class="grid grid-cols-3 gap-1 p-1 rounded-lg bg-[#0d1119] border border-slate-400/15"
            role="group"
            aria-label={i18n.t("lbl.adaptiveBias")}
          >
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
            onchange={(e) =>
              onChange({
                zeroPadFactor: Number((e.currentTarget as HTMLSelectElement).value) as 1 | 2 | 4 | 8,
              })}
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
            <label class="block text-[13px] text-slate-300 mb-1.5" for="sel-ws">
              {i18n.t("lbl.windowSize")}
            </label>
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
            <label class="block text-[13px] text-slate-300 mb-1.5" for="sel-zp">
              {i18n.t("lbl.zeroPad")}
            </label>
            <select
              id="sel-zp"
              class={selectCls}
              value={stft.zeroPadFactor}
              onchange={(e) =>
                onChange({
                  zeroPadFactor: Number((e.currentTarget as HTMLSelectElement).value) as 1 | 2 | 4 | 8,
                })}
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
          onchange={(e) =>
            onChange({ windowFn: (e.currentTarget as HTMLSelectElement).value as WindowFunction })}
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
            <output class="text-[12.5px] font-mono text-slate-100" for="rng-kaiser">
              {(stft.kaiserBeta ?? 8.6).toFixed(1)}
            </output>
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
