import type { Screen } from "../App";
import type { CheckId, CompatibilityIssue } from "../lib/deviceChecks.ts";

export interface Scenario {
  id: string;
  group: string;
  label: string;
  screen: Screen;
  /** The flow the screen belongs to; install unless set. */
  mode?: "install" | "uninstall" | "repair" | "update";
  /** An uninstall that keeps the RenewOS files. */
  keepFiles?: boolean;
  /** What a simulated uninstall could not delete. */
  leftovers?: string[];
  hint?: string;
  discovery?: "absent" | "multiple" | "normal" | "denied";
  usbSetup?: "required" | "denied" | "unavailable" | "waiting" | "checking" | "check-error";
  checkFailure?: { id: CheckId; detail: string; model?: string; version?: string };
  issue?: CompatibilityIssue;
  cleanupFailure?: string;
  firmwareError?: string;
  localPackage?: boolean;
  packageError?: { source: "included" | "local"; detail: string };
  installFailure?: {
    stage: string;
    detail: string;
    deviceStopped?: boolean;
    keptPercent?: number | null;
  };
  checkExtensions?: boolean;
  debugExport?: "native" | "cancel" | "error";
  update?: "available" | "manual" | "current" | "check-error" | "download-error" | "installing";
  startUpdate?: boolean;
  /** A mounted iPod with these optional packages in /RenewOS/Extensions/. */
  extensions?: { api: string; sdkFloor?: string; installed: InstalledCopy[] };
}

export interface InstalledCopy {
  id: string;
  name: string;
  version: string;
  /** The manifest's minimum API. */
  api: string;
  /** The SDK that packed the copy. */
  sdk: string;
  requires?: string[];
  library?: boolean;
}

const nightShift = { id: "night-shift", name: "Night Shift", version: "0.1.2" };
const homebrew = { id: "homebrew", name: "Homebrew", version: "0.1.0" };

