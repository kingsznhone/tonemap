import { type LodInfo, type ParsedTile, type TileFreqAxis, decodeQuantizedDb } from "../bridge/protocol";

export interface TileAxisMeta {
  freqAxis: TileFreqAxis;
  freqMinHz: number;
  freqMaxHz: number;
}

export interface GpuTile {
  key: string;
  docId: string;
  generationId: number;
  lod: number;
  tileX: number;
  width: number;
  /** Full CPU frequency bin count (for quantizedDb lookup). */
  height: number;
  /** Uploaded GPU texture height (clamped to GL_MAX_TEXTURE_SIZE). */
  texHeight: number;
  startSec: number;
  stepSec: number;
  endSec: number;
  freqAxis: TileFreqAxis;
  freqMinHz: number;
  freqMaxHz: number;
  isStereo: boolean;
  texture: WebGLTexture;
  quantizedDb: Uint16Array;
  stereoPan?: Uint8Array;
  /** Estimated GPU texture bytes (RG8 / RGBA8). */
  vramBytes: number;
  /** Retained CPU JS typed-array bytes (quantizedDb + stereoPan). */
  cpuBytes: number;
  /** Combined GPU + CPU bytes accounted against the LRU tile budget. */
  byteSize: number;
  lastUsedFrame: number;
}

export type TileFetcher = (
  docId: string,
  generationId: number,
  lod: number,
  tileX: number,
  signal: AbortSignal,
) => Promise<ParsedTile | null>;

function hzToMel(hz: number): number {
  return 2595.0 * Math.log10(1.0 + Math.max(0, hz) / 700.0);
}

const DEFAULT_MAX_GPU_CACHE_BYTES = 512 * 1024 * 1024; // 512 MB default (tightened on hardware Vulkan GPUs)
// Bound concurrent native tile fetches so rapid panning drops stale tiles in JS before
// saturating the C++ WorkerPool with off-screen work.
const MAX_CONCURRENT_FETCHES = 6;

interface PendingTile {
  lod: number;
  tileX: number;
  priority: number; // lower = higher priority
}

export type ViewportTilesNotifier = (
  docId: string,
  generationId: number,
  lod: number,
  minTx: number,
  maxTx: number,
  rtaLod: number,
) => void;

export class TileManager {
  private readonly gl: WebGL2RenderingContext;
  private readonly maxTextureSize: number;
  private readonly fetcher: TileFetcher;
  private readonly onTileReady: (lod: number) => void;
  private readonly onViewportTilesChanged?: ViewportTilesNotifier;

  private readonly cache = new Map<string, GpuTile>();
  /** Previous-generation tiles of the same document retained as a seamless backdrop until new tiles cover the viewport. */
  private readonly staleTiles = new Map<string, GpuTile>();
  private readonly inflight = new Map<string, AbortController>();
  private readonly pending = new Map<string, PendingTile>();
  private readonly playheadKeys = new Set<string>();
  private readonly visibleKeys = new Set<string>();
  private maxCacheBytes = DEFAULT_MAX_GPU_CACHE_BYTES;
  private cacheBytes = 0;
  private vramCacheBytes = 0;
  private staleBytes = 0;
  private staleVramBytes = 0;
  private frameCounter = 0;

  private docId = "";
  private generationId = 0;
  private lodLevels: LodInfo[] = [];
  private activeLod = -1;
  private lastViewportSig = "";

  constructor(
    gl: WebGL2RenderingContext,
    fetcher: TileFetcher,
    onTileReady: (lod: number) => void,
    onViewportTilesChanged?: ViewportTilesNotifier,
  ) {
    this.gl = gl;
    this.maxTextureSize = Math.max(2048, Number(gl.getParameter(gl.MAX_TEXTURE_SIZE)) || 8192);
    this.fetcher = fetcher;
    this.onTileReady = onTileReady;
    this.onViewportTilesChanged = onViewportTilesChanged;
  }

