import {
  type BundledExtension,
  type Compatibility,
  checkCompatibility,
  compareVersions,
  extensionName,
} from "./catalog.ts";
import { errorDetail } from "./errors.ts";
import { type DeviceSnapshot, extensionFolder, mountedDevice } from "./extensionDevice.ts";
import { t } from "./i18n.ts";
import { appendSessionLog } from "./sessionLog.ts";
import { type ThemeChoice, themeName } from "./themes.ts";

export interface ExtensionsState {
  snapshot: DeviceSnapshot | null;
  loading: boolean;
  packages: BundledExtension[];
  packageError?: string;
  deviceError?: string;
  progress?: string;
  error?: string;
  notice?: string;
  restartNeeded: boolean;
  eject: { status: "idle" | "ejecting" | "ejected" } | { status: "failed"; error: string };
}

const initialState: ExtensionsState = {
  snapshot: null,
  loading: false,
  packages: [],
  restartNeeded: false,
  eject: { status: "idle" },
};

let state = initialState;
let observedMounts: string | undefined;
const listeners = new Set<() => void>();
const publish = (next: ExtensionsState) => {
  state = next;
  for (const listener of listeners) listener();
};
export const getExtensionsState = () => state;
export function subscribeToExtensions(listener: () => void) {
  listeners.add(listener);
  return () => {
    listeners.delete(listener);
  };
}

export function operationRunning(current = state) {
  return current.loading || !!current.progress || current.eject.status === "ejecting";
}

/** A failed bundle check must not prevent inspecting or removing local extensions. */
export async function loadExtensions(includePackages = true) {
  if (operationRunning()) return;
  publish({ ...state, loading: true, error: undefined, notice: undefined });
  const [listing] = await Promise.allSettled([
    includePackages ? mountedDevice.bundled() : [],
    refreshDevice(),
  ]);
  publish({
    ...state,
    loading: false,
    packages: listing.status === "fulfilled" ? listing.value : [],
    packageError: listing.status === "rejected" ? errorDetail(listing.reason) : undefined,
  });
}

/** Check installed copies against the device, not the bundled version's manifest. */
export function installedCompatibility(
  id: string,
  inventory: Pick<DeviceSnapshot, "device" | "installed"> | null = state.snapshot,
  seen = new Set<string>(),
): Compatibility | null {
  if (!inventory) return null;
  const copy = inventory.installed.find((item) => item.id === id);
  if (!copy) return null;
  const result = checkCompatibility(copy, inventory.device);
  if (!result.compatible) return result;
  if (seen.has(id)) return { compatible: false, reason: t("Circular dependency: {id}", { id }) };
  seen.add(id);
  for (const library of copy.requires) {
    const dependency = inventory.installed.find((item) => item.id === library && item.library);
    if (!dependency)
      return { compatible: false, reason: t("Missing required library {library}", { library }) };
    const nested = installedCompatibility(library, inventory, seen);
    if (nested && !nested.compatible) return nested;
  }
  seen.delete(id);
  return result;
}

export function availableUpdates(current = state) {
  const { snapshot } = current;
  if (!snapshot) return [];
  return current.packages.filter((pkg) => {
    const copy = snapshot.installed.find((item) => item.id === pkg.id);
    if (!copy || !checkCompatibility(pkg, snapshot.device).compatible) return false;
    const difference = compareVersions(pkg.version, copy.version);
    return (
      difference > 0 || (difference === 0 && !installedCompatibility(pkg.id, snapshot)?.compatible)
    );
  });
}

// Keep session logs in English, independent of the language shown in the installer.
type EditResult = { notice: string; log: string } | { error: string; log: string };

/** Keep completion, retry and restart state attached to the iPod that was edited. */
async function editDevice(
  progress: string,
  logProgress: string,
  restart: boolean,
  run: (snapshot: DeviceSnapshot) => Promise<EditResult | null>,
) {
  const { snapshot } = state;
  if (!snapshot || operationRunning()) return false;
  publish({ ...state, progress, error: undefined, notice: undefined });
  let notice: string | undefined;
  let error: string | undefined;
  try {
    const result = await run(snapshot);
    if (result && "error" in result) {
      error = result.error;
      appendSessionLog(`${logProgress} ${result.log}`);
    } else if (result) {
      notice = result.notice;
      appendSessionLog(result.log);
    }
  } catch (reason) {
    error = errorDetail(reason);
    appendSessionLog(`${logProgress} ${error}`);
  }
  await refreshDevice();
  if (state.snapshot?.token !== snapshot.token) return false;
  publish({
    ...state,
    progress: undefined,
    error,
    notice,
    restartNeeded: state.restartNeeded || (restart && !!notice),
  });
  return !!notice;
}

