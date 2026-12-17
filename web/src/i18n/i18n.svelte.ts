import {
  DICTIONARIES,
  EN_DICT,
  LOCALE_OPTIONS,
  SUPPORTED_LOCALES,
  type Locale,
  type LocaleOption,
  type TranslationKey,
} from "./locales";

const STORAGE_KEY = "tonemap.locale";

function isSupportedLocale(value: string | null): value is Locale {
  return value !== null && (SUPPORTED_LOCALES as readonly string[]).includes(value);
}

function matchLocaleTag(tag: string): Locale | null {
  const norm = tag.trim().toLowerCase().replaceAll("_", "-");
  if (!norm) return null;
  if (norm === "zh-tw" || norm === "zh-hk" || norm === "zh-mo" || norm.startsWith("zh-hant")) {
    return "zh-TW";
  }
  if (norm.startsWith("zh")) return "zh-CN";
  if (norm.startsWith("ja")) return "ja";
  if (norm.startsWith("ko")) return "ko";
  if (norm.startsWith("de")) return "de";
  if (norm.startsWith("fr")) return "fr";
  if (norm.startsWith("es")) return "es";
  if (norm.startsWith("en")) return "en";
  return null;
}

function detectInitialLocale(): Locale {
  try {
    const saved = localStorage.getItem(STORAGE_KEY);
    if (isSupportedLocale(saved)) return saved;
  } catch {
    // ignore storage errors
  }

  // Inspect OS / browser language preference list in priority order; fall back to English if unsupported
  const candidates: string[] = [];
  if (Array.isArray(navigator.languages)) candidates.push(...navigator.languages);
  if (navigator.language) candidates.push(navigator.language);

  for (const tag of candidates) {
    const matched = matchLocaleTag(tag);
    if (matched) return matched;
  }
  return "en";
}

// Svelte 5 universal reactive state (.svelte.ts):
// Any component reading i18n.t(...) automatically re-renders when locale changes!
class I18nStore {
  locale = $state<Locale>(detectInitialLocale());
  readonly options: readonly LocaleOption[] = LOCALE_OPTIONS;

  constructor() {
    document.documentElement.lang = this.locale;
  }

  get currentOption(): LocaleOption {
    return LOCALE_OPTIONS.find((o) => o.id === this.locale) ?? LOCALE_OPTIONS[2]!;
  }

  setLocale(next: Locale): Locale {
    if (!isSupportedLocale(next)) next = "en";
    this.locale = next;
    document.documentElement.lang = next;
    try {
      localStorage.setItem(STORAGE_KEY, next);
    } catch {
      // ignore storage errors
    }
    return next;
  }

  t(key: TranslationKey, vars?: Record<string, string | number>): string {
    let str = DICTIONARIES[this.locale]?.[key] ?? EN_DICT[key];
    if (vars) {
      for (const [k, v] of Object.entries(vars)) {
        str = str.replaceAll(`{${k}}`, String(v));
      }
    }
    return str;
  }
}

export const i18n = new I18nStore();
export type { Locale, LocaleOption, TranslationKey };
