import assert from "node:assert/strict";
import { test } from "node:test";
import { setImmediate } from "node:timers/promises";
import { mockIPC } from "@tauri-apps/api/mocks";
import {
  cancelInstallation,
  failureMessage,
  getInstallationState,
  installationLabel,
  startInstallation,
  startUninstall,
} from "../src/lib/installation.ts";
import { getSessionLog } from "../src/lib/sessionLog.ts";
import { landscapes, presetChoice } from "../src/lib/themes.ts";

globalThis.window = { crypto: globalThis.crypto };
globalThis.isTauri = true;
const firmware = { filename: "firmware.ipsw", version: "2.0.5", sha256: "firmware-hash" };

test("starts once, forwards selected hashes, and waits for backend completion", async () => {
  let finish;
  let channel;
  let calls = 0;
  mockIPC((command, args) => {
    assert.equal(command, "install");
    assert.equal(args.firmwareSha256, "firmware-hash");
    assert.equal(args.packageDigest, "package-hash");
    assert.equal(args.theme, null);
    calls++;
    channel = args.onEvent;
    return new Promise((resolve) => {
      finish = resolve;
    });
  });
  startInstallation(firmware, "package-hash");
  startInstallation(firmware, "package-hash");
  assert.equal(calls, 1);
  for (const [stage, detail] of [
    ["backup", "Reading boot firmware"],
    ["backup", "Verifying boot firmware backup"],
    ["decrypt", "Preparing Apple firmware"],
    ["decrypt", "Decrypting Apple firmware"],
    ["uploadOsos", "Uploading RenewOS"],
    ["uploadOsos", "Verifying RenewOS"],
    ["uploadOsos", "Reconnecting to iPod"],
    ["bootloader", "Sending bootloader installer"],
  ]) {
    channel.onmessage({
      stage,
      detail,
      completed: 100,
      total: 100,
      progress: 0.5,
      cancellable: true,
    });
    assert.equal(installationLabel(getInstallationState().event), detail);
  }
  const progress = getInstallationState();
  channel.onmessage({
    stage: "bootloader",
    detail: "Helper USB interface opened; bulk OUT endpoint 0x02",
    completed: null,
    total: null,
    progress: 0.5,
    cancellable: false,
    diagnostic: true,
  });
  assert.equal(getInstallationState(), progress);
  assert.ok(getSessionLog().at(-1).includes("Helper USB interface opened"));
  assert.equal(getInstallationState().complete, false);
  finish({
    backup_path: "/app-data/backups/device/run",
    operation: "install",
    outcome: "installer_sent",
  });
  await setImmediate();
  assert.equal(getInstallationState().complete, true);
  assert.equal(getInstallationState().running, false);
  const completed = getInstallationState();
  channel.onmessage({ stage: "backup", detail: "late" });
  assert.equal(getInstallationState(), completed);

  mockIPC(() => Promise.reject("Readback failed"));
  startInstallation(firmware, "package-hash");
  const current = getInstallationState();
  channel.onmessage({ stage: "backup", detail: "old job" });
  assert.equal(getInstallationState(), current);
  await setImmediate();
  assert.equal(getInstallationState().complete, false);
  assert.equal(getInstallationState().failure.detail, "Readback failed");
});

test("cancellation waits for cleanup and is disabled during NOR installation", async () => {
  let reject;
  let channel;
  let cancels = 0;
  mockIPC((command, args) => {
    if (command === "cancel_install") {
      cancels++;
      return true;
    }
    channel = args.onEvent;
    return new Promise((_, fail) => {
      reject = fail;
    });
  });
  startInstallation(firmware, "package-hash");
  await cancelInstallation();
  assert.equal(cancels, 1);
  assert.equal(getInstallationState().running, true);
  assert.equal(getInstallationState().cancelling, true);
  reject("Installation cancelled.");
  await setImmediate();
  assert.equal(getInstallationState().complete, false);
  startInstallation(firmware, "package-hash");
  channel.onmessage({
    stage: "bootloader",
    detail: "Installing",
    completed: null,
    total: null,
    progress: 0.9,
    cancellable: false,
  });
  await cancelInstallation();
  assert.equal(cancels, 1);
  reject("DFU transfer failed");
  await setImmediate();
});

