import assert from "node:assert/strict";
import { test } from "node:test";
import { mockIPC } from "@tauri-apps/api/mocks";
import { checkCompatibility, compareVersions } from "../src/lib/catalog.ts";
import {
  applyTheme,
  availableUpdates,
  checkExtensionMounts,
  ejectAndReboot,
  getExtensionsState,
  installExtension,
  installedCompatibility,
  installLocal,
  loadExtensions,
  removeExtension,
  removeGame,
  updateAll,
} from "../src/lib/extensions.ts";
import { landscapes, presetChoice } from "../src/lib/themes.ts";

globalThis.window = { crypto: globalThis.crypto };
globalThis.isTauri = true;

const device = {
  model: "iPod classic 7G",
  firmwareVersion: "0.4.0",
  api: "2.15",
  sdkFloor: "2.12",
  firmwareId: "660eb6ff",
  ejectReboot: true,
};
const bundled = ["homebrew", "iap-auth-bypass"].map((id, index) => ({
  id,
  name: id,
  version: "0.2.0",
  firmware_id: device.firmwareId,
  api: "2.9",
  sdk: "2.12",
  sha256: (index ? "ab" : "cd").repeat(32),
  size: 64,
}));
const installed = (entry, overrides = {}) => ({
  ...entry,
  version: "0.1.0",
  folder: "/RenewOS/Extensions/",
  library: false,
  requires: [],
  ...overrides,
});

// Give each test a different mount so no previous operation can apply to its iPod.
function mount(t, copies = []) {
  const snapshot = {
    token: t.name,
    device: { ...device },
    installed: copies,
    games: [],
    unrecognized: [],
  };
  const handlers = {
    bundled_extensions: () => bundled,
    read_extension_device: ({ knownMounts }) =>
      knownMounts === snapshot.token
        ? null
        : { mounts: snapshot.token, snapshot: structuredClone(snapshot) },
    install_bundled_extension: ({ id, sha256 }) => {
      const pkg = bundled.find((entry) => entry.id === id && entry.sha256 === sha256);
      if (!pkg) throw new Error("Package mismatch");
      snapshot.installed = snapshot.installed.filter((copy) => copy.id !== id);
      snapshot.installed.push(installed(pkg, { version: pkg.version }));
    },
    remove_extension: ({ id, folder }) => {
      snapshot.installed = snapshot.installed.filter(
        (copy) => copy.id !== id || copy.folder !== folder,
      );
    },
  };
  mockIPC((command, args) => {
    if (!(command in handlers)) throw new Error(`Unexpected operation: ${command}`);
    if (args.token && args.token !== snapshot.token) throw new Error("Wrong iPod");
    return handlers[command](args);
  });
  return { snapshot, handlers };
}

test("the package minimum API and packing SDK are separate compatibility gates", () => {
  const [pkg] = bundled;
  assert.equal(compareVersions("2.10", "2.9"), 1);
  assert.deepEqual(checkCompatibility(pkg, device), { compatible: true });
  for (const mismatch of [
    { api: "2.16" },
    { api: "1.15" },
    { sdk: "1.16" },
    { sdk: "2.11" },
    { firmware_id: "00000000" },
  ]) {
    assert.equal(checkCompatibility({ ...pkg, ...mismatch }, device).compatible, false);
  }
  assert.equal(checkCompatibility(pkg, { ...device, api: null }).compatible, false);
  const dev = { ...device, firmwareVersion: "Development", api: null };
  assert.ok(checkCompatibility(pkg, dev).warning);
  assert.equal(checkCompatibility({ ...pkg, firmware_id: "00000000" }, dev).compatible, false);
  const old = { ...pkg, sdk: "2.9" };
  assert.equal(checkCompatibility(old, { ...device, sdkFloor: null }).compatible, true);
});

test("a missing or rejected library blocks its users; cycles are diagnosed", () => {
  const lib = installed(bundled[0], { id: "filters", library: true });
  const effect = installed(bundled[1], { id: "echo", requires: [lib.id] });
  const inventory = { device, installed: [effect] };
  assert.match(installedCompatibility(effect.id, inventory).reason, /Missing required library/);
  inventory.installed.push(lib);
  assert.equal(installedCompatibility(effect.id, inventory).compatible, true);
  lib.sdk = "2.10";
  assert.match(installedCompatibility(effect.id, inventory).reason, /older/);
  lib.sdk = device.sdkFloor;
  lib.requires = [lib.id];
  assert.match(installedCompatibility(effect.id, inventory).reason, /Circular/);
});

test("a rejected bundle leaves local inventory usable and removal protects dependencies", async (t) => {
  const lib = installed(bundled[0], { id: "filters", library: true });
  const effect = installed(bundled[1], { id: "echo", requires: [lib.id] });
  const { handlers, snapshot } = mount(t, [lib, effect]);
  handlers.bundled_extensions = () => {
    throw new Error("Checksum mismatch");
  };
  await loadExtensions();
  assert.match(getExtensionsState().packageError, /Checksum/);
  assert.equal(installedCompatibility(effect.id).compatible, true);
  await removeExtension(lib.id);
  assert.match(getExtensionsState().error, /Required by/);
  assert.equal(snapshot.installed.length, 2);
  await removeExtension(effect.id);
  await removeExtension(lib.id);
  assert.deepEqual(snapshot.installed, []);
  assert.equal(getExtensionsState().restartNeeded, true);
});

