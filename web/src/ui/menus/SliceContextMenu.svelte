<script lang="ts">
  import { i18n } from "../../i18n/i18n.svelte";
  import {
    type NebulaColorMode,
    type NebulaDecayMode,
    type SliceLiveMode,
    type SlicePeakPinCount,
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
    peakPinCount: SlicePeakPinCount;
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
    onSetPeakPinCount: (count: SlicePeakPinCount) => void;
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
    peakPinCount,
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
    onSetPeakPinCount,
    onSetNebulaColorMode,
    onSetNebulaDecay,
    onToggleNebulaShowHalo,
  }: Props = $props();

  let menuEl: HTMLDivElement | undefined;
  let desiredX = 0;
  let desiredY = 0;

  function clampMenuPosition(): void {
    if (!menuEl) return;
    const w = menuEl.offsetWidth || 236;
    const h = menuEl.offsetHeight || 220;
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
  const PEAK_COUNTS: readonly SlicePeakPinCount[] = [1, 2, 3];
</script>

<div
  bind:this={menuEl}
  popover="auto"
  id="slice-context-menu"
  class="fixed m-0 inset-auto p-1.5 min-w-58 rounded-lg border border-slate-400/35 bg-surface/96 text-slate-100 shadow-2xl"
>
  <div role="menu" tabindex="-1" aria-label={i18n.t("slice.title")}>
    {#if isStereo}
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
    {/if}

    {#if isStereo && viewMode === "nebula"}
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
              ? "border-sky-400/70 bg-sky-500/20 text-sky-100"
              : "border-slate-400/20 bg-elevated text-slate-400 hover:text-slate-100"
          }`}
          onclick={() => onSetNebulaColorMode("pan")}
        >
          {i18n.t("nebula.color.pan")}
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

      <div class="grid grid-cols-3 gap-1 px-1.5 pt-0.5 pb-1">
        <button
          type="button"
          role="menuitemradio"
          aria-checked={nebulaShowHalo && nebulaDecay === "fast"}
          class={`py-1 px-1.5 rounded border text-[11px] font-medium cursor-pointer transition-colors ${
            nebulaShowHalo && nebulaDecay === "fast"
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
          aria-checked={nebulaShowHalo && nebulaDecay === "normal"}
          class={`py-1 px-1.5 rounded border text-[11px] font-medium cursor-pointer transition-colors ${
            nebulaShowHalo && nebulaDecay === "normal"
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
          aria-checked={nebulaShowHalo && nebulaDecay === "slow"}
          class={`py-1 px-1.5 rounded border text-[11px] font-medium cursor-pointer transition-colors ${
            nebulaShowHalo && nebulaDecay === "slow"
              ? "border-violet-400/70 bg-violet-500/20 text-violet-100"
              : "border-slate-400/20 bg-elevated text-slate-400 hover:text-slate-100"
          }`}
          onclick={() => onSetNebulaDecay("slow")}
        >
          {i18n.t("nebula.decay.slow")}
        </button>
      </div>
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

      {#if hasSide || hasLR}
        <div class="grid grid-cols-[minmax(0,1fr)_minmax(0,1.45fr)] gap-1.5 px-1.5 py-1 items-stretch">
          <div class="flex flex-col justify-end gap-1 pb-[5px]">
            <button
              type="button"
              role="menuitemcheckbox"
              aria-checked={showEnvelope}
              class={`flex items-center justify-center gap-1 h-6.5 px-1.5 rounded border text-[11px] font-medium cursor-pointer transition-colors ${
                showEnvelope
                  ? "border-amber-400/60 bg-amber-500/18 text-amber-100"
                  : "border-slate-400/20 bg-elevated text-slate-400 hover:text-slate-100"
              }`}
              onclick={onToggleEnvelope}
            >
              <span class={`font-mono text-[10px] ${showEnvelope ? "text-amber-300" : "text-slate-600"}`}>
                {showEnvelope ? "✓" : "○"}
              </span>
              <span class="truncate">{i18n.t("btn.env")}</span>
            </button>

            <button
              type="button"
              role="menuitemcheckbox"
              aria-checked={showEnvelope && showPeak}
              class={`flex items-center justify-center gap-1.5 h-6.5 px-1.5 rounded border text-[11px] font-medium cursor-pointer transition-colors ${
                showEnvelope && showPeak
                  ? "border-amber-400/55 bg-amber-500/14 text-slate-100"
                  : "border-slate-400/20 bg-elevated text-slate-400 hover:text-slate-100"
              }`}
              onclick={onTogglePeak}
            >
              <span
                class={`w-2 h-2 rounded-full bg-amber-500 shrink-0 ${showEnvelope && showPeak ? "" : "opacity-30"}`}
              ></span>
              <span class="truncate">{i18n.t("slice.peak")}</span>
            </button>
          </div>

          <div class="rounded-md border border-slate-400/20 bg-slate-900/55 p-1">
            <div class="text-[9.5px] text-slate-400 text-center leading-none mb-1 font-medium">
              {i18n.t("slice.avg")}
            </div>
            <div class="grid grid-cols-2 gap-1">
              {#if hasLR}
                <button
                  type="button"
                  role="menuitemcheckbox"
                  aria-checked={showEnvelope && showLeft}
                  title={`${i18n.t("slice.left")} · ${i18n.t("slice.avg")}`}
                  class={`flex items-center justify-center gap-1 h-6.5 px-1 rounded border text-[11px] font-mono cursor-pointer transition-colors ${
                    showEnvelope && showLeft
                      ? "border-sky-400/65 bg-sky-500/20 text-sky-100"
                      : "border-slate-400/20 bg-elevated text-slate-400 hover:text-slate-100"
                  }`}
                  onclick={onToggleLeft}
                >
                  <span
                    class={`w-1.5 h-1.5 rounded-full bg-sky-400 ${showEnvelope && showLeft ? "" : "opacity-30"}`}
                  ></span>
                  <span>L</span>
                </button>

                <button
                  type="button"
                  role="menuitemcheckbox"
                  aria-checked={showEnvelope && showRight}
                  title={`${i18n.t("slice.right")} · ${i18n.t("slice.avg")}`}
                  class={`flex items-center justify-center gap-1 h-6.5 px-1 rounded border text-[11px] font-mono cursor-pointer transition-colors ${
                    showEnvelope && showRight
                      ? "border-pink-400/65 bg-pink-500/20 text-pink-100"
                      : "border-slate-400/20 bg-elevated text-slate-400 hover:text-slate-100"
                  }`}
                  onclick={onToggleRight}
                >
                  <span
                    class={`w-1.5 h-1.5 rounded-full bg-pink-400 ${showEnvelope && showRight ? "" : "opacity-30"}`}
                  ></span>
                  <span>R</span>
                </button>
              {/if}

              <button
                type="button"
                role="menuitemcheckbox"
                aria-checked={showEnvelope && showAvg}
                title={`Mid (L+R) · ${i18n.t("slice.avg")}`}
                class={`flex items-center justify-center gap-1 h-6.5 px-1 rounded border text-[11px] font-mono cursor-pointer transition-colors ${
                  showEnvelope && showAvg
                    ? "border-emerald-400/65 bg-emerald-500/20 text-emerald-100"
                    : "border-slate-400/20 bg-elevated text-slate-400 hover:text-slate-100"
                }`}
                onclick={onToggleAvg}
              >
                <span
                  class={`w-1.5 h-1.5 rounded-full bg-emerald-400 ${showEnvelope && showAvg ? "" : "opacity-30"}`}
                ></span>
                <span>M</span>
              </button>

              {#if hasSide}
                <button
                  type="button"
                  role="menuitemcheckbox"
                  aria-checked={showEnvelope && showSide}
                  title={`${i18n.t("slice.side")} (L−R) · ${i18n.t("slice.avg")}`}
                  class={`flex items-center justify-center gap-1 h-6.5 px-1 rounded border text-[11px] font-mono cursor-pointer transition-colors ${
                    showEnvelope && showSide
                      ? "border-red-400/65 bg-red-500/20 text-red-100"
                      : "border-slate-400/20 bg-elevated text-slate-400 hover:text-slate-100"
                  }`}
                  onclick={onToggleSide}
                >
                  <span
                    class={`w-1.5 h-1.5 rounded-full bg-red-400 ${showEnvelope && showSide ? "" : "opacity-30"}`}
                  ></span>
                  <span>S</span>
                </button>
              {/if}
            </div>
          </div>
        </div>
      {:else}
        <div class="grid grid-cols-3 gap-1 px-1.5 py-1">
          <button
            type="button"
            role="menuitemcheckbox"
            aria-checked={showEnvelope}
            class={`flex items-center justify-center gap-1 py-1 px-1.5 rounded border text-[11px] font-medium cursor-pointer transition-colors ${
              showEnvelope
                ? "border-amber-400/60 bg-amber-500/18 text-amber-100"
                : "border-slate-400/20 bg-elevated text-slate-400 hover:text-slate-100"
            }`}
            onclick={onToggleEnvelope}
          >
            <span class={`font-mono text-[10px] ${showEnvelope ? "text-amber-300" : "text-slate-600"}`}>
              {showEnvelope ? "✓" : "○"}
            </span>
            <span class="truncate">{i18n.t("btn.env")}</span>
          </button>

          <button
            type="button"
            role="menuitemcheckbox"
            aria-checked={showEnvelope && showPeak}
            class={`flex items-center justify-center gap-1 py-1 px-1.5 rounded border text-[11px] font-medium cursor-pointer transition-colors ${
              showEnvelope && showPeak
                ? "border-amber-400/55 bg-amber-500/14 text-slate-100"
                : "border-slate-400/20 bg-elevated text-slate-400 hover:text-slate-100"
            }`}
            onclick={onTogglePeak}
          >
            <span
              class={`w-1.5 h-1.5 rounded-full bg-amber-500 shrink-0 ${showEnvelope && showPeak ? "" : "opacity-30"}`}
            ></span>
            <span class="truncate">{i18n.t("slice.peak")}</span>
          </button>

          <button
            type="button"
            role="menuitemcheckbox"
            aria-checked={showEnvelope && showAvg}
            class={`flex items-center justify-center gap-1 py-1 px-1.5 rounded border text-[11px] font-medium cursor-pointer transition-colors ${
              showEnvelope && showAvg
                ? "border-emerald-400/65 bg-emerald-500/20 text-emerald-100"
                : "border-slate-400/20 bg-elevated text-slate-400 hover:text-slate-100"
            }`}
            onclick={onToggleAvg}
          >
            <span
              class={`w-1.5 h-1.5 rounded-full bg-emerald-400 shrink-0 ${showEnvelope && showAvg ? "" : "opacity-30"}`}
            ></span>
            <span class="truncate">{i18n.t("slice.avg")}</span>
          </button>
        </div>
      {/if}

      <div role="separator" class={sepCls}></div>

      <div class="flex items-center justify-between gap-2 px-1 py-0.5">
        <button
          type="button"
          role="menuitemcheckbox"
          aria-checked={showPeakPin}
          class="inline-flex items-center gap-1.5 py-1 px-1.5 rounded border-0 bg-transparent text-[12px] cursor-pointer hover:bg-hover transition-colors min-w-0"
          onclick={onTogglePeakPin}
        >
          <span
            class={`font-mono text-[11px] w-3 text-center shrink-0 ${showPeakPin ? "text-amber-300" : "text-slate-600"}`}
          >
            {showPeakPin ? "✓" : ""}
          </span>
          <span class={`truncate ${showPeakPin ? "text-slate-100" : "text-slate-400"}`}>
            {i18n.t("slice.peakPin")}
          </span>
        </button>

        <div class="inline-flex items-center gap-1 shrink-0">
          {#each PEAK_COUNTS as count (count)}
            <button
              type="button"
              role="menuitemradio"
              aria-checked={showPeakPin && peakPinCount === count}
              class={`w-6 py-0.5 rounded border text-[11px] font-mono text-center cursor-pointer transition-colors ${
                showPeakPin && peakPinCount === count
                  ? "border-amber-400/70 bg-amber-500/20 text-amber-200 font-semibold"
                  : "border-slate-400/20 bg-elevated text-slate-400 hover:text-slate-100"
              }`}
              onclick={() => onSetPeakPinCount(count)}
            >
              {count}
            </button>
          {/each}
        </div>
      </div>
    {/if}
  </div>
</div>
