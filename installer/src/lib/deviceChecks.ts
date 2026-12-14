import { backendAvailable, createChannel, invoke } from "./backend.ts";
import { errorDetail } from "./errors.ts";
import { nativeMessage, t } from "./i18n.ts";
import { appendSessionLog } from "./sessionLog.ts";

export interface DeviceSelector {
  bus: number;
  address: number;
}

export interface DeviceInfo {
  selector: DeviceSelector;
  port_path: number[];
  vendor_id: number;
  product_id: number;
  mode: string;
  dfu_candidate: boolean;
}

export const checkIds = ["usb", "access", "dfu", "rom", "model", "version"] as const;
export type CheckId = (typeof checkIds)[number];
export type CheckStatus = "pending" | "running" | "passed" | "failed" | "skipped";
export interface Check {
  id: CheckId;
  status: CheckStatus;
  detail: string;
}

export interface CheckReport {
  checks: Check[];
  compatible: boolean;
  check_id?: number;
  hardware_override?: boolean;
  recovery?: { version: string; digest: string; osos: string } | null;
  recovery_error?: string | null;
  cleanup: { state: "not_attempted" | "idle" | "failed"; detail?: string };
  identity: { model: string; serial: string; recorded_firmware: string } | null;
  issue: CompatibilityIssue | null;
}

export type CompatibilityIssue =
  | { kind: "unsupported_model"; model: string }
  | { kind: "unknown_hardware"; model: string; hardware_version: number }
  | { kind: "package_mismatch"; model: string };

type CheckEvent =
  | ({ event: "check" } & Check)
  | { event: "progress"; stage: CheckId; completed: number; total: number };

interface CheckState {
  jobId: number;
  device: DeviceInfo | null;
  reconnecting: boolean;
  replacement: DeviceInfo | null;
  running: boolean;
  checks: Check[];
  progress: { completed: number; total: number } | null;
  report: CheckReport | null;
  error: string | null;
}

let state: CheckState = {
  jobId: 0,
  device: null,
  reconnecting: false,
  replacement: null,
  running: false,
  checks: checkIds.map((id) => ({ id, status: "pending", detail: "" })),
  progress: null,
  report: null,
  error: null,
};
const listeners = new Set<() => void>();

function publish(next: CheckState) {
  state = next;
  for (const listener of listeners) listener();
}

export const getCheckState = () => state;
export function subscribeToChecks(listener: () => void) {
  listeners.add(listener);
  return () => {
    listeners.delete(listener);
  };
}

// Whether the current screen works with the iPod. A screen that is animating
// out still polls, and must not take the guard again after the flow left.
let macDfuGuardWanted = false;

let macDfuGuardWarning: string | null = null;

/**
 * Keeps macOS from moving the iPod out of DFU; see mac_dfu_guard.rs. Rejects
 * while another installer holds the keys. Any other failure is logged once
 * and the scan goes on without the guard.
 */
export async function beginMacDfuGuard(): Promise<void> {
  if (!backendAvailable() || !macDfuGuardWanted) return;
  const warning = await invoke<string | null>("mac_dfu_guard_begin");
  if (warning && warning !== macDfuGuardWarning) {
    appendSessionLog(`${warning}; macOS may move the iPod out of DFU.`);
  }
  macDfuGuardWarning = warning;
}

export function setMacDfuGuardWanted(wanted: boolean): Promise<void> {
  macDfuGuardWanted = wanted;
  if (!wanted) macDfuGuardWarning = null;
  return backendAvailable() && !wanted ? invoke("mac_dfu_guard_end") : Promise.resolve();
}

let discovery: Promise<DeviceInfo[]> | null = null;
export function discoverDevices(): Promise<DeviceInfo[]> {
  if (!backendAvailable()) return Promise.reject("Open the desktop installer to detect your iPod.");
  discovery ??= invoke<DeviceInfo[]>("discover_devices").finally(() => {
    discovery = null;
  });
  return discovery;
}

export interface DfuScan {
  device: DeviceInfo | null;
  connection: string | null;
  arrived: boolean;
  message: string;
}

