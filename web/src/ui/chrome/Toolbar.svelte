<script lang="ts">
  import Download from "@lucide/svelte/icons/download";
  import FolderOpen from "@lucide/svelte/icons/folder-open";
  import Pause from "@lucide/svelte/icons/pause";
  import Play from "@lucide/svelte/icons/play";
  import Repeat from "@lucide/svelte/icons/repeat";
  import Scan from "@lucide/svelte/icons/scan";
  import ZoomIn from "@lucide/svelte/icons/zoom-in";
  import ZoomOut from "@lucide/svelte/icons/zoom-out";
  import type { AudioDocumentMeta, FrequencyScale } from "../../bridge/protocol";
  import { i18n } from "../../i18n/i18n.svelte";
  import AboutDialog from "../menus/AboutDialog.svelte";
  import LanguageMenu from "../menus/LanguageMenu.svelte";
  import ShortcutsDialog from "../menus/ShortcutsDialog.svelte";

  interface Props {
    doc: AudioDocumentMeta | null;
    playing: boolean;
    loopEnabled: boolean;
    freqScale: FrequencyScale;
    stereoPanMode: boolean;
    showHarmonics: boolean;
    harmonicSnap: boolean;
    showGrid: boolean;
    showWaveStrip: boolean;
    showSlice: boolean;
    showInspector: boolean;
    onOpen: () => void;
    onExport: () => void;
    onTogglePlay: () => void;
    onToggleLoop: () => void;
    onSetScale: (scale: FrequencyScale) => void;
    onZoomIn: () => void;
    onZoomOut: () => void;
    onResetZoom: () => void;
    onToggleStereoPan: () => void;
    onToggleHarmonics: () => void;
    onToggleHarmonicSnap: () => void;
    onToggleGrid: () => void;
    onToggleWaveStrip: () => void;
    onToggleSlice: () => void;
    onToggleInspector: () => void;
    onSelectLocale: () => void;
  }

  let {
    doc,
    playing,
    loopEnabled,
    freqScale,
    stereoPanMode,
    showHarmonics,
    harmonicSnap,
    showGrid,
    showWaveStrip,
    showSlice,
    showInspector,
    onOpen,
    onExport,
    onTogglePlay,
    onToggleLoop,
    onSetScale,
    onZoomIn,
    onZoomOut,
    onResetZoom,
    onToggleStereoPan,
    onToggleHarmonics,
    onToggleHarmonicSnap,
    onToggleGrid,
    onToggleWaveStrip,
    onToggleSlice,
    onToggleInspector,
    onSelectLocale,
  }: Props = $props();

  let toolbarEl: HTMLDivElement | undefined;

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
    "inline-flex items-center justify-center gap-1.5 min-w-8 min-h-8 px-2 xl:px-3 rounded-md border text-[12.5px] xl:text-[13px] font-medium whitespace-nowrap cursor-pointer select-none focus-visible:outline-2 focus-visible:outline-sky-400 focus-visible:outline-offset-1 motion-safe:transition-colors";
  const btnDefault = `${btnBase} border-slate-400/15 bg-elevated text-slate-100 hover:not-aria-disabled:bg-hover hover:not-aria-disabled:border-slate-400/35 aria-pressed:bg-amber-500/20 aria-pressed:border-amber-500 aria-pressed:text-amber-100 aria-disabled:opacity-40 aria-disabled:cursor-not-allowed`;
  const btnPrimary = `${btnBase} border-amber-500/55 bg-amber-500/20 text-amber-200 hover:bg-amber-500/30 hover:border-amber-400`;
  const sepClass = "inline-block h-5 w-0 border-l border-slate-400/30 mx-0.5 xl:mx-1 shrink-0";
  const panDisabled = $derived(Boolean(doc && doc.channels <= 1));

  const scales: {
    id: FrequencyScale;
    labelKey: "scale.linear" | "scale.log" | "scale.mel";
    tipKey: "scale.linear.tip" | "scale.log.tip" | "scale.mel.tip";
  }[] = [
    { id: "mel", labelKey: "scale.mel", tipKey: "scale.mel.tip" },
    { id: "linear", labelKey: "scale.linear", tipKey: "scale.linear.tip" },
    { id: "log", labelKey: "scale.log", tipKey: "scale.log.tip" },
  ];
</script>

<header
  class="flex items-center gap-1.5 lg:gap-2.5 px-2 lg:px-3 bg-surface border-b border-slate-400/15 min-w-0"
