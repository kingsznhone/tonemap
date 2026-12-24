<script lang="ts">
  import { onMount } from "svelte";
  import type { ChannelMode, MeterRangeDb, StereoRtaFrame } from "../../bridge/protocol";
  import { i18n } from "../../i18n/i18n.svelte";
  import { ScopeSamplingGate, scopeResponseMatches } from "../../renderer/ScopeSampling";

  interface Props {
    docId: string | null;
    channels: number;
    channelMode: ChannelMode;
    followChannel: boolean;
    rangeDb: MeterRangeDb;
    playing: boolean;
    /** When true (2D Slice visible), SpectrogramRenderer feeds live playback TMR1 frames directly via pushPlaybackFrame. */
    externalRtaDriven?: boolean;
    getSampleTime: () => number;
    fetchRta: (docId: string, timeSec: number, signal?: AbortSignal) => Promise<StereoRtaFrame | null>;
    onToggleFollowChannel: () => void;
    onSetRangeDb: (range: MeterRangeDb) => void;
  }

  let {
    docId,
    channels,
    channelMode,
    followChannel,
    rangeDb,
    playing,
    externalRtaDriven = false,
    getSampleTime,
    fetchRta,
    onToggleFollowChannel,
    onSetRangeDb,
  }: Props = $props();

  const isSourceMono = $derived(channels === 1);
  const activeMonitorSlot = $derived<"stereo" | "mono" | "left" | "right" | "mid" | "side">(
    isSourceMono
      ? "mono"
      : !followChannel || channelMode === "mono_mix" || channelMode === "stereo_pan"
        ? "stereo"
        : channelMode === "left"
          ? "left"
          : channelMode === "right"
            ? "right"
            : channelMode === "mid"
              ? "mid"
              : channelMode === "side"
                ? "side"
                : "stereo",
  );
  const isSingleBar = $derived(activeMonitorSlot !== "stereo");
  const singleBarLabel = $derived(
    activeMonitorSlot === "left"
      ? "L"
      : activeMonitorSlot === "right"
        ? "R"
        : activeMonitorSlot === "side"
          ? "S"
          : "M",
  );
  const singleBarLabelCls = $derived(
    activeMonitorSlot === "left"
      ? "text-sky-300"
      : activeMonitorSlot === "right"
        ? "text-pink-300"
        : activeMonitorSlot === "mid"
          ? "text-emerald-300"
          : activeMonitorSlot === "side"
            ? "text-red-300"
            : "text-slate-400",
  );

  const MAX_DB = 0;
  const STEREO_TOP_Y = 5;
  const STEREO_BAR_H = 7;
  const STEREO_GAP = 3;
  const SINGLE_BAR_Y = 8;
  const SINGLE_BAR_H = 10;
  const minDb = $derived(-rangeDb);
  const dbTicks = $derived<readonly number[]>(
    rangeDb === 48
      ? [-48, -36, -24, -18, -12, -6, -3, 0]
      : rangeDb === 96
        ? [-96, -72, -48, -36, -24, -12, -6, -3, 0]
        : [-60, -48, -36, -24, -18, -12, -6, -3, 0],
  );
  const RANGE_OPTIONS: readonly MeterRangeDb[] = [48, 60, 96];

  let canvasEl: HTMLCanvasElement;
  let menuEl: HTMLDivElement;
  let menuX = $state(0);
  let menuY = $state(0);
  let readoutDb = $state<number | null>(null);
  let clipped = $state(false);

  // Meter ballistics state (L = ch 0, R = ch 1)
  const targetPeak: [number, number] = [-60, -60];
  const targetRms: [number, number] = [-60, -60];
  const dispPeak: [number, number] = [-60, -60];
  const dispRms: [number, number] = [-60, -60];
  const holdPeak: [number, number] = [-60, -60];
  const holdTimer: [number, number] = [0, 0];

  function linToDb(v: number): number {
    return v > 1e-6 ? Math.min(MAX_DB, 20 * Math.log10(v)) : minDb - 10;
  }

  function dbToFrac(db: number): number {
    return Math.min(1, Math.max(0, (db - minDb) / (MAX_DB - minDb)));
  }

  function resetMeter(): void {
    const floor = minDb;
    for (let c = 0; c < 2; c++) {
      targetPeak[c] = floor;
      targetRms[c] = floor;
      dispPeak[c] = floor;
      dispRms[c] = floor;
      holdPeak[c] = floor;
      holdTimer[c] = 0;
    }
    readoutDb = null;
    clipped = false;
  }

  function clearClipAndHold(): void {
    clipped = false;
    holdPeak[0] = dispPeak[0];
    holdPeak[1] = dispPeak[1];
    holdTimer[0] = 0;
    holdTimer[1] = 0;
    wakeLoop?.();
  }

  function openMenu(ev: MouseEvent): void {
    ev.preventDefault();
    ev.stopPropagation();
    menuX = Math.max(8, Math.min(ev.clientX, window.innerWidth - 210));
    menuY = Math.max(8, Math.min(ev.clientY - 110, window.innerHeight - 140));
    try {
      menuEl?.showPopover();
    } catch {
      // Ignore if already open
    }
  }

  function closeMenu(): void {
    try {
      menuEl?.hidePopover();
    } catch {
      // Ignore if already closed
    }
  }

  function onMenuToggle(ev: Event): void {
    const tev = ev as ToggleEvent;
    if (tev.newState === "open") {
      menuEl?.focus({ preventScroll: true });
    }
  }

  function onMenuKeyDown(ev: KeyboardEvent): void {
    if (ev.key === "Escape") {
      ev.stopPropagation();
      closeMenu();
    }
  }

  let wakeLoop: (() => void) | null = null;

  $effect(() => {
    void activeMonitorSlot;
    void rangeDb;
    clearClipAndHold();
  });

  $effect(() => {
    void playing;
    void docId;
    void activeMonitorSlot;
    void rangeDb;
    wakeLoop?.();
  });

  function measureFrame(frame: StereoRtaFrame): void {
    if (activeMonitorSlot === "stereo" && frame.isStereo) {
      targetPeak[0] = linToDb(frame.peakL);
      targetRms[0] = linToDb(frame.rmsL);
      targetPeak[1] = linToDb(frame.peakR);
      targetRms[1] = linToDb(frame.rmsR);
    } else {
      let pk = frame.peakM;
      let rm = frame.rmsM;
      if (frame.isStereo) {
        if (activeMonitorSlot === "left") {
          pk = frame.peakL;
          rm = frame.rmsL;
        } else if (activeMonitorSlot === "right") {
          pk = frame.peakR;
          rm = frame.rmsR;
        } else if (activeMonitorSlot === "side") {
          pk = frame.peakS;
          rm = frame.rmsS;
        }
      }
      targetPeak[0] = linToDb(pk);
      targetRms[0] = linToDb(rm);
      targetPeak[1] = targetPeak[0];
      targetRms[1] = targetRms[0];
    }

    const maxPeak = isSingleBar || !frame.isStereo ? targetPeak[0] : Math.max(targetPeak[0], targetPeak[1]);
    if (maxPeak >= -0.05) clipped = true;
    readoutDb = maxPeak > minDb ? maxPeak : null;
  }

  let lastExternalPushMs = 0;

  export function pushPlaybackFrame(frameDocId: string, frame: StereoRtaFrame): void {
    if (!playing || !docId || frameDocId !== docId) return;
    measureFrame(frame);
    lastExternalPushMs = performance.now();
    wakeLoop?.();
  }

  onMount(() => {
    const ctx = canvasEl.getContext("2d");
    if (!ctx) return;

    const staticCanvas = document.createElement("canvas");
    const staticCtx = staticCanvas.getContext("2d");
    let barGrad: CanvasGradient | null = null;
    let cachedStaticKey = "";

    const sampling = new ScopeSamplingGate();
    let rafId = 0;
    let disposed = false;
    let inflight = false;
    let abortCtrl: AbortController | null = null;
    let lastDocId: string | null = null;
    let lastNow = performance.now();
    let lastSampleMs = 0;
    let visible = true;

    const ensureStaticCache = (cw: number, ch: number, dpr: number) => {
      const pw = canvasEl.width;
      const ph = canvasEl.height;
      const key = `${pw}x${ph}:${dpr}:${isSingleBar ? 1 : 0}:${rangeDb}`;
      if (key === cachedStaticKey && barGrad) return;
      cachedStaticKey = key;

      const padL = 2;
      const padR = 6;
      const barW = Math.max(20, cw - padL - padR);
      const scaleY = ch - 3;

      const stopWarn = Math.max(0.1, Math.min(0.92, dbToFrac(-12)));
      const stopHot = Math.max(stopWarn + 0.02, Math.min(0.97, dbToFrac(-3)));
      const grad = ctx.createLinearGradient(padL, 0, padL + barW, 0);
      grad.addColorStop(0.0, "#059669");
      grad.addColorStop(Math.max(0.05, stopWarn - 0.08), "#10b981");
      grad.addColorStop(stopWarn, "#f59e0b");
      grad.addColorStop(Math.max(stopWarn, stopHot - 0.01), "#fbbf24");
      grad.addColorStop(stopHot, "#f43f5e");
      grad.addColorStop(1.0, "#fb7185");
      barGrad = grad;

      if (!staticCtx) return;
      if (staticCanvas.width !== pw || staticCanvas.height !== ph) {
        staticCanvas.width = pw;
        staticCanvas.height = ph;
      }
      staticCtx.setTransform(dpr, 0, 0, dpr, 0, 0);
      staticCtx.clearRect(0, 0, cw, ch);

      const drawTrough = (x: number, y: number, w: number, h: number) => {
        staticCtx.fillStyle = "#111622";
        staticCtx.fillRect(x, y, w, h);
        staticCtx.fillStyle = "rgba(148, 163, 184, 0.14)";
        const ticks = dbTicks;
        const floor = minDb;
        for (const tk of ticks) {
          if (tk <= floor || tk >= MAX_DB) continue;
          const tx = Math.round(x + dbToFrac(tk) * w);
          staticCtx.fillRect(tx, y, 1, h);
        }
      };

      if (isSingleBar) {
        drawTrough(padL, SINGLE_BAR_Y, barW, SINGLE_BAR_H);
      } else {
        drawTrough(padL, STEREO_TOP_Y, barW, STEREO_BAR_H);
        drawTrough(padL, STEREO_TOP_Y + STEREO_BAR_H + STEREO_GAP, barW, STEREO_BAR_H);
      }

      // Bottom dBFS scale ticks (cached offscreen so 240 fps ticks never call measureText/fillText)
      staticCtx.font = "500 9.5px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
      staticCtx.fillStyle = "rgba(148, 163, 184, 0.7)";
      staticCtx.textBaseline = "bottom";
      const ticks = dbTicks;
      const floor = minDb;
      const zeroW = staticCtx.measureText("0 dB").width;
      const zeroLeft = padL + barW - zeroW - 4;
      let lastRight = -1e9;
      for (const tk of ticks) {
        const frac = dbToFrac(tk);
        const tx = padL + frac * barW;
        const label = tk === 0 ? "0 dB" : `${tk}`;
        const lw = staticCtx.measureText(label).width;
        if (tk === floor) {
          staticCtx.textAlign = "left";
          staticCtx.fillText(label, tx, scaleY);
          lastRight = tx + lw + 4;
        } else if (tk === MAX_DB) {
          staticCtx.textAlign = "right";
          staticCtx.fillText(label, tx, scaleY);
        } else {
          const left = tx - lw * 0.5;
          const right = tx + lw * 0.5;
          if (left >= lastRight && right <= zeroLeft) {
            staticCtx.textAlign = "center";
            staticCtx.fillText(label, tx, scaleY);
            lastRight = right + 4;
          }
        }
      }
    };

    const drawBarDynamic = (
      x: number,
      y: number,
      w: number,
      h: number,
      rmsDb: number,
      peakDb: number,
      holdDb: number,
    ) => {
      if (!barGrad) return;
      const peakW = dbToFrac(peakDb) * w;
      const rmsW = dbToFrac(rmsDb) * w;

      if (peakW > 0.5) {
        ctx.globalAlpha = 0.42;
        ctx.fillStyle = barGrad;
        ctx.fillRect(x, y, peakW, h);
        ctx.globalAlpha = 1;
      }
      if (rmsW > 0.5) {
        ctx.fillStyle = barGrad;
        ctx.fillRect(x, y, rmsW, h);
      }

      const holdFrac = dbToFrac(holdDb);
      if (holdFrac > 0.005) {
        const hx = Math.min(x + w - 2, x + holdFrac * w);
        ctx.fillStyle = holdDb >= -3 ? "#fda4af" : holdDb >= -12 ? "#fde68a" : "#a7f3d0";
        ctx.fillRect(hx, y, 2, h);
      }
    };

    const draw = () => {
      const dpr = Math.min(window.devicePixelRatio || 1, 3);
      const cw = canvasEl.width / dpr;
      const ch = canvasEl.height / dpr;
      ensureStaticCache(cw, ch, dpr);

      ctx.setTransform(1, 0, 0, 1, 0, 0);
      ctx.clearRect(0, 0, canvasEl.width, canvasEl.height);
      if (staticCtx) {
        ctx.drawImage(staticCanvas, 0, 0);
      }

      ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
      const padL = 2;
      const padR = 6;
      const barW = Math.max(20, cw - padL - padR);

      if (isSingleBar) {
        drawBarDynamic(padL, SINGLE_BAR_Y, barW, SINGLE_BAR_H, dispRms[0], dispPeak[0], holdPeak[0]);
      } else {
        drawBarDynamic(padL, STEREO_TOP_Y, barW, STEREO_BAR_H, dispRms[0], dispPeak[0], holdPeak[0]);
        drawBarDynamic(
          padL,
          STEREO_TOP_Y + STEREO_BAR_H + STEREO_GAP,
          barW,
          STEREO_BAR_H,
          dispRms[1],
          dispPeak[1],
          holdPeak[1],
        );
      }
    };

    const scheduleWake = () => {
      if (disposed || rafId !== 0) return;
      lastNow = performance.now();
      rafId = requestAnimationFrame(tick);
    };
    wakeLoop = scheduleWake;

    const visObs = new IntersectionObserver(([entry]) => {
      visible = entry?.isIntersecting ?? false;
      if (visible && playing) scheduleWake();
    });
    visObs.observe(canvasEl);

    const resizeCanvas = () => {
      const dpr = Math.min(window.devicePixelRatio || 1, 3);
      const rect = canvasEl.getBoundingClientRect();
      const pw = Math.max(1, Math.round(rect.width * dpr));
      const ph = Math.max(1, Math.round(rect.height * dpr));
      if (canvasEl.width !== pw || canvasEl.height !== ph) {
        canvasEl.width = pw;
        canvasEl.height = ph;
        // Mutating canvas width/height inside ResizeObserver synchronously clears the 2D
        // backing store right before Paint. Redraw synchronously in the same frame so
        // horizontal window resizing never flashes blank/black frames.
        draw();
      }
    };
    resizeCanvas();
    draw();
    const resObs = new ResizeObserver(resizeCanvas);
    resObs.observe(canvasEl);

    const tick = (now: number) => {
      rafId = 0;
      const dt = Math.min(0.1, Math.max(0.001, (now - lastNow) / 1000));
      lastNow = now;

      if (!docId) {
        if (lastDocId !== null) {
          lastDocId = null;
          abortCtrl?.abort();
          abortCtrl = null;
          inflight = false;
          resetMeter();
          sampling.invalidate();
        }
        draw();
        return;
      }

      if (docId !== lastDocId) {
        lastDocId = docId;
        abortCtrl?.abort();
        abortCtrl = null;
        inflight = false;
        resetMeter();
        sampling.invalidate();
      }

      if (playing) {
        const tSec = getSampleTime();
        // When 2D Slice is visible, SpectrogramRenderer is the single TMR1 owner and pushes
        // every playback frame directly via pushPlaybackFrame() — zero duplicate IPC or timestamp drift.
        // Fall back to meter-only polling only when 2D Slice is hidden or stalled (> 250 ms without push).
        const useLocalPoll = !externalRtaDriven || now - lastExternalPushMs > 250;
        if (
          useLocalPoll &&
          !inflight &&
          sampling.shouldRequest(docId, tSec, true, visible && !document.hidden, now)
        ) {
          abortCtrl?.abort();
          const ctrl = new AbortController();
          abortCtrl = ctrl;
          inflight = true;
          const reqDoc = docId;
          const requestedMs = performance.now();
          void fetchRta(reqDoc, tSec, ctrl.signal)
            .then((frame) => {
              if (abortCtrl !== ctrl) return;
              abortCtrl = null;
              inflight = false;
              if (disposed || reqDoc !== docId || !playing) return;
              if (
                !scopeResponseMatches(tSec, getSampleTime(), (performance.now() - requestedMs) / 1000, true)
              ) {
                sampling.invalidate();
                return;
              }
              if (frame) {
                measureFrame(frame);
                lastSampleMs = performance.now();
              }
            })
            .catch(() => {
              if (abortCtrl !== ctrl) return;
              abortCtrl = null;
              inflight = false;
              sampling.invalidate();
            });
        }
      } else {
        // When not playing, ignore mouse hover completely and decay meters smoothly to silence
        if (abortCtrl) {
          abortCtrl.abort();
          abortCtrl = null;
          inflight = false;
        }
        const floor = minDb;
        targetPeak[0] = floor;
        targetRms[0] = floor;
        targetPeak[1] = floor;
        targetRms[1] = floor;
        readoutDb = null;
        if (lastSampleMs !== 0) {
          lastSampleMs = 0;
          sampling.invalidate();
        }
      }

      const atk = 1 - Math.exp(-dt / 0.01);
      const rel = 1 - Math.exp(-dt / 0.16);
      const chCount = isSingleBar ? 1 : 2;
      const floor = minDb;
      let allSettled = !playing;
      for (let c = 0; c < chCount; c++) {
        const tp = Math.max(floor, targetPeak[c]!);
        const tr = Math.max(floor, targetRms[c]!);
        dispPeak[c] = dispPeak[c]! + (tp - dispPeak[c]!) * (tp >= dispPeak[c]! ? atk : rel);
        dispRms[c] = dispRms[c]! + (tr - dispRms[c]!) * (tr >= dispRms[c]! ? atk : rel);

        if (dispPeak[c]! >= holdPeak[c]!) {
          holdPeak[c] = dispPeak[c]!;
          holdTimer[c] = 1.2;
        } else if (holdTimer[c]! > 0) {
          holdTimer[c] = Math.max(0, holdTimer[c]! - dt);
        } else {
          holdPeak[c] = Math.max(dispPeak[c]!, holdPeak[c]! - 22 * dt);
        }

        if (
          allSettled &&
          (dispPeak[c]! > floor + 0.05 ||
            dispRms[c]! > floor + 0.05 ||
            holdPeak[c]! > floor + 0.05 ||
            holdTimer[c]! > 0)
        ) {
          allSettled = false;
        }
      }

      if (allSettled) {
        for (let c = 0; c < 2; c++) {
          dispPeak[c] = floor;
          dispRms[c] = floor;
          holdPeak[c] = floor;
          holdTimer[c] = 0;
        }
        draw();
        // Idle sleep: meters fully decayed to floor while paused — stop rAF completely (0% GPU/CPU).
        return;
      }

      draw();
      rafId = requestAnimationFrame(tick);
    };

    if (playing) {
      scheduleWake();
    }
    return () => {
      disposed = true;
      wakeLoop = null;
      if (rafId !== 0) cancelAnimationFrame(rafId);
      abortCtrl?.abort();
      abortCtrl = null;
      visObs.disconnect();
      resObs.disconnect();
    };
  });

  const readoutText = $derived(
    playing && readoutDb !== null && readoutDb > minDb + 0.1 ? `${readoutDb.toFixed(1)} dB` : "-∞ dB",
  );
