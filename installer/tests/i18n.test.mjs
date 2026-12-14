import assert from "node:assert/strict";
import { test } from "node:test";
import { initializeLanguage, nativeMessage, selectLanguage, t } from "../src/lib/i18n.ts";

test("locale choice respects language priority, scripts and regional aliases", () => {
  assert.equal(selectLanguage(["zh-Hant-US"]), "zh-TW");
  assert.equal(selectLanguage(["zh-Hans-HK"]), "zh-CN");
  assert.equal(selectLanguage(["zh_HK"]), "zh-TW");
  assert.equal(selectLanguage(["nb-NO"]), "no");
  assert.equal(selectLanguage(["xx", "vi-VN", "fr"]), "vi");
  assert.equal(selectLanguage(["hy-AM"]), "hy");
  assert.equal(selectLanguage(["xx"]), "en");
});

test("translated messages can reorder values without interpreting user data", (context) => {
  context.after(() => initializeLanguage({}));
  initializeLanguage({
    "Installed {name} {version}.": "Version {version} de {name} installée.",
    "Expected an ordinary file: {detail}": "Fichier ordinaire attendu : {detail}",
    "Device is busy": "Appareil occupé",
    Back: "Retour",
  });
  assert.equal(
    t("Installed {name} {version}.", { name: "{version}", version: 4 }),
    "Version 4 de {version} installée.",
  );
  assert.equal(nativeMessage("Device is busy"), "Appareil occupé");
  assert.equal(
    nativeMessage("Expected an ordinary file: /Volumes/Back/{a}$&"),
    "Fichier ordinaire attendu : /Volumes/Back/{a}$&",
  );
  assert.equal(nativeMessage("Back"), "Back");
  assert.equal(nativeMessage("USB driver: Device is busy"), "USB driver: Device is busy");
});
