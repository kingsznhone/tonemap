<script lang="ts">
  import tonemapIcon from "../../assets/tonemap-icon.png";
  import { i18n } from "../../i18n/i18n.svelte";
  import type { SelectionBox } from "../../renderer/spectrogram_renderer";
  import { MARGIN_BOTTOM, MARGIN_LEFT, MARGIN_RIGHT, MARGIN_TOP } from "../../renderer/viewport";
  import { formatSoloLabel } from "../formatters";

  interface Props {
    hasDoc: boolean;
    isNativeHost: boolean;
    isDraggingFile: boolean;
    isTransitioning?: boolean;
    isWaveformMode?: boolean;
    soloBox: SelectionBox | null;
    onOpenDialog: () => void;
    onLoadDemo: () => void;
    onExitSolo: () => void;
    onExitWaveform?: () => void;
  }

  let {
    hasDoc,
    isNativeHost,
    isDraggingFile,
    isTransitioning = false,
    isWaveformMode = false,
    soloBox,
    onOpenDialog,
    onLoadDemo,
    onExitSolo,
    onExitWaveform,
  }: Props = $props();

  const soloBannerLabel = $derived(formatSoloLabel(soloBox));
</script>

{#if !hasDoc}
  <div
    class="absolute @container grid place-items-center p-4 pointer-events-none overflow-hidden"
    style:left="{MARGIN_LEFT}px"
    style:right="{MARGIN_RIGHT}px"
    style:top="{MARGIN_TOP}px"
    style:bottom="{MARGIN_BOTTOM}px"
  >
    <div
      class="pointer-events-auto text-center w-full max-w-lg px-4 py-5 @xs:px-6 @xs:py-6 @md:px-9 @md:py-8 rounded-xl bg-surface/92 border border-dashed border-slate-400/35 overflow-hidden"
    >
      <img
        src={tonemapIcon}
        alt=""
        width="56"
        height="56"
        draggable="false"
        class="w-11 h-11 @xs:w-14 @xs:h-14 mx-auto mb-2.5 @xs:mb-3.5 select-none drop-shadow-[0_4px_16px_rgba(245,158,11,0.3)]"
      />
      <div class="text-[14.5px] @xs:text-[16px] @md:text-[17px] font-semibold mb-2 @xs:mb-2.5 text-balance">
        {i18n.t("empty.title")}
      </div>
      <p
        class="m-0 mb-4 @xs:mb-5 text-[12px] @xs:text-[13px] @md:text-[13.5px] text-slate-400 leading-relaxed text-balance break-words"
      >
        {i18n.t("empty.sub")}
      </p>
      <div class="flex flex-wrap justify-center gap-2.5">
        <button
          type="button"
          class="inline-flex items-center justify-center px-3.5 py-1.5 @xs:px-4 @xs:py-2 rounded-md border border-amber-500/55 bg-amber-500/20 text-amber-200 text-[13px] @xs:text-[13.5px] font-medium cursor-pointer hover:bg-amber-500/30"
          onclick={onOpenDialog}
        >
          {i18n.t("empty.open")}
        </button>
        {#if !isNativeHost}
          <button
            type="button"
            class="inline-flex items-center justify-center px-3.5 py-1.5 @xs:px-4 @xs:py-2 rounded-md border border-slate-400/20 bg-elevated text-slate-100 text-[13px] @xs:text-[13.5px] font-medium cursor-pointer hover:bg-hover"
            onclick={onLoadDemo}
          >
            {i18n.t("empty.demo")}
          </button>
        {/if}
      </div>
    </div>
  </div>
{/if}

{#if hasDoc && isTransitioning}
  <div
    class="absolute h-[2px] z-15 pointer-events-none overflow-hidden bg-cyan-500/15"
    style:left="{MARGIN_LEFT}px"
    style:right="{MARGIN_RIGHT}px"
    style:top="{MARGIN_TOP}px"
    aria-hidden="true"
  >
    <div
      class="h-full w-1/3 bg-gradient-to-r from-transparent via-cyan-400 to-transparent animate-[pulse_0.9s_ease-in-out_infinite]"
      style="margin-left: 33%;"
    ></div>
  </div>
{/if}

{#if isDraggingFile}
  <div
    class="absolute inset-2.5 grid place-items-center p-4 bg-canvas/80 border-2 border-dashed border-amber-500 rounded-xl z-20 pointer-events-none"
  >
    <div
      class="px-5 py-3 rounded-lg bg-amber-500/15 text-amber-200 font-semibold text-sm sm:text-base text-center max-w-full"
    >
      {i18n.t("drop.release")}
    </div>
  </div>
{/if}

{#if hasDoc && isWaveformMode && onExitWaveform}
  <div class="absolute top-6 right-16 z-15 pointer-events-none" style:right="{MARGIN_RIGHT + 8}px">
    <div
      class="pointer-events-auto inline-flex items-center gap-2 py-1 pl-2.5 pr-1.5 rounded-lg bg-[#0b0f18]/70 backdrop-blur-[3px] border border-cyan-400/35 shadow-lg text-slate-200 text-xs"
    >
      <span class="w-1.5 h-1.5 shrink-0 rounded-full bg-cyan-400 shadow-[0_0_8px_#22d3ee]" aria-hidden="true"
      ></span>
      <span class="font-medium">{i18n.t("wave.badge")}</span>
      <button
        type="button"
        class="shrink-0 py-0.5 px-2 rounded-md border border-slate-400/30 bg-slate-200/10 text-slate-200 text-[11.5px] font-medium cursor-pointer hover:bg-slate-200/20 hover:text-white transition-colors"
        onclick={onExitWaveform}
      >
        {i18n.t("wave.backShort")}
      </button>
    </div>
  </div>
{/if}

{#if soloBox}
  <div
    class="absolute top-6 px-2 z-15 flex justify-center pointer-events-none"
    style:left="{MARGIN_LEFT}px"
    style:right="{MARGIN_RIGHT}px"
  >
    <div
      class="pointer-events-auto inline-flex items-center gap-2 max-w-full py-1 pl-2.5 pr-1.5 rounded-lg bg-[#0b0f18]/62 backdrop-blur-[3px] border border-sky-400/45 shadow-lg text-sky-100 text-xs sm:text-[12.5px]"
    >
      <span class="w-1.5 h-1.5 shrink-0 rounded-full bg-sky-400 shadow-[0_0_8px_#38bdf8]" aria-hidden="true"
      ></span>
      <span class="font-mono tabular-nums truncate">{soloBannerLabel}</span>
      <button
        type="button"
        class="shrink-0 py-0.5 px-2 rounded-md border border-sky-400/50 bg-sky-400/18 text-sky-200 text-xs font-semibold cursor-pointer hover:bg-sky-400/32 hover:text-white transition-colors"
        onclick={onExitSolo}
      >
        {i18n.t("bandpass.exitShort")}
      </button>
    </div>
  </div>
{/if}
