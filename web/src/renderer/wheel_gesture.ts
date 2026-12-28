export type WheelGestureKind = "pinch" | "touchpad_pan" | "mouse_wheel";

export interface WheelSample {
  deltaX: number;
  deltaY: number;
  deltaMode: number;
  ctrlKey: boolean;
  wheelDeltaX?: number;
  wheelDeltaY?: number;
}

/**
 * Computes continuous zoom factor for a Chromium/WebView2 Precision Touchpad pinch event
 * (`ctrlKey: true`, fractional `deltaY` ~ ±0.05..±10, ~120-240 Hz).
 * Negative `deltaY` (finger spread) -> factor < 1 (zoom in); positive `deltaY` (pinch) -> factor > 1 (zoom out).
 */
export function computePinchZoomFactor(deltaY: number): number {
  const clamped = Math.max(-40, Math.min(40, deltaY));
  return Math.exp(clamped * 0.015);
}

/** True when a `ctrlKey` wheel event comes from a continuous touchpad pinch rather than a physical mouse Ctrl+detent. */
export function isContinuousPinchDelta(sample: Pick<WheelSample, "deltaY" | "deltaMode">): boolean {
  if (sample.deltaMode !== 0) return false;
  const absY = Math.abs(sample.deltaY);
  return absY > 0 && absY < 40;
}

/**
 * Classifies incoming DOM `WheelEvent`s into touchpad pinch, touchpad 2-finger pan, or discrete mouse wheel
 * across all Windows DPI scales (100% / 125% / 150% / 200%).
 *
 * Key Windows Chromium/WebView2 invariants (verified on Precision Touchpad + 150% DPI mouse):
 * - Pinch: `ctrlKey === true` with fractional `deltaY` (even though Chromium still fills `wheelDeltaY = ±120`).
 * - Mouse detent: `ctrlKey === false`, `deltaX === 0`, `wheelDeltaY` is an exact non-zero multiple of 120,
 *   `|deltaY| >= 40` (e.g. 166.67 at 150% DPI 5-line, 66.67 at 150% 3-line, 100 at 100% 3-line),
 *   and `wheelDeltaY` does NOT equal `-deltaY`.
 * - Touchpad 2-finger pan: either `deltaX !== 0`, or `wheelDeltaY === -deltaY` (pixel-matched),
 *   or small continuous `|deltaY| < 40`.
 * - Session hysteresis (180 ms) keeps fast touchpad momentum locked as `touchpad_pan` even if a fast frame
 *   briefly hits a large `deltaY`.
 */
export class WheelGestureClassifier {
  private lastKind: WheelGestureKind = "mouse_wheel";
  private lastTimeMs = -1e9;
  private static readonly SESSION_MS = 180;

  reset(): void {
    this.lastKind = "mouse_wheel";
    this.lastTimeMs = -1e9;
  }

  classify(sample: WheelSample, nowMs: number): WheelGestureKind {
    const inSession = nowMs - this.lastTimeMs <= WheelGestureClassifier.SESSION_MS;
    const prevKind = inSession ? this.lastKind : null;
    this.lastTimeMs = nowMs;

    if (sample.ctrlKey) {
      this.lastKind = "pinch";
      return "pinch";
    }

    if (sample.deltaMode !== 0) {
      this.lastKind = "mouse_wheel";
      return "mouse_wheel";
    }

    const absX = Math.abs(sample.deltaX);
    const absY = Math.abs(sample.deltaY);
    if (absX > 0) {
      this.lastKind = "touchpad_pan";
      return "touchpad_pan";
    }

    const wdY = typeof sample.wheelDeltaY === "number" ? sample.wheelDeltaY : 0;
    const isExact120 = wdY !== 0 && Math.abs(wdY) % 120 === 0;
    const isLargeStep = absY >= 40;
    const isPixelMatchedWd = wdY !== 0 && Math.abs(wdY + sample.deltaY) <= 1.5;

    // Hardware mouse detent: exact ±120*k wheelDeltaY that differs from pixel deltaY
    if (isExact120 && !isPixelMatchedWd && isLargeStep) {
      this.lastKind = "mouse_wheel";
      return "mouse_wheel";
    }

    if (prevKind === "touchpad_pan" || isPixelMatchedWd || absY < 40) {
      this.lastKind = "touchpad_pan";
      return "touchpad_pan";
    }

    this.lastKind = "mouse_wheel";
    return "mouse_wheel";
  }
}
