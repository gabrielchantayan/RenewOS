import type { CheckReport } from "./deviceChecks.ts";
import { t } from "./i18n.ts";

export interface CheckFailure {
  title: string;
  message: string;
  action: "another-ipod" | "firmware" | "retry" | "override";
}

export function describeCheckFailure(
  report: CheckReport | null,
  error: string | null,
): CheckFailure | null {
  if (!error) return null;
  const issue = report?.cleanup.state === "idle" ? report.issue : null;
  switch (issue?.kind) {
    case "unknown_hardware":
      return {
        title: t("This hardware revision hasn’t been verified."),
        message: t(
          "Your {model} reports an unrecognized hardware version ({version}). Experimental installation may fail or require recovery.",
          {
            model: issue.model,
            version: `0x${issue.hardware_version.toString(16).padStart(8, "0")}`,
          },
        ),
        action: "override",
      };
    case "unsupported_model":
      return {
        title: t("This iPod model isn’t supported."),
        message: t("RenewOS doesn’t currently support your iPod ({model}).", {
          model: issue.model,
        }),
        action: "another-ipod",
      };
    case "package_mismatch":
      return {
        title: t("Firmware package doesn’t match."),
        message: t("Choose a compatible Classic package for your {model} iPod.", {
          model: issue.model,
        }),
        action: "firmware",
      };
    default:
      return { title: t("Couldn’t complete the checks."), message: error, action: "retry" };
  }
}
