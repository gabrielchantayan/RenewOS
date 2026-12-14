import React from "react";
import { nativeMessage, t } from "../lib/i18n.ts";
import { type UpdateState, updateIsBusy } from "../lib/updates";
import { Button } from "./ui/Button";
import { InstallationProgress } from "./ui/InstallationProgress";

interface Props {
  state: UpdateState;
  onCheck: () => void;
  onInstall: () => void;
  onDownload: () => void;
  onLater: () => void;
}

export const InstallerUpdate: React.FC<Props> = ({
  state,
  onCheck,
  onInstall,
  onDownload,
  onLater,
}) => {
  const { status, info, error, progress, dismissed } = state;
  const [manualCheck, setManualCheck] = React.useState(false);
  const showCurrent = manualCheck && status === "current";
  React.useEffect(() => {
    if (!manualCheck || status === "checking") return;
    const timeout = window.setTimeout(() => setManualCheck(false), status === "current" ? 2500 : 0);
    return () => window.clearTimeout(timeout);
  }, [manualCheck, status]);
  const busy = updateIsBusy(status);
  const available = !!info?.version && !dismissed;
  const version = info
    ? t("Installer {version}", { version: info.current_version })
    : t("Installer");
  if (status === "disabled") return null;
  if (!busy && !available && status !== "error") {
    return (
      <div
        className="mt-5 flex items-center justify-center gap-3 text-[12px] text-muted"
        aria-live="polite"
      >
        <p>{version}</p>
        <button
          type="button"
          disabled={status === "checking" || showCurrent}
          onClick={() => {
            setManualCheck(true);
            onCheck();
          }}
          className="aqua-button aqua-button-compact"
        >
          {status === "checking"
            ? t("Checking for updates…")
            : showCurrent
              ? t("Up to date")
              : t("Check for updates")}
        </button>
      </div>
    );
  }
  return (
    <section
      className="installer-update installer-well mx-auto mt-4 max-w-125 p-3 text-left"
      aria-label={t("Installer update")}
    >
      <div role="status" aria-live="polite">
        <p className="text-[14px] font-medium text-ink">
          {status === "downloading"
            ? t("Downloading installer update…")
            : status === "installing"
              ? t("Installing update…")
              : status === "error"
                ? t("Installer update failed")
                : t("Installer update available")}
        </p>
        <p className="mt-1 text-[13px] leading-6 text-body">
          {busy
            ? t("The installer will restart when the update is ready.")
            : available
              ? t("Version {version} is available.", { version: info?.version ?? "" })
              : t("Please try again or download the latest installer.")}
        </p>
      </div>
      {busy && (
        <div className="mt-4">
          <InstallationProgress
            label={t("Installer update download")}
            value={progress}
            complete={false}
          />
        </div>
      )}
      {error && (
        <p role="alert" className="mt-2 break-words text-[12px] leading-5 text-error">
          {nativeMessage(error)}
        </p>
      )}
      {!busy && (
        <div className="mt-4 flex flex-wrap gap-2">
          {available && info?.mode === "automatic" ? (
            <Button.Root intent="primary" size="compact" onClick={onInstall}>
              <Button.Label>{t("Update and restart")}</Button.Label>
            </Button.Root>
          ) : (
            <Button.Root size="compact" onClick={status === "error" ? onCheck : onDownload}>
              <Button.Label>
                {status === "error" ? t("Try again") : t("Download update")}
              </Button.Label>
            </Button.Root>
          )}
          {status === "error" ? (
            <Button.Root size="compact" onClick={onDownload}>
              <Button.Label>{t("Download manually")}</Button.Label>
            </Button.Root>
          ) : (
            <Button.Root size="compact" onClick={onLater}>
              <Button.Label>{t("Later")}</Button.Label>
            </Button.Root>
          )}
        </div>
      )}
    </section>
  );
};
