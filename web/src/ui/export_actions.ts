import type { TonemapClient } from "../bridge/client";
import { type AudioDocumentMeta, formatFreqHz, formatTimeSec, formatTimestampFull } from "../bridge/protocol";
import type { TranslationKey } from "../i18n/i18n.svelte";
import type { CrosshairReadout, SpectrogramRenderer } from "../renderer/spectrogram_renderer";

export type TranslateFn = (key: TranslationKey, vars?: Record<string, string | number>) => string;

export interface ExportActionDeps {
  renderer: SpectrogramRenderer | null;
  client: TonemapClient;
  isDemoMode: boolean;
  activeDoc: AudioDocumentMeta | null;
  t: TranslateFn;
}

/** Exports the composite spectrogram canvas to a PNG file (native dialog or browser download). */
export async function exportPng(deps: ExportActionDeps): Promise<string | null> {
  const { activeDoc, renderer, client, t } = deps;
  if (!activeDoc || !renderer) return null;
  const dataUrl = await renderer.exportCompositePng();
  if (!dataUrl) return null;
  const base = (activeDoc.filePath.split(/[\\/]/).pop() ?? "spectrogram").replace(/\.[^.]+$/, "");
  if (client.isNativeHost) {
    try {
      const { savedPath } = await client.exportPng(`${base}-tonemap.png`, dataUrl);
      return savedPath ? t("status.exported", { path: savedPath }) : null;
    } catch (err) {
      return t("status.exportFailed", {
        msg: err instanceof Error ? err.message : String(err),
      });
    }
  }
  const a = document.createElement("a");
  a.href = dataUrl;
  a.download = `${base}-tonemap.png`;
  a.click();
  return t("status.downloaded");
}

/** Copies the composite spectrogram image to the system clipboard as `image/png`. */
export async function copySpectrogramImage(deps: ExportActionDeps): Promise<string | null> {
  const { activeDoc, renderer, t } = deps;
  if (!activeDoc || !renderer) return null;
  try {
    const blob = await renderer.exportCompositeBlob();
    if (!blob) throw new Error("Empty image");
    await navigator.clipboard.write([new ClipboardItem({ "image/png": blob })]);
    return t("status.imageCopied");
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

/** Copies the formatted crosshair readout (`time | freq (pitch) | dBFS`) to the system clipboard. */
export async function copyReadout(readout: CrosshairReadout, t: TranslateFn): Promise<string> {
  const dbStr = readout.db !== null ? `${readout.db.toFixed(1)} dBFS` : "— dBFS";
  const text = `${formatTimeSec(readout.timeSec, true)} | ${formatFreqHz(readout.freqHz)} (${readout.pitch}) | ${dbStr}`;
  try {
    await navigator.clipboard.writeText(text);
    return t("status.readoutCopied");
  } catch {
    return t("status.copyFailed");
  }
}
