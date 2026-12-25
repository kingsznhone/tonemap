import type { FrequencyScale } from "../bridge/protocol";

export type ChannelMonitorTarget = "mono_mix" | "left" | "right" | "mid" | "side";

interface ShortcutHandlers {
  onEscape: () => boolean;
  onTogglePlay: () => void;
  onToggleLoop: () => void;
  onToggleFollow?: () => void;
  onToggleFollowMode?: () => void;
  onExport: () => void;
  onSetScale: (scale: FrequencyScale) => void;
  onToggleTransformFamily: () => void;
  onToggleHarmonics: () => void;
  onToggleHarmonicSnap?: () => void;
  onPinHarmonics?: () => void;
  onToggleGrid?: () => void;
  onSelectChannelMonitor?: (mode: ChannelMonitorTarget) => void;
  onToggleStereoPan?: () => void;
  onToggleSliceViewMode?: () => void;
  onToggleMainViewMode?: () => void;
  onToggleWaveStrip?: () => void;
  onToggleSlice?: () => void;
  onToggleInspector?: () => void;
  onPanTime?: (fraction: number) => void;
  onPanFreq?: (fraction: number) => void;
  onSeekDelta?: (deltaSec: number) => void;
  onZoomTime: (factor: number) => void;
  onZoomFreq: (factor: number) => void;
  onResetZoom: () => void;
}

function hasOpenPopover(target: EventTarget | null): boolean {
  try {
    if (
      typeof Element !== "undefined" &&
      target instanceof Element &&
      target.closest("[popover]:popover-open")
    ) {
      return true;
    }
    if (typeof document !== "undefined" && document.querySelector("[popover]:popover-open")) {
      return true;
    }
  } catch {
    // Ignore engines without :popover-open selector support
  }
  return false;
}