  setDocument(docId: string, generationId: number, lodLevels: LodInfo[]): void {
    if (this.docId !== docId) {
      this.clearAll();
    } else if (this.generationId !== generationId) {
      // Same document, new generation (channel/algorithm/window switch):
      // Keep the previous generation's WebGL textures as a seamless backdrop so the
      // spectrogram never flashes black while new tiles are computing.
      this.abortAllInflight();
      this.playheadKeys.clear();
      this.visibleKeys.clear();
      this.activeLod = -1;
      this.lastViewportSig = "";
      if (this.cache.size > 0) {
        this.clearStaleTiles();
        for (const [k, tile] of this.cache.entries()) {
          this.staleTiles.set(k, tile);
        }
        this.staleBytes = this.cacheBytes;
        this.staleVramBytes = this.vramCacheBytes;
        this.cache.clear();
        this.cacheBytes = 0;
        this.vramCacheBytes = 0;
      }
    }
    this.docId = docId;
    this.generationId = generationId;
    this.lodLevels = lodLevels;
  }

  private clearStaleTiles(): void {
    if (this.staleTiles.size === 0) return;
    for (const tile of this.staleTiles.values()) {
      this.gl.deleteTexture(tile.texture);
    }
    this.staleTiles.clear();
    this.staleBytes = 0;
    this.staleVramBytes = 0;
  }

  clearAll(): void {
    this.abortAllInflight();
    this.playheadKeys.clear();
    this.visibleKeys.clear();
    this.activeLod = -1;
    this.lastViewportSig = "";
    this.clearStaleTiles();
    for (const tile of this.cache.values()) {
      this.gl.deleteTexture(tile.texture);
    }
    this.cache.clear();
    this.cacheBytes = 0;
    this.vramCacheBytes = 0;
  }

  get stats(): {
    cachedTiles: number;
    vramMb: number;
    totalCacheMb: number;
    inflightCount: number;
    isTransitioning: boolean;
  } {
    return {
      cachedTiles: this.cache.size,
      vramMb: (this.vramCacheBytes + this.staleVramBytes) / (1024 * 1024),
      totalCacheMb: (this.cacheBytes + this.staleBytes) / (1024 * 1024),
      inflightCount: this.inflight.size,
      isTransitioning: this.staleTiles.size > 0,
    };
  }

  /** True when the active pyramid uses Per-LOD adaptive STFT window sizes. */
  isAdaptivePyramid(): boolean {
    const count = this.lodLevels.length;
    if (count <= 1) return false;
    const coarseWin = this.lodLevels[0]?.windowSize ?? 0;
    const fineWin = this.lodLevels[count - 1]?.windowSize ?? 0;
    return coarseWin > 0 && fineWin > 0 && fineWin < coarseWin;
  }

  /**
   * Selects the target LOD with a 37% Schmitt-trigger hysteresis band so panning,
   * resizing, or zooming near an LOD boundary never oscillates between adjacent levels.
   * For Per-LOD adaptive STFT pyramids, uses logical CSS width so HiDPI scaling (150%/200%)
   * never triggers premature window shrinking relative to 100% DPI displays.
   */
  private chooseLod(
    tStart: number,
    tEnd: number,
    viewportWidthPx: number,
    cssViewportWidthPx?: number,
  ): number {
    const count = this.lodLevels.length;
    if (count === 0) return 0;
    const span = Math.max(1e-6, tEnd - tStart);
    const effectiveWidth =
      this.isAdaptivePyramid() && cssViewportWidthPx && cssViewportWidthPx > 0
        ? cssViewportWidthPx
        : viewportWidthPx;
    const secPerPx = span / Math.max(1, effectiveWidth);

    if (this.activeLod < 0 || this.activeLod >= count) {
      let init = count - 1;
      for (let i = 0; i < count; i++) {
        if (this.lodLevels[i]!.stepSec <= secPerPx * 1.15) {
          init = i;
          break;
        }
      }
      this.activeLod = init;
      return init;
    }

    // Upgrade to finer LOD only when current LOD stretches > 1.30 px per column
    while (this.activeLod < count - 1 && this.lodLevels[this.activeLod]!.stepSec > secPerPx * 1.3) {
      this.activeLod++;
    }
    // Downgrade to coarser LOD only when coarser LOD already has <= 0.95 px per column
    while (this.activeLod > 0 && this.lodLevels[this.activeLod - 1]!.stepSec <= secPerPx * 0.95) {
      this.activeLod--;
    }

    return this.activeLod;
  }

