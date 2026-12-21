<script lang="ts">
  import type { ColormapId } from "../../bridge/protocol";
  import { i18n } from "../../i18n/i18n.svelte";
  import { COLORMAPS, COLORMAP_LIST } from "../../renderer/colormaps";
  import SectionHeader from "./SectionHeader.svelte";

  interface Props {
    colormap: ColormapId;
    floorDb: number;
    ceilingDb: number;
    gamma: number;
    collapsed: boolean;
    onToggleCollapse: () => void;
    onChange: (
      patch: Partial<{ colormap: ColormapId; floorDb: number; ceilingDb: number; gamma: number }>,
    ) => void;
    onReset: () => void;
  }

  let { colormap, floorDb, ceilingDb, gamma, collapsed, onToggleCollapse, onChange, onReset }: Props =
    $props();
  const paletteGradient = $derived(COLORMAPS[colormap].cssGradient.replace("to top", "to right"));

  function handleFloorInput(ev: Event): void {
    const floor = Number((ev.currentTarget as HTMLInputElement).value);
    onChange({ floorDb: floor, ceilingDb: Math.max(floor + 6, ceilingDb) });
  }

  function handleCeilingInput(ev: Event): void {
    const ceil = Number((ev.currentTarget as HTMLInputElement).value);
    onChange({ floorDb: Math.min(ceil - 6, floorDb), ceilingDb: ceil });
  }
</script>

<section class={`border-b border-slate-400/15 ${collapsed ? "pb-2.5 mb-2.5" : "pb-3.5 mb-3.5"}`}>
  <div class={collapsed ? "" : "mb-3"}>
    <SectionHeader title={i18n.t("sec.tonemap")} {collapsed} onToggle={onToggleCollapse}>
      {#snippet badge()}
        <span
          class="text-[11px] font-semibold px-2 py-0.5 rounded border border-amber-500/40 bg-amber-500/15 text-amber-200"
        >
          {i18n.t("sec.tonemap.badge")}
        </span>
      {/snippet}
    </SectionHeader>
  </div>

  {#if !collapsed}
    <div class="mb-3">
      <label class="block text-[13px] text-slate-300 mb-1.5" for="sel-colormap">
        {i18n.t("lbl.palette")}
      </label>
      <select
        id="sel-colormap"
        class="w-full px-2.5 py-2 rounded-md border border-slate-400/20 bg-elevated text-slate-100 text-[13px] focus-visible:outline-2 focus-visible:outline-sky-400"
        value={colormap}
        onchange={(e) => onChange({ colormap: (e.currentTarget as HTMLSelectElement).value as ColormapId })}
      >
        {#each COLORMAP_LIST as cm (cm.id)}
          <option value={cm.id}>{cm.label}</option>
        {/each}
      </select>
      <div
        class="h-3 mt-2 rounded border border-slate-400/20"
        style:background={paletteGradient}
        aria-hidden="true"
      ></div>
    </div>

    <div class="mb-2.5">
      <div class="flex justify-between items-baseline mb-1">
        <label class="text-[13px] text-slate-300" for="rng-floor">{i18n.t("lbl.floor")}</label>
        <output class="text-[12.5px] font-mono text-slate-100" for="rng-floor">{floorDb} dBFS</output>
      </div>
      <input
        type="range"
        id="rng-floor"
        class="w-full cursor-pointer"
        min="-160"
        max="-30"
        step="1"
        value={floorDb}
        title={i18n.t("tip.dblClickReset")}
        oninput={handleFloorInput}
        ondblclick={() => onChange({ floorDb: -110, ceilingDb: Math.max(-104, ceilingDb) })}
      />
    </div>

    <div class="mb-2.5">
      <div class="flex justify-between items-baseline mb-1">
        <label class="text-[13px] text-slate-300" for="rng-ceiling">{i18n.t("lbl.ceiling")}</label>
        <output class="text-[12.5px] font-mono text-slate-100" for="rng-ceiling">{ceilingDb} dBFS</output>
      </div>
      <input
        type="range"
        id="rng-ceiling"
        class="w-full cursor-pointer"
        min="-40"
        max="12"
        step="1"
        value={ceilingDb}
        title={i18n.t("tip.dblClickReset")}
        oninput={handleCeilingInput}
        ondblclick={() => onChange({ floorDb: Math.min(-6, floorDb), ceilingDb: 0 })}
      />
    </div>

    <div class="mb-3">
      <div class="flex justify-between items-baseline mb-1">
        <label class="text-[13px] text-slate-300" for="rng-gamma">{i18n.t("lbl.gamma")}</label>
        <output class="text-[12.5px] font-mono text-slate-100" for="rng-gamma">{gamma.toFixed(2)}</output>
      </div>
      <input
        type="range"
        id="rng-gamma"
        class="w-full cursor-pointer"
        min="0.3"
        max="3.0"
        step="0.05"
        value={gamma}
        title={i18n.t("tip.dblClickReset")}
        oninput={(e) => onChange({ gamma: Number((e.currentTarget as HTMLInputElement).value) })}
        ondblclick={() => onChange({ gamma: 1.0 })}
      />
    </div>

    <button
      type="button"
      class="w-full py-2 px-3 rounded-md border border-slate-400/20 bg-elevated text-slate-300 text-[13px] cursor-pointer hover:text-slate-100 hover:border-slate-400/40"
      onclick={onReset}
    >
      {i18n.t("btn.resetTone")}
    </button>
  {/if}
</section>
