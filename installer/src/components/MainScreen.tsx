import type React from "react";
import { useHeadingFocus } from "../hooks/useHeadingFocus";
import { languages, t } from "../lib/i18n.ts";
import { Button } from "./ui/Button";
import { ChoiceButton } from "./ui/ChoiceButton";
import { InstallerArtwork } from "./ui/InstallerArtwork";
import { InstallerScreen } from "./ui/InstallerScreen";
import { IpodIllustration } from "./ui/IpodIllustration";

interface IMainScreenProps {
  onInstall: (mode: "install" | "update" | "repair") => void;
  onManageThemes: () => void;
  onUninstall: () => void;
  onManageExtensions: () => void;
  onDiagnostics: () => void;
  onAbout: () => void;
  installDisabled?: boolean;
  updates: React.ReactNode;
}

function WelcomeArtwork() {
  return (
    <div className="welcome-art" aria-hidden="true">
      <div className="welcome-ipod">
        <IpodIllustration showHighlights={false} />
        <div className="welcome-display">
          <svg viewBox="0 0 48 48" fill="currentColor" aria-hidden="true">
            <path d="M17 9 40 4v29c0 8-14 10-14 3 0-4 6-7 11-6V14l-17 4v19c0 8-14 10-14 3 0-4 6-7 11-6Z" />
          </svg>
          RenewOS
        </div>
      </div>
      <InstallerArtwork className="welcome-package" />
    </div>
  );
}

export function MainScreen({
  onInstall,
  onManageThemes,
  onUninstall,
  onManageExtensions,
  onDiagnostics,
  onAbout,
  installDisabled,
  updates,
}: IMainScreenProps) {
  const { headingRef } = useHeadingFocus();
  return (
    <>
      <nav className="source-list" aria-label={t("Installer tasks")}>
        <h2>{t("Software")}</h2>
        <ChoiceButton
          icon="install"
          onClick={() => onInstall("install")}
          disabled={installDisabled}
          aria-current="page"
        >
          {t("Install RenewOS")}
        </ChoiceButton>
        <ChoiceButton icon="update" onClick={() => onInstall("update")} disabled={installDisabled}>
          {t("Update RenewOS")}
        </ChoiceButton>
        <h2>{t("Customize")}</h2>
        <ChoiceButton icon="themes" onClick={onManageThemes} disabled={installDisabled}>
          {t("Manage Themes")}
        </ChoiceButton>
        <ChoiceButton icon="extensions" onClick={onManageExtensions} disabled={installDisabled}>
          {t("Manage Extensions")}
        </ChoiceButton>
        <h2>{t("Utilities")}</h2>
        <ChoiceButton icon="diagnostics" onClick={onDiagnostics} disabled={installDisabled}>
          {t("Device diagnostics")}
        </ChoiceButton>
        <ChoiceButton icon="repair" onClick={() => onInstall("repair")} disabled={installDisabled}>
          {t("Repair RenewOS")}
        </ChoiceButton>
        <ChoiceButton icon="uninstall" onClick={onUninstall} disabled={installDisabled}>
          {t("Restore Original Firmware")}
        </ChoiceButton>
        <h2>{t("Information")}</h2>
        <ChoiceButton icon="about" onClick={onAbout}>
          {t("About")}
        </ChoiceButton>
        <label className="language-picker">
          {t("Language")}
          <select
            value={document.documentElement.lang}
            disabled={installDisabled}
            onChange={(event) => {
              localStorage.setItem("language", event.currentTarget.value);
              location.reload();
            }}
          >
            {Object.entries(languages).map(([tag, name]) => (
              <option key={tag} value={tag} lang={tag}>
                {name}
              </option>
            ))}
          </select>
        </label>
      </nav>
      <div className="installer-page welcome-page">
        <InstallerScreen.Root aria-labelledby="main-title">
          <WelcomeArtwork />
          <InstallerScreen.Title id="main-title" ref={headingRef} tabIndex={-1}>
            {t("Install RenewOS")}
          </InstallerScreen.Title>
          <InstallerScreen.Description>
            {t("Back up your iPod before you continue.")}
          </InstallerScreen.Description>
          <div className="welcome-requirements">
            <p>
              <strong>{t("Supported models:")}</strong> {t("iPod classic 6G, 6.5G and 7G")}
            </p>
            <p>
              <strong>{t("Required:")}</strong>{" "}
              {t("Apple’s 2.0.5 firmware file and a 30-pin USB cable")}
            </p>
          </div>
          {updates}
          <InstallerScreen.Actions>
            <Button.Root
              intent="primary"
              onClick={() => onInstall("install")}
              disabled={installDisabled}
            >
              <Button.Label>{t("Continue")}</Button.Label>
            </Button.Root>
          </InstallerScreen.Actions>
        </InstallerScreen.Root>
      </div>
    </>
  );
}
