<script lang="ts">
  import { i18n } from "../../i18n/i18n.svelte";

  interface Props {
    visible: boolean;
    onContextMenu?: (clientX: number, clientY: number) => void;
    onPointerMove?: (cssX: number, cssY: number) => void;
    onPointerLeave?: () => void;
    onFreqWheel?: (clientY: number, deltaY: number) => void;
    onFreqPanStart?: () => void;
    onFreqPanDrag?: (dyPx: number) => void;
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
    onResetFreqZoom,
    paneEl = $bindable(),
    canvasEl = $bindable(),
  }: Props = $props();

  let draggingFreq = $state(false);
  let dragStartY = 0;
  let dragMoved = false;

  $effect(() => {
    const el = canvasEl;
    if (!el) return;
    const onWheel = (ev: WheelEvent) => {
      if (!ev.altKey) return;
      ev.preventDefault();
      onFreqWheel?.(ev.clientY, ev.deltaY);
    };
    el.addEventListener("wheel", onWheel, { passive: false });
    return () => el.removeEventListener("wheel", onWheel);
  });

  function handleContextMenu(ev: MouseEvent): void {
    ev.preventDefault();
    ev.stopPropagation();
    onContextMenu?.(ev.clientX, ev.clientY);
  }

  function handlePointerDown(ev: PointerEvent): void {
    if (ev.button !== 0 || !canvasEl) return;
    canvasEl.setPointerCapture(ev.pointerId);
    draggingFreq = true;
    dragStartY = ev.clientY;
    dragMoved = false;
    onFreqPanStart?.();
  }

  function handlePointerMove(ev: PointerEvent): void {
    if (!canvasEl) return;
    if (draggingFreq) {
      const dy = ev.clientY - dragStartY;
      if (Math.abs(dy) > 2) dragMoved = true;
      if (dragMoved) {
        onFreqPanDrag?.(dy);
      }
      return;
    }
    const rect = canvasEl.getBoundingClientRect();
    onPointerMove?.(ev.clientX - rect.left, ev.clientY - rect.top);
  }

  function handlePointerUp(ev: PointerEvent): void {
    if (!draggingFreq) return;
    draggingFreq = false;
    dragMoved = false;
    if (canvasEl?.hasPointerCapture(ev.pointerId)) {
      canvasEl.releasePointerCapture(ev.pointerId);
    }
  }
</script>

<aside
  bind:this={paneEl}
  class="w-56 shrink-0 flex flex-col bg-[#0b0e15] border-l border-slate-400/15"
  hidden={!visible}
  aria-label={i18n.t("slice.title")}
  data-hint={`${i18n.t("sc.sliceDrag")} · Alt+Wheel: ${i18n.t("sc.ctrlWheel")}`}
  oncontextmenu={handleContextMenu}
>
  <canvas
    bind:this={canvasEl}
    class={`block w-full h-full ${draggingFreq ? "cursor-ns-resize" : "cursor-crosshair"}`}
    onpointerdown={handlePointerDown}
    onpointermove={handlePointerMove}
    onpointerup={handlePointerUp}
    onpointercancel={handlePointerUp}
    onpointerleave={() => {
      if (!draggingFreq) onPointerLeave?.();
    }}
    ondblclick={() => onResetFreqZoom?.()}
  ></canvas>
</aside>
