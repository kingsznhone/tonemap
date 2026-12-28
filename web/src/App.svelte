<script lang="ts">
  import { onMount } from "svelte";
  import { TonemapClient } from "./bridge/client";
  import { SharedFrameCache } from "./bridge/frame_cache";
  import { savePrefs } from "./bridge/prefs";
  import {
    type AudioDocumentMeta,
    type AudioMetrics,
    type BandpassSlopeDb,
    type ColormapId,
    type ComputeBackendInfo,
    type ComputePreference,
    type FrequencyScale,
    type LodInfo,
    type SelectionMetrics,
    type SpectrogramConfig,
    clampZeroPadForWindow,
    defaultStftWindowSize,
    formatFreqHz,
    formatTimeSec,
  } from "./bridge/protocol";
  import { i18n } from "./i18n/i18n.svelte";
  import {
    type CrosshairReadout,
    type FollowMode,
    type MainViewMode,
    type NebulaColorMode,
    type NebulaDecayMode,
    type RendererDiagnostics,
    SLICE_TILT_OPTIONS,
    type SelectionBox,
    type SliceLiveMode,
    type SlicePeakPinCount,
    type SliceTilt,
    type SliceViewMode,
    SpectrogramRenderer,
  } from "./renderer/spectrogram_renderer";
  import {
    createDemoDocumentMeta,
    makeSyntheticDemoTile,
    makeSyntheticDemoWaveform,
  } from "./renderer/synthetic_demo";
  import BottomDock from "./ui/chrome/BottomDock.svelte";
  import OverviewDock from "./ui/chrome/OverviewDock.svelte";
  import SlicePane from "./ui/chrome/SlicePane.svelte";
  import StageOverlays from "./ui/chrome/StageOverlays.svelte";
  import StatusBar from "./ui/chrome/StatusBar.svelte";
  import Toolbar from "./ui/chrome/Toolbar.svelte";
  import {
    type ExportActionDeps,
    copyReadout,
    copySpectrogramImage,
    copyTimestamp,
    exportPng,
  } from "./ui/export_actions";
  import Inspector from "./ui/Inspector.svelte";
  import ContextMenu from "./ui/menus/ContextMenu.svelte";
  import SliceContextMenu from "./ui/menus/SliceContextMenu.svelte";
  import { type SliceCurveKey, prefs } from "./ui/prefs_store.svelte";
  import { createShortcutHandler } from "./ui/shortcuts";

  const client = new TonemapClient();
  const frameCache = new SharedFrameCache(client);

  let glCanvas: HTMLCanvasElement;
  let overlayCanvas: HTMLCanvasElement;
  let dropZoneEl: HTMLDivElement;
  let slicePaneEl = $state<HTMLElement | undefined>(undefined);
  let sliceCanvas = $state<HTMLCanvasElement | undefined>(undefined);
  let overviewCanvas = $state<HTMLCanvasElement | undefined>(undefined);
  let contextMenu: ContextMenu;
  let sliceContextMenu: SliceContextMenu;
  let bottomDock: BottomDock;
  let renderer = $state.raw<SpectrogramRenderer | null>(null);
  let resizeObserver = $state<ResizeObserver | null>(null);

  let activeDoc = $state<AudioDocumentMeta | null>(null);
  let currentLodLevels = $state<LodInfo[]>([]);
  let metrics = $state<AudioMetrics | null>(null);
  let selectionMetrics = $state<SelectionMetrics | null>(null);
  let selectionAnalyzing = $state(false);
  let decodeProgress = $state<number | null>(null);
  let playing = $state(false);
  let isDemoMode = $state(false);
  let computeBackend = $state<ComputeBackendInfo | null>(null);
  let computeSwitching = $state(false);
  let computeReqSeq = 0;
  let soloBox = $state<SelectionBox | null>(null);
  let dragDepth = $state(0);
  let liveMessage = $state("");

  let pinnedHarmonicHz = $state<number | null>(null);
  let sliceFrozen = $state(false);
  let mainViewMode = $state<MainViewMode>("spectrogram");
  let clipIdx = $state(-1);
  let inspectorAutoHidden = false;
  let lastWindowWidth = typeof window !== "undefined" ? window.innerWidth : 1440;
  const INSPECTOR_AUTO_HIDE_PX = 960;

  function syncRtaFetcher(): void {
    renderer?.setRtaFetcher(
      isDemoMode ? null : (id, tSec, signal) => frameCache.getRtaFrame(id, tSec, false, signal),
    );
    renderer?.setWaveformFetcher(
      isDemoMode
        ? (_id, t0, t1, cols, ch) => Promise.resolve(makeSyntheticDemoWaveform(t0, t1, cols, ch))
        : (id, t0, t1, cols, ch, signal) => client.fetchWaveform(id, t0, t1, cols, ch, signal),
    );
  }

  function toggleMainViewMode(): void {
    if (!activeDoc) return;
    mainViewMode = mainViewMode === "spectrogram" ? "waveform" : "spectrogram";
    renderer?.setMainViewMode(mainViewMode);
  }

  function toggleWaveYAxisUnit(): void {
    prefs.waveYAxisUnit = prefs.waveYAxisUnit === "dbfs" ? "linear" : "dbfs";
    renderer?.updateParams({ waveYAxisUnit: prefs.waveYAxisUnit });
  }

  function toggleTransformFamily(): void {
    const isWavelet = prefs.stft.transformMode === "wavelet" || prefs.stft.transformMode === "reassigned";
    if (isWavelet) {
      handleStftChange({ transformMode: prefs.lastStftBase });
    } else {
      handleStftChange({ transformMode: prefs.waveletReassigned2d ? "reassigned" : "wavelet" });
    }
  }

  function selectChannelMonitor(target: "mono_mix" | "left" | "right" | "mid" | "side"): void {
    const isMono = Boolean(activeDoc && activeDoc.channels <= 1);
    if (isMono && target !== "mono_mix") return;
    if (target === "mono_mix") {
      handleStftChange({ channelMode: !isMono && prefs.preferStereoPan ? "stereo_pan" : "mono_mix" });
    } else {
      handleStftChange({ channelMode: target });
    }
  }

  function toggleStereoPan(): void {
    if (activeDoc && activeDoc.channels <= 1) return;
    if (prefs.stft.channelMode === "stereo_pan") {
      prefs.preferStereoPan = false;
      handleStftChange({ channelMode: "mono_mix" });
    } else {
      prefs.preferStereoPan = true;
      handleStftChange({ channelMode: "stereo_pan" });
    }
  }

  let crosshair = $state<CrosshairReadout>({
    active: false,
    timeSec: 0,
    freqHz: 0,
    db: null,
    pitch: "—",
  });
  let diag = $state<RendererDiagnostics>({
    fps: 0,
    targetLod: 0,
    cachedTiles: 0,
    vramMb: 0,
    inflightCount: 0,
    isTransitioning: false,
  });

  const activeLodWindowSize = $derived(
    currentLodLevels[diag.targetLod]?.windowSize || currentLodLevels[0]?.windowSize || prefs.stft.windowSize,
  );
  const clippedTimes = $derived(metrics?.clippedTimesSec ?? []);
  const isMonoDoc = $derived(Boolean(activeDoc && activeDoc.channels <= 1));
  const isStereoDoc = $derived((activeDoc?.channels ?? 0) >= 2);
  const effectiveSliceViewMode = $derived<SliceViewMode>(isMonoDoc ? "rta" : prefs.sliceViewMode);
  const hasSideSpectrum = $derived(Boolean(metrics?.sideSpectrumDb && metrics.sideSpectrumDb.length > 1));
  const hasLrSpectrum = $derived(
    Boolean(
      metrics?.leftSpectrumDb &&
      metrics.leftSpectrumDb.length > 1 &&
      metrics?.rightSpectrumDb &&
      metrics.rightSpectrumDb.length > 1,
    ),
  );

  let configDebounceTimer = 0;

  // Persist user preferences automatically across restarts (playback selection/playing state is intentionally excluded)
  $effect(() => {
    savePrefs(prefs.snapshot(inspectorAutoHidden));
  });

  // Automatically clear transient status-bar toast messages after 3.5 s
  $effect(() => {
    if (!liveMessage) return;
    const timer = window.setTimeout(() => {
      liveMessage = "";
    }, 3500);
    return () => window.clearTimeout(timer);
  });

  // Automatically sync native OS window title via document.title
  $effect(() => {
    if (!activeDoc) {
      document.title = i18n.t("app.title");
    } else {
      const name = activeDoc.filePath.split(/[\\/]/).pop() ?? activeDoc.filePath;
      document.title = `${name} — Tonemap`;
    }
  });

  // Re-observe overview canvas whenever it mounts/remounts via showOverview toggle
  $effect(() => {
    const el = overviewCanvas;
    const ro = resizeObserver;
    if (!el || !ro) return;
    ro.observe(el);
    return () => {
      ro.unobserve(el);
    };
  });

  // Resize canvases cleanly when toggling side panes / overview strip
  $effect(() => {
    void prefs.showSlice;
    void prefs.showInspector;
    void prefs.showOverview;
    renderer?.setOverviewCanvas(prefs.showOverview ? (overviewCanvas ?? null) : null);
    queueMicrotask(() => renderer?.resize());
  });

  let openReqSeq = 0;
  let configReqSeq = 0;
  let selectionReqSeq = 0;
  let selectionAnalyzeTimer = 0;
  let openingDocId: string | null = null;
  const pendingMetricsByDoc = new Map<string, AudioMetrics>();
  const pendingProgressByDoc = new Map<string, number>();

  function clearSelectionAnalysis(): void {
    ++selectionReqSeq;
    window.clearTimeout(selectionAnalyzeTimer);
    selectionMetrics = null;
    selectionAnalyzing = false;
    renderer?.setSelectionMetrics(null);
  }

  function scheduleSelectionAnalyze(box: SelectionBox, immediate: boolean): void {
    if (!activeDoc || isDemoMode || !client.isNativeHost) return;
    const docId = activeDoc.docId;
    const slope = prefs.bandpassSlopeDb;
    const bpLo = box.hasFreqBand ? box.f0 : 0;
    const bpHi = box.hasFreqBand ? box.f1 : 0;
    window.clearTimeout(selectionAnalyzeTimer);
    const run = () => {
      if (activeDoc?.docId !== docId) return;
      const seq = ++selectionReqSeq;
      selectionAnalyzing = true;
      void client
        .analyzeSelection(docId, box.t0, box.t1, bpLo, bpHi, slope)
        .then((m) => {
          if (seq !== selectionReqSeq || activeDoc?.docId !== docId) return;
          selectionMetrics = m;
          selectionAnalyzing = false;
          renderer?.setSelectionMetrics(m);
        })
        .catch(() => {
          if (seq === selectionReqSeq) selectionAnalyzing = false;
        });
    };
    if (immediate) {
      run();
    } else {
      selectionAnalyzeTimer = window.setTimeout(run, 100);
    }
  }

  async function openPath(filePath: string): Promise<void> {
    if (!filePath) return;
    const reqSeq = ++openReqSeq;
    ++configReqSeq;
    ++playbackReqSeq;
    pendingSeekSec = null;
    openingDocId = null;
    pendingMetricsByDoc.clear();
    pendingProgressByDoc.clear();
    window.clearTimeout(configDebounceTimer);
    clearSelectionAnalysis();
    isDemoMode = false;
    syncRtaFetcher();
    liveMessage = i18n.t("status.opening", { name: filePath.split(/[\\/]/).pop() ?? filePath });
    try {
      const prevDoc = activeDoc;
      if (prevDoc) {
        activeDoc = null;
        metrics = null;
        decodeProgress = null;
        currentLodLevels = [];
        playing = false;
        soloBox = null;
        pinnedHarmonicHz = null;
        clipIdx = -1;
        sliceFrozen = false;
        renderer?.clearDocument();
        void client.closeDocument(prevDoc.docId).catch(() => {});
      }
      frameCache.clear();

      const meta = await client.openDocument(filePath);
      if (reqSeq !== openReqSeq) {
        void client.closeDocument(meta.docId).catch(() => {});
        return;
      }
      // Track the document ID being opened so early background metrics/progress events
      // arriving during configureSpectrogram() are buffered instead of dropped (F-05).
      openingDocId = meta.docId;

      const nextWindowSize = prefs.windowSizeCustomized
        ? prefs.stft.windowSize
        : defaultStftWindowSize(meta.sampleRate);
      const nextChannelMode =
        meta.channels <= 1 && prefs.stft.channelMode !== "mono_mix" ? "mono_mix" : prefs.stft.channelMode;
      prefs.stft = {
        ...prefs.stft,
        streamIndex: meta.streams[0]?.index ?? 0,
        channelMode: nextChannelMode,
        windowSize: nextWindowSize,
        zeroPadFactor: clampZeroPadForWindow(nextWindowSize, prefs.stft.zeroPadFactor),
      };
      renderer?.updateParams({
        channelMode: prefs.stft.channelMode,
        stereoPanMode: prefs.stft.channelMode === "stereo_pan",
        sliceViewMode: meta.channels <= 1 ? "rta" : prefs.sliceViewMode,
      });
      const configured = await client.configureSpectrogram(meta.docId, { ...prefs.stft });
      if (reqSeq !== openReqSeq) {
        pendingMetricsByDoc.delete(meta.docId);
        pendingProgressByDoc.delete(meta.docId);
        void client.closeDocument(meta.docId).catch(() => {});
        return;
      }
      meta.initialGenerationId = configured.generationId;
      meta.lodLevels = configured.lodLevels;

      openingDocId = null;
      const earlyMetrics = pendingMetricsByDoc.get(meta.docId) ?? null;
      const earlyProgress = pendingProgressByDoc.get(meta.docId);
      pendingMetricsByDoc.delete(meta.docId);
      pendingProgressByDoc.delete(meta.docId);

      activeDoc = meta;
      currentLodLevels = configured.lodLevels;
      metrics = earlyMetrics;
      decodeProgress = earlyMetrics ? null : (earlyProgress ?? 0);
      playing = false;
      soloBox = null;
      pinnedHarmonicHz = null;
      clipIdx = -1;
      renderer?.setDocument(meta);
      const effectiveMode: SliceViewMode = meta.channels <= 1 ? "rta" : prefs.sliceViewMode;
      sliceFrozen = renderer?.isSliceFrozen(effectiveMode) ?? false;
      if (earlyMetrics) {
        renderer?.setMetrics(earlyMetrics);
      }
      renderer?.setLoopEnabled(prefs.loopEnabled);
      if (client.isNativeHost) {
        void client.setBandpass(meta.docId, false, 20, 20000, prefs.bandpassSlopeDb).catch(() => {});
        void client.setLoopEnabled(meta.docId, prefs.loopEnabled).catch(() => {});
        void client.setChannelMode(prefs.stft.channelMode).catch(() => {});
        void client.setVolume(prefs.volumePct / 100).catch(() => {});
      }
      liveMessage = i18n.t("status.loaded", { name: meta.filePath.split(/[\\/]/).pop() ?? meta.filePath });
    } catch (err) {
      if (reqSeq === openReqSeq) {
        openingDocId = null;
        liveMessage = i18n.t("status.openFailed", { msg: err instanceof Error ? err.message : String(err) });
      }
    }
  }

  function loadDemoSignal(): void {
    ++openReqSeq;
    ++configReqSeq;
    ++playbackReqSeq;
    pendingSeekSec = null;
    openingDocId = null;
    pendingMetricsByDoc.clear();
    pendingProgressByDoc.clear();
    window.clearTimeout(configDebounceTimer);
    clearSelectionAnalysis();
    if (activeDoc && !isDemoMode && client.isNativeHost) {
      void client.closeDocument(activeDoc.docId).catch(() => {});
    }
    frameCache.clear();
    isDemoMode = true;
    syncRtaFetcher();
    const demoMeta = createDemoDocumentMeta();
    activeDoc = demoMeta;
    currentLodLevels = demoMeta.lodLevels;
    metrics = null;
    decodeProgress = null;
    playing = false;
    soloBox = null;
    pinnedHarmonicHz = null;
    clipIdx = -1;
    renderer?.setDocument(demoMeta);
    const effectiveMode: SliceViewMode = demoMeta.channels <= 1 ? "rta" : prefs.sliceViewMode;
    sliceFrozen = renderer?.isSliceFrozen(effectiveMode) ?? false;
    liveMessage = i18n.t("status.demoLoaded");
  }

  async function triggerOpenDialog(): Promise<void> {
    if (!client.isNativeHost) {
      loadDemoSignal();
      return;
    }
    try {
      const { paths } = await client.openAudioDialog(false);
      if (paths[0]) await openPath(paths[0]);
    } catch (err) {
      liveMessage = `Dialog error: ${err instanceof Error ? err.message : String(err)}`;
    }
  }

  function getExportDeps(): ExportActionDeps {
    return {
      renderer,
      client,
      isDemoMode,
      isWaveformMode: mainViewMode !== "spectrogram",
      activeDoc,
      t: (key, vars) => i18n.t(key, vars),
    };
  }

  async function handleExportPng(): Promise<void> {
    const msg = await exportPng(getExportDeps());
    if (msg) liveMessage = msg;
  }

  async function handleCopyImage(): Promise<void> {
    const msg = await copySpectrogramImage(getExportDeps());
    if (msg) liveMessage = msg;
  }

  async function handleCopyTimestamp(timeSec: number): Promise<void> {
    liveMessage = await copyTimestamp(timeSec, (key, vars) => i18n.t(key, vars));
  }

  async function handleCopyReadout(r: CrosshairReadout): Promise<void> {
    liveMessage = await copyReadout(r, (key, vars) => i18n.t(key, vars), mainViewMode !== "spectrogram");
  }

  let playbackReqSeq = 0;
  let pendingSeekSec: number | null = null;
  let lastLiveBpMs = 0;
  let lastLiveBpF0 = -1;
  let lastLiveBpF1 = -1;
  let lastLiveSelMs = 0;
  let lastLiveSelT0 = -1;
  let lastLiveSelT1 = -1;

  function playOrSeek(timeSec?: number): void {
    if (!activeDoc || isDemoMode) return;
    const docId = activeDoc.docId;
    const seq = ++playbackReqSeq;
    pendingSeekSec = null;
    const loopRange: [number, number] | null = soloBox ? [soloBox.t0, soloBox.t1] : null;
    // Always invoke playback.play so clicking anywhere after natural EOF reliably resumes audio!
    void client
      .play(docId, timeSec, loopRange, prefs.loopEnabled)
      .then((a) => {
        if (seq !== playbackReqSeq || activeDoc?.docId !== docId) return;
        playing = a.playing;
        renderer?.setPlaybackAnchor(a);
      })
      .catch(() => {});
  }

  function seekOnly(timeSec: number): void {
    if (!activeDoc) return;
    let t = Math.max(0, Math.min(activeDoc.durationSec, timeSec));
    if (soloBox && prefs.loopEnabled && (t < soloBox.t0 || t >= soloBox.t1)) {
      t = soloBox.t0;
    }
    renderer?.setPlayheadTime(t);
    pendingSeekSec = t;
    if (!isDemoMode && client.isNativeHost) {
      const docId = activeDoc.docId;
      void client.seek(docId, t).catch(() => {});
    }
  }

  function handleSeekAction(timeSec: number): void {
    if (!activeDoc) return;
    if (playing || prefs.clickAutoPlay) {
      playOrSeek(timeSec);
    } else {
      seekOnly(timeSec);
    }
  }

  function seekByDelta(deltaSec: number): void {
    if (!activeDoc || !renderer) return;
    const cur = renderer.getPlayheadTime();
    let target = cur + deltaSec;
    if (soloBox && prefs.loopEnabled && soloBox.t1 > soloBox.t0) {
      const span = soloBox.t1 - soloBox.t0;
      target = soloBox.t0 + ((((target - soloBox.t0) % span) + span) % span);
    } else {
      target = Math.max(0, Math.min(activeDoc.durationSec, target));
    }
    if (playing) {
      playOrSeek(target);
    } else {
      seekOnly(target);
    }
  }

  function toggleOverviewClips(): void {
    prefs.showOverviewClips = !prefs.showOverviewClips;
    renderer?.updateParams({ showOverviewClips: prefs.showOverviewClips });
  }

  function toggleLoop(): void {
    prefs.loopEnabled = !prefs.loopEnabled;
    renderer?.setLoopEnabled(prefs.loopEnabled);
    if (activeDoc && !isDemoMode) {
      void client.setLoopEnabled(activeDoc.docId, prefs.loopEnabled).catch(() => {});
    }
    liveMessage = i18n.t(prefs.loopEnabled ? "status.loopOn" : "status.loopOff");
  }

  async function togglePlayback(): Promise<void> {
    if (!activeDoc || isDemoMode) return;
    if (playing) {
      const docId = activeDoc.docId;
      const seq = ++playbackReqSeq;
      try {
        const a = await client.pause(docId);
        if (seq !== playbackReqSeq || activeDoc?.docId !== docId) return;
        playing = a.playing;
        renderer?.setPlaybackAnchor(a);
      } catch {
        // ignore host RPC errors during teardown/close
      }
    } else {
      const startT = pendingSeekSec ?? undefined;
      pendingSeekSec = null;
      playOrSeek(startT);
    }
  }

  function clearLoopAndSolo(): void {
    if (!activeDoc || !soloBox) return;
    const docId = activeDoc.docId;
    soloBox = null;
    clearSelectionAnalysis();
    lastLiveBpF0 = -1;
    lastLiveBpF1 = -1;
    lastLiveSelT0 = -1;
    lastLiveSelT1 = -1;
    renderer?.setLoopRange(null);
    renderer?.setBandpassRange(null);
    if (!isDemoMode) {
      void client.setBandpass(docId, false, 20, 20000, prefs.bandpassSlopeDb).catch(() => {});
      if (playing) {
        const seq = ++playbackReqSeq;
        void client
          .play(docId, undefined, null, prefs.loopEnabled)
          .then((a) => {
            if (seq !== playbackReqSeq || activeDoc?.docId !== docId) return;
            playing = a.playing;
            renderer?.setPlaybackAnchor(a);
          })
          .catch(() => {});
      }
    }
    liveMessage = i18n.t("status.loopCleared");
  }

  function setBandpassSlope(slope: BandpassSlopeDb): void {
    prefs.bandpassSlopeDb = slope;
    if (activeDoc && !isDemoMode && soloBox && soloBox.hasFreqBand) {
      void client.setBandpass(activeDoc.docId, true, soloBox.f0, soloBox.f1, slope).catch(() => {});
      scheduleSelectionAnalyze(soloBox, true);
    }
  }

  let harmonicsBeforePin: boolean | null = null;

  function syncFollowToRenderer(): void {
    renderer?.setFollowConfig({
      enabled: prefs.followEnabled,
      mode: prefs.followMode,
      lockRatio: prefs.followLockRatio,
    });
  }

  function toggleFollow(): void {
    prefs.followEnabled = !prefs.followEnabled;
    syncFollowToRenderer();
    liveMessage = prefs.followEnabled
      ? i18n.t(prefs.followMode === "page" ? "status.followOnPage" : "status.followOnLock")
      : i18n.t("status.followOff");
  }

  function toggleFollowMode(): void {
    prefs.followMode = prefs.followMode === "lock" ? "page" : "lock";
    if (!prefs.followEnabled) {
      prefs.followEnabled = true;
    }
    syncFollowToRenderer();
    liveMessage = i18n.t(prefs.followMode === "page" ? "status.followOnPage" : "status.followOnLock");
  }

  function setFollowMode(mode: FollowMode): void {
    prefs.followMode = mode;
    syncFollowToRenderer();
    if (prefs.followEnabled) {
      liveMessage = i18n.t(prefs.followMode === "page" ? "status.followOnPage" : "status.followOnLock");
    }
  }

  function setFollowLockRatio(ratio: number): void {
    prefs.followLockRatio = Math.min(0.9, Math.max(0.1, ratio));
    syncFollowToRenderer();
  }

  function toggleGrid(): void {
    prefs.showGrid = !prefs.showGrid;
    renderer?.updateParams({ showGrid: prefs.showGrid });
  }

  function toggleHarmonics(): void {
    prefs.showHarmonics = !prefs.showHarmonics;
    if (!prefs.showHarmonics) {
      pinnedHarmonicHz = null;
      harmonicsBeforePin = null;
    }
    renderer?.updateParams({ showHarmonics: prefs.showHarmonics });
    liveMessage = i18n.t(prefs.showHarmonics ? "status.harmonicsOn" : "status.harmonicsOff");
  }

  function toggleHarmonicSnap(): void {
    prefs.harmonicSnap = !prefs.harmonicSnap;
    if (prefs.harmonicSnap && !prefs.showHarmonics) {
      prefs.showHarmonics = true;
    }
    renderer?.updateParams({ showHarmonics: prefs.showHarmonics, harmonicSnap: prefs.harmonicSnap });
    liveMessage = i18n.t(prefs.harmonicSnap ? "status.harmonicSnapOn" : "status.harmonicSnapOff");
  }

  function pinHarmonic(explicitHz?: number): void {
    if (!activeDoc || !renderer) return;
    const wasPinned = pinnedHarmonicHz !== null;
    if (!wasPinned) {
      harmonicsBeforePin = prefs.showHarmonics;
    }
    if (!prefs.showHarmonics) {
      prefs.showHarmonics = true;
      renderer.updateParams({ showHarmonics: true });
    }
    const pinned = renderer.togglePinHarmonic(explicitHz);
    pinnedHarmonicHz = pinned;
    if (pinned === null && harmonicsBeforePin !== null) {
      const restore = harmonicsBeforePin;
      harmonicsBeforePin = null;
      if (prefs.showHarmonics !== restore) {
        prefs.showHarmonics = restore;
        renderer.updateParams({ showHarmonics: restore });
      }
    }
    liveMessage =
      pinned !== null
        ? i18n.t("status.harmonicPinned", { freq: formatFreqHz(pinned) })
        : i18n.t("status.harmonicUnpinned");
  }

  function clearPinnedHarmonic(): void {
    if (renderer?.clearPinnedHarmonic()) {
      pinnedHarmonicHz = null;
      if (harmonicsBeforePin !== null) {
        const restore = harmonicsBeforePin;
        harmonicsBeforePin = null;
        if (prefs.showHarmonics !== restore) {
          prefs.showHarmonics = restore;
          renderer.updateParams({ showHarmonics: restore });
        }
      }
      liveMessage = i18n.t("status.harmonicUnpinned");
    }
  }

  function setFrequencyScale(scale: FrequencyScale): void {
    prefs.freqScale = scale;
    renderer?.updateParams({ freqScale: scale });
    const labelKey = scale === "log" ? "scale.log" : scale === "mel" ? "scale.mel" : "scale.linear";
    liveMessage = i18n.t("status.scaleChanged", { scale: i18n.t(labelKey) });
  }

  function syncSliceCurves(): void {
    renderer?.updateParams(prefs.sliceCurvesParams());
  }

  function toggleSliceEnvelope(): void {
    prefs.showEnvelope = !prefs.showEnvelope;
    syncSliceCurves();
  }

  function toggleSliceCurve(key: SliceCurveKey): void {
    if (!prefs.showEnvelope) {
      prefs.showEnvelope = true;
      prefs[key] = true;
    } else {
      prefs[key] = !prefs[key];
    }
    syncSliceCurves();
  }

  function toggleSlicePeakPin(): void {
    prefs.showSlicePeakPin = !prefs.showSlicePeakPin;
    renderer?.updateParams({ showSlicePeakPin: prefs.showSlicePeakPin });
  }

  function setSlicePeakPinCount(count: SlicePeakPinCount): void {
    prefs.slicePeakPinCount = count;
    if (!prefs.showSlicePeakPin) prefs.showSlicePeakPin = true;
    renderer?.updateParams({ showSlicePeakPin: true, slicePeakPinCount: count });
  }

  function setSliceLiveMode(mode: SliceLiveMode): void {
    prefs.sliceLiveMode = mode;
    renderer?.updateParams({ sliceLiveMode: mode });
  }

  function setSliceViewMode(mode: SliceViewMode): void {
    if (isMonoDoc && mode === "nebula") return;
    if (prefs.sliceViewMode === mode) return;
    prefs.sliceViewMode = mode;
    renderer?.updateParams({ sliceViewMode: mode });
    sliceFrozen = renderer?.isSliceFrozen(mode) ?? false;
  }

  function toggleSliceViewMode(): void {
    if (isMonoDoc) return;
    if (!prefs.showSlice) {
      prefs.showSlice = true;
      setSliceViewMode("nebula");
      return;
    }
    setSliceViewMode(prefs.sliceViewMode === "rta" ? "nebula" : "rta");
  }

  function setNebulaColorMode(mode: NebulaColorMode): void {
    if (prefs.nebulaColorMode === mode) return;
    prefs.nebulaColorMode = mode;
    renderer?.updateParams({ nebulaColorMode: mode });
  }

  function toggleNebulaColorMode(): void {
    setNebulaColorMode(prefs.nebulaColorMode === "freq" ? "pan" : "freq");
  }

  function setNebulaDecay(decay: NebulaDecayMode): void {
    prefs.nebulaDecay = decay;
    if (!prefs.nebulaShowHalo) prefs.nebulaShowHalo = true;
    renderer?.updateParams({ nebulaDecay: decay, nebulaShowHalo: true });
  }

  function toggleNebulaShowHalo(): void {
    prefs.nebulaShowHalo = !prefs.nebulaShowHalo;
    renderer?.updateParams({ nebulaShowHalo: prefs.nebulaShowHalo });
  }

  function setSliceTilt(tilt: SliceTilt): void {
    prefs.sliceTilt = tilt;
    renderer?.updateParams({ sliceTilt: tilt });
  }

  function cycleSliceTilt(): void {
    const idx = SLICE_TILT_OPTIONS.indexOf(prefs.sliceTilt);
    const next = SLICE_TILT_OPTIONS[(idx + 1) % SLICE_TILT_OPTIONS.length] ?? 0;
    setSliceTilt(next);
  }

  function handleToggleSliceFreeze(): void {
    if (!renderer) return;
    sliceFrozen = renderer.toggleSliceFreeze();
  }

  function cycleOverviewMode(): void {
    prefs.overviewMode =
      prefs.overviewMode === "all"
        ? "wave"
        : prefs.overviewMode === "wave"
          ? "lufs"
          : prefs.overviewMode === "lufs"
            ? "spec"
            : "all";
    renderer?.updateParams({ overviewMode: prefs.overviewMode });
  }

  function formatClipChannelTag(idx: number): string {
    if ((activeDoc?.channels ?? 0) < 2) return "";
    const mask = metrics?.clippedChannelMasks?.[idx];
    if (mask === 1) return " [L]";
    if (mask === 2) return " [R]";
    if (mask === 3) return " [L+R]";
    return "";
  }

  function jumpClip(delta: -1 | 1): void {
    const clips = metrics?.clippedTimesSec;
    if (!clips || clips.length === 0 || !renderer) return;
    const next =
      clipIdx < 0 ? (delta > 0 ? 0 : clips.length - 1) : (clipIdx + delta + clips.length) % clips.length;
    clipIdx = next;
    const t = clips[next]!;
    renderer.focusTimePoint(t, 0.45);
    if (playing && activeDoc && !isDemoMode) {
      void client
        .seek(activeDoc.docId, t)
        .then((a) => renderer?.setPlaybackAnchor(a))
        .catch(() => {});
    }
    liveMessage = `${i18n.t("wave.clipJump", { idx: next + 1, total: clips.length })}${formatClipChannelTag(next)} @ ${formatTimeSec(t, true)}`;
  }

  function handleOverviewDragPan(clientX: number): void {
    if (renderer?.isTimeZoomed()) {
      renderer.panOverviewToClientX(clientX);
    }
  }

  function handleOverviewClickAt(clientX: number, ctrlKey: boolean): void {
    if (!renderer) return;
    const hit = renderer.hitTestOverview(clientX);
    if (!hit) return;
    if (hit.isClip) {
      const clips = metrics?.clippedTimesSec ?? [];
      const idx = clips.findIndex((c) => Math.abs(c - hit.timeSec) < 1e-4);
      if (idx >= 0) clipIdx = idx;
      renderer.focusTimePoint(hit.timeSec, 0.45);
      if (playing && activeDoc && !isDemoMode) {
        void client
          .seek(activeDoc.docId, hit.timeSec)
          .then((a) => renderer?.setPlaybackAnchor(a))
          .catch(() => {});
      }
      if (idx >= 0) {
        liveMessage = `${i18n.t("wave.clipJump", { idx: idx + 1, total: clips.length })}${formatClipChannelTag(idx)} @ ${formatTimeSec(hit.timeSec, true)}`;
      }
    } else if (renderer.isTimeZoomed()) {
      renderer.panOverviewToClientX(clientX);
      if (ctrlKey) {
        handleSeekAction(hit.timeSec);
      }
    } else {
      handleSeekAction(hit.timeSec);
    }
  }

  function handleToneChange(
    patch: Partial<{ colormap: ColormapId; floorDb: number; ceilingDb: number; gamma: number }>,
  ): void {
    if (patch.colormap !== undefined) prefs.colormap = patch.colormap;
    if (patch.floorDb !== undefined) prefs.floorDb = patch.floorDb;
    if (patch.ceilingDb !== undefined) prefs.ceilingDb = patch.ceilingDb;
    if (patch.gamma !== undefined) prefs.gamma = patch.gamma;
    renderer?.updateParams(patch);
  }

  function applyComputePreference(pref: ComputePreference, forceReconfigure = true): void {
    prefs.computePreference = pref;
    if (!client.isNativeHost) return;
    const seq = ++computeReqSeq;
    computeSwitching = true;
    void client
      .setComputePreference(pref)
      .then((info) => {
        if (seq !== computeReqSeq) return;
        computeBackend = info;
        computeSwitching = false;
        renderer?.setComputeBackend(info.kind);
        if (forceReconfigure && activeDoc && !isDemoMode) {
          const docId = activeDoc.docId;
          const reqCfgSeq = ++configReqSeq;
          void client
            .configureSpectrogram(docId, prefs.stft)
            .then((res) => {
              if (reqCfgSeq !== configReqSeq || activeDoc?.docId !== docId) return;
              currentLodLevels = res.lodLevels;
              renderer?.updateGeneration(res.generationId, res.lodLevels);
            })
            .catch(() => {});
        }
      })
      .catch(() => {
        if (seq === computeReqSeq) computeSwitching = false;
      });
  }

  function handleResetAllSettings(): void {
    const nextStft = prefs.resetAll({
      streamIndex: prefs.stft.streamIndex,
      sampleRate: activeDoc?.sampleRate,
    });
    pinnedHarmonicHz = null;
    harmonicsBeforePin = null;
    renderer?.clearPinnedHarmonic();

    const narrow = typeof window !== "undefined" && window.innerWidth < INSPECTOR_AUTO_HIDE_PX;
    inspectorAutoHidden = narrow && prefs.showInspector;
    if (narrow) prefs.showInspector = false;

    renderer?.updateParams(prefs.toRendererParams(isMonoDoc));
    const effectiveMode: SliceViewMode = isMonoDoc ? "rta" : prefs.sliceViewMode;
    sliceFrozen = renderer?.isSliceFrozen(effectiveMode) ?? false;
    renderer?.setLoopEnabled(prefs.loopEnabled);
    renderer?.setSmoothAnimations(prefs.smoothAnimations);
    syncFollowToRenderer();

    if (client.isNativeHost && !isDemoMode) {
      applyComputePreference(prefs.computePreference, false);
      void client.setVolume(prefs.volumePct / 100).catch(() => {});
      void client.setChannelMode(nextStft.channelMode).catch(() => {});
      if (activeDoc) {
        const docId = activeDoc.docId;
        void client.setLoopEnabled(docId, prefs.loopEnabled).catch(() => {});
        if (soloBox?.hasFreqBand) {
          void client.setBandpass(docId, true, soloBox.f0, soloBox.f1, prefs.bandpassSlopeDb).catch(() => {});
          scheduleSelectionAnalyze(soloBox, true);
        }
        window.clearTimeout(configDebounceTimer);
        const reqCfgSeq = ++configReqSeq;
        void client
          .configureSpectrogram(docId, nextStft)
          .then((res) => {
            if (reqCfgSeq !== configReqSeq || activeDoc?.docId !== docId) return;
            currentLodLevels = res.lodLevels;
            renderer?.updateGeneration(res.generationId, res.lodLevels);
          })
          .catch(() => {});
      }
    }

    liveMessage = i18n.t("status.settingsReset");
  }

  function handleStftChange(patch: Partial<SpectrogramConfig>): void {
    const { stft: merged, switchedToLogScale } = prefs.applyStftPatch(patch);
    if (patch.channelMode !== undefined) {
      renderer?.updateParams({
        channelMode: merged.channelMode,
        stereoPanMode: merged.channelMode === "stereo_pan",
      });
      if (client.isNativeHost && !isDemoMode) {
        void client.setChannelMode(merged.channelMode).catch(() => {});
      }
    }
    if (switchedToLogScale) {
      renderer?.updateParams({ freqScale: "log" });
    }
    if (!activeDoc || isDemoMode) return;
    window.clearTimeout(configDebounceTimer);
    const reqDocId = activeDoc.docId;
    const reqCfgSeq = ++configReqSeq;
    const reqStft = { ...merged };
    configDebounceTimer = window.setTimeout(() => {
      if (reqCfgSeq !== configReqSeq || activeDoc?.docId !== reqDocId) return;
      void client
        .configureSpectrogram(reqDocId, reqStft)
        .then((res) => {
          if (reqCfgSeq !== configReqSeq || activeDoc?.docId !== reqDocId) return;
          currentLodLevels = res.lodLevels;
          renderer?.updateGeneration(res.generationId, res.lodLevels);
          const effectiveSize =
            res.lodLevels[diag.targetLod]?.windowSize || res.lodLevels[0]?.windowSize || reqStft.windowSize;
          if (reqStft.transformMode === "wavelet") {
            liveMessage = i18n.t("status.waveletUpdated", {
              q: reqStft.waveletQ ?? 24,
              bpo: reqStft.waveletBinsPerOctave ?? 72,
            });
          } else if (reqStft.transformMode === "multires") {
            liveMessage = i18n.t("status.multiresUpdated", { size: effectiveSize, fn: reqStft.windowFn });
          } else if (reqStft.transformMode === "reassigned") {
            liveMessage = i18n.t("status.reassignedUpdated", {
              q: reqStft.waveletQ ?? 24,
              bpo: reqStft.waveletBinsPerOctave ?? 72,
            });
          } else {
            liveMessage = i18n.t("status.stftUpdated", { size: effectiveSize, fn: reqStft.windowFn });
          }
        })
        .catch(() => {});
    }, 60);
  }

  onMount(() => {
    renderer = new SpectrogramRenderer(
      glCanvas,
      overlayCanvas,
      sliceCanvas ?? null,
      async (docId, gen, lod, tileX, signal) =>
        isDemoMode
          ? makeSyntheticDemoTile(gen, lod, tileX, activeDoc?.durationSec ?? 24)
          : client.fetchTile(docId, gen, lod, tileX, signal),
      {
        onCrosshair: (r) => {
          crosshair = { active: r.active, timeSec: r.timeSec, freqHz: r.freqHz, db: r.db, pitch: r.pitch };
        },
        onDiagnostics: (d) => {
          diag = {
            fps: d.fps,
            targetLod: d.targetLod,
            cachedTiles: d.cachedTiles,
            vramMb: d.vramMb,
            inflightCount: d.inflightCount,
            isTransitioning: Boolean(d.isTransitioning),
          };
        },
        onSeekClick: (tSec) => handleSeekAction(tSec),
        onShiftClick: (freqHz) => {
          if (prefs.showHarmonics && freqHz >= 20) {
            pinHarmonic(freqHz);
          }
        },
        onSelectionPreview: (box, immediate) => {
          if (!activeDoc) return;
          soloBox = box;
          scheduleSelectionAnalyze(box, false);
          if (!isDemoMode) {
            const docId = activeDoc.docId;
            const nowMs = performance.now();
            if (box.hasFreqBand) {
              const freqMoved =
                Math.abs(box.f0 - lastLiveBpF0) > 0.5 || Math.abs(box.f1 - lastLiveBpF1) > 0.5;
              if (immediate || (playing && freqMoved && nowMs - lastLiveBpMs >= 30)) {
                lastLiveBpMs = nowMs;
                lastLiveBpF0 = box.f0;
                lastLiveBpF1 = box.f1;
                void client.setBandpass(docId, true, box.f0, box.f1, prefs.bandpassSlopeDb).catch(() => {});
              }
            }
            if (playing) {
              const timeMoved =
                Math.abs(box.t0 - lastLiveSelT0) > 0.005 || Math.abs(box.t1 - lastLiveSelT1) > 0.005;
              if (timeMoved && (immediate || nowMs - lastLiveSelMs >= 250)) {
                lastLiveSelMs = nowMs;
                lastLiveSelT0 = box.t0;
                lastLiveSelT1 = box.t1;
                const seq = ++playbackReqSeq;
                void client
                  .setSelectionRange(docId, box.t0, box.t1)
                  .then((a) => {
                    if (seq !== playbackReqSeq || activeDoc?.docId !== docId) return;
                    playing = a.playing;
                    renderer?.setPlaybackAnchor(a);
                  })
                  .catch(() => {});
              }
            }
          }
        },
        onLoopBandSelect: (box, isEdit) => {
          if (!activeDoc) return;
          soloBox = box;
          scheduleSelectionAnalyze(box, true);
          lastLiveSelT0 = box.t0;
          lastLiveSelT1 = box.t1;
          liveMessage = box.hasFreqBand
            ? i18n.t("status.bandpassAnnounce", {
                f0: formatFreqHz(box.f0),
                f1: formatFreqHz(box.f1),
              })
            : i18n.t("status.timeSelectActive", {
                t0: formatTimeSec(box.t0, true),
                t1: formatTimeSec(box.t1, true),
              });
          if (!isDemoMode) {
            const docId = activeDoc.docId;
            if (box.hasFreqBand) {
              lastLiveBpF0 = box.f0;
              lastLiveBpF1 = box.f1;
              void client.setBandpass(docId, true, box.f0, box.f1, prefs.bandpassSlopeDb).catch(() => {});
            } else {
              lastLiveBpF0 = -1;
              lastLiveBpF1 = -1;
              void client.setBandpass(docId, false, 20, 20000, prefs.bandpassSlopeDb).catch(() => {});
            }
            if (!isEdit) {
              const seq = ++playbackReqSeq;
              void client
                .play(docId, box.t0, [box.t0, box.t1], prefs.loopEnabled)
                .then((a) => {
                  if (seq !== playbackReqSeq || activeDoc?.docId !== docId) return;
                  playing = a.playing;
                  renderer?.setPlaybackAnchor(a);
                })
                .catch(() => {});
            } else if (playing) {
              // Editing an active selection while playing: update loop bounds atomically via
              // setSelectionRange so releasing inside the active selection never triggers a
              // re-anchor/filter-reset click, while still jumping to t0 if dragged outside.
              const seq = ++playbackReqSeq;
              void client
                .setSelectionRange(docId, box.t0, box.t1)
                .then((a) => {
                  if (seq !== playbackReqSeq || activeDoc?.docId !== docId) return;
                  playing = a.playing;
                  renderer?.setPlaybackAnchor(a);
                })
                .catch(() => {});
            }
          }
        },
        onContextMenu: (cx, cy, snap) => contextMenu.openAt(cx, cy, snap),
        onViewportTilesChanged: (docId, gen, lod, minTx, maxTx) => {
          if (!isDemoMode) client.notifyActiveViewport(docId, gen, lod, minTx, maxTx);
        },
        onPlaybackRtaFrame: (docId, frame) => {
          bottomDock?.pushPlaybackRtaFrame(docId, frame);
        },
        onFollowYield: () => {
          if (!prefs.followEnabled) return;
          prefs.followEnabled = false;
          liveMessage = i18n.t("status.followOff");
        },
      },
    );
    renderer.updateParams(prefs.toRendererParams(isMonoDoc));
    renderer.setLoopEnabled(prefs.loopEnabled);
    renderer.setSmoothAnimations(prefs.smoothAnimations);
    syncFollowToRenderer();
    renderer.setOverviewCanvas(prefs.showOverview ? (overviewCanvas ?? null) : null);
    syncRtaFetcher();

    if (client.isNativeHost) {
      void client.setChannelMode(prefs.stft.channelMode).catch(() => {});
      void client.setVolume(prefs.volumePct / 100).catch(() => {});
      const initBackend =
        prefs.computePreference !== "auto"
          ? client.setComputePreference(prefs.computePreference)
          : client.getComputeInfo();
      void initBackend
        .then((info) => {
          computeBackend = info;
          renderer?.setComputeBackend(info.kind);
        })
        .catch(() => {});
    }

    const unsubs = [
      client.on("file.dropped", ({ paths }) => {
        if (paths[0]) void openPath(paths[0]);
      }),
      client.on("document.progress", ({ docId, decodedRatio }) => {
        if (activeDoc?.docId === docId) {
          decodeProgress = decodedRatio;
        } else if (openingDocId === docId) {
          pendingProgressByDoc.set(docId, decodedRatio);
        }
      }),
      client.on("document.metrics", (m) => {
        if (activeDoc?.docId === m.docId) {
          metrics = m;
          decodeProgress = null;
          renderer?.setMetrics(m);
        } else if (openingDocId === m.docId) {
          pendingMetricsByDoc.set(m.docId, m);
        }
      }),
      client.on("playback.sync", (anchor) => {
        if (activeDoc?.docId !== anchor.docId) return;
        playing = anchor.playing;
        renderer?.setPlaybackAnchor(anchor);
      }),
    ];

    const onContextMenu = (ev: MouseEvent) => ev.preventDefault();
    const onDragEnter = (ev: DragEvent) => {
      ev.preventDefault();
      dragDepth++;
    };
    const onDragOver = (ev: DragEvent) => {
      ev.preventDefault();
      if (ev.dataTransfer) ev.dataTransfer.dropEffect = "copy";
    };
    const onDragLeave = (ev: DragEvent) => {
      ev.preventDefault();
      dragDepth = Math.max(0, dragDepth - 1);
    };
    const onDrop = (ev: DragEvent) => {
      ev.preventDefault();
      dragDepth = 0;
      const files = ev.dataTransfer?.files;
      if (files && files.length > 0 && !client.forwardDroppedFiles(files)) {
        liveMessage = i18n.t("status.dropRequiresHost");
      }
    };
    const onKeyDown = createShortcutHandler({
      onEscape: () => {
        if (renderer?.cancelActiveDrag()) return true;
        if (soloBox) {
          clearLoopAndSolo();
          return true;
        }
        if (pinnedHarmonicHz !== null) {
          clearPinnedHarmonic();
          return true;
        }
        return false;
      },
      onTogglePlay: () => void togglePlayback(),
      onToggleLoop: toggleLoop,
      onToggleFollow: toggleFollow,
      onToggleFollowMode: toggleFollowMode,
      onExport: () => void handleExportPng(),
      onSetScale: setFrequencyScale,
      onToggleTransformFamily: toggleTransformFamily,
      onSelectChannelMonitor: selectChannelMonitor,
      onToggleStereoPan: toggleStereoPan,
      onToggleSliceViewMode: toggleSliceViewMode,
      onToggleMainViewMode: toggleMainViewMode,
      onToggleWaveStrip: () => {
        prefs.showOverview = !prefs.showOverview;
      },
      onToggleSlice: () => {
        prefs.showSlice = !prefs.showSlice;
      },
      onToggleInspector: () => {
        inspectorAutoHidden = false;
        prefs.showInspector = !prefs.showInspector;
      },
      onPanTime: (fraction) => renderer?.panTimeByFraction(fraction),
      onPanFreq: (fraction) => renderer?.panFreqByFraction(fraction),
      onSeekDelta: seekByDelta,
      onToggleHarmonics: toggleHarmonics,
      onToggleHarmonicSnap: toggleHarmonicSnap,
      onPinHarmonics: () => pinHarmonic(),
      onToggleGrid: toggleGrid,
      onZoomTime: (f) => renderer?.zoomTimeBy(f),
      onZoomFreq: (f) => renderer?.zoomFreqBy(f),
      onResetZoom: () => renderer?.resetZoom(),
    });

    const syncResponsiveInspector = () => {
      const w = window.innerWidth;
      if (w < INSPECTOR_AUTO_HIDE_PX && lastWindowWidth >= INSPECTOR_AUTO_HIDE_PX) {
        if (prefs.showInspector) {
          inspectorAutoHidden = true;
          prefs.showInspector = false;
        }
      } else if (w >= INSPECTOR_AUTO_HIDE_PX && lastWindowWidth < INSPECTOR_AUTO_HIDE_PX) {
        if (inspectorAutoHidden) {
          inspectorAutoHidden = false;
          prefs.showInspector = true;
        }
      }
      lastWindowWidth = w;
    };
    if (window.innerWidth < INSPECTOR_AUTO_HIDE_PX && prefs.showInspector) {
      inspectorAutoHidden = true;
      prefs.showInspector = false;
    }

    let pointerActiveSelect: HTMLSelectElement | null = null;
    const onWindowPointerDown = (ev: PointerEvent) => {
      pointerActiveSelect = ev.target instanceof HTMLSelectElement ? ev.target : null;
    };
    const onWindowPointerUp = () => {
      // Release focus from range sliders after mouse/touch drag so bare arrow & transport shortcuts work immediately.
      if (document.activeElement instanceof HTMLInputElement && document.activeElement.type === "range") {
        document.activeElement.blur();
      }
    };
    const onWindowChange = (ev: Event) => {
      if (ev.target instanceof HTMLSelectElement && ev.target === pointerActiveSelect) {
        ev.target.blur();
        pointerActiveSelect = null;
      }
    };
    const onWindowWheel = (ev: WheelEvent) => {
      // Block browser-level page zoom from touchpad pinch (ctrlKey+wheel) or Ctrl+scroll outside canvas.
      if (ev.ctrlKey) ev.preventDefault();
    };

    window.addEventListener("contextmenu", onContextMenu);
    window.addEventListener("wheel", onWindowWheel, { passive: false });
    window.addEventListener("dragenter", onDragEnter);
    window.addEventListener("dragover", onDragOver);
    window.addEventListener("dragleave", onDragLeave);
    window.addEventListener("drop", onDrop);
    window.addEventListener("keydown", onKeyDown);
    window.addEventListener("pointerdown", onWindowPointerDown, true);
    window.addEventListener("pointerup", onWindowPointerUp, true);
    window.addEventListener("pointercancel", onWindowPointerUp, true);
    window.addEventListener("change", onWindowChange, true);
    window.addEventListener("resize", syncResponsiveInspector);

    const ro = new ResizeObserver(() => renderer?.resize());
    ro.observe(dropZoneEl);
    if (slicePaneEl) ro.observe(slicePaneEl);
    resizeObserver = ro;

    return () => {
      resizeObserver = null;
      for (const off of unsubs) off();
      window.removeEventListener("contextmenu", onContextMenu);
      window.removeEventListener("wheel", onWindowWheel);
      window.removeEventListener("dragenter", onDragEnter);
      window.removeEventListener("dragover", onDragOver);
      window.removeEventListener("dragleave", onDragLeave);
      window.removeEventListener("drop", onDrop);
      window.removeEventListener("keydown", onKeyDown);
      window.removeEventListener("pointerdown", onWindowPointerDown, true);
      window.removeEventListener("pointerup", onWindowPointerUp, true);
      window.removeEventListener("pointercancel", onWindowPointerUp, true);
      window.removeEventListener("change", onWindowChange, true);
      window.removeEventListener("resize", syncResponsiveInspector);
      ro.disconnect();
      window.clearTimeout(configDebounceTimer);
      window.clearTimeout(selectionAnalyzeTimer);
      frameCache.clear();
      renderer?.destroy();
      renderer = null;
      client.destroy?.();
    };
  });
