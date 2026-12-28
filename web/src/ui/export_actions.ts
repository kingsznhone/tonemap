import type { TonemapClient } from "../bridge/client";
import { type AudioDocumentMeta, formatFreqHz, formatTimeSec, formatTimestampFull } from "../bridge/protocol";
import type { TranslationKey } from "../i18n/i18n.svelte";
import type { CrosshairReadout, SpectrogramRenderer } from "../renderer/spectrogram_renderer";

export type TranslateFn = (key: TranslationKey, vars?: Record<string, string | number>) => string;

export interface ExportActionDeps {
  renderer: SpectrogramRenderer | null;
  client: TonemapClient;
  isDemoMode: boolean;
  isWaveformMode?: boolean;
  activeDoc: AudioDocumentMeta | null;
  t: TranslateFn;
}

/** Exports the composite spectrogram or waveform canvas to a PNG file (native dialog or browser download). */
export async function exportPng(deps: ExportActionDeps): Promise<string | null> {
  const { activeDoc, renderer, client, isWaveformMode = false, t } = deps;
  if (!activeDoc || !renderer) return null;
  const dataUrl = await renderer.exportCompositePng();
  if (!dataUrl) return null;
  const fallbackName = isWaveformMode ? "waveform" : "spectrogram";
  const suffix = isWaveformMode ? "waveform" : "tonemap";
  const base = (activeDoc.filePath.split(/[\\/]/).pop() ?? fallbackName).replace(/\.[^.]+$/, "");
  if (client.isNativeHost) {
    try {
      const { savedPath } = await client.exportPng(`${base}-${suffix}.png`, dataUrl);
      return savedPath ? t("status.exported", { path: savedPath }) : null;
    } catch (err) {
      return t("status.exportFailed", {
        msg: err instanceof Error ? err.message : String(err),
      });
    }
  }
  const a = document.createElement("a");
  a.href = dataUrl;
  a.download = `${base}-${suffix}.png`;
  a.click();
  return t("status.downloaded");
}

/** Copies the composite spectrogram or waveform image to the system clipboard as `image/png`. */
export async function copySpectrogramImage(deps: ExportActionDeps): Promise<string | null> {
  const { activeDoc, renderer, isWaveformMode = false, t } = deps;
  if (!activeDoc || !renderer) return null;
  try {
    const blob = await renderer.exportCompositeBlob();
    if (!blob) throw new Error("Empty image");
    await navigator.clipboard.write([new ClipboardItem({ "image/png": blob })]);
    return t(isWaveformMode ? "status.waveImageCopied" : "status.imageCopied");
  } catch {
    return t("status.copyFailed");
  }
}

/** Copies a formatted `HH:MM:SS.mmm` timestamp to the system clipboard. */
export async function copyTimestamp(timeSec: number, t: TranslateFn): Promise<string> {
  const text = formatTimestampFull(timeSec);
  try {
    await navigator.clipboard.writeText(text);
    return t("status.timestampCopied", { time: text });
  } catch {
    return t("status.copyFailed");
  }
}

/** Formats a crosshair readout into clipboard text (pure helper exported for unit tests). */
export function formatCrosshairReadoutText(readout: CrosshairReadout, isWaveformMode = false): string {
  const hasAmp = readout.waveAmp !== undefined && readout.waveAmp !== null;
  if (isWaveformMode || hasAmp) {
    const timeStr = formatTimeSec(readout.timeSec, true);
    const dbStr =
      readout.db !== null
        ? `${readout.db > 0 ? "+" : ""}${readout.db.toFixed(1)} dBFS`
        : hasAmp
          ? "-∞ dBFS"
          : null;
    if (hasAmp) {
      const lane = readout.waveLane ? `${readout.waveLane}: ` : "";
      const ampStr = `${readout.waveAmp! > 0 ? "+" : ""}${readout.waveAmp!.toFixed(4)}`;
      return `${timeStr} | ${lane}${ampStr} | ${dbStr ?? "-∞ dBFS"}`;
    }
    return dbStr ? `${timeStr} | ${dbStr}` : timeStr;
  }
  const dbStr = readout.db !== null ? `${readout.db.toFixed(1)} dBFS` : "— dBFS";
  return `${formatTimeSec(readout.timeSec, true)} | ${formatFreqHz(readout.freqHz)} (${readout.pitch}) | ${dbStr}`;
}

/** Copies the formatted crosshair readout to the system clipboard (amplitude+dBFS in waveform mode, freq+pitch+dBFS in spectrogram mode). */
export async function copyReadout(
  readout: CrosshairReadout,
  t: TranslateFn,
  isWaveformMode = false,
): Promise<string> {
  const text = formatCrosshairReadoutText(readout, isWaveformMode);
  try {
    await navigator.clipboard.writeText(text);
    return t("status.readoutCopied");
  } catch {
    return t("status.copyFailed");
  }
}
