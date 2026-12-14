import { readdirSync, readFileSync } from "node:fs";
import { join } from "node:path";
import ts from "typescript";
import { languages } from "../src/lib/i18n.ts";

const keys = new Set(JSON.parse(readFileSync("src/lib/nativeMessages.json", "utf8")));
const slots = (text) => (text.match(/\{\w+\}/g) ?? []).sort().join();
for (const message of keys) {
  if (slots(message).includes(",")) throw Error(`Native messages support one value: ${message}`);
}
for (const path of readdirSync("src", { recursive: true })) {
  if (!/\.tsx?$/.test(path) || path.endsWith("RichText.tsx") || path.endsWith("i18n.ts")) continue;
  const source = ts.createSourceFile(
    path,
    readFileSync(join("src", path), "utf8"),
    ts.ScriptTarget.Latest,
  );
  function visit(node) {
    if (
      ts.isCallExpression(node) &&
      ts.isIdentifier(node.expression) &&
      ["t", "rich"].includes(node.expression.text)
    ) {
      const [text, values] = node.arguments;
      if (!ts.isStringLiteral(text)) throw Error(`${path}: expected a literal translation key`);
      const args =
        values?.properties
          .map((p) => `{${p.name.text}}`)
          .sort()
          .join() ?? "";
      if (args !== slots(text.text))
        throw Error(`${path}: expected ${slots(text.text)} for ${text.text}, got ${args}`);
      keys.add(text.text);
    }
    ts.forEachChild(node, visit);
  }
  visit(source);
}

const deviceLanguages = readdirSync("../payload/rvx/translations")
  .filter((file) => file.endsWith(".toml"))
  .map((file) => file.slice(0, -5).replace("_", "-"));
if (deviceLanguages.sort().join() !== Object.keys(languages).sort().join()) {
  throw Error("Installer and firmware languages differ");
}
for (const tag of Object.keys(languages)) {
  const wav = readFileSync(`src/assets/dfu/${tag}.wav`);
  if (wav.toString("ascii", 0, 4) !== "RIFF" || wav.length < 44)
    throw Error(`${tag}: missing DFU cue`);
  if (tag === "en") continue;
  const catalog = JSON.parse(readFileSync(`src/locales/${tag}.json`, "utf8"));
  for (const key of keys) {
    if (!catalog[key]?.trim() || slots(key) !== slots(catalog[key]))
      throw Error(`${tag}: missing or invalid translation: ${key}`);
  }
  for (const key of Object.keys(catalog)) {
    if (!keys.has(key)) throw Error(`${tag}: unknown translation: ${key}`);
  }
}
console.log(
  `${keys.size} messages and a DFU cue in each of ${Object.keys(languages).length} languages`,
);