  /**
   * Selects the optimal LOD for 2D RTA playhead prefetching.
   * In Per-LOD adaptive STFT mode, LOD_max may use a short transient window (128..512),
   * so we pick the finest LOD that still retains strong spectral resolution for the 2D slice.
   */
  getPlayheadRtaLod(): number {
    const count = this.lodLevels.length;
    if (count <= 1) return 0;
    const coarseWin = this.lodLevels[0]?.windowSize ?? 0;
    const fineWin = this.lodLevels[count - 1]?.windowSize ?? 0;
    if (coarseWin > 0 && fineWin > 0 && fineWin < coarseWin) {
      const minRtaWin = Math.min(2048, Math.max(512, Math.floor(coarseWin / 2)));
      for (let lod = count - 1; lod >= 0; lod--) {
        if ((this.lodLevels[lod]?.windowSize ?? 0) >= minRtaWin) {
          return lod;
        }
      }
    }
    return count - 1;
  }

  /**
   * Plan A: Prefetches the finest RTA-suitable LOD tile under the active playhead (+ 1 lookahead tile
   * when approaching the end of the current tile) so the 2D RTA slice runs at high temporal & spectral
   * resolution even when zoomed out to LOD 0 overview.
   */
  prefetchPlayheadTile(timeSec: number): void {
    if (!this.docId || this.lodLevels.length <= 1) return;
    const rtaLod = this.getPlayheadRtaLod();
    const info = this.lodLevels[rtaLod]!;
    const tileDur = info.tileWidth * info.stepSec;
    if (tileDur <= 0) return;

    const tx = Math.min(info.numTiles - 1, Math.max(0, Math.floor(timeSec / tileDur)));
    const fracInTile = (timeSec - tx * tileDur) / tileDur;

    this.playheadKeys.clear();
    const curKey = this.makeKey(rtaLod, tx);
    this.playheadKeys.add(curKey);
    const curTile = this.cache.get(curKey);
    if (curTile) {
      curTile.lastUsedFrame = this.frameCounter;
    } else {
      this.enqueueFetch(rtaLod, tx, curKey, 50);
    }

    // Look ahead to the next tile once > 65% through the current tile for zero-gap transitions
    if (fracInTile > 0.65 && tx + 1 < info.numTiles) {
      const nextKey = this.makeKey(rtaLod, tx + 1);
      this.playheadKeys.add(nextKey);
      const nextTile = this.cache.get(nextKey);
      if (nextTile) {
        nextTile.lastUsedFrame = this.frameCounter;
      } else {
        this.enqueueFetch(rtaLod, tx + 1, nextKey, 55);
      }
    }
  }

  clearPlayheadPrefetch(): void {
    this.playheadKeys.clear();
  }

