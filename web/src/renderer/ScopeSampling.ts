/** Suppress identical scope requests, including a stationary hover during playback. */
export class ScopeSamplingGate {
  private docId: string | null = null;
  private timeSec = -1;
  private playing = false;
  private visible = false;
  private filterKey = "";
  private lastRequestMs = -Infinity;

  invalidate(): void {
    this.docId = null;
  }

  shouldRequest(
    docId: string,
    timeSec: number,
    playing: boolean,
    visible: boolean,
    nowMs: number,
    filterKey = "",
  ): boolean {
    if (!visible) {
      this.visible = false;
      return false;
    }
    const changed = docId !== this.docId || filterKey !== this.filterKey;
    const moved = Math.abs(timeSec - this.timeSec) > 0.004;
    const needsFrame = changed || moved || playing !== this.playing || !this.visible;
    if (!needsFrame || (!changed && nowMs - this.lastRequestMs < (playing ? 16 : 33))) return false;
    this.docId = docId;
    this.timeSec = timeSec;
    this.playing = playing;
    this.visible = true;
    this.filterKey = filterKey;
    this.lastRequestMs = nowMs;
    return true;
  }
}

/** Slow requests may legitimately lag a moving playhead. Seeks must discard old responses. */
export function scopeResponseMatches(
  requestedTime: number,
  currentTime: number,
  elapsedSec: number,
  continuedPlayback: boolean,
): boolean {
  const delta = currentTime - requestedTime;
  return Math.abs(delta) <= 0.1 || (continuedPlayback && Math.abs(delta - elapsedSec) <= 0.1);
}
