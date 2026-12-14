import React from "react";
import { useDfuDetection } from "../hooks/useDfuDetection";
import { useHeadingFocus } from "../hooks/useHeadingFocus";
import type { DeviceInfo } from "../lib/deviceChecks";
import { t } from "../lib/i18n.ts";
import { Button } from "./ui/Button";
import { InstallerScreen } from "./ui/InstallerScreen";
import { IpodIllustration } from "./ui/IpodIllustration";
import { rich } from "./ui/RichText";

interface IDfuScreenProps {
  onBack: () => void;
  onContinue: (device: DeviceInfo) => void;
}

const instructions = [
  <React.Fragment key="connect">
    {t("Plug your iPod into your computer with a 30-pin USB cable.")}
  </React.Fragment>,
  <React.Fragment key="unlock">
    {rich("If you see orange next to the {hold} switch, slide it the other way.", {
      hold: <strong>Hold</strong>,
    })}
  </React.Fragment>,
  <React.Fragment key="hold">
    {rich("Hold down {menu} and the {center} together, even when the screen goes black.", {
      menu: <strong>Menu</strong>,
      center: <strong>{t("center button")}</strong>,
    })}
  </React.Fragment>,
  <React.Fragment key="release">
    {t("Wait for the installer to tell you when to let go. It usually takes about 12 seconds.")}
  </React.Fragment>,
];

const DfuScreen: React.FC<IDfuScreenProps> = ({ onContinue, onBack }) => {
  const { headingRef } = useHeadingFocus();
  const [continuing, setContinuing] = React.useState(false);
  const { device, message } = useDfuDetection(!continuing, "guide");

  return (
    <InstallerScreen.Root aria-labelledby="dfu-title" className="dfu-guide">
      <div className="h-56">
        <IpodIllustration showHighlights={!device} />
      </div>
      <div>
        <InstallerScreen.Title id="dfu-title" ref={headingRef} tabIndex={-1}>
          {device ? t("Let go now.") : t("Put your iPod in DFU mode")}
        </InstallerScreen.Title>
        {device ? (
          <p className="mt-5 text-body">
            {rich("Keep your iPod plugged in and click {continue}.", {
              continue: <strong>{t("Continue")}</strong>,
            })}
          </p>
        ) : (
          <ol className="mt-5 list-decimal space-y-3 pl-5 text-body [&_strong]:text-ink">
            {instructions.map((instruction) => (
              <li key={instruction.key} className="pl-1">
                {instruction}
              </li>
            ))}
          </ol>
        )}
        <p className={device ? "sr-only" : "mt-6 text-[13px] text-body"} role="status">
          {device ? t("Let go now. Your iPod is in DFU mode.") : message}
        </p>
        <InstallerScreen.Actions>
          <Button.Root disabled={continuing} onClick={onBack}>
            <Button.Label>{t("Back")}</Button.Label>
          </Button.Root>
          <Button.Root
            intent="primary"
            disabled={!device || continuing}
            onClick={() => {
              if (!device || continuing) return;
              setContinuing(true);
              onContinue(device);
            }}
          >
            <Button.Label>{t("Continue")}</Button.Label>
          </Button.Root>
        </InstallerScreen.Actions>
      </div>
    </InstallerScreen.Root>
  );
};

export { DfuScreen };