  /**
   * Ensures overview (LOD 0) and target LOD tiles covering [tStart, tEnd] are queued.
   * Aborts stale in-flight requests outside the viewport + 1-tile prefetch margin.
   */
  requestVisibleTiles(
    tStart: number,
    tEnd: number,
    viewportWidthPx: number,
    cssViewportWidthPx?: number,
    forwardLookaheadTiles = 1,
  ): {
    targetLod: number;
    drawTiles: GpuTile[];
  } {
    this.frameCounter++;
    const drawTiles: GpuTile[] = [];
    if (!this.docId || this.lodLevels.length === 0) {
      return { targetLod: 0, drawTiles };
    }

    const targetLod = this.chooseLod(tStart, tEnd, viewportWidthPx, cssViewportWidthPx);
    const wantedKeys = new Set<string>(this.playheadKeys);
    this.visibleKeys.clear();

    // Always keep LOD 0 requested/cached as instant seamless fallback + minimap source
    const l0 = this.lodLevels[0]!;
    let allVisibleTargetReady = true;
    for (let tx = 0; tx < l0.numTiles; tx++) {
      const key = this.makeKey(0, tx);
      wantedKeys.add(key);
      const cached = this.cache.get(key);
      const tileStart = tx * l0.tileWidth * l0.stepSec;
      const tileEnd = tileStart + l0.tileWidth * l0.stepSec;
      const intersectsView = tileEnd >= tStart && tileStart <= tEnd;
      if (cached) {
        cached.lastUsedFrame = this.frameCounter;
        if (cached.endSec >= tStart && cached.startSec <= tEnd) {
          drawTiles.push(cached);
        }
      } else {
        if (targetLod === 0 && intersectsView) {
          allVisibleTargetReady = false;
        }
        this.enqueueFetch(0, tx, key, tx);
      }
    }

    // Request visible range + 1-tile prefetch margin at targetLod (center visible tiles prioritized first)
    let notifyMinTx = 0;
    let notifyMaxTx = 0;
    if (targetLod > 0) {
      const info = this.lodLevels[targetLod]!;
      const tileDur = info.tileWidth * info.stepSec;
      const visMinTx = Math.max(0, Math.floor(tStart / tileDur));
      const visMaxTx = Math.min(info.numTiles - 1, Math.floor(tEnd / tileDur));
      const minTx = Math.max(0, visMinTx - 1);
      const maxTx = Math.min(info.numTiles - 1, visMaxTx + Math.max(1, forwardLookaheadTiles));
      notifyMinTx = minTx;
      notifyMaxTx = maxTx;
      const centerTx = 0.5 * (visMinTx + visMaxTx);

      // Draw any cached intermediate coarse tiles first, then targetLod on top
      for (let lod = 1; lod < targetLod; lod++) {
        const lInfo = this.lodLevels[lod]!;
        const lDur = lInfo.tileWidth * lInfo.stepSec;
        const a = Math.max(0, Math.floor(tStart / lDur));
        const b = Math.min(lInfo.numTiles - 1, Math.floor(tEnd / lDur));
        for (let tx = a; tx <= b; tx++) {
          const cached = this.cache.get(this.makeKey(lod, tx));
          if (cached) {
            cached.lastUsedFrame = this.frameCounter;
            drawTiles.push(cached);
          }
        }
      }

      for (let tx = minTx; tx <= maxTx; tx++) {
        const key = this.makeKey(targetLod, tx);
        wantedKeys.add(key);
        this.visibleKeys.add(key);
        const cached = this.cache.get(key);
        if (cached) {
          cached.lastUsedFrame = this.frameCounter;
          if (cached.endSec >= tStart && cached.startSec <= tEnd) {
            drawTiles.push(cached);
          }
        } else {
          const isVisible = tx >= visMinTx && tx <= visMaxTx;
          if (isVisible) {
            allVisibleTargetReady = false;
          }
          const dist = Math.abs(tx - centerTx);
          const priority = (isVisible ? 10 : 100) + dist;
          this.enqueueFetch(targetLod, tx, key, priority, false);
        }
      }
    }

    // Dual-generation seamless handoff: release previous-generation backdrop once the visible
    // viewport is 100% covered by the active generation; otherwise paint stale tiles underneath.
    if (this.staleTiles.size > 0) {
      if (allVisibleTargetReady) {
        this.clearStaleTiles();
      } else {
        const staleDraw: GpuTile[] = [];
        for (const tile of this.staleTiles.values()) {
          if (tile.endSec >= tStart && tile.startSec <= tEnd) {
            staleDraw.push(tile);
          }
        }
        if (staleDraw.length > 0) {
          staleDraw.sort((a, b) => a.lod - b.lod || a.tileX - b.tileX);
          drawTiles.unshift(...staleDraw);
        }
      }
    }

    // Notify C++ engine when the active tile window changes so workers immediately cancel
    // mid-flight tiles from skipped intermediate zoom LODs or scrolled-off regions.
    if (this.onViewportTilesChanged) {
      const rtaLod = this.playheadKeys.size > 0 ? this.getPlayheadRtaLod() : -1;
      const sig = `${this.docId}:${this.generationId}:${targetLod}:${notifyMinTx}:${notifyMaxTx}:${rtaLod}`;
      if (sig !== this.lastViewportSig) {
        this.lastViewportSig = sig;
        this.onViewportTilesChanged(
          this.docId,
          this.generationId,
          targetLod,
          notifyMinTx,
          notifyMaxTx,
          rtaLod,
        );
      }
    }

    // Drop stale queued tiles before they ever reach C++ and abort off-screen in-flight tiles
    for (const key of this.pending.keys()) {
      if (!wantedKeys.has(key)) {
        this.pending.delete(key);
      }
    }
    for (const [key, ctrl] of this.inflight.entries()) {
      if (!wantedKeys.has(key)) {
        ctrl.abort();
        this.inflight.delete(key);
      }
    }

    this.pumpQueue();

    return { targetLod, drawTiles };
  }

