<script lang="ts">
  import { i18n } from "../i18n/i18n.svelte";

  interface Props {
    visible: boolean;
    paneEl?: HTMLElement;
    canvasEl?: HTMLCanvasElement;
  }

  let { visible, paneEl = $bindable(), canvasEl = $bindable() }: Props = $props();
</script>

<aside
  bind:this={paneEl}
  class="w-48 shrink-0 flex flex-col bg-[#0b0e15] border-l border-slate-400/15"
  hidden={!visible}
  aria-label="2D spectrum cross-section"
>
  <div class="flex justify-between items-center px-2.5 py-1.5 text-xs text-slate-400 border-b border-slate-400/15">
    <span>{i18n.t("slice.title")}</span>
    <span class="inline-flex items-center gap-1.5 text-[11px]">
      <span class="w-1.5 h-1.5 rounded-full bg-slate-50 inline-block"></span>{i18n.t("slice.live")}
      <span class="w-1.5 h-1.5 rounded-full bg-amber-500 inline-block"></span>{i18n.t("slice.peak")}
      <span class="w-1.5 h-1.5 rounded-full bg-sky-400 inline-block"></span>{i18n.t("slice.avg")}
    </span>
  </div>
  <canvas bind:this={canvasEl} class="block flex-1 w-full min-h-0"></canvas>
</aside>
