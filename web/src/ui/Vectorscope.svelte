<script lang="ts">
  import { onMount } from "svelte";
  import type { StereoScopeFrame } from "../bridge/protocol";
  import { i18n } from "../i18n/i18n.svelte";

  interface Props {
    docId: string | null;
    playing: boolean;
    visible: boolean;
    getSampleTime: () => number;
    fetchScope: (docId: string, timeSec: number, signal?: AbortSignal) => Promise<StereoScopeFrame | null>;
  }

  let { docId, playing, visible, getSampleTime, fetchScope }: Props = $props();

  let canvasEl: HTMLCanvasElement;
  let correlation = $state<number | null>(null);
  let balance = $state<number>(0);

  // Smoothed UI values so correlation meter feels analog and silky
  let smoothCorr = 0;
  let smoothBal = 0;

  function drawGraticule(ctx: CanvasRenderingContext2D, w: number, h: number): void {
    const cx = w * 0.5;
    const cy = h * 0.5;
    const r = Math.min(cx, cy) - 10;

    ctx.strokeStyle = "rgba(148, 163, 184, 0.14)";
    ctx.lineWidth = 1;

    // Outer & inner rings
    ctx.beginPath();
    ctx.arc(cx, cy, r, 0, Math.PI * 2);
    ctx.stroke();
    ctx.beginPath();
    ctx.arc(cx, cy, r * 0.5, 0, Math.PI * 2);
    ctx.stroke();

    // Vertical (Mono M) & Horizontal (Side S) axes
    ctx.beginPath();
    ctx.moveTo(cx, cy - r);
    ctx.lineTo(cx, cy + r);
    ctx.moveTo(cx - r, cy);
    ctx.lineTo(cx + r, cy);
    ctx.stroke();

    // Diagonal L (-45 deg) and R (+45 deg) axes
    const diag = r * 0.7071;
    ctx.strokeStyle = "rgba(56, 189, 248, 0.18)";
    ctx.beginPath();
    ctx.moveTo(cx - diag, cy - diag);
    ctx.lineTo(cx + diag, cy + diag);
    ctx.stroke();

    ctx.strokeStyle = "rgba(251, 113, 133, 0.18)";
    ctx.beginPath();
    ctx.moveTo(cx + diag, cy - diag);
    ctx.lineTo(cx - diag, cy + diag);
    ctx.stroke();

    ctx.font = "600 9px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
    ctx.textAlign = "center";
    ctx.textBaseline = "middle";
    ctx.fillStyle = "rgba(56, 189, 248, 0.75)";
    ctx.fillText("L", cx - diag - 4, cy - diag - 3);
    ctx.fillStyle = "rgba(251, 113, 133, 0.75)";
    ctx.fillText("R", cx + diag + 4, cy - diag - 3);
    ctx.fillStyle = "rgba(251, 191, 36, 0.7)";
    ctx.fillText("M", cx, cy - r - 4);
  }

  function renderScopeFrame(frame: StereoScopeFrame | null, trailFade: boolean): void {
    const ctx = canvasEl?.getContext("2d");
    if (!ctx) return;

    const dpr = Math.min(window.devicePixelRatio || 1, 3);
    const rect = canvasEl.getBoundingClientRect();
    const cssW = Math.max(80, rect.width);
    const cssH = Math.max(80, rect.height);
    const pw = Math.round(cssW * dpr);
    const ph = Math.round(cssH * dpr);
    if (canvasEl.width !== pw || canvasEl.height !== ph) {
      canvasEl.width = pw;
      canvasEl.height = ph;
      trailFade = false;
    }

    ctx.save();
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);

    if (trailFade) {
      ctx.fillStyle = "rgba(11, 14, 21, 0.34)";
      ctx.fillRect(0, 0, cssW, cssH);
    } else {
      ctx.fillStyle = "#0b0e15";
      ctx.fillRect(0, 0, cssW, cssH);
    }

    drawGraticule(ctx, cssW, cssH);

    if (frame && frame.count > 1) {
      const cx = cssW * 0.5;
      const cy = cssH * 0.5;
      const r = Math.min(cx, cy) - 12;
      const s = frame.samples;
      const invSqrt2 = 0.70710678;

      // Color trace subtly by live stereo balance & phase correlation
      let strokeColor = "rgba(251, 191, 36, 0.85)"; // warm gold center
      if (frame.correlation < -0.25) {
        strokeColor = "rgba(244, 63, 94, 0.88)"; // anti-phase rose warning
      } else if (frame.balance < -0.18) {
        strokeColor = "rgba(34, 211, 238, 0.85)"; // left cyan
      } else if (frame.balance > 0.18) {
        strokeColor = "rgba(251, 113, 133, 0.85)"; // right coral-magenta
      }

      ctx.strokeStyle = strokeColor;
      ctx.lineWidth = 1.15;
      ctx.beginPath();
      for (let i = 0; i < frame.count; i++) {
        const l = s[i * 2] ?? 0;
        const rCh = s[i * 2 + 1] ?? 0;
        // Classic 45-deg goniometer: X = Side (R - L), Y = Mid (L + R) upward
        const gx = Math.max(-1, Math.min(1, (rCh - l) * invSqrt2));
        const gy = Math.max(-1, Math.min(1, (l + rCh) * invSqrt2));
        const px = cx + gx * r;
        const py = cy - gy * r;
        if (i === 0) ctx.moveTo(px, py);
        else ctx.lineTo(px, py);
      }
      ctx.stroke();

      // Subtle bright point cloud overlay on every 4th sample for CRT phosphor sparkle
      ctx.fillStyle = "rgba(254, 249, 195, 0.55)";
      for (let i = 0; i < frame.count; i += 4) {
        const l = s[i * 2] ?? 0;
        const rCh = s[i * 2 + 1] ?? 0;
        const gx = Math.max(-1, Math.min(1, (rCh - l) * invSqrt2));
        const gy = Math.max(-1, Math.min(1, (l + rCh) * invSqrt2));
        ctx.fillRect(cx + gx * r - 0.6, cy - gy * r - 0.6, 1.3, 1.3);
      }
    }

    ctx.restore();
  }

  onMount(() => {
    let rafId = 0;
    let lastFetchMs = 0;
    let lastSampleT = -1;
    let lastDocId: string | null = null;
    let inflight = false;
    let abortCtrl: AbortController | null = null;

    renderScopeFrame(null, false);

    const tick = (now: number) => {
      rafId = requestAnimationFrame(tick);
      if (!visible) return;

      if (!docId) {
        if (lastDocId !== null) {
          lastDocId = null;
          correlation = null;
          balance = 0;
          renderScopeFrame(null, false);
        }
        return;
      }

      const tSec = getSampleTime();
      const docChanged = docId !== lastDocId;
      const moved = Math.abs(tSec - lastSampleT) > 0.004;
      const minInterval = playing ? 16 : 33;

      if (!inflight && (docChanged || ((playing || moved) && now - lastFetchMs >= minInterval))) {
        lastDocId = docId;
        lastSampleT = tSec;
        lastFetchMs = now;
        inflight = true;
        abortCtrl = new AbortController();
        const reqDoc = docId;
        const useFade = playing && !docChanged;

        void fetchScope(reqDoc, tSec, abortCtrl.signal)
          .then((frame) => {
            inflight = false;
            if (reqDoc !== docId) return;
            if (frame) {
              const alpha = playing ? 0.25 : 0.65;
              smoothCorr = correlation === null ? frame.correlation : smoothCorr + (frame.correlation - smoothCorr) * alpha;
              smoothBal = balance + (frame.balance - smoothBal) * alpha;
              correlation = smoothCorr;
              balance = smoothBal;
              renderScopeFrame(frame, useFade);
            } else {
              renderScopeFrame(null, false);
            }
          })
          .catch(() => {
            inflight = false;
          });
      }
    };

    rafId = requestAnimationFrame(tick);
    return () => {
      cancelAnimationFrame(rafId);
      abortCtrl?.abort();
    };
  });

  const corrColor = $derived(
    correlation === null
      ? "text-slate-400"
      : correlation < -0.2
        ? "text-rose-400"
        : correlation < 0.2
          ? "text-amber-300"
          : "text-emerald-400",
  );

  const corrBarStyle = $derived.by(() => {
    const c = correlation ?? 0;
    const pct = Math.abs(c) * 50;
    return c >= 0
      ? `left: 50%; width: ${pct.toFixed(1)}%;`
      : `left: ${(50 - pct).toFixed(1)}%; width: ${pct.toFixed(1)}%;`;
  });

  const corrBarColor = $derived(
    (correlation ?? 0) < -0.2
      ? "bg-rose-500"
      : (correlation ?? 0) < 0.2
        ? "bg-amber-400"
        : "bg-emerald-400",
  );
