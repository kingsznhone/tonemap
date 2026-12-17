import type { FrequencyScale, TransformMode } from "../bridge/protocol";

export interface ShortcutHandlers {
  onEscape: () => boolean;
  onTogglePlay: () => void;
  onOpen: () => void;
  onExport: () => void;
  onSetScale: (scale: FrequencyScale) => void;
  onSetTransformMode: (mode: TransformMode) => void;
  onToggleHarmonics: () => void;
  onZoomTime: (factor: number) => void;
  onZoomFreq: (factor: number) => void;
  onResetZoom: () => void;
}

export function createShortcutHandler(h: ShortcutHandlers): (ev: KeyboardEvent) => void {
  return (ev: KeyboardEvent) => {
    if (
      ev.target instanceof HTMLInputElement ||
      ev.target instanceof HTMLSelectElement ||
      ev.target instanceof HTMLTextAreaElement
    ) {
      return;
    }

    const noMod = !ev.ctrlKey && !ev.metaKey && !ev.altKey;
    const ctrl = ev.ctrlKey || ev.metaKey;

    const blurToolbarButton = () => {
      if (document.activeElement instanceof HTMLButtonElement && document.activeElement.closest('[role="toolbar"]')) {
        document.activeElement.blur();
      }
    };

    if (ev.key === "Escape" && h.onEscape()) {
      ev.preventDefault();
      return;
    }
    if (ev.code === "Space") {
      ev.preventDefault();
      blurToolbarButton();
      h.onTogglePlay();
    } else if (ctrl && ev.key.toLowerCase() === "o") {
      ev.preventDefault();
      h.onOpen();
    } else if (ctrl && ev.key.toLowerCase() === "s") {
      ev.preventDefault();
      h.onExport();
    } else if (ctrl && (ev.key === "ArrowUp" || ev.key === "+" || ev.key === "=")) {
      ev.preventDefault();
      h.onZoomFreq(0.65);
    } else if (ctrl && (ev.key === "ArrowDown" || ev.key === "-")) {
      ev.preventDefault();
      h.onZoomFreq(1.55);
    } else if (ctrl && ev.key === "0") {
      ev.preventDefault();
      h.onResetZoom();
    } else if (ctrl && !ev.altKey && ev.key === "1") {
      ev.preventDefault();
      blurToolbarButton();
      h.onSetTransformMode("reassigned");
    } else if (ctrl && !ev.altKey && ev.key === "2") {
      ev.preventDefault();
      blurToolbarButton();
      h.onSetTransformMode("wavelet");
    } else if (ctrl && !ev.altKey && ev.key === "3") {
      ev.preventDefault();
      blurToolbarButton();
      h.onSetTransformMode("stft");
    } else if (ctrl && !ev.altKey && ev.key === "4") {
      ev.preventDefault();
      blurToolbarButton();
      h.onSetTransformMode("multires");
    } else if (noMod && ev.key === "1") {
      blurToolbarButton();
      h.onSetScale("mel");
    } else if (noMod && ev.key === "2") {
      blurToolbarButton();
      h.onSetScale("linear");
    } else if (noMod && ev.key === "3") {
      blurToolbarButton();
      h.onSetScale("log");
    } else if (noMod && ev.key.toLowerCase() === "h") {
      blurToolbarButton();
      h.onToggleHarmonics();
    } else if (noMod && ev.key === "0") {
      blurToolbarButton();
      h.onResetZoom();
    } else if (noMod && (ev.key === "+" || ev.key === "=")) {
      blurToolbarButton();
      h.onZoomTime(0.6);
    } else if (noMod && ev.key === "-") {
      blurToolbarButton();
      h.onZoomTime(1.65);
    }
  };
}