// One watcher per polling session. During retry a device still on the bus
// after the failed operation isn't a new DFU entry. Only feed successful scans.
export function watchDfu(mode: "guide" | "retry") {
  let previous: string | null | undefined = mode === "guide" ? null : undefined;
  let ready = false;
  return (devices: DeviceInfo[]): DfuScan => {
    const candidates = devices.filter((item) => item.dfu_candidate);
    const device = candidates.length === 1 ? candidates[0] : null;
    const connection = device
      ? `${device.selector.bus}:${device.selector.address}:${device.port_path.join(".")}`
      : null;
    const arrived = connection !== null && previous !== undefined && connection !== previous;
    // Ambiguous scans don't establish that the previous iPod disconnected.
    if (candidates.length <= 1) {
      if (connection !== previous) ready = arrived;
      previous = connection;
    }
    const message =
      candidates.length > 1
        ? "Unplug all but the iPod you want to use."
        : device
          ? ready
            ? "iPod detected in DFU mode."
            : "Waiting for your iPod to re-enter DFU mode…"
          : devices.length > 0
            ? "Waiting for DFU mode…"
            : "Waiting for your iPod…";
    return {
      device: ready ? device : null,
      connection: ready ? connection : null,
      arrived,
      message,
    };
  };
}

// Translate at the display boundary: discovery logs, wire events and the
// comparison between streamed checks and the final report use the raw text.
export function checkDetail(detail: string): string {
  const cleanup = "DFU cleanup failed: ";
  if (detail.startsWith(cleanup)) {
    return t("DFU cleanup failed: {error}", { error: checkDetail(detail.slice(cleanup.length)) });
  }
  const access = /^USB interface 0 opened via (.+)$/.exec(detail);
  if (access) return t("USB interface 0 opened via {backend}", { backend: access[1] });
  const hardware = /^(.+); HwVr (0x[\da-f]+) \((.+)\)$/.exec(detail);
  if (hardware) {
    const [, model, version] = hardware;
    switch (hardware[3]) {
      case "Classic target":
        return t("{model}; HwVr {version} (Classic target)", { model, version });
      case "experimental hardware override accepted":
        return t("{model}; HwVr {version} (experimental hardware override accepted)", {
          model,
          version,
        });
      case "unsupported target":
        return t("{model}; HwVr {version} (unsupported target)", { model, version });
    }
  }
  const firmware = /^Original Apple firmware (.+); CFW uses (.+)$/.exec(detail);
  if (firmware) {
    return t("Original Apple firmware {original}; CFW uses {custom}", {
      original: firmware[1],
      custom: firmware[2],
    });
  }
  const recorded = /^SysCfg records (.+)$/.exec(detail);
  if (recorded) return t("SysCfg records {version}", { version: recorded[1] });
  const mismatch =
    /^The selected firmware package does not support this (.+) iPod\. Choose a compatible Classic package\.$/.exec(
      detail,
    );
  if (mismatch) {
    return t(
      "The selected firmware package does not support this {model} iPod. Choose a compatible Classic package.",
      { model: mismatch[1] },
    );
  }
  return nativeMessage(detail);
}

