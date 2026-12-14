import { backendAvailable, createChannel, invoke } from "./backend.ts";
import { errorDetail } from "./errors.ts";
import type { FirmwareInfo } from "./firmware.ts";
import { nativeMessage, t } from "./i18n.ts";
import { appendSessionLog, getSessionLog } from "./sessionLog.ts";
import { installTheme, type ThemeChoice } from "./themes.ts";

export interface InstallEvent {
  stage: string;
  detail: string;
  completed: number | null;
  total: number | null;
  /** Share of the whole operation done, 0..1. */
  progress: number;
  cancellable: boolean;
  diagnostic?: boolean;
}

/** Why an install or uninstall stopped, as the backend reports it. */
export interface InstallFailure {
  /** Full text for the log, with the stage and backup path. */
  detail: string;
  /** The error alone. */
  error: string;
  stage: string | null;
  /** The iPod stopped answering over USB. */
  device_stopped: boolean;
  /** Share of the Apple firmware decryption kept for the next attempt. */
  kept_percent: number | null;
  /** The backend stopped because the user cancelled. */
  cancelled: boolean;
  partial_upload: boolean;
}

const labels: Record<string, string> = {
  prepare: t("Preparing installation"),
  storage: t("Checking storage"),
  checkBootloader: t("Checking installed bootloader"),
  backup: t("Backing up boot firmware"),
  decrypt: t("Preparing Apple firmware"),
  assemble: t("Preparing RenewOS"),
  uploadLoader: t("Uploading companion loader"),
  uploadSystem: t("Installing system image and theme"),
  uploadOsos: t("Uploading RenewOS firmware"),
  activate: t("Activating verified RenewOS files"),
  removeFiles: t("Removing RenewOS files"),
  bootloader: t("Preparing bootloader installer"),
  restart: t("Restarting iPod"),
};

export type Recovery = { recoveryDigest: string } | { restorePrevious: true };
type Operation = "install" | "uninstall" | "recovery" | "repair";
type Outcome = "installer_sent" | "files_updated" | "uninstaller_sent" | "files_removed";

interface InstallationState {
  operation: Operation;
  /** An uninstall that leaves the RenewOS files on the iPod. */
  keepFiles: boolean;
  running: boolean;
  startedAt: number;
  finishedAt: number | null;
  event: InstallEvent;
  failure: InstallFailure | null;
  complete: boolean;
  cancelling: boolean;
  outcome: Outcome | null;
  /** What an uninstall could not delete from the iPod. */
  leftovers: string[];
  checkExtensions: boolean;
}

let state: InstallationState = {
  operation: "install",
  keepFiles: false,
  running: false,
  startedAt: 0,
  finishedAt: null,
  event: {
    stage: "prepare",
    detail: "",
    completed: null,
    total: null,
    progress: 0,
    cancellable: true,
  },
  failure: null,
  complete: false,
  cancelling: false,
  outcome: null,
  leftovers: [],
  checkExtensions: false,
};
const listeners = new Set<() => void>();
const publish = (next: InstallationState) => {
  state = next;
  for (const listener of listeners) listener();
};
export const getInstallationState = () => state;
export function subscribeToInstallation(listener: () => void) {
  listeners.add(listener);
  return () => {
    listeners.delete(listener);
  };
}

function failureOf(error: unknown, detail: string): InstallFailure {
  if (typeof error === "object" && error !== null && "device_stopped" in error) {
    return error as InstallFailure;
  }
  return {
    detail,
    error: detail,
    stage: null,
    device_stopped: false,
    kept_percent: null,
    cancelled: false,
    partial_upload: false,
  };
}

// Stages that only read from the iPod; a failure there leaves it as it was.
const readOnlyStages = new Set([
  "prepare",
  "checkBootloader",
  "storage",
  "backup",
  "decrypt",
  "assemble",
]);

// Stages after the bootloader handoff; the iPod may be installing it.
const handoffStages = new Set(["bootloader", "restart"]);

