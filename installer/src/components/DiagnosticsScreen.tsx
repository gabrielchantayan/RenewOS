import React from "react";
import { useHeadingFocus } from "../hooks/useHeadingFocus";
import { invoke } from "../lib/backend";
import type { DeviceInfo } from "../lib/catalog";
import { errorDetail } from "../lib/errors";
import type { InstalledExtension } from "../lib/extensionDevice";
import { installedCompatibility } from "../lib/extensions";
import { nativeMessage, t } from "../lib/i18n.ts";
import { Button } from "./ui/Button";
import { InstallerScreen } from "./ui/InstallerScreen";

interface Diagnostics {
  token: string;
  active: boolean;
  device: DeviceInfo;
  installed: InstalledExtension[];
  unrecognized: string[];
  loader: string | null;
  osos: string | null;
  system: string | null;
  theme: string | null;
  font: string | null;
  library: {
    seed: boolean;
    damaged: string[];
    snapshot: {
      tracks: number;
      artists: number;
      albums: number;
      slot: string;
      generation: number;
    } | null;
  };
}

function Results({ report }: { report: Diagnostics }) {
  const { device, installed, unrecognized, library } = report;
  const { snapshot } = library;
  const ids = new Set(installed.map((copy) => copy.id));
  const issues = [...ids].flatMap((id) => {
    const result = installedCompatibility(id, report);
    if (result && !result.compatible) return [`${id}: ${result.reason}`];
    if (result?.warning) return [`${id}: ${result.warning}`];
    return installed.filter((copy) => copy.id === id).length > 1
      ? [t("{id}: multiple copies", { id })]
      : [];
  });
  return (
    <div className="installer-panel mt-5 space-y-3 p-4 text-left text-[13px] leading-5 text-body">
      <p>
        <strong className="text-ink">{device.model}</strong> · RenewOS{" "}
        {device.firmwareVersion === "Development" ? t("Development") : device.firmwareVersion}
        {device.api && ` · RVX ${device.api}`}
      </p>
      <div>
        <strong className="text-ink">{t("Library")}</strong>
        <p>
          {snapshot
            ? t("{tracks} tracks · {artists} artists · {albums} albums", {
                tracks: snapshot.tracks,
                artists: snapshot.artists,
                albums: snapshot.albums,
              })
            : t("No checksum-verified snapshot found.")}
        </p>
        {snapshot && (
          <p>
            {t("{slot} · Generation {generation} · Checksum verified", {
              slot: snapshot.slot,
              generation: snapshot.generation,
            })}
          </p>
        )}
        {library.damaged.length > 0 && (
          <p className="text-warning">
            {t("Unreadable or damaged: {files}", { files: library.damaged.join(", ") })}
          </p>
        )}
        <p>{library.seed ? t("Optional seed: Present") : t("Optional seed: Absent")}</p>
      </div>
      <div>
        <strong className="text-ink">
          {t("Optional extensions · {count} installed", { count: ids.size })}
        </strong>
        {issues.length === 0 && !unrecognized.length && (
          <p>{t("No compatibility issues found.")}</p>
        )}
        {issues.map((issue) => (
          <p key={issue} className="text-warning">
            {issue}
          </p>
        ))}
        {unrecognized.map((path) => (
          <p key={path} className="text-warning">
            {t("Unrecognized: {path}", { path })}
          </p>
        ))}
      </div>
      <details>
        <summary className="cursor-pointer font-medium text-ink">{t("Firmware SHA-256")}</summary>
        <p className="break-all font-mono text-xs">
          {t("Firmware")} · {report.osos ?? t("Missing")}
        </p>
        <p className="break-all font-mono text-xs">
          {t("Loader")} · {report.loader ?? t("Missing")}
        </p>
        <p className="break-all font-mono text-xs">
          {t("System")} · {report.system ?? t("Missing or invalid")}
        </p>
        <p className="break-all font-mono text-xs">
          {t("Theme")} · {report.theme ?? t("Missing")}
        </p>
        {report.font && (
          <p className="break-all font-mono text-xs">
            {t("Font")} · {report.font}
          </p>
        )}
      </details>
    </div>
  );
}

