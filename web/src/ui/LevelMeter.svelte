<script lang="ts">
  import { onMount } from "svelte";
  import type { StereoScopeFrame } from "../bridge/protocol";
  import { ScopeSamplingGate, scopeResponseMatches } from "../renderer/ScopeSampling";

  interface Props {
    docId: string | null;
    channels: number;
    playing: boolean;
    getSampleTime: () => number;
    fetchScope: (docId: string, timeSec: number, signal?: AbortSignal) => Promise<StereoScopeFrame | null>;
  }

  let { docId, channels, playing, getSampleTime, fetchScope }: Props = $props();

  const isMono = $derived(channels === 1);

  const MIN_DB = -60;
  const MAX_DB = 0;
  const DB_TICKS = [-60, -48, -36, -24, -18, -12, -6, -3, 0] as const;

  let canvasEl: HTMLCanvasElement;
  let readoutDb = $state<number | null>(null);
  let clipped = $state(false);

  // Meter ballistics state (L = ch 0, R = ch 1)
  const targetPeak = [MIN_DB, MIN_DB];
  const targetRms = [MIN_DB, MIN_DB];
  const dispPeak = [MIN_DB, MIN_DB];
  const dispRms = [MIN_DB, MIN_DB];
  const holdPeak = [MIN_DB, MIN_DB];
  const holdTimer = [0, 0];

  function linToDb(v: number): number {
    return v > 1e-6 ? Math.min(MAX_DB, 20 * Math.log10(v)) : MIN_DB - 10;
  }

  function dbToFrac(db: number): number {
    return Math.min(1, Math.max(0, (db - MIN_DB) / (MAX_DB - MIN_DB)));
  }

  function resetMeter(): void {
    for (let c = 0; c < 2; c++) {
      targetPeak[c] = MIN_DB;
      targetRms[c] = MIN_DB;
      dispPeak[c] = MIN_DB;
      dispRms[c] = MIN_DB;
      holdPeak[c] = MIN_DB;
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
  }

  function measureFrame(frame: StereoScopeFrame): void {
    const samples = frame.samples;
    const n = frame.count;
    if (n <= 0 || samples.length < n * 2) return;

    let peakL = 0;
    let peakR = 0;
    let sumSqL = 0;
    let sumSqR = 0;
    for (let i = 0; i < n; i++) {
      const l = samples[i * 2]!;
      const r = samples[i * 2 + 1]!;
      const al = Math.abs(l);
      const ar = Math.abs(r);
      if (al > peakL) peakL = al;
      if (ar > peakR) peakR = ar;
      sumSqL += l * l;
      sumSqR += r * r;
    }
    const rmsL = Math.sqrt(sumSqL / n);
    const rmsR = Math.sqrt(sumSqR / n);

    targetPeak[0] = linToDb(peakL);
    targetRms[0] = linToDb(rmsL);
    targetPeak[1] = isMono ? targetPeak[0] : linToDb(peakR);
    targetRms[1] = isMono ? targetRms[0] : linToDb(rmsR);

    const maxPeak = isMono ? targetPeak[0]! : Math.max(targetPeak[0]!, targetPeak[1]!);
    if (maxPeak >= -0.05) clipped = true;
    readoutDb = maxPeak > MIN_DB ? maxPeak : null;
  }

  onMount(() => {
    const ctx = canvasEl.getContext("2d");
    if (!ctx) return;

    const sampling = new ScopeSamplingGate();
    let rafId = 0;
    let disposed = false;
    let inflight = false;
    let lastDocId: string | null = null;
    let lastNow = performance.now();
    let lastSampleMs = 0;
    let visible = true;

    const visObs = new IntersectionObserver(([entry]) => {
      visible = entry?.isIntersecting ?? false;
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
      }
      sampling.invalidate();
    };
    resizeCanvas();
    const resObs = new ResizeObserver(resizeCanvas);
    resObs.observe(canvasEl);

    const drawBar = (
      x: number,
      y: number,
      w: number,
      h: number,
      rmsDb: number,
      peakDb: number,
      holdDb: number,
    ) => {
      // Dark track trough
      ctx.fillStyle = "#111622";
      ctx.fillRect(x, y, w, h);

      // Subtle threshold hairline markers at -12 dB and -3 dB
      ctx.fillStyle = "rgba(148, 163, 184, 0.14)";
      for (const tk of DB_TICKS) {
        if (tk <= MIN_DB || tk >= MAX_DB) continue;
        const tx = Math.round(x + dbToFrac(tk) * w);
        ctx.fillRect(tx, y, 1, h);
      }

      const grad = ctx.createLinearGradient(x, 0, x + w, 0);
      grad.addColorStop(0.0, "#059669");
      grad.addColorStop(0.68, "#10b981");
      grad.addColorStop(0.80, "#f59e0b");
      grad.addColorStop(0.94, "#fbbf24");
      grad.addColorStop(0.96, "#f43f5e");
      grad.addColorStop(1.0, "#fb7185");

      const peakW = dbToFrac(peakDb) * w;
      const rmsW = dbToFrac(rmsDb) * w;

      if (peakW > 0.5) {
        ctx.save();
        ctx.globalAlpha = 0.42;
        ctx.fillStyle = grad;
        ctx.fillRect(x, y, peakW, h);
        ctx.restore();
      }
      if (rmsW > 0.5) {
        ctx.fillStyle = grad;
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
      ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
      ctx.clearRect(0, 0, cw, ch);

      const padL = 2;
      const padR = 6;
      const barW = Math.max(20, cw - padL - padR);
      const scaleY = ch - 3;

      if (isMono) {
        const barH = 10;
        const barY = Math.max(4, Math.round((ch - 14 - barH) * 0.5) + 1);
        drawBar(padL, barY, barW, barH, dispRms[0]!, dispPeak[0]!, holdPeak[0]!);
      } else {
        const barH = 7;
        const gap = 3;
        const topY = 5;
        drawBar(padL, topY, barW, barH, dispRms[0]!, dispPeak[0]!, holdPeak[0]!);
        drawBar(padL, topY + barH + gap, barW, barH, dispRms[1]!, dispPeak[1]!, holdPeak[1]!);
      }

      // Bottom dBFS scale ticks
      ctx.font = "500 9.5px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
      ctx.fillStyle = "rgba(148, 163, 184, 0.7)";
      ctx.textBaseline = "bottom";
      for (const tk of DB_TICKS) {
        const frac = dbToFrac(tk);
        const tx = padL + frac * barW;
        if (tk === MIN_DB) ctx.textAlign = "left";
        else if (tk === MAX_DB) ctx.textAlign = "right";
        else ctx.textAlign = "center";
        ctx.fillText(tk === 0 ? "0 dB" : `${tk}`, tx, scaleY);
      }
    };

    const tick = (now: number) => {
      rafId = requestAnimationFrame(tick);
      const dt = Math.min(0.1, Math.max(0.001, (now - lastNow) / 1000));
      lastNow = now;

      if (!docId) {
        if (lastDocId !== null) {
          lastDocId = null;
          resetMeter();
          sampling.invalidate();
        }
        draw();
        return;
      }

      if (docId !== lastDocId) {
        lastDocId = docId;
        resetMeter();
        sampling.invalidate();
      }

      if (playing) {
        const tSec = getSampleTime();
        if (!inflight && sampling.shouldRequest(docId, tSec, true, visible && !document.hidden, now)) {
          inflight = true;
          const reqDoc = docId;
          const requestedMs = performance.now();
          void fetchScope(reqDoc, tSec)
            .then((frame) => {
              inflight = false;
              if (disposed || reqDoc !== docId || !playing) return;
              if (
                !scopeResponseMatches(
                  tSec,
                  getSampleTime(),
                  (performance.now() - requestedMs) / 1000,
                  true,
                )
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
              inflight = false;
              sampling.invalidate();
            });
        }
      } else {
        // When not playing, ignore mouse hover completely and decay meters smoothly to silence
        targetPeak[0] = MIN_DB;
        targetRms[0] = MIN_DB;
        targetPeak[1] = MIN_DB;
        targetRms[1] = MIN_DB;
        readoutDb = null;
        if (lastSampleMs !== 0) {
          lastSampleMs = 0;
          sampling.invalidate();
        }
      }

      const atk = 1 - Math.exp(-dt / 0.01);
      const rel = 1 - Math.exp(-dt / 0.16);
      const chCount = isMono ? 1 : 2;
      for (let c = 0; c < chCount; c++) {
        const tp = Math.max(MIN_DB, targetPeak[c]!);
        const tr = Math.max(MIN_DB, targetRms[c]!);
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
      }

      draw();
    };

    rafId = requestAnimationFrame(tick);
    return () => {
      disposed = true;
      cancelAnimationFrame(rafId);
      visObs.disconnect();
      resObs.disconnect();
    };
  });

  const readoutText = $derived(
    playing && readoutDb !== null && readoutDb > MIN_DB + 0.1 ? `${readoutDb.toFixed(1)} dB` : "-∞ dB",
  );
</script>

<div
  class="flex items-center gap-2.5 flex-1 min-w-0 h-full px-3 select-none"
  role="meter"
  aria-valuemin={MIN_DB}
  aria-valuemax={MAX_DB}
  aria-valuenow={readoutDb !== null ? Math.round(readoutDb * 10) / 10 : MIN_DB}
  aria-label={isMono ? "Mono level meter" : "Stereo level meter"}
  ondblclick={clearClipAndHold}
>
  <div
    class={`flex flex-col justify-center shrink-0 w-3.5 text-[10px] font-mono font-semibold text-slate-400 leading-none ${
      isMono ? "pb-3" : "gap-[5px] pb-3"
    }`}
  >
    {#if isMono}
      <span>M</span>
    {:else}
      <span>L</span>
      <span>R</span>
    {/if}
  </div>

  <canvas
    bind:this={canvasEl}
    class="block flex-1 min-w-0 h-full cursor-pointer"
    title="dBFS Peak / RMS (Click to reset peak hold & clip)"
    onclick={clearClipAndHold}
  ></canvas>

  <div class="flex items-center justify-end gap-1.5 shrink-0 w-[96px]">
    <span class="font-mono text-[11px] tabular-nums text-slate-300">{readoutText}</span>
    <button
      type="button"
      class={`px-1.5 py-0.5 rounded border text-[9.5px] font-mono font-semibold leading-none tracking-wide cursor-pointer transition-colors ${
        clipped
          ? "border-rose-400/80 bg-rose-500/30 text-rose-100"
          : "border-slate-500/25 bg-slate-800/60 text-slate-500 hover:text-slate-300"
      }`}
      title="Reset Peak Hold & Clip"
      onclick={clearClipAndHold}
    >
      CLIP
    </button>
  </div>
</div>