/** Whether waiting for the iPod and running again can fix the failure: it
 * stopped responding before the bootloader handoff. A cancel, full storage
 * or a refused package need the user instead, and DFU mode must not
 * interrupt a bootloader install. */
export function canRetry(failure: InstallFailure) {
  return (
    !failure.cancelled &&
    !failure.partial_upload &&
    failure.device_stopped &&
    (failure.stage === null || !handoffStages.has(failure.stage))
  );
}

/** The failure screen's text: what happened, then what to do next, and
 * whether the screen waits for the iPod to retry. */
export function failureMessage(
  failure: InstallFailure,
  { uninstall = false, recovery = false }: { uninstall?: boolean; recovery?: boolean } = {},
): {
  cause: string;
  next: string | null;
  retry: boolean;
} {
  if (
    (failure.stage === "storage" || failure.stage === "removeFiles") &&
    !failure.cancelled &&
    !failure.device_stopped &&
    /\(code -326, errno \d+\)/.test(failure.error)
  ) {
    return {
      cause: t("Your iPod wasn’t ejected properly. The installer hasn’t changed any files."),
      next: t(
        "When your iPod appears in Finder, eject it without unplugging it. Then put it back in DFU mode.",
      ),
      retry: false,
    };
  }
  if (failure.partial_upload) {
    return {
      cause: t("{error} Some files may already have changed.", {
        error: failure.device_stopped
          ? t("Your iPod stopped responding.")
          : nativeMessage(failure.error),
      }),
      next: t(
        "Don’t start RenewOS yet. Choose Repair RenewOS and follow the DFU instructions to restore the backup or reinstall.",
      ),
      retry: false,
    };
  }
  // Without a stage the failure may have come after the iPod was written.
  const unchanged =
    failure.stage !== null &&
    (readOnlyStages.has(failure.stage) || failure.stage === "uploadLoader");
  let cause: string;
  if (failure.cancelled) {
    cause = uninstall
      ? t("You cancelled the uninstall.")
      : recovery
        ? t("You cancelled the recovery.")
        : t("You cancelled the installation.");
  } else if (failure.device_stopped) {
    cause = unchanged
      ? t("Your iPod stopped responding before the installer made any changes.")
      : t("Your iPod stopped responding.");
  } else {
    const error = nativeMessage(failure.error);
    cause = /[.!?。！？]$/.test(error) ? error : `${error}.`;
  }
  if (unchanged && (failure.cancelled || !failure.device_stopped)) {
    cause = t("{cause} Nothing was written to your iPod.", { cause });
  }
  const kept = failure.kept_percent;
  if (kept !== null) {
    cause =
      kept > 0
        ? t("{cause} You can resume decryption at {percent}%.", { cause, percent: kept })
        : t("{cause} Your decryption progress is saved.", { cause });
  }
  const retry = !recovery && canRetry(failure);
  const handoff = failure.stage !== null && handoffStages.has(failure.stage);
  return {
    cause,
    next: retry
      ? kept !== null
        ? t("Put your iPod back into DFU mode to continue.")
        : t("Put your iPod back into DFU mode to try again.")
      : failure.cancelled || failure.stage === null || unchanged
        ? null
        : handoff
          ? t("Wait for your iPod to restart before you unplug it or try again.")
          : t("Put your iPod back into DFU mode before you try again."),
    retry,
  };
}

// The wire names in install/transfer.rs are descriptions of the files, not
// paths. Never infer the file from the stage: hashing can precede a stage change.
const transferItems: Record<string, string> = {
  "companion loader": t("companion loader"),
  "RenewOS firmware": t("RenewOS firmware"),
  "RenewOS system image": t("RenewOS system image"),
  "RenewOS theme": t("RenewOS theme"),
  "RenewOS font": t("RenewOS font"),
  "RenewOS theme selection": t("RenewOS theme selection"),
  "migration receipt": t("migration receipt"),
  "RenewOS activation": t("RenewOS activation"),
};

