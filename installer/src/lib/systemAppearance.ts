import { createContext } from "react";

type SystemSymbols = Partial<Record<"information" | "success" | "warning", string>>;

export interface SystemAppearance {
  platform: "macos" | "other";
  symbols: SystemSymbols;
}

export const SystemSymbolContext = createContext<SystemSymbols>({});
