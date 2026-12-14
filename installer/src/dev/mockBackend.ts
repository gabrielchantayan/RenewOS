import type { Backend, EventChannel } from "../lib/backend.ts";
import { simulateChecks, type Wait } from "./checks.ts";
import { mockDevice, mockFirmware, mockPackage } from "./fixtures.ts";
import { simulateInstallation, simulateUninstall, simulateUpdate } from "./progress.ts";
import type { InstalledCopy, Scenario } from "./scenarios.ts";

function channel<T>(args: Record<string, unknown>, name = "onEvent"): EventChannel<T> {
  const value = args[name] as EventChannel<T> | undefined;
  if (typeof value?.onmessage !== "function") throw new Error(`Missing mock channel: ${name}`);
  return value;
}

export function createMockBackend(
  scenario: Scenario,
  wait: Wait = () => new Promise((resolve) => setTimeout(resolve, 250)),
  saveDebug?: (sessionLog: string) => Promise<string | null>,
): Backend {
  let cancelled = false;
  let checkId = 0;
  let overrideAvailable = false;
  let usbReady = !scenario.usbSetup;
  let usbAttempts = 0;
  // Discovery polls that still miss the iPod while it is put back in DFU.
  let awayPolls = 0;
  const copies = new Map((scenario.extensions?.installed ?? []).map((copy) => [copy.id, copy]));
  let ejected = false;
  const bundled = [
    { id: "homebrew", name: "Homebrew", sha256: "ab".repeat(32) },
    { id: "iap-auth-bypass", name: "iAP Auth Bypass", sha256: "cd".repeat(32) },
  ].map((entry) => ({
    ...entry,
    version: "0.2.0",
    api: "2.12",
    sdk: "2.12",
    size: 4096,
    firmware_id: "660eb6ff",
  }));
  const games = new Map<string, string>();
  const away = <T>(operation: Promise<T>) =>
    operation.catch((error: unknown) => {
      awayPolls = 4;
      throw error;
    });

  async function handle(command: string, args: Record<string, unknown>) {
    switch (command) {
      case "usb_permissions_ready":
        if (scenario.usbSetup === "checking") return new Promise<never>(() => {});
        if (scenario.usbSetup === "check-error" && !usbReady)
          throw new Error("Could not check USB access setup.");
        return usbReady;
      case "enable_usb_access":
        usbAttempts += 1;
        if (scenario.usbSetup === "waiting") return new Promise<never>(() => {});
        await wait();
        if (scenario.usbSetup === "unavailable") {
          throw new Error(
            "Administrator authentication is unavailable or was denied. Make sure polkit and a desktop authentication agent are installed and running, then try again.",
          );
        }
        if (scenario.usbSetup === "denied" && usbAttempts === 1)
          throw new Error(
            "Administrator authentication was cancelled. Try again to enable iPod access.",
          );
        usbReady = true;
        return;
      case "mac_dfu_guard_begin":
        return null;
      case "mac_dfu_guard_end":
        return;
      case "discover_devices":
        if (scenario.discovery === "denied")
          throw new Error("USB discovery failed: access denied.");
        if (scenario.discovery === "absent") return [];
        if (awayPolls > 0) {
          awayPolls -= 1;
          return [];
        }
        if (scenario.discovery === "normal") return [{ ...mockDevice, dfu_candidate: false }];
        if (scenario.discovery === "multiple")
          return [mockDevice, { ...mockDevice, selector: { bus: 1, address: 2 } }];
        return [mockDevice];
      case "check_device": {
        const approved = args.allowUnknownHardware !== undefined;
        const eligible = overrideAvailable && args.allowUnknownHardware === checkId;
        overrideAvailable = false;
        checkId += 1;
        if (approved && !eligible)
          throw new Error("Device or package changed. Run device checks again.");
        const report = await simulateChecks(
          approved ? { ...scenario, checkFailure: undefined, issue: undefined } : scenario,
          channel(args),
          wait,
        );
        if (approved && report.identity) {
          report.identity.model = scenario.checkFailure?.model ?? report.identity.model;
          const model = report.checks.find((check) => check.id === "model");
          if (model) model.detail = "Experimental hardware override accepted";
        }
        overrideAvailable =
          report.issue?.kind === "unknown_hardware" && report.cleanup.state === "idle";
        return { ...report, check_id: checkId, hardware_override: approved };
      }
      case "cached_firmware":
        return null;
      case "choose_firmware":
        channel<string>(args, "onSelected").onmessage(mockFirmware.filename);
        await wait();
        if (scenario.firmwareError) throw new Error(scenario.firmwareError);
        return mockFirmware;
      case "choose_local_package":
      case "prepare_package": {
        overrideAvailable = false;
        const choosing = command === "choose_local_package";
        const source = choosing || args.localDigest ? "local" : "included";
        await wait();
        if (scenario.packageError?.source === source) throw new Error(scenario.packageError.detail);
        return { ...mockPackage, filename: choosing ? "renewos.zip" : null };
      }
      case "install":
        if (args.restorePrevious || args.recoveryDigest) {
          await wait();
          return {
            operation: args.restorePrevious ? "repair" : "recovery",
            outcome: "files_updated",
            backup_path: "Simulated backup (no files written)",
          };
        }
        if (scenario.screen === "success") {
          return {
            operation: scenario.checkExtensions ? "update" : "install",
            outcome: scenario.checkExtensions ? "files_updated" : "installer_sent",
            backup_path: "Simulated backup (no files written)",
            check_extensions: !!scenario.checkExtensions,
          };
        }
        cancelled = false;
        return away(simulateInstallation(scenario, channel(args), wait, () => cancelled));
      case "uninstall":
        cancelled = false;
        return away(
          simulateUninstall(scenario, channel(args), wait, () => cancelled, !!args.keepFiles),
        );
      case "cancel_install":
        cancelled = true;
        return true;
      case "save_debug_zip":
        if (scenario.debugExport === "cancel") return null;
        if (scenario.debugExport === "error") throw new Error("Destination is not writable.");
        if (saveDebug) return saveDebug(String(args.sessionLog ?? ""));
        throw new Error("Native debug export is unavailable in this preview.");
      case "check_installer_update":
        await wait();
        if (scenario.update === "check-error")
          throw new Error(
            "Could not check for updates. Check your internet connection and try again.",
          );
        return {
          current_version: "0.1.1",
          version: scenario.update && scenario.update !== "current" ? "0.1.2" : null,
          mode: scenario.update === "manual" ? "manual" : "automatic",
        };
      case "install_installer_update":
        return simulateUpdate(scenario, channel(args), wait);
      case "about":
        return {
          version: "0.0.0-dev",
          license: "GNU GENERAL PUBLIC LICENSE\nVersion 3, 29 June 2007",
          third_party: "Third-party software in the RenewOS Installer desktop app.",
        };
      case "read_extension_device": {
        // The mount key only changes when the iPod comes or goes, as on the real backend.
        const mounted = scenario.extensions && !ejected;
        const key = mounted ? "mock" : "none";
        if (args.knownMounts === key) return null;
        if (!mounted) return { mounts: key, snapshot: null };
        const { api, sdkFloor = null } = scenario.extensions as NonNullable<Scenario["extensions"]>;
        return {
          mounts: key,
          snapshot: {
            token: "mock",
            device: {
              model: "iPod classic 7G",
              firmwareVersion: "0.5.0",
              api,
              firmwareId: "660eb6ff",
              sdkFloor,
              ejectReboot: true,
            },
            games: [...games].map(([id, version]) => ({ id, version })),
            unrecognized: [],
            installed: [...copies.values()].map((copy: InstalledCopy) => ({
              folder: "/RenewOS/Extensions/",
              firmware_id: "660eb6ff",
              ...copy,
              requires: copy.requires ?? [],
              library: copy.library ?? false,
            })),
          },
        };
      }
      case "bundled_extensions":
        return bundled;
      case "install_bundled_extension": {
        const pkg = bundled.find((item) => item.id === args.id && item.sha256 === args.sha256);
        if (!pkg) throw new Error("Invalid bundled extension.");
        copies.set(pkg.id, pkg);
        return;
      }
      case "install_local_extension":
        copies.set("night-shift", {
          id: "night-shift",
          name: "Night Shift",
          version: "0.1.3",
          api: "2.12",
          sdk: "2.12",
        });
        return "Night Shift";
      case "install_local_game":
        games.set("bounce", "1.0");
        return "bounce";
      case "remove_game":
        games.delete(String(args.id));
        return;
      case "apply_theme":
        if (!scenario.extensions || ejected || !args.theme) throw new Error("No mounted iPod.");
        return;
      case "remove_extension":
        copies.delete(String(args.id));
        return;
      case "eject_and_reboot":
        ejected = true;
        return;
      case "plugin:opener|open_url":
      case "open_installer_download":
        return;
      default:
        throw new Error(`Unimplemented simulated command: ${command}`);
    }
  }

  return {
    invoke: async <T>(command: string, args: Record<string, unknown> = {}) =>
      (await handle(command, args)) as T,
    createChannel: <T>() => ({ onmessage: (_message: T) => undefined }),
  };
}
