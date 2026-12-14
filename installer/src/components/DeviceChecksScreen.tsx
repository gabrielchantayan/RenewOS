import React from "react";
import { useHeadingFocus } from "../hooks/useHeadingFocus";
import { describeCheckFailure } from "../lib/checkFailure";
import {
  acceptUnknownHardware,
  type Check,
  type CheckId,
  checkDetail,
  getCheckState,
  retryDeviceChecks,
  startDeviceChecks,
  subscribeToChecks,
} from "../lib/deviceChecks";
import { t } from "../lib/i18n.ts";
import type { Recovery } from "../lib/installation";
import { Button } from "./ui/Button";
import { CheckList, type CheckStatus } from "./ui/CheckList";
import { HelpDisclosure } from "./ui/HelpDisclosure";
import { InstallerScreen } from "./ui/InstallerScreen";
import { rich } from "./ui/RichText.tsx";

interface IDeviceChecksScreenProps {
  onContinue: (recovery?: Recovery) => void;
  repair: boolean;
  /** The checks lead into an uninstall, which needs no firmware file. */
  uninstall?: boolean;
  onBack: () => void;
  onChangeFirmware: () => void;
}

const groups: { id: string; label: string; checks: CheckId[] }[] = [
  { id: "connection", label: t("iPod connection"), checks: ["usb", "access", "dfu"] },
  { id: "compatibility", label: t("iPod compatibility"), checks: ["rom", "model"] },
  { id: "firmware", label: t("Apple firmware"), checks: ["version"] },
];

const labels: Record<CheckId, string> = {
  usb: t("USB connection"),
  access: t("USB access"),
  dfu: t("DFU state"),
  rom: "BootROM",
  model: t("Model and hardware"),
  version: t("Recorded firmware"),
};

const announcements: Record<CheckId, string> = {
  usb: t("Checking USB connection."),
  access: t("Checking USB access."),
  dfu: t("Checking DFU state."),
  rom: t("Checking BootROM."),
  model: t("Checking Model and hardware."),
  version: t("Checking Recorded firmware."),
};

const statusLabels: Record<Check["status"], string> = {
  pending: t("pending"),
  running: t("running"),
  passed: t("passed"),
  failed: t("failed"),
  skipped: t("skipped"),
};

function groupStatus(checks: Check[]): CheckStatus {
  if (checks.some((check) => check.status === "failed")) return "failed";
  if (checks.every((check) => check.status === "passed")) return "passed";
  if (checks.some((check) => check.status === "skipped")) return "skipped";
  if (checks.some((check) => check.status === "running" || check.status === "passed"))
    return "checking";
  return "pending";
}