test("theme selection installs by native ID, not gallery position, without a preview path", async () => {
  let sent;
  mockIPC((_command, args) => {
    sent = args.theme;
    return { backup_path: "/backups/update", operation: "update", outcome: "files_updated" };
  });
  const choice = presetChoice(landscapes[0]);
  choice.options.menuLight = true;
  startInstallation(firmware, "package-hash", { theme: choice });
  await setImmediate();
  assert.equal(sent.base, 9);
  assert.equal(sent.name, "");
  assert.equal(sent.menuLight, true);
  assert.equal(sent.playerLight, false);
  assert.equal("image" in sent, false);
  assert.equal("pixels" in sent, false);
});

test("recovery requires an explicit point and never falls through to an automatic install", async () => {
  mockIPC((command, args) => {
    assert.equal(command, "install");
    assert.equal(args.recoveryDigest, "confirmed-digest");
    assert.equal("theme" in args, false);
    return Promise.reject({
      stage: "checkBootloader",
      error: "Disconnected",
      detail: "Disconnected",
      device_stopped: true,
      partial_upload: false,
      cancelled: false,
      kept_percent: null,
    });
  });
  startInstallation(firmware, "package-hash", { recoveryDigest: "confirmed-digest" });
  await setImmediate();
  const { operation, failure } = getInstallationState();
  assert.equal(operation, "recovery");
  assert.equal(failureMessage(failure, { recovery: true }).retry, false);
});

test("repair never overwrites a failed restore with a normal installation", async () => {
  const requests = [];
  mockIPC((_command, args) => {
    requests.push(args);
    throw new Error("Previous installation is unavailable.");
  });
  startInstallation(firmware, "package-hash", { restorePrevious: true });
  await setImmediate();
  assert.equal(requests.length, 1);
  assert.equal(requests[0].restorePrevious, true);
  assert.equal("theme" in requests[0], false);
  assert.equal("recoveryDigest" in requests[0], false);
  assert.equal(getInstallationState().operation, "repair");
  assert.match(getInstallationState().failure.error, /unavailable/);
});

test("disk-only update logs its outcome without claiming a bootloader install", async () => {
  mockIPC((command) => {
    assert.equal(command, "install");
    return { backup_path: "/backups/update", operation: "update", outcome: "files_updated" };
  });
  const first = getSessionLog().length;
  startInstallation(firmware, "package-hash");
  await setImmediate();
  assert.equal(getInstallationState().complete, true);
  assert.equal(getInstallationState().outcome, "files_updated");
  const log = getSessionLog().slice(first).join("\n");
  assert.match(log, /UPDATE COMPLETE/);
  assert.match(log, /bootloader unchanged; restart requested/);
  assert.doesNotMatch(log, /BOOTLOADER HANDOFF/);
});

test("uninstall sends the package and the keep-files choice and logs leftovers", async () => {
  mockIPC((command, args) => {
    assert.equal(command, "uninstall");
    assert.equal(args.packageDigest, "package-hash");
    assert.equal(args.keepFiles, false);
    assert.equal(args.firmwareSha256, undefined);
    return {
      backup_path: "/backups/remove",
      operation: "uninstall",
      outcome: "uninstaller_sent",
      leftovers: ["/.renewos-*.part"],
    };
  });
  const first = getSessionLog().length;
  startUninstall("package-hash", false);
  assert.equal(installationLabel(getInstallationState().event), "Preparing uninstall");
  await setImmediate();
  const state = getInstallationState();
  assert.equal(state.operation, "uninstall");
  assert.equal(state.outcome, "uninstaller_sent");
  assert.deepEqual(state.leftovers, ["/.renewos-*.part"]);
  const log = getSessionLog().slice(first).join("\n");
  assert.match(log, /UNINSTALL BOOTLOADER HANDOFF: bootloader uninstaller sent/);
  assert.match(log, /Left on the iPod: \/\.renewos-\*\.part/);

  mockIPC((_command, args) => {
    assert.equal(args.keepFiles, true);
    return { backup_path: "/backups/keep", operation: "uninstall", outcome: "uninstaller_sent" };
  });
  startUninstall("package-hash", true);
  await setImmediate();
  assert.equal(getInstallationState().keepFiles, true);
  assert.deepEqual(getInstallationState().leftovers, []);
});

test("channel creation failure stops the job and allows retry", async () => {
  mockIPC(() => undefined);
  window.__TAURI_INTERNALS__.transformCallback = () => {
    throw new Error("Channel unavailable");
  };
  startInstallation(firmware, "package-hash");
  await setImmediate();
  assert.equal(getInstallationState().running, false);
  assert.match(getInstallationState().failure.detail, /Channel unavailable/);
});

