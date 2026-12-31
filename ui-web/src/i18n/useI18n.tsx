import {
  createContext,
  useCallback,
  useContext,
  useEffect,
  useMemo,
  useState,
  type ReactNode,
} from "react";

export interface LocaleOption {
  code: string;
  label: string;
}

// eslint-disable-next-line react-refresh/only-export-components
export const SUPPORTED_LOCALES: LocaleOption[] = [
  { code: "en", label: "English (en)" },
  { code: "id", label: "Bahasa Indonesia (id)" },
  { code: "es", label: "Espanol (es)" },
  { code: "fr", label: "Francais (fr)" },
  { code: "de", label: "Deutsch (de)" },
  { code: "it", label: "Italiano (it)" },
  { code: "pt", label: "Portugues (pt)" },
  { code: "nl", label: "Nederlands (nl)" },
  { code: "ru", label: "Russian (ru)" },
  { code: "vi", label: "Tieng Viet (vi)" },
  { code: "ja", label: "Japanese (ja)" },
  { code: "ko", label: "Korean (ko)" },
  { code: "zh", label: "Chinese (zh)" },
];

type FlatDict = Record<string, string>;

function flattenLocaleJson(
  obj: unknown,
  prefix = "",
  out: FlatDict = {}
): FlatDict {
  if (!obj || typeof obj !== "object") return out;
  for (const [k, v] of Object.entries(obj as Record<string, unknown>)) {
    const full = prefix ? `${prefix}.${k}` : k;
    if (typeof v === "string") {
      out[full] = v;
    } else if (v && typeof v === "object" && !Array.isArray(v)) {
      flattenLocaleJson(v, full, out);
    }
  }
  return out;
}

function humanizeKey(key: string): string {
  const leaf = key.includes(".") ? key.slice(key.lastIndexOf(".") + 1) : key;
  return leaf
    .split("_")
    .filter(Boolean)
    .map((part) => part.charAt(0).toUpperCase() + part.slice(1))
    .join(" ");
}

const LOCALE_CACHE = new Map<string, FlatDict>();

async function fetchLocaleDict(code: string): Promise<FlatDict> {
  const cached = LOCALE_CACHE.get(code);
  if (cached) return cached;

  const baseUrl =
    typeof window !== "undefined" &&
    window.location.hostname === "app.replaylark.local"
      ? "https://assets.replaylark.local/locales"
      : "/locales";

  try {
    const res = await fetch(`${baseUrl}/${code}.json`);
    if (!res.ok) return {};
    const json = (await res.json()) as unknown;
    const flat = flattenLocaleJson(json);
    LOCALE_CACHE.set(code, flat);
    return flat;
  } catch {
    return {};
  }
}

interface I18nContextValue {
  language: string;
  setLanguage: (lang: string) => void;
  t: (key: string, params?: Record<string, string | number>) => string;
}

const I18nContext = createContext<I18nContextValue>({
  language: "en",
  setLanguage: () => {},
  t: (k) => humanizeKey(k),
});

export function I18nProvider({
  language,
  onLanguageChange,
  children,
}: {
  language: string;
  onLanguageChange: (lang: string) => void;
  children: ReactNode;
}) {
  const [enDict, setEnDict] = useState<FlatDict>({});
  const [activeDict, setActiveDict] = useState<FlatDict>({});

  useEffect(() => {
    let mounted = true;
    void fetchLocaleDict("en").then((dict) => {
      if (mounted) setEnDict(dict);
    });
    return () => {
      mounted = false;
    };
  }, []);

  useEffect(() => {
    let mounted = true;
    const code = SUPPORTED_LOCALES.some((l) => l.code === language)
      ? language
      : "en";
    void fetchLocaleDict(code).then((dict) => {
      if (mounted) setActiveDict(dict);
    });
    return () => {
      mounted = false;
    };
  }, [language]);

  const t = useCallback(
    (key: string, params?: Record<string, string | number>): string => {
      let raw = activeDict[key] ?? enDict[key] ?? humanizeKey(key);
      if (params) {
        for (const [k, v] of Object.entries(params)) {
          raw = raw.replaceAll(`{${k}}`, String(v));
        }
      }
      return raw;
    },
    [activeDict, enDict]
  );

  const value = useMemo<I18nContextValue>(
    () => ({
      language,
      setLanguage: onLanguageChange,
      t,
    }),
    [language, onLanguageChange, t]
  );

  return <I18nContext.Provider value={value}>{children}</I18nContext.Provider>;
}

// eslint-disable-next-line react-refresh/only-export-components
export function useI18n(): I18nContextValue {
  return useContext(I18nContext);
}
