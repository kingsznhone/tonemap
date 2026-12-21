<script lang="ts">
  import { onMount } from "svelte";
  import { TonemapClient } from "./bridge/client";
  import { type CollapsedPanels, type PanelSectionId, loadPrefs, savePrefs } from "./bridge/prefs";
  import {
    type AudioDocumentMeta,
    type AudioMetrics,
    type BandpassSlopeDb,
    type ColormapId,
    type ComputeBackendInfo,
    type FrequencyScale,
    type LodInfo,
    type MeterRangeDb,
    type SpectrogramConfig,
    type StereoRtaFrame,
    type StereoScopeFrame,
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
    type OverviewMode,
    type RendererDiagnostics,
    SLICE_TILT_OPTIONS,
    type SelectionBox,
    type SliceLiveMode,
    type SliceRefSlope,
    type SliceTilt,
    SpectrogramRenderer,
  } from "./renderer/spectrogram_renderer";
  import { createDemoDocumentMeta, makeSyntheticDemoTile } from "./renderer/synthetic_demo";
  import ContextMenu from "./ui/ContextMenu.svelte";
  import Inspector from "./ui/Inspector.svelte";
  import LevelMeter from "./ui/LevelMeter.svelte";
  import { createShortcutHandler } from "./ui/shortcuts";
  import SliceContextMenu from "./ui/SliceContextMenu.svelte";
  import SlicePane from "./ui/SlicePane.svelte";
  import StageOverlays from "./ui/StageOverlays.svelte";
  import StatusBar from "./ui/StatusBar.svelte";
  import Toolbar from "./ui/Toolbar.svelte";

  const client = new TonemapClient();

  let glCanvas: HTMLCanvasElement;
  let overlayCanvas: HTMLCanvasElement;
  let dropZoneEl: HTMLDivElement;
  let slicePaneEl = $state<HTMLElement | undefined>(undefined);
  let sliceCanvas = $state<HTMLCanvasElement | undefined>(undefined);
  let overviewCanvas = $state<HTMLCanvasElement | undefined>(undefined);
  let contextMenu: ContextMenu;
  let sliceContextMenu: SliceContextMenu;
  let renderer = $state.raw<SpectrogramRenderer | null>(null);
  let resizeObserver = $state<ResizeObserver | null>(null);

  let activeDoc = $state<AudioDocumentMeta | null>(null);
  let currentLodLevels = $state<LodInfo[]>([]);
  let metrics = $state<AudioMetrics | null>(null);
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
  let sliceLiveMode = $state<SliceLiveMode>(initialPrefs.sliceLiveMode);
  let showOverview = $state(initialPrefs.showOverview);
  let overviewMode = $state<OverviewMode>(initialPrefs.overviewMode);
  let showOverviewClips = $state(initialPrefs.showOverviewClips);
  let sliceTilt = $state<SliceTilt>(initialPrefs.sliceTilt);
  let sliceRefSlope = $state<SliceRefSlope>(initialPrefs.sliceRefSlope);
  let sliceFrozen = $state(false);
  let clipIdx = $state(-1);
  let showSlice = $state(initialPrefs.showSlice);
  let showInspector = $state(initialPrefs.showInspector);
  let collapsedPanels = $state<CollapsedPanels>({ ...initialPrefs.collapsedPanels });
  let volumePct = $state(initialPrefs.volumePct);
  let volumeUnit = $state<VolumeUnit>(initialPrefs.volumeUnit);
  let bandpassSlopeDb = $state<BandpassSlopeDb>(initialPrefs.bandpassSlopeDb);
  let meterFollowChannel = $state(initialPrefs.meterFollowChannel);
  let meterRangeDb = $state<MeterRangeDb>(initialPrefs.meterRangeDb);
  let loopEnabled = $state(initialPrefs.loopEnabled);

  let stft = $state<SpectrogramConfig>({
    streamIndex: 0,
    channelMode: initialPrefs.channelMode,
    transformMode: initialPrefs.transformMode,
    windowSize: 4096,
    zeroPadFactor: initialPrefs.zeroPadFactor,
    adaptiveWindow: initialPrefs.adaptiveWindow,
    adaptiveBias: initialPrefs.adaptiveBias,
    reassigned2d: initialPrefs.reassigned2d,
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
    const sharpen2d = Boolean(stft.reassigned2d);
    if (isWavelet) {
      handleStftChange({ transformMode: lastStftBase, reassigned2d: sharpen2d });
    } else {
      handleStftChange({
        transformMode: sharpen2d ? "reassigned" : "wavelet",
        reassigned2d: sharpen2d,
      });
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
  });

  const activeLodWindowSize = $derived(
    currentLodLevels[diag.targetLod]?.windowSize || currentLodLevels[0]?.windowSize || stft.windowSize,
  );
  const clippedTimes = $derived(metrics?.clippedTimesSec ?? []);
  const isStereoDoc = $derived((activeDoc?.channels ?? 0) >= 2);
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

  // Deduplicate identical per-frame TMR1 RTA/meter fetches shared by LevelMeter & 2D Slice
  let rtaCacheKey = "";
  let rtaCacheMs = 0;
  let rtaCacheHasSpectrum = false;
  let rtaCachePromise: Promise<StereoRtaFrame | null> | null = null;
  function fetchRtaShared(
    id: string,
    tSec: number,
    meterOnly = false,
    signal?: AbortSignal,
  ): Promise<StereoRtaFrame | null> {
    const key = `${id}:${Math.round(tSec * 1000)}`;
    const now = performance.now();
    if (
      rtaCachePromise &&
      rtaCacheKey === key &&
      now - rtaCacheMs < 14 &&
      (meterOnly || rtaCacheHasSpectrum)
    ) {
      return rtaCachePromise;
    }
    const req = client.fetchStereoRta(id, tSec, meterOnly, signal);
    rtaCacheKey = key;
    rtaCacheMs = now;
    rtaCacheHasSpectrum = !meterOnly;
    rtaCachePromise = req;
    return req;
  }

  // Deduplicate identical per-frame TMS1 scope fetches (Vectorscope)
  let scopeCacheKey = "";
  let scopeCacheMs = 0;
  let scopeCachePromise: Promise<StereoScopeFrame | null> | null = null;
  function fetchScopeShared(id: string, tSec: number): Promise<StereoScopeFrame | null> {
    const key = `${id}:${Math.round(tSec * 1000)}`;
    const now = performance.now();
    if (scopeCachePromise && scopeCacheKey === key && now - scopeCacheMs < 14) {
      return scopeCachePromise;
    }
    scopeCacheKey = key;
    scopeCacheMs = now;
    scopeCachePromise = client.fetchStereoScope(id, tSec);
    return scopeCachePromise;
  }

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
      showInspector,
      collapsedPanels: { ...collapsedPanels },
      showEnvelope,
      showSlicePeak,
      showSliceAvg,
      showSliceSide,
      showSliceLeft,
      showSliceRight,
      sliceLiveMode,
      sliceTilt,
      sliceRefSlope,
      volumePct,
      volumeUnit,
      bandpassSlopeDb,
      meterFollowChannel,
      meterRangeDb,
      loopEnabled,
      channelMode: stft.channelMode,
      transformMode: stft.transformMode,
      adaptiveWindow: Boolean(stft.adaptiveWindow),
      adaptiveBias: stft.adaptiveBias ?? "balanced",
      reassigned2d: Boolean(stft.reassigned2d),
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

  async function openPath(filePath: string): Promise<void> {
    if (!filePath) return;
    const reqSeq = ++openReqSeq;
    ++playbackReqSeq;
    window.clearTimeout(configDebounceTimer);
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
      rtaCacheKey = "";
      rtaCachePromise = null;
      scopeCacheKey = "";
      scopeCachePromise = null;

      const meta = await client.openDocument(filePath);
      if (reqSeq !== openReqSeq) {
        void client.closeDocument(meta.docId).catch(() => {});
        return;
      }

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
      });
      const configured = await client.configureSpectrogram(meta.docId, stft);
      if (reqSeq !== openReqSeq) {
        void client.closeDocument(meta.docId).catch(() => {});
        return;
      }
      meta.initialGenerationId = configured.generationId;
      meta.lodLevels = configured.lodLevels;

      activeDoc = meta;
      currentLodLevels = configured.lodLevels;
      metrics = null;
      decodeProgress = 0;
      playing = false;
      soloBox = null;
      pinnedHarmonicHz = null;
      clipIdx = -1;
      renderer?.setDocument(meta);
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
        liveMessage = i18n.t("status.openFailed", { msg: err instanceof Error ? err.message : String(err) });
      }
    }
  }

  function loadDemoSignal(): void {
    ++openReqSeq;
    ++playbackReqSeq;
    window.clearTimeout(configDebounceTimer);
    if (activeDoc && !isDemoMode && client.isNativeHost) {
      void client.closeDocument(activeDoc.docId).catch(() => {});
    }
    rtaCacheKey = "";
    rtaCachePromise = null;
    scopeCacheKey = "";
    scopeCachePromise = null;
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

  function playOrSeek(timeSec?: number): void {
    if (!activeDoc || isDemoMode) return;
    const seq = ++playbackReqSeq;
    const loopRange: [number, number] | null = soloBox ? [soloBox.t0, soloBox.t1] : null;
    // Always invoke playback.play so clicking anywhere after natural EOF reliably resumes audio!
    void client.play(activeDoc.docId, timeSec, loopRange, loopEnabled).then((a) => {
      if (seq !== playbackReqSeq) return;
      playing = a.playing;
      renderer?.setPlaybackAnchor(a);
    });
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
      const seq = ++playbackReqSeq;
      const a = await client.pause(activeDoc.docId);
      if (seq !== playbackReqSeq) return;
      playing = a.playing;
      renderer?.setPlaybackAnchor(a);
    } else {
      playOrSeek(undefined);
    }
  }

  function clearLoopAndSolo(): void {
    if (!activeDoc || !soloBox) return;
    soloBox = null;
    renderer?.setLoopRange(null);
    renderer?.setBandpassRange(null);
    if (!isDemoMode) {
      void client.setBandpass(activeDoc.docId, false, 20, 20000, bandpassSlopeDb);
      if (playing) {
        void client
          .play(activeDoc.docId, undefined, null, loopEnabled)
          .then((a) => renderer?.setPlaybackAnchor(a));
      }
    }
    liveMessage = i18n.t("status.loopCleared");
  }

  function setBandpassSlope(slope: BandpassSlopeDb): void {
    bandpassSlopeDb = slope;
    if (activeDoc && !isDemoMode && soloBox && soloBox.hasFreqBand) {
      void client.setBandpass(activeDoc.docId, true, soloBox.f0, soloBox.f1, slope).catch(() => {});
    }
  }

  function toggleHarmonics(): void {
    showHarmonics = !showHarmonics;
    if (!showHarmonics) pinnedHarmonicHz = null;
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
    if (!showHarmonics) {
      showHarmonics = true;
      renderer.updateParams({ showHarmonics: true });
    }
    const pinned = renderer.togglePinHarmonic(explicitHz);
    pinnedHarmonicHz = pinned;
    liveMessage =
      pinned !== null
        ? i18n.t("status.harmonicPinned", { freq: formatFreqHz(pinned) })
        : i18n.t("status.harmonicUnpinned");
  }

  function clearPinnedHarmonic(): void {
    if (renderer?.clearPinnedHarmonic()) {
      pinnedHarmonicHz = null;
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

  function setSliceLiveMode(mode: SliceLiveMode): void {
    sliceLiveMode = mode;
    renderer?.updateParams({ sliceLiveMode: mode });
  }

  function setSliceTilt(tilt: SliceTilt): void {
    sliceTilt = tilt;
    renderer?.updateParams({ sliceTilt });
  }

  function setSliceRefSlope(refSlope: SliceRefSlope): void {
    sliceRefSlope = refSlope;
    renderer?.updateParams({ sliceRefSlope });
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

  let overviewDragging = false;
  let overviewDownX = 0;
  let overviewMoved = false;

  function handleOverviewPointerDown(ev: PointerEvent): void {
    if (ev.button !== 0 || !renderer || !activeDoc) return;
    overviewDragging = true;
    overviewDownX = ev.clientX;
    overviewMoved = false;
    (ev.currentTarget as HTMLCanvasElement).setPointerCapture(ev.pointerId);
  }

  function handleOverviewPointerMove(ev: PointerEvent): void {
    if (!overviewDragging || !renderer) return;
    if (Math.abs(ev.clientX - overviewDownX) > 3) overviewMoved = true;
    if (overviewMoved && renderer.isTimeZoomed()) {
      renderer.panOverviewToClientX(ev.clientX);
    }
  }

  function handleOverviewPointerUp(ev: PointerEvent): void {
    if (!overviewDragging) return;
    overviewDragging = false;
    const el = ev.currentTarget as HTMLCanvasElement;
    if (el.hasPointerCapture(ev.pointerId)) el.releasePointerCapture(ev.pointerId);
    if (!renderer) return;

    if (!overviewMoved) {
      const hit = renderer.hitTestOverview(ev.clientX);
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
        renderer.panOverviewToClientX(ev.clientX);
      } else {
        playOrSeek(hit.timeSec);
      }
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

  function handleStftChange(patch: Partial<SpectrogramConfig>): void {
    const prevMode = stft.transformMode;
    if (patch.windowSize !== undefined) {
      windowSizeCustomized = true;
    }
    const merged: SpectrogramConfig = { ...stft, ...patch };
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
    configDebounceTimer = window.setTimeout(() => {
      if (!activeDoc) return;
      void client
        .configureSpectrogram(activeDoc.docId, stft)
        .then((res) => {
          currentLodLevels = res.lodLevels;
          renderer?.updateGeneration(res.generationId, res.lodLevels);
          const effectiveSize =
            res.lodLevels[diag.targetLod]?.windowSize || res.lodLevels[0]?.windowSize || stft.windowSize;
          if (stft.transformMode === "wavelet") {
            liveMessage = i18n.t("status.waveletUpdated", {
              q: stft.waveletQ ?? 24,
              bpo: stft.waveletBinsPerOctave ?? 72,
            });
          } else if (stft.transformMode === "multires") {
            liveMessage = i18n.t("status.multiresUpdated", { size: effectiveSize, fn: stft.windowFn });
          } else if (stft.transformMode === "reassigned") {
            liveMessage = i18n.t("status.reassignedUpdated", {
              q: stft.waveletQ ?? 24,
              bpo: stft.waveletBinsPerOctave ?? 72,
            });
          } else {
            liveMessage = i18n.t("status.stftUpdated", { size: effectiveSize, fn: stft.windowFn });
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
          };
        },
        onSeekClick: (tSec) => playOrSeek(tSec),
        onLoopBandSelect: (box) => {
          if (!activeDoc) return;
          const hadSelection = soloBox !== null;
          soloBox = box;
          if (!hadSelection) {
            loopEnabled = true;
            renderer?.setLoopEnabled(true);
          }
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
            if (box.hasFreqBand) {
              void client.setBandpass(activeDoc.docId, true, box.f0, box.f1, bandpassSlopeDb);
            } else {
              void client.setBandpass(activeDoc.docId, false, 20, 20000, bandpassSlopeDb);
            }
            const nextLoop = !hadSelection ? true : loopEnabled;
            void client.play(activeDoc.docId, box.t0, [box.t0, box.t1], nextLoop).then((a) => {
              playing = a.playing;
              renderer?.setPlaybackAnchor(a);
            });
          }
        },
        onContextMenu: (cx, cy, snap) => contextMenu.openAt(cx, cy, snap),
        onViewportTilesChanged: (docId, gen, lod, minTx, maxTx, rtaLod) => {
          if (!isDemoMode) client.notifyActiveViewport(docId, gen, lod, minTx, maxTx, rtaLod);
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
      sliceLiveMode,
      sliceTilt,
      sliceRefSlope,
      overviewMode,
      showOverviewClips,
      channelMode: stft.channelMode,
      stereoPanMode: stft.channelMode === "stereo_pan",
    });
    renderer.setLoopEnabled(loopEnabled);
    renderer.setOverviewCanvas(showOverview ? (overviewCanvas ?? null) : null);
    renderer.setRtaFetcher((id, tSec, signal) =>
      isDemoMode ? Promise.resolve(null) : fetchRtaShared(id, tSec, false, signal),
    );

    if (client.isNativeHost) {
      void client.setChannelMode(stft.channelMode).catch(() => {});
      void client.setVolume(volumePct / 100).catch(() => {});
      void client
        .getComputeInfo()
        .then((info) => {
          computeBackend = info;
        })
        .catch(() => {});
    }

    const unsubs = [
      client.on("file.dropped", ({ paths }) => {
        if (paths[0]) void openPath(paths[0]);
      }),
      client.on("document.progress", ({ docId, decodedRatio }) => {
        if (activeDoc?.docId === docId) decodeProgress = decodedRatio;
      }),
      client.on("document.metrics", (m) => {
        if (activeDoc?.docId !== m.docId) return;
        metrics = m;
        decodeProgress = null;
        renderer?.setMetrics(m);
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
      onOpen: () => void triggerOpenDialog(),
      onExport: () => void handleExportPng(),
      onSetScale: setFrequencyScale,
      onToggleTransformFamily: toggleTransformFamily,
      onSelectChannelMonitor: selectChannelMonitor,
      onPanTime: (fraction) => renderer?.panTimeByFraction(fraction),
      onToggleHarmonics: toggleHarmonics,
      onToggleHarmonicSnap: toggleHarmonicSnap,
      onPinHarmonics: () => pinHarmonic(),
      onZoomTime: (f) => renderer?.zoomTimeBy(f),
      onZoomFreq: (f) => renderer?.zoomFreqBy(f),
      onResetZoom: () => renderer?.resetZoom(),
    });

    window.addEventListener("contextmenu", onContextMenu);
    window.addEventListener("dragenter", onDragEnter);
    window.addEventListener("dragover", onDragOver);
    window.addEventListener("dragleave", onDragLeave);
    window.addEventListener("drop", onDrop);
    window.addEventListener("keydown", onKeyDown);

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
      ro.disconnect();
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
    {freqScale}
    stereoPanMode={stft.channelMode === "stereo_pan"}
    {showHarmonics}
    {harmonicSnap}
    {showGrid}
    showWaveStrip={showOverview}
    {showSlice}
    {showInspector}
    onOpen={triggerOpenDialog}
    onExport={handleExportPng}
    onTogglePlay={togglePlayback}
    onToggleLoop={toggleLoop}
    onSetScale={setFrequencyScale}
    onZoomIn={() => renderer?.zoomTimeBy(0.55)}
    onZoomOut={() => renderer?.zoomTimeBy(1.8)}
    onResetZoom={() => renderer?.resetZoom()}
    onToggleStereoPan={() => {
      if (activeDoc && activeDoc.channels <= 1) return;
      if (stft.channelMode === "stereo_pan") {
        preferStereoPan = false;
        handleStftChange({ channelMode: "mono_mix" });
      } else {
        preferStereoPan = true;
        handleStftChange({ channelMode: "stereo_pan" });
      }
    }}
    onToggleHarmonics={toggleHarmonics}
    onToggleHarmonicSnap={toggleHarmonicSnap}
    onToggleGrid={() => {
      showGrid = !showGrid;
      renderer?.updateParams({ showGrid });
    }}
    onToggleWaveStrip={() => {
      showOverview = !showOverview;
    }}
    onToggleSlice={() => {
      showSlice = !showSlice;
    }}
    onToggleInspector={() => {
      showInspector = !showInspector;
    }}
    onSelectLocale={() => {
      liveMessage = i18n.t("status.langSwitched");
    }}
  />

  <div class="flex min-h-0 min-w-0">
    <main class="flex flex-col flex-1 min-w-0 min-h-0">
      {#if showOverview}
        <div class="flex h-12 bg-[#090c13] border-b border-slate-400/15 shrink-0">
          <div class="relative flex-1 min-w-0 h-full">
            <canvas
              bind:this={overviewCanvas}
              class="block w-full h-full cursor-ew-resize touch-none"
              aria-label="Unified full-song overview strip"
              onpointerdown={handleOverviewPointerDown}
              onpointermove={handleOverviewPointerMove}
              onpointerup={handleOverviewPointerUp}
              ondblclick={() => renderer?.resetZoom()}
            ></canvas>
            <button
              type="button"
              class="absolute left-1.5 top-1/2 -translate-y-1/2 w-13 py-1 px-1 rounded border border-slate-400/25 bg-elevated/90 text-[11px] font-medium text-slate-200 hover:bg-hover hover:text-white cursor-pointer"
              title={i18n.t("wave.mode.tip")}
              onclick={cycleOverviewMode}
            >
              {overviewMode === "all"
                ? i18n.t("wave.mode.all")
                : overviewMode === "wave"
                  ? i18n.t("wave.mode.wave")
                  : overviewMode === "lufs"
                    ? i18n.t("wave.mode.lufs")
                    : i18n.t("wave.mode.spec")}
            </button>
          </div>
          {#if showSlice}
            <div
              class="w-56 shrink-0 flex items-center justify-between gap-1.5 px-2.5 bg-[#0b0e15] border-l border-slate-400/15 text-[11px]"
            >
              {#if clippedTimes.length > 0}
                <span class="text-rose-300 font-mono truncate">
                  {i18n.t("wave.clipJump", {
                    idx: clipIdx >= 0 ? clipIdx + 1 : 1,
                    total: clippedTimes.length,
                  })}
                </span>
                <span class="inline-flex items-center gap-1 shrink-0">
                  <button
                    type="button"
                    class="w-6 h-6 p-0 inline-flex items-center justify-center rounded border border-rose-400/45 bg-rose-500/15 text-rose-200 hover:bg-rose-500/30 cursor-pointer"
                    title={i18n.t("wave.clipPrev")}
                    aria-label={i18n.t("wave.clipPrev")}
                    onclick={() => jumpClip(-1)}
                  >
                    <svg width="12" height="12" viewBox="0 0 16 16" fill="none" aria-hidden="true">
                      <path
                        d="M10.25 3.25L5.5 8l4.75 4.75"
                        stroke="currentColor"
                        stroke-width="1.8"
                        stroke-linecap="round"
                        stroke-linejoin="round"
                      />
                    </svg>
                  </button>
                  <button
                    type="button"
                    class="w-6 h-6 p-0 inline-flex items-center justify-center rounded border border-rose-400/45 bg-rose-500/15 text-rose-200 hover:bg-rose-500/30 cursor-pointer"
                    title={i18n.t("wave.clipNext")}
                    aria-label={i18n.t("wave.clipNext")}
                    onclick={() => jumpClip(1)}
                  >
                    <svg width="12" height="12" viewBox="0 0 16 16" fill="none" aria-hidden="true">
                      <path
                        d="M5.75 3.25L10.5 8l-4.75 4.75"
                        stroke="currentColor"
                        stroke-width="1.8"
                        stroke-linecap="round"
                        stroke-linejoin="round"
                      />
                    </svg>
                  </button>
                </span>
              {:else}
                <span class="text-slate-400 font-mono truncate">{i18n.t("wave.clipNone")}</span>
              {/if}
            </div>
          {/if}
        </div>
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
        />
      </div>

      <!-- Bottom dock row: [1] Horizontal Mono/Stereo Level Meter | [2] 2D Slice Legend & Controls -->
      <div class="flex h-10 bg-[#090c13] border-t border-slate-400/15 shrink-0">
        <LevelMeter
          docId={activeDoc && !isDemoMode ? activeDoc.docId : null}
          channels={activeDoc?.channels ?? 2}
          channelMode={stft.channelMode}
          followChannel={meterFollowChannel}
          rangeDb={meterRangeDb}
          {playing}
          getSampleTime={() => renderer?.getPlayheadTime() ?? 0}
          fetchRta={(id, t, sig) => fetchRtaShared(id, t, !showSlice, sig)}
          onToggleFollowChannel={() => {
            meterFollowChannel = !meterFollowChannel;
          }}
          onSetRangeDb={(r) => {
            meterRangeDb = r;
          }}
        />
        {#if showSlice}
          <div
            role="region"
            aria-label={i18n.t("slice.title")}
            class="w-56 shrink-0 flex items-center justify-between gap-1 px-2 bg-[#0b0e15] border-l border-slate-400/15 text-[11px] text-slate-400"
            oncontextmenu={(ev) => {
              ev.preventDefault();
              ev.stopPropagation();
              sliceContextMenu.openAt(ev.clientX, ev.clientY);
            }}
          >
            <span class="inline-flex items-center gap-1.5 shrink-0">
              {#if isStereoDoc && sliceLiveMode === "lr"}
                <span class="inline-flex items-center gap-0.5" title="L / R">
                  <span class="w-1.5 h-1.5 rounded-full bg-sky-400 inline-block"></span>
                  <span class="w-1.5 h-1.5 rounded-full bg-pink-400 inline-block"></span>
                </span>
              {:else if isStereoDoc && sliceLiveMode === "ms"}
                <span class="inline-flex items-center gap-0.5" title="M / S">
                  <span class="w-1.5 h-1.5 rounded-full bg-emerald-400 inline-block"></span>
                  <span class="w-1.5 h-1.5 rounded-full bg-red-400 inline-block"></span>
                </span>
              {:else}
                <span class="w-1.5 h-1.5 rounded-full bg-slate-50 inline-block" title={i18n.t("slice.live")}
                ></span>
              {/if}
              <span
                class={`w-1.5 h-1.5 rounded-full bg-amber-500 inline-block transition-opacity ${showEnvelope && showSlicePeak ? "" : "opacity-25"}`}
                title={i18n.t("slice.peak")}
              ></span>
              <span
                class={`w-1.5 h-1.5 rounded-full bg-emerald-400 inline-block transition-opacity ${showEnvelope && showSliceAvg ? "" : "opacity-25"}`}
                title={hasSideSpectrum ? "Mid (L+R)" : i18n.t("slice.avg")}
              ></span>
              {#if hasSideSpectrum}
                <span
                  class={`w-1.5 h-1.5 rounded-full bg-red-400 inline-block transition-opacity ${showEnvelope && showSliceSide ? "" : "opacity-25"}`}
                  title={`${i18n.t("slice.side")} (L−R)`}
                ></span>
              {/if}
              {#if hasLrSpectrum && showEnvelope && showSliceLeft}
                <span class="w-1.5 h-1.5 rounded-full bg-sky-400 inline-block" title={i18n.t("slice.left")}
                ></span>
              {/if}
              {#if hasLrSpectrum && showEnvelope && showSliceRight}
                <span class="w-1.5 h-1.5 rounded-full bg-pink-400 inline-block" title={i18n.t("slice.right")}
                ></span>
              {/if}
              <span class="text-slate-300 font-medium">{i18n.t("slice.title")}</span>
            </span>
            <span class="inline-flex items-center gap-1 shrink-0">
              <button
                type="button"
                class={`w-10.5 py-0.5 rounded border text-[10.5px] font-mono text-center cursor-pointer transition-colors ${
                  sliceTilt > 0
                    ? "border-violet-400/60 bg-violet-500/20 text-violet-200"
                    : "border-slate-400/20 bg-elevated text-slate-400 hover:text-slate-100"
                }`}
                title={i18n.t("slice.tilt.tip")}
                onclick={cycleSliceTilt}
              >
                {sliceTilt > 0 ? `+${sliceTilt}` : "0 dB"}
              </button>
              <button
                type="button"
                class={`w-12.5 py-0.5 rounded border text-[10.5px] font-medium text-center truncate cursor-pointer transition-colors disabled:opacity-40 disabled:cursor-not-allowed ${
                  sliceFrozen
                    ? "border-fuchsia-400/70 bg-fuchsia-500/20 text-fuchsia-200"
                    : "border-slate-400/20 bg-elevated text-slate-300 hover:text-white"
                }`}
                disabled={!activeDoc && !sliceFrozen}
                aria-pressed={sliceFrozen}
                title={i18n.t("slice.freeze.tip")}
                onclick={handleToggleSliceFreeze}
              >
                {sliceFrozen ? i18n.t("slice.frozen") : i18n.t("slice.freeze")}
              </button>
            </span>
          </div>
        {/if}
      </div>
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
        {decodeProgress}
        {clipIdx}
        {showOverviewClips}
        {collapsedPanels}
        {volumePct}
        {volumeUnit}
        {bandpassSlopeDb}
        {soloBox}
        getSampleTime={() => renderer?.getActiveSampleTime() ?? 0}
        fetchScope={(id, t) => fetchScopeShared(id, t)}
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
        onToggleVolumeUnit={() => {
          volumeUnit = volumeUnit === "pct" ? "db" : "pct";
        }}
        onSetBandpassSlope={setBandpassSlope}
        onExitSolo={clearLoopAndSolo}
      />
    {/if}
  </div>

  <SliceContextMenu
    bind:this={sliceContextMenu}
    hasDoc={Boolean(activeDoc)}
    isStereo={(activeDoc?.channels ?? 0) >= 2}
    hasSide={Boolean(metrics?.sideSpectrumDb && metrics.sideSpectrumDb.length > 1)}
    hasLR={Boolean(
      metrics?.leftSpectrumDb &&
      metrics.leftSpectrumDb.length > 1 &&
      metrics?.rightSpectrumDb &&
      metrics.rightSpectrumDb.length > 1,
    )}
    liveMode={sliceLiveMode}
    {showEnvelope}
    showPeak={showSlicePeak}
    showAvg={showSliceAvg}
    showSide={showSliceSide}
    showLeft={showSliceLeft}
    showRight={showSliceRight}
    tilt={sliceTilt}
    refSlope={sliceRefSlope}
    frozen={sliceFrozen}
    onSetLiveMode={setSliceLiveMode}
    onToggleEnvelope={toggleSliceEnvelope}
    onTogglePeak={toggleSlicePeak}
    onToggleAvg={toggleSliceAvg}
    onToggleSide={toggleSliceSide}
    onToggleLeft={toggleSliceLeft}
    onToggleRight={toggleSliceRight}
    onSetTilt={setSliceTilt}
    onSetRefSlope={setSliceRefSlope}
    onToggleFreeze={handleToggleSliceFreeze}
  />

  <StatusBar hasDoc={Boolean(activeDoc)} {crosshair} {liveMessage} {diag} {computeBackend} />
</div>
