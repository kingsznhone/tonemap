import { EN_DICT, ZH_CN_DICT, type Locale, type TranslationKey } from "./locales";

const STORAGE_KEY = "tonemap.locale";
const DICTIONARIES: Record<Locale, Record<TranslationKey, string>> = {
  "zh-CN": ZH_CN_DICT,
  en: EN_DICT,
};

function detectInitialLocale(): Locale {
  try {
    const saved = localStorage.getItem(STORAGE_KEY);
    if (saved === "zh-CN" || saved === "en") return saved;
  } catch {
    // ignore storage errors
  }
  return (navigator.language || "").toLowerCase().startsWith("zh") ? "zh-CN" : "en";
}

// Svelte 5 universal reactive state (.svelte.ts):
// Any component reading i18n.t(...) automatically re-renders when locale flips!
class I18nStore {
  locale = $state<Locale>(detectInitialLocale());

  constructor() {
    document.documentElement.lang = this.locale;
  }

  toggle(): Locale {
    this.locale = this.locale === "zh-CN" ? "en" : "zh-CN";
    document.documentElement.lang = this.locale;
    try {
      localStorage.setItem(STORAGE_KEY, this.locale);
    } catch {
      // ignore
    }
    return this.locale;
  }

  t(key: TranslationKey, vars?: Record<string, string | number>): string {
    let str = DICTIONARIES[this.locale][key] ?? EN_DICT[key];
    if (vars) {
      for (const [k, v] of Object.entries(vars)) {
        str = str.replaceAll(`{${k}}`, String(v));
      }
    }
    return str;
  }
}

export const i18n = new I18nStore();
export type { Locale, TranslationKey };