function transferLabel(detail: string): string {
  const split = detail.indexOf(" ");
  const item = transferItems[detail.slice(split + 1)];
  if (typeof item !== "string") return nativeMessage(detail);
  switch (detail.slice(0, split)) {
    case "Preparing":
      return t("Preparing {item}", { item });
    case "Checking":
      return t("Checking {item}", { item });
    case "Uploading":
      return t("Uploading {item}", { item });
    case "Writing":
      return t("Writing {item}", { item });
    case "Verifying":
      return t("Verifying {item}", { item });
    case "Verified":
      return t("Verified {item}", { item });
    default:
      return detail;
  }
}

function removalLabel(detail: string): string {
  const removed =
    /^Removed: companion loader (true|false); firmware (true|false); RenewOS folder (true|false); unfinished uploads (true|false)$/.exec(
      detail,
    );
  if (removed) {
    const flag = (value: string) => (value === "true" ? t("true") : t("false"));
    return t(
      "Removed: companion loader {loader}; firmware {firmware}; RenewOS folder {folder}; unfinished uploads {uploads}",
      {
        loader: flag(removed[1]),
        firmware: flag(removed[2]),
        folder: flag(removed[3]),
        uploads: flag(removed[4]),
      },
    );
  }
  const prefix = "Could not remove ";
  const suffix = "; continuing so the bootloader is restored";
  if (!detail.startsWith(prefix)) return nativeMessage(detail);
  return detail.endsWith(suffix)
    ? t("Could not remove {paths}; continuing so the bootloader is restored", {
        paths: detail.slice(prefix.length, -suffix.length),
      })
    : t("Could not remove {paths}", { paths: detail.slice(prefix.length) });
}

export function installationLabel({ stage, detail }: InstallEvent) {
  // Storage events contain diagnostic inventory and migration entries. The
  // terminal failure event is a journal entry; failureMessage presents it.
  if (
    !detail ||
    stage === "storage" ||
    (detail.includes(" Backups and logs: ") && detail.includes(` failed during ${stage}: `))
  ) {
    return labels[stage];
  }
  if (stage === "removeFiles") return removalLabel(detail);
  if (stage === "backup") {
    const backup = /^Using verified backup for (.+) \((.+)\)$/.exec(detail);
    if (backup) {
      return t("Using verified backup for {model} ({serial})", {
        model: backup[1],
        serial: backup[2],
      });
    }
  }
  return transferLabel(detail);
}

let nextJobId = 0;

const completions: Record<Outcome, string> = {
  files_updated:
    "COMPLETE: disk files verified; bootloader unchanged; restart requested; boot not verified.",
  installer_sent:
    "BOOTLOADER HANDOFF: disk files verified; bootloader installer sent; NOR completion not read back.",
  files_removed:
    "COMPLETE: disk files removed; bootloader unchanged; restart requested; boot not verified.",
  uninstaller_sent:
    "BOOTLOADER HANDOFF: bootloader uninstaller sent; NOR completion not read back.",
};

export function startInstallation(
  firmware: FirmwareInfo,
  packageDigest: string,
  choice: Recovery | { theme?: ThemeChoice } = {},
) {
  if (state.running) return;
  const args = { firmwareSha256: firmware.sha256, packageDigest };
  if ("recoveryDigest" in choice) {
    appendSessionLog(`Confirmed RenewOS recovery requested: ${choice.recoveryDigest}.`);
    startJob("recovery", false, "install", { ...args, recoveryDigest: choice.recoveryDigest });
  } else if ("restorePrevious" in choice) {
    appendSessionLog("Interrupted update repair requested.");
    startJob("repair", false, "install", { ...args, restorePrevious: true });
  } else {
    appendSessionLog("Install/update started; checking device state to select the operation.");
    startJob("install", false, "install", {
      ...args,
      theme: choice.theme ? installTheme(choice.theme) : null,
    });
  }
}