export function createShortcutHandler(h: ShortcutHandlers): (ev: KeyboardEvent) => void {
  return (ev: KeyboardEvent) => {
    if (typeof Element !== "undefined" && ev.target instanceof Element && ev.target.closest("dialog[open]")) {
      return;
    }
    if (hasOpenPopover(ev.target)) {
      return;
    }

    const noMod = !ev.ctrlKey && !ev.metaKey && !ev.altKey;
    const ctrl = ev.ctrlKey || ev.metaKey;
    const altOnly = ev.altKey && !ctrl;

    // Prevent Tab / Shift+Tab from cycling browser focus; bare Tab toggles Spectrogram <-> Waveform
    if (ev.key === "Tab" && noMod) {
      ev.preventDefault();
      if (!ev.shiftKey && !ev.repeat) {
        h.onToggleMainViewMode?.();
      }
      return;
    }

    if (ev.target instanceof HTMLSelectElement || ev.target instanceof HTMLTextAreaElement) {
      return;
    }

    if (ev.target instanceof HTMLInputElement) {
      if (ev.target.type !== "range") {
        return;
      }
      // Keep native keyboard nudging when a range slider is Tab-focused,
      // while letting all other global shortcuts (Space, F, R, I/O/P, etc.) pass through.
      if (
        noMod &&
        !ev.shiftKey &&
        (ev.key === "ArrowLeft" ||
          ev.key === "ArrowRight" ||
          ev.key === "ArrowUp" ||
          ev.key === "ArrowDown" ||
          ev.key === "Home" ||
          ev.key === "End" ||
          ev.key === "PageUp" ||
          ev.key === "PageDown")
      ) {
        return;
      }
    }

    const blurToolbarButton = () => {
      if (
        document.activeElement instanceof HTMLButtonElement &&
        document.activeElement.closest('[role="toolbar"]')
      ) {
        document.activeElement.blur();
      } else if (
        document.activeElement instanceof HTMLInputElement &&
        document.activeElement.type === "range"
      ) {
        document.activeElement.blur();
      }
    };

    const isPlusKey = ev.code === "Equal" || ev.code === "NumpadAdd" || ev.key === "+" || ev.key === "=";
    const isMinusKey =
      ev.code === "Minus" || ev.code === "NumpadSubtract" || ev.key === "-" || ev.key === "_";
    const isZeroKey = ev.code === "Digit0" || ev.code === "Numpad0" || ev.key === "0";

    if (ev.key === "Alt") {
      // Prevent Chromium/WebView2 from shifting keyboard focus to its invisible browser menu bar
      // on bare Alt press/release (while keeping ev.altKey active for Alt+Drag box-select).
      ev.preventDefault();
      return;
    }

    if (ev.key === "Escape") {
      if (!ev.repeat && h.onEscape()) {
        ev.preventDefault();
      }
      return;
    }
    const inToolbar =
      typeof Element !== "undefined" &&
      ev.target instanceof Element &&
      Boolean(ev.target.closest('[role="toolbar"]'));

    if (ev.code === "Space") {
      ev.preventDefault();
      if (ev.repeat) return;
      blurToolbarButton();
      h.onTogglePlay();
    } else if (ctrl && !ev.shiftKey && !ev.altKey && (ev.code === "KeyS" || ev.key.toLowerCase() === "s")) {
      ev.preventDefault();
      if (ev.repeat) return;
      h.onExport();
    } else if (altOnly && ev.key === "ArrowUp") {
      ev.preventDefault();
      blurToolbarButton();
      h.onZoomFreq(0.65);
    } else if (altOnly && ev.key === "ArrowDown") {
      ev.preventDefault();
      blurToolbarButton();
      h.onZoomFreq(1.55);
    } else if (altOnly && ev.key === "ArrowRight") {
      ev.preventDefault();
      blurToolbarButton();
      h.onZoomTime(0.6);
    } else if (altOnly && ev.key === "ArrowLeft") {
      ev.preventDefault();
      blurToolbarButton();
      h.onZoomTime(1.65);
    } else if (ctrl && h.onPanTime && ev.key === "ArrowLeft") {
      ev.preventDefault();
      blurToolbarButton();
      h.onPanTime(ev.shiftKey ? -0.03 : -0.15);
    } else if (ctrl && h.onPanTime && ev.key === "ArrowRight") {
      ev.preventDefault();
      blurToolbarButton();
      h.onPanTime(ev.shiftKey ? 0.03 : 0.15);
    } else if (ctrl && h.onPanFreq && ev.key === "ArrowUp") {
      ev.preventDefault();
      blurToolbarButton();
      h.onPanFreq(ev.shiftKey ? 0.03 : 0.15);
    } else if (ctrl && h.onPanFreq && ev.key === "ArrowDown") {
      ev.preventDefault();
      blurToolbarButton();
      h.onPanFreq(ev.shiftKey ? -0.03 : -0.15);
    } else if (ctrl && h.onToggleHarmonicSnap && (ev.code === "KeyH" || ev.key.toLowerCase() === "h")) {
      ev.preventDefault();
      if (ev.repeat) return;
      blurToolbarButton();
      h.onToggleHarmonicSnap();
    } else if (ctrl && isZeroKey) {
      ev.preventDefault();
      if (ev.repeat) return;
      h.onResetZoom();
    } else if (noMod && ev.key === "1") {
      if (ev.repeat) return;
      blurToolbarButton();
      h.onSetScale("mel");
    } else if (noMod && ev.key === "2") {
      if (ev.repeat) return;
      blurToolbarButton();
      h.onSetScale("linear");
    } else if (noMod && ev.key === "3") {
      if (ev.repeat) return;
      blurToolbarButton();
      h.onSetScale("log");
    } else if (noMod && !ev.shiftKey && (ev.code === "KeyT" || ev.key.toLowerCase() === "t")) {
      ev.preventDefault();
      if (ev.repeat) return;
      blurToolbarButton();
      h.onToggleTransformFamily();
    } else if (
      noMod &&
      !ev.shiftKey &&
      h.onToggleGrid &&
      (ev.code === "KeyG" || ev.key.toLowerCase() === "g")
    ) {
      ev.preventDefault();
      if (ev.repeat) return;
      blurToolbarButton();
      h.onToggleGrid();
    } else if (noMod && !ev.shiftKey && (ev.code === "KeyH" || ev.key.toLowerCase() === "h")) {
      if (ev.repeat) return;
      blurToolbarButton();
      h.onToggleHarmonics();
    } else if (
      noMod &&
      ev.shiftKey &&
      h.onPinHarmonics &&
      (ev.code === "KeyH" || ev.key.toLowerCase() === "h")
    ) {
      ev.preventDefault();
      if (ev.repeat) return;
      blurToolbarButton();
      h.onPinHarmonics();
    } else if (noMod && !ev.shiftKey && (ev.code === "KeyR" || ev.key.toLowerCase() === "r")) {
      ev.preventDefault();
      if (ev.repeat) return;
      blurToolbarButton();
      h.onToggleLoop();
    } else if (
      noMod &&
      !ev.shiftKey &&
      h.onToggleFollow &&
      (ev.code === "KeyF" || ev.key.toLowerCase() === "f")
    ) {
      ev.preventDefault();
      if (ev.repeat) return;
      blurToolbarButton();
      h.onToggleFollow();
    } else if (
      noMod &&
      ev.shiftKey &&
      h.onToggleFollowMode &&
      (ev.code === "KeyF" || ev.key.toLowerCase() === "f")
    ) {
      ev.preventDefault();
      if (ev.repeat) return;
      blurToolbarButton();
      h.onToggleFollowMode();
    } else if (noMod && !ev.shiftKey && h.onSelectChannelMonitor && ev.code === "KeyW") {
      ev.preventDefault();
      if (ev.repeat) return;
      blurToolbarButton();
      h.onSelectChannelMonitor("mid");
    } else if (noMod && !ev.shiftKey && h.onSelectChannelMonitor && ev.code === "KeyA") {
      ev.preventDefault();
      if (ev.repeat) return;
      blurToolbarButton();
      h.onSelectChannelMonitor("left");
    } else if (noMod && !ev.shiftKey && h.onSelectChannelMonitor && ev.code === "KeyS") {
      ev.preventDefault();
      if (ev.repeat) return;
      blurToolbarButton();
      h.onSelectChannelMonitor("mono_mix");
    } else if (noMod && !ev.shiftKey && h.onSelectChannelMonitor && ev.code === "KeyD") {
      ev.preventDefault();
      if (ev.repeat) return;
      blurToolbarButton();
      h.onSelectChannelMonitor("right");
    } else if (noMod && !ev.shiftKey && h.onSelectChannelMonitor && ev.code === "KeyX") {
      ev.preventDefault();
      if (ev.repeat) return;
      blurToolbarButton();
      h.onSelectChannelMonitor("side");
    } else if (
      noMod &&
      !ev.shiftKey &&
      h.onToggleStereoPan &&
      (ev.code === "KeyV" || ev.key.toLowerCase() === "v")
    ) {
      ev.preventDefault();
      if (ev.repeat) return;
      blurToolbarButton();
      h.onToggleStereoPan();
    } else if (
      noMod &&
      !ev.shiftKey &&
      h.onToggleSliceViewMode &&
      (ev.code === "KeyC" || ev.key.toLowerCase() === "c")
    ) {
      ev.preventDefault();
      if (ev.repeat) return;
      blurToolbarButton();
      h.onToggleSliceViewMode();
    } else if (
      noMod &&
      !ev.shiftKey &&
      h.onToggleWaveStrip &&
      (ev.code === "KeyI" || ev.key.toLowerCase() === "i")
    ) {
      ev.preventDefault();
      if (ev.repeat) return;
      blurToolbarButton();
      h.onToggleWaveStrip();
    } else if (
      noMod &&
      !ev.shiftKey &&
      h.onToggleSlice &&
      (ev.code === "KeyO" || ev.key.toLowerCase() === "o")
    ) {
      ev.preventDefault();
      if (ev.repeat) return;
      blurToolbarButton();
      h.onToggleSlice();
    } else if (
      noMod &&
      !ev.shiftKey &&
      h.onToggleInspector &&
      (ev.code === "KeyP" || ev.key.toLowerCase() === "p")
    ) {
      ev.preventDefault();
      if (ev.repeat) return;
      blurToolbarButton();
      h.onToggleInspector();
    } else if (noMod && !(inToolbar && !ev.shiftKey) && h.onSeekDelta && ev.key === "ArrowLeft") {
      ev.preventDefault();
      blurToolbarButton();
      h.onSeekDelta(ev.shiftKey ? -1 : -5);
    } else if (noMod && !(inToolbar && !ev.shiftKey) && h.onSeekDelta && ev.key === "ArrowRight") {
      ev.preventDefault();
      blurToolbarButton();
      h.onSeekDelta(ev.shiftKey ? 1 : 5);
    } else if (noMod && isZeroKey) {
      if (ev.repeat) return;
      blurToolbarButton();
      h.onResetZoom();
    } else if (noMod && isPlusKey) {
      blurToolbarButton();
      h.onZoomTime(0.6);
    } else if (noMod && isMinusKey) {
      blurToolbarButton();
      h.onZoomTime(1.65);
    }
  };
}
