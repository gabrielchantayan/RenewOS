import { backendAvailable, invoke } from "./backend.ts";
import type { BundledExtension, DeviceInfo, ExtensionInfo } from "./catalog.ts";
import { t } from "./i18n.ts";
import { installTheme, type ThemeChoice } from "./themes.ts";

export const extensionFolder = "/RenewOS/Extensions/";

export interface InstalledExtension extends ExtensionInfo {
  folder: typeof extensionFolder;
  requires: string[];
  library: boolean;
}

export interface DeviceSnapshot {
  token: string;
  games: { id: string; version: string }[];
  unrecognized: string[];
  device: DeviceInfo;
  installed: InstalledExtension[];
}

interface DeviceRead {
  mounts: string;
  snapshot: DeviceSnapshot | null;
}

/** The backend resolves the same mount token again before any write. */
export const mountedDevice = {
  async read(knownMounts?: string): Promise<DeviceRead | null> {
    if (!backendAvailable())
      return knownMounts === "preview" ? null : { mounts: "preview", snapshot: null };
    return invoke("read_extension_device", { knownMounts });
  },
  async bundled(): Promise<BundledExtension[]> {
    if (!backendAvailable()) return [];
    return invoke("bundled_extensions");
  },
  install(token: string, { id, sha256 }: BundledExtension) {
    return invoke<void>("install_bundled_extension", { token, id, sha256 });
  },
  installLocal(token: string, kind: "game" | "extension") {
    return invoke<string | null>(`install_local_${kind}`, {
      token,
      title:
        kind === "game"
          ? t("Choose a trusted Homebrew game")
          : t("Choose a trusted RenewOS extension"),
      filter: kind === "game" ? t("Game archive") : t("RenewOS extension"),
    });
  },
  removeGame(token: string, id: string) {
    return invoke<void>("remove_game", { token, id });
  },
  remove(token: string, id: string) {
    return invoke<void>("remove_extension", { token, id, folder: extensionFolder });
  },
  applyTheme(token: string, choice: ThemeChoice) {
    return invoke<void>("apply_theme", { token, theme: installTheme(choice) });
  },
  ejectAndReboot(token: string) {
    return invoke<void>("eject_and_reboot", { token });
  },
};
