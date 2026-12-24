import { type AudioMetrics, type SelectionMetrics, formatFreqHz, formatTimeSec } from "../bridge/protocol";
import { i18n } from "../i18n/i18n.svelte";
import type { SelectionBox } from "../renderer/spectrogram_renderer";

/** Formats the active time-range / bandpass-solo status banner label. */
export function formatSoloLabel(soloBox: SelectionBox | null, emptyLabel = ""): string {
  if (!soloBox) return emptyLabel;
  if (soloBox.hasFreqBand) {
    return i18n.t("status.bandpassActive", {
      f0: formatFreqHz(soloBox.f0),
      f1: formatFreqHz(soloBox.f1),
      t0: formatTimeSec(soloBox.t0, true),
      t1: formatTimeSec(soloBox.t1, true),
    });
  }
  return i18n.t("status.timeSelectActive", {
    t0: formatTimeSec(soloBox.t0, true),
    t1: formatTimeSec(soloBox.t1, true),
  });
}

/** Returns true when either the document metadata or computed metrics report floating-point PCM samples. */
export function isEffectiveFloatPcm(
  isFloatPcm: boolean,
  metrics: AudioMetrics | null,
  selectionMetrics: SelectionMetrics | null,
): boolean {
  return Boolean(isFloatPcm || metrics?.isFloatPcm || selectionMetrics?.isFloatPcm);
}