  /** Returns all cached LOD 0 tiles for rendering the overview minimap (falling back to stale LOD 0 during transitions). */
  getOverviewTiles(): GpuTile[] {
    const out: GpuTile[] = [];
    if (this.lodLevels.length === 0) return out;
    const l0 = this.lodLevels[0]!;
    for (let tx = 0; tx < l0.numTiles; tx++) {
      const t = this.cache.get(this.makeKey(0, tx));
      if (t) out.push(t);
    }
    if (out.length === 0 && this.staleTiles.size > 0) {
      for (const tile of this.staleTiles.values()) {
        if (tile.lod === 0) out.push(tile);
      }
      out.sort((a, b) => a.tileX - b.tileX);
    }
    return out;
  }

  /** Returns the active tile frequency axis mapping (linear/mel for STFT/MultiRes, log for Wavelet). */
  getTileAxisMeta(nyquist: number): TileAxisMeta {
    const l0 = this.lodLevels[0];
    if (l0?.freqAxis === "log" && (l0.freqMaxHz ?? 0) > (l0.freqMinHz ?? 0)) {
      return {
        freqAxis: "log",
        freqMinHz: Math.max(1, l0.freqMinHz ?? 20),
        freqMaxHz: l0.freqMaxHz ?? nyquist,
      };
    }
    if (l0?.freqAxis === "mel") {
      return {
        freqAxis: "mel",
        freqMinHz: 0,
        freqMaxHz: Math.max(1, l0.freqMaxHz ?? nyquist),
      };
    }
    return { freqAxis: "linear", freqMinHz: 0, freqMaxHz: Math.max(1, nyquist) };
  }

  private findFinestCachedTile(timeSec: number, requireStereo = false): GpuTile | null {
    if (this.lodLevels.length === 0) return null;
    for (let lod = this.lodLevels.length - 1; lod >= 0; lod--) {
      const info = this.lodLevels[lod]!;
      const tileDur = info.tileWidth * info.stepSec;
      const tx = Math.floor(timeSec / tileDur);
      if (tx < 0 || tx >= info.numTiles) continue;
      const tile = this.cache.get(this.makeKey(lod, tx));
      if (!tile || tile.width === 0 || tile.height === 0) continue;
      if (requireStereo && (!tile.isStereo || !tile.stereoPan)) continue;
      return tile;
    }
    return null;
  }

  private computeSampleBin(tile: GpuTile, hz: number, nyquist: number): number | null {
    let normFreq: number;
    if (tile.freqAxis === "log" && tile.freqMaxHz > tile.freqMinHz) {
      if (hz < tile.freqMinHz * 0.98 || hz > tile.freqMaxHz * 1.02) return null;
      normFreq = Math.min(
        1,
        Math.max(
          0,
          Math.log(Math.max(hz, tile.freqMinHz) / tile.freqMinHz) / Math.log(tile.freqMaxHz / tile.freqMinHz),
        ),
      );
    } else if (tile.freqAxis === "mel") {
      const fMax = tile.freqMaxHz > 0 ? tile.freqMaxHz : nyquist;
      if (hz < 0 || hz > fMax * 1.02) return null;
      normFreq = Math.min(1, Math.max(0, hzToMel(hz) / Math.max(1e-6, hzToMel(fMax))));
    } else {
      normFreq = Math.min(1, Math.max(0, hz / nyquist));
    }
    return Math.min(tile.height - 1, Math.max(0, Math.round(normFreq * (tile.height - 1))));
  }

  /** Zero-IPC exact L/R pan lookup in [-1, +1] (-1=Left, 0=Center, +1=Right) when in Stereo Pan mode. */
  samplePanAt(timeSec: number, hz: number, nyquist: number): number | null {
    if (nyquist <= 0) return null;
    const tile = this.findFinestCachedTile(timeSec, true);
    if (!tile || !tile.stereoPan) return null;
    const bin = this.computeSampleBin(tile, hz, nyquist);
    if (bin === null) return null;
    const col = Math.min(tile.width - 1, Math.max(0, Math.round((timeSec - tile.startSec) / tile.stepSec)));
    const raw = tile.stereoPan[bin * tile.width + col];
    return raw !== undefined ? (raw / 255.0) * 2.0 - 1.0 : null;
  }

