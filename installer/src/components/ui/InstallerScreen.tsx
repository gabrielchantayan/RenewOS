import React from "react";
import { createPortal } from "react-dom";
import { cn } from "../../lib/cn";

// The action rail stays in view while long setup and recovery pages scroll.
const ActionRail = React.createContext<HTMLDivElement | null>(null);

function Root({ className, ...props }: React.ComponentProps<"section">) {
  return (
    <section className={cn("installer-screen mx-auto w-full text-center", className)} {...props} />
  );
}

function Title({ className, ...props }: React.ComponentProps<"h1">) {
  return <h1 className={cn("installer-title outline-none", className)} {...props} />;
}

function Description({ className, ...props }: React.ComponentProps<"p">) {
  return (
    <p
      className={cn("mx-auto mt-3 max-w-125 text-[13px] leading-5 text-body", className)}
      {...props}
    />
  );
}

function Actions({ children }: { children: React.ReactNode }) {
  const rail = React.useContext(ActionRail);
  if (!rail) return null;
  return createPortal(
    <div className="flex flex-wrap items-center justify-end gap-3">{children}</div>,
    rail,
  );
}

export const InstallerScreen = { Root, Title, Description, Actions, ActionRail };
