import { AnimatePresence, motion, useReducedMotion } from "framer-motion";
import React from "react";
import { useHeadingFocus } from "../hooks/useHeadingFocus";
import { errorDetail } from "../lib/errors";
import { cachedFirmware, chooseFirmware, type FirmwareInfo, firmwareError } from "../lib/firmware";
import { t } from "../lib/i18n.ts";
import {
  chooseLocalPackage,
  type PackageInfo,
  packageErrorMessage,
  preparePackage,
} from "../lib/package";
import { appendSessionLog } from "../lib/sessionLog";
import type { ThemeChoice } from "../lib/themes";
import { LocalPackagePicker } from "./LocalPackagePicker";
import { ThemePicker } from "./ThemePicker";
import { Button } from "./ui/Button";
import { CheckStatusIndicator } from "./ui/CheckList";
import { InstallerScreen } from "./ui/InstallerScreen";
import { rich } from "./ui/RichText.tsx";
import { StatusSymbol } from "./ui/StatusSymbol";

interface IFirmwareScreenProps {
  mode: "install" | "update" | "repair";
  file: FirmwareInfo | null;
  theme?: ThemeChoice;
  onSelectTheme: (choice?: ThemeChoice) => void;
  onSelect: (file: FirmwareInfo | null) => void;
  localPackage: PackageInfo | null;
  onSelectPackage: (value: PackageInfo | null) => void;
  onContinue: (packageDigest: string) => void;
  onBack: () => void;
}

