import nativeMessages from "./nativeMessages.json" with { type: "json" };

export const languages = {
  en: "English",
  cs: "Čeština",
  da: "Dansk",
  de: "Deutsch",
  el: "Ελληνικά",
  es: "Español",
  fi: "Suomi",
  fr: "Français",
  hu: "Magyar",
  hy: "Հայերեն",
  it: "Italiano",
  ja: "日本語",
  ko: "한국어",
  nl: "Nederlands",
  no: "Norsk bokmål",
  pl: "Polski",
  pt: "Português",
  ru: "Русский",
  sv: "Svenska",
  tr: "Türkçe",
  vi: "Tiếng Việt",
  "zh-CN": "简体中文",
  "zh-TW": "繁體中文",
};

export function selectLanguage(preferences: readonly string[]): keyof typeof languages {
  for (const tag of preferences) {
    const [base, ...parts] = tag.toLowerCase().split(/[-_]/);
    if (base === "zh") {
      if (parts.includes("hans")) return "zh-CN";
      return parts.some((part) => ["hant", "tw", "hk", "mo"].includes(part)) ? "zh-TW" : "zh-CN";
    }
    if (base === "nb" || base === "nn") return "no";
    if (Object.keys(languages).includes(base)) return base as keyof typeof languages;
  }
  return "en";
}

let messages: Record<string, string> = {};

export function initializeLanguage(catalog: Record<string, string>) {
  messages = catalog;
}

export function t(source: string, values?: Record<string, string | number>): string {
  const text = typeof messages[source] === "string" ? messages[source] : source;
  return values ? text.replace(/\{(\w+)\}/g, (_, key) => String(values[key])) : text;
}

// Only localize known wire messages. Driver output, paths and log entries
// must survive verbatim, even when they look like a UI translation key.
const literalMessages = new Set<string>();
const templates: { source: string; prefix: string; slot: string; suffix: string }[] = [];
for (const source of nativeMessages) {
  const slot = /\{(\w+)\}/.exec(source);
  if (!slot) literalMessages.add(source);
  else
    templates.push({
      source,
      prefix: source.slice(0, slot.index),
      slot: slot[1],
      suffix: source.slice(slot.index + slot[0].length),
    });
}

export function nativeMessage(detail: string): string {
  if (literalMessages.has(detail)) return t(detail);
  for (const { source, prefix, slot, suffix } of templates) {
    if (
      detail.startsWith(prefix) &&
      detail.endsWith(suffix) &&
      detail.length > prefix.length + suffix.length
    ) {
      return t(source, { [slot]: detail.slice(prefix.length, detail.length - suffix.length) });
    }
  }
  return detail;
}
