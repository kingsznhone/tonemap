import type { StereoRtaFrame } from "../bridge/protocol";

export type RtaFetcher = (
  docId: string,
  timeSec: number,
  signal?: AbortSignal,
) => Promise<StereoRtaFrame | null>;

export interface RtaFeedHost {
  getActiveDocId(): string | null;
  isSliceVisible(): boolean;
  isPlaying(): boolean;
  onFrameReady(docId: string, frame: StereoRtaFrame, isPlaying: boolean): void;
}

const RTA_MIN_INTERVAL_MS = 15;

/**
 * Throttled, coalescing controller for live native `/api/rta` spectrum frames.
 * Ensures at most one in-flight request, deduplicates unchanged millisecond timestamps,
 * and cancels superseded or stale document requests cleanly via AbortController + sequence ids.
 */
export class RtaFeedController {
  private readonly host: RtaFeedHost;
  private fetcher: RtaFetcher | null = null;
  private frame: StereoRtaFrame | null = null;
  private frameDocId: string | null = null;
  private lastReqMs = 0;
  private lastReqTimeMs = -1;
  private inflight = false;
  private pendingTimeSec: number | null = null;
  private reqSeq = 0;
  private abortCtrl: AbortController | null = null;
  private destroyed = false;

  constructor(host: RtaFeedHost) {
    this.host = host;
  }

  get hasFetcher(): boolean {
    return this.fetcher !== null;
  }

  get hasPendingWork(): boolean {
    return this.inflight || this.pendingTimeSec !== null;
  }

  getFrameForDoc(docId: string | null): StereoRtaFrame | null {
    return docId !== null && this.frameDocId === docId ? this.frame : null;
  }

  setFetcher(fetcher: RtaFetcher | null): void {
    this.fetcher = fetcher;
    this.abortCtrl?.abort();
    this.abortCtrl = null;
    this.inflight = false;
    this.reqSeq++;
    this.lastReqTimeMs = -1;
    this.pendingTimeSec = null;
    if (!fetcher) {
      this.frame = null;
    }
  }

  /** Clears cached frame and cancels any in-flight/pending requests (e.g. on document switch). */
  reset(): void {
    this.frame = null;
    this.frameDocId = null;
    this.lastReqTimeMs = -1;
    this.pendingTimeSec = null;
    this.inflight = false;
    this.reqSeq++;
    this.abortCtrl?.abort();
    this.abortCtrl = null;
  }

  destroy(): void {
    this.destroyed = true;
    this.reqSeq++;
    this.abortCtrl?.abort();
    this.abortCtrl = null;
    this.inflight = false;
    this.pendingTimeSec = null;
  }

  /** Dispatches a coalesced pending request once the throttle interval elapses. */
  flushPending(nowMs: number): void {
    if (
      this.pendingTimeSec !== null &&
      !this.inflight &&
      nowMs - this.lastReqMs >= RTA_MIN_INTERVAL_MS &&
      this.host.isSliceVisible() &&
      this.host.getActiveDocId() !== null
    ) {
      const nextT = this.pendingTimeSec;
      this.pendingTimeSec = null;
      this.schedule(nextT, nowMs);
    }
  }

  /** Requests an RTA frame for `timeSec`, coalescing when throttled or already in-flight. */
  schedule(timeSec: number, nowMs: number): void {
    const reqDocId = this.host.getActiveDocId();
    const fetcher = this.fetcher;
    if (this.destroyed || !reqDocId || !fetcher) return;

    const timeMs = Math.max(0, Math.round(timeSec * 1000));
    if (this.frameDocId === reqDocId && timeMs === this.lastReqTimeMs) {
      return;
    }

    if (this.inflight || nowMs - this.lastReqMs < RTA_MIN_INTERVAL_MS) {
      this.pendingTimeSec = timeSec;
      return;
    }

    this.inflight = true;
    this.lastReqMs = nowMs;
    this.lastReqTimeMs = timeMs;
    this.pendingTimeSec = null;
    const seq = this.reqSeq;
    const ctrl = new AbortController();
    this.abortCtrl = ctrl;

    void fetcher(reqDocId, timeSec, ctrl.signal)
      .then((frame) => {
        if (this.destroyed || seq !== this.reqSeq || this.host.getActiveDocId() !== reqDocId) return;
        if (frame && frame.hasSpectrum) {
          this.frame = frame;
          this.frameDocId = reqDocId;
          this.host.onFrameReady(reqDocId, frame, this.host.isPlaying());
        }
      })
      .catch(() => {
        if (!this.destroyed && seq === this.reqSeq && this.lastReqTimeMs === timeMs) {
          this.lastReqTimeMs = -1;
        }
      })
      .finally(() => {
        if (this.destroyed || seq !== this.reqSeq) return;
        if (this.abortCtrl === ctrl) {
          this.abortCtrl = null;
        }
        this.inflight = false;
        if (
          this.pendingTimeSec !== null &&
          this.host.isSliceVisible() &&
          this.host.getActiveDocId() === reqDocId
        ) {
          const nextT = this.pendingTimeSec;
          this.pendingTimeSec = null;
          this.schedule(nextT, performance.now());
        }
      });
  }
}
