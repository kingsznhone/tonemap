<script lang="ts">
  import { onMount } from "svelte";
  import { TonemapClient } from "./bridge/client";
  import {
    type AudioDocumentMeta,
    type AudioMetrics,
    type ColormapId,
    type FrequencyScale,
    type SpectrogramConfig,
    formatFreqHz,
    formatTimeSec,
  } from "./bridge/protocol";
  import { i18n } from "./i18n/i18n.svelte";
  import {
    type CrosshairReadout,
    type RendererDiagnostics,
    type SelectionBox,
    SpectrogramRenderer,
  } from "./renderer/spectrogram_renderer";
  import { createDemoDocumentMeta, makeSyntheticDemoTile } from "./renderer/synthetic_demo";
  import ContextMenu from "./ui/ContextMenu.svelte";
  import Inspector from "./ui/Inspector.svelte";
  import { createShortcutHandler } from "./ui/shortcuts";
  import SlicePane from "./ui/SlicePane.svelte";
  import StageOverlays from "./ui/StageOverlays.svelte";
  import StatusBar from "./ui/StatusBar.svelte";
  import Toolbar from "./ui/Toolbar.svelte";

  const client = new TonemapClient();

  let glCanvas: HTMLCanvasElement;
  let overlayCanvas: HTMLCanvasElement;
  let minimapCanvas: HTMLCanvasElement;
  let dropZoneEl: HTMLDivElement;
  let slicePaneEl = $state<HTMLElement | undefined>(undefined);
  let sliceCanvas = $state<HTMLCanvasElement | undefined>(undefined);
  let contextMenu: ContextMenu;
  let renderer: SpectrogramRenderer | null = null;

  let activeDoc = $state<AudioDocumentMeta | null>(null);
  let metrics = $state<AudioMetrics | null>(null);
  let decodeProgress = $state<number | null>(null);
  let playing = $state(false);
  let isDemoMode = $state(false);
  let soloBox = $state<SelectionBox | null>(null);
  let dragDepth = $state(0);
  let liveMessage = $state("");

  let colormap = $state<ColormapId>("inferno");
  let floorDb = $state(-110);
  let ceilingDb = $state(0);
  let gamma = $state(1.0);
  let freqScale = $state<FrequencyScale>("mel");
  let showHarmonics = $state(false);
  let showGrid = $state(true);
  let showEnvelope = $state(true);
  let showSlice = $state(true);
  let showInspector = $state(true);
  let volumePct = $state(100);

  let stft = $state<SpectrogramConfig>({
    streamIndex: 0,
    channelMode: "mono_mix",
    transformMode: "reassigned",
    windowSize: 2048,
    zeroPadFactor: 1,
    windowFn: "hann",
    kaiserBeta: 8.6,
    overlapRatio: 0.75,
    waveletQ: 24,
    waveletBinsPerOctave: 48,
  });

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

  let configDebounceTimer = 0;

  // Automatically sync native OS window title via document.title
  $effect(() => {
    if (!activeDoc) {
      document.title = i18n.t("app.title");
    } else {
      const name = activeDoc.filePath.split(/[\\/]/).pop() ?? activeDoc.filePath;
      document.title = `${name} — Tonemap`;
    }
  });

  // Resize canvases cleanly when toggling side panes
  $effect(() => {
    void showSlice;
    void showInspector;
    queueMicrotask(() => renderer?.resize());
  });

  async function openPath(filePath: string): Promise<void> {
    if (!filePath) return;
    isDemoMode = false;
    liveMessage = i18n.t("status.opening", { name: filePath.split(/[\\/]/).pop() ?? filePath });
    try {
      if (activeDoc) await client.closeDocument(activeDoc.docId).catch(() => {});
      const meta = await client.openDocument(filePath);
      stft = { ...stft, streamIndex: meta.streams[0]?.index ?? 0 };
      const configured = await client.configureSpectrogram(meta.docId, stft);
      meta.initialGenerationId = configured.generationId;
      meta.lodLevels = configured.lodLevels;

      activeDoc = meta;
      metrics = null;
      decodeProgress = 0;
      playing = false;
      soloBox = null;
      renderer?.setDocument(meta);
      liveMessage = i18n.t("status.loaded", { name: meta.filePath.split(/[\\/]/).pop() ?? meta.filePath });
    } catch (err) {
      liveMessage = i18n.t("status.openFailed", { msg: err instanceof Error ? err.message : String(err) });
    }
  }

  function loadDemoSignal(): void {
    isDemoMode = true;
    const demoMeta = createDemoDocumentMeta();
    activeDoc = demoMeta;
    metrics = null;
    decodeProgress = null;
    soloBox = null;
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
        liveMessage = i18n.t("status.exportFailed", { msg: err instanceof Error ? err.message : String(err) });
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

  function playOrSeek(timeSec?: number): void {
    if (!activeDoc || isDemoMode) return;
    const loopRange: [number, number] | null = soloBox ? [soloBox.t0, soloBox.t1] : null;
    if (timeSec !== undefined && playing) {
      void client.seek(activeDoc.docId, timeSec).then((a) => renderer?.setPlaybackAnchor(a));
    } else {
      void client.play(activeDoc.docId, timeSec, loopRange).then((a) => {
        playing = a.playing;
        renderer?.setPlaybackAnchor(a);
      });
    }
  }

  async function togglePlayback(): Promise<void> {
    if (!activeDoc || isDemoMode) return;
    if (playing) {
      const a = await client.pause(activeDoc.docId);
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
      void client.setBandpass(activeDoc.docId, false, 20, 20000);
      if (playing) {
        void client.play(activeDoc.docId, undefined, null).then((a) => renderer?.setPlaybackAnchor(a));
      }
    }
    liveMessage = i18n.t("status.loopCleared");
  }

  function setFrequencyScale(scale: FrequencyScale): void {
    freqScale = scale;
    renderer?.updateParams({ freqScale: scale });
    const labelKey = scale === "log" ? "scale.log" : scale === "mel" ? "scale.mel" : "scale.linear";
    liveMessage = i18n.t("status.scaleChanged", { scale: i18n.t(labelKey) });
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
    stft = { ...stft, ...patch };
    if (patch.channelMode !== undefined) {
      renderer?.updateParams({ stereoPanMode: stft.channelMode === "stereo_pan" });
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
          renderer?.updateGeneration(res.generationId, res.lodLevels);
          if (stft.transformMode === "wavelet") {
            liveMessage = i18n.t("status.waveletUpdated", {
              q: stft.waveletQ ?? 24,
              bpo: stft.waveletBinsPerOctave ?? 48,
            });
          } else if (stft.transformMode === "multires") {
            liveMessage = i18n.t("status.multiresUpdated", { fn: stft.windowFn });
          } else if (stft.transformMode === "reassigned") {
            liveMessage = i18n.t("status.reassignedUpdated", {
              q: stft.waveletQ ?? 24,
              bpo: stft.waveletBinsPerOctave ?? 48,
            });
          } else {
            liveMessage = i18n.t("status.stftUpdated", { size: stft.windowSize, fn: stft.windowFn });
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
      minimapCanvas,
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
          soloBox = box;
          liveMessage = i18n.t("status.bandpassAnnounce", {
            f0: formatFreqHz(box.f0),
            f1: formatFreqHz(box.f1),
          });
          if (!isDemoMode) {
            void client.setBandpass(activeDoc.docId, true, box.f0, box.f1);
            void client.play(activeDoc.docId, box.t0, [box.t0, box.t1]).then((a) => {
              playing = a.playing;
              renderer?.setPlaybackAnchor(a);
            });
          }
        },
        onContextMenu: (cx, cy, snap) => contextMenu.openAt(cx, cy, snap),
      },
    );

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
        return false;
      },
      onTogglePlay: () => void togglePlayback(),
      onOpen: () => void triggerOpenDialog(),
      onExport: () => void handleExportPng(),
      onSetScale: setFrequencyScale,
      onSetTransformMode: (mode) => handleStftChange({ transformMode: mode }),
      onToggleHarmonics: () => {
        showHarmonics = !showHarmonics;
        renderer?.updateParams({ showHarmonics });
        liveMessage = i18n.t(showHarmonics ? "status.harmonicsOn" : "status.harmonicsOff");
      },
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
    ro.observe(minimapCanvas);

    return () => {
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
    hasSolo={Boolean(soloBox)}
    {freqScale}
    stereoPanMode={stft.channelMode === "stereo_pan"}
    {showHarmonics}
    {showGrid}
    {showEnvelope}
    {showSlice}
    {showInspector}
    onOpen={triggerOpenDialog}
    onExport={handleExportPng}
    onTogglePlay={togglePlayback}
    onClearSolo={clearLoopAndSolo}
    onSetScale={setFrequencyScale}
    onZoomIn={() => renderer?.zoomTimeBy(0.55)}
    onZoomOut={() => renderer?.zoomTimeBy(1.8)}
    onResetZoom={() => renderer?.resetZoom()}
    onToggleStereoPan={() =>
      handleStftChange({ channelMode: stft.channelMode === "stereo_pan" ? "mono_mix" : "stereo_pan" })}
    onToggleHarmonics={() => {
      showHarmonics = !showHarmonics;
      renderer?.updateParams({ showHarmonics });
      liveMessage = i18n.t(showHarmonics ? "status.harmonicsOn" : "status.harmonicsOff");
    }}
    onToggleGrid={() => { showGrid = !showGrid; renderer?.updateParams({ showGrid }); }}
    onToggleEnvelope={() => { showEnvelope = !showEnvelope; renderer?.updateParams({ showEnvelope }); }}
    onToggleSlice={() => { showSlice = !showSlice; }}
    onToggleInspector={() => { showInspector = !showInspector; }}
    onToggleLocale={() => { i18n.toggle(); liveMessage = i18n.t("status.langSwitched"); }}
  />

  <div class="flex min-h-0 min-w-0">
    <main class="flex flex-col flex-1 min-w-0 min-h-0">
      <div class="h-9 bg-[#080a10] border-b border-slate-400/15 shrink-0">
        <canvas
          bind:this={minimapCanvas}
          class="block w-full h-full cursor-ew-resize"
          aria-label="Overview spectrogram minimap"
        ></canvas>
      </div>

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
            onPlayFrom={(tSec) => playOrSeek(tSec)}
            onCopyReadout={handleCopyReadout}
            onExitSolo={clearLoopAndSolo}
            onExportPng={handleExportPng}
            onCopyImage={handleCopyImage}
            onFitView={() => renderer?.resetZoom()}
          />
        </div>

        <SlicePane visible={showSlice} bind:paneEl={slicePaneEl} bind:canvasEl={sliceCanvas} />
      </div>
    </main>

    {#if showInspector}
      <Inspector
        hasDoc={Boolean(activeDoc)}
        docId={activeDoc && !isDemoMode ? activeDoc.docId : null}
        {playing}
        {colormap}
        {floorDb}
        {ceilingDb}
        {gamma}
        {stft}
        {metrics}
        {decodeProgress}
        {volumePct}
        {soloBox}
        getSampleTime={() => renderer?.getActiveSampleTime() ?? 0}
        fetchScope={(id, t, sig) => client.fetchStereoScope(id, t, sig)}
        onToneChange={handleToneChange}
        onResetTone={() => handleToneChange({ floorDb: -110, ceilingDb: 0, gamma: 1.0 })}
        onStftChange={handleStftChange}
        onVolumeChange={(pct) => { volumePct = pct; if (client.isNativeHost) void client.setVolume(pct / 100); }}
        onExitSolo={clearLoopAndSolo}
      />
    {/if}
  </div>

  <StatusBar hasDoc={Boolean(activeDoc)} {crosshair} {liveMessage} {diag} />
</div>