const FirmwareScreen: React.FC<IFirmwareScreenProps> = ({
  mode,
  file,
  theme,
  onSelectTheme,
  onSelect,
  localPackage,
  onSelectPackage,
  onContinue,
  onBack,
}) => {
  const [filename, setFilename] = React.useState(file?.filename ?? "");
  const { headingRef } = useHeadingFocus();
  const [error, setError] = React.useState("");
  const [packageError, setPackageError] = React.useState("");
  const [loading, setLoading] = React.useState<"choose" | "prepare" | null>(null);
  const [usingSavedFirmware, setUsingSavedFirmware] = React.useState(!!file);
  const [firmwareAction, setFirmwareAction] = React.useState<
    "cache" | "choose" | "validate" | null
  >(file ? null : "cache");
  const choosingFirmware = firmwareAction !== null;
  const validatingFirmware = firmwareAction === "validate" || firmwareAction === "cache";
  const reducedMotion = useReducedMotion();

  const initialFile = React.useRef(file);
  const selectFirmware = React.useEffectEvent(onSelect);
  React.useEffect(() => {
    if (initialFile.current) return;
    let active = true;
    void cachedFirmware()
      .then((cached) => {
        if (!active || !cached) return;
        setFilename(cached.filename);
        setUsingSavedFirmware(true);
        selectFirmware(cached);
        appendSessionLog(
          `Using verified cached Apple firmware: ${cached.filename} (${cached.sha256}).`,
        );
      })
      .catch((error: unknown) => {
        if (active) {
          setError(firmwareError(errorDetail(error)));
          appendSessionLog(`Cached firmware unavailable: ${errorDetail(error)}`);
        }
      })
      .finally(() => {
        if (active) setFirmwareAction(null);
      });
    return () => {
      active = false;
    };
  }, []);

  const choosePackage = async () => {
    setLoading("choose");
    setPackageError("");
    try {
      const selected = await chooseLocalPackage();
      if (selected) {
        onSelectPackage(selected);
        appendSessionLog(`Local package loaded: ${selected.filename} (${selected.version}).`);
      }
    } catch (error) {
      const detail = errorDetail(error);
      setPackageError(
        t("Package loading failed: {detail}", { detail: packageErrorMessage(detail) }),
      );
      appendSessionLog(`Package loading failed: ${detail}`);
    } finally {
      setLoading(null);
    }
  };

  const continueSetup = async () => {
    if (!file || choosingFirmware || error || loading) return;
    setLoading("prepare");
    setPackageError("");
    try {
      const selected = await preparePackage(file.sha256, localPackage);
      appendSessionLog(`Package ready: ${selected.version} (${selected.digest}).`);
      onContinue(selected.digest);
    } catch (error) {
      const detail = errorDetail(error);
      setPackageError(
        t("Package preparation failed: {detail}", { detail: packageErrorMessage(detail) }),
      );
      appendSessionLog(`Package preparation failed: ${detail}`);
    } finally {
      setLoading(null);
    }
  };

  return (
    <InstallerScreen.Root aria-labelledby="firmware-title">
      <div className="mx-auto mb-3 size-14">
        <StatusSymbol tone="information" />
      </div>
      <InstallerScreen.Title id="firmware-title" ref={headingRef} tabIndex={-1}>
        {mode === "repair"
          ? t("Repair RenewOS")
          : mode === "update"
            ? t("Update RenewOS")
            : t("Install RenewOS")}
      </InstallerScreen.Title>
      <InstallerScreen.Description>
        {rich("Choose Apple’s firmware file, {filename}.", {
          filename: <strong>iPod_38.2.0.5.ipsw</strong>,
        })}
        {mode === "repair" && (
          <> {t("You’ll see the repair options after the installer checks your iPod.")}</>
        )}
        {mode === "update" && <> {t("Your settings and theme won’t change.")}</>}
      </InstallerScreen.Description>
      <div className="installer-well mx-auto mt-7 flex max-w-125 flex-wrap items-center justify-between gap-4 rounded-lg p-4 text-left">
        <div className="min-w-0 flex-1 text-[13px] text-body" role="status">
          <AnimatePresence mode="wait" initial={false}>
            <motion.p
              key={filename || "empty"}
              className="break-all"
              initial={{ opacity: 0, y: reducedMotion ? 0 : 3 }}
              animate={{ opacity: 1, y: 0 }}
              exit={{ opacity: 0 }}
              transition={{ duration: reducedMotion ? 0 : 0.18 }}
            >
              {filename || t("No firmware selected")}
            </motion.p>
          </AnimatePresence>
        </div>
        <Button.Root
          size="compact"
          disabled={!!loading || choosingFirmware}
          onClick={async () => {
            setFirmwareAction("choose");
            try {
              const selected = await chooseFirmware((name) => {
                setFilename(name);
                setUsingSavedFirmware(false);
                onSelect(null);
                setError("");
                setFirmwareAction("validate");
                appendSessionLog(`Validating firmware: ${name}.`);
              });
              if (selected) {
                setFilename(selected.filename);
                setUsingSavedFirmware(false);
                setError("");
                onSelect(selected);
              }
            } catch (error) {
              const detail = errorDetail(error);
              onSelect(null);
              setError(firmwareError(detail));
              appendSessionLog(`Firmware validation failed: ${detail}`);
            } finally {
              setFirmwareAction(null);
            }
          }}
        >
          <Button.Label>{filename ? t("Change…") : t("Choose file…")}</Button.Label>
        </Button.Root>
      </div>
      <div className="mx-auto max-w-125 text-left" role="status" aria-atomic="true">
        {(validatingFirmware || error || file) && (
          <p className="mt-3 flex items-center gap-2 text-[12px] text-body">
            <CheckStatusIndicator
              status={validatingFirmware ? "checking" : error ? "failed" : "passed"}
            />
            {firmwareAction === "cache"
              ? t("Checking saved Apple 2.0.5 firmware…")
              : validatingFirmware
                ? t("Checking firmware compatibility…")
                : error
                  ? t("Firmware validation failed.")
                  : file &&
                    (usingSavedFirmware
                      ? t("Using verified saved Apple {version} firmware", {
                          version: file.version,
                        })
                      : t("Compatible Apple {version} firmware", { version: file.version }))}
          </p>
        )}
        <AnimatePresence initial={false}>
          {error && (
            <motion.p
              initial={{ height: 0, opacity: 0 }}
              animate={{ height: "auto", opacity: 1 }}
              exit={{ height: 0, opacity: 0 }}
              transition={{ duration: reducedMotion ? 0 : 0.2 }}
              className="overflow-hidden text-[12px] leading-6 text-error"
            >
              {error}
            </motion.p>
          )}
        </AnimatePresence>
      </div>
      {mode === "install" && (
        <ThemePicker
          choice={theme}
          onChange={onSelectTheme}
          disabled={!!loading || choosingFirmware}
        />
      )}
      <LocalPackagePicker
        localPackage={localPackage}
        loading={loading}
        disabled={!!loading || choosingFirmware}
        packageError={packageError}
        onChoose={choosePackage}
        onIncluded={() => {
          onSelectPackage(null);
          setPackageError("");
          appendSessionLog("Included RenewOS package selected.");
        }}
      />
      <InstallerScreen.Actions>
        <Button.Root disabled={!!loading || choosingFirmware} onClick={onBack}>
          <Button.Label>{t("Back")}</Button.Label>
        </Button.Root>
        <Button.Root
          intent="primary"
          disabled={!file || !!error || !!loading || choosingFirmware}
          onClick={continueSetup}
        >
          <Button.Label>{loading === "prepare" ? t("Preparing…") : t("Continue")}</Button.Label>
        </Button.Root>
      </InstallerScreen.Actions>
    </InstallerScreen.Root>
  );
};

export { FirmwareScreen };