>
  <div
    bind:this={toolbarEl}
    class="flex items-center gap-1.5 flex-1 min-w-0 py-1.5 px-1 overflow-x-auto scrollbar-none"
    role="toolbar"
    {...{ focusgroup: "toolbar wrap" } as Record<string, string>}
    aria-label={i18n.t("toolbar.ariaLabel")}
    aria-controls="spectrogram-overlay"
  >
    <div role="group" class="inline-flex items-center gap-1" aria-label={i18n.t("toolbar.group.file")}>
      <button
        type="button"
        class={btnPrimary}
        aria-label={i18n.t("btn.open")}
        title={i18n.t("btn.open.tip")}
        onclick={onOpen}
      >
        <FolderOpen size={15} aria-hidden="true" />
        <span class="hidden xl:inline">{i18n.t("btn.open")}</span>
      </button>
      <button
        type="button"
        class={btnDefault}
        aria-disabled={!doc}
        aria-label={i18n.t("btn.export")}
        title={i18n.t("btn.export.tip")}
        onclick={() => doc && onExport()}
      >
        <Download size={15} aria-hidden="true" />
        <span class="hidden xl:inline">{i18n.t("btn.export")}</span>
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
        class={`${btnDefault} ${loopEnabled ? "border-sky-400/70! bg-sky-400/15! text-sky-200!" : ""}`}
        aria-pressed={loopEnabled}
        aria-label={i18n.t("btn.loop.aria")}
        title={i18n.t("btn.loop.tip")}
        onclick={onToggleLoop}
      >
        <Repeat size={15} aria-hidden="true" />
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

    <span
      role="separator"
      aria-orientation="vertical"
      class={`hidden lg:inline-block ${sepClass.replace("inline-block ", "")}`}
    ></span>

    <div
      role="group"
      class="hidden lg:inline-flex items-center gap-1"
      aria-label={i18n.t("toolbar.group.nav")}
    >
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
        <Scan size={15} aria-hidden="true" />
      </button>
    </div>

    <span role="separator" aria-orientation="vertical" class={sepClass}></span>

    <div role="group" class="inline-flex items-center gap-1" aria-label={i18n.t("toolbar.group.overlays")}>
      <button
        type="button"
        class={`${btnDefault} ${stereoPanMode && !panDisabled ? "border-cyan-400/75! bg-cyan-400/15! text-cyan-100!" : ""}`}
        aria-pressed={stereoPanMode && !panDisabled}
        aria-disabled={panDisabled}
        disabled={panDisabled}
        title={i18n.t("btn.stereoPan.tip")}
        onclick={() => !panDisabled && onToggleStereoPan()}
      >
        {i18n.t("btn.stereoPan")}
      </button>
      <button
        type="button"
        class={btnDefault}
        aria-pressed={showGrid}
        title={i18n.t("btn.grid.tip")}
        onclick={onToggleGrid}
      >
        {i18n.t("btn.grid")}
      </button>
      <button
        type="button"
        class={`${btnDefault} ${
          showHarmonics && harmonicSnap ? "border-sky-400/75! bg-sky-500/15! text-sky-100!" : ""
        }`}
        aria-pressed={showHarmonics}
        title={i18n.t("btn.harmonics.tip")}
        onclick={onToggleHarmonics}
        oncontextmenu={(ev) => {
          ev.preventDefault();
          ev.stopPropagation();
          onToggleHarmonicSnap();
        }}
      >
        <span>{i18n.t("btn.harmonics")}</span>
        {#if harmonicSnap}
          <span class="text-[11px] leading-none text-sky-300" aria-hidden="true">♪</span>
        {/if}
      </button>
      <button
        type="button"
        class={btnDefault}
        aria-pressed={showWaveStrip}
        title={i18n.t("btn.wave.tip")}
        onclick={onToggleWaveStrip}
      >
        {i18n.t("btn.wave")}
      </button>
      <button
        type="button"
        class={btnDefault}
        aria-pressed={showSlice}
        title={i18n.t("btn.slice.tip")}
        onclick={onToggleSlice}
      >
        {i18n.t("btn.slice")}
      </button>
      <button
        type="button"
        class={btnDefault}
        aria-pressed={showInspector}
        title={i18n.t("btn.panel.tip")}
        onclick={onToggleInspector}
      >
        {i18n.t("btn.panel")}
      </button>
    </div>
  </div>

  <div class="flex items-center gap-1.5 shrink-0">
    <LanguageMenu onSelect={onSelectLocale} />
    <ShortcutsDialog />
    <AboutDialog />
  </div>
</header>