test("an incompatible bundled update cannot displace a working local copy", async (t) => {
  const { handlers, snapshot } = mount(t, [installed(bundled[0])]);
  handlers.bundled_extensions = () => [{ ...bundled[0], api: "2.16" }];
  await loadExtensions();
  assert.equal(installedCompatibility("homebrew").compatible, true);
  assert.deepEqual(availableUpdates(), []);
  await installExtension("homebrew");
  assert.match(getExtensionsState().error, /newer RenewOS/);
  assert.equal(snapshot.installed[0].version, "0.1.0");
  assert.equal(getExtensionsState().restartNeeded, false);
});

test("updates repair a same-version build below the SDK floor but never downgrade", async (t) => {
  mount(t, [
    installed(bundled[0], { version: bundled[0].version, sdk: "2.11" }),
    installed(bundled[1], { version: "0.3.0" }),
  ]);
  await loadExtensions();
  assert.equal(installedCompatibility("homebrew").compatible, false);
  assert.deepEqual(
    availableUpdates().map((entry) => entry.id),
    ["homebrew"],
  );
  await updateAll();
  assert.equal(installedCompatibility("homebrew").compatible, true);
  assert.deepEqual(availableUpdates(), []);
});

test("Update all stops on an iPod swap, even if the first copy succeeded", async (t) => {
  const { handlers, snapshot } = mount(
    t,
    bundled.map((entry) => installed(entry)),
  );
  const writes = [];
  handlers.install_bundled_extension = ({ id }) => {
    writes.push(id);
    snapshot.token = "replacement";
  };
  await loadExtensions();
  await updateAll();
  assert.deepEqual(writes, ["homebrew"]);
  assert.equal(getExtensionsState().snapshot.token, "replacement");
  assert.equal(getExtensionsState().notice, undefined);
  assert.equal(getExtensionsState().restartNeeded, false);
});

test("a failed edit never reports a retry against another iPod", async (t) => {
  const { handlers, snapshot } = mount(t);
  handlers.install_bundled_extension = () => {
    snapshot.token = "second";
    throw new Error("iPod changed");
  };
  await loadExtensions();
  await installExtension("homebrew");
  assert.equal(getExtensionsState().snapshot.token, "second");
  assert.equal(getExtensionsState().error, undefined);
  assert.equal(getExtensionsState().progress, undefined);
});

test("cancelled selection and game changes do not create or erase a pending restart", async (t) => {
  const { handlers, snapshot } = mount(t);
  handlers.install_local_extension = () => null;
  handlers.install_local_game = () => {
    snapshot.games = [{ id: "bounce", version: "1" }];
    return "bounce";
  };
  handlers.remove_game = ({ id }) => {
    snapshot.games = snapshot.games.filter((game) => game.id !== id);
  };
  await loadExtensions();
  await installLocal("extension");
  assert.equal(getExtensionsState().notice, undefined);
  await installLocal("game");
  assert.equal(getExtensionsState().snapshot.games[0].id, "bounce");
  assert.equal(getExtensionsState().restartNeeded, false);
  await installExtension("homebrew");
  await removeGame("bounce");
  assert.deepEqual(getExtensionsState().snapshot.games, []);
  assert.equal(getExtensionsState().restartNeeded, true);
});

test("mounted theme changes use the native preset ID and do not depend on a firmware ZIP", async (t) => {
  const { handlers } = mount(t);
  let saved;
  handlers.apply_theme = ({ theme }) => {
    saved = theme;
  };
  handlers.bundled_extensions = () => {
    throw new Error("Missing package");
  };
  await loadExtensions(false);
  await applyTheme(presetChoice(landscapes[0]));
  assert.equal(saved.base, 9);
  assert.equal("image" in saved, false);
  assert.equal(getExtensionsState().packageError, undefined);
  assert.equal(getExtensionsState().restartNeeded, true);
});

test("eject requires support, excludes writes, and survives a failed attempt", async (t) => {
  const { handlers, snapshot } = mount(t);
  snapshot.device.ejectReboot = false;
  let attempts = 0;
  handlers.eject_and_reboot = () => {
    if (++attempts === 1) throw new Error("busy");
  };
  await loadExtensions();
  await installExtension("homebrew");
  await ejectAndReboot();
  assert.equal(attempts, 0);
  snapshot.device.ejectReboot = true;
  await loadExtensions();
  await ejectAndReboot();
  assert.equal(getExtensionsState().eject.error, "busy");
  assert.equal(getExtensionsState().restartNeeded, true);
  const pending = ejectAndReboot();
  await removeExtension("homebrew");
  await pending;
  assert.equal(snapshot.installed.length, 1);
  assert.equal(attempts, 2);
  assert.equal(getExtensionsState().snapshot, null);
  assert.equal(getExtensionsState().eject.status, "ejected");
});

test("a pending mount probe cannot undo a newer eject; reconnect reads fresh inventory", async (t) => {
  const { handlers, snapshot } = mount(t);
  handlers.eject_and_reboot = () => undefined;
  await loadExtensions();
  await installExtension("homebrew");
  const read = handlers.read_extension_device;
  let finishProbe;
  handlers.read_extension_device = () =>
    new Promise((resolve) => {
      finishProbe = resolve;
    });
  const { signal } = new AbortController();
  const pending = checkExtensionMounts(signal);
  await ejectAndReboot();
  finishProbe(read({}));
  await pending;
  assert.equal(getExtensionsState().snapshot, null);
  handlers.read_extension_device = read;
  snapshot.installed = [];
  await checkExtensionMounts(signal);
  assert.equal(getExtensionsState().eject.status, "idle");
  assert.equal(getExtensionsState().restartNeeded, false);
  assert.deepEqual(getExtensionsState().snapshot.installed, []);
  const before = getExtensionsState();
  await checkExtensionMounts(signal);
  assert.equal(getExtensionsState(), before);
});
