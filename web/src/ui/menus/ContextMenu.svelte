<script lang="ts">
  import { formatFreqHz, formatTimeSec, formatTimestampFull } from "../../bridge/protocol";
  import { i18n } from "../../i18n/i18n.svelte";
  import type { CrosshairReadout, WaveYAxisUnit } from "../../renderer/spectrogram_renderer";

  interface Props {
    hasSolo: boolean;
    hasPinnedHarmonic: boolean;
    isWaveformMode?: boolean;
    waveYAxisUnit?: WaveYAxisUnit;
    onPlayFrom: (timeSec: number) => void;
    onCopyTimestamp: (timeSec: number) => void;
    onCopyReadout: (readout: CrosshairReadout) => void;
    onPinHarmonic: (freqHz: number) => void;
    onClearPinnedHarmonic: () => void;
    onZoomToSelection: () => void;
    onExitSolo: () => void;
    onExportPng: () => void;
    onCopyImage: () => void;
    onToggleMainViewMode?: () => void;
    onToggleWaveYAxisUnit?: () => void;
    onFitView: () => void;
  }

  let {
    hasSolo,
    hasPinnedHarmonic,
    isWaveformMode = false,
    waveYAxisUnit = "linear",
    onPlayFrom,
    onCopyTimestamp,
    onCopyReadout,
    onPinHarmonic,
    onClearPinnedHarmonic,
    onZoomToSelection,
    onExitSolo,
    onExportPng,
    onCopyImage,
    onToggleMainViewMode,
    onToggleWaveYAxisUnit,
    onFitView,
  }: Props = $props();

  let anchorEl: HTMLSpanElement | undefined;
  let menuEl: HTMLDivElement | undefined;
  let readout = $state<CrosshairReadout | null>(null);

  const readoutMenuLabel = $derived.by(() => {
    if (!readout) return "";
    if (isWaveformMode) {
      const hasAmp = readout.waveAmp !== undefined && readout.waveAmp !== null;
      const dbStr =
        readout.db !== null
          ? `${readout.db > 0 ? "+" : ""}${readout.db.toFixed(1)} dBFS`
          : hasAmp
            ? "-∞ dBFS"
            : "— dBFS";
      if (hasAmp) {
        const ampStr = `${readout.waveLane ? `${readout.waveLane} ` : ""}${readout.waveAmp! > 0 ? "+" : ""}${readout.waveAmp!.toFixed(4)}`;
        return i18n.t("ctx.copyWaveReadout", { amp: ampStr, db: dbStr });
      }
      return i18n.t("ctx.copyWaveReadoutDbOnly", { db: dbStr });
    }
    return i18n.t("ctx.copyReadout", {
      freq: formatFreqHz(readout.freqHz),
      db: readout.db !== null ? `${readout.db.toFixed(1)} dBFS` : "— dBFS",
    });
  });

  export function openAt(clientX: number, clientY: number, snap: CrosshairReadout | null): void {
    if (!menuEl || !anchorEl) return;
    readout = snap;

    if (CSS.supports("anchor-name: --a")) {
      anchorEl.style.left = `${clientX}px`;
      anchorEl.style.top = `${clientY}px`;
      menuEl.style.removeProperty("left");
      menuEl.style.removeProperty("top");
    } else {
      menuEl.style.left = `${Math.min(clientX, window.innerWidth - 240)}px`;
      menuEl.style.top = `${Math.min(clientY, window.innerHeight - 245)}px`;
    }

    try {
      (menuEl as HTMLElement & { showPopover(opts?: { source?: Element }): void }).showPopover({
        source: anchorEl,
      });
    } catch {
      menuEl.showPopover();
    }
  }

  function close(): void {
    try {
      menuEl?.hidePopover();
    } catch {
      // ignore if already closed
    }
  }

  function onToggle(ev: Event): void {
    const tev = ev as ToggleEvent;
    if (tev.newState === "open") {
      menuEl?.querySelector<HTMLButtonElement>('[role="menuitem"]:not([hidden])')?.focus();
    }
  }

  function onKeyDown(ev: KeyboardEvent): void {
    if (ev.key === "Escape") {
      ev.stopPropagation();
      close();
      return;
    }
    if ("focusGroup" in HTMLElement.prototype || !menuEl) return;
    const items = Array.from(menuEl.querySelectorAll<HTMLButtonElement>('[role="menuitem"]:not([hidden])'));
    if (items.length === 0) return;
    const cur = document.activeElement as HTMLButtonElement | null;
    const idx = cur ? items.indexOf(cur) : -1;
    let next = -1;
    if (ev.key === "ArrowDown") next = (idx + 1) % items.length;
    else if (ev.key === "ArrowUp") next = (idx - 1 + items.length) % items.length;
    else if (ev.key === "Home") next = 0;
    else if (ev.key === "End") next = items.length - 1;
    if (next !== -1) {
      ev.preventDefault();
      items[next]?.focus();
    }
  }

  const itemCls =
    "flex items-center justify-start w-full min-h-8.5 px-3 py-1.5 border-0 rounded-md bg-transparent text-slate-100 text-[13px] text-left cursor-pointer whitespace-nowrap hover:bg-hover focus-visible:outline-2 focus-visible:outline-sky-400 focus-visible:-outline-offset-2 focus-visible:bg-hover";