export const scenarios: Scenario[] = [
  {
    id: "full-setup",
    group: "Setup",
    label: "Successful setup",
    screen: "main",
    usbSetup: "required",
    hint: "Includes one-time Linux USB setup before DFU. All device operations and authentication are simulated.",
  },
  {
    id: "unsupported-model",
    group: "Compatibility",
    label: "Unsupported model",
    screen: "checks",
    issue: { kind: "unsupported_model", model: "MA002" },
    checkFailure: {
      id: "model",
      model: "MA002",
      detail: "MA002; HwVr 0x000b0000 (unsupported target)",
    },
  },
  {
    id: "unknown-hardware",
    group: "Compatibility",
    label: "Unknown hardware: experimental install",
    screen: "checks",
    hint: "Install anyway reruns simulated checks, then continues installation. No device operations.",
    issue: { kind: "unknown_hardware", model: "MB147", hardware_version: 0x02130000 },
    checkFailure: {
      id: "model",
      model: "MB147",
      detail: "MB147; HwVr 0x02130000 (unsupported target)",
    },
  },
  {
    id: "package-mismatch",
    group: "Compatibility",
    label: "Wrong package for iPod",
    screen: "checks",
    issue: { kind: "package_mismatch", model: "MC293" },
    checkFailure: {
      id: "version",
      detail:
        "The selected firmware package does not support this MC293 iPod. Choose a compatible Classic package.",
    },
  },
  { id: "checks-passed", group: "Compatibility", label: "All checks passed", screen: "checks" },
  { id: "no-device", group: "Connection", label: "No iPod", screen: "dfu", discovery: "absent" },
  {
    id: "usb-setup",
    group: "Linux USB setup",
    label: "Enable helper access",
    screen: "permissions",
    usbSetup: "required",
    hint: "Enable iPod access simulates successful setup without requesting administrator privileges.",
  },
  {
    id: "usb-setup-denied",
    group: "Linux USB setup",
    label: "Authentication cancelled",
    screen: "permissions",
    usbSetup: "denied",
    hint: "The first attempt is cancelled. Retry to simulate successful authentication.",
  },
  {
    id: "usb-setup-unavailable",
    group: "Linux USB setup",
    label: "Authentication unavailable",
    screen: "permissions",
    usbSetup: "unavailable",
    hint: "Enable iPod access fails because administrator authentication is unavailable.",
  },
  {
    id: "usb-setup-waiting",
    group: "Linux USB setup",
    label: "Waiting for authentication",
    screen: "permissions",
    usbSetup: "waiting",
    hint: "Enable iPod access stays pending so you can inspect the disabled buttons. Replay to reset.",
  },
  {
    id: "usb-setup-checking",
    group: "Linux USB setup",
    label: "Checking access",
    screen: "permissions",
    usbSetup: "checking",
    hint: "The initial access check stays pending. Replay to reset.",
  },
  {
    id: "usb-setup-check-error",
    group: "Linux USB setup",
    label: "Access check failed",
    screen: "permissions",
    usbSetup: "check-error",
    hint: "The initial check fails. Enable iPod access still allows setup to recover.",
  },
  {
    id: "usb-setup-ready",
    group: "Linux USB setup",
    label: "Access already enabled",
    screen: "permissions",
    hint: "Automatically advances to DFU, as on an already configured system or another OS.",
  },
  {
    id: "multiple-devices",
    group: "Connection",
    label: "Multiple iPods",
    screen: "dfu",
    discovery: "multiple",
  },
  {
    id: "not-dfu",
    group: "Connection",
    label: "iPod outside DFU",
    screen: "dfu",
    discovery: "normal",
  },
  {
    id: "discovery-denied",
    group: "Connection",
    label: "Discovery access denied",
    screen: "dfu",
    discovery: "denied",
  },
  {
    id: "usb-denied",
    group: "Connection",
    label: "USB permission denied",
    screen: "checks",
    checkFailure: {
      id: "access",
      detail: "USB access denied. Close other iPod tools and check the USB driver, then try again.",
    },
  },
  {
    id: "disconnected",
    group: "Connection",
    label: "Disconnected during checks",
    screen: "checks",
    checkFailure: {
      id: "rom",
      detail: "The iPod disconnected. Return to the DFU guide and reconnect it.",
    },
  },
  {
    id: "cleanup-failed",
    group: "Connection",
    label: "DFU cleanup failed",
    screen: "checks",
    cleanupFailure: "The iPod did not return to idle DFU. Reconnect your iPod in DFU mode.",
  },
  {
    id: "local-package",
    group: "Firmware and packages",
    label: "Local package selected",
    screen: "firmware",
    localPackage: true,
    hint: "Continue with the local package, change it, or switch to the included RenewOS package.",
  },
  {
    id: "invalid-ipsw",
    group: "Firmware and packages",
    label: "Unsupported IPSW",
    screen: "firmware",
    hint: "Choose file to simulate validation failure.",
    firmwareError: "Choose iPod_38.2.0.5.ipsw (Apple 2.0.5).",
  },
  {
    id: "package-missing",
    group: "Firmware and packages",
    label: "Included package unavailable",
    screen: "firmware",
    hint: "Continue to simulate an included package that cannot be opened.",
    packageError: {
      source: "included",
      detail: "Could not load the included RenewOS package: file not found.",
    },
  },
  {
    id: "release-incompatible",
    group: "Firmware and packages",
    label: "Installer too old",
    screen: "firmware",
    hint: "Choose a local package to simulate an incompatible installer version.",
    packageError: {
      source: "local",
      detail:
        "This firmware release requires installer 0.4.0 or newer. Update your installer, then try again.",
    },
  },
  {
    id: "digest-invalid",
    group: "Firmware and packages",
    label: "Included package checksum mismatch",
    screen: "firmware",
    hint: "Continue to simulate an included package that does not match the installer.",
    packageError: {
      source: "included",
      detail: "The included RenewOS package does not match this installer.",
    },
  },
  {
    id: "installation-success",
    group: "Installation",
    label: "Progress to success",
    screen: "installation",
  },
  {
    id: "debug-export",
    group: "Installation",
    label: "Save debug ZIP",
    screen: "installation",
    debugExport: "native",
    hint: "In the desktop dev app, Save debug ZIP opens the native dialog and writes synthetic diagnostics. No iPod needed.",
    installFailure: { stage: "storage", detail: "Invalid FAT32 sector size (code -301)." },
  },
  {
    id: "debug-export-cancel",
    group: "Installation",
    label: "Debug ZIP save cancelled",
    screen: "installation",
    debugExport: "cancel",
    installFailure: { stage: "storage", detail: "Invalid FAT32 sector size (code -301)." },
  },
  {
    id: "debug-export-error",
    group: "Installation",
    label: "Debug ZIP save failed",
    screen: "installation",
    debugExport: "error",
    installFailure: { stage: "storage", detail: "Invalid FAT32 sector size (code -301)." },
  },
  {
    id: "storage-full",
    group: "Installation",
    label: "Not enough space",
    screen: "installation",
    installFailure: {
      stage: "storage",
      detail: "Not enough free space on the iPod. Free some space, then try again.",
    },
  },
  {
    id: "decrypt-stopped",
    group: "Installation",
    label: "iPod stopped during decryption",
    screen: "installation",
    installFailure: {
      stage: "decrypt",
      detail: "AES at input offset 0x313800: USB control read: Input/Output Error",
      deviceStopped: true,
      keptPercent: 30,
    },
  },
  {
    id: "bootloader-stopped",
    group: "Installation",
    label: "iPod stopped during bootloader install",
    screen: "installation",
    installFailure: {
      stage: "bootloader",
      detail: "USB DFU GETSTATUS: Input/Output Error",
      deviceStopped: true,
    },
  },
  {
    id: "transfer-failed",
    group: "Installation",
    label: "USB transfer failed",
    screen: "installation",
    installFailure: {
      stage: "uploadOsos",
      detail:
        "USB transfer failed: device disconnected. Reconnect your iPod in DFU mode before trying again.",
      deviceStopped: true,
    },
  },
  {
    id: "verification-failed",
    group: "Installation",
    label: "Readback verification failed",
    screen: "installation",
    installFailure: {
      stage: "verify",
      detail:
        "RenewOS readback verification failed. The bootloader was not installed. Return to DFU mode and try again.",
    },
  },
  {
    id: "success-extension-updates",
    group: "Installation",
    label: "Success · extension updates needed",
    screen: "success",
    checkExtensions: true,
  },
  { id: "success", group: "Installation", label: "Success screen", screen: "success" },
  {
    id: "uninstall",
    group: "Uninstall",
    label: "Uninstall screen",
    screen: "uninstall",
    mode: "uninstall",
    hint: "Continue simulates the package download, then the usual DFU steps follow.",
  },
  {
    id: "uninstall-success",
    group: "Uninstall",
    label: "Progress to success",
    screen: "installation",
    mode: "uninstall",
  },
  {
    id: "uninstall-keep-files",
    group: "Uninstall",
    label: "Bootloader only, files kept",
    screen: "installation",
    mode: "uninstall",
    keepFiles: true,
  },
  {
    id: "uninstall-leftovers",
    group: "Uninstall",
    label: "Files that would not delete",
    screen: "installation",
    mode: "uninstall",
    leftovers: ["/RenewOS"],
  },
  {
    id: "uninstall-removal-stopped",
    group: "Uninstall",
    label: "iPod stopped during file removal",
    screen: "installation",
    mode: "uninstall",
    installFailure: {
      stage: "removeFiles",
      detail: "USB control read: Input/Output Error",
      deviceStopped: true,
    },
  },
  {
    id: "update-available",
    group: "App updates",
    label: "Update available",
    screen: "main",
    update: "available",
  },
  {
    id: "update-manual",
    group: "App updates",
    label: "Manual update available",
    screen: "main",
    update: "manual",
  },
  {
    id: "update-current",
    group: "App updates",
    label: "Up to date",
    screen: "main",
    update: "current",
    hint: "Check for updates to show the confirmation.",
  },
  {
    id: "update-check-error",
    group: "App updates",
    label: "Update check failed",
    screen: "main",
    update: "check-error",
  },
  {
    id: "update-download",
    group: "App updates",
    label: "Downloading and installing",
    screen: "main",
    update: "installing",
    startUpdate: true,
    hint: "Stops at installing; no application restart occurs.",
  },
  {
    id: "update-download-error",
    group: "App updates",
    label: "Update download failed",
    screen: "main",
    update: "download-error",
    startUpdate: true,
  },
  {
    id: "extensions-older-builds",
    group: "Extensions",
    label: "Incompatible local and outdated bundled extensions",
    screen: "extensions",
    extensions: {
      api: "2.12",
      sdkFloor: "2.12",
      installed: [
        { ...nightShift, api: "2.10", sdk: "2.10" },
        { ...homebrew, api: "2.10", sdk: "2.12" },
      ],
    },
  },
  {
    id: "extensions-installed",
    group: "Extensions",
    label: "Mounted iPod with an optional extension",
    screen: "extensions",
    extensions: {
      api: "2.12",
      installed: [{ ...nightShift, api: "2.10", sdk: "2.12" }],
    },
  },
  {
    id: "themes",
    group: "Setup",
    label: "Change theme on a mounted iPod",
    screen: "themes",
    extensions: { api: "2.12", installed: [] },
  },
  {
    id: "repair",
    group: "Setup",
    label: "Repair or restore confirmed RenewOS",
    screen: "checks",
    mode: "repair",
  },
];

export function findScenario(id: string | null): Scenario {
  return scenarios.find((scenario) => scenario.id === id) ?? scenarios[1];
}
