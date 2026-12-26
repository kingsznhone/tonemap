<script lang="ts">
  import { type ComputeBackendInfo, formatFreqHz, formatTimeSec } from "../../bridge/protocol";
  import { i18n } from "../../i18n/i18n.svelte";
  import type { CrosshairReadout, RendererDiagnostics } from "../../renderer/spectrogram_renderer";

  interface Props {
    hasDoc: boolean;
    isWaveformMode?: boolean;
    crosshair: CrosshairReadout;
    liveMessage: string;
    diag: RendererDiagnostics;
    computeBackend?: ComputeBackendInfo | null;
  }

  let {
    hasDoc,
    isWaveformMode = false,
    crosshair,
    liveMessage,
    diag,
    computeBackend = null,
  }: Props = $props();

  let footerEl: HTMLElement | undefined;
  let hoverGuide = $state("");

  function extractHint(node: EventTarget | null): string {
    if (!(node instanceof Element)) return "";
    if (footerEl && footerEl.contains(node)) return "";
    const el = node.closest("[data-hint], [title]");
    if (!el || (footerEl && footerEl.contains(el))) return "";
    const text = (el.getAttribute("data-hint") || el.getAttribute("title") || "").trim();
    return text.replace(/\s+/g, " ");
  }

  $effect(() => {
    const onPointerOver = (ev: PointerEvent) => {
      hoverGuide = extractHint(ev.target);
    };
    const onPointerOut = (ev: PointerEvent) => {
      hoverGuide = extractHint(ev.relatedTarget);
    };
    const onFocusIn = (ev: FocusEvent) => {
      const hint = extractHint(ev.target);
      if (hint) hoverGuide = hint;
    };
    const onFocusOut = (ev: FocusEvent) => {
      hoverGuide = extractHint(ev.relatedTarget);
    };
    const onClear = () => {
      hoverGuide = "";
    };

    document.addEventListener("pointerover", onPointerOver, { passive: true });
    document.addEventListener("pointerout", onPointerOut, { passive: true });
    document.addEventListener("focusin", onFocusIn, { passive: true });
    document.addEventListener("focusout", onFocusOut, { passive: true });
    document.addEventListener("pointerleave", onClear, { passive: true });
    window.addEventListener("blur", onClear);
    return () => {
      document.removeEventListener("pointerover", onPointerOver);
      document.removeEventListener("pointerout", onPointerOut);
      document.removeEventListener("focusin", onFocusIn);
      document.removeEventListener("focusout", onFocusOut);
      document.removeEventListener("pointerleave", onClear);
      window.removeEventListener("blur", onClear);
    };
  });

  const backendBadge = $derived.by(() => {
    if (!computeBackend) return null;
    if (computeBackend.kind === "cpu") {
      return {
        short: "CPU",
        title: computeBackend.deviceName || "CPU (AVX2/PFFFT)",
        cls: "text-slate-400 border-slate-500/30 bg-slate-500/10",
      };
    }
    const clean = computeBackend.deviceName
      .replace(/^NVIDIA\s+GeForce\s+/i, "")
      .replace(/^AMD\s+Radeon(\(TM\))?\s+/i, "Radeon ")
      .replace(/^Intel(\(R\))?\s+/i, "Intel ")
      .replace(/\s+Laptop\s+GPU$/i, "")
      .trim();
    const shortName = clean.length > 22 ? `${clean.slice(0, 21)}…` : clean;
    const isDiscrete = computeBackend.kind === "vulkan_discrete";
    return {
      short: `VK · ${shortName}`,
      title: `Vulkan ${computeBackend.apiVersion} — ${computeBackend.deviceName} (${isDiscrete ? "Discrete GPU" : "Integrated GPU"})`,
      cls: isDiscrete
        ? "text-emerald-300 border-emerald-400/35 bg-emerald-500/10"
        : "text-sky-300 border-sky-400/35 bg-sky-500/10",
    };
  });

  const cursorText = $derived.by(() => {
    if (!crosshair.active) {
      if (!hasDoc) return i18n.t("status.ready");
      return isWaveformMode ? i18n.t("status.hoverWave") : i18n.t("status.hover");
    }
    if (isWaveformMode || (crosshair.waveAmp !== undefined && crosshair.waveAmp !== null)) {
      if (crosshair.waveAmp !== undefined && crosshair.waveAmp !== null) {
        const sign = crosshair.waveAmp > 0 ? "+" : "";
        const ampStr = `${sign}${crosshair.waveAmp.toFixed(4)}`;
        const dbStr =
          crosshair.db !== null ? `${crosshair.db > 0 ? "+" : ""}${crosshair.db.toFixed(1)} dBFS` : "-∞ dBFS";
        const lane = crosshair.waveLane ? `${crosshair.waveLane}: ` : "";
        return `T: ${formatTimeSec(crosshair.timeSec, true)}   ${lane}${ampStr} (${dbStr})`;
      }
      return `T: ${formatTimeSec(crosshair.timeSec, true)}   Level: — dBFS`;
    }
    const dbStr = crosshair.db !== null ? `${crosshair.db.toFixed(1)} dBFS` : "— dBFS";
    return `T: ${formatTimeSec(crosshair.timeSec, true)}   F: ${formatFreqHz(crosshair.freqHz)} (${crosshair.pitch})   Level: ${dbStr}`;
  });
</script>

<footer
  bind:this={footerEl}
  class="flex items-center justify-between gap-3 px-3.5 text-[12.5px] bg-surface border-t border-slate-400/15 text-slate-400 overflow-hidden"
>
  <div class="flex items-center gap-3 min-w-0 flex-1 overflow-hidden">
    {#if crosshair.active}
      <span class="font-mono truncate shrink-0 max-w-full">{cursorText}</span>
    {:else if hoverGuide}
      <span class="inline-flex items-center gap-1.5 text-sky-200/95 truncate min-w-0 max-w-full">
        <span class="w-1.5 h-1.5 rounded-full bg-sky-400 shrink-0" aria-hidden="true"></span>
        <span class="truncate">{hoverGuide}</span>
      </span>
    {:else}
      <span class="font-mono truncate shrink-0 max-w-full">{cursorText}</span>
    {/if}
    {#if liveMessage && (!hoverGuide || crosshair.active)}
      <p role="status" class="m-0 text-amber-200 truncate min-w-0">{liveMessage}</p>
    {/if}
  </div>
  <div class="flex items-center gap-2 shrink-0 font-mono tabular-nums">
    {#if backendBadge}
      <span
        class={`hidden xl:inline-flex px-1.5 py-0.5 rounded border text-[11px] leading-none ${backendBadge.cls}`}
        title={backendBadge.title}
      >
        {backendBadge.short}
      </span>
      <span class="hidden xl:inline opacity-35">|</span>
    {/if}
    <span class="inline-block w-[6ch] text-left">LOD {diag.targetLod}</span>
    <span class="hidden lg:inline opacity-35">|</span>
    <span class="hidden lg:inline-block min-w-[13ch] text-right">
      {diag.vramMb.toFixed(1)} MB ({diag.cachedTiles})
    </span>
    <span class="opacity-35">|</span>
    <span class="inline-block w-[7ch] text-right">{diag.fps} fps</span>
  </div>
</footer>
