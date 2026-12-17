<script lang="ts">
  import type { ChannelMode, SpectrogramConfig, TransformMode, WindowFunction } from "../bridge/protocol";
  import { i18n } from "../i18n/i18n.svelte";

  interface Props {
    stft: SpectrogramConfig;
    onChange: (patch: Partial<SpectrogramConfig>) => void;
  }

  let { stft, onChange }: Props = $props();

  const selectCls =
    "w-full px-2.5 py-2 rounded-md border border-slate-400/20 bg-elevated text-slate-100 text-[13px] focus-visible:outline-2 focus-visible:outline-sky-400";

  const modes: {
    id: TransformMode;
    labelKey: "mode.stft" | "mode.multires" | "mode.wavelet" | "mode.reassigned";
    tipKey: "mode.stft.tip" | "mode.multires.tip" | "mode.wavelet.tip" | "mode.reassigned.tip";
  }[] = [
    { id: "reassigned", labelKey: "mode.reassigned", tipKey: "mode.reassigned.tip" },
    { id: "wavelet", labelKey: "mode.wavelet", tipKey: "mode.wavelet.tip" },
    { id: "stft", labelKey: "mode.stft", tipKey: "mode.stft.tip" },
    { id: "multires", labelKey: "mode.multires", tipKey: "mode.multires.tip" },
  ];

  const badgeText = $derived(
    stft.transformMode === "reassigned"
      ? i18n.t("mode.reassigned.badge")
      : stft.transformMode === "wavelet"
        ? i18n.t("mode.wavelet.badge")
        : stft.transformMode === "multires"
          ? i18n.t("mode.multires.badge")
          : i18n.t("mode.stft.badge"),
  );
</script>

<section class="pb-3.5 mb-3.5 border-b border-slate-400/15">
  <div class="flex items-center justify-between mb-3">
    <h2 class="text-xs font-bold uppercase tracking-wider text-slate-400 m-0">{i18n.t("sec.stft")}</h2>
    <span class={`text-[11px] font-semibold px-2 py-0.5 rounded border ${
      stft.transformMode === "reassigned"
        ? "border-fuchsia-400/50 bg-fuchsia-400/15 text-fuchsia-200"
        : stft.transformMode === "wavelet"
          ? "border-sky-400/45 bg-sky-400/15 text-sky-200"
          : stft.transformMode === "multires"
            ? "border-emerald-400/45 bg-emerald-400/15 text-emerald-200"
            : "border-slate-400/20 bg-elevated text-slate-400"
    }`}>
      {badgeText}
    </span>
  </div>

  <!-- Transform Mode 2x2 Grid Switcher -->
  <div class="mb-3">
    <div class="text-[13px] text-slate-300 mb-1.5">{i18n.t("lbl.transformMode")}</div>
    <div class="grid grid-cols-2 gap-1 p-1 rounded-lg bg-[#0d1119] border border-slate-400/15" role="group" aria-label={i18n.t("lbl.transformMode")}>
      {#each modes as m (m.id)}
        <button
          type="button"
          class={`min-w-0 truncate py-1.5 px-2 rounded-md text-[12.5px] font-medium cursor-pointer transition-colors whitespace-nowrap ${
            stft.transformMode === m.id
              ? "bg-amber-500/25 border border-amber-500/70 text-amber-100 shadow-xs"
              : "border border-transparent text-slate-400 hover:text-slate-100 hover:bg-hover/60"
          }`}
          aria-pressed={stft.transformMode === m.id}
          title={i18n.t(m.tipKey)}
          onclick={() => onChange({ transformMode: m.id })}
        >
          {i18n.t(m.labelKey)}
        </button>
      {/each}
    </div>
    {#if stft.transformMode === "multires"}
      <p class="mt-2 mb-0 text-[11.5px] leading-relaxed text-slate-400">{i18n.t("mode.multires.desc")}</p>
    {:else if stft.transformMode === "wavelet"}
      <p class="mt-2 mb-0 text-[11.5px] leading-relaxed text-sky-300/85">{i18n.t("mode.wavelet.desc")}</p>
    {:else if stft.transformMode === "reassigned"}
      <p class="mt-2 mb-0 text-[11.5px] leading-relaxed text-fuchsia-300/85">{i18n.t("mode.reassigned.desc")}</p>
    {/if}
  </div>

  {#if stft.transformMode === "stft"}
    <div class="grid grid-cols-2 gap-2.5 mb-2.5">
      <div>
        <label class="block text-[13px] text-slate-300 mb-1.5" for="sel-ws">{i18n.t("lbl.windowSize")}</label>
        <select
          id="sel-ws"
          class={selectCls}
          value={stft.windowSize}
          onchange={(e) => onChange({ windowSize: Number((e.currentTarget as HTMLSelectElement).value) })}
        >
          {#each [512, 1024, 2048, 4096, 8192, 16384] as ws (ws)}
            <option value={ws}>{ws}</option>
          {/each}
        </select>
      </div>
      <div>
        <label class="block text-[13px] text-slate-300 mb-1.5" for="sel-zp">{i18n.t("lbl.zeroPad")}</label>
        <select
          id="sel-zp"
          class={selectCls}
          value={stft.zeroPadFactor}
          onchange={(e) => onChange({ zeroPadFactor: Number((e.currentTarget as HTMLSelectElement).value) as 1 | 2 | 4 })}
        >
          <option value={1}>{i18n.t("opt.zeroPad1")}</option>
          <option value={2}>2×</option>
          <option value={4}>4×</option>
        </select>
      </div>
    </div>
  {/if}

  {#if stft.transformMode === "wavelet" || stft.transformMode === "reassigned"}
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
  {:else}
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

  <div class="mb-2.5">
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

  <div>
    <div class="text-[13px] text-slate-300 mb-1.5">{i18n.t("lbl.channel")}</div>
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
                ? "bg-pink-500/20 border border-pink-400/70 text-pink-100"
                : ch.id === "stereo_pan"
                  ? "bg-cyan-500/20 border border-cyan-400/70 text-cyan-100"
                  : "bg-amber-500/25 border border-amber-500/70 text-amber-100"
              : "border border-transparent text-slate-400 hover:text-slate-100 hover:bg-hover/60"
          }`}
          aria-pressed={stft.channelMode === ch.id}
          title={i18n.t(ch.tipKey)}
          onclick={() => onChange({ channelMode: ch.id })}
        >
          {i18n.t(ch.shortKey)}
        </button>
      {/each}
    </div>
  </div>
</section>
