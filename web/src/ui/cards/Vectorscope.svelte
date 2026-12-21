<script lang="ts">
  import { onMount } from "svelte";
  import type { StereoScopeFrame } from "../../bridge/protocol";
  import { i18n } from "../../i18n/i18n.svelte";
  import { ScopeSamplingGate, scopeResponseMatches } from "../../renderer/ScopeSampling";
  import { StereoScopeRenderer } from "../../renderer/StereoScopeRenderer";
  import SectionHeader from "./SectionHeader.svelte";

  interface Props {
    docId: string | null;
    playing: boolean;
    collapsed: boolean;
    onToggleCollapse: () => void;
    getSampleTime: () => number;
    fetchScope: (docId: string, timeSec: number, signal?: AbortSignal) => Promise<StereoScopeFrame | null>;
  }

  let { docId, playing, collapsed, onToggleCollapse, getSampleTime, fetchScope }: Props = $props();

  let canvasEl: HTMLCanvasElement;
  let correlation = $state<number | null>(null);
  let balance = $state<number>(0);

  // Smoothed UI values so correlation meter feels analog and silky
  let smoothCorr = 0;
  let smoothBal = 0;

  onMount(() => {
    const scopeRenderer = new StereoScopeRenderer(canvasEl);
    const renderScopeFrame = (frame: StereoScopeFrame | null, trailFade: boolean) =>
      scopeRenderer.render(frame, trailFade, performance.now());
    let rafId = 0;
    const sampling = new ScopeSamplingGate();
    let lastDocId: string | null = null;
    let lastRenderedT = -1;
    let disposed = false;
    let inflight = false;
    let abortCtrl: AbortController | null = null;
    let visible = true;
    const visibilityObserver = new IntersectionObserver(([entry]) => {
      visible = entry?.isIntersecting ?? false;
    });
    visibilityObserver.observe(canvasEl);
    const resizeObserver = new ResizeObserver(() => sampling.invalidate());
    resizeObserver.observe(canvasEl);

    renderScopeFrame(null, false);

    const tick = (now: number) => {
      rafId = requestAnimationFrame(tick);

      if (!docId) {
        if (lastDocId !== null) {
          lastDocId = null;
          correlation = null;
          balance = 0;
          sampling.invalidate();
          renderScopeFrame(null, false);
        }
        return;
      }

      const tSec = getSampleTime();
      const docChanged = docId !== lastDocId;

      if (!inflight && sampling.shouldRequest(docId, tSec, playing, visible && !document.hidden, now)) {
        lastDocId = docId;
        inflight = true;
        abortCtrl = new AbortController();
        const reqDoc = docId;
        const requestedPlaying = playing;
        const requestedMs = performance.now();
        const useFade = playing && !docChanged && Math.abs(tSec - lastRenderedT) < 0.1;

        void fetchScope(reqDoc, tSec, abortCtrl.signal)
          .then((frame) => {
            inflight = false;
            if (disposed || reqDoc !== docId) return;
            if (
              !scopeResponseMatches(
                tSec,
                getSampleTime(),
                (performance.now() - requestedMs) / 1000,
                requestedPlaying && playing,
              )
            ) {
              sampling.invalidate();
              return;
            }
            if (frame) {
              const alpha = playing ? 0.25 : 0.65;
              smoothCorr =
                correlation === null
                  ? frame.correlation
                  : smoothCorr + (frame.correlation - smoothCorr) * alpha;
              smoothBal = balance + (frame.balance - smoothBal) * alpha;
              correlation = smoothCorr;
              balance = smoothBal;
              lastRenderedT = tSec;
              renderScopeFrame(frame, useFade && playing);
            } else {
              renderScopeFrame(null, false);
            }
          })
          .catch(() => {
            inflight = false;
            sampling.invalidate();
          });
      }
    };

    rafId = requestAnimationFrame(tick);
    return () => {
      disposed = true;
      cancelAnimationFrame(rafId);
      visibilityObserver.disconnect();
      resizeObserver.disconnect();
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
    (correlation ?? 0) < -0.2 ? "bg-rose-500" : (correlation ?? 0) < 0.2 ? "bg-amber-400" : "bg-emerald-400",
  );
</script>

<section
  class={`border-b border-slate-400/15 flex flex-col gap-2 ${collapsed ? "pb-2.5 mb-2.5" : "pb-3.5 mb-3.5"}`}
>
  <SectionHeader title={i18n.t("scope.title")} {collapsed} onToggle={onToggleCollapse}>
    {#snippet badge()}
      <span class={`text-[12px] font-mono font-semibold ${corrColor}`}>
        {correlation !== null ? `${correlation >= 0 ? "+" : ""}${correlation.toFixed(2)}` : "—"}
      </span>
    {/snippet}
  </SectionHeader>

  <div class={collapsed ? "hidden" : "flex flex-col gap-2"}>
    <div
      class="w-full aspect-square max-h-46 mx-auto rounded-lg overflow-hidden border border-slate-400/15 bg-[#0b0e15]"
    >
      <canvas bind:this={canvasEl} class="block w-full h-full" aria-label="Stereo Lissajous vectorscope"
      ></canvas>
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
  </div>
</section>
