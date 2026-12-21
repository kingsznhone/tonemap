<script lang="ts">
  import tonemapIcon from "../../assets/tonemap-icon.png";
  import { formatFreqHz, formatTimeSec } from "../../bridge/protocol";
  import { i18n } from "../../i18n/i18n.svelte";
  import type { SelectionBox } from "../../renderer/spectrogram_renderer";

  interface Props {
    hasDoc: boolean;
    isNativeHost: boolean;
    isDraggingFile: boolean;
    soloBox: SelectionBox | null;
    onOpenDialog: () => void;
    onLoadDemo: () => void;
    onExitSolo: () => void;
  }

  let { hasDoc, isNativeHost, isDraggingFile, soloBox, onOpenDialog, onLoadDemo, onExitSolo }: Props =
    $props();

  const soloBannerLabel = $derived(
    soloBox
      ? soloBox.hasFreqBand
        ? i18n.t("status.bandpassActive", {
            f0: formatFreqHz(soloBox.f0),
            f1: formatFreqHz(soloBox.f1),
            t0: formatTimeSec(soloBox.t0, true),
            t1: formatTimeSec(soloBox.t1, true),
          })
        : i18n.t("status.timeSelectActive", {
            t0: formatTimeSec(soloBox.t0, true),
            t1: formatTimeSec(soloBox.t1, true),
          })
      : "",
  );
</script>

{#if !hasDoc}
  <div class="absolute inset-0 grid place-items-center pointer-events-none">
    <div
      class="pointer-events-auto text-center max-w-lg px-9 py-8 rounded-xl bg-surface/92 border border-dashed border-slate-400/35"
    >
      <img
        src={tonemapIcon}
        alt=""
        width="56"
        height="56"
        draggable="false"
        class="w-14 h-14 mx-auto mb-3.5 select-none drop-shadow-[0_4px_16px_rgba(245,158,11,0.3)]"
      />
      <div class="text-[17px] font-semibold mb-2.5">{i18n.t("empty.title")}</div>
      <p class="m-0 mb-5 text-[13.5px] text-slate-400 leading-relaxed">{i18n.t("empty.sub")}</p>
      <div class="flex justify-center gap-2.5">
        <button
          type="button"
          class="inline-flex items-center justify-center px-4 py-2 rounded-md border border-amber-500/55 bg-amber-500/20 text-amber-200 text-[13.5px] font-medium cursor-pointer hover:bg-amber-500/30"
          onclick={onOpenDialog}
        >
          {i18n.t("empty.open")}
        </button>
        {#if !isNativeHost}
          <button
            type="button"
            class="inline-flex items-center justify-center px-4 py-2 rounded-md border border-slate-400/20 bg-elevated text-slate-100 text-[13.5px] font-medium cursor-pointer hover:bg-hover"
            onclick={onLoadDemo}
          >
            {i18n.t("empty.demo")}
          </button>
        {/if}
      </div>
    </div>
  </div>
{/if}

{#if isDraggingFile}
  <div
    class="absolute inset-2.5 grid place-items-center bg-canvas/80 border-2 border-dashed border-amber-500 rounded-xl z-20 pointer-events-none"
  >
    <div class="px-6 py-3.5 rounded-lg bg-amber-500/15 text-amber-200 font-semibold text-base">
      {i18n.t("drop.release")}
    </div>
  </div>
{/if}

{#if soloBox}
  <div
    class="absolute top-6 left-1/2 -translate-x-1/2 z-15 inline-flex items-center gap-2.5 py-1.5 pl-3.5 pr-2.5 rounded-full bg-[#0b0f18]/92 border border-sky-400/65 shadow-xl text-sky-100 text-[13px] whitespace-nowrap"
  >
    <span class="w-2 h-2 rounded-full bg-sky-400 shadow-[0_0_8px_#38bdf8]" aria-hidden="true"></span>
    <span class="font-mono">{soloBannerLabel}</span>
    <button
      type="button"
      class="py-0.5 px-2.5 rounded-full border border-sky-400/55 bg-sky-400/20 text-sky-200 text-xs font-semibold cursor-pointer hover:bg-sky-400/35 hover:text-white"
      onclick={onExitSolo}
    >
      {i18n.t("bandpass.exitShort")}
    </button>
  </div>
{/if}
