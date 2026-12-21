<script lang="ts">
  interface Props {
    visible: boolean;
    onContextMenu?: (clientX: number, clientY: number) => void;
    paneEl?: HTMLElement;
    canvasEl?: HTMLCanvasElement;
  }

  let {
    visible,
    onContextMenu,
    paneEl = $bindable(),
    canvasEl = $bindable(),
  }: Props = $props();

  function handleContextMenu(ev: MouseEvent): void {
    ev.preventDefault();
    ev.stopPropagation();
    onContextMenu?.(ev.clientX, ev.clientY);
  }
</script>

<aside
  bind:this={paneEl}
  class="w-56 shrink-0 flex flex-col bg-[#0b0e15] border-l border-slate-400/15"
  hidden={!visible}
  aria-label="2D spectrum cross-section"
  oncontextmenu={handleContextMenu}
>
  <canvas bind:this={canvasEl} class="block w-full h-full"></canvas>
</aside>