/** Restore Apple's bootloader, deleting the RenewOS files unless `keepFiles`. */
export function startUninstall(packageDigest: string, keepFiles: boolean) {
  if (state.running) return;
  appendSessionLog(keepFiles ? "Uninstall started; keeping the files." : "Uninstall started.");
  startJob("uninstall", keepFiles, "uninstall", { packageDigest, keepFiles });
}

function startJob(
  operation: Operation,
  keepFiles: boolean,
  command: string,
  args: Record<string, unknown>,
) {
  publish({
    operation,
    keepFiles,
    running: true,
    startedAt: Date.now(),
    finishedAt: null,
    event: {
      stage: "prepare",
      detail: operation === "uninstall" ? "Preparing uninstall" : "",
      completed: null,
      total: null,
      progress: 0,
      cancellable: true,
    },
    failure: null,
    complete: false,
    cancelling: false,
    outcome: null,
    leftovers: [],
    checkExtensions: false,
  });
  const jobId = ++nextJobId;
  let lastDetail = "";
  const run = async () => {
    if (!backendAvailable()) throw new Error("Open the desktop installer to install RenewOS.");
    const channel = createChannel<InstallEvent>();
    channel.onmessage = (event) => {
      if (!state.running || jobId !== nextJobId) return;
      if (event.diagnostic) {
        appendSessionLog(`${event.stage}: ${event.detail}`);
        return;
      }
      if (event.detail !== lastDetail) {
        appendSessionLog(`${event.stage}: ${event.detail}`);
        lastDetail = event.detail;
      }
      publish({ ...state, event, cancelling: state.cancelling && event.cancellable });
    };
    return invoke<{
      backup_path: string;
      outcome: Outcome;
      operation: Operation | "update";
      leftovers?: string[];
      check_extensions?: boolean;
    }>(command, { ...args, onEvent: channel });
  };
  void run()
    .then((result) => {
      const leftovers = result.leftovers ?? [];
      appendSessionLog(
        `${result.operation.toUpperCase()} ${completions[result.outcome]} Backups and logs: ${result.backup_path}`,
      );
      if (leftovers.length) appendSessionLog(`Left on the iPod: ${leftovers.join(", ")}`);
      publish({
        ...state,
        running: false,
        complete: true,
        outcome: result.outcome,
        leftovers,
        checkExtensions: result.check_extensions === true,
        finishedAt: Date.now(),
      });
    })
    .catch((error: unknown) => {
      const detail = errorDetail(error);
      appendSessionLog(
        `${operation === "install" ? "Installation" : operation === "uninstall" ? "Uninstall" : "Recovery"} stopped: ${detail}`,
      );
      publish({
        ...state,
        running: false,
        failure: failureOf(error, detail),
        finishedAt: Date.now(),
      });
    });
}

export async function cancelInstallation() {
  if (!state.running || !state.event.cancellable || state.cancelling) return;
  const jobId = nextJobId;
  publish({ ...state, cancelling: true });
  try {
    const accepted = await invoke<boolean>("cancel_install");
    if (jobId !== nextJobId || !state.running) return;
    if (accepted) appendSessionLog("Cancellation requested; waiting for cleanup.");
    else publish({ ...state, cancelling: false });
  } catch (error) {
    if (jobId !== nextJobId || !state.running) return;
    appendSessionLog(`Cancellation failed: ${errorDetail(error)}`);
    publish({ ...state, cancelling: false });
  }
}

export async function saveDebugZip(): Promise<string | null> {
  return invoke<string | null>("save_debug_zip", {
    sessionLog: getSessionLog().join("\n"),
    title: t("Save debug ZIP"),
    filter: t("ZIP archive"),
    preview: false,
  });
}

export function formatElapsedTime(milliseconds: number): string {
  const seconds = Math.floor(milliseconds / 1000);
  const hours = Math.floor(seconds / 3600);
  const minutes = Math.floor((seconds % 3600) / 60);
  const remainder = String(seconds % 60).padStart(2, "0");
  return hours
    ? `${hours}:${String(minutes).padStart(2, "0")}:${remainder}`
    : `${minutes}:${remainder}`;
}
