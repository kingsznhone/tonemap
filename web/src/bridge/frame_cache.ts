import type { TonemapClient } from "./client";
import type { StereoRtaFrame, StereoScopeFrame } from "./protocol";

export const DEFAULT_FRAME_DEDUP_MS = 14;

export type FrameCacheClient = Pick<TonemapClient, "fetchStereoRta" | "fetchStereoScope">;

export interface SharedFrameCacheOptions {
  /** Deduplication window in milliseconds for identical `(docId, round(timeSec * 1000))` requests. */
  dedupWindowMs?: number;
  /** Clock provider used to evaluate the deduplication window (defaults to `performance.now`). */
  now?: () => number;
}

/**
 * Deduplicates identical per-frame `TMR1` RTA/meter fetches (shared by LevelMeter & 2D Slice)
 * and `TMS1` stereo scope fetches (Vectorscope) within a short frame window while coalescing
 * concurrent in-flight promises.
 */
export class SharedFrameCache {
  private readonly client: FrameCacheClient;
  private readonly dedupWindowMs: number;
  private readonly now: () => number;

  private rtaKey = "";
  private rtaTimestampMs = 0;
  private rtaHasSpectrum = false;
  private rtaPromise: Promise<StereoRtaFrame | null> | null = null;

  private scopeKey = "";
  private scopeTimestampMs = 0;
  private scopePromise: Promise<StereoScopeFrame | null> | null = null;

  constructor(client: FrameCacheClient, options: SharedFrameCacheOptions = {}) {
    this.client = client;
    this.dedupWindowMs = options.dedupWindowMs ?? DEFAULT_FRAME_DEDUP_MS;
    this.now = options.now ?? (() => performance.now());
  }

  getRtaFrame(
    docId: string,
    timeSec: number,
    meterOnly = false,
    signal?: AbortSignal,
  ): Promise<StereoRtaFrame | null> {
    const key = `${docId}:${Math.round(timeSec * 1000)}`;
    const nowMs = this.now();
    if (
      this.rtaPromise &&
      this.rtaKey === key &&
      nowMs - this.rtaTimestampMs < this.dedupWindowMs &&
      (meterOnly || this.rtaHasSpectrum)
    ) {
      return this.rtaPromise;
    }

    const req = this.client.fetchStereoRta(docId, timeSec, meterOnly, signal);
    this.rtaKey = key;
    this.rtaTimestampMs = nowMs;
    this.rtaHasSpectrum = !meterOnly;
    this.rtaPromise = req;
    void req.catch(() => {
      if (this.rtaPromise === req) {
        this.rtaKey = "";
        this.rtaTimestampMs = 0;
        this.rtaHasSpectrum = false;
        this.rtaPromise = null;
      }
    });
    return req;
  }

  getScopeFrame(docId: string, timeSec: number, signal?: AbortSignal): Promise<StereoScopeFrame | null> {
    const key = `${docId}:${Math.round(timeSec * 1000)}`;
    const nowMs = this.now();
    if (this.scopePromise && this.scopeKey === key && nowMs - this.scopeTimestampMs < this.dedupWindowMs) {
      return this.scopePromise;
    }

    const req = this.client.fetchStereoScope(docId, timeSec, signal);
    this.scopeKey = key;
    this.scopeTimestampMs = nowMs;
    this.scopePromise = req;
    void req.catch(() => {
      if (this.scopePromise === req) {
        this.scopeKey = "";
        this.scopeTimestampMs = 0;
        this.scopePromise = null;
      }
    });
    return req;
  }

  /** Invalidates all cached RTA and scope entries (e.g. on document or demo switch). */
  clear(): void {
    this.rtaKey = "";
    this.rtaTimestampMs = 0;
    this.rtaHasSpectrum = false;
    this.rtaPromise = null;
    this.scopeKey = "";
    this.scopeTimestampMs = 0;
    this.scopePromise = null;
  }
}