</script>

<div
  class="flex items-center gap-2.5 flex-1 min-w-0 h-full px-3 select-none"
  role="meter"
  aria-valuemin={minDb}
  aria-valuemax={MAX_DB}
  aria-valuenow={readoutDb !== null ? Math.round(readoutDb * 10) / 10 : minDb}
  aria-label={isSingleBar ? "Mono level meter" : "Stereo level meter"}
  ondblclick={clearClipAndHold}
  oncontextmenu={openMenu}
>
  <div class="relative h-full shrink-0 w-3.5 font-mono font-semibold leading-none">
    {#if isSingleBar}
      <span
        class={`absolute inset-x-0 flex items-center justify-center text-[10px] ${singleBarLabelCls}`}
        style={`top: ${SINGLE_BAR_Y}px; height: ${SINGLE_BAR_H}px;`}
      >
        {singleBarLabel}
      </span>
    {:else}
      <span
        class="absolute inset-x-0 flex items-center justify-center text-[9px] text-sky-300/90"
        style={`top: ${STEREO_TOP_Y}px; height: ${STEREO_BAR_H}px;`}
      >
        L
      </span>
      <span
        class="absolute inset-x-0 flex items-center justify-center text-[9px] text-pink-300/90"
        style={`top: ${STEREO_TOP_Y + STEREO_BAR_H + STEREO_GAP}px; height: ${STEREO_BAR_H}px;`}
      >
        R
      </span>
    {/if}
  </div>

  <div class="relative flex-1 min-w-0 h-full">
    <canvas
      bind:this={canvasEl}
      class="block w-full h-full cursor-pointer"
      title={i18n.t("meter.tip")}
      onclick={clearClipAndHold}
    ></canvas>
  </div>

  <div class="flex items-center justify-end gap-1.5 shrink-0 w-28">
    <span class="font-mono text-[11px] tabular-nums text-slate-300 whitespace-nowrap">{readoutText}</span>
    <button
      type="button"
      class={`px-1.5 py-0.5 rounded border text-[9.5px] font-mono font-semibold leading-none tracking-wide cursor-pointer transition-colors ${
        clipped
          ? "border-rose-400/80 bg-rose-500/30 text-rose-100"
          : "border-slate-500/25 bg-slate-800/60 text-slate-500 hover:text-slate-300"
      }`}
      title={i18n.t("meter.resetClip")}
      onclick={clearClipAndHold}
    >
      CLIP
    </button>
  </div>
</div>

<div
  bind:this={menuEl}
  popover="auto"
  tabindex="-1"
  class="m-0 p-1.5 w-48 rounded-lg border border-slate-400/35 bg-surface/96 text-slate-100 shadow-2xl"
  style={`position: fixed; left: ${menuX}px; top: ${menuY}px;`}
  role="menu"
  aria-label={i18n.t("meter.menuAria")}
  ontoggle={onMenuToggle}
  onkeydown={onMenuKeyDown}
>
  {#if !isSourceMono}
    <button
      type="button"
      role="menuitemcheckbox"
      aria-checked={followChannel}
      class="flex items-center justify-between gap-2 w-full min-h-8 px-2.5 py-1 border-0 rounded-md bg-transparent text-slate-100 text-[12.5px] text-left cursor-pointer hover:bg-hover"
      onclick={() => {
        onToggleFollowChannel();
        closeMenu();
      }}
    >
      <span class="truncate">{i18n.t("meter.followChannel")}</span>
      <span class={`font-mono text-[12px] ${followChannel ? "text-amber-300" : "text-slate-600"}`}>
        {followChannel ? "✓" : ""}
      </span>
    </button>
    <div role="separator" class="my-1 mx-1 border-t border-slate-400/15"></div>
  {/if}

  <div class="px-2 pt-0.5 pb-1 text-[10.5px] text-slate-400">{i18n.t("meter.range")}</div>
  <div class="grid grid-cols-3 gap-1 px-1 pb-1">
    {#each RANGE_OPTIONS as r (r)}
      <button
        type="button"
        class={`py-1 rounded border text-[11px] font-mono font-medium cursor-pointer transition-colors ${
          rangeDb === r
            ? "border-sky-400/70 bg-sky-500/20 text-sky-100"
            : "border-slate-400/15 bg-elevated text-slate-300 hover:text-white"
        }`}
        onclick={() => {
          onSetRangeDb(r);
          closeMenu();
        }}
      >
        {r} dB
      </button>
    {/each}
  </div>

  <div role="separator" class="my-1 mx-1 border-t border-slate-400/15"></div>
  <button
    type="button"
    role="menuitem"
    class="flex items-center justify-between gap-2 w-full min-h-8 px-2.5 py-1 border-0 rounded-md bg-transparent text-slate-200 text-[12.5px] text-left cursor-pointer hover:bg-hover"
    onclick={() => {
      clearClipAndHold();
      closeMenu();
    }}
  >
    <span>{i18n.t("meter.resetClip")}</span>
  </button>
</div>
