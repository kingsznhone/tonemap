<script lang="ts">
  import { onMount } from "svelte";
  import { formatFreqHz, type StereoScopeFrame } from "../../bridge/protocol";
  import { i18n } from "../../i18n/i18n.svelte";
  import { ScopeSamplingGate, scopeResponseMatches } from "../../renderer/ScopeSampling";
  import { StereoScopeRenderer } from "../../renderer/StereoScopeRenderer";
  import SectionHeader from "./SectionHeader.svelte";

  export interface ScopeBandpassFilter {
    lowHz: number;
    highHz: number;
    slopeDb: number;
  }

  interface Props {
    docId: string | null;
    playing: boolean;
    collapsed: boolean;
    bandpassFilter?: ScopeBandpassFilter | null;
    onToggleCollapse: () => void;
    getSampleTime: () => number;
    fetchScope: (
      docId: string,
      timeSec: number,
      signal?: AbortSignal,
      bandpass?: ScopeBandpassFilter | null,
    ) => Promise<StereoScopeFrame | null>;
  }

  let {
    docId,
    playing,
    collapsed,
    bandpassFilter = null,
    onToggleCollapse,
    getSampleTime,
    fetchScope,
  }: Props = $props();

  let canvasEl: HTMLCanvasElement;
  let correlation = $state<number | null>(null);

  // Smoothed UI value so correlation meter feels analog and silky
  let smoothCorr = 0;
  let wakeScope: (() => void) | null = null;

  $effect(() => {
    void docId;
    void playing;
    void collapsed;
    void bandpassFilter;
    wakeScope?.();
  });

  onMount(() => {
    const scopeRenderer = new StereoScopeRenderer(canvasEl);
    const renderScopeFrame = (frame: StereoScopeFrame | null, trailFade: boolean) =>
      scopeRenderer.render(frame, trailFade, performance.now());
    let rafId = 0;
    const sampling = new ScopeSamplingGate();
    let lastDocId: string | null = null;
    let lastFilterKey = "";
    let lastRenderedT = -1;
    let disposed = false;
    let inflight = false;
    let abortCtrl: AbortController | null = null;
    let visible = true;

    const scheduleWake = () => {
      if (disposed || rafId !== 0) return;
      rafId = requestAnimationFrame(tick);
    };
    wakeScope = scheduleWake;

    const syncScopeSize = (cssW: number, cssH: number) => {
      const dpr = Math.min(window.devicePixelRatio || 1, 3);
      (
        scopeRenderer as StereoScopeRenderer & {
          resize?: (cssW: number, cssH: number, dpr: number) => void;
        }
      ).resize?.(cssW, cssH, dpr);
    };
    const initRect = canvasEl.getBoundingClientRect();
    syncScopeSize(initRect.width, initRect.height);

    const visibilityObserver = new IntersectionObserver(([entry]) => {
      visible = entry?.isIntersecting ?? false;
      if (visible) scheduleWake();
    });
    visibilityObserver.observe(canvasEl);
    const resizeObserver = new ResizeObserver((entries) => {
      const entry = entries[0];
      const rect = entry?.contentRect ?? canvasEl.getBoundingClientRect();
      syncScopeSize(rect.width, rect.height);
      sampling.invalidate();
      scheduleWake();
    });
    resizeObserver.observe(canvasEl);

    const onVisibilityChange = () => {
      if (!document.hidden && playing && !collapsed && visible) {
        scheduleWake();
      }
    };
    document.addEventListener("visibilitychange", onVisibilityChange);

    const onPassiveInteract = () => {
      if (!playing && docId && !collapsed && visible) {
        scheduleWake();
      }
    };
    window.addEventListener("pointermove", onPassiveInteract, { passive: true });
    window.addEventListener("pointerdown", onPassiveInteract, { passive: true });
    window.addEventListener("keydown", onPassiveInteract, { passive: true });

    renderScopeFrame(null, false);

    const tick = (now: number) => {
      rafId = 0;

      if (!docId) {
        if (lastDocId !== null) {
          lastDocId = null;
          lastFilterKey = "";
          correlation = null;
          sampling.invalidate();
          renderScopeFrame(null, false);
        }
        return;
      }

      const tSec = getSampleTime();
      const bp = bandpassFilter;
      const filterKey =
        bp && bp.highHz > bp.lowHz ? `${Math.round(bp.lowHz)}-${Math.round(bp.highHz)}-${bp.slopeDb}` : "";
      const docChanged = docId !== lastDocId;
      const filterChanged = filterKey !== lastFilterKey;

      if (
        !inflight &&
        sampling.shouldRequest(docId, tSec, playing, visible && !document.hidden, now, filterKey)
      ) {
        lastDocId = docId;
        lastFilterKey = filterKey;
        inflight = true;
        abortCtrl = new AbortController();
        const reqDoc = docId;
        const reqFilterKey = filterKey;
        const requestedPlaying = playing;
        const requestedMs = performance.now();
        const useFade = playing && !docChanged && !filterChanged && Math.abs(tSec - lastRenderedT) < 0.1;

        void fetchScope(reqDoc, tSec, abortCtrl.signal, bp)
          .then((frame) => {
            inflight = false;
            if (disposed || reqDoc !== docId) return;
            const curBp = bandpassFilter;
            const curKey =
              curBp && curBp.highHz > curBp.lowHz
                ? `${Math.round(curBp.lowHz)}-${Math.round(curBp.highHz)}-${curBp.slopeDb}`
                : "";
            if (curKey !== reqFilterKey) {
              sampling.invalidate();
              scheduleWake();
              return;
            }
            if (
              !scopeResponseMatches(
                tSec,
                getSampleTime(),
                (performance.now() - requestedMs) / 1000,
                requestedPlaying && playing,
              )
            ) {
              sampling.invalidate();
              scheduleWake();
              return;
            }
            if (frame) {
              const alpha = playing && !filterChanged ? 0.25 : 0.72;
              smoothCorr =
                correlation === null || filterChanged
                  ? frame.correlation
                  : smoothCorr + (frame.correlation - smoothCorr) * alpha;
              correlation = smoothCorr;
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

      // Only keep spinning rAF continuously during active playback; when paused & stationary,
      // sleep at 0% CPU/GPU and wake on pointer/filter/document updates.
      if (playing && !collapsed && visible && !document.hidden) {
        rafId = requestAnimationFrame(tick);
      }
    };

    scheduleWake();
    return () => {
      disposed = true;
      wakeScope = null;
      if (rafId !== 0) cancelAnimationFrame(rafId);
      window.removeEventListener("pointermove", onPassiveInteract);
      window.removeEventListener("pointerdown", onPassiveInteract);
      window.removeEventListener("keydown", onPassiveInteract);
      document.removeEventListener("visibilitychange", onVisibilityChange);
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
      class="relative w-full py-6 rounded-lg overflow-hidden border border-slate-400/15 bg-[#0b0e15] flex items-center justify-center"
    >
      {#if bandpassFilter && bandpassFilter.highHz > bandpassFilter.lowHz}
        <span
          class="pointer-events-none absolute top-1.5 left-1/2 -translate-x-1/2 px-2 py-0.5 rounded bg-cyan-950/90 border border-cyan-400/45 text-[10px] font-mono font-semibold text-cyan-200 leading-none whitespace-nowrap"
        >
          BP {formatFreqHz(bandpassFilter.lowHz)}–{formatFreqHz(bandpassFilter.highHz)}
        </span>
      {/if}
      <div class="w-42 h-42 shrink-0">
        <canvas bind:this={canvasEl} class="block w-full h-full" aria-label="Stereo Lissajous vectorscope"
        ></canvas>
      </div>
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