</script>

<section class="pb-3.5 mb-3.5 border-b border-slate-400/15 flex flex-col gap-2">
  <div class="flex items-center justify-between">
    <h2 class="text-xs font-bold uppercase tracking-wider text-slate-400 m-0">{i18n.t("scope.title")}</h2>
    <span class={`text-[12px] font-mono font-semibold ${corrColor}`}>
      {correlation !== null ? `${correlation >= 0 ? "+" : ""}${correlation.toFixed(2)}` : "—"}
    </span>
  </div>

  <div class="w-full aspect-square max-h-[184px] mx-auto rounded-lg overflow-hidden border border-slate-400/15 bg-[#0b0e15]">
    <canvas bind:this={canvasEl} class="block w-full h-full" aria-label="Stereo Lissajous vectorscope"></canvas>
  </div>

  <!-- Phase correlation bar (-1 .. 0 .. +1) -->
  <div>
    <div class="relative h-1.5 rounded-full bg-slate-800/90 overflow-hidden">
      <div class="absolute top-0 bottom-0 left-1/2 w-px bg-slate-400/50 z-10"></div>
      {#if correlation !== null}
        <div class={`absolute top-0 bottom-0 transition-none ${corrBarColor}`} style={corrBarStyle}></div>
      {/if}
    </div>
    <div class="flex justify-between text-[10.5px] font-mono text-slate-500 mt-1">
      <span>-1</span>
      <span>0</span>
      <span>+1</span>
    </div>
  </div>
</section>
