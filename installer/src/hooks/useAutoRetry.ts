import React from "react";
import {
  acceptUnknownHardware,
  checkDetail,
  getCheckState,
  startDeviceChecks,
  subscribeToChecks,
} from "../lib/deviceChecks";
import { t } from "../lib/i18n.ts";
import { appendSessionLog } from "../lib/sessionLog";
import { useDfuDetection } from "./useDfuDetection";

/** How long the iPod has to stay in DFU before the retry starts, so a user
 * still holding the buttons does not reset it in the middle of the checks. */
const SETTLE_MS = 3000;

/**
 * Waits for the iPod of a failed install to come back in DFU, checks it, and
 * calls `onReady` once it passes. The iPod counts as back only after it left
 * the bus or re-enumerated at another address: a hung iPod stays on the bus,
 * and one still idle in DFU has to be put back in DFU by the user first, or a
 * lasting failure would retry forever. A failed check waits the same way.
 * While `paused`, it keeps watching but does not start the checks.
 */
export function useAutoRetry(enabled: boolean, onReady: () => void, paused = false) {
  const checks = React.useSyncExternalStore(subscribeToChecks, getCheckState);
  const [checking, setChecking] = React.useState(false);
  const [error, setError] = React.useState<string | null>(null);
  const expected = React.useRef<{ serial?: string; override?: boolean } | null>(null);
  const jobId = React.useRef(0);
  const ready = React.useRef(onReady);
  ready.current = onReady;
  const active = enabled && !checking;
  const detection = useDfuDetection(active, "retry");
  const { device, scanned, failed, connection: found } = detection;

  React.useEffect(() => {
    if (!enabled) return;
    const previous = getCheckState();
    expected.current = {
      serial: previous.report?.identity?.serial,
      override: previous.report?.hardware_override,
    };
    setChecking(false);
    setError(null);
  }, [enabled]);

  // `device` is a new object on every poll; `found` names the same iPod.
  // biome-ignore lint/correctness/useExhaustiveDependencies: see above
  React.useEffect(() => {
    if (!active || !device || paused || checks.running || checks.reconnecting) return;
    const timer = setTimeout(() => {
      const before = getCheckState().jobId;
      startDeviceChecks(device);
      if (getCheckState().jobId === before) return;
      jobId.current = getCheckState().jobId;
      appendSessionLog("iPod back in DFU mode; checking it before retrying.");
      setError(null);
      setChecking(true);
    }, SETTLE_MS);
    return () => clearTimeout(timer);
  }, [active, found, paused, checks.running, checks.reconnecting]);

  React.useEffect(() => {
    if (paused || !checking || checks.running || checks.jobId !== jobId.current) return;
    const report = checks.report;
    if (report?.issue?.kind === "unknown_hardware" && expected.current?.override) {
      // The user already accepted this hardware for the install that failed.
      acceptUnknownHardware();
      if (getCheckState().jobId !== checks.jobId) {
        jobId.current = getCheckState().jobId;
        return;
      }
    }
    const serial = report?.identity?.serial;
    if (checks.error || (expected.current?.serial && serial !== expected.current.serial)) {
      appendSessionLog(
        `Retry waiting: ${checks.error ?? "This is a different iPod. Connect the one you were installing to."}`,
      );
      setError(
        checks.error
          ? checkDetail(checks.error)
          : t("This is a different iPod. Connect the one you were installing to."),
      );
      setChecking(false);
      return;
    }
    jobId.current = -1;
    setChecking(false);
    ready.current();
  }, [checking, checks, paused]);

  // Empty until the first scan, so the status region exists before its first
  // message and screen readers announce it.
  const status = checking
    ? t("Checking your iPod…")
    : device
      ? t("Let go now.")
      : !scanned && !failed
        ? ""
        : detection.message;
  return { status, error, checking };
}
