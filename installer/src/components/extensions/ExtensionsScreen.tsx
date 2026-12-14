import { useExtensionMounts } from "../../hooks/useExtensionMounts";
import { useHeadingFocus } from "../../hooks/useHeadingFocus";
import { type BundledExtension, checkCompatibility, extensionName } from "../../lib/catalog";
import type { InstalledExtension } from "../../lib/extensionDevice";
import {
  availableUpdates,
  type ExtensionsState,
  installExtension,
  installedCompatibility,
  installLocal,
  loadExtensions,
  operationRunning,
  removeExtension,
  removeGame,
  updateAll,
} from "../../lib/extensions";
import { nativeMessage, t } from "../../lib/i18n.ts";
import { Button } from "../ui/Button";
import { InstallerScreen } from "../ui/InstallerScreen";
import { DeviceStatus } from "./DeviceStatus";

function ExtensionRow({
  state,
  pkg,
  copy,
  update,
}: {
  state: ExtensionsState;
  pkg?: BundledExtension;
  copy?: InstalledExtension;
  update?: boolean;
}) {
  const entry = copy ?? pkg;
  if (!entry) return null;
  const check = pkg && state.snapshot && checkCompatibility(pkg, state.snapshot.device);
  const installed = copy && installedCompatibility(copy.id, state.snapshot);
  const problem = installed ?? check;
  const replace = copy && installed?.compatible === false;
  const disabled = operationRunning(state) || !state.snapshot;
  return (
    <li>
      <div className="min-w-0 flex-1">
        <strong>{extensionName(entry)}</strong>{" "}
        <span className="text-xs text-muted">
          {entry.version}
          {copy && ` · ${t("Installed")}`}
          {pkg && (update || replace) && ` → ${pkg.version}`}
        </span>
        <p className="text-xs text-body">
          {entry.id === "homebrew"
            ? t("Run homebrew games and apps on your iPod.")
            : entry.id === "iap-auth-bypass"
              ? t("Allow accessories without iAP authentication.")
              : `${entry.id} · RVX ${entry.api}`}
        </p>
        {problem && (
          <p className="text-xs text-warning">
            {problem.compatible ? problem.warning : problem.reason}
          </p>
        )}
        {replace && check && !check.compatible && (
          <p className="text-xs text-warning">
            {t("Bundled version: {reason}", { reason: check.reason })}
          </p>
        )}
      </div>
      {pkg && (!copy || update || replace) && (
        <Button.Root
          size="compact"
          disabled={disabled || !check?.compatible}
          onClick={() => void installExtension(pkg.id)}
        >
          <Button.Label>{update ? t("Update") : copy ? t("Replace") : t("Install")}</Button.Label>
        </Button.Root>
      )}
      {copy && (
        <Button.Root
          size="compact"
          disabled={disabled}
          onClick={() => void removeExtension(copy.id)}
        >
          <Button.Label>{t("Remove")}</Button.Label>
        </Button.Root>
      )}
    </li>
  );
}

export function ExtensionsScreen({ onBack }: { onBack: () => void }) {
  const state = useExtensionMounts();
  const { headingRef } = useHeadingFocus();
  const { packages, snapshot } = state;
  const updates = availableUpdates(state);
  const busy = operationRunning(state);
  const local = snapshot?.installed.filter((copy) => !packages.some((pkg) => pkg.id === copy.id));

  return (
    <InstallerScreen.Root aria-labelledby="extensions-title">
      <InstallerScreen.Title id="extensions-title" ref={headingRef} tabIndex={-1}>
        {t("Manage Extensions")}
      </InstallerScreen.Title>
      <DeviceStatus state={state} />
      <div className="mt-3 space-y-3 text-left">
        <section className="extension-list">
          <div className="tool-list-header">
            <h2>{t("Optional extensions")}</h2>
            <div className="flex gap-2">
              {updates.length > 0 && (
                <Button.Root size="compact" disabled={busy} onClick={() => void updateAll()}>
                  <Button.Label>{t("Update all")}</Button.Label>
                </Button.Root>
              )}
              <Button.Root
                size="compact"
                disabled={busy || !snapshot}
                onClick={() => void installLocal("extension")}
              >
                <Button.Label>{t("Install local .rvx…")}</Button.Label>
              </Button.Root>
            </div>
          </div>
          <p className="text-body">
            {t("Extensions run code on your iPod. Only install them from sources you trust.")}
          </p>
          {state.packageError && (
            <p className="text-error" role="alert">
              {t("Bundled extensions unavailable: {error}", {
                error: nativeMessage(state.packageError),
              })}
            </p>
          )}
          <ul>
            {packages.map((pkg) => (
              <ExtensionRow
                key={pkg.id}
                state={state}
                pkg={pkg}
                copy={snapshot?.installed.find((copy) => copy.id === pkg.id)}
                update={updates.includes(pkg)}
              />
            ))}
            {local?.map((copy) => (
              <ExtensionRow key={copy.id} state={state} copy={copy} />
            ))}
          </ul>
          {snapshot?.unrecognized.map((path) => (
            <p key={path} className="text-warning">
              {t("Unrecognized or reserved package: {path}", { path })}
            </p>
          ))}
        </section>
        <section className="extension-list">
          <div className="tool-list-header">
            <h2>{t("Homebrew games and apps")}</h2>
            <Button.Root
              size="compact"
              disabled={busy || !snapshot}
              onClick={() => void installLocal("game")}
            >
              <Button.Label>{t("Install local ZIP…")}</Button.Label>
            </Button.Root>
          </div>
          <p className="text-body">{t("Install the Homebrew extension to run games and apps.")}</p>
          <ul>
            {snapshot?.games.map((game) => (
              <li key={game.id}>
                <span className="min-w-0 flex-1">
                  <strong>{game.id}</strong>{" "}
                  <span className="text-xs text-muted">{game.version}</span>
                </span>
                <Button.Root
                  size="compact"
                  disabled={busy}
                  onClick={() => void removeGame(game.id)}
                >
                  <Button.Label>{t("Remove")}</Button.Label>
                </Button.Root>
              </li>
            ))}
          </ul>
        </section>
      </div>
      <InstallerScreen.Actions>
        <Button.Root disabled={busy} onClick={onBack}>
          <Button.Label>{t("Back")}</Button.Label>
        </Button.Root>
        <Button.Root intent="primary" disabled={busy} onClick={() => void loadExtensions()}>
          <Button.Label>{t("Refresh")}</Button.Label>
        </Button.Root>
      </InstallerScreen.Actions>
    </InstallerScreen.Root>
  );
}