  /** Zero-IPC exact dBFS lookup at (timeSec, hz) from the finest cached tile available. */
  sampleDbAt(timeSec: number, hz: number, nyquist: number): number | null {
    if (nyquist <= 0) return null;
    const tile = this.findFinestCachedTile(timeSec);
    if (!tile) return null;
    const bin = this.computeSampleBin(tile, hz, nyquist);
    if (bin === null) return -160;
    const col = Math.min(tile.width - 1, Math.max(0, Math.round((timeSec - tile.startSec) / tile.stepSec)));
    const q = tile.quantizedDb[bin * tile.width + col];
    return q !== undefined ? decodeQuantizedDb(q) : null;
  }

  /** Returns the cached right-adjacent tile (same LOD & generation) for seamless cross-tile interpolation. */
  getNextTile(tile: GpuTile): GpuTile | null {
    if (tile.docId !== this.docId) return null;
    const nextKey = `${tile.docId}:${tile.generationId}:${tile.lod}:${tile.tileX + 1}`;
    const next =
      tile.generationId === this.generationId ? this.cache.get(nextKey) : this.staleTiles.get(nextKey);
    if (!next || next.width <= 0 || next.texHeight !== tile.texHeight || next.isStereo !== tile.isStereo) {
      return null;
    }
    return next;
  }

  /**
   * Fills `outDb` with the sub-column linearly interpolated vertical spectrum slice at `timeSec`
   * from the finest cached tile available (including playhead-prefetched LOD_max tiles!).
   * When `outMeta` is provided, populates it with the exact frequency axis of the sampled tile.
   */
  sampleColumnSlice(timeSec: number, outDb: Float32Array, outMeta?: TileAxisMeta): number {
    const tile = this.findFinestCachedTile(timeSec);
    if (!tile) return 0;

    if (outMeta) {
      outMeta.freqAxis = tile.freqAxis;
      outMeta.freqMinHz = tile.freqMinHz;
      outMeta.freqMaxHz = tile.freqMaxHz;
    }

    const colF = Math.max(0, (timeSec - tile.startSec) / tile.stepSec);
    const col0 = Math.min(tile.width - 1, Math.floor(colF));
    const frac = Math.min(1, Math.max(0, colF - col0));
    const invFrac = 1.0 - frac;

    const bins = Math.min(tile.height, outDb.length);
    const w = tile.width;
    const qArr = tile.quantizedDb;
    const nextTile = col0 >= tile.width - 1 && frac > 1e-4 ? this.getNextTile(tile) : null;

    if (nextTile && nextTile.height >= bins) {
      const nw = nextTile.width;
      const nq = nextTile.quantizedDb;
      for (let y = 0; y < bins; y++) {
        const d0 = decodeQuantizedDb(qArr[y * w + col0] ?? 0);
        const d1 = decodeQuantizedDb(nq[y * nw] ?? 0);
        outDb[y] = d0 * invFrac + d1 * frac;
      }
      return bins;
    }

    const col1 = Math.min(tile.width - 1, col0 + 1);
    if (col0 === col1 || frac < 1e-4) {
      for (let y = 0; y < bins; y++) {
        outDb[y] = decodeQuantizedDb(qArr[y * w + col0] ?? 0);
      }
    } else {
      for (let y = 0; y < bins; y++) {
        const row = y * w;
        const d0 = decodeQuantizedDb(qArr[row + col0] ?? 0);
        const d1 = decodeQuantizedDb(qArr[row + col1] ?? 0);
        outDb[y] = d0 * invFrac + d1 * frac;
      }
    }
    return bins;
  }

  private makeKey(lod: number, tileX: number): string {
    return `${this.docId}:${this.generationId}:${lod}:${tileX}`;
  }

  private abortAllInflight(): void {
    this.pending.clear();
    for (const ctrl of this.inflight.values()) {
      ctrl.abort();
    }
    this.inflight.clear();
  }

  private enqueueFetch(lod: number, tileX: number, key: string, priority = 10, pumpNow = true): void {
    if (this.inflight.has(key)) return;
    const prev = this.pending.get(key);
    if (!prev || priority < prev.priority) {
      this.pending.set(key, { lod, tileX, priority });
    }
    if (pumpNow) {
      this.pumpQueue();
    }
  }

  private pumpQueue(): void {
    while (this.inflight.size < MAX_CONCURRENT_FETCHES && this.pending.size > 0) {
      let bestKey: string | null = null;
      let bestItem: PendingTile | null = null;
      for (const [k, item] of this.pending.entries()) {
        if (!bestItem || item.priority < bestItem.priority) {
          bestKey = k;
          bestItem = item;
        }
      }
      if (!bestKey || !bestItem) break;
      this.pending.delete(bestKey);
      this.startFetch(bestItem.lod, bestItem.tileX, bestKey);
    }
  }

