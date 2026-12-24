import type { PlaybackClockAnchor } from "../bridge/protocol";

export type AnchorUpdateResult = "ignored" | "smoothed" | "updated";

/**
 * Owns playback clock state: native audio anchor, anchor drift smoothing,
 * playhead extrapolation, and A-B loop range clamping/wrapping.
 */
export class PlaybackClock {
  private anchor: PlaybackClockAnchor | null = null;
  private localAnchorMs = 0;
  private _playheadSec = 0;
  private _loopRange: [number, number] | null = null;
  private _loopEnabled = false;

  get isPlaying(): boolean {
    return Boolean(this.anchor?.playing);
  }

  get playheadSec(): number {
    return this._playheadSec;
  }

  set playheadSec(sec: number) {
    this._playheadSec = sec;
  }

  get loopRange(): [number, number] | null {
    return this._loopRange;
  }

  get loopEnabled(): boolean {
    return this._loopEnabled;
  }

  setLoopEnabled(enabled: boolean): void {
    this._loopEnabled = enabled;
  }

  setLoopRange(range: [number, number] | null): void {
    this._loopRange = range;
  }

  /** Resets document-scoped playback state while preserving the user's loop toggle. */
  reset(): void {
    this.anchor = null;
    this.localAnchorMs = 0;
    this._playheadSec = 0;
    this._loopRange = null;
  }

  /**
   * Applies a native playback clock anchor with monotonic staleness rejection
   * and < 15 ms jitter drift smoothing during active playback.
   */
  setAnchor(anchor: PlaybackClockAnchor, durationSec: number, nowMs: number): AnchorUpdateResult {
    // Ignore stale async playback.sync events generated before a newer play()/seek() RPC anchor
    if (
      this.anchor &&
      anchor.hostMonoMs > 0 &&
      this.anchor.hostMonoMs > 0 &&
      anchor.hostMonoMs < this.anchor.hostMonoMs
    ) {
      return "ignored";
    }
    if (this.anchor?.playing && anchor.playing) {
      const extrapolated = this.extrapolate(nowMs, durationSec);
      if (Math.abs(extrapolated - anchor.audioTimeSec) < 0.015) {
        this.anchor = { ...anchor, audioTimeSec: (extrapolated + anchor.audioTimeSec) * 0.5 };
        this.localAnchorMs = nowMs;
        return "smoothed";
      }
    }
    this.anchor = anchor;
    this.localAnchorMs = nowMs;
    this._playheadSec = anchor.audioTimeSec;
    return "updated";
  }

  /**
   * Clamps a manual seek/playhead position against optional duration and active loop bounds,
   * and holds the anchor paused at the resolved target while native seek/prime finishes.
   */
  holdAt(timeSec: number, nowMs: number, durationSec?: number): number {
    let t = durationSec !== undefined ? Math.max(0, Math.min(durationSec, timeSec)) : timeSec;
    if (
      this._loopEnabled &&
      this._loopRange &&
      this._loopRange[1] > this._loopRange[0] &&
      (t < this._loopRange[0] || t >= this._loopRange[1])
    ) {
      t = this._loopRange[0];
    }
    this._playheadSec = t;
    if (this.anchor) {
      this.anchor = { ...this.anchor, audioTimeSec: t, playing: false };
      this.localAnchorMs = nowMs;
    }
    return t;
  }

  /** Extrapolates the current playhead timestamp in seconds without mutating state. */
  extrapolate(nowMs: number, durationSec: number): number {
    if (!this.anchor) return this._playheadSec;
    if (!this.anchor.playing) return this.anchor.audioTimeSec;
    const dt = Math.max(0, (nowMs - this.localAnchorMs) / 1000.0);
    let t = this.anchor.audioTimeSec + dt * this.anchor.playbackRate;
    if (this._loopRange && this._loopRange[1] > this._loopRange[0]) {
      const [a, b] = this._loopRange;
      const span = b - a;
      if (this._loopEnabled) {
        if (t < a) t = a;
        else if (t >= b) t = a + ((t - a) % span);
      } else if (this.anchor.audioTimeSec < b && t > b) {
        t = b;
      } else if (durationSec > 0 && t > durationSec) {
        t = durationSec;
      }
    } else if (durationSec > 0) {
      if (this._loopEnabled) {
        if (t >= durationSec) t = t % durationSec;
      } else if (t > durationSec) {
        t = durationSec;
      }
    }
    return t;
  }

  /** Advances and stores `playheadSec` when playing; returns the current playhead. */
  advance(nowMs: number, durationSec: number): number {
    if (this.anchor?.playing) {
      this._playheadSec = this.extrapolate(nowMs, durationSec);
    }
    return this._playheadSec;
  }
}
