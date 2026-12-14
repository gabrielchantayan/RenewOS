import React from "react";
import { useHeadingFocus } from "../hooks/useHeadingFocus";
import { t } from "../lib/i18n.ts";
import { getInstallationState, subscribeToInstallation } from "../lib/installation";
import { Button } from "./ui/Button";
import { InstallerScreen } from "./ui/InstallerScreen";
import { rich } from "./ui/RichText.tsx";
import { StatusSymbol } from "./ui/StatusSymbol";

interface ISuccessScreenProps {
  onDone: () => void;
}

const bootOptions = [
  { controls: t("Hold Menu or enable Hold"), system: t("Original Apple firmware") },
  { controls: t("Hold Previous"), system: t("RenewOS safe mode") },
  { controls: t("Hold Previous + Next"), system: t("Minimal recovery") },
  { controls: t("No buttons"), system: "RenewOS" },
  { controls: t("Hold Play/Pause"), system: t("Rockbox (if installed separately)") },
];

const SuccessScreen: React.FC<ISuccessScreenProps> = ({ onDone }) => {
  const { headingRef } = useHeadingFocus();
  const { operation, outcome, keepFiles, leftovers, checkExtensions } = React.useSyncExternalStore(
    subscribeToInstallation,
    getInstallationState,
  );
  const uninstalled = outcome === "files_removed" || outcome === "uninstaller_sent";

  return (
    <InstallerScreen.Root aria-labelledby="success-title">
      <div className="mx-auto mb-3 size-14">
        <StatusSymbol tone="success" />
      </div>
      <InstallerScreen.Title id="success-title" ref={headingRef} tabIndex={-1}>
        {uninstalled
          ? t("Returning to Apple’s firmware")
          : operation === "recovery" || operation === "repair"
            ? t("RenewOS restored")
            : outcome === "files_updated"
              ? t("RenewOS updated")
              : t("Finishing installation")}
      </InstallerScreen.Title>
      <InstallerScreen.Description className="max-w-125">
        {uninstalled &&
          (keepFiles ? (
            <>{t("Your RenewOS files are still on your iPod.")} </>
          ) : (
            !leftovers.length && <>{t("The installer removed the RenewOS files.")} </>
          ))}
        {t("Wait for your iPod to restart before you unplug it.")}
      </InstallerScreen.Description>
      {checkExtensions && (
        <aside
          aria-labelledby="extension-updates-title"
          className="mx-auto mt-5 flex max-w-125 items-start gap-3 rounded-xl border border-warning bg-panel px-4 py-3 text-left"
        >
          <div className="mt-0.5 size-7 shrink-0">
            <StatusSymbol tone="warning" />
          </div>
          <div>
            <h2 id="extension-updates-title" className="text-[16px] font-bold text-ink">
              {t("Check for extension updates")}
            </h2>
            <p className="mt-1 text-[14px] leading-5 text-ink">
              {rich("Reconnect your iPod, then open {manage} and choose {update} if available.", {
                manage: <strong>{t("Manage Extensions")}</strong>,
                update: <strong>{t("Update all")}</strong>,
              })}
            </p>
          </div>
        </aside>
      )}
      {leftovers.length > 0 && (
        <p className="mx-auto mt-5 max-w-125 text-[13px] leading-6 text-body">
          {t(
            "The installer couldn’t remove these files: {files}. Apple’s firmware ignores them, but you can delete them in disk mode.",
            { files: leftovers.join("; ") },
          )}
        </p>
      )}
      {!uninstalled && (
        <div className="mx-auto mt-7 max-w-125">
          <p className="mb-3 text-[13px] leading-5 text-body">
            {rich(
              "Once you’ve checked that RenewOS works, reconnect your iPod and open {diagnostics} to save a recovery point.",
              { diagnostics: <strong>{t("Device diagnostics")}</strong> },
            )}
          </p>
          <p className="text-[13px] leading-6 text-body">{t("Startup options")}</p>
          <dl className="installer-panel mt-2 px-4 text-[13px]">
            {bootOptions.map(({ controls, system }) => (
              <div
                key={system}
                className="flex flex-wrap items-center justify-between gap-x-5 gap-y-1 border-b border-line py-1 text-left last:border-0"
              >
                <dt className="text-body">{controls}</dt>
                <dd className="font-medium text-ink">{system}</dd>
              </div>
            ))}
          </dl>
          <p className="mt-3 text-[12px] leading-5 text-muted">
            {t(
              "To restart manually, hold down Menu and the center button until the screen goes black, then let go.",
            )}
          </p>
        </div>
      )}
      <InstallerScreen.Actions>
        <Button.Root intent="primary" onClick={onDone}>
          <Button.Label>{t("Done")}</Button.Label>
        </Button.Root>
      </InstallerScreen.Actions>
    </InstallerScreen.Root>
  );
};

export { SuccessScreen };
