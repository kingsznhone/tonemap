<script lang="ts">
  import { i18n } from "../../i18n/i18n.svelte";
  import type { SliceBandpassAction, SliceBandpassHit } from "../../renderer/spectrogram_renderer";
  import type { WheelSample } from "../../renderer/wheel_gesture";

  interface Props {
    visible: boolean;
    onContextMenu?: (clientX: number, clientY: number) => void;
    onPointerMove?: (cssX: number, cssY: number) => void;
    onPointerLeave?: () => void;
    onFreqWheel?: (clientY: number, deltaY: number, wheelSample?: WheelSample) => void;
    onFreqPanStart?: () => void;
    onFreqPanDrag?: (dyPx: number) => void;
    onBandpassHitTest?: (clientY: number) => SliceBandpassHit;
    onBandpassStart?: (clientY: number, action: SliceBandpassAction) => void;
    onBandpassDrag?: (clientY: number) => void;
    onBandpassCommit?: (clientY: number) => void;
    onBandpassCancel?: () => void;
    onResetFreqZoom?: () => void;
    paneEl?: HTMLElement;
    canvasEl?: HTMLCanvasElement;
  }

  let {
    visible,
    onContextMenu,
    onPointerMove,
    onPointerLeave,
    onFreqWheel,
    onFreqPanStart,
    onFreqPanDrag,
    onBandpassHitTest,
    onBandpassStart,
    onBandpassDrag,
    onBandpassCommit,
    onBandpassCancel,
    onResetFreqZoom,
    paneEl = $bindable(),
    canvasEl = $bindable(),
  }: Props = $props();

  let dragMode = $state<"none" | "pan" | "bandpass_create" | "bandpass_edge" | "bandpass_move">("none");
  let hoverHit = $state<SliceBandpassHit>("none");
  let hovering = false;
  let lastHoverClientY = 0;
  let dragStartY = 0;
  let dragRectLeft = 0;
  let dragRectTop = 0;
  let dragMoved = false;

  const isBandpassDrag = (m: typeof dragMode) =>
    m === "bandpass_create" || m === "bandpass_edge" || m === "bandpass_move";

  const cursorClass = $derived(
    dragMode === "pan" || dragMode === "bandpass_edge"
      ? "cursor-ns-resize"
      : dragMode === "bandpass_move"
        ? "cursor-grabbing"
        : dragMode === "bandpass_create"
          ? "cursor-crosshair"
          : hoverHit === "top" || hoverHit === "bottom"
            ? "cursor-ns-resize"
            : hoverHit === "move"
              ? "cursor-grab"
              : "cursor-crosshair",
  );

  function refreshHoverHit(modHeld: boolean): void {
    if (!hovering || !modHeld || dragMode !== "none") {
      hoverHit = "none";
      return;
    }
    hoverHit = onBandpassHitTest?.(lastHoverClientY) ?? "none";
  }

  $effect(() => {
    const el = canvasEl;
    if (!el) return;
    const onWheel = (ev: WheelEvent) => {
      ev.preventDefault();
      const legacyEv = ev as WheelEvent & { wheelDeltaX?: number; wheelDeltaY?: number };
      onFreqWheel?.(ev.clientY, ev.deltaY, {
        deltaX: ev.deltaX,
        deltaY: ev.deltaY,
        deltaMode: ev.deltaMode,
        ctrlKey: ev.ctrlKey,
        wheelDeltaX: legacyEv.wheelDeltaX,
        wheelDeltaY: legacyEv.wheelDeltaY,
      });
    };
    const onModKey = (ev: KeyboardEvent) => {
      if (ev.key === "Control" || ev.key === "Alt" || ev.key === "Meta") {
        refreshHoverHit(ev.altKey || ev.ctrlKey || ev.metaKey);
      }
    };
    const onBlur = () => {
      hoverHit = "none";
    };
    el.addEventListener("wheel", onWheel, { passive: false });
    window.addEventListener("keydown", onModKey);
    window.addEventListener("keyup", onModKey);
    window.addEventListener("blur", onBlur);
    return () => {
      el.removeEventListener("wheel", onWheel);
      window.removeEventListener("keydown", onModKey);
      window.removeEventListener("keyup", onModKey);
      window.removeEventListener("blur", onBlur);
    };
  });

  function handleContextMenu(ev: MouseEvent): void {
    ev.preventDefault();
    ev.stopPropagation();
    onContextMenu?.(ev.clientX, ev.clientY);
  }

  function handlePointerDown(ev: PointerEvent): void {
    if (ev.button !== 0 || !canvasEl) return;
    const rect = canvasEl.getBoundingClientRect();
    dragRectLeft = rect.left;
    dragRectTop = rect.top;
    dragStartY = ev.clientY;
    dragMoved = false;
    const modHeld = ev.altKey || ev.ctrlKey || ev.metaKey;
    if (modHeld) {
      const hit = onBandpassHitTest?.(ev.clientY) ?? "none";
      if (hit !== "none") {
        canvasEl.setPointerCapture(ev.pointerId);
        dragMode = hit === "move" ? "bandpass_move" : "bandpass_edge";
        onBandpassStart?.(ev.clientY, hit);
      } else if (ev.altKey) {
        canvasEl.setPointerCapture(ev.pointerId);
        dragMode = "bandpass_create";
        onBandpassStart?.(ev.clientY, "create");
      }
      return;
    }
    canvasEl.setPointerCapture(ev.pointerId);
    dragMode = "pan";
    onFreqPanStart?.();
  }

  function handlePointerMove(ev: PointerEvent): void {
    if (!canvasEl) return;
    hovering = true;
    lastHoverClientY = ev.clientY;
    if (dragMode === "pan") {
      const dy = ev.clientY - dragStartY;
      if (Math.abs(dy) > 2) dragMoved = true;
      if (dragMoved) {
        onFreqPanDrag?.(dy);
      }
      return;
    }
    if (isBandpassDrag(dragMode)) {
      onPointerMove?.(ev.clientX - dragRectLeft, ev.clientY - dragRectTop);
      const dy = ev.clientY - dragStartY;
      const threshold = dragMode === "bandpass_create" ? 4 : 2;
      if (Math.abs(dy) >= threshold) dragMoved = true;
      if (dragMoved) {
        onBandpassDrag?.(ev.clientY);
      }
      return;
    }
    onPointerMove?.(ev.offsetX, ev.offsetY);
    refreshHoverHit(ev.altKey || ev.ctrlKey || ev.metaKey);
  }

  function handlePointerUp(ev: PointerEvent): void {
    if (dragMode === "none") return;
    const mode = dragMode;
    const moved = dragMoved;
    dragMode = "none";
    dragMoved = false;
    if (canvasEl?.hasPointerCapture(ev.pointerId)) {
      canvasEl.releasePointerCapture(ev.pointerId);
    }
    if (isBandpassDrag(mode) && moved) {
      onBandpassCommit?.(ev.clientY);
    }
    refreshHoverHit(ev.altKey || ev.ctrlKey || ev.metaKey);
  }

  function handlePointerCancel(ev: PointerEvent): void {
    if (dragMode === "none") return;
    const mode = dragMode;
    const moved = dragMoved;
    dragMode = "none";
    dragMoved = false;
    if (canvasEl?.hasPointerCapture(ev.pointerId)) {
      canvasEl.releasePointerCapture(ev.pointerId);
    }
    if (isBandpassDrag(mode) && moved) {
      onBandpassCancel?.();
    }
    hoverHit = "none";
  }
</script>

<aside
  bind:this={paneEl}
  class="w-56 shrink-0 flex flex-col bg-[#0b0e15] border-l border-slate-400/15"
  hidden={!visible}
  aria-label={i18n.t("slice.title")}
  data-hint={`${i18n.t("sc.sliceDrag")} · Wheel: ${i18n.t("sc.ctrlWheel")} · Ctrl/Alt+Drag: ${i18n.t("sc.altDrag")}`}
  oncontextmenu={handleContextMenu}
>
  <canvas
    bind:this={canvasEl}
    class={`block w-full h-full ${cursorClass}`}
    onpointerdown={handlePointerDown}
    onpointermove={handlePointerMove}
    onpointerup={handlePointerUp}
    onpointercancel={handlePointerCancel}
    onpointerleave={() => {
      hovering = false;
      hoverHit = "none";
      if (dragMode === "none") onPointerLeave?.();
    }}
    ondblclick={() => onResetFreqZoom?.()}
  ></canvas>
</aside>
