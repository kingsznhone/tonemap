<script lang="ts">
  import Download from "@lucide/svelte/icons/download";
  import FolderOpen from "@lucide/svelte/icons/folder-open";
  import Pause from "@lucide/svelte/icons/pause";
  import Play from "@lucide/svelte/icons/play";
  import RotateCcw from "@lucide/svelte/icons/rotate-ccw";
  import ZoomIn from "@lucide/svelte/icons/zoom-in";
  import ZoomOut from "@lucide/svelte/icons/zoom-out";
  import type { AudioDocumentMeta, FrequencyScale } from "../bridge/protocol";
  import { i18n } from "../i18n/i18n.svelte";

  interface Props {
    doc: AudioDocumentMeta | null;
    playing: boolean;
    hasSolo: boolean;
    freqScale: FrequencyScale;
    stereoPanMode: boolean;
    showHarmonics: boolean;
    showGrid: boolean;
    showEnvelope: boolean;
    showWaveStrip: boolean;
    showSlice: boolean;
    showInspector: boolean;
    onOpen: () => void;
    onExport: () => void;
    onTogglePlay: () => void;
    onClearSolo: () => void;
    onSetScale: (scale: FrequencyScale) => void;
    onZoomIn: () => void;
    onZoomOut: () => void;
    onResetZoom: () => void;
    onToggleStereoPan: () => void;
    onToggleHarmonics: () => void;
    onToggleGrid: () => void;
    onToggleEnvelope: () => void;
    onToggleWaveStrip: () => void;
    onToggleSlice: () => void;
    onToggleInspector: () => void;
    onToggleLocale: () => void;
  }

  let {
    doc,
    playing,
    hasSolo,
    freqScale,
    stereoPanMode,
    showHarmonics,
    showGrid,
    showEnvelope,
    showWaveStrip,
    showSlice,
    showInspector,
    onOpen,
    onExport,
    onTogglePlay,
    onClearSolo,
    onSetScale,
    onZoomIn,
    onZoomOut,
    onResetZoom,
    onToggleStereoPan,
    onToggleHarmonics,
    onToggleGrid,
    onToggleEnvelope,
    onToggleWaveStrip,
    onToggleSlice,
    onToggleInspector,
    onToggleLocale,
  }: Props = $props();

  let toolbarEl: HTMLDivElement | undefined;

  // Derived file badge automatically stays in sync with BOTH doc changes AND language switches!
  const fileBadgeText = $derived.by(() => {
    if (!doc) return i18n.t("file.none");
    const name = doc.filePath.split(/[\\/]/).pop() ?? doc.filePath;
    const bit = doc.bitDepth > 0 ? ` ${doc.bitDepth}-bit` : "";
    const kbps = doc.bitrate > 0 ? ` ${Math.round(doc.bitrate / 1000)} kbps` : "";
    return `${name} • ${doc.codec.toUpperCase()} ${(doc.sampleRate / 1000).toFixed(1)} kHz ${doc.channels}ch${bit}${kbps}`;
  });

  // Roving tabindex fallback ONLY when native focusgroup is unsupported
  $effect(() => {
    const bar = toolbarEl;
    if (!bar || "focusGroup" in HTMLElement.prototype) return;

    const getItems = () => Array.from(bar.querySelectorAll<HTMLButtonElement>("button"));
    getItems().forEach((b, i) => (b.tabIndex = i === 0 ? 0 : -1));

    const onFocusIn = (ev: FocusEvent) => {
      const target = ev.target as HTMLButtonElement | null;
      const items = getItems();
      if (target && items.includes(target)) {
        items.forEach((b) => (b.tabIndex = b === target ? 0 : -1));
      }
    };
    const onKeyDown = (ev: KeyboardEvent) => {
      const target = ev.target as HTMLButtonElement | null;
      const items = getItems();
      const idx = target ? items.indexOf(target) : -1;
      if (idx === -1) return;
      const rtl = getComputedStyle(bar).direction === "rtl";
      let next = -1;
      if (ev.key === "ArrowRight") next = (idx + (rtl ? -1 : 1) + items.length) % items.length;
      else if (ev.key === "ArrowLeft") next = (idx + (rtl ? 1 : -1) + items.length) % items.length;
      else if (ev.key === "Home") next = 0;
      else if (ev.key === "End") next = items.length - 1;
      if (next !== -1) {
        ev.preventDefault();
        items[next]?.focus();
      }
    };

    bar.addEventListener("focusin", onFocusIn);
    bar.addEventListener("keydown", onKeyDown);
    return () => {
      bar.removeEventListener("focusin", onFocusIn);
      bar.removeEventListener("keydown", onKeyDown);
    };
  });

  const btnBase =
    "inline-flex items-center justify-center gap-1.5 min-w-8 min-h-8 px-3 rounded-md border text-[13px] font-medium whitespace-nowrap cursor-pointer select-none focus-visible:outline-2 focus-visible:outline-sky-400 focus-visible:outline-offset-1 motion-safe:transition-colors";
  const btnDefault =
    `${btnBase} border-slate-400/15 bg-elevated text-slate-100 hover:not-aria-disabled:bg-hover hover:not-aria-disabled:border-slate-400/35 aria-pressed:bg-amber-500/20 aria-pressed:border-amber-500 aria-pressed:text-amber-100 aria-disabled:opacity-40 aria-disabled:cursor-not-allowed`;
  const btnPrimary =
    `${btnBase} border-amber-500/55 bg-amber-500/20 text-amber-200 hover:bg-amber-500/30 hover:border-amber-400`;
  const sepClass = "inline-block h-5 w-0 border-l border-slate-400/30 mx-1 shrink-0";

  const scales: { id: FrequencyScale; labelKey: "scale.linear" | "scale.log" | "scale.mel"; tipKey: "scale.linear.tip" | "scale.log.tip" | "scale.mel.tip" }[] = [
    { id: "mel", labelKey: "scale.mel", tipKey: "scale.mel.tip" },
    { id: "linear", labelKey: "scale.linear", tipKey: "scale.linear.tip" },
    { id: "log", labelKey: "scale.log", tipKey: "scale.log.tip" },
  ];
