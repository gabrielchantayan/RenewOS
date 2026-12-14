import React from "react";
import { useExtensionMounts } from "../hooks/useExtensionMounts";
import { useHeadingFocus } from "../hooks/useHeadingFocus";
import { applyTheme, operationRunning } from "../lib/extensions";
import { t } from "../lib/i18n.ts";
import type { ThemeChoice } from "../lib/themes";
import { DeviceStatus } from "./extensions/DeviceStatus";
import { ThemePicker } from "./ThemePicker";
import { Button } from "./ui/Button";
import { InstallerScreen } from "./ui/InstallerScreen";

export function ThemesScreen({ onBack }: { onBack: () => void }) {
  const { headingRef } = useHeadingFocus();
  const [choice, setChoice] = React.useState<ThemeChoice>();
  const state = useExtensionMounts(false);
  const busy = operationRunning(state);
  return (
    <InstallerScreen.Root aria-labelledby="themes-title">
      <InstallerScreen.Title id="themes-title" ref={headingRef} tabIndex={-1}>
        {t("Manage Themes")}
      </InstallerScreen.Title>
      <DeviceStatus state={state} />
      <ThemePicker choice={choice} onChange={setChoice} disabled={busy} showGallery />
      <InstallerScreen.Actions>
        <Button.Root disabled={busy} onClick={onBack}>
          <Button.Label>{t("Back")}</Button.Label>
        </Button.Root>
        <Button.Root
          intent="primary"
          disabled={!choice || busy || !state.snapshot}
          onClick={() => choice && void applyTheme(choice)}
        >
          <Button.Label>{t("Apply theme")}</Button.Label>
        </Button.Root>
      </InstallerScreen.Actions>
    </InstallerScreen.Root>
  );
}
