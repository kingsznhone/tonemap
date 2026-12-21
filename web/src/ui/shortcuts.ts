import type { FrequencyScale } from "../bridge/protocol";

interface ShortcutHandlers {
  onEscape: () => boolean;
  onTogglePlay: () => void;
  onToggleLoop: () => void;
  onOpen: () => void;
  onExport: () => void;
  onSetScale: (scale: FrequencyScale) => void;
  onToggleTransformFamily: () => void;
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

    const isPlusKey = ev.code === "Equal" || ev.code === "NumpadAdd" || ev.key === "+" || ev.key === "=";
    const isMinusKey = ev.code === "Minus" || ev.code === "NumpadSubtract" || ev.key === "-" || ev.key === "_";
    const isZeroKey = ev.code === "Digit0" || ev.code === "Numpad0" || ev.key === "0";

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
    } else if (ctrl && (ev.key === "ArrowUp" || isPlusKey)) {
      ev.preventDefault();
      h.onZoomFreq(0.65);
    } else if (ctrl && (ev.key === "ArrowDown" || isMinusKey)) {
      ev.preventDefault();
      h.onZoomFreq(1.55);
    } else if (ctrl && isZeroKey) {
      ev.preventDefault();
      h.onResetZoom();
    } else if (noMod && ev.key === "1") {
      blurToolbarButton();
      h.onSetScale("mel");
    } else if (noMod && ev.key === "2") {
      blurToolbarButton();
      h.onSetScale("linear");
    } else if (noMod && ev.key === "3") {
      blurToolbarButton();
      h.onSetScale("log");
    } else if (noMod && ev.key.toLowerCase() === "t") {
      ev.preventDefault();
      blurToolbarButton();
      h.onToggleTransformFamily();
    } else if (noMod && ev.key.toLowerCase() === "h") {
      blurToolbarButton();
      h.onToggleHarmonics();
    } else if (noMod && ev.key.toLowerCase() === "r") {
      ev.preventDefault();
      blurToolbarButton();
      h.onToggleLoop();
    } else if (noMod && isZeroKey) {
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
