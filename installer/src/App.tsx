import React from "react";
import { AboutScreen } from "./components/AboutScreen";
import { DeviceChecksScreen } from "./components/DeviceChecksScreen";
import { DfuScreen } from "./components/DfuScreen";
import { DiagnosticsScreen } from "./components/DiagnosticsScreen";
import { ExtensionsScreen } from "./components/extensions/ExtensionsScreen";
import { FirmwareScreen } from "./components/FirmwareScreen";
import { InstallationScreen } from "./components/InstallationScreen";
import { InstallerUpdates } from "./components/InstallerUpdates";
import { MainScreen } from "./components/MainScreen";
import { SuccessScreen } from "./components/SuccessScreen";
import { ThemesScreen } from "./components/ThemesScreen";
import { UninstallScreen } from "./components/UninstallScreen";
import { UsbPermissionsScreen } from "./components/UsbPermissionsScreen";
import { DebugLog } from "./components/ui/DebugLog";
import { InstallerArtwork } from "./components/ui/InstallerArtwork";
import { InstallerScreen } from "./components/ui/InstallerScreen";
import { setMacDfuGuardWanted, startDeviceChecks } from "./lib/deviceChecks";
import { errorDetail } from "./lib/errors";
import type { FirmwareInfo } from "./lib/firmware";
import { t } from "./lib/i18n.ts";
import { type Recovery, startInstallation, startUninstall } from "./lib/installation";
import type { PackageInfo } from "./lib/package";
import { appendSessionLog } from "./lib/sessionLog";
import type { ThemeChoice } from "./lib/themes";
import { getUpdateState, subscribeToUpdates, updateIsBusy } from "./lib/updates";
import "./App.css";

export type Screen =
  | "main"
  | "firmware"
  | "uninstall"
  | "permissions"
  | "dfu"
  | "checks"
  | "diagnostics"
  | "installation"
  | "success"
  | "extensions"
  | "themes"
  | "about";

type Mode = "install" | "update" | "repair" | "uninstall";

interface AppProps {
  initial?: {
    screen: Screen;
    mode?: Mode;
    keepFiles?: boolean;
    firmware: FirmwareInfo | null;
    packageDigest: string;
    localPackage?: PackageInfo;
  };
}

const operations = {
  install: t("Install RenewOS"),
  update: t("Update RenewOS"),
  repair: t("Repair RenewOS"),
  uninstall: t("Restore Original Firmware"),
};

const tools = {
  themes: t("Manage Themes"),
  extensions: t("Manage Extensions"),
  diagnostics: t("Device diagnostics"),
  about: t("About RenewOS Installer"),
};

function SetupSteps({ screen, mode }: { screen: Screen; mode: Mode }) {
  const steps: [Screen, string][] = [
    ["main", t("Introduction")],
    mode === "uninstall" ? ["uninstall", t("Restore Options")] : ["firmware", t("Firmware")],
    ["dfu", t("Connect iPod")],
    ["checks", t("Device Checks")],
    ["installation", mode === "uninstall" ? t("Restoration") : t("Installation")],
    ["success", t("Summary")],
  ];
  const current = steps.findIndex(([id]) => id === (screen === "permissions" ? "dfu" : screen));
  return (
    <aside className="source-list setup-steps" aria-label={t("Setup progress")}>
      <h2>{t("Setup Steps")}</h2>
      <ol>
        {steps.map(([id, name], index) => (
          <li
            key={id}
            aria-current={index === current ? "step" : undefined}
            className={index < current ? "completed" : undefined}
          >
            {name}
          </li>
        ))}
      </ol>
    </aside>
  );
}

