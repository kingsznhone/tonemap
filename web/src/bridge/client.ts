import {
  type AudioDocumentMeta,
  type AudioMetrics,
  type ChannelMode,
  type ComputeBackendInfo,
  type ComputePreference,
  type LodInfo,
  type ParsedTile,
  type PlaybackClockAnchor,
  type SelectionMetrics,
  type SpectrogramConfig,
  type StereoRtaFrame,
  type StereoScopeFrame,
  type WaveformFrame,
  parseRtaBuffer,
  parseScopeBuffer,
  parseTileBuffer,
  parseWaveBuffer,
} from "./protocol";

interface RpcResponse<T = unknown> {
  id: number;
  ok: boolean;
  result?: T;
  error?: { code: string; message: string };
}

interface HostEvent<T = unknown> {
  event: string;
  payload: T;
}

interface WebView2Bridge {
  postMessage(message: unknown): void;
  postMessageWithAdditionalObjects?(message: unknown, additionalObjects: unknown[]): void;
  addEventListener(type: "message", listener: (ev: { data: unknown }) => void): void;
  removeEventListener(type: "message", listener: (ev: { data: unknown }) => void): void;
}

declare global {
  interface Window {
    chrome?: {
      webview?: WebView2Bridge;
    };
  }
}

type EventHandler<T> = (payload: T) => void;

interface ConfigureResponse {
  generationId: number;
  lodLevels: LodInfo[];
}

export class TonemapClient {
  private nextId = 1;
  private readonly pending = new Map<number, { resolve: (v: unknown) => void; reject: (e: Error) => void }>();
  private readonly listeners = new Map<string, Set<EventHandler<unknown>>>();
  private readonly webview: WebView2Bridge | null;
  private destroyed = false;

  constructor() {
    this.webview = window.chrome?.webview ?? null;
    if (this.webview) {
      this.webview.addEventListener("message", this.handleHostMessage);
    }
  }

  destroy(): void {
    if (this.destroyed) return;
    this.destroyed = true;
    if (this.webview) {
      this.webview.removeEventListener("message", this.handleHostMessage);
    }
    const err = new Error("TonemapClient destroyed");
    for (const entry of this.pending.values()) {
      entry.reject(err);
    }
    this.pending.clear();
    this.listeners.clear();
  }

  get isNativeHost(): boolean {
    return this.webview !== null;
  }

  on(event: "file.dropped", handler: EventHandler<{ paths: string[] }>): () => void;
  on(event: "document.progress", handler: EventHandler<{ docId: string; decodedRatio: number }>): () => void;
  on(event: "document.metrics", handler: EventHandler<AudioMetrics>): () => void;
  on(event: "playback.sync", handler: EventHandler<PlaybackClockAnchor>): () => void;
  on<T>(event: string, handler: EventHandler<T>): () => void {
    let set = this.listeners.get(event);
    if (!set) {
      set = new Set();
      this.listeners.set(event, set);
    }
    set.add(handler as EventHandler<unknown>);
    return () => {
      set?.delete(handler as EventHandler<unknown>);
    };
  }

  private readonly handleHostMessage = (ev: { data: unknown }): void => {
    let msg: unknown = ev.data;
    if (typeof msg === "string") {
      try {
        msg = JSON.parse(msg);
      } catch {
        return;
      }
    }
    if (!msg || typeof msg !== "object") return;

    const record = msg as Record<string, unknown>;
    if (typeof record["event"] === "string") {
      const he = record as unknown as HostEvent;
      const set = this.listeners.get(he.event);
      if (set) {
        for (const fn of set) {
          fn(he.payload);
        }
      }
      return;
    }

    if (typeof record["id"] === "number") {
      const resp = record as unknown as RpcResponse;
      const entry = this.pending.get(resp.id);
      if (!entry) return;
      this.pending.delete(resp.id);
      if (resp.ok) {
        entry.resolve(resp.result);
      } else {
        entry.reject(new Error(resp.error?.message ?? resp.error?.code ?? "RPC Error"));
      }
    }
  };

  private call<T>(method: string, params: Record<string, unknown> = {}): Promise<T> {
    if (!this.webview || this.destroyed) {
      return Promise.reject(new Error(`Native host unavailable for RPC "${method}"`));
    }
    const id = this.nextId++;
    return new Promise<T>((resolve, reject) => {
      this.pending.set(id, {
        resolve: resolve as (v: unknown) => void,
        reject,
      });
      this.webview!.postMessage({ id, method, params });
    });
  }

  /** Forward dropped File objects to WebView2 host to resolve real OS absolute paths. */
  forwardDroppedFiles(files: FileList | File[]): boolean {
    if (!this.webview?.postMessageWithAdditionalObjects) {
      return false;
    }
    const list = Array.from(files);
    if (list.length === 0) return false;
    this.webview.postMessageWithAdditionalObjects({ type: "files.drop" }, list);
    return true;
  }

  getComputeInfo(): Promise<ComputeBackendInfo> {
    return this.call("system.computeInfo");
  }

  setComputePreference(preference: ComputePreference): Promise<ComputeBackendInfo> {
    return this.call("system.setComputePreference", { preference });
  }

  openAudioDialog(multiple = false): Promise<{ paths: string[] }> {
    return this.call("dialog.openAudio", { multiple });
  }

  openDocument(path: string): Promise<AudioDocumentMeta> {
    return this.call("document.open", { path });
  }

  closeDocument(docId: string): Promise<{ closed: boolean }> {
    return this.call("document.close", { docId });
  }

  configureSpectrogram(docId: string, config: SpectrogramConfig): Promise<ConfigureResponse> {
    return this.call("spectrogram.configure", { docId, config });
  }

