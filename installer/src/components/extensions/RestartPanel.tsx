import type React from "react";
import { type ExtensionsState, ejectAndReboot, operationRunning } from "../../lib/extensions";
import { nativeMessage, t } from "../../lib/i18n.ts";
import { Button } from "../ui/Button";
import { Spinner } from "../ui/Spinner";
import { StatusSymbol } from "../ui/StatusSymbol";

const Panel: React.FC<{
  alert?: boolean;
  ejecting?: boolean;
  title: string;
  children?: React.ReactNode;
  action?: React.ReactNode;
}> = ({ alert, ejecting, title, children, action }) => (
  <div
    role={alert ? "alert" : "status"}
    className="mt-2 flex flex-wrap items-center gap-2 border-t border-line pt-2"
  >
    <span className="flex size-6 shrink-0 items-center justify-center">
      {ejecting ? <Spinner className="size-5" /> : <StatusSymbol tone="warning" />}
    </span>
    <div className="min-w-52 flex-1">
      <p className="font-bold">{title}</p>
      {children}
    </div>
    {action}
  </div>
);

/** Restart guidance for changes made while the iPod is mounted. */
const RestartPanel: React.FC<{ state: ExtensionsState }> = ({ state }) => {
  const { eject, snapshot } = state;

  if (eject.status === "ejecting") {
    return (
      <Panel
        ejecting
        title={t("Ejecting your iPod…")}
        action={
          <Button.Root size="compact" disabled>
            <Button.Label>{t("Restart iPod")}</Button.Label>
          </Button.Root>
        }
      >
        <p className="text-xs text-body">
          {t("Wait for your iPod to restart before you unplug it.")}
        </p>
      </Panel>
    );
  }

  if (!state.restartNeeded) return null;
  const canRestart = !!snapshot?.device.ejectReboot;
  const disabled = operationRunning(state) || !snapshot;

  if (eject.status === "failed") {
    return (
      <Panel
        alert
        title={t("Couldn’t eject your iPod")}
        action={
          <Button.Root size="compact" disabled={disabled} onClick={() => void ejectAndReboot()}>
            <Button.Label>{t("Try again")}</Button.Label>
          </Button.Root>
        }
      >
        <p className="text-error">
          {eject.error
            .split(/\. (?=Could not cancel the reboot request: )/)
            .map(nativeMessage)
            .join(". ")}
        </p>
        <p className="mt-1 text-xs text-body">
          {t(
            "Your changes are saved. Close any apps using your iPod and try again, or eject it manually and hold down Menu and the center button to restart.",
          )}
        </p>
      </Panel>
    );
  }

  return (
    <Panel
      title={t("Restart your iPod to load your changes")}
      action={
        canRestart && (
          <Button.Root size="compact" disabled={disabled} onClick={() => void ejectAndReboot()}>
            <Button.Label>{t("Restart iPod")}</Button.Label>
          </Button.Root>
        )
      }
    >
      {!canRestart && (
        <p className="text-xs text-body">
          {t("Eject your iPod, then hold down Menu and the center button.")}
        </p>
      )}
    </Panel>
  );
};

export { RestartPanel };