const App: React.FC<AppProps> = ({ initial }) => {
  const updater = React.useSyncExternalStore(subscribeToUpdates, getUpdateState);
  const [screen, setScreen] = React.useState<Screen>(initial?.screen ?? "main");
  const [firmware, setFirmware] = React.useState<FirmwareInfo | null>(initial?.firmware ?? null);
  const [theme, setTheme] = React.useState<ThemeChoice>();
  const [localPackage, setLocalPackage] = React.useState<PackageInfo | null>(
    initial?.localPackage ?? null,
  );
  const [packageDigest, setPackageDigest] = React.useState(initial?.packageDigest ?? "");
  const [mode, setMode] = React.useState<Mode>(initial?.mode ?? "install");
  const [keepFiles, setKeepFiles] = React.useState(initial?.keepFiles ?? false);
  const [actionRail, setActionRail] = React.useState<HTMLDivElement | null>(null);
  const tool =
    screen === "themes" ||
    screen === "extensions" ||
    screen === "diagnostics" ||
    screen === "about";

  // Where Back and Change firmware return to: the screen that prepared the package.
  const packageScreen: Screen = mode === "uninstall" ? "uninstall" : "firmware";
  const begin = (recovery?: Recovery) => {
    if (!packageDigest) return;
    if (mode === "uninstall") startUninstall(packageDigest, keepFiles);
    else if (firmware) startInstallation(firmware, packageDigest, recovery ?? { theme });
    else return;
    setScreen("installation");
  };

  // DFU polling starts the guard; it ends once the flow leaves the iPod. A
  // layout effect runs before the DFU screen's first poll.
  const usesDfu = (["dfu", "checks", "installation"] as Screen[]).includes(screen);
  React.useLayoutEffect(() => {
    setMacDfuGuardWanted(usesDfu).catch((error) =>
      appendSessionLog(`macOS DFU guard: ${errorDetail(error)}`),
    );
  }, [usesDfu]);

  return (
    <main className="installer-window">
      <header className="installer-toolbar">
        <InstallerArtwork className="size-10 shrink-0" />
        <div className="mr-auto">
          {tool ? tools[screen] : screen === "main" ? t("RenewOS Installer") : operations[mode]}
        </div>
        {import.meta.env.DEV && !initial && screen === "main" && !updateIsBusy(updater.status) && (
          <a href="?dev-panel" className="dev-link">
            Dev panel
          </a>
        )}
      </header>
      {screen !== "extensions" && <DebugLog />}
      <InstallerScreen.ActionRail value={actionRail}>
        <div className="installer-workspace" data-screen={screen} key={screen}>
          {screen === "main" ? (
            <MainScreen
              updates={<InstallerUpdates />}
              installDisabled={updateIsBusy(updater.status)}
              onManageThemes={() => setScreen("themes")}
              onManageExtensions={() => {
                appendSessionLog("Extension management opened.");
                setScreen("extensions");
              }}
              onDiagnostics={() => setScreen("diagnostics")}
              onAbout={() => setScreen("about")}
              onInstall={(action) => {
                appendSessionLog(`RenewOS ${action} setup started.`);
                setMode(action);
                setFirmware(null);
                setTheme(undefined);
                setLocalPackage(null);
                setPackageDigest("");
                setScreen("firmware");
              }}
              onUninstall={() => {
                appendSessionLog("Uninstall setup started.");
                setMode("uninstall");
                setKeepFiles(false);
                setLocalPackage(null);
                setPackageDigest("");
                setScreen("uninstall");
              }}
            />
          ) : (
            <>
              {!tool && <SetupSteps screen={screen} mode={mode} />}
              <div className="installer-page">
                {screen === "firmware" && mode !== "uninstall" ? (
                  <FirmwareScreen
                    mode={mode}
                    file={firmware}
                    theme={theme}
                    onSelectTheme={setTheme}
                    localPackage={localPackage}
                    onSelectPackage={setLocalPackage}
                    onSelect={(file) => {
                      setFirmware(file);
                      if (file) {
                        appendSessionLog(`Firmware validated: ${file.filename} (${file.version}).`);
                      }
                    }}
                    onContinue={(digest) => {
                      setPackageDigest(digest);
                      setScreen("permissions");
                    }}
                    onBack={() => setScreen("main")}
                  />
                ) : screen === "uninstall" ? (
                  <UninstallScreen
                    localPackage={localPackage}
                    onSelectPackage={setLocalPackage}
                    keepFiles={keepFiles}
                    onKeepFiles={setKeepFiles}
                    onContinue={(digest) => {
                      setPackageDigest(digest);
                      setScreen("permissions");
                    }}
                    onBack={() => setScreen("main")}
                  />
                ) : screen === "permissions" ? (
                  <UsbPermissionsScreen
                    onContinue={() => {
                      appendSessionLog("Waiting for DFU connection.");
                      setScreen("dfu");
                    }}
                    onBack={() => setScreen(packageScreen)}
                  />
                ) : screen === "dfu" ? (
                  <DfuScreen
                    onBack={() => setScreen(packageScreen)}
                    onContinue={(device) => {
                      startDeviceChecks(device);
                      setScreen("checks");
                    }}
                  />
                ) : screen === "checks" ? (
                  <DeviceChecksScreen
                    onContinue={begin}
                    uninstall={mode === "uninstall"}
                    repair={mode === "repair"}
                    onBack={() => setScreen("dfu")}
                    onChangeFirmware={() => {
                      setPackageDigest("");
                      setScreen(packageScreen);
                    }}
                  />
                ) : screen === "installation" ? (
                  <InstallationScreen
                    onComplete={() => setScreen("success")}
                    onRetry={begin}
                    onBack={() => setScreen("main")}
                  />
                ) : screen === "themes" ? (
                  <ThemesScreen onBack={() => setScreen("main")} />
                ) : screen === "extensions" ? (
                  <ExtensionsScreen onBack={() => setScreen("main")} />
                ) : screen === "diagnostics" ? (
                  <DiagnosticsScreen onBack={() => setScreen("main")} />
                ) : screen === "about" ? (
                  <AboutScreen onBack={() => setScreen("main")} />
                ) : (
                  <SuccessScreen onDone={() => setScreen("main")} />
                )}
              </div>
            </>
          )}
        </div>
      </InstallerScreen.ActionRail>
      <div className="installer-footer" ref={setActionRail} />
    </main>
  );
};

export default App;