const DeviceChecksScreen: React.FC<IDeviceChecksScreenProps> = ({
  onContinue,
  uninstall = false,
  repair,
  onBack,
  onChangeFirmware,
}) => {
  const { checks, running, report, error, progress, device, reconnecting, replacement } =
    React.useSyncExternalStore(subscribeToChecks, getCheckState);
  const { headingRef } = useHeadingFocus();
  const [choice, setChoice] = React.useState<"reinstall" | Recovery | null>(null);
  const point = repair ? report?.recovery : null;
  const choiceReady =
    !repair ||
    choice === "reinstall" ||
    (choice && ("restorePrevious" in choice || choice.recoveryDigest === point?.digest));
  const complete =
    !running &&
    !reconnecting &&
    !replacement &&
    !error &&
    report?.compatible === true &&
    report.cleanup.state === "idle";
  React.useEffect(() => {
    if (complete && report?.hardware_override && !repair) onContinue();
  }, [complete, report?.hardware_override, repair, onContinue]);
  const current = checks.find((check) => check.status === "running");
  const failure =
    !running && !reconnecting && !replacement && error
      ? describeCheckFailure(report, checkDetail(error))
      : null;
  const results: Record<string, string> = {
    connection: t("Connected"),
    compatibility: report?.hardware_override
      ? t("Experimental")
      : (report?.identity?.model ?? t("Supported")),
    firmware: report?.identity?.recorded_firmware ?? t("Supported"),
  };

  return (
    <InstallerScreen.Root aria-labelledby="checks-title">
      <InstallerScreen.Title id="checks-title" ref={headingRef} tabIndex={-1}>
        {replacement
          ? t("Check this iPod?")
          : complete
            ? t("Checks complete")
            : error
              ? (failure?.title ?? t("Couldn’t complete the checks."))
              : t("Checking your iPod")}
      </InstallerScreen.Title>
      <CheckList.Root className="mt-9 max-w-124" aria-label={t("Device checks")}>
        {groups.map((group) => {
          const status = groupStatus(checks.filter((check) => group.checks.includes(check.id)));
          const result =
            status === "passed"
              ? results[group.id]
              : status === "failed"
                ? t("Failed")
                : status === "skipped"
                  ? t("Skipped")
                  : status === "checking"
                    ? t("Checking…")
                    : t("Waiting");
          return (
            <CheckList.Item key={group.id} status={status}>
              <CheckList.Label>{group.label}</CheckList.Label>
              <CheckList.Result>{result}</CheckList.Result>
            </CheckList.Item>
          );
        })}
      </CheckList.Root>
      <p className="sr-only" role="status" aria-live="polite" aria-atomic="true">
        {reconnecting
          ? t("Looking for your iPod.")
          : replacement
            ? t("An iPod was detected. Check the connected iPod to continue.")
            : complete
              ? repair
                ? t("Checks complete. Choose how to repair RenewOS.")
                : report?.hardware_override
                  ? uninstall
                    ? t("Experimental override accepted. Continuing uninstall.")
                    : t("Experimental override accepted. Continuing installation.")
                  : t("All checks passed. Continue is available.")
              : error
                ? (failure?.message ?? t("Checks stopped. Review the error and try again."))
                : current
                  ? announcements[current.id]
                  : t("Finishing checks…")}
      </p>
      {replacement && (
        <p className="mx-auto mt-5 max-w-124 text-[13px] leading-6 text-body" role="status">
          {t("Make sure this is the iPod you want to use before you continue.")}
        </p>
      )}
      {failure && (
        <div className="mx-auto mt-5 max-w-124 text-[13px] leading-6 text-body" role="alert">
          <p className={failure.action === "retry" ? "break-words text-error" : "break-words"}>
            {failure.message}
          </p>
        </div>
      )}
      <HelpDisclosure label={t("Check details")}>
        <dl className="space-y-3">
          {checks.map((check) => (
            <div key={check.id}>
              <dt className="font-bold text-ink">
                {labels[check.id]} · {statusLabels[check.status]}
              </dt>
              <dd className="break-words">
                {check.detail ? checkDetail(check.detail) : t("Waiting")}
                {check.id === "rom" && check.status === "running" && progress && (
                  <span> · {Math.floor((progress.completed / progress.total) * 100)}%</span>
                )}
              </dd>
            </div>
          ))}
          {report && (
            <div>
              <dt className="font-bold text-ink">{t("DFU cleanup")}</dt>
              <dd>
                {report.cleanup.state === "idle"
                  ? t("Ready")
                  : report.cleanup.detail
                    ? checkDetail(report.cleanup.detail)
                    : t("Not attempted")}
              </dd>
            </div>
          )}
        </dl>
      </HelpDisclosure>
      {complete && repair && report?.recovery_error && (
        <p role="alert" className="mt-3 text-sm text-warning">
          {t("Recovery unavailable: {detail}", { detail: checkDetail(report.recovery_error) })}
        </p>
      )}
      {complete && repair && (
        <fieldset className="installer-panel mx-auto mt-5 max-w-124 space-y-3 p-4 text-left text-[13px] text-body">
          <legend className="font-bold text-ink">{t("Choose a repair")}</legend>
          <label className="flex items-start gap-2">
            <input
              type="radio"
              name="repair"
              checked={!!choice && choice !== "reinstall" && "restorePrevious" in choice}
              onChange={() => setChoice({ restorePrevious: true })}
            />
            <span>
              {rich("{repair} using the backup on your iPod, if it’s still available.", {
                repair: <strong>{t("Repair an interrupted update")}</strong>,
              })}
            </span>
          </label>
          {point && (
            <label className="flex items-start gap-2">
              <input
                type="radio"
                name="repair"
                checked={
                  !!choice &&
                  choice !== "reinstall" &&
                  "recoveryDigest" in choice &&
                  choice.recoveryDigest === point.digest
                }
                onChange={() => setChoice({ recoveryDigest: point.digest })}
              />
              <span>
                {rich(
                  "{restore} from this computer. This replaces the firmware, loader, system image and theme without changing the bootloader, your music or your extensions.",
                  {
                    restore: (
                      <strong>{t("Restore RenewOS {version}", { version: point.version })}</strong>
                    ),
                  },
                )}
                <span className="mt-1 block break-all font-mono text-xs">
                  {t("OS SHA-256")} · {point.osos}
                </span>
              </span>
            </label>
          )}
          <label className="flex items-start gap-2">
            <input
              type="radio"
              name="repair"
              checked={choice === "reinstall"}
              onChange={() => setChoice("reinstall")}
            />
            <span>
              {rich("{reinstall} from the selected package and keep your settings.", {
                reinstall: <strong>{t("Reinstall RenewOS")}</strong>,
              })}
            </span>
          </label>
        </fieldset>
      )}
      <InstallerScreen.Actions>
        {failure?.action === "override" ? (
          <>
            <Button.Root onClick={onBack}>
              <Button.Label>{t("DFU guide")}</Button.Label>
            </Button.Root>
            <Button.Root intent="danger" onClick={acceptUnknownHardware}>
              <Button.Label>
                {uninstall
                  ? t("Uninstall anyway (experimental)")
                  : t("Install anyway (experimental)")}
              </Button.Label>
            </Button.Root>
          </>
        ) : failure?.action === "another-ipod" ? (
          <Button.Root onClick={onBack}>
            <Button.Label>{t("Check another iPod")}</Button.Label>
          </Button.Root>
        ) : failure?.action === "firmware" ? (
          <Button.Root onClick={onChangeFirmware}>
            <Button.Label>{uninstall ? t("Change package") : t("Change firmware")}</Button.Label>
          </Button.Root>
        ) : error || replacement ? (
          <React.Fragment>
            <Button.Root disabled={reconnecting} onClick={onBack}>
              <Button.Label>{t("DFU guide")}</Button.Label>
            </Button.Root>
            <Button.Root
              intent="primary"
              disabled={running || reconnecting || !device}
              onClick={() => {
                if (replacement) startDeviceChecks(replacement);
                else void retryDeviceChecks();
              }}
            >
              <Button.Label>
                {reconnecting
                  ? t("Looking for iPod…")
                  : replacement
                    ? t("Check reconnected iPod")
                    : t("Try again")}
              </Button.Label>
            </Button.Root>
          </React.Fragment>
        ) : (
          <Button.Root
            intent={uninstall ? "danger" : "primary"}
            disabled={!complete || !choiceReady}
            onClick={() => {
              if (complete && choiceReady)
                onContinue(choice && choice !== "reinstall" ? choice : undefined);
            }}
          >
            <Button.Label>
              {repair
                ? t("Start repair")
                : uninstall
                  ? t("Restore original firmware")
                  : t("Continue")}
            </Button.Label>
          </Button.Root>
        )}
      </InstallerScreen.Actions>
    </InstallerScreen.Root>
  );
};

export { DeviceChecksScreen };
