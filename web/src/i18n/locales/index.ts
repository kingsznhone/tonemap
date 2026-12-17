import { DE_DICT } from "./de";
import { EN_DICT, type TranslationKey } from "./en";
import { ES_DICT } from "./es";
import { FR_DICT } from "./fr";
import { JA_DICT } from "./ja";
import { KO_DICT } from "./ko";
import { ZH_CN_DICT } from "./zh-CN";
import { ZH_TW_DICT } from "./zh-TW";

export type Locale = "en" | "zh-CN" | "zh-TW" | "ja" | "ko" | "de" | "fr" | "es";
export type { TranslationKey };

export interface LocaleOption {
  id: Locale;
  nativeLabel: string;
  shortLabel: string;
}

export const LOCALE_OPTIONS: readonly LocaleOption[] = [
  { id: "zh-CN", nativeLabel: "简体中文", shortLabel: "简中" },
  { id: "zh-TW", nativeLabel: "繁體中文", shortLabel: "繁中" },
  { id: "en", nativeLabel: "English", shortLabel: "EN" },
  { id: "ja", nativeLabel: "日本語", shortLabel: "日本語" },
  { id: "ko", nativeLabel: "한국어", shortLabel: "한국어" },
  { id: "de", nativeLabel: "Deutsch", shortLabel: "DE" },
  { id: "fr", nativeLabel: "Français", shortLabel: "FR" },
  { id: "es", nativeLabel: "Español", shortLabel: "ES" },
] as const;

export const DICTIONARIES: Record<Locale, Record<TranslationKey, string>> = {
  en: EN_DICT,
  "zh-CN": ZH_CN_DICT,
  "zh-TW": ZH_TW_DICT,
  ja: JA_DICT,
  ko: KO_DICT,
  de: DE_DICT,
  fr: FR_DICT,
  es: ES_DICT,
};

export const SUPPORTED_LOCALES: readonly Locale[] = LOCALE_OPTIONS.map((o) => o.id);

export { EN_DICT };