export function startDeviceChecks(device: DeviceInfo, overrideCheckId?: number) {
  if (state.running || state.reconnecting) return;
  const jobId = state.jobId + 1;
  appendSessionLog(
    `Device check ${jobId}: started on USB bus ${device.selector.bus}, port ${device.port_path.join(".") || "unknown"}.`,
  );
  publish({
    jobId,
    device,
    reconnecting: false,
    replacement: null,
    running: true,
    checks: checkIds.map((id) => ({
      id,
      status: id === "usb" ? "running" : "pending",
      detail: "",
    })),
    progress: null,
    report: null,
    error: null,
  });
  const run = async () => {
    const channel = createChannel<CheckEvent>();
    channel.onmessage = (event) => {
      if (state.jobId !== jobId || !state.running) return;
      if (event.event === "check") {
        appendSessionLog(`${event.id}: ${event.status}${event.detail ? ` — ${event.detail}` : ""}`);
        publish({
          ...state,
          checks: state.checks.map((check) => (check.id === event.id ? event : check)),
        });
      } else if (event.stage === "rom") {
        publish({ ...state, progress: { completed: event.completed, total: event.total } });
      }
    };
    if (discovery) await discovery.catch(() => undefined);
    return invoke<CheckReport>("check_device", {
      selector: device.selector,
      onEvent: channel,
      allowUnknownHardware: overrideCheckId,
    });
  };
  void run()
    .then((report) => {
      if (state.jobId !== jobId) return;
      const error =
        report.cleanup.state === "failed"
          ? `DFU cleanup failed: ${report.cleanup.detail ?? "Reconnect your iPod in DFU mode."}`
          : (report.checks.find((check) => check.status === "failed")?.detail ??
            (!report.compatible || report.cleanup.state !== "idle"
              ? "The iPod did not pass the checks."
              : null));
      for (const check of report.checks) {
        if (
          !state.checks.some(
            (previous) =>
              previous.id === check.id &&
              previous.status === check.status &&
              previous.detail === check.detail,
          )
        ) {
          appendSessionLog(`${check.id}: ${check.status} — ${check.detail}`);
        }
      }
      appendSessionLog(
        `DFU cleanup: ${report.cleanup.state}${report.cleanup.detail ? ` — ${report.cleanup.detail}` : ""}`,
      );
      appendSessionLog(
        error
          ? `Device checks stopped: ${error}`
          : report.hardware_override
            ? "Experimental hardware override accepted; remaining checks passed."
            : "Device compatibility checks passed.",
      );
      publish({ ...state, running: false, checks: report.checks, report, error });
    })
    .catch((error: unknown) => {
      if (state.jobId !== jobId) return;
      const detail = errorDetail(error);
      appendSessionLog(`Device checks failed: ${detail}`);
      const stage =
        typeof error === "object" && error !== null && "stage" in error ? error.stage : "usb";
      const failedId = checkIds.find((id) => id === stage) ?? "usb";
      publish({
        ...state,
        running: false,
        error: detail,
        checks: state.checks.map((check) => ({
          ...check,
          status: check.id === failedId ? "failed" : "skipped",
          detail: check.id === failedId ? detail : "A preceding check failed",
        })),
      });
    });
}

export function acceptUnknownHardware() {
  if (
    state.running ||
    state.reconnecting ||
    state.replacement ||
    !state.device ||
    state.report?.cleanup.state !== "idle" ||
    state.report.issue?.kind !== "unknown_hardware" ||
    state.report.check_id === undefined
  )
    return;
  appendSessionLog(
    `User accepted experimental installation for HwVr 0x${state.report.issue.hardware_version.toString(16).padStart(8, "0")}.`,
  );
  startDeviceChecks(state.device, state.report.check_id);
}

export async function retryDeviceChecks() {
  if (state.running || state.reconnecting || !state.device) return;
  const previous = state.device;
  appendSessionLog("Retry requested: looking for an iPod in DFU mode.");
  publish({ ...state, reconnecting: true, replacement: null });
  try {
    const devices = (await discoverDevices()).filter((device) => device.dfu_candidate);
    if (devices.length !== 1) {
      throw devices.length > 1
        ? "More than one iPod detected. Leave one connected, then try again."
        : "Reconnect your iPod in DFU mode, then try again.";
    }
    const device = devices[0];
    const sameLocation =
      device.port_path.length > 0 &&
      device.selector.bus === previous.selector.bus &&
      device.selector.address === previous.selector.address &&
      device.port_path.join(".") === previous.port_path.join(".");
    publish({ ...state, reconnecting: false, replacement: sameLocation ? null : device });
    if (sameLocation) startDeviceChecks(device);
    else appendSessionLog("Reconnected iPod requires confirmation before checking.");
  } catch (error) {
    const detail = errorDetail(error);
    appendSessionLog(`Reconnection failed: ${detail}`);
    publish({ ...state, reconnecting: false, error: detail });
  }
}