test("failure message says what happened, what changed and how to go on", () => {
  const failure = (fields) => ({
    detail: "full log text",
    error: "Not enough free space on the iPod",
    stage: "storage",
    device_stopped: false,
    kept_percent: null,
    cancelled: false,
    ...fields,
  });
  const message = (fields) => failureMessage(failure(fields));
  const retry = (cause, next) => ({ cause, next, retry: true });
  const stop = (cause, next = null) => ({ cause, next, retry: false });
  assert.deepEqual(
    message({ error: "Upload helper failed (code -326, errno 0)" }),
    stop(
      "Your iPod wasn’t ejected properly. The installer hasn’t changed any files.",
      "When your iPod appears in Finder, eject it without unplugging it. Then put it back in DFU mode.",
    ),
  );
  assert.deepEqual(
    message({ stage: "removeFiles", error: "Upload helper failed (code -326, errno 0)" }),
    stop(
      "Your iPod wasn’t ejected properly. The installer hasn’t changed any files.",
      "When your iPod appears in Finder, eject it without unplugging it. Then put it back in DFU mode.",
    ),
  );
  assert.deepEqual(
    message({ stage: "decrypt", device_stopped: true, kept_percent: 30 }),
    retry(
      "Your iPod stopped responding before the installer made any changes. You can resume decryption at 30%.",
      "Put your iPod back into DFU mode to continue.",
    ),
  );
  assert.deepEqual(
    message({ stage: "decrypt", device_stopped: true, kept_percent: 0 }),
    retry(
      "Your iPod stopped responding before the installer made any changes. Your decryption progress is saved.",
      "Put your iPod back into DFU mode to continue.",
    ),
  );
  // Kept progress alone does not make a failure retryable.
  assert.deepEqual(
    message({ stage: "decrypt", error: "Could not write the log", kept_percent: 30 }),
    stop(
      "Could not write the log. Nothing was written to your iPod. You can resume decryption at 30%.",
    ),
  );
  assert.deepEqual(
    message({ stage: "decrypt", error: "Cached firmware is invalid" }),
    stop("Cached firmware is invalid. Nothing was written to your iPod."),
  );
  assert.deepEqual(
    message({ stage: null, error: "Could not save result.json." }),
    stop("Could not save result.json."),
  );
  assert.deepEqual(
    message({}),
    stop("Not enough free space on the iPod. Nothing was written to your iPod."),
  );
  assert.deepEqual(
    message({ stage: "uploadOsos", device_stopped: true }),
    retry("Your iPod stopped responding.", "Put your iPod back into DFU mode to try again."),
  );
  // A refused write leaves the iPod out of DFU mode.
  assert.deepEqual(
    message({ stage: "uploadOsos", error: "Upload helper refused the file" }),
    stop(
      "Upload helper refused the file.",
      "Put your iPod back into DFU mode before you try again.",
    ),
  );
  // DFU mode must not interrupt a bootloader install.
  for (const stage of ["bootloader", "restart"]) {
    assert.deepEqual(
      message({ stage, device_stopped: true }),
      stop(
        "Your iPod stopped responding.",
        "Wait for your iPod to restart before you unplug it or try again.",
      ),
    );
  }
  assert.deepEqual(
    message({ stage: "uploadLoader", cancelled: true }),
    stop("You cancelled the installation. Nothing was written to your iPod."),
  );
  for (const stage of ["uploadLoader", "uploadOsos", "uploadSystem", "activate"]) {
    const interrupted = message({ stage, device_stopped: true, partial_upload: true });
    assert.match(interrupted.cause, /files may already have changed/);
    assert.match(interrupted.next, /Don’t start RenewOS.*Repair RenewOS.*DFU/);
    assert.equal(interrupted.retry, false);
  }
  assert.deepEqual(
    failureMessage(failure({ stage: "removeFiles", cancelled: true }), { uninstall: true }),
    stop("You cancelled the uninstall."),
  );
  // A removal that stopped may have deleted files already; it can run again.
  assert.deepEqual(
    failureMessage(failure({ stage: "removeFiles", device_stopped: true }), { uninstall: true }),
    retry("Your iPod stopped responding.", "Put your iPod back into DFU mode to try again."),
  );
});
