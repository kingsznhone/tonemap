<script lang="ts">
  import { i18n } from "../../i18n/i18n.svelte";
  import {
    type NebulaColorMode,
    type NebulaDecayMode,
    type SliceLiveMode,
    type SliceViewMode,
  } from "../../renderer/spectrogram_renderer";

  interface Props {
    isStereo: boolean;
    hasSide: boolean;
    hasLR: boolean;
    viewMode: SliceViewMode;
    liveMode: SliceLiveMode;
    showEnvelope: boolean;
    showPeak: boolean;
    showAvg: boolean;
    showSide: boolean;
    showLeft: boolean;
    showRight: boolean;
    showPeakPin: boolean;
    nebulaColorMode: NebulaColorMode;
    nebulaDecay: NebulaDecayMode;
    nebulaShowHalo: boolean;
    onSetViewMode: (mode: SliceViewMode) => void;
    onSetLiveMode: (mode: SliceLiveMode) => void;
    onToggleEnvelope: () => void;
    onTogglePeak: () => void;
    onToggleAvg: () => void;
    onToggleSide: () => void;
    onToggleLeft: () => void;
    onToggleRight: () => void;
    onTogglePeakPin: () => void;
    onSetNebulaColorMode: (mode: NebulaColorMode) => void;
    onSetNebulaDecay: (decay: NebulaDecayMode) => void;
    onToggleNebulaShowHalo: () => void;
  }

  let {
    isStereo,
    hasSide,
    hasLR,
    viewMode,
    liveMode,
    showEnvelope,
    showPeak,
    showAvg,
    showSide,
    showLeft,
    showRight,
    showPeakPin,
    nebulaColorMode,
    nebulaDecay,
    nebulaShowHalo,
    onSetViewMode,
    onSetLiveMode,
    onToggleEnvelope,
    onTogglePeak,
    onToggleAvg,
    onToggleSide,
    onToggleLeft,
    onToggleRight,
    onTogglePeakPin,
    onSetNebulaColorMode,
    onSetNebulaDecay,
    onToggleNebulaShowHalo,
  }: Props = $props();

  let menuEl: HTMLDivElement | undefined;
  let desiredX = 0;
  let desiredY = 0;

  function clampMenuPosition(): void {
    if (!menuEl) return;
    const w = menuEl.offsetWidth || 224;
    const h = menuEl.offsetHeight || 260;
    const left = Math.max(8, Math.min(desiredX, window.innerWidth - w - 8));
    const top = Math.max(8, Math.min(desiredY, window.innerHeight - h - 8));
    menuEl.style.left = `${left}px`;
    menuEl.style.top = `${top}px`;
  }

  export function openAt(clientX: number, clientY: number): void {
    if (!menuEl) return;
    desiredX = clientX;
    desiredY = clientY;
    try {
      menuEl.showPopover();
    } catch {
      // ignore if already open
    }
    clampMenuPosition();
  }

  $effect(() => {
    void viewMode;
    void isStereo;
    void hasSide;
    void hasLR;
    if (!menuEl) return;
    queueMicrotask(() => {
      try {
        if (menuEl?.matches(":popover-open")) {
          clampMenuPosition();
        }
      } catch {
        // ignore in older engines
      }
    });
  });

  const itemCls =
    "flex items-center justify-between gap-3 w-full min-h-8 px-2.5 py-1.5 border-0 rounded-md bg-transparent text-slate-100 text-[12.5px] text-left cursor-pointer whitespace-nowrap hover:bg-hover focus-visible:outline-2 focus-visible:outline-sky-400 focus-visible:-outline-offset-2";
  const sepCls = "h-px my-1 bg-slate-400/20";
</script>

<div
  bind:this={menuEl}
  popover="auto"
  id="slice-context-menu"
  class="fixed m-0 inset-auto p-1.5 min-w-52 rounded-lg border border-slate-400/35 bg-surface/96 text-slate-100 shadow-2xl"
