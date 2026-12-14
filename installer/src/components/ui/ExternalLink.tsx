import type React from "react";
import { backendAvailable, openExternalUrl } from "../../lib/backend";
import { cn } from "../../lib/cn";
import { appendSessionLog } from "../../lib/sessionLog";
import "./AquaControls.css";

interface IExternalLinkProps extends Omit<React.ComponentProps<"a">, "href"> {
  href: string;
}

/** Opens in the system browser instead of the installer window. */
const ExternalLink: React.FC<IExternalLinkProps> = ({ href, className, ...props }) => {
  return (
    <a
      href={href}
      target="_blank"
      rel="noopener noreferrer"
      className={cn("aqua-link", className)}
      onClick={(event) => {
        event.stopPropagation();
        if (!backendAvailable()) return;
        event.preventDefault();
        void openExternalUrl(href).catch(() => {
          appendSessionLog("Could not open the link in your default browser.");
        });
      }}
      {...props}
    />
  );
};

export { ExternalLink };