</script>

<header class="flex items-center gap-2.5 px-3 bg-surface border-b border-slate-400/15 min-w-0">
  <div
    bind:this={toolbarEl}
    class="flex items-center gap-1.5 flex-1 min-w-0 py-1.5 px-1 overflow-x-auto [scrollbar-width:none]"
    role="toolbar"
    {...({ focusgroup: "toolbar wrap" } as Record<string, string>)}
    aria-label={i18n.t("toolbar.ariaLabel")}
    aria-controls="spectrogram-overlay"
  >
    <div role="group" class="inline-flex items-center gap-1" aria-label={i18n.t("toolbar.group.file")}>
      <button type="button" class={btnPrimary} title={i18n.t("btn.open.tip")} onclick={onOpen}>
        <FolderOpen size={15} aria-hidden="true" />
        <span>{i18n.t("btn.open")}</span>
      </button>
      <button
        type="button"
        class={btnDefault}
        aria-disabled={!doc}
        title={i18n.t("btn.export.tip")}
        onclick={() => doc && onExport()}
      >
        <Download size={15} aria-hidden="true" />
        <span>{i18n.t("btn.export")}</span>
      </button>
    </div>

    <span role="separator" aria-orientation="vertical" class={sepClass}></span>

    <div role="group" class="inline-flex items-center gap-1" aria-label={i18n.t("toolbar.group.playback")}>
      <button
        type="button"
        class={btnDefault}
        aria-pressed={playing}
        aria-disabled={!doc}
        aria-label={i18n.t("btn.play.aria")}
        title={i18n.t("btn.play.tip")}
        onclick={() => doc && onTogglePlay()}
      >
        {#if playing}
          <Pause size={15} aria-hidden="true" />
        {:else}
          <Play size={15} aria-hidden="true" />
        {/if}
      </button>
      <button
        type="button"
        class={`${btnDefault} ${hasSolo ? "!border-sky-400/70 !bg-sky-400/15 !text-sky-200" : ""}`}
        aria-disabled={!hasSolo}
        aria-label={i18n.t("btn.clearLoop.aria")}
        title={i18n.t("btn.clearLoop.tip")}
        onclick={() => hasSolo && onClearSolo()}
      >
        <RotateCcw size={15} aria-hidden="true" />
      </button>
    </div>

    <span role="separator" aria-orientation="vertical" class={sepClass}></span>

    <div role="group" class="inline-flex items-center gap-1" aria-label={i18n.t("toolbar.group.scale")}>
      {#each scales as sc (sc.id)}
        <button
          type="button"
          class={btnDefault}
          aria-pressed={freqScale === sc.id}
          title={i18n.t(sc.tipKey)}
          onclick={() => onSetScale(sc.id)}
        >
          {i18n.t(sc.labelKey)}
        </button>
      {/each}
    </div>

    <span role="separator" aria-orientation="vertical" class={sepClass}></span>

    <div role="group" class="inline-flex items-center gap-1" aria-label={i18n.t("toolbar.group.nav")}>
      <button
        type="button"
        class={btnDefault}
        aria-label={i18n.t("btn.zoomIn.aria")}
        title={i18n.t("btn.zoomIn.tip")}
        onclick={onZoomIn}
      >
        <ZoomIn size={15} aria-hidden="true" />
      </button>
      <button
        type="button"
        class={btnDefault}
        aria-label={i18n.t("btn.zoomOut.aria")}
        title={i18n.t("btn.zoomOut.tip")}
        onclick={onZoomOut}
      >
        <ZoomOut size={15} aria-hidden="true" />
      </button>
      <button
        type="button"
        class={btnDefault}
        aria-label={i18n.t("btn.fit.aria")}
        title={i18n.t("btn.fit.tip")}
        onclick={onResetZoom}
      >
        {i18n.t("btn.fit")}
      </button>
    </div>

    <span role="separator" aria-orientation="vertical" class={sepClass}></span>

    <div role="group" class="inline-flex items-center gap-1" aria-label={i18n.t("toolbar.group.overlays")}>
      <button
        type="button"
        class={`${btnDefault} ${stereoPanMode ? "!border-cyan-400/75 !bg-cyan-400/15 !text-cyan-100" : ""}`}
        aria-pressed={stereoPanMode}
        title={i18n.t("btn.stereoPan.tip")}
        onclick={onToggleStereoPan}
      >
        {i18n.t("btn.stereoPan")}
      </button>
      <button
        type="button"
        class={btnDefault}
        aria-pressed={showHarmonics}
        title={i18n.t("btn.harmonics.tip")}
        onclick={onToggleHarmonics}
      >
        {i18n.t("btn.harmonics")}
      </button>
      <button type="button" class={btnDefault} aria-pressed={showGrid} title={i18n.t("btn.grid.tip")} onclick={onToggleGrid}>
        {i18n.t("btn.grid")}
      </button>
      <button type="button" class={btnDefault} aria-pressed={showEnvelope} title={i18n.t("btn.env.tip")} onclick={onToggleEnvelope}>
        {i18n.t("btn.env")}
      </button>
      <button type="button" class={btnDefault} aria-pressed={showWaveStrip} title={i18n.t("btn.wave.tip")} onclick={onToggleWaveStrip}>
        {i18n.t("btn.wave")}
      </button>
      <button type="button" class={btnDefault} aria-pressed={showSlice} title={i18n.t("btn.slice.tip")} onclick={onToggleSlice}>
        {i18n.t("btn.slice")}
      </button>
      <button type="button" class={btnDefault} aria-pressed={showInspector} title={i18n.t("btn.panel.tip")} onclick={onToggleInspector}>
        {i18n.t("btn.panel")}
      </button>
    </div>
  </div>

  <div class="flex items-center gap-2.5 shrink-0 min-w-0">
    <div class="text-[12.5px] text-slate-400 max-w-80 truncate" title={doc?.filePath ?? ""}>
      {fileBadgeText}
    </div>
    <button
      type="button"
      class={`${btnBase} min-w-10.5 px-2.5 text-[12.5px] text-slate-300 bg-transparent border-slate-400/20 hover:bg-hover hover:text-slate-100`}
      title={i18n.t("btn.lang.tip")}
      onclick={onToggleLocale}
    >
      {i18n.t("btn.lang")}
    </button>
  </div>
</header>
