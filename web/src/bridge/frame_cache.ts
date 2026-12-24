import type { TonemapClient } from "./client";
import type { StereoRtaFrame, StereoScopeFrame } from "./protocol";

export const DEFAULT_FRAME_DEDUP_MS = 14;

export type FrameCacheClient = Pick<TonemapClient, "fetchStereoRta" | "fetchStereoScope">;

export interface SharedFrameCacheOptions {
  /** Deduplication window in milliseconds after a request settles for identical `(docId, round(timeSec * 1000))` requests. */
  dedupWindowMs?: number;
  /** Clock provider used to evaluate the deduplication window (defaults to `performance.now`). */
  now?: () => number;
}

interface SharedEntry<T> {
  key: string;
  hasSpectrum: boolean;
  settledAtMs: number;
  inFlight: boolean;
  refCount: number;
  controller: AbortController;
  promise: Promise<T | null>;
}

function makeAbortError(signal?: AbortSignal): unknown {
  if (signal && signal.reason !== undefined) {
    return signal.reason;
  }
  return new DOMException("The operation was aborted.", "AbortError");
}

/**
 * Deduplicates identical per-frame `TMR1` RTA/meter fetches (shared by LevelMeter & 2D Slice)
 * and `TMS1` stereo scope fetches (Vectorscope).
 *
 * Concurrency guarantees (F-09):
 * - Each caller keeps an independent `AbortSignal`; aborting one consumer never aborts the
 *   underlying shared request while another consumer is still awaiting it.
 * - The underlying request aborts only when all active consumers abort OR when `clear()` runs.
 * - Coalescing of in-flight promises is decoupled from the settled `dedupWindowMs` cache window.
 */
export class SharedFrameCache {
  private readonly client: FrameCacheClient;
  private readonly dedupWindowMs: number;
  private readonly now: () => number;

  private rtaEntry: SharedEntry<StereoRtaFrame> | null = null;
  private scopeEntry: SharedEntry<StereoScopeFrame> | null = null;
  private readonly activeControllers = new Set<AbortController>();

  constructor(client: FrameCacheClient, options: SharedFrameCacheOptions = {}) {
    this.client = client;
    this.dedupWindowMs = options.dedupWindowMs ?? DEFAULT_FRAME_DEDUP_MS;
    this.now = options.now ?? (() => performance.now());
  }

  private attachConsumer<T>(
    entry: SharedEntry<T>,
    signal: AbortSignal | undefined,
    onEvict: () => void,
  ): Promise<T | null> {
    if (signal?.aborted) {
      return Promise.reject(makeAbortError(signal));
    }

    entry.refCount++;
    return new Promise<T | null>((resolve, reject) => {
      let finished = false;

      const releaseConsumer = (abortedByCaller: boolean): void => {
        if (finished) return;
        finished = true;
        if (signal) {
          signal.removeEventListener("abort", onAbort);
        }
        entry.refCount = Math.max(0, entry.refCount - 1);
        if (abortedByCaller && entry.inFlight && entry.refCount === 0) {
          onEvict();
          this.activeControllers.delete(entry.controller);
          entry.controller.abort();
        }
      };

      const onAbort = (): void => {
        releaseConsumer(true);
        reject(makeAbortError(signal));
      };

      if (signal) {
        signal.addEventListener("abort", onAbort, { once: true });
      }

      entry.promise.then(
        (value) => {
          if (finished) return;
          releaseConsumer(false);
          resolve(value);
        },
        (err) => {
          if (finished) return;
          releaseConsumer(false);
          reject(err);
        },
      );
    });
  }

  getRtaFrame(
    docId: string,
    timeSec: number,
    meterOnly = false,
    signal?: AbortSignal,
  ): Promise<StereoRtaFrame | null> {
    if (signal?.aborted) {
      return Promise.reject(makeAbortError(signal));
    }

    const key = `${docId}:${Math.round(timeSec * 1000)}`;
    const nowMs = this.now();
    const cur = this.rtaEntry;
    const canReuse =
      cur !== null &&
      cur.key === key &&
      (meterOnly || cur.hasSpectrum) &&
      (cur.inFlight || nowMs - cur.settledAtMs < this.dedupWindowMs);

    if (canReuse) {
      return this.attachConsumer(cur, signal, () => {
        if (this.rtaEntry === cur) this.rtaEntry = null;
      });
    }

    const controller = new AbortController();
    this.activeControllers.add(controller);
    const entry: SharedEntry<StereoRtaFrame> = {
      key,
      hasSpectrum: !meterOnly,
      settledAtMs: nowMs,
      inFlight: true,
      refCount: 0,
      controller,
      promise: Promise.resolve(null),
    };

    const req = this.client.fetchStereoRta(docId, timeSec, meterOnly, controller.signal);
    entry.promise = req.then(
      (frame) => {
        this.activeControllers.delete(controller);
        entry.inFlight = false;
        entry.settledAtMs = this.now();
        return frame;
      },
      (err) => {
        this.activeControllers.delete(controller);
        entry.inFlight = false;
        if (this.rtaEntry === entry) this.rtaEntry = null;
        throw err;
      },
    );
    // Prevent unhandled rejection if every consumer detached before rejection
    void entry.promise.catch(() => {});

    this.rtaEntry = entry;
    return this.attachConsumer(entry, signal, () => {
      if (this.rtaEntry === entry) this.rtaEntry = null;
    });
  }

  getScopeFrame(
    docId: string,
    timeSec: number,
    signal?: AbortSignal,
    bandpass?: { lowHz: number; highHz: number; slopeDb: number } | null,
  ): Promise<StereoScopeFrame | null> {
    if (signal?.aborted) {
      return Promise.reject(makeAbortError(signal));
    }

    const bpKey =
      bandpass && bandpass.highHz > bandpass.lowHz
        ? `:bp:${Math.round(bandpass.lowHz)}-${Math.round(bandpass.highHz)}-${bandpass.slopeDb}`
        : "";
    const key = `${docId}:${Math.round(timeSec * 1000)}${bpKey}`;
    const nowMs = this.now();
    const cur = this.scopeEntry;
    const canReuse =
      cur !== null && cur.key === key && (cur.inFlight || nowMs - cur.settledAtMs < this.dedupWindowMs);

    if (canReuse) {
      return this.attachConsumer(cur, signal, () => {
        if (this.scopeEntry === cur) this.scopeEntry = null;
      });
    }

    const controller = new AbortController();
    this.activeControllers.add(controller);
    const entry: SharedEntry<StereoScopeFrame> = {
      key,
      hasSpectrum: false,
      settledAtMs: nowMs,
      inFlight: true,
      refCount: 0,
      controller,
      promise: Promise.resolve(null),
    };

    const req = this.client.fetchStereoScope(docId, timeSec, controller.signal, bandpass);
    entry.promise = req.then(
      (frame) => {
        this.activeControllers.delete(controller);
        entry.inFlight = false;
        entry.settledAtMs = this.now();
        return frame;
      },
      (err) => {
        this.activeControllers.delete(controller);
        entry.inFlight = false;
        if (this.scopeEntry === entry) this.scopeEntry = null;
        throw err;
      },
    );
    void entry.promise.catch(() => {});

    this.scopeEntry = entry;
    return this.attachConsumer(entry, signal, () => {
      if (this.scopeEntry === entry) this.scopeEntry = null;
    });
  }

  /** Invalidates all cached entries and aborts all in-flight fetches (including superseded ones). */
  clear(): void {
    this.rtaEntry = null;
    this.scopeEntry = null;
    for (const ctrl of this.activeControllers) {
      ctrl.abort();
    }
    this.activeControllers.clear();
  }
}
