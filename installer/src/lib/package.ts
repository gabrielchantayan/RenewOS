import { backendAvailable, invoke } from "./backend.ts";
import { nativeMessage, t } from "./i18n.ts";

export interface PackageInfo {
  version: string;
  digest: string;
  filename: string | null;
}

export function packageErrorMessage(detail: string): string {
  const mismatch = /^This package is for (.+)\. Choose the Classic package for Apple (.+)\.$/.exec(
    detail,
  );
  if (mismatch) {
    return t("This package is for {target}. Choose the Classic package for Apple {version}.", {
      target: mismatch[1],
      version: mismatch[2],
    });
  }
  const update =
    /^This firmware release requires installer (.+) or newer\. Update your installer, then try again\.$/.exec(
      detail,
    );
  if (update) {
    return t(
      "This firmware release requires installer {version} or newer. Update your installer, then try again.",
      { version: update[1] },
    );
  }
  const prefix = "Could not load the included RenewOS package: ";
  return detail.startsWith(prefix)
    ? t("Could not load the included RenewOS package: {error}", {
        error: nativeMessage(detail.slice(prefix.length)),
      })
    : nativeMessage(detail);
}

export async function chooseLocalPackage(): Promise<PackageInfo | null> {
  if (!backendAvailable()) throw new Error("Open the desktop installer to load a package.");
  return invoke<PackageInfo | null>("choose_local_package", {
    title: t("Choose a local firmware package"),
    filter: t("Firmware package"),
  });
}

/** Prepare the package for the chosen IPSW, or without one for an uninstall. */
export async function preparePackage(
  firmwareSha256: string | null,
  localPackage: PackageInfo | null,
): Promise<PackageInfo> {
  if (!backendAvailable()) throw new Error("Open the desktop installer to load a package.");
  return invoke<PackageInfo>("prepare_package", {
    firmwareSha256,
    localDigest: localPackage?.digest ?? null,
  });
}