export function DiagnosticsScreen({ onBack }: { onBack: () => void }) {
  const { headingRef } = useHeadingFocus();
  const [report, setReport] = React.useState<Diagnostics | null>(null);
  const [busy, setBusy] = React.useState(false);
  const [error, setError] = React.useState("");
  const [saved, setSaved] = React.useState("");
  const [confirmed, setConfirmed] = React.useState(false);
  const inspect = async () => {
    setBusy(true);
    setError("");
    setSaved("");
    setReport(null);
    setConfirmed(false);
    try {
      setReport(await invoke<Diagnostics>("inspect_renewos"));
    } catch (error) {
      setError(
        t("Couldn’t check your iPod: {detail}", { detail: nativeMessage(errorDetail(error)) }),
      );
    } finally {
      setBusy(false);
    }
  };
  const complete = report?.active && report.osos && report.loader && report.system && report.theme;
  const save = async () => {
    if (!report || !complete || !confirmed) return;
    setBusy(true);
    setError("");
    try {
      const { token, loader, osos, system, theme, font } = report;
      setSaved(await invoke<string>("confirm_boot", { token, loader, osos, system, theme, font }));
    } catch (error) {
      setError(
        t("Couldn’t save the recovery point: {detail}", {
          detail: nativeMessage(errorDetail(error)),
        }),
      );
    } finally {
      setBusy(false);
    }
  };
  return (
    <InstallerScreen.Root aria-labelledby="diagnostics-title">
      <InstallerScreen.Title id="diagnostics-title" ref={headingRef} tabIndex={-1}>
        {t("Device diagnostics")}
      </InstallerScreen.Title>
      <p className="mt-2 text-sm text-body">
        {t(
          "Connect your iPod in disk mode. The installer will check its files without changing them.",
        )}
      </p>
      {report && <Results report={report} />}
      {report && !complete && (
        <p role="alert" className="mt-4 text-sm text-error">
          {report.active
            ? t("Required RenewOS files are missing or invalid.")
            : t("RenewOS is not fully activated.")}{" "}
          {t("Choose Repair RenewOS before saving a recovery point.")}
        </p>
      )}
      {complete && !saved && (
        <div className="mt-5 space-y-3 text-[13px] text-body">
          <label className="flex items-center justify-center gap-2">
            <input
              type="checkbox"
              checked={confirmed}
              disabled={busy}
              onChange={(e) => setConfirmed(e.target.checked)}
            />
            {t("I’ve started this version of RenewOS on this iPod and checked that it works.")}
          </label>
          <Button.Root size="compact" disabled={!confirmed || busy} onClick={() => void save()}>
            <Button.Label>{t("Save recovery point on this computer")}</Button.Label>
          </Button.Root>
        </div>
      )}
      {saved && (
        <p className="mt-4 text-sm text-success" role="status">
          {t(
            "RenewOS {version} confirmed. To restore it, choose Repair RenewOS and complete the DFU checks.",
            {
              version: saved,
            },
          )}
        </p>
      )}
      {error && (
        <p role="alert" className="mt-4 text-sm text-error">
          {error}
        </p>
      )}
      <InstallerScreen.Actions>
        <Button.Root disabled={busy} onClick={onBack}>
          <Button.Label>{t("Back")}</Button.Label>
        </Button.Root>
        <Button.Root intent="primary" disabled={busy} onClick={() => void inspect()}>
          <Button.Label>
            {busy ? t("Checking…") : report ? t("Check again") : t("Check iPod")}
          </Button.Label>
        </Button.Root>
      </InstallerScreen.Actions>
    </InstallerScreen.Root>
  );
}
