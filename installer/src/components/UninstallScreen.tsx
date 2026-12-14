import React from "react";
import { useHeadingFocus } from "../hooks/useHeadingFocus";
import { errorDetail } from "../lib/errors";
import { t } from "../lib/i18n.ts";
import {
  chooseLocalPackage,
  type PackageInfo,
  packageErrorMessage,
  preparePackage,
} from "../lib/package";
import { appendSessionLog } from "../lib/sessionLog";
import { LocalPackagePicker } from "./LocalPackagePicker";
import { Button } from "./ui/Button";
import { InstallerScreen } from "./ui/InstallerScreen";
import { StatusSymbol } from "./ui/StatusSymbol";

interface IUninstallScreenProps {
  localPackage: PackageInfo | null;
  onSelectPackage: (value: PackageInfo | null) => void;
  keepFiles: boolean;
  onKeepFiles: (value: boolean) => void;
  onContinue: (packageDigest: string) => void;
  onBack: () => void;
}

/** The package carries the bootloader uninstaller, so it is prepared here as the
 * firmware screen does for an install, without an IPSW. */
const UninstallScreen: React.FC<IUninstallScreenProps> = ({
  localPackage,
  onSelectPackage,
  keepFiles,
  onKeepFiles,
  onContinue,
  onBack,
}) => {
  const { headingRef } = useHeadingFocus();
  const [loading, setLoading] = React.useState<"choose" | "prepare" | null>(null);
  const [packageError, setPackageError] = React.useState("");

  const run = async (action: "choose" | "prepare") => {
    setLoading(action);
    setPackageError("");
    try {
      if (action === "choose") {
        const selected = await chooseLocalPackage();
        if (selected) {
          onSelectPackage(selected);
          appendSessionLog(`Local package loaded: ${selected.filename} (${selected.version}).`);
        }
        return;
      }
      const selected = await preparePackage(null, localPackage);
      appendSessionLog(`Package ready: ${selected.version} (${selected.digest}).`);
      onContinue(selected.digest);
    } catch (error) {
      const detail = errorDetail(error);
      const message = packageErrorMessage(detail);
      setPackageError(
        action === "choose"
          ? t("Package loading failed: {detail}", { detail: message })
          : t("Package preparation failed: {detail}", { detail: message }),
      );
      appendSessionLog(
        `${action === "choose" ? "Package loading" : "Package preparation"} failed: ${detail}`,
      );
    } finally {
      setLoading(null);
    }
  };

  return (
    <InstallerScreen.Root aria-labelledby="uninstall-title">
      <div className="mx-auto mb-3 size-16" aria-hidden="true">
        <StatusSymbol tone="warning" />
      </div>
      <InstallerScreen.Title id="uninstall-title" ref={headingRef} tabIndex={-1}>
        {t("Restore Original Firmware")}
      </InstallerScreen.Title>
      <InstallerScreen.Description className="max-w-125">
        {t("Your iPod will start up with Apple’s firmware again. This won’t affect your music.")}
      </InstallerScreen.Description>
      <label className="installer-well mx-auto mt-7 flex max-w-125 cursor-pointer items-start gap-3 rounded-lg p-4 text-left">
        <input
          type="checkbox"
          className="mt-1 accent-focus"
          checked={keepFiles}
          disabled={!!loading}
          onChange={(event) => onKeepFiles(event.target.checked)}
        />
        <span className="text-[13px] leading-5">
          <span className="block font-medium text-ink">{t("Keep the RenewOS files")}</span>
          <span className="mt-1 block text-[12px] text-body">
            {keepFiles
              ? t(
                  "The installer will restore Apple’s bootloader without deleting any RenewOS files.",
                )
              : t(
                  "If you leave this unchecked, the installer will delete RenewOS, its extensions and their settings.",
                )}
          </span>
        </span>
      </label>
      <LocalPackagePicker
        localPackage={localPackage}
        loading={loading}
        disabled={!!loading}
        packageError={packageError}
        onChoose={() => run("choose")}
        onIncluded={() => {
          onSelectPackage(null);
          setPackageError("");
          appendSessionLog("Included RenewOS package selected.");
        }}
      />
      <InstallerScreen.Actions>
        <Button.Root disabled={!!loading} onClick={onBack}>
          <Button.Label>{t("Back")}</Button.Label>
        </Button.Root>
        <Button.Root intent="primary" disabled={!!loading} onClick={() => run("prepare")}>
          <Button.Label>{loading === "prepare" ? t("Preparing…") : t("Continue")}</Button.Label>
        </Button.Root>
      </InstallerScreen.Actions>
    </InstallerScreen.Root>
  );
};

export { UninstallScreen };
