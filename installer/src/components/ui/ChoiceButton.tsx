import type React from "react";
import { ToolIcon } from "./InstallerArtwork";

interface IChoiceButtonProps extends React.ComponentProps<"button"> {
  icon: React.ComponentProps<typeof ToolIcon>["name"];
}

export function ChoiceButton({ icon, children, ...props }: IChoiceButtonProps) {
  return (
    <button type="button" {...props}>
      <ToolIcon name={icon} className="size-5 shrink-0" />
      {children}
    </button>
  );
}