export async function installExtension(id: string) {
  const pkg = state.packages.find((item) => item.id === id);
  if (!pkg) return false;
  const { name, version } = pkg;
  return editDevice(
    t("Installing {name}…", { name: extensionName(pkg) }),
    `Installing ${name}…`,
    true,
    async ({ token, device }) => {
      const check = checkCompatibility(pkg, device);
      if (!check.compatible) return { error: check.reason, log: check.logReason };
      await mountedDevice.install(token, pkg);
      return {
        notice: t("Installed {name} {version}.", { name: extensionName(pkg), version }),
        log: `Installed ${name} ${version}.`,
      };
    },
  );
}

export async function updateAll() {
  const token = state.snapshot?.token;
  for (const entry of availableUpdates()) {
    if (state.snapshot?.token !== token || !(await installExtension(entry.id))) break;
  }
}

export function installLocal(kind: "extension" | "game") {
  const extension = kind === "extension";
  return editDevice(
    extension ? t("Choosing a local extension…") : t("Choosing a local game…"),
    `Choosing a local ${kind}…`,
    extension,
    async ({ token }) => {
      const name = await mountedDevice.installLocal(token, kind);
      return name ? { notice: t("Installed {name}.", { name }), log: `Installed ${name}.` } : null;
    },
  );
}

export function removeExtension(id: string) {
  return editDevice(
    t("Removing {id}…", { id }),
    `Removing ${id}…`,
    true,
    async ({ installed, token }) => {
      const copy = installed.find((item) => item.id === id && item.folder === extensionFolder);
      if (!copy)
        return {
          error: t("Extension not installed in RenewOS."),
          log: "Extension not installed in RenewOS.",
        };
      const dependent = installed.find((item) => item.requires.includes(id));
      if (dependent)
        return {
          error: t("Required by {name}.", { name: extensionName(dependent) }),
          log: `Required by ${dependent.name}.`,
        };
      await mountedDevice.remove(token, id);
      return {
        notice: t("Removed {name}.", { name: extensionName(copy) }),
        log: `Removed ${copy.name}.`,
      };
    },
  );
}

export function removeGame(id: string) {
  return editDevice(t("Removing {id}…", { id }), `Removing ${id}…`, false, async ({ token }) => {
    await mountedDevice.removeGame(token, id);
    return { notice: t("Removed {name}.", { name: id }), log: `Removed ${id}.` };
  });
}

export function applyTheme(choice: ThemeChoice) {
  return editDevice(t("Saving theme…"), "Saving theme…", true, async ({ token }) => {
    await mountedDevice.applyTheme(token, choice);
    return {
      notice: t("Saved {name}.", { name: themeName(choice) }),
      log: `Saved ${choice.options.name || choice.preset.name}.`,
    };
  });
}

export async function ejectAndReboot() {
  const { snapshot } = state;
  if (operationRunning() || !state.restartNeeded || !snapshot?.device.ejectReboot) return;
  publish({ ...state, eject: { status: "ejecting" } });
  try {
    await mountedDevice.ejectAndReboot(snapshot.token);
    observedMounts = undefined;
    publish({ ...initialState, packages: state.packages, eject: { status: "ejected" } });
  } catch (error) {
    await refreshDevice();
    if (state.snapshot?.token === snapshot.token) {
      publish({ ...state, eject: { status: "failed", error: errorDetail(error) } });
    }
  }
}

export async function checkExtensionMounts(signal: AbortSignal) {
  if (!signal.aborted && !operationRunning()) await refreshDevice(signal);
}

async function refreshDevice(signal?: AbortSignal) {
  const before = state;
  // A mount probe can finish after a manual refresh, write, eject, or navigation.
  const stale = () => signal && (signal.aborted || state !== before);
  try {
    const result = await mountedDevice.read(signal ? observedMounts : undefined);
    if (!result || stale()) return;
    const { mounts, snapshot } = result;
    const changed = snapshot?.token !== state.snapshot?.token;
    observedMounts = mounts;
    publish({
      ...state,
      ...(changed && {
        progress: undefined,
        error: undefined,
        notice: undefined,
        restartNeeded: false,
        eject: { status: "idle" as const },
      }),
      deviceError: undefined,
      snapshot,
    });
  } catch (error) {
    if (stale()) return;
    observedMounts = undefined;
    const deviceError = errorDetail(error);
    if (deviceError === state.deviceError) return;
    publish({
      ...initialState,
      loading: state.loading,
      packages: state.packages,
      packageError: state.packageError,
      deviceError,
    });
  }
}