>
  <div role="menu" tabindex="-1" aria-label={i18n.t("slice.title")}>
    <div class="grid grid-cols-2 gap-1 px-1.5 py-1">
      <button
        type="button"
        role="menuitemradio"
        aria-checked={viewMode === "rta"}
        class={`py-1 px-1.5 rounded border text-[11px] font-medium cursor-pointer transition-colors ${
          viewMode === "rta"
            ? "border-sky-400/70 bg-sky-500/20 text-sky-100"
            : "border-slate-400/20 bg-elevated text-slate-400 hover:text-slate-100"
        }`}
        onclick={() => onSetViewMode("rta")}
      >
        {i18n.t("slice.title")}
      </button>
      <button
        type="button"
        role="menuitemradio"
        aria-checked={viewMode === "nebula"}
        class={`py-1 px-1.5 rounded border text-[11px] font-medium cursor-pointer transition-colors ${
          viewMode === "nebula"
            ? "border-fuchsia-400/70 bg-fuchsia-500/20 text-fuchsia-100"
            : "border-slate-400/20 bg-elevated text-slate-400 hover:text-slate-100"
        }`}
        onclick={() => onSetViewMode("nebula")}
      >
        {i18n.t("slice.view.nebula")}
      </button>
    </div>

    <div role="separator" class={sepCls}></div>

    {#if viewMode === "nebula"}
      <div class="px-2 pt-0.5 text-[10.5px] text-slate-400">{i18n.t("nebula.colorMode")}</div>
      <div class="grid grid-cols-2 gap-1 px-1.5 py-1">
        <button
          type="button"
          role="menuitemradio"
          aria-checked={nebulaColorMode === "freq"}
          class={`py-1 px-1.5 rounded border text-[11px] font-medium cursor-pointer transition-colors ${
            nebulaColorMode === "freq"
              ? "border-fuchsia-400/70 bg-fuchsia-500/20 text-fuchsia-100"
              : "border-slate-400/20 bg-elevated text-slate-400 hover:text-slate-100"
          }`}
          onclick={() => onSetNebulaColorMode("freq")}
        >
          {i18n.t("nebula.color.freq")}
        </button>
        <button
          type="button"
          role="menuitemradio"
          aria-checked={nebulaColorMode === "pan"}
          class={`py-1 px-1.5 rounded border text-[11px] font-medium cursor-pointer transition-colors ${
            nebulaColorMode === "pan"
              ? "border-sky-400/70 bg-gradient-to-r from-sky-500/20 via-amber-500/18 to-rose-500/20 text-sky-100"
              : "border-slate-400/20 bg-elevated text-slate-400 hover:text-slate-100"
          }`}
          onclick={() => onSetNebulaColorMode("pan")}
        >
          {i18n.t("nebula.color.pan")}
        </button>
      </div>

      <div class="px-2 pt-1 text-[10.5px] text-slate-400">{i18n.t("nebula.decay")}</div>
      <div class="grid grid-cols-3 gap-1 px-1.5 py-1">
        <button
          type="button"
          role="menuitemradio"
          aria-checked={nebulaDecay === "fast"}
          class={`py-1 px-1.5 rounded border text-[11px] font-medium cursor-pointer transition-colors ${
            nebulaDecay === "fast"
              ? "border-violet-400/70 bg-violet-500/20 text-violet-100"
              : "border-slate-400/20 bg-elevated text-slate-400 hover:text-slate-100"
          }`}
          onclick={() => onSetNebulaDecay("fast")}
        >
          {i18n.t("nebula.decay.fast")}
        </button>
        <button
          type="button"
          role="menuitemradio"
          aria-checked={nebulaDecay === "normal"}
          class={`py-1 px-1.5 rounded border text-[11px] font-medium cursor-pointer transition-colors ${
            nebulaDecay === "normal"
              ? "border-violet-400/70 bg-violet-500/20 text-violet-100"
              : "border-slate-400/20 bg-elevated text-slate-400 hover:text-slate-100"
          }`}
          onclick={() => onSetNebulaDecay("normal")}
        >
          {i18n.t("nebula.decay.normal")}
        </button>
        <button
          type="button"
          role="menuitemradio"
          aria-checked={nebulaDecay === "slow"}
          class={`py-1 px-1.5 rounded border text-[11px] font-medium cursor-pointer transition-colors ${
            nebulaDecay === "slow"
              ? "border-violet-400/70 bg-violet-500/20 text-violet-100"
              : "border-slate-400/20 bg-elevated text-slate-400 hover:text-slate-100"
          }`}
          onclick={() => onSetNebulaDecay("slow")}
        >
          {i18n.t("nebula.decay.slow")}
        </button>
      </div>

      <div role="separator" class={sepCls}></div>

      <button
        type="button"
        role="menuitemcheckbox"
        aria-checked={nebulaShowHalo}
        class={itemCls}
        onclick={onToggleNebulaShowHalo}
      >
        <span class="inline-flex items-center gap-2">
          <span
            class={`w-2 h-2 rounded-full bg-gradient-to-tr from-cyan-400 via-violet-400 to-fuchsia-400 ${nebulaShowHalo ? "" : "opacity-30"}`}
          ></span>
          <span class={nebulaShowHalo ? "text-slate-100" : "text-slate-400"}>
            {i18n.t("nebula.halo")}
          </span>
        </span>
        <span class={`font-mono text-[11px] ${nebulaShowHalo ? "text-fuchsia-300" : "text-slate-500"}`}>
          {nebulaShowHalo ? "✓" : ""}
        </span>
      </button>
    {:else}
      {#if isStereo}
        <div class="grid grid-cols-3 gap-1 px-1.5 py-1">
          <button
            type="button"
            role="menuitemradio"
            aria-checked={liveMode === "single"}
            class={`py-1 px-1.5 rounded border text-[11px] font-medium cursor-pointer transition-colors ${
              liveMode === "single"
                ? "border-slate-200/70 bg-slate-200/15 text-slate-50"
                : "border-slate-400/20 bg-elevated text-slate-400 hover:text-slate-100"
            }`}
            onclick={() => onSetLiveMode("single")}
          >
            {i18n.t("slice.live.single")}
          </button>
          <button
            type="button"
            role="menuitemradio"
            aria-checked={liveMode === "lr"}
            class={`py-1 px-1.5 rounded border text-[11px] font-mono cursor-pointer transition-colors ${
              liveMode === "lr"
                ? "border-sky-400/70 bg-sky-500/20 text-sky-100"
                : "border-slate-400/20 bg-elevated text-slate-400 hover:text-slate-100"
            }`}
            onclick={() => onSetLiveMode("lr")}
          >
            L / R
          </button>
          <button
            type="button"
            role="menuitemradio"
            aria-checked={liveMode === "ms"}
            class={`py-1 px-1.5 rounded border text-[11px] font-mono cursor-pointer transition-colors ${
              liveMode === "ms"
                ? "border-emerald-400/70 bg-emerald-500/20 text-emerald-100"
                : "border-slate-400/20 bg-elevated text-slate-400 hover:text-slate-100"
            }`}
            onclick={() => onSetLiveMode("ms")}
          >
            M / S
          </button>
        </div>

        <div role="separator" class={sepCls}></div>
      {/if}

      <button
        type="button"
        role="menuitemcheckbox"
        aria-checked={showEnvelope}
        class={itemCls}
        onclick={onToggleEnvelope}
      >
        <span class="font-medium">{i18n.t("btn.env")}</span>
        <span class={`font-mono text-[11px] ${showEnvelope ? "text-amber-300" : "text-slate-500"}`}>
          {showEnvelope ? "✓" : ""}
        </span>
      </button>

      <div role="separator" class={sepCls}></div>

      <button
        type="button"
        role="menuitemcheckbox"
        aria-checked={showEnvelope && showPeak}
        class={itemCls}
        onclick={onTogglePeak}
      >
        <span class="inline-flex items-center gap-2">
          <span class={`w-2 h-2 rounded-full bg-amber-500 ${showEnvelope && showPeak ? "" : "opacity-30"}`}
          ></span>
          <span class={showEnvelope && showPeak ? "text-slate-100" : "text-slate-400"}>
            {i18n.t("slice.peak")}
          </span>
        </span>
        <span
          class={`font-mono text-[11px] ${showEnvelope && showPeak ? "text-amber-300" : "text-slate-500"}`}
        >
          {showEnvelope && showPeak ? "✓" : ""}
        </span>
      </button>

      <button
        type="button"
        role="menuitemcheckbox"
        aria-checked={showEnvelope && showAvg}
        class={itemCls}
        onclick={onToggleAvg}
      >
        <span class="inline-flex items-center gap-2">
          <span class={`w-2 h-2 rounded-full bg-emerald-400 ${showEnvelope && showAvg ? "" : "opacity-30"}`}
          ></span>
          <span class={showEnvelope && showAvg ? "text-slate-100" : "text-slate-400"}>
            {hasSide ? "Mid (L+R)" : i18n.t("slice.avg")}
          </span>
        </span>
        <span
          class={`font-mono text-[11px] ${showEnvelope && showAvg ? "text-emerald-300" : "text-slate-500"}`}
        >
          {showEnvelope && showAvg ? "✓" : ""}
        </span>
      </button>

      {#if hasSide}
        <button
          type="button"
          role="menuitemcheckbox"
          aria-checked={showEnvelope && showSide}
          class={itemCls}
          onclick={onToggleSide}
        >
          <span class="inline-flex items-center gap-2">
            <span class={`w-2 h-2 rounded-full bg-red-400 ${showEnvelope && showSide ? "" : "opacity-30"}`}
            ></span>
            <span class={showEnvelope && showSide ? "text-slate-100" : "text-slate-400"}>
              {i18n.t("slice.side")} (L−R)
            </span>
          </span>
          <span
            class={`font-mono text-[11px] ${showEnvelope && showSide ? "text-red-300" : "text-slate-500"}`}
          >
            {showEnvelope && showSide ? "✓" : ""}
          </span>
        </button>
      {/if}

      {#if hasLR}
        <button
          type="button"
          role="menuitemcheckbox"
          aria-checked={showEnvelope && showLeft}
          class={itemCls}
          onclick={onToggleLeft}
        >
          <span class="inline-flex items-center gap-2">
            <span class={`w-2 h-2 rounded-full bg-sky-400 ${showEnvelope && showLeft ? "" : "opacity-30"}`}
            ></span>
            <span class={showEnvelope && showLeft ? "text-slate-100" : "text-slate-400"}>
              {i18n.t("slice.left")}
            </span>
          </span>
          <span
            class={`font-mono text-[11px] ${showEnvelope && showLeft ? "text-sky-300" : "text-slate-500"}`}
          >
            {showEnvelope && showLeft ? "✓" : ""}
          </span>
        </button>

        <button
          type="button"
          role="menuitemcheckbox"
          aria-checked={showEnvelope && showRight}
          class={itemCls}
          onclick={onToggleRight}
        >
          <span class="inline-flex items-center gap-2">
            <span class={`w-2 h-2 rounded-full bg-pink-400 ${showEnvelope && showRight ? "" : "opacity-30"}`}
            ></span>
            <span class={showEnvelope && showRight ? "text-slate-100" : "text-slate-400"}>
              {i18n.t("slice.right")}
            </span>
          </span>
          <span
            class={`font-mono text-[11px] ${showEnvelope && showRight ? "text-pink-300" : "text-slate-500"}`}
          >
            {showEnvelope && showRight ? "✓" : ""}
          </span>
        </button>
      {/if}

      <div role="separator" class={sepCls}></div>

      <button
        type="button"
        role="menuitemcheckbox"
        aria-checked={showPeakPin}
        class={itemCls}
        onclick={onTogglePeakPin}
      >
        <span>{i18n.t("slice.peakPin")}</span>
        <span class={`font-mono text-[11px] ${showPeakPin ? "text-amber-300" : "text-slate-500"}`}>
          {showPeakPin ? "✓" : ""}
        </span>
      </button>
    {/if}
  </div>
</div>
