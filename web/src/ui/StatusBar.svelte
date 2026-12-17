<script lang="ts">
  import { formatFreqHz, formatTimeSec } from "../bridge/protocol";
  import { i18n } from "../i18n/i18n.svelte";
  import type { CrosshairReadout, RendererDiagnostics } from "../renderer/spectrogram_renderer";

  interface Props {
    hasDoc: boolean;
    crosshair: CrosshairReadout;
    liveMessage: string;
    diag: RendererDiagnostics;
  }

  let { hasDoc, crosshair, liveMessage, diag }: Props = $props();

  const cursorText = $derived.by(() => {
    if (!crosshair.active) {
      return hasDoc ? i18n.t("status.hover") : i18n.t("status.ready");
    }
    const dbStr = crosshair.db !== null ? `${crosshair.db.toFixed(1)} dBFS` : "— dBFS";
    return `T: ${formatTimeSec(crosshair.timeSec, true)}   F: ${formatFreqHz(crosshair.freqHz)} (${crosshair.pitch})   Level: ${dbStr}`;
  });
</script>

<footer class="flex items-center justify-between px-3.5 text-[12.5px] bg-surface border-t border-slate-400/15 text-slate-400">
  <div class="flex items-center gap-3 min-w-0">
    <span class="font-mono whitespace-nowrap">{cursorText}</span>
    <p role="status" class="m-0 text-amber-200 truncate">{liveMessage}</p>
  </div>
  <div class="flex items-center gap-2 shrink-0 font-mono">
    <span>LOD {diag.targetLod}{diag.inflightCount > 0 ? ` (${diag.inflightCount}…)` : ""}</span>
    <span class="opacity-35">|</span>
    <span>{diag.vramMb.toFixed(1)} MB ({diag.cachedTiles})</span>
    <span class="opacity-35">|</span>
    <span>{diag.fps} fps</span>
  </div>
</footer>
