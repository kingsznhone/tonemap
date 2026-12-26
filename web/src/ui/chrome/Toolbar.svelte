<script lang="ts">
  import ArrowRightToLine from "@lucide/svelte/icons/arrow-right-to-line";
  import AudioLines from "@lucide/svelte/icons/audio-lines";
  import Columns2 from "@lucide/svelte/icons/columns-2";
  import Download from "@lucide/svelte/icons/download";
  import FolderOpen from "@lucide/svelte/icons/folder-open";
  import Grid3x3 from "@lucide/svelte/icons/grid-3x3";
  import Headphones from "@lucide/svelte/icons/headphones";
  import LocateFixed from "@lucide/svelte/icons/locate-fixed";
  import Music from "@lucide/svelte/icons/music";
  import PanelRight from "@lucide/svelte/icons/panel-right";
  import PanelTop from "@lucide/svelte/icons/panel-top";
  import Pause from "@lucide/svelte/icons/pause";
  import Pin from "@lucide/svelte/icons/pin";
  import Play from "@lucide/svelte/icons/play";
  import Repeat from "@lucide/svelte/icons/repeat";
  import Scan from "@lucide/svelte/icons/scan";
  import ZoomIn from "@lucide/svelte/icons/zoom-in";
  import ZoomOut from "@lucide/svelte/icons/zoom-out";
  import type {
    AudioDocumentMeta,
    ComputeBackendInfo,
    ComputePreference,
    FrequencyScale,
  } from "../../bridge/protocol";
  import { i18n } from "../../i18n/i18n.svelte";
  import type { FollowMode } from "../../renderer/spectrogram_renderer";
  import AboutDialog from "../menus/AboutDialog.svelte";
  import LanguageMenu from "../menus/LanguageMenu.svelte";
  import SettingsDialog from "../menus/SettingsDialog.svelte";
  import ShortcutsDialog from "../menus/ShortcutsDialog.svelte";

  interface Props {
    doc: AudioDocumentMeta | null;
    playing: boolean;
    loopEnabled: boolean;
    followEnabled: boolean;
    followMode: FollowMode;
    freqScale: FrequencyScale;
    isWaveformMode?: boolean;
    stereoPanMode: boolean;
    showHarmonics: boolean;
    harmonicSnap: boolean;
    harmonicPinned: boolean;
    showGrid: boolean;
    showWaveStrip: boolean;
    showSlice: boolean;
    showInspector: boolean;
    smoothAnimations: boolean;
    computeBackend?: ComputeBackendInfo | null;
    computePreference?: ComputePreference;
    computeSwitching?: boolean;
    onOpen: () => void;
    onExport: () => void;
    onTogglePlay: () => void;
    onToggleLoop: () => void;
    onToggleFollow: () => void;
    onToggleFollowMode: () => void;
    onSetScale: (scale: FrequencyScale) => void;
    onZoomIn: () => void;
    onZoomOut: () => void;
    onResetZoom: () => void;
    onToggleMainViewMode?: () => void;
    onToggleStereoPan: () => void;
    onToggleHarmonics: () => void;
    onToggleHarmonicSnap: () => void;
    onToggleGrid: () => void;
    onToggleWaveStrip: () => void;
    onToggleSlice: () => void;
    onToggleInspector: () => void;
    onToggleSmoothAnimations: () => void;
    onChangeComputePreference?: (pref: ComputePreference) => void;
    onResetAllSettings: () => void;
    onSelectLocale: () => void;
  }

  let {
    doc,
    playing,
    loopEnabled,
    followEnabled,
    followMode,
    freqScale,
    isWaveformMode = false,
    stereoPanMode,
    showHarmonics,
    harmonicSnap,
    harmonicPinned,
    showGrid,
    showWaveStrip,
    showSlice,
    showInspector,
    smoothAnimations,
    computeBackend = null,
    computePreference = "auto",
    computeSwitching = false,
    onOpen,
    onExport,
    onTogglePlay,
    onToggleLoop,
    onToggleFollow,
    onToggleFollowMode,
    onSetScale,
    onZoomIn,
    onZoomOut,
    onResetZoom,
    onToggleMainViewMode,
    onToggleStereoPan,
    onToggleHarmonics,
    onToggleHarmonicSnap,
    onToggleGrid,
    onToggleWaveStrip,
    onToggleSlice,
    onToggleInspector,
    onToggleSmoothAnimations,
    onChangeComputePreference,
    onResetAllSettings,
    onSelectLocale,
  }: Props = $props();

  let toolbarEl: HTMLDivElement | undefined;

  // Roving tabindex fallback ONLY when native focusgroup is unsupported
  $effect(() => {
    const bar = toolbarEl;
    if (!bar || "focusGroup" in HTMLElement.prototype) return;

    const getItems = () =>
      Array.from(bar.querySelectorAll<HTMLButtonElement | HTMLSelectElement>("button, select")).filter(
        (el) => el.offsetParent !== null,
      );
    getItems().forEach((b, i) => (b.tabIndex = i === 0 ? 0 : -1));

    const onFocusIn = (ev: FocusEvent) => {
      const target = ev.target as HTMLButtonElement | HTMLSelectElement | null;
      const items = getItems();
      if (target && items.includes(target)) {
        items.forEach((b) => (b.tabIndex = b === target ? 0 : -1));
      }
    };
    const onKeyDown = (ev: KeyboardEvent) => {
      if (ev.ctrlKey || ev.metaKey || ev.altKey || ev.shiftKey) return;
      const target = ev.target as HTMLButtonElement | HTMLSelectElement | null;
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
        ev.stopPropagation();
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
  // Pure action buttons (Open after doc loaded, Export, Zoom, Fit)
  const btnAction = `${btnBase} border-slate-400/18 bg-elevated text-slate-200 hover:not-aria-disabled:bg-hover hover:not-aria-disabled:border-slate-400/35 hover:not-aria-disabled:text-white aria-disabled:opacity-40 aria-disabled:cursor-not-allowed`;
  // Standard view/layout toggle buttons (Scale, Grid, Harmonics hover, Overview, Slice, Panel)
  const btnToggle = `${btnBase} border-slate-400/12 bg-[#121722] text-slate-400 hover:not-aria-disabled:bg-hover hover:not-aria-disabled:border-slate-400/30 hover:not-aria-disabled:text-slate-200 aria-pressed:bg-slate-200/16 aria-pressed:border-slate-300/55 aria-pressed:text-white aria-pressed:shadow-[inset_0_1px_0_rgba(255,255,255,0.12)] aria-disabled:opacity-40 aria-disabled:cursor-not-allowed`;
  // Primary CTA when no document is loaded yet
  const btnPrimary = `${btnBase} border-amber-500/55 bg-amber-500/20 text-amber-200 hover:bg-amber-500/30 hover:border-amber-400`;
  // Semantic accent overrides for live/special states
  const btnPlayingActive =
    "border-emerald-400/75! bg-emerald-500/20! text-emerald-200! hover:bg-emerald-500/28! hover:border-emerald-300!";
  const btnLoopActive =
    "border-sky-400/70! bg-sky-500/18! text-sky-200! hover:bg-sky-500/26! hover:border-sky-300!";
  const btnFollowActive =
    "border-violet-400/75! bg-violet-500/20! text-violet-200! hover:bg-violet-500/28! hover:border-violet-300!";
  const btnPanActive =
    "border-cyan-400/75! bg-cyan-500/18! text-cyan-100! hover:bg-cyan-500/26! hover:border-cyan-300!";
  const btnHarmonicPinned =
    "border-amber-400/80! bg-amber-500/22! text-amber-100! hover:bg-amber-500/30! hover:border-amber-300!";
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

  const activeScaleTipKey = $derived(scales.find((s) => s.id === freqScale)?.tipKey ?? "scale.mel.tip");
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
        class={doc ? btnAction : btnPrimary}
        aria-label={i18n.t("btn.open")}
        title={i18n.t("btn.open.tip")}
        onclick={onOpen}
      >
        <FolderOpen size={15} aria-hidden="true" />
        <span class="hidden xl:inline">{i18n.t("btn.open")}</span>
      </button>
      <button
        type="button"
        class={btnAction}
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
        class={`${btnAction} ${playing ? btnPlayingActive : ""}`}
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
        class={`${btnToggle} ${loopEnabled ? btnLoopActive : ""}`}
        aria-pressed={loopEnabled}
        aria-label={i18n.t("btn.loop.aria")}
        title={i18n.t("btn.loop.tip")}
        onclick={onToggleLoop}
      >
        <Repeat size={15} aria-hidden="true" />
      </button>
      <button
        type="button"
        class={`${btnToggle} ${followEnabled ? btnFollowActive : ""}`}
        aria-pressed={followEnabled}
        aria-label={i18n.t("btn.follow.aria")}
        title={i18n.t(followMode === "page" ? "btn.follow.tipPage" : "btn.follow.tipLock")}
        onclick={onToggleFollow}
        oncontextmenu={(ev) => {
          ev.preventDefault();
          ev.stopPropagation();
          onToggleFollowMode();
        }}
      >
        {#if followMode === "page"}
          <ArrowRightToLine size={15} aria-hidden="true" />
        {:else}
          <LocateFixed size={15} aria-hidden="true" />
        {/if}
      </button>
    </div>

    <span role="separator" aria-orientation="vertical" class={sepClass}></span>

    <div role="group" class="inline-flex items-center gap-1" aria-label={i18n.t("toolbar.group.scale")}>
      <div class="hidden xl:inline-flex items-center gap-1">
        {#each scales as sc (sc.id)}
          <button
            type="button"
            class={btnToggle}
            aria-pressed={freqScale === sc.id}
            title={i18n.t(sc.tipKey)}
            onclick={() => onSetScale(sc.id)}
          >
            {i18n.t(sc.labelKey)}
          </button>
        {/each}
      </div>
      <select
        name="freq-scale"
        class="scale-select inline-flex xl:hidden"
        aria-label={i18n.t("toolbar.group.scale")}
        title={i18n.t(activeScaleTipKey)}
        value={freqScale}
        onchange={(e) => {
          const sel = e.currentTarget as HTMLSelectElement;
          onSetScale(sel.value as FrequencyScale);
          sel.blur();
        }}
      >
        {#each scales as sc (sc.id)}
          <option value={sc.id}>{i18n.t(sc.labelKey)}</option>
        {/each}
      </select>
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
        class={btnAction}
        aria-label={i18n.t("btn.zoomIn.aria")}
        title={i18n.t("btn.zoomIn.tip")}
        onclick={onZoomIn}
      >
        <ZoomIn size={15} aria-hidden="true" />
      </button>
      <button
        type="button"
        class={btnAction}
        aria-label={i18n.t("btn.zoomOut.aria")}
        title={i18n.t("btn.zoomOut.tip")}
        onclick={onZoomOut}
      >
        <ZoomOut size={15} aria-hidden="true" />
      </button>
      <button
        type="button"
        class={btnAction}
        aria-label={i18n.t("btn.fit.aria")}
        title={i18n.t("btn.fit.tip")}
        onclick={onResetZoom}
      >
        <Scan size={15} aria-hidden="true" />
      </button>
    </div>

    <span role="separator" aria-orientation="vertical" class={sepClass}></span>

    <div role="group" class="inline-flex items-center gap-1" aria-label={i18n.t("toolbar.group.overlays")}>
      {#if onToggleMainViewMode}
        <button
          type="button"
          role="switch"
          aria-checked={isWaveformMode}
          aria-label={i18n.t("btn.mainView.aria")}
          title={i18n.t("btn.mainView.tip")}
          class="relative grid grid-cols-2 items-center p-[2px] gap-[2px] h-8 w-16 shrink-0 rounded-md border border-slate-400/20 bg-[#121722] cursor-pointer select-none hover:border-slate-400/40 focus-visible:outline-2 focus-visible:outline-sky-400 focus-visible:outline-offset-1 motion-safe:transition-colors"
          onclick={onToggleMainViewMode}
        >
          <span
            aria-hidden="true"
            class={`pointer-events-none absolute top-[2px] bottom-[2px] rounded-[4px] border motion-safe:transition-[left,right,background-color,border-color,box-shadow] motion-safe:duration-200 motion-safe:ease-out ${
              isWaveformMode
                ? "left-[calc(50%+1px)] right-[2px] bg-cyan-500/22 border-cyan-400/70 shadow-[0_0_8px_rgba(34,211,238,0.22)]"
                : "left-[2px] right-[calc(50%+1px)] bg-amber-500/20 border-amber-400/65 shadow-[0_0_8px_rgba(245,158,11,0.18)]"
            }`}
          ></span>
          <span
            class={`relative z-10 inline-flex items-center justify-center w-full h-full motion-safe:transition-colors ${
              !isWaveformMode ? "text-amber-200" : "text-slate-500"
            }`}
          >
            <svg
              width="15"
              height="15"
              viewBox="0 0 24 24"
              fill="none"
              stroke="currentColor"
              stroke-width="2"
              stroke-linecap="round"
              stroke-linejoin="round"
              aria-hidden="true"
            >
              <path d="M3 19h18" opacity="0.45" />
              <path d="M5 16v-4.5" />
              <path d="M9.67 16V5" />
              <path d="M14.33 16V8" />
              <path d="M19 16v-3" />
            </svg>
          </span>
          <span
            class={`relative z-10 inline-flex items-center justify-center w-full h-full motion-safe:transition-colors ${
              isWaveformMode ? "text-cyan-200" : "text-slate-500"
            }`}
          >
            <AudioLines size={15} aria-hidden="true" />
          </span>
        </button>
      {/if}
      <button
        type="button"
        class={`${btnToggle} ${stereoPanMode && !panDisabled ? btnPanActive : ""}`}
        aria-pressed={stereoPanMode && !panDisabled}
        aria-disabled={panDisabled}
        disabled={panDisabled}
        aria-label={i18n.t("btn.stereoPan")}
        title={i18n.t("btn.stereoPan.tip")}
        onclick={() => !panDisabled && onToggleStereoPan()}
      >
        <Headphones size={15} class="lg:hidden shrink-0" aria-hidden="true" />
        <span class="hidden lg:inline">{i18n.t("btn.stereoPan")}</span>
      </button>
      <button
        type="button"
        class={btnToggle}
        aria-pressed={showGrid}
        aria-label={i18n.t("btn.grid")}
        title={i18n.t("btn.grid.tip")}
        onclick={onToggleGrid}
      >
        <Grid3x3 size={15} class="lg:hidden shrink-0" aria-hidden="true" />
        <span class="hidden lg:inline">{i18n.t("btn.grid")}</span>
      </button>
      <button
        type="button"
        class={`${btnToggle} ${harmonicPinned ? btnHarmonicPinned : ""}`}
        aria-pressed={showHarmonics || harmonicPinned}
        aria-label={i18n.t("btn.harmonics")}
        title={i18n.t("btn.harmonics.tip")}
        onclick={onToggleHarmonics}
        oncontextmenu={(ev) => {
          ev.preventDefault();
          ev.stopPropagation();
          onToggleHarmonicSnap();
        }}
      >
        {#if harmonicPinned}
          <Pin size={12} class="text-amber-300 shrink-0" aria-hidden="true" />
        {:else}
          <Music
            size={15}
            class={`lg:hidden shrink-0 ${harmonicSnap ? "text-sky-300" : ""}`}
            aria-hidden="true"
          />
        {/if}
        <span class="hidden lg:inline">{i18n.t("btn.harmonics")}</span>
        {#if harmonicSnap}
          <span
            class={`hidden lg:inline text-[11px] leading-none ${showHarmonics || harmonicPinned ? "text-sky-300" : "text-sky-400/55"}`}
            aria-hidden="true"
          >
            ♪
          </span>
        {/if}
      </button>
    </div>

    <span role="separator" aria-orientation="vertical" class={sepClass}></span>

    <div role="group" class="inline-flex items-center gap-1" aria-label={i18n.t("btn.panel")}>
      <button
        type="button"
        class={btnToggle}
        aria-pressed={showWaveStrip}
        aria-label={i18n.t("btn.wave")}
        title={i18n.t("btn.wave.tip")}
        onclick={onToggleWaveStrip}
      >
        <PanelTop size={15} class="xl:hidden shrink-0" aria-hidden="true" />
        <span class="hidden xl:inline">{i18n.t("btn.wave")}</span>
      </button>
      <button
        type="button"
        class={btnToggle}
        aria-pressed={showSlice}
        aria-label={i18n.t("btn.slice")}
        title={i18n.t("btn.slice.tip")}
        onclick={onToggleSlice}
      >
        <Columns2 size={15} class="xl:hidden shrink-0" aria-hidden="true" />
        <span class="hidden xl:inline">{i18n.t("btn.slice")}</span>
      </button>
      <button
        type="button"
        class={btnToggle}
        aria-pressed={showInspector}
        aria-label={i18n.t("btn.panel")}
        title={i18n.t("btn.panel.tip")}
        onclick={onToggleInspector}
      >
        <PanelRight size={15} class="xl:hidden shrink-0" aria-hidden="true" />
        <span class="hidden xl:inline">{i18n.t("btn.panel")}</span>
      </button>
    </div>
  </div>

  <div class="flex items-center gap-1.5 shrink-0">
    <LanguageMenu onSelect={onSelectLocale} />
    <ShortcutsDialog />
    <SettingsDialog
      {smoothAnimations}
      {computeBackend}
      {computePreference}
      {computeSwitching}
      {onToggleSmoothAnimations}
      {onChangeComputePreference}
      {onResetAllSettings}
    />
    <AboutDialog />
  </div>
</header>