</script>

<div class="grid grid-rows-[48px_1fr_30px] h-screen w-screen">
  <Toolbar
    doc={activeDoc}
    {playing}
    loopEnabled={prefs.loopEnabled}
    followEnabled={prefs.followEnabled}
    followMode={prefs.followMode}
    freqScale={prefs.freqScale}
    isWaveformMode={mainViewMode !== "spectrogram"}
    stereoPanMode={prefs.stft.channelMode === "stereo_pan"}
    showHarmonics={prefs.showHarmonics}
    harmonicSnap={prefs.harmonicSnap}
    harmonicPinned={pinnedHarmonicHz !== null}
    showGrid={prefs.showGrid}
    showWaveStrip={prefs.showOverview}
    showSlice={prefs.showSlice}
    showInspector={prefs.showInspector}
    smoothAnimations={prefs.smoothAnimations}
    {computeBackend}
    computePreference={prefs.computePreference}
    {computeSwitching}
    onOpen={triggerOpenDialog}
    onExport={handleExportPng}
    onTogglePlay={togglePlayback}
    onToggleLoop={toggleLoop}
    onToggleFollow={toggleFollow}
    onToggleFollowMode={toggleFollowMode}
    onSetScale={setFrequencyScale}
    onZoomIn={() => renderer?.zoomTimeBy(0.55)}
    onZoomOut={() => renderer?.zoomTimeBy(1.8)}
    onResetZoom={() => renderer?.resetZoom()}
    onToggleMainViewMode={toggleMainViewMode}
    onToggleStereoPan={toggleStereoPan}
    onToggleHarmonics={toggleHarmonics}
    onToggleHarmonicSnap={toggleHarmonicSnap}
    onToggleGrid={toggleGrid}
    onToggleWaveStrip={() => {
      prefs.showOverview = !prefs.showOverview;
    }}
    onToggleSlice={() => {
      prefs.showSlice = !prefs.showSlice;
    }}
    onToggleInspector={() => {
      inspectorAutoHidden = false;
      prefs.showInspector = !prefs.showInspector;
    }}
    onToggleSmoothAnimations={() => {
      prefs.smoothAnimations = !prefs.smoothAnimations;
      renderer?.setSmoothAnimations(prefs.smoothAnimations);
    }}
    onChangeComputePreference={(pref) => applyComputePreference(pref, true)}
    onResetAllSettings={handleResetAllSettings}
    onSelectLocale={() => {
      liveMessage = i18n.t("status.langSwitched");
    }}
  />

  <div class="flex min-h-0 min-w-0">
    <main class="flex flex-col flex-1 min-w-0 min-h-0">
      {#if prefs.showOverview}
        <OverviewDock
          hasDoc={Boolean(activeDoc)}
          overviewMode={prefs.overviewMode}
          showSlice={prefs.showSlice}
          clippedCount={clippedTimes.length}
          {clipIdx}
          bind:canvasEl={overviewCanvas}
          onCycleMode={cycleOverviewMode}
          onJumpClip={jumpClip}
          onDragPan={handleOverviewDragPan}
          onClickAt={handleOverviewClickAt}
          onResetZoom={() => renderer?.resetZoom()}
        />
      {/if}

      <div class="flex flex-1 min-h-0 min-w-0">
        <div bind:this={dropZoneEl} class="relative flex-1 min-w-0 min-h-0 bg-canvas">
          <canvas bind:this={glCanvas} class="absolute inset-0 w-full h-full block"></canvas>
          <canvas
            bind:this={overlayCanvas}
            id="spectrogram-overlay"
            class="absolute inset-0 w-full h-full block cursor-crosshair touch-none"
          ></canvas>

          <StageOverlays
            hasDoc={Boolean(activeDoc)}
            isNativeHost={client.isNativeHost}
            isDraggingFile={dragDepth > 0}
            isTransitioning={Boolean(diag.isTransitioning)}
            {soloBox}
            onOpenDialog={triggerOpenDialog}
            onLoadDemo={loadDemoSignal}
            onExitSolo={clearLoopAndSolo}
          />

          <ContextMenu
            bind:this={contextMenu}
            hasSolo={Boolean(soloBox)}
            hasPinnedHarmonic={pinnedHarmonicHz !== null}
            isWaveformMode={mainViewMode !== "spectrogram"}
            waveYAxisUnit={prefs.waveYAxisUnit}
            onPlayFrom={(tSec) => playOrSeek(tSec)}
            onCopyTimestamp={handleCopyTimestamp}
            onCopyReadout={handleCopyReadout}
            onPinHarmonic={(hz) => pinHarmonic(hz)}
            onClearPinnedHarmonic={clearPinnedHarmonic}
            onZoomToSelection={() => renderer?.zoomToSelection()}
            onExitSolo={clearLoopAndSolo}
            onExportPng={handleExportPng}
            onCopyImage={handleCopyImage}
            onToggleMainViewMode={toggleMainViewMode}
            onToggleWaveYAxisUnit={toggleWaveYAxisUnit}
            onFitView={() => renderer?.resetZoom()}
          />
        </div>

        <SlicePane
          visible={prefs.showSlice}
          bind:paneEl={slicePaneEl}
          bind:canvasEl={sliceCanvas}
          onContextMenu={(cx, cy) => sliceContextMenu.openAt(cx, cy)}
          onPointerMove={(x, y) => renderer?.setSliceHover(x, y)}
          onPointerLeave={() => renderer?.clearSliceHover()}
          onFreqWheel={(cy, dy, ws) => renderer?.zoomFreqAtClientY(cy, dy, ws)}
          onFreqPanStart={() => renderer?.beginSliceFreqPan()}
          onFreqPanDrag={(dy) => renderer?.dragSliceFreqPan(dy)}
          onBandpassHitTest={(cy) => renderer?.hitTestSliceBandpass(cy) ?? "none"}
          onBandpassStart={(cy, action) => renderer?.beginSliceBandpass(cy, action)}
          onBandpassDrag={(cy) => renderer?.previewSliceBandpass(cy)}
          onBandpassCommit={(cy) => renderer?.commitSliceBandpass(cy)}
          onBandpassCancel={() => renderer?.cancelSliceBandpass()}
          onResetFreqZoom={() => renderer?.resetFreqZoom(true)}
        />
      </div>

      <BottomDock
        bind:this={bottomDock}
        hasDoc={Boolean(activeDoc)}
        docId={activeDoc && !isDemoMode ? activeDoc.docId : null}
        channels={activeDoc?.channels ?? 2}
        channelMode={prefs.stft.channelMode}
        followChannel={prefs.meterFollowChannel}
        rangeDb={prefs.meterRangeDb}
        {playing}
        showSlice={prefs.showSlice}
        sliceViewMode={effectiveSliceViewMode}
        sliceTilt={prefs.sliceTilt}
        nebulaColorMode={prefs.nebulaColorMode}
        {sliceFrozen}
        getSampleTime={() => renderer?.getPlayheadTime() ?? 0}
        fetchRta={(id, t, sig) => frameCache.getRtaFrame(id, t, !prefs.showSlice, sig)}
        onToggleFollowChannel={() => {
          prefs.meterFollowChannel = !prefs.meterFollowChannel;
        }}
        onSetRangeDb={(r) => {
          prefs.meterRangeDb = r;
        }}
        onToggleSliceViewMode={toggleSliceViewMode}
        onCycleSliceTilt={cycleSliceTilt}
        onToggleNebulaColorMode={toggleNebulaColorMode}
        onToggleSliceFreeze={handleToggleSliceFreeze}
        onSliceContextMenu={(cx, cy) => sliceContextMenu.openAt(cx, cy)}
      />
    </main>

    {#if prefs.showInspector}
      <Inspector
        doc={activeDoc}
        hasDoc={Boolean(activeDoc)}
        docId={activeDoc && !isDemoMode ? activeDoc.docId : null}
        sampleRate={activeDoc?.sampleRate ?? 48000}
        activeWindowSize={activeLodWindowSize}
        {playing}
        colormap={prefs.colormap}
        floorDb={prefs.floorDb}
        ceilingDb={prefs.ceilingDb}
        gamma={prefs.gamma}
        stft={prefs.stft}
        lastStftBase={prefs.lastStftBase}
        {metrics}
        {selectionMetrics}
        {selectionAnalyzing}
        {decodeProgress}
        {clipIdx}
        showOverviewClips={prefs.showOverviewClips}
        collapsedPanels={prefs.collapsedPanels}
        volumePct={prefs.volumePct}
        volumeUnit={prefs.volumeUnit}
        clickAutoPlay={prefs.clickAutoPlay}
        followMode={prefs.followMode}
        followLockRatio={prefs.followLockRatio}
        bandpassSlopeDb={prefs.bandpassSlopeDb}
        {soloBox}
        getSampleTime={() => renderer?.getActiveSampleTime() ?? 0}
        fetchScope={(id, t, sig, bp) => frameCache.getScopeFrame(id, t, sig, bp)}
        onToneChange={handleToneChange}
        onResetTone={() => handleToneChange({ floorDb: -110, ceilingDb: 0, gamma: 1.0 })}
        onStftChange={handleStftChange}
        onSelectChannelMonitor={selectChannelMonitor}
        onToggleOverviewClips={toggleOverviewClips}
        onTogglePanelCollapse={(id) => prefs.togglePanelCollapse(id)}
        onJumpClip={jumpClip}
        onVolumeChange={(pct) => {
          prefs.volumePct = pct;
          if (client.isNativeHost) void client.setVolume(pct / 100).catch(() => {});
        }}
        onTrimVolume={(pct) => {
          prefs.volumePct = pct;
          if (client.isNativeHost) void client.setVolume(pct / 100).catch(() => {});
          const db = pct > 0 ? (20 * Math.log10(pct / 100)).toFixed(1) : "-∞";
          liveMessage = i18n.t("status.floatTrimApplied", { pct, db });
        }}
        onToggleVolumeUnit={() => {
          prefs.volumeUnit = prefs.volumeUnit === "pct" ? "db" : "pct";
        }}
        onToggleClickAutoPlay={() => {
          prefs.clickAutoPlay = !prefs.clickAutoPlay;
        }}
        onSetFollowMode={setFollowMode}
        onSetFollowLockRatio={setFollowLockRatio}
        onSetBandpassSlope={setBandpassSlope}
        onExitSolo={clearLoopAndSolo}
      />
    {/if}
  </div>

  <SliceContextMenu
    bind:this={sliceContextMenu}
    isStereo={isStereoDoc}
    hasSide={hasSideSpectrum}
    hasLR={hasLrSpectrum}
    viewMode={effectiveSliceViewMode}
    liveMode={prefs.sliceLiveMode}
    showEnvelope={prefs.showEnvelope}
    showPeak={prefs.showSlicePeak}
    showAvg={prefs.showSliceAvg}
    showSide={prefs.showSliceSide}
    showLeft={prefs.showSliceLeft}
    showRight={prefs.showSliceRight}
    showPeakPin={prefs.showSlicePeakPin}
    peakPinCount={prefs.slicePeakPinCount}
    nebulaColorMode={prefs.nebulaColorMode}
    nebulaDecay={prefs.nebulaDecay}
    nebulaShowHalo={prefs.nebulaShowHalo}
    onSetViewMode={setSliceViewMode}
    onSetLiveMode={setSliceLiveMode}
    onToggleEnvelope={toggleSliceEnvelope}
    onTogglePeak={() => toggleSliceCurve("showSlicePeak")}
    onToggleAvg={() => toggleSliceCurve("showSliceAvg")}
    onToggleSide={() => toggleSliceCurve("showSliceSide")}
    onToggleLeft={() => toggleSliceCurve("showSliceLeft")}
    onToggleRight={() => toggleSliceCurve("showSliceRight")}
    onTogglePeakPin={toggleSlicePeakPin}
    onSetPeakPinCount={setSlicePeakPinCount}
    onSetNebulaColorMode={setNebulaColorMode}
    onSetNebulaDecay={setNebulaDecay}
    onToggleNebulaShowHalo={toggleNebulaShowHalo}
  />

  <StatusBar
    hasDoc={Boolean(activeDoc)}
    isWaveformMode={mainViewMode !== "spectrogram"}
    {crosshair}
    {liveMessage}
    {diag}
    {computeBackend}
  />
</div>
