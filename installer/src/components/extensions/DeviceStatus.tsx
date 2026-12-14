import "../AquaTools.css";
import type { ExtensionsState } from "../../lib/extensions";
import { nativeMessage, t } from "../../lib/i18n.ts";
import { RestartPanel } from "./RestartPanel";

export function DeviceStatus({ state }: { state: ExtensionsState }) {
  const device = state.snapshot?.device;
  return (
    <div className="tool-well mt-3 px-3 py-2 text-left">
      <p role="status" className="flex items-center gap-2">
        <span className="device-light" aria-hidden="true" data-connected={!!device} />
        {state.progress ??
          (state.loading
            ? t("Checking your iPod…")
            : device
              ? `${device.model} · RenewOS ${device.firmwareVersion === "Development" ? t("Development") : device.firmwareVersion}${device.api ? ` · RVX ${device.api}` : ""}`
              : state.eject.status === "ejected"
                ? t("iPod ejected.")
                : t("Connect your iPod in disk mode."))}
      </p>
      {state.notice && (
        <p role="status" className="mt-1 text-success">
          {state.notice}
        </p>
      )}
      {(state.error || state.deviceError) && (
        <p role="alert" className="mt-1 text-error">
          {nativeMessage(state.error ?? state.deviceError ?? "")}
        </p>
      )}
      <RestartPanel state={state} />
    </div>
  );
}
