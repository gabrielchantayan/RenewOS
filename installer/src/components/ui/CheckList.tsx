import type React from "react";
import { cn } from "../../lib/cn";
import { Spinner } from "./Spinner";
import "./AquaControls.css";

type CheckStatus = "pending" | "checking" | "passed" | "failed" | "skipped";

const marks = {
  passed: "m3 7 2.5 2.5L11 4",
  failed: "m4.5 4.5 5 5m0-5-5 5",
  skipped: "M4 7h6",
};

interface ICheckStatusIndicatorProps {
  status: CheckStatus;
}

export const CheckStatusIndicator: React.FC<ICheckStatusIndicatorProps> = ({ status }) => {
  if (status === "checking") return <Spinner className="text-muted" />;

  return (
    <span className="aqua-check-status" data-status={status} aria-hidden="true">
      {status !== "pending" && (
        <svg
          viewBox="0 0 14 14"
          fill="none"
          stroke="currentColor"
          strokeWidth="2"
          aria-hidden="true"
        >
          <path d={marks[status]} strokeLinecap="round" strokeLinejoin="round" />
        </svg>
      )}
    </span>
  );
};

interface ICheckListRootProps extends React.ComponentProps<"ul"> {}

const CheckListRoot: React.FC<ICheckListRootProps> = ({ className, ...props }) => {
  return <ul className={cn("aqua-check-list", className)} {...props} />;
};

interface ICheckListItemProps extends React.ComponentProps<"li"> {
  status: CheckStatus;
}

const CheckListItem: React.FC<ICheckListItemProps> = ({
  status,
  className,
  children,
  ...props
}) => {
  return (
    <li className={cn("aqua-check-item", className)} data-status={status} {...props}>
      <CheckStatusIndicator status={status} />
      {children}
    </li>
  );
};

interface ICheckListLabelProps extends React.ComponentProps<"span"> {}

const CheckListLabel: React.FC<ICheckListLabelProps> = ({ className, ...props }) => {
  return <span className={cn("aqua-check-label", className)} {...props} />;
};

interface ICheckListResultProps extends React.ComponentProps<"span"> {}

const CheckListResult: React.FC<ICheckListResultProps> = ({ className, ...props }) => {
  return <span className={cn("aqua-check-result", className)} {...props} />;
};

export const CheckList = {
  Root: CheckListRoot,
  Item: CheckListItem,
  Label: CheckListLabel,
  Result: CheckListResult,
};

export type { CheckStatus };
