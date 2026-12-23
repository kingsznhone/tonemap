<script lang="ts">
  import { i18n } from "../../i18n/i18n.svelte";
  import SectionHeader from "./SectionHeader.svelte";

  interface Props {
    collapsed: boolean;
    onToggleCollapse: () => void;
  }

  let { collapsed, onToggleCollapse }: Props = $props();

  const kbdCls =
    "px-1.5 py-0.5 rounded border border-slate-400/30 bg-elevated text-slate-100 font-mono text-[11.5px]";
</script>

<!-- Shortcuts -->
<section>
  <div class={collapsed ? "" : "mb-2.5"}>
    <SectionHeader title={i18n.t("sec.controls")} {collapsed} onToggle={onToggleCollapse} />
  </div>
  {#if !collapsed}
    <ul class="list-none m-0 p-0 grid gap-2 text-[12.5px] text-slate-400">
      <li class="flex justify-between items-center">
        <kbd class={kbdCls}>1 / 2 / 3</kbd><span>{i18n.t("sc.scale")}</span>
      </li>
      <li class="flex justify-between items-center">
        <kbd class={kbdCls}>T</kbd><span>{i18n.t("sc.transform")}</span>
      </li>
      <li class="flex justify-between items-center">
        <kbd class={kbdCls}>G</kbd><span>{i18n.t("sc.grid")}</span>
      </li>
      <li class="flex justify-between items-center">
        <kbd class={kbdCls}>H</kbd><span>{i18n.t("sc.harmonics")}</span>
      </li>
      <li class="flex justify-between items-center">
        <kbd class={kbdCls}>Ctrl+H / Shift+H</kbd><span>{i18n.t("sc.harmonicSnapPin")}</span>
      </li>
      <li class="flex justify-between items-center">
        <kbd class={kbdCls}>R</kbd><span>{i18n.t("sc.loop")}</span>
      </li>
      <li class="flex justify-between items-center">
        <kbd class={kbdCls}>W A S D X</kbd><span>{i18n.t("sc.channel")}</span>
      </li>
      <li class="flex justify-between items-center">
        <kbd class={kbdCls}>V</kbd><span>{i18n.t("sc.stereoPan")}</span>
      </li>
      <li class="flex justify-between items-center">
        <kbd class={kbdCls}>C</kbd><span>{i18n.t("sc.sliceView")}</span>
      </li>
      <li class="flex justify-between items-center">
        <kbd class={kbdCls}>← / →</kbd><span>{i18n.t("sc.seekAudio")}</span>
      </li>
      <li class="flex justify-between items-center">
        <kbd class={kbdCls}>Ctrl+↑↓←→</kbd><span>{i18n.t("sc.panArrows")}</span>
      </li>
      <li class="flex justify-between items-center">
        <kbd class={kbdCls}>Esc</kbd><span>{i18n.t("sc.esc")}</span>
      </li>
      <li class="flex justify-between items-center">
        <kbd class={kbdCls}>Wheel</kbd><span>{i18n.t("sc.wheel")}</span>
      </li>
      <li class="flex justify-between items-center">
        <kbd class={kbdCls}>Ctrl+Wheel / ±</kbd><span>{i18n.t("sc.ctrlWheel")}</span>
      </li>
      <li class="flex justify-between items-center">
        <kbd class={kbdCls}>Drag</kbd><span>{i18n.t("sc.drag")}</span>
      </li>
      <li class="flex justify-between items-center">
        <kbd class={kbdCls}>Shift+Drag</kbd><span>{i18n.t("sc.shiftDrag")}</span>
      </li>
      <li class="flex justify-between items-center">
        <kbd class={kbdCls}>Ctrl+Drag</kbd><span>{i18n.t("sc.ctrlDrag")}</span>
      </li>
      <li class="flex justify-between items-center">
        <kbd class={kbdCls}>Ctrl+Dbl-Click</kbd><span>{i18n.t("sc.ctrlDblClick")}</span>
      </li>
      <li class="flex justify-between items-center">
        <kbd class={kbdCls}>Alt+Drag</kbd><span>{i18n.t("sc.altDrag")}</span>
      </li>
      <li class="flex justify-between items-center">
        <kbd class={kbdCls}>Click</kbd><span>{i18n.t("sc.click")}</span>
      </li>
      <li class="flex justify-between items-center">
        <kbd class={kbdCls}>Dbl-Click</kbd><span>{i18n.t("sc.dblClick")}</span>
      </li>
    </ul>
  {/if}
</section>
