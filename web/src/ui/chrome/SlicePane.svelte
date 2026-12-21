<script lang="ts">
  interface Props {
    visible: boolean;
    onContextMenu?: (clientX: number, clientY: number) => void;
    onPointerMove?: (cssX: number, cssY: number) => void;
    onPointerLeave?: () => void;
    paneEl?: HTMLElement;
    canvasEl?: HTMLCanvasElement;
  }

  let {
    visible,
    onContextMenu,
    onPointerMove,
    onPointerLeave,
    paneEl = $bindable(),
    canvasEl = $bindable(),
  }: Props = $props();

  function handleContextMenu(ev: MouseEvent): void {
    ev.preventDefault();
    ev.stopPropagation();
    onContextMenu?.(ev.clientX, ev.clientY);
  }

  function handlePointerMove(ev: PointerEvent): void {
    if (!canvasEl) return;
    const rect = canvasEl.getBoundingClientRect();
    onPointerMove?.(ev.clientX - rect.left, ev.clientY - rect.top);
  }
</script>

<aside
  bind:this={paneEl}
  class="w-56 shrink-0 flex flex-col bg-[#0b0e15] border-l border-slate-400/15"
  hidden={!visible}
  aria-label="2D spectrum cross-section"
  oncontextmenu={handleContextMenu}
>
  <canvas
    bind:this={canvasEl}
    class="block w-full h-full cursor-crosshair"
    onpointermove={handlePointerMove}
    onpointerleave={() => onPointerLeave?.()}
  ></canvas>
</aside>
