<script lang="ts">
  import { i18n } from "../i18n/i18n.svelte";
  import type { SliceTilt } from "../renderer/spectrogram_renderer";

  interface Props {
    visible: boolean;
    hasDoc: boolean;
    hasSide: boolean;
    tilt: SliceTilt;
    frozen: boolean;
    onCycleTilt: () => void;
    onToggleFreeze: () => void;
    paneEl?: HTMLElement;
    canvasEl?: HTMLCanvasElement;
  }

  let {
    visible,
    hasDoc,
    hasSide,
    tilt,
    frozen,
    onCycleTilt,
    onToggleFreeze,
    paneEl = $bindable(),
    canvasEl = $bindable(),
  }: Props = $props();
</script>

<aside
  bind:this={paneEl}
  class="w-56 shrink-0 flex flex-col bg-[#0b0e15] border-l border-slate-400/15"
  hidden={!visible}
  aria-label="2D spectrum cross-section"
>
  <div class="flex justify-between items-center gap-1 px-2 py-1 text-[11px] text-slate-400 border-b border-slate-400/15">
    <span class="inline-flex items-center gap-1.5 shrink-0">
      <span class="w-1.5 h-1.5 rounded-full bg-slate-50 inline-block" title={i18n.t("slice.live")}></span>
      <span class="w-1.5 h-1.5 rounded-full bg-amber-500 inline-block" title={i18n.t("slice.peak")}></span>
      <span class="w-1.5 h-1.5 rounded-full bg-sky-400 inline-block" title={i18n.t("slice.avg")}></span>
      {#if hasSide}
        <span class="w-1.5 h-1.5 rounded-full bg-pink-400 inline-block" title={i18n.t("slice.side")}></span>
      {/if}
      <span class="text-slate-300 font-medium">{i18n.t("slice.title")}</span>
    </span>
    <span class="inline-flex items-center gap-1 shrink-0">
      <button
        type="button"
        class={`px-1.5 py-0.5 rounded border text-[10.5px] font-mono cursor-pointer transition-colors ${
          tilt > 0
            ? "border-violet-400/60 bg-violet-500/20 text-violet-200"
            : "border-slate-400/20 bg-elevated text-slate-400 hover:text-slate-100"
        }`}
        title={i18n.t("slice.tilt.tip")}
        onclick={onCycleTilt}
      >
        {tilt > 0 ? `+${tilt}` : "0 dB"}
      </button>
      <button
        type="button"
        class={`px-1.5 py-0.5 rounded border text-[10.5px] font-medium cursor-pointer transition-colors disabled:opacity-40 disabled:cursor-not-allowed ${
          frozen
            ? "border-fuchsia-400/70 bg-fuchsia-500/20 text-fuchsia-200"
            : "border-slate-400/20 bg-elevated text-slate-300 hover:text-white"
        }`}
        disabled={!hasDoc && !frozen}
        aria-pressed={frozen}
        title={i18n.t("slice.freeze.tip")}
        onclick={onToggleFreeze}
      >
        {frozen ? i18n.t("slice.frozen") : i18n.t("slice.freeze")}
      </button>
    </span>
  </div>
  <canvas bind:this={canvasEl} class="block flex-1 w-full min-h-0"></canvas>
</aside>