  private startFetch(lod: number, tileX: number, key: string): void {
    if (this.inflight.has(key)) return;

    const docId = this.docId;
    const gen = this.generationId;
    const ctrl = new AbortController();
    this.inflight.set(key, ctrl);

    this.fetcher(docId, gen, lod, tileX, ctrl.signal)
      .then((parsed) => {
        if (this.inflight.get(key) !== ctrl) return;
        this.inflight.delete(key);
        const stillRelevant =
          lod === 0 || this.visibleKeys.size === 0 || this.visibleKeys.has(key) || this.playheadKeys.has(key);
        if (
          !ctrl.signal.aborted &&
          stillRelevant &&
          parsed &&
          this.docId === docId &&
          this.generationId === gen &&
          parsed.generationId === gen &&
          parsed.width > 0 &&
          parsed.height > 0
        ) {
          this.uploadTile(key, docId, gen, lod, tileX, parsed);
          this.onTileReady(lod);
        }
        this.pumpQueue();
      })
      .catch((err: unknown) => {
        if (this.inflight.get(key) === ctrl) {
          this.inflight.delete(key);
          this.pumpQueue();
        }
        if (err instanceof DOMException && err.name === "AbortError") {
          return;
        }
      });
  }

  private uploadTile(
    key: string,
    docId: string,
    generationId: number,
    lod: number,
    tileX: number,
    parsed: ParsedTile,
  ): void {
    const gl = this.gl;
    const tex = gl.createTexture();
    if (!tex) return;

    gl.bindTexture(gl.TEXTURE_2D, tex);
    gl.pixelStorei(gl.UNPACK_ALIGNMENT, 1);
    // CRITICAL per docs/protocol.md §2.3: RG8 split-byte texture MUST use GL_NEAREST
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.NEAREST);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.NEAREST);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);

    let uploadHeight = parsed.height;
    let uploadBytes: Uint8Array = parsed.rg8Bytes;
    const bpp = parsed.isStereo ? 4 : 2;

    // Guard against GPU GL_MAX_TEXTURE_SIZE (typically 16384 on D3D11/ANGLE;
    // e.g. 16384×2x or 8192×4x produces 16385 bins = 1 pixel over 16384!)
    if (parsed.height === this.maxTextureSize + 1) {
      // Exact Nyquist +1 overflow: drop the single top Nyquist bin (zero-copy, full native resolution)
      uploadHeight = this.maxTextureSize;
      uploadBytes = parsed.rg8Bytes.subarray(0, parsed.width * uploadHeight * bpp);
    } else if (parsed.height > this.maxTextureSize) {
      // Peak-preserving vertical max-pooling downsample so GPU texture always fits within hardware limits
      uploadHeight = this.maxTextureSize;
      const w = parsed.width;
      const srcH = parsed.height;
      const qSrc = parsed.quantizedDb;
      if (parsed.isStereo && parsed.stereoPan) {
        const pSrc = parsed.stereoPan;
        const downRgba = new Uint8Array(w * uploadHeight * 4);
        for (let dstY = 0; dstY < uploadHeight; dstY++) {
          const y0 = Math.floor((dstY * srcH) / uploadHeight);
          const y1 = Math.max(y0 + 1, Math.floor(((dstY + 1) * srcH) / uploadHeight));
          const dstRow = dstY * w;
          for (let x = 0; x < w; x++) {
            let maxQ = 0;
            let bestPan = 128;
            for (let y = y0; y < y1; y++) {
              const idx = y * w + x;
              const v = qSrc[idx] ?? 0;
              if (v >= maxQ) {
                maxQ = v;
                bestPan = pSrc[idx] ?? 128;
              }
            }
            const o = (dstRow + x) * 4;
            downRgba[o] = maxQ & 0xff;
            downRgba[o + 1] = (maxQ >> 8) & 0xff;
            downRgba[o + 2] = bestPan;
            downRgba[o + 3] = 255;
          }
        }
        uploadBytes = downRgba;
      } else {
        const downQ = new Uint16Array(w * uploadHeight);
        for (let dstY = 0; dstY < uploadHeight; dstY++) {
          const y0 = Math.floor((dstY * srcH) / uploadHeight);
          const y1 = Math.max(y0 + 1, Math.floor(((dstY + 1) * srcH) / uploadHeight));
          const dstRow = dstY * w;
          for (let x = 0; x < w; x++) {
            let maxQ = 0;
            for (let y = y0; y < y1; y++) {
              const v = qSrc[y * w + x] ?? 0;
              if (v > maxQ) maxQ = v;
            }
            downQ[dstRow + x] = maxQ;
          }
        }
        uploadBytes = new Uint8Array(downQ.buffer);
      }
    }

    gl.texImage2D(
      gl.TEXTURE_2D,
      0,
      parsed.isStereo ? gl.RGBA8 : gl.RG8,
      parsed.width,
      uploadHeight,
      0,
      parsed.isStereo ? gl.RGBA : gl.RG,
      gl.UNSIGNED_BYTE,
      uploadBytes,
    );
    gl.bindTexture(gl.TEXTURE_2D, null);

    const lodInfo = this.lodLevels[lod];
    const freqAxis: TileFreqAxis =
      lodInfo?.freqAxis === "log" ? "log" : lodInfo?.freqAxis === "mel" ? "mel" : "linear";
    const freqMinHz = lodInfo?.freqMinHz ?? 0;
    const freqMaxHz = lodInfo?.freqMaxHz ?? 0;

    const vramBytes = parsed.width * uploadHeight * bpp;
    const cpuBytes = parsed.quantizedDb.byteLength + (parsed.stereoPan?.byteLength ?? 0);
    const byteSize = vramBytes + cpuBytes;
    const gpuTile: GpuTile = {
      key,
      docId,
      generationId,
      lod,
      tileX,
      width: parsed.width,
      height: parsed.height,
      texHeight: uploadHeight,
      startSec: parsed.startSec,
      stepSec: parsed.stepSec,
      endSec: parsed.startSec + parsed.width * parsed.stepSec,
      freqAxis,
      freqMinHz,
      freqMaxHz,
      isStereo: parsed.isStereo,
      texture: tex,
      quantizedDb: parsed.quantizedDb,
      stereoPan: parsed.stereoPan,
      vramBytes,
      cpuBytes,
      byteSize,
      lastUsedFrame: this.frameCounter,
    };

    const existing = this.cache.get(key);
    if (existing) {
      gl.deleteTexture(existing.texture);
      this.cacheBytes -= existing.byteSize;
      this.vramCacheBytes -= existing.vramBytes;
    }

    this.cache.set(key, gpuTile);
    this.cacheBytes += byteSize;
    this.vramCacheBytes += vramBytes;
    this.evictLruIfNeeded();
  }

  setBudgetBytes(maxBytes: number): void {
    const clamped = Math.max(64 * 1024 * 1024, Math.round(maxBytes));
    if (clamped === this.maxCacheBytes) return;
    this.maxCacheBytes = clamped;
    this.evictLruIfNeeded();
  }

  private evictLruIfNeeded(): void {
    while (this.cacheBytes > this.maxCacheBytes && this.cache.size > 4) {
      let oldestKey: string | null = null;
      let oldestFrame = Infinity;
      // Pass 1: evict unprotected off-screen non-LOD-0 tiles first.
      for (const [k, tile] of this.cache.entries()) {
        if (tile.lod === 0 || this.playheadKeys.has(k) || this.visibleKeys.has(k)) continue;
        if (tile.lastUsedFrame < oldestFrame) {
          oldestFrame = tile.lastUsedFrame;
          oldestKey = k;
        }
      }
      // Pass 2 (hard ceiling fallback, F-10): if protected tiles alone exceed the budget,
      // allow evicting the oldest non-LOD-0 tile so total memory stays strictly bounded.
      if (!oldestKey) {
        for (const [k, tile] of this.cache.entries()) {
          if (tile.lod === 0) continue;
          if (tile.lastUsedFrame < oldestFrame) {
            oldestFrame = tile.lastUsedFrame;
            oldestKey = k;
          }
        }
      }
      if (!oldestKey) break;
      const victim = this.cache.get(oldestKey);
      if (!victim) break;
      this.gl.deleteTexture(victim.texture);
      this.cacheBytes -= victim.byteSize;
      this.vramCacheBytes -= victim.vramBytes;
      this.cache.delete(oldestKey);
    }
  }
}
