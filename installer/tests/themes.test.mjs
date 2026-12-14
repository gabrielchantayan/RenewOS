import assert from "node:assert/strict";
import { test } from "node:test";
import {
  colorName,
  installTheme,
  originals,
  presetChoice,
  themeError,
  withArtwork,
} from "../src/lib/themes.ts";

test("a custom image replaces blur and removing it relinks the original palette modes", () => {
  const choice = presetChoice(originals[0]);
  choice.options.name = "Blue hour";
  choice.options.blur = true;
  const custom = withArtwork(choice, { preview: "data:image/png;base64,abc", pixels: [0x1234] });
  custom.options.menuLight = true;
  const payload = installTheme(custom);
  assert.equal(payload.blur, false);
  assert.equal(payload.playerLight, false);
  assert.equal(payload.menuLight, true);
  assert.deepEqual(payload.pixels, [0x1234]);
  assert.doesNotMatch(JSON.stringify(payload), /data:image|preview/);

  const restored = installTheme(withArtwork(custom));
  assert.equal(restored.playerLight, true);
  assert.equal(restored.menuLight, true);
  assert.equal("pixels" in restored, false);
});

test("dark and light palettes must stay readable on tinted rows, even in the inactive mode", () => {
  const { options } = presetChoice(originals[0]);
  options.name = "Graphite";
  // White on #555 passes a plain text contrast test, but not the blended selected row.
  assert.match(themeError({ ...options, dark: "#555555" }), /Dark mode/);
  assert.match(themeError({ ...options, day: "#555555" }), /Light mode/);
  assert.equal(themeError(options), undefined);
});

test("theme names respect the UTF-8 field, and arbitrary accents get a short color name", () => {
  const { options } = presetChoice(originals[0]);
  options.name = `A${"é".repeat(15)}`;
  assert.equal(themeError(options), undefined);
  assert.match(themeError({ ...options, name: `${options.name}é` }), /31/);
  assert.equal(colorName("#660066"), "Deep Magenta");
});