</script>

<span bind:this={anchorEl} class="fixed w-0 h-0 pointer-events-none" aria-hidden="true"></span>

<div
  bind:this={menuEl}
  popover="auto"
  id="spectrogram-context-menu"
  class="ctx-menu p-1.5 min-w-60 rounded-lg border border-slate-400/35 bg-surface/96 text-slate-100 shadow-2xl"
  ontoggle={onToggle}
>
  <div
    {...{ focusgroup: "menu nomemory" } as Record<string, string>}
    role="menu"
    tabindex="-1"
    aria-label={i18n.t("ctx.ariaLabel")}
    onkeydown={onKeyDown}
  >
    {#if readout}
      <button
        type="button"
        role="menuitem"
        class={itemCls}
        onclick={() => {
          const r = readout;
          close();
          if (r) onPlayFrom(r.timeSec);
        }}
      >
        {i18n.t("ctx.playHere", { time: formatTimeSec(readout.timeSec, true) })}
      </button>
      <button
        type="button"
        role="menuitem"
        class={itemCls}
        onclick={() => {
          const r = readout;
          close();
          if (r) onCopyTimestamp(r.timeSec);
        }}
      >
        {i18n.t("ctx.copyTimestamp", { time: formatTimestampFull(readout.timeSec) })}
      </button>
      <button
        type="button"
        role="menuitem"
        class={itemCls}
        onclick={() => {
          const r = readout;
          close();
          if (r) onCopyReadout(r);
        }}
      >
        {readoutMenuLabel}
      </button>
      {#if !isWaveformMode && readout.freqHz >= 20}
        <button
          type="button"
          role="menuitem"
          class={itemCls}
          onclick={() => {
            const r = readout;
            close();
            if (r) onPinHarmonic(r.freqHz);
          }}
        >
          {i18n.t("ctx.pinHarmonic")}
        </button>
      {/if}
    {/if}

    {#if !isWaveformMode && hasPinnedHarmonic}
      <button
        type="button"
        role="menuitem"
        class={`${itemCls} text-amber-300!`}
        onclick={() => {
          close();
          onClearPinnedHarmonic();
        }}
      >
        {i18n.t("ctx.clearPinnedHarmonic")}
      </button>
    {/if}

    {#if hasSolo}
      <button
        type="button"
        role="menuitem"
        class={itemCls}
        onclick={() => {
          close();
          onZoomToSelection();
        }}
      >
        {i18n.t("ctx.zoomToSelection")}
      </button>
      <button
        type="button"
        role="menuitem"
        class={`${itemCls} text-sky-300!`}
        onclick={() => {
          close();
          onExitSolo();
        }}
      >
        {i18n.t("ctx.exitSolo")}
      </button>
    {/if}

    {#if readout || hasSolo || (!isWaveformMode && hasPinnedHarmonic)}
      <div role="separator" class="my-1 mx-1.5 border-t border-slate-400/15"></div>
    {/if}

    <button
      type="button"
      role="menuitem"
      class={itemCls}
      onclick={() => {
        close();
        onExportPng();
      }}
    >
      {isWaveformMode ? i18n.t("ctx.exportWavePng") : i18n.t("ctx.exportPng")}
    </button>
    <button
      type="button"
      role="menuitem"
      class={itemCls}
      onclick={() => {
        close();
        onCopyImage();
      }}
    >
      {isWaveformMode ? i18n.t("ctx.copyWaveImage") : i18n.t("ctx.copyImage")}
    </button>

    <div role="separator" class="my-1 mx-1.5 border-t border-slate-400/15"></div>

    {#if isWaveformMode && onToggleWaveYAxisUnit}
      <button
        type="button"
        role="menuitem"
        class={itemCls}
        onclick={() => {
          close();
          onToggleWaveYAxisUnit();
        }}
      >
        {i18n.t(waveYAxisUnit === "dbfs" ? "ctx.waveYAxisToLinear" : "ctx.waveYAxisToDbfs")}
      </button>
    {/if}

    {#if onToggleMainViewMode}
      <button
        type="button"
        role="menuitem"
        class={itemCls}
        onclick={() => {
          close();
          onToggleMainViewMode();
        }}
      >
        {i18n.t(isWaveformMode ? "ctx.showSpectrogram" : "ctx.showWaveform")}
      </button>
    {/if}

    <button
      type="button"
      role="menuitem"
      class={itemCls}
      onclick={() => {
        close();
        onFitView();
      }}
    >
      {i18n.t("ctx.fitView")}
    </button>
  </div>
</div>
