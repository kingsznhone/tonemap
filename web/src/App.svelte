<script lang="ts">
  import { onMount } from "svelte";
  import { TonemapClient } from "./bridge/client";
  import { SharedFrameCache } from "./bridge/frame_cache";
  import {
    type CollapsedPanels,
    DEFAULT_COLLAPSED_PANELS,
    DEFAULT_PREFS,
    type PanelSectionId,
    loadPrefs,
    savePrefs,
  } from "./bridge/prefs";
  import {
    type AudioDocumentMeta,
    type AudioMetrics,
    type BandpassSlopeDb,
    type ColormapId,
    type ComputeBackendInfo,
    type FrequencyScale,
    type LodInfo,
    type MeterRangeDb,
    type SelectionMetrics,
    type SpectrogramConfig,
    type VolumeUnit,
    clampZeroPadForWindow,
    defaultStftWindowSize,
    formatFreqHz,
    formatTimeSec,
    formatTimestampFull,
  } from "./bridge/protocol";
  import { i18n } from "./i18n/i18n.svelte";
  import {
    type CrosshairReadout,
    type FollowMode,
    type NebulaColorMode,
    type NebulaDecayMode,
    type OverviewMode,
    type RendererDiagnostics,
    SLICE_TILT_OPTIONS,
    type SelectionBox,
    type SliceLiveMode,
    type SlicePeakPinCount,
    type SliceTilt,
    type SliceViewMode,
    SpectrogramRenderer,
  } from "./renderer/spectrogram_renderer";
  import { createDemoDocumentMeta, makeSyntheticDemoTile } from "./renderer/synthetic_demo";
  import BottomDock from "./ui/chrome/BottomDock.svelte";
  import OverviewDock from "./ui/chrome/OverviewDock.svelte";
  import SlicePane from "./ui/chrome/SlicePane.svelte";
  import StageOverlays from "./ui/chrome/StageOverlays.svelte";
  import StatusBar from "./ui/chrome/StatusBar.svelte";
  import Toolbar from "./ui/chrome/Toolbar.svelte";
  import Inspector from "./ui/Inspector.svelte";
  import ContextMenu from "./ui/menus/ContextMenu.svelte";
  import SliceContextMenu from "./ui/menus/SliceContextMenu.svelte";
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
  let soloBox = $state<SelectionBox | null>(null);
  let dragDepth = $state(0);
  let liveMessage = $state("");

  const initialPrefs = loadPrefs();
  let colormap = $state<ColormapId>(initialPrefs.colormap);
  let floorDb = $state(initialPrefs.floorDb);
  let ceilingDb = $state(initialPrefs.ceilingDb);
  let gamma = $state(initialPrefs.gamma);
  let freqScale = $state<FrequencyScale>(initialPrefs.freqScale);
  let showHarmonics = $state(initialPrefs.showHarmonics);
  let harmonicSnap = $state(initialPrefs.harmonicSnap);
  let pinnedHarmonicHz = $state<number | null>(null);
  let showGrid = $state(initialPrefs.showGrid);
  let showEnvelope = $state(initialPrefs.showEnvelope);
  let showSlicePeak = $state(initialPrefs.showSlicePeak);
  let showSliceAvg = $state(initialPrefs.showSliceAvg);
  let showSliceSide = $state(initialPrefs.showSliceSide);
  let showSliceLeft = $state(initialPrefs.showSliceLeft);
  let showSliceRight = $state(initialPrefs.showSliceRight);
  let showSlicePeakPin = $state(initialPrefs.showSlicePeakPin);
  let slicePeakPinCount = $state<SlicePeakPinCount>(initialPrefs.slicePeakPinCount);
  let sliceLiveMode = $state<SliceLiveMode>(initialPrefs.sliceLiveMode);
  let sliceViewMode = $state<SliceViewMode>(initialPrefs.sliceViewMode);
  let nebulaColorMode = $state<NebulaColorMode>(initialPrefs.nebulaColorMode);
  let nebulaDecay = $state<NebulaDecayMode>(initialPrefs.nebulaDecay);
  let nebulaShowHalo = $state(initialPrefs.nebulaShowHalo);
  let showOverview = $state(initialPrefs.showOverview);
  let overviewMode = $state<OverviewMode>(initialPrefs.overviewMode);
  let showOverviewClips = $state(initialPrefs.showOverviewClips);
  let sliceTilt = $state<SliceTilt>(initialPrefs.sliceTilt);
  let sliceFrozen = $state(false);
  let clipIdx = $state(-1);
  let showSlice = $state(initialPrefs.showSlice);
  let showInspector = $state(initialPrefs.showInspector);
  let inspectorAutoHidden = false;
  let lastWindowWidth = typeof window !== "undefined" ? window.innerWidth : 1440;
  const INSPECTOR_AUTO_HIDE_PX = 960;
  let collapsedPanels = $state<CollapsedPanels>({ ...initialPrefs.collapsedPanels });
  let volumePct = $state(initialPrefs.volumePct);
  let volumeUnit = $state<VolumeUnit>(initialPrefs.volumeUnit);
  let clickAutoPlay = $state(initialPrefs.clickAutoPlay);
  let bandpassSlopeDb = $state<BandpassSlopeDb>(initialPrefs.bandpassSlopeDb);
  let meterFollowChannel = $state(initialPrefs.meterFollowChannel);
  let meterRangeDb = $state<MeterRangeDb>(initialPrefs.meterRangeDb);
  let loopEnabled = $state(initialPrefs.loopEnabled);
  let followEnabled = $state(initialPrefs.followEnabled);
  let followMode = $state<FollowMode>(initialPrefs.followMode);
  let followLockRatio = $state(initialPrefs.followLockRatio);
  let smoothAnimations = $state(initialPrefs.smoothAnimations);

  let waveletReassigned2d = $state(initialPrefs.waveletReassigned2d);
  let stftReassigned2d = $state(initialPrefs.stftReassigned2d);
  const initialIsWavelet =
    initialPrefs.transformMode === "wavelet" || initialPrefs.transformMode === "reassigned";

  let stft = $state<SpectrogramConfig>({
    streamIndex: 0,
    channelMode: initialPrefs.channelMode,
    transformMode: initialPrefs.transformMode,
    windowSize: 4096,
    zeroPadFactor: initialPrefs.zeroPadFactor,
    adaptiveWindow: initialPrefs.adaptiveWindow,
    adaptiveBias: initialPrefs.adaptiveBias,
    reassigned2d: initialIsWavelet ? initialPrefs.waveletReassigned2d : initialPrefs.stftReassigned2d,
    windowFn: initialPrefs.windowFn,
    kaiserBeta: initialPrefs.kaiserBeta,
    overlapRatio: initialPrefs.overlapRatio,
    waveletQ: initialPrefs.waveletQ,
    waveletBinsPerOctave: initialPrefs.waveletBinsPerOctave,
    waveletVqtGamma: initialPrefs.waveletVqtGamma,
  });
  let windowSizeCustomized = false;
  let preferStereoPan = $state(initialPrefs.channelMode === "stereo_pan");
  let lastStftBase: "stft" | "multires" = initialPrefs.transformMode === "stft" ? "stft" : "multires";

  $effect(() => {
    if (stft.transformMode === "stft" || stft.transformMode === "multires") {
      lastStftBase = stft.transformMode;
    }
  });

  function toggleTransformFamily(): void {
    const isWavelet = stft.transformMode === "wavelet" || stft.transformMode === "reassigned";
    if (isWavelet) {
      handleStftChange({ transformMode: lastStftBase });
    } else {
      handleStftChange({ transformMode: waveletReassigned2d ? "reassigned" : "wavelet" });
    }
  }

  function selectChannelMonitor(target: "mono_mix" | "left" | "right" | "mid" | "side"): void {
    const isMono = Boolean(activeDoc && activeDoc.channels <= 1);
    if (isMono && target !== "mono_mix") return;
    if (target === "mono_mix") {
      handleStftChange({ channelMode: !isMono && preferStereoPan ? "stereo_pan" : "mono_mix" });
    } else {
      handleStftChange({ channelMode: target });
    }
  }

  function toggleStereoPan(): void {
    if (activeDoc && activeDoc.channels <= 1) return;
    if (stft.channelMode === "stereo_pan") {
      preferStereoPan = false;
      handleStftChange({ channelMode: "mono_mix" });
    } else {
      preferStereoPan = true;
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
    currentLodLevels[diag.targetLod]?.windowSize || currentLodLevels[0]?.windowSize || stft.windowSize,
  );
  const clippedTimes = $derived(metrics?.clippedTimesSec ?? []);
  const isMonoDoc = $derived(Boolean(activeDoc && activeDoc.channels <= 1));
  const isStereoDoc = $derived((activeDoc?.channels ?? 0) >= 2);
  const effectiveSliceViewMode = $derived<SliceViewMode>(isMonoDoc ? "rta" : sliceViewMode);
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
    savePrefs({
      colormap,
      floorDb,
      ceilingDb,
      gamma,
      freqScale,
      showGrid,
      showHarmonics,
      harmonicSnap,
      showOverview,
      overviewMode,
      showOverviewClips,
      showSlice,
      showInspector: showInspector || inspectorAutoHidden,
      collapsedPanels: { ...collapsedPanels },
      showEnvelope,
      showSlicePeak,
      showSliceAvg,
      showSliceSide,
      showSliceLeft,
      showSliceRight,
      showSlicePeakPin,
      slicePeakPinCount,
      sliceLiveMode,
      sliceViewMode,
      nebulaColorMode,
      nebulaDecay,
      nebulaShowHalo,
      sliceTilt,
      volumePct,
      volumeUnit,
      clickAutoPlay,
      bandpassSlopeDb,
      meterFollowChannel,
      meterRangeDb,
      loopEnabled,
      followEnabled,
      followMode,
      followLockRatio,
      smoothAnimations,
      channelMode: stft.channelMode,
      transformMode: stft.transformMode,
      adaptiveWindow: Boolean(stft.adaptiveWindow),
      adaptiveBias: stft.adaptiveBias ?? "balanced",
      waveletReassigned2d,
      stftReassigned2d,
      windowFn: stft.windowFn,
      kaiserBeta: stft.kaiserBeta ?? 8.6,
      zeroPadFactor: stft.zeroPadFactor,
      overlapRatio: stft.overlapRatio,
      waveletQ: stft.waveletQ ?? 24,
      waveletBinsPerOctave: stft.waveletBinsPerOctave ?? 72,
      waveletVqtGamma: stft.waveletVqtGamma ?? 12,
    });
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
    void showSlice;
    void showInspector;
    void showOverview;
    renderer?.setOverviewCanvas(showOverview ? (overviewCanvas ?? null) : null);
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
    const slope = bandpassSlopeDb;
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
    liveMessage = i18n.t("status.opening", { name: filePath.split(/[\\/]/).pop() ?? filePath });
    try {
      const prevDoc = activeDoc;
      if (prevDoc) {
        activeDoc = null;
        playing = false;
        soloBox = null;
        pinnedHarmonicHz = null;
        clipIdx = -1;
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

      const nextWindowSize = windowSizeCustomized ? stft.windowSize : defaultStftWindowSize(meta.sampleRate);
      const nextChannelMode =
        meta.channels <= 1 && stft.channelMode !== "mono_mix" ? "mono_mix" : stft.channelMode;
      stft = {
        ...stft,
        streamIndex: meta.streams[0]?.index ?? 0,
        channelMode: nextChannelMode,
        windowSize: nextWindowSize,
        zeroPadFactor: clampZeroPadForWindow(nextWindowSize, stft.zeroPadFactor),
      };
      renderer?.updateParams({
        channelMode: stft.channelMode,
        stereoPanMode: stft.channelMode === "stereo_pan",
        sliceViewMode: meta.channels <= 1 ? "rta" : sliceViewMode,
      });
      const configured = await client.configureSpectrogram(meta.docId, stft);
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
      if (earlyMetrics) {
        renderer?.setMetrics(earlyMetrics);
      }
      renderer?.setLoopEnabled(loopEnabled);
      if (client.isNativeHost) {
        void client.setBandpass(meta.docId, false, 20, 20000, bandpassSlopeDb).catch(() => {});
        void client.setLoopEnabled(meta.docId, loopEnabled).catch(() => {});
        void client.setChannelMode(stft.channelMode).catch(() => {});
        void client.setVolume(volumePct / 100).catch(() => {});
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

  async function handleExportPng(): Promise<void> {
    if (!activeDoc || !renderer) return;
    const dataUrl = await renderer.exportCompositePng();
    if (!dataUrl) return;
    const base = (activeDoc.filePath.split(/[\\/]/).pop() ?? "spectrogram").replace(/\.[^.]+$/, "");
    if (client.isNativeHost) {
      try {
        const { savedPath } = await client.exportPng(`${base}-tonemap.png`, dataUrl);
        if (savedPath) liveMessage = i18n.t("status.exported", { path: savedPath });
      } catch (err) {
        liveMessage = i18n.t("status.exportFailed", {
          msg: err instanceof Error ? err.message : String(err),
        });
      }
    } else {
      const a = document.createElement("a");
      a.href = dataUrl;
      a.download = `${base}-tonemap.png`;
      a.click();
      liveMessage = i18n.t("status.downloaded");
    }
  }

  async function handleCopyImage(): Promise<void> {
    if (!activeDoc || !renderer) return;
    try {
      const blob = await renderer.exportCompositeBlob();
      if (!blob) throw new Error("Empty image");
      await navigator.clipboard.write([new ClipboardItem({ "image/png": blob })]);
      liveMessage = i18n.t("status.imageCopied");
    } catch {
      liveMessage = i18n.t("status.copyFailed");
    }
  }

  async function handleCopyTimestamp(timeSec: number): Promise<void> {
    const text = formatTimestampFull(timeSec);
    try {
      await navigator.clipboard.writeText(text);
      liveMessage = i18n.t("status.timestampCopied", { time: text });
    } catch {
      liveMessage = i18n.t("status.copyFailed");
    }
  }

  async function handleCopyReadout(r: CrosshairReadout): Promise<void> {
    const dbStr = r.db !== null ? `${r.db.toFixed(1)} dBFS` : "— dBFS";
    const text = `${formatTimeSec(r.timeSec, true)} | ${formatFreqHz(r.freqHz)} (${r.pitch}) | ${dbStr}`;
    try {
      await navigator.clipboard.writeText(text);
      liveMessage = i18n.t("status.readoutCopied");
    } catch {
      liveMessage = i18n.t("status.copyFailed");
    }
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
    void client.play(docId, timeSec, loopRange, loopEnabled).then((a) => {
      if (seq !== playbackReqSeq || activeDoc?.docId !== docId) return;
      playing = a.playing;
      renderer?.setPlaybackAnchor(a);
    });
  }

  function seekOnly(timeSec: number): void {
    if (!activeDoc) return;
    let t = Math.max(0, Math.min(activeDoc.durationSec, timeSec));
    if (soloBox && loopEnabled && (t < soloBox.t0 || t >= soloBox.t1)) {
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
    if (playing || clickAutoPlay) {
      playOrSeek(timeSec);
    } else {
      seekOnly(timeSec);
    }
  }

  function seekByDelta(deltaSec: number): void {
    if (!activeDoc || !renderer) return;
    const cur = renderer.getPlayheadTime();
    let target = cur + deltaSec;
    if (soloBox && loopEnabled && soloBox.t1 > soloBox.t0) {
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
    showOverviewClips = !showOverviewClips;
    renderer?.updateParams({ showOverviewClips });
  }

  function togglePanelCollapse(id: PanelSectionId): void {
    collapsedPanels = { ...collapsedPanels, [id]: !collapsedPanels[id] };
  }

  function toggleLoop(): void {
    loopEnabled = !loopEnabled;
    renderer?.setLoopEnabled(loopEnabled);
    if (activeDoc && !isDemoMode) {
      void client.setLoopEnabled(activeDoc.docId, loopEnabled).catch(() => {});
    }
    liveMessage = i18n.t(loopEnabled ? "status.loopOn" : "status.loopOff");
  }

  async function togglePlayback(): Promise<void> {
    if (!activeDoc || isDemoMode) return;
    if (playing) {
      const docId = activeDoc.docId;
      const seq = ++playbackReqSeq;
      const a = await client.pause(docId);
      if (seq !== playbackReqSeq || activeDoc?.docId !== docId) return;
      playing = a.playing;
      renderer?.setPlaybackAnchor(a);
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
      void client.setBandpass(docId, false, 20, 20000, bandpassSlopeDb).catch(() => {});
      if (playing) {
        const seq = ++playbackReqSeq;
        void client.play(docId, undefined, null, loopEnabled).then((a) => {
          if (seq !== playbackReqSeq || activeDoc?.docId !== docId) return;
          playing = a.playing;
          renderer?.setPlaybackAnchor(a);
        });
      }
    }
    liveMessage = i18n.t("status.loopCleared");
  }

  function setBandpassSlope(slope: BandpassSlopeDb): void {
    bandpassSlopeDb = slope;
    if (activeDoc && !isDemoMode && soloBox && soloBox.hasFreqBand) {
      void client.setBandpass(activeDoc.docId, true, soloBox.f0, soloBox.f1, slope).catch(() => {});
      scheduleSelectionAnalyze(soloBox, true);
    }
  }

  let harmonicsBeforePin: boolean | null = null;

  function syncFollowToRenderer(): void {
    renderer?.setFollowConfig({
      enabled: followEnabled,
      mode: followMode,
      lockRatio: followLockRatio,
    });
  }

  function toggleFollow(): void {
    followEnabled = !followEnabled;
    syncFollowToRenderer();
    liveMessage = followEnabled
      ? i18n.t(followMode === "page" ? "status.followOnPage" : "status.followOnLock")
      : i18n.t("status.followOff");
  }

  function toggleFollowMode(): void {
    followMode = followMode === "lock" ? "page" : "lock";
    if (!followEnabled) {
      followEnabled = true;
    }
    syncFollowToRenderer();
    liveMessage = i18n.t(followMode === "page" ? "status.followOnPage" : "status.followOnLock");
  }

  function setFollowMode(mode: FollowMode): void {
    followMode = mode;
    syncFollowToRenderer();
    if (followEnabled) {
      liveMessage = i18n.t(followMode === "page" ? "status.followOnPage" : "status.followOnLock");
    }
  }

  function setFollowLockRatio(ratio: number): void {
    followLockRatio = Math.min(0.9, Math.max(0.1, ratio));
    syncFollowToRenderer();
  }

  function toggleGrid(): void {
    showGrid = !showGrid;
    renderer?.updateParams({ showGrid });
  }

  function toggleHarmonics(): void {
    showHarmonics = !showHarmonics;
    if (!showHarmonics) {
      pinnedHarmonicHz = null;
      harmonicsBeforePin = null;
    }
    renderer?.updateParams({ showHarmonics });
    liveMessage = i18n.t(showHarmonics ? "status.harmonicsOn" : "status.harmonicsOff");
  }

  function toggleHarmonicSnap(): void {
    harmonicSnap = !harmonicSnap;
    if (harmonicSnap && !showHarmonics) {
      showHarmonics = true;
    }
    renderer?.updateParams({ showHarmonics, harmonicSnap });
    liveMessage = i18n.t(harmonicSnap ? "status.harmonicSnapOn" : "status.harmonicSnapOff");
  }

  function pinHarmonic(explicitHz?: number): void {
    if (!activeDoc || !renderer) return;
    const wasPinned = pinnedHarmonicHz !== null;
    if (!wasPinned) {
      harmonicsBeforePin = showHarmonics;
    }
    if (!showHarmonics) {
      showHarmonics = true;
      renderer.updateParams({ showHarmonics: true });
    }
    const pinned = renderer.togglePinHarmonic(explicitHz);
    pinnedHarmonicHz = pinned;
    if (pinned === null && harmonicsBeforePin !== null) {
      const restore = harmonicsBeforePin;
      harmonicsBeforePin = null;
      if (showHarmonics !== restore) {
        showHarmonics = restore;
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
        if (showHarmonics !== restore) {
          showHarmonics = restore;
          renderer.updateParams({ showHarmonics: restore });
        }
      }
      liveMessage = i18n.t("status.harmonicUnpinned");
    }
  }

  function setFrequencyScale(scale: FrequencyScale): void {
    freqScale = scale;
    renderer?.updateParams({ freqScale: scale });
    const labelKey = scale === "log" ? "scale.log" : scale === "mel" ? "scale.mel" : "scale.linear";
    liveMessage = i18n.t("status.scaleChanged", { scale: i18n.t(labelKey) });
  }

  function syncSliceCurves(): void {
    renderer?.updateParams({
      showEnvelope,
      showSlicePeak,
      showSliceAvg,
      showSliceSide,
      showSliceLeft,
      showSliceRight,
    });
  }

  function toggleSliceEnvelope(): void {
    showEnvelope = !showEnvelope;
    syncSliceCurves();
  }

  function toggleSlicePeak(): void {
    if (!showEnvelope) {
      showEnvelope = true;
      showSlicePeak = true;
    } else {
      showSlicePeak = !showSlicePeak;
    }
    syncSliceCurves();
  }

  function toggleSliceAvg(): void {
    if (!showEnvelope) {
      showEnvelope = true;
      showSliceAvg = true;
    } else {
      showSliceAvg = !showSliceAvg;
    }
    syncSliceCurves();
  }

  function toggleSliceSide(): void {
    if (!showEnvelope) {
      showEnvelope = true;
      showSliceSide = true;
    } else {
      showSliceSide = !showSliceSide;
    }
    syncSliceCurves();
  }

  function toggleSliceLeft(): void {
    if (!showEnvelope) {
      showEnvelope = true;
      showSliceLeft = true;
    } else {
      showSliceLeft = !showSliceLeft;
    }
    syncSliceCurves();
  }

  function toggleSliceRight(): void {
    if (!showEnvelope) {
      showEnvelope = true;
      showSliceRight = true;
    } else {
      showSliceRight = !showSliceRight;
    }
    syncSliceCurves();
  }

  function toggleSlicePeakPin(): void {
    showSlicePeakPin = !showSlicePeakPin;
    renderer?.updateParams({ showSlicePeakPin });
  }

  function setSlicePeakPinCount(count: SlicePeakPinCount): void {
    slicePeakPinCount = count;
    if (!showSlicePeakPin) showSlicePeakPin = true;
    renderer?.updateParams({ showSlicePeakPin: true, slicePeakPinCount: count });
  }

  function setSliceLiveMode(mode: SliceLiveMode): void {
    sliceLiveMode = mode;
    renderer?.updateParams({ sliceLiveMode: mode });
  }

  function setSliceViewMode(mode: SliceViewMode): void {
    if (isMonoDoc && mode === "nebula") return;
    if (sliceViewMode === mode) return;
    sliceViewMode = mode;
    renderer?.updateParams({ sliceViewMode: mode });
    sliceFrozen = renderer?.isSliceFrozen(mode) ?? false;
  }

  function toggleSliceViewMode(): void {
    if (isMonoDoc) return;
    if (!showSlice) {
      showSlice = true;
      setSliceViewMode("nebula");
      return;
    }
    setSliceViewMode(sliceViewMode === "rta" ? "nebula" : "rta");
  }

  function setNebulaColorMode(mode: NebulaColorMode): void {
    if (nebulaColorMode === mode) return;
    nebulaColorMode = mode;
    renderer?.updateParams({ nebulaColorMode: mode });
  }

  function toggleNebulaColorMode(): void {
    setNebulaColorMode(nebulaColorMode === "freq" ? "pan" : "freq");
  }

  function setNebulaDecay(decay: NebulaDecayMode): void {
    nebulaDecay = decay;
    if (!nebulaShowHalo) nebulaShowHalo = true;
    renderer?.updateParams({ nebulaDecay: decay, nebulaShowHalo: true });
  }

  function toggleNebulaShowHalo(): void {
    nebulaShowHalo = !nebulaShowHalo;
    renderer?.updateParams({ nebulaShowHalo });
  }

  function setSliceTilt(tilt: SliceTilt): void {
    sliceTilt = tilt;
    renderer?.updateParams({ sliceTilt });
  }

  function cycleSliceTilt(): void {
    const idx = SLICE_TILT_OPTIONS.indexOf(sliceTilt);
    const next = SLICE_TILT_OPTIONS[(idx + 1) % SLICE_TILT_OPTIONS.length] ?? 0;
    setSliceTilt(next);
  }

  function handleToggleSliceFreeze(): void {
    if (!renderer) return;
    sliceFrozen = renderer.toggleSliceFreeze();
  }

  function cycleOverviewMode(): void {
    overviewMode =
      overviewMode === "all"
        ? "wave"
        : overviewMode === "wave"
          ? "lufs"
          : overviewMode === "lufs"
            ? "spec"
            : "all";
    renderer?.updateParams({ overviewMode });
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
      void client.seek(activeDoc.docId, t).then((a) => renderer?.setPlaybackAnchor(a));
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
        void client.seek(activeDoc.docId, hit.timeSec).then((a) => renderer?.setPlaybackAnchor(a));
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
    if (patch.colormap !== undefined) colormap = patch.colormap;
    if (patch.floorDb !== undefined) floorDb = patch.floorDb;
    if (patch.ceilingDb !== undefined) ceilingDb = patch.ceilingDb;
    if (patch.gamma !== undefined) gamma = patch.gamma;
    renderer?.updateParams(patch);
  }

  function handleResetAllSettings(): void {
    const d = DEFAULT_PREFS;
    colormap = d.colormap;
    floorDb = d.floorDb;
    ceilingDb = d.ceilingDb;
    gamma = d.gamma;
    freqScale = d.freqScale;
    showGrid = d.showGrid;
    showHarmonics = d.showHarmonics;
    harmonicSnap = d.harmonicSnap;
    pinnedHarmonicHz = null;
    harmonicsBeforePin = null;
    renderer?.clearPinnedHarmonic();

    showOverview = d.showOverview;
    overviewMode = d.overviewMode;
    showOverviewClips = d.showOverviewClips;
    showSlice = d.showSlice;
    const narrow = typeof window !== "undefined" && window.innerWidth < INSPECTOR_AUTO_HIDE_PX;
    inspectorAutoHidden = narrow && d.showInspector;
    showInspector = narrow ? false : d.showInspector;
    collapsedPanels = { ...DEFAULT_COLLAPSED_PANELS };

    showEnvelope = d.showEnvelope;
    showSlicePeak = d.showSlicePeak;
    showSliceAvg = d.showSliceAvg;
    showSliceSide = d.showSliceSide;
    showSliceLeft = d.showSliceLeft;
    showSliceRight = d.showSliceRight;
    showSlicePeakPin = d.showSlicePeakPin;
    slicePeakPinCount = d.slicePeakPinCount;
    sliceLiveMode = d.sliceLiveMode;
    sliceViewMode = d.sliceViewMode;
    nebulaColorMode = d.nebulaColorMode;
    nebulaDecay = d.nebulaDecay;
    nebulaShowHalo = d.nebulaShowHalo;
    sliceTilt = d.sliceTilt;

    volumePct = d.volumePct;
    volumeUnit = d.volumeUnit;
    clickAutoPlay = d.clickAutoPlay;
    bandpassSlopeDb = d.bandpassSlopeDb;
    meterFollowChannel = d.meterFollowChannel;
    meterRangeDb = d.meterRangeDb;
    loopEnabled = d.loopEnabled;
    followEnabled = d.followEnabled;
    followMode = d.followMode;
    followLockRatio = d.followLockRatio;
    smoothAnimations = d.smoothAnimations;

    preferStereoPan = false;
    windowSizeCustomized = false;
    waveletReassigned2d = d.waveletReassigned2d;
    stftReassigned2d = d.stftReassigned2d;
    lastStftBase = "multires";

    const nextWindowSize = activeDoc ? defaultStftWindowSize(activeDoc.sampleRate) : 4096;
    const nextStft: SpectrogramConfig = {
      streamIndex: stft.streamIndex,
      channelMode: d.channelMode,
      transformMode: d.transformMode,
      windowSize: nextWindowSize,
      zeroPadFactor: clampZeroPadForWindow(nextWindowSize, d.zeroPadFactor),
      adaptiveWindow: d.adaptiveWindow,
      adaptiveBias: d.adaptiveBias,
      reassigned2d: d.waveletReassigned2d,
      windowFn: d.windowFn,
      kaiserBeta: d.kaiserBeta,
      overlapRatio: d.overlapRatio,
      waveletQ: d.waveletQ,
      waveletBinsPerOctave: d.waveletBinsPerOctave,
      waveletVqtGamma: d.waveletVqtGamma,
    };
    stft = nextStft;

    renderer?.updateParams({
      colormap,
      floorDb,
      ceilingDb,
      gamma,
      freqScale,
      showGrid,
      showHarmonics,
      harmonicSnap,
      showEnvelope,
      showSlicePeak,
      showSliceAvg,
      showSliceSide,
      showSliceLeft,
      showSliceRight,
      showSlicePeakPin,
      slicePeakPinCount,
      sliceLiveMode,
      sliceViewMode: isMonoDoc ? "rta" : sliceViewMode,
      nebulaColorMode,
      nebulaDecay,
      nebulaShowHalo,
      sliceTilt,
      overviewMode,
      showOverviewClips,
      channelMode: nextStft.channelMode,
      stereoPanMode: false,
    });
    renderer?.setLoopEnabled(loopEnabled);
    renderer?.setSmoothAnimations(smoothAnimations);
    syncFollowToRenderer();

    if (client.isNativeHost && !isDemoMode) {
      void client.setVolume(volumePct / 100).catch(() => {});
      void client.setChannelMode(nextStft.channelMode).catch(() => {});
      if (activeDoc) {
        const docId = activeDoc.docId;
        void client.setLoopEnabled(docId, loopEnabled).catch(() => {});
        if (soloBox?.hasFreqBand) {
          void client.setBandpass(docId, true, soloBox.f0, soloBox.f1, bandpassSlopeDb).catch(() => {});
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
    const prevMode = stft.transformMode;
    const prevIsWavelet = prevMode === "wavelet" || prevMode === "reassigned";
    if (patch.windowSize !== undefined) {
      windowSizeCustomized = true;
    }
    const merged: SpectrogramConfig = { ...stft, ...patch };
    const nextIsWavelet = merged.transformMode === "wavelet" || merged.transformMode === "reassigned";
    if (prevIsWavelet !== nextIsWavelet) {
      // Restore each transform family's independent 2D reassignment preference
      if (nextIsWavelet) {
        merged.reassigned2d = waveletReassigned2d;
        merged.transformMode = waveletReassigned2d ? "reassigned" : "wavelet";
      } else {
        merged.reassigned2d = stftReassigned2d;
      }
    } else if (nextIsWavelet) {
      waveletReassigned2d =
        patch.reassigned2d !== undefined
          ? Boolean(patch.reassigned2d)
          : merged.transformMode === "reassigned";
      merged.reassigned2d = waveletReassigned2d;
      merged.transformMode = waveletReassigned2d ? "reassigned" : "wavelet";
    } else if (patch.reassigned2d !== undefined) {
      stftReassigned2d = Boolean(patch.reassigned2d);
    }
    if (!merged.adaptiveWindow) {
      merged.zeroPadFactor = clampZeroPadForWindow(merged.windowSize, merged.zeroPadFactor);
    }
    stft = merged;
    if (patch.channelMode !== undefined) {
      renderer?.updateParams({
        channelMode: stft.channelMode,
        stereoPanMode: stft.channelMode === "stereo_pan",
      });
      if (client.isNativeHost && !isDemoMode) {
        void client.setChannelMode(stft.channelMode).catch(() => {});
      }
    }
    // Auto-switch from Linear to Log when entering Wavelet / Synchrosqueezed mode
    if (
      (patch.transformMode === "wavelet" || patch.transformMode === "reassigned") &&
      prevMode !== patch.transformMode &&
      freqScale === "linear"
    ) {
      freqScale = "log";
      renderer?.updateParams({ freqScale: "log" });
    }
    if (!activeDoc || isDemoMode) return;
    window.clearTimeout(configDebounceTimer);
    const reqDocId = activeDoc.docId;
    const reqCfgSeq = ++configReqSeq;
    const reqStft = { ...stft };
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
          if (showHarmonics && freqHz >= 20) {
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
                void client.setBandpass(docId, true, box.f0, box.f1, bandpassSlopeDb).catch(() => {});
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
              void client.setBandpass(docId, true, box.f0, box.f1, bandpassSlopeDb).catch(() => {});
            } else {
              lastLiveBpF0 = -1;
              lastLiveBpF1 = -1;
              void client.setBandpass(docId, false, 20, 20000, bandpassSlopeDb).catch(() => {});
            }
            if (!isEdit) {
              const seq = ++playbackReqSeq;
              void client.play(docId, box.t0, [box.t0, box.t1], loopEnabled).then((a) => {
                if (seq !== playbackReqSeq || activeDoc?.docId !== docId) return;
                playing = a.playing;
                renderer?.setPlaybackAnchor(a);
              });
            } else if (playing) {
              // Editing an active selection while playing: update loop bounds atomically via
              // setSelectionRange so releasing inside the active selection never triggers a
              // re-anchor/filter-reset click, while still jumping to t0 if dragged outside.
              const seq = ++playbackReqSeq;
              void client.setSelectionRange(docId, box.t0, box.t1).then((a) => {
                if (seq !== playbackReqSeq || activeDoc?.docId !== docId) return;
                playing = a.playing;
                renderer?.setPlaybackAnchor(a);
              });
            }
          }
        },
        onContextMenu: (cx, cy, snap) => contextMenu.openAt(cx, cy, snap),
        onViewportTilesChanged: (docId, gen, lod, minTx, maxTx, rtaLod) => {
          if (!isDemoMode) client.notifyActiveViewport(docId, gen, lod, minTx, maxTx, rtaLod);
        },
        onPlaybackRtaFrame: (docId, frame) => {
          bottomDock?.pushPlaybackRtaFrame(docId, frame);
        },
        onFollowYield: () => {
          if (!followEnabled) return;
          followEnabled = false;
          liveMessage = i18n.t("status.followOff");
        },
      },
    );
    renderer.updateParams({
      colormap,
      floorDb,
      ceilingDb,
      gamma,
      freqScale,
      showGrid,
      showHarmonics,
      harmonicSnap,
      showEnvelope,
      showSlicePeak,
      showSliceAvg,
      showSliceSide,
      showSliceLeft,
      showSliceRight,
      showSlicePeakPin,
      slicePeakPinCount,
      showSliceCorrStrip: true,
      showSliceSelAvg: true,
      sliceLiveMode,
      sliceViewMode: effectiveSliceViewMode,
      nebulaColorMode,
      nebulaDecay,
      nebulaShowHalo,
      sliceTilt,
      overviewMode,
      showOverviewClips,
      channelMode: stft.channelMode,
      stereoPanMode: stft.channelMode === "stereo_pan",
    });
    renderer.setLoopEnabled(loopEnabled);
    renderer.setSmoothAnimations(smoothAnimations);
    syncFollowToRenderer();
    renderer.setOverviewCanvas(showOverview ? (overviewCanvas ?? null) : null);
    renderer.setRtaFetcher((id, tSec, signal) =>
      isDemoMode ? Promise.resolve(null) : frameCache.getRtaFrame(id, tSec, false, signal),
    );

    if (client.isNativeHost) {
      void client.setChannelMode(stft.channelMode).catch(() => {});
      void client.setVolume(volumePct / 100).catch(() => {});
      void client
        .getComputeInfo()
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
      onToggleWaveStrip: () => {
        showOverview = !showOverview;
      },
      onToggleSlice: () => {
        showSlice = !showSlice;
      },
      onToggleInspector: () => {
        inspectorAutoHidden = false;
        showInspector = !showInspector;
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
        if (showInspector) {
          inspectorAutoHidden = true;
          showInspector = false;
        }
      } else if (w >= INSPECTOR_AUTO_HIDE_PX && lastWindowWidth < INSPECTOR_AUTO_HIDE_PX) {
        if (inspectorAutoHidden) {
          inspectorAutoHidden = false;
          showInspector = true;
        }
      }
      lastWindowWidth = w;
    };
    if (window.innerWidth < INSPECTOR_AUTO_HIDE_PX && showInspector) {
      inspectorAutoHidden = true;
      showInspector = false;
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

    window.addEventListener("contextmenu", onContextMenu);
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
      window.clearTimeout(selectionAnalyzeTimer);
      frameCache.clear();
      renderer?.destroy();
      renderer = null;
    };
  });
</script>

<div class="grid grid-rows-[48px_1fr_30px] h-screen w-screen">
  <Toolbar
    doc={activeDoc}
    {playing}
    {loopEnabled}
    {followEnabled}
    {followMode}
    {freqScale}
    stereoPanMode={stft.channelMode === "stereo_pan"}
    {showHarmonics}
    {harmonicSnap}
    harmonicPinned={pinnedHarmonicHz !== null}
    {showGrid}
    showWaveStrip={showOverview}
    {showSlice}
    {showInspector}
    {smoothAnimations}
    {computeBackend}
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
    onToggleStereoPan={toggleStereoPan}
    onToggleHarmonics={toggleHarmonics}
    onToggleHarmonicSnap={toggleHarmonicSnap}
    onToggleGrid={toggleGrid}
    onToggleWaveStrip={() => {
      showOverview = !showOverview;
    }}
    onToggleSlice={() => {
      showSlice = !showSlice;
    }}
    onToggleInspector={() => {
      inspectorAutoHidden = false;
      showInspector = !showInspector;
    }}
    onToggleSmoothAnimations={() => {
      smoothAnimations = !smoothAnimations;
      renderer?.setSmoothAnimations(smoothAnimations);
    }}
    onResetAllSettings={handleResetAllSettings}
    onSelectLocale={() => {
      liveMessage = i18n.t("status.langSwitched");
    }}
  />

  <div class="flex min-h-0 min-w-0">
    <main class="flex flex-col flex-1 min-w-0 min-h-0">
      {#if showOverview}
        <OverviewDock
          hasDoc={Boolean(activeDoc)}
          {overviewMode}
          {showSlice}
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
            onPlayFrom={(tSec) => playOrSeek(tSec)}
            onCopyTimestamp={handleCopyTimestamp}
            onCopyReadout={handleCopyReadout}
            onPinHarmonic={(hz) => pinHarmonic(hz)}
            onClearPinnedHarmonic={clearPinnedHarmonic}
            onZoomToSelection={() => renderer?.zoomToSelection()}
            onExitSolo={clearLoopAndSolo}
            onExportPng={handleExportPng}
            onCopyImage={handleCopyImage}
            onFitView={() => renderer?.resetZoom()}
          />
        </div>

        <SlicePane
          visible={showSlice}
          bind:paneEl={slicePaneEl}
          bind:canvasEl={sliceCanvas}
          onContextMenu={(cx, cy) => sliceContextMenu.openAt(cx, cy)}
          onPointerMove={(x, y) => renderer?.setSliceHover(x, y)}
          onPointerLeave={() => renderer?.clearSliceHover()}
          onFreqWheel={(cy, dy) => renderer?.zoomFreqAtClientY(cy, dy)}
          onFreqPanStart={() => renderer?.beginSliceFreqPan()}
          onFreqPanDrag={(dy) => renderer?.dragSliceFreqPan(dy)}
          onBandpassHitTest={(cy) => renderer?.hitTestSliceBandpass(cy) ?? "none"}
          onBandpassStart={(cy, action) => renderer?.beginSliceBandpass(cy, action)}
          onBandpassDrag={(cy) => renderer?.previewSliceBandpass(cy)}
          onBandpassCommit={(cy) => renderer?.commitSliceBandpass(cy)}
          onBandpassCancel={() => renderer?.cancelSliceBandpass()}
          onResetFreqZoom={() => renderer?.resetFreqZoom()}
        />
      </div>

      <BottomDock
        bind:this={bottomDock}
        hasDoc={Boolean(activeDoc)}
        docId={activeDoc && !isDemoMode ? activeDoc.docId : null}
        channels={activeDoc?.channels ?? 2}
        channelMode={stft.channelMode}
        followChannel={meterFollowChannel}
        rangeDb={meterRangeDb}
        {playing}
        {showSlice}
        sliceViewMode={effectiveSliceViewMode}
        {sliceTilt}
        {nebulaColorMode}
        {sliceFrozen}
        getSampleTime={() => renderer?.getPlayheadTime() ?? 0}
        fetchRta={(id, t, sig) => frameCache.getRtaFrame(id, t, !showSlice, sig)}
        onToggleFollowChannel={() => {
          meterFollowChannel = !meterFollowChannel;
        }}
        onSetRangeDb={(r) => {
          meterRangeDb = r;
        }}
        onToggleSliceViewMode={toggleSliceViewMode}
        onCycleSliceTilt={cycleSliceTilt}
        onToggleNebulaColorMode={toggleNebulaColorMode}
        onToggleSliceFreeze={handleToggleSliceFreeze}
        onSliceContextMenu={(cx, cy) => sliceContextMenu.openAt(cx, cy)}
      />
    </main>

    {#if showInspector}
      <Inspector
        doc={activeDoc}
        hasDoc={Boolean(activeDoc)}
        docId={activeDoc && !isDemoMode ? activeDoc.docId : null}
        sampleRate={activeDoc?.sampleRate ?? 48000}
        activeWindowSize={activeLodWindowSize}
        {playing}
        {colormap}
        {floorDb}
        {ceilingDb}
        {gamma}
        {stft}
        {metrics}
        {selectionMetrics}
        {selectionAnalyzing}
        {decodeProgress}
        {clipIdx}
        {showOverviewClips}
        {collapsedPanels}
        {volumePct}
        {volumeUnit}
        {clickAutoPlay}
        {followMode}
        {followLockRatio}
        {bandpassSlopeDb}
        {soloBox}
        getSampleTime={() => renderer?.getActiveSampleTime() ?? 0}
        fetchScope={(id, t, sig, bp) => frameCache.getScopeFrame(id, t, sig, bp)}
        onToneChange={handleToneChange}
        onResetTone={() => handleToneChange({ floorDb: -110, ceilingDb: 0, gamma: 1.0 })}
        onStftChange={handleStftChange}
        onSelectChannelMonitor={selectChannelMonitor}
        onToggleOverviewClips={toggleOverviewClips}
        onTogglePanelCollapse={togglePanelCollapse}
        onJumpClip={jumpClip}
        onVolumeChange={(pct) => {
          volumePct = pct;
          if (client.isNativeHost) void client.setVolume(pct / 100);
        }}
        onTrimVolume={(pct) => {
          volumePct = pct;
          if (client.isNativeHost) void client.setVolume(pct / 100);
          const db = pct > 0 ? (20 * Math.log10(pct / 100)).toFixed(1) : "-∞";
          liveMessage = i18n.t("status.floatTrimApplied", { pct, db });
        }}
        onToggleVolumeUnit={() => {
          volumeUnit = volumeUnit === "pct" ? "db" : "pct";
        }}
        onToggleClickAutoPlay={() => {
          clickAutoPlay = !clickAutoPlay;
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
    isStereo={(activeDoc?.channels ?? 0) >= 2}
    hasSide={Boolean(metrics?.sideSpectrumDb && metrics.sideSpectrumDb.length > 1)}
    hasLR={Boolean(
      metrics?.leftSpectrumDb &&
      metrics.leftSpectrumDb.length > 1 &&
      metrics?.rightSpectrumDb &&
      metrics.rightSpectrumDb.length > 1,
    )}
    viewMode={effectiveSliceViewMode}
    liveMode={sliceLiveMode}
    {showEnvelope}
    showPeak={showSlicePeak}
    showAvg={showSliceAvg}
    showSide={showSliceSide}
    showLeft={showSliceLeft}
    showRight={showSliceRight}
    showPeakPin={showSlicePeakPin}
    peakPinCount={slicePeakPinCount}
    {nebulaColorMode}
    {nebulaDecay}
    {nebulaShowHalo}
    onSetViewMode={setSliceViewMode}
    onSetLiveMode={setSliceLiveMode}
    onToggleEnvelope={toggleSliceEnvelope}
    onTogglePeak={toggleSlicePeak}
    onToggleAvg={toggleSliceAvg}
    onToggleSide={toggleSliceSide}
    onToggleLeft={toggleSliceLeft}
    onToggleRight={toggleSliceRight}
    onTogglePeakPin={toggleSlicePeakPin}
    onSetPeakPinCount={setSlicePeakPinCount}
    onSetNebulaColorMode={setNebulaColorMode}
    onSetNebulaDecay={setNebulaDecay}
    onToggleNebulaShowHalo={toggleNebulaShowHalo}
  />

  <StatusBar hasDoc={Boolean(activeDoc)} {crosshair} {liveMessage} {diag} {computeBackend} />
</div>
