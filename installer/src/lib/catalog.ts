import { t } from "./i18n.ts";

export interface DeviceInfo {
  model: string;
  firmwareVersion: string;
  api: string | null;
  firmwareId: string | null;
  sdkFloor?: string | null;
  revision?: string | null;
  ejectReboot?: boolean;
}

export interface ExtensionInfo {
  id: string;
  name: string;
  version: string;
  api: string;
  sdk: string;
  firmware_id: string;
}

export function extensionName({ id, name }: ExtensionInfo) {
  if (id === "homebrew" && name === "Homebrew") return t("Homebrew");
  if (id === "iap-auth-bypass" && name === "iAP Auth Bypass") return t("iAP Auth Bypass");
  return name;
}

/** These packages come from the verified firmware ZIP, never from a network catalog. */
export interface BundledExtension extends ExtensionInfo {
  sha256: string;
  size: number;
}

/** Compares x.y.z (or major.minor) versions numerically. */
export function compareVersions(a: string, b: string) {
  const left = a.split(".").map(Number);
  const right = b.split(".").map(Number);
  for (let i = 0; i < Math.max(left.length, right.length); i++) {
    const difference = (left[i] ?? 0) - (right[i] ?? 0);
    if (difference) return Math.sign(difference);
  }
  return 0;
}

type Compatible = { compatible: true; warning?: string };
type Incompatible = { compatible: false; reason: string };
export type Compatibility = Compatible | Incompatible;
type FirmwareMismatch = Incompatible & { logReason: string };

function incompatible(logReason: string, reason: string): FirmwareMismatch {
  return { compatible: false, logReason, reason };
}

/** Mirrors the firmware's target, minimum API and SDK layout checks. */
export function checkCompatibility(
  entry: ExtensionInfo,
  device: DeviceInfo,
): Compatible | FirmwareMismatch {
  if (device.firmwareId && entry.firmware_id !== device.firmwareId) {
    return incompatible("Built for different firmware", t("Built for different firmware"));
  }
  if (device.api) {
    const major = device.api.split(".")[0];
    if (entry.sdk.split(".")[0] !== major || entry.api.split(".")[0] !== major) {
      return incompatible(
        "Built for a different RVX runtime",
        t("Built for a different RVX runtime"),
      );
    }
    if (compareVersions(entry.api, device.api) > 0) {
      return incompatible(
        `Needs a newer RenewOS (API ${entry.api})`,
        t("Needs a newer RenewOS (API {api})", { api: entry.api }),
      );
    }
    if (device.sdkFloor && compareVersions(entry.sdk, device.sdkFloor) < 0) {
      return incompatible("Built for an older RenewOS", t("Built for an older RenewOS"));
    }
  }
  if (!device.api || !device.firmwareId) {
    return device.firmwareVersion === "Development"
      ? { compatible: true, warning: t("Development build · RVX compatibility unverified") }
      : incompatible(
          "RVX runtime could not be identified",
          t("RVX runtime could not be identified"),
        );
  }
  return { compatible: true };
}
