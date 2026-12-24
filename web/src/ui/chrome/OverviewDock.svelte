<script lang="ts">
  import { i18n } from "../../i18n/i18n.svelte";
  import type { OverviewMode } from "../../renderer/spectrogram_renderer";

  interface Props {
    hasDoc: boolean;
    overviewMode: OverviewMode;
    showSlice: boolean;
    clippedCount: number;
    clipIdx: number;
    canvasEl?: HTMLCanvasElement;
    onCycleMode: () => void;
    onJumpClip: (delta: -1 | 1) => void;
    onDragPan: (clientX: number) => void;
    onClickAt: (clientX: number, ctrlKey: boolean) => void;
    onResetZoom: () => void;
  }

  let {
    hasDoc,
    overviewMode,
    showSlice,
    clippedCount,
    clipIdx,
    canvasEl = $bindable(),
    onCycleMode,
    onJumpClip,
    onDragPan,
    onClickAt,
    onResetZoom,
  }: Props = $props();

  let dragging = false;
  let downX = 0;
  let moved = false;

  function handlePointerDown(ev: PointerEvent): void {
    if (ev.button !== 0 || !hasDoc) return;
    dragging = true;
    downX = ev.clientX;
    moved = false;
    (ev.currentTarget as HTMLCanvasElement).setPointerCapture(ev.pointerId);
  }

  function handlePointerMove(ev: PointerEvent): void {
    if (!dragging) return;
    if (Math.abs(ev.clientX - downX) > 3) moved = true;
    if (moved) {
      onDragPan(ev.clientX);
    }
  }

  function handlePointerUp(ev: PointerEvent): void {
    if (!dragging) return;
    dragging = false;
    const el = ev.currentTarget as HTMLCanvasElement;
    if (el.hasPointerCapture(ev.pointerId)) el.releasePointerCapture(ev.pointerId);
    if (!moved) {
      onClickAt(ev.clientX, ev.ctrlKey || ev.metaKey);
    }
  }

  function handlePointerCancel(ev: PointerEvent): void {
    if (!dragging) return;
    dragging = false;
    moved = false;
    const el = ev.currentTarget as HTMLCanvasElement;
    if (el.hasPointerCapture(ev.pointerId)) el.releasePointerCapture(ev.pointerId);
  }

  const modeLabel = $derived(
    overviewMode === "all"
      ? i18n.t("wave.mode.all")
      : overviewMode === "wave"
        ? i18n.t("wave.mode.wave")
        : overviewMode === "lufs"
          ? i18n.t("wave.mode.lufs")
          : i18n.t("wave.mode.spec"),
  );
</script>

<div class="flex h-12 bg-[#090c13] border-b border-slate-400/15 shrink-0">
  <div class="relative flex-1 min-w-0 h-full">
    <canvas
      bind:this={canvasEl}
      class="block w-full h-full cursor-ew-resize touch-none"
      aria-label="Unified full-song overview strip"
      onpointerdown={handlePointerDown}
      onpointermove={handlePointerMove}
      onpointerup={handlePointerUp}
      onpointercancel={handlePointerCancel}
      ondblclick={onResetZoom}
    ></canvas>
    <button
      type="button"
      class="absolute left-1.5 top-1/2 -translate-y-1/2 w-13 py-1 px-1 rounded border border-slate-400/25 bg-elevated/90 text-[11px] font-medium text-slate-200 hover:bg-hover hover:text-white cursor-pointer"
      title={i18n.t("wave.mode.tip")}
      onclick={onCycleMode}
    >
      {modeLabel}
    </button>
  </div>
  {#if showSlice}
    <div
      class="w-56 shrink-0 flex items-center justify-between gap-1.5 px-2.5 bg-[#0b0e15] border-l border-slate-400/15 text-[11px]"
    >
      {#if clippedCount > 0}
        <span class="text-rose-300 font-mono truncate">
          {i18n.t("wave.clipJump", {
            idx: clipIdx >= 0 ? clipIdx + 1 : 1,
            total: clippedCount,
          })}
        </span>
        <span class="inline-flex items-center gap-1 shrink-0">
          <button
            type="button"
            class="w-6 h-6 p-0 inline-flex items-center justify-center rounded border border-rose-400/45 bg-rose-500/15 text-rose-200 hover:bg-rose-500/30 cursor-pointer"
            title={i18n.t("wave.clipPrev")}
            aria-label={i18n.t("wave.clipPrev")}
            onclick={() => onJumpClip(-1)}
          >
            <svg width="12" height="12" viewBox="0 0 16 16" fill="none" aria-hidden="true">
              <path
                d="M10.25 3.25L5.5 8l4.75 4.75"
                stroke="currentColor"
                stroke-width="1.8"
                stroke-linecap="round"
                stroke-linejoin="round"
              />
            </svg>
          </button>
          <button
            type="button"
            class="w-6 h-6 p-0 inline-flex items-center justify-center rounded border border-rose-400/45 bg-rose-500/15 text-rose-200 hover:bg-rose-500/30 cursor-pointer"
            title={i18n.t("wave.clipNext")}
            aria-label={i18n.t("wave.clipNext")}
            onclick={() => onJumpClip(1)}
          >
            <svg width="12" height="12" viewBox="0 0 16 16" fill="none" aria-hidden="true">
              <path
                d="M5.75 3.25L10.5 8l-4.75 4.75"
                stroke="currentColor"
                stroke-width="1.8"
                stroke-linecap="round"
                stroke-linejoin="round"
              />
            </svg>
          </button>
        </span>
      {:else}
        <span class="text-slate-400 font-mono truncate">{i18n.t("wave.clipNone")}</span>
      {/if}
    </div>
  {/if}
</div>
