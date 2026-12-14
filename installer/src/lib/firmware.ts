import { backendAvailable, createChannel, invoke } from "./backend.ts";
import { nativeMessage, t } from "./i18n.ts";

export interface FirmwareInfo {
  filename: string;
  version: string;
  sha256: string;
}

export function firmwareError(detail: string): string {
  const prefix = "Cached IPSW is invalid; choose the file again. ";
  return detail.startsWith(prefix)
    ? t("Cached IPSW is invalid; choose the file again. {error}", {
        error: nativeMessage(detail.slice(prefix.length)),
      })
    : nativeMessage(detail);
}

export async function chooseFirmware(
  onSelected: (filename: string) => void,
): Promise<FirmwareInfo | null> {
  if (!backendAvailable()) return Promise.reject("Open the desktop installer to select firmware.");
  const channel = createChannel<string>();
  channel.onmessage = onSelected;
  try {
    return await invoke<FirmwareInfo | null>("choose_firmware", {
      title: t("Choose Apple firmware"),
      filter: t("Apple firmware"),
      onSelected: channel,
    });
  } finally {
    // Channel notifications can arrive after the command result.
    channel.onmessage = () => {};
  }
}

export async function cachedFirmware(): Promise<FirmwareInfo | null> {
  if (!backendAvailable()) return null;
  return invoke<FirmwareInfo | null>("cached_firmware");
}
