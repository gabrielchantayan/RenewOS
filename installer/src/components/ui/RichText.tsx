import { Fragment, type ReactNode } from "react";
import { t } from "../../lib/i18n.ts";

// Keep translated prose as text. Only the caller supplies elements.
export function rich(source: string, values: Record<string, ReactNode>) {
  return t(source)
    .split(/\{(\w+)\}/g)
    .map((part, index) => (index % 2 ? <Fragment key={part}>{values[part]}</Fragment> : part));
}
