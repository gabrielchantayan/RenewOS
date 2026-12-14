import React from "react";
import ReactDOM from "react-dom/client";
import { backendAvailable, invoke, setWindowTitle } from "./lib/backend";
import { initializeLanguage, selectLanguage, t } from "./lib/i18n.ts";
import { type SystemAppearance, SystemSymbolContext } from "./lib/systemAppearance";

async function render() {
  const catalogs = import.meta.glob<Record<string, string>>("./locales/*.json", {
    import: "default",
  });
  const requested = localStorage.getItem("language");
  const language = selectLanguage(requested ? [requested] : navigator.languages);
  const messages = language === "en" ? {} : await catalogs[`./locales/${language}.json`]();
  initializeLanguage(messages);
  document.documentElement.lang = language;
  document.title = t("RenewOS Installer");
  // Screen modules also translate static lists when they are imported.
  const { default: App } = await import("./App");
  const preview = import.meta.env.DEV && new URLSearchParams(location.search).has("dev-panel");
  const development = preview ? await import("./dev/DevPanel") : null;
  if (!preview) setWindowTitle(document.title);
  development?.initializePreview();
  const appearance =
    !preview && backendAvailable()
      ? await invoke<SystemAppearance>("system_appearance").catch(() => undefined)
      : undefined;
  document.documentElement.dataset.platform = appearance?.platform ?? "other";
  const Root = development?.DevPanel ?? App;
  ReactDOM.createRoot(document.getElementById("root") as HTMLElement).render(
    <React.StrictMode>
      <SystemSymbolContext.Provider value={appearance?.symbols ?? {}}>
        <Root />
      </SystemSymbolContext.Provider>
    </React.StrictMode>,
  );
}

void render();
