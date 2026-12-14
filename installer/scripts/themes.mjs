import { execFileSync } from "node:child_process";

execFileSync(
  process.platform === "win32" ? "python" : "python3",
  ["../tools/theme_catalog.py", "--installer", "src/lib/themeCatalog.json"],
  { stdio: "inherit" },
);
