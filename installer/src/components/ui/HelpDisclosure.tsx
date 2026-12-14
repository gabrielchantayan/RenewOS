import { Collapsible } from "@base-ui/react/collapsible";
import type React from "react";
import "./AquaControls.css";

interface IHelpDisclosureProps {
  label: string;
  children: React.ReactNode;
}

const HelpDisclosure: React.FC<IHelpDisclosureProps> = ({ label, children }) => {
  return (
    <Collapsible.Root className="aqua-disclosure">
      <Collapsible.Trigger className="aqua-disclosure-trigger">{label}</Collapsible.Trigger>
      <Collapsible.Panel keepMounted className="aqua-disclosure-panel">
        <div className="aqua-disclosure-content">{children}</div>
      </Collapsible.Panel>
    </Collapsible.Root>
  );
};

export { HelpDisclosure };