  /** Fire-and-forget notification so C++ workers immediately abort skipped zoom-LOD tiles. */
  notifyActiveViewport(docId: string, generationId: number, lod: number, minTx: number, maxTx: number): void {
    if (!this.webview || this.destroyed) return;
    this.webview.postMessage({
      method: "tile.setViewport",
      params: { docId, generationId, lod, minTx, maxTx },
    });
  }

  play(
    docId: string,
    startSec?: number,
    loopRange?: [number, number] | null,
    loopEnabled?: boolean,
  ): Promise<PlaybackClockAnchor> {
    const params: Record<string, unknown> = { docId };
    if (startSec !== undefined) params["startSec"] = startSec;
    if (loopRange !== undefined) params["loopRange"] = loopRange;
    if (loopEnabled !== undefined) params["loopEnabled"] = loopEnabled;
    return this.call("playback.play", params);
  }

  pause(docId: string): Promise<PlaybackClockAnchor> {
    return this.call("playback.pause", { docId });
  }

  seek(docId: string, timeSec: number): Promise<PlaybackClockAnchor> {
    return this.call("playback.seek", { docId, timeSec });
  }

  setLoopEnabled(docId: string, enabled: boolean): Promise<{ ok: boolean }> {
    return this.call("playback.setLoopEnabled", { docId, enabled });
  }

  setSelectionRange(docId: string, startSec: number, endSec: number): Promise<PlaybackClockAnchor> {
    return this.call("playback.setSelectionRange", { docId, startSec, endSec });
  }

  setBandpass(
    docId: string,
    enabled: boolean,
    lowHz: number,
    highHz: number,
    slopeDb = 24,
  ): Promise<{ ok: boolean }> {
    return this.call("playback.setBandpass", { docId, enabled, lowHz, highHz, slopeDb });
  }

  setChannelMode(channelMode: ChannelMode): Promise<{ ok: boolean }> {
    return this.call("playback.setChannelMode", { channelMode });
  }

  setVolume(gain: number): Promise<{ ok: boolean }> {
    return this.call("playback.setVolume", { gain });
  }

  analyzeSelection(
    docId: string,
    startSec: number,
    endSec: number,
    bpLowHz = 0,
    bpHighHz = 0,
    bpSlopeDb = 24,
  ): Promise<SelectionMetrics> {
    return this.call("selection.analyze", {
      docId,
      startSec,
      endSec,
      bpLowHz,
      bpHighHz,
      bpSlopeDb,
    });
  }

  exportPng(defaultName: string, dataUrl: string): Promise<{ savedPath: string }> {
    return this.call("export.png", { defaultName, base64OrBlobPath: dataUrl });
  }

  async fetchTile(
    docId: string,
    generationId: number,
    lod: number,
    tileX: number,
    signal: AbortSignal,
  ): Promise<ParsedTile | null> {
    const url = `tonemap://tile/${encodeURIComponent(docId)}/${generationId}/${lod}/${tileX}`;
    const resp = await fetch(url, { signal });
    if (resp.status === 410 || resp.status === 404) {
      return null;
    }
    if (!resp.ok) {
      throw new Error(`Tile fetch failed: HTTP ${resp.status}`);
    }
    const buf = await resp.arrayBuffer();
    return parseTileBuffer(buf);
  }

  async fetchStereoScope(
    docId: string,
    timeSec: number,
    signal?: AbortSignal,
    bandpass?: { lowHz: number; highHz: number; slopeDb: number } | null,
  ): Promise<StereoScopeFrame | null> {
    if (!this.isNativeHost) return null;
    const ms = Math.max(0, Math.round(timeSec * 1000));
    const q =
      bandpass && bandpass.highHz > bandpass.lowHz
        ? `?lo=${Math.round(bandpass.lowHz)}&hi=${Math.round(bandpass.highHz)}&slope=${bandpass.slopeDb}`
        : "";
    const url = `tonemap://scope/${encodeURIComponent(docId)}/${ms}${q}`;
    const resp = await fetch(url, signal ? { signal } : undefined);
    if (!resp.ok) return null;
    const buf = await resp.arrayBuffer();
    return parseScopeBuffer(buf);
  }

  async fetchStereoRta(
    docId: string,
    timeSec: number,
    meterOnly = false,
    signal?: AbortSignal,
  ): Promise<StereoRtaFrame | null> {
    if (!this.isNativeHost) return null;
    const ms = Math.max(0, Math.round(timeSec * 1000));
    const url = `tonemap://rta/${encodeURIComponent(docId)}/${ms}${meterOnly ? "?meterOnly=1" : ""}`;
    const resp = await fetch(url, signal ? { signal } : undefined);
    if (!resp.ok) return null;
    const buf = await resp.arrayBuffer();
    return parseRtaBuffer(buf);
  }

  async fetchWaveform(
    docId: string,
    startSec: number,
    endSec: number,
    maxColumns: number,
    channelMode: ChannelMode,
    signal?: AbortSignal,
  ): Promise<WaveformFrame | null> {
    if (!this.isNativeHost) return null;
    const cols = Math.max(64, Math.min(16384, Math.round(maxColumns)));
    const url =
      `tonemap://wave/${encodeURIComponent(docId)}` +
      `?t0=${startSec.toFixed(7)}&t1=${endSec.toFixed(7)}&cols=${cols}&ch=${encodeURIComponent(channelMode)}`;
    const resp = await fetch(url, signal ? { signal } : undefined);
    if (!resp.ok) return null;
    const buf = await resp.arrayBuffer();
    return parseWaveBuffer(buf);
  }
}
