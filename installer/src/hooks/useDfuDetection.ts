import React from "react";
import { beginMacDfuGuard, type DfuScan, discoverDevices, watchDfu } from "../lib/deviceChecks";
import { errorDetail } from "../lib/errors";
import { nativeMessage, t } from "../lib/i18n.ts";
import { appendSessionLog } from "../lib/sessionLog";

const cues = import.meta.glob<string>("../assets/dfu/*.wav", { eager: true, import: "default" });

async function playReleaseCue(cue: HTMLAudioElement) {
  try {
    cue.currentTime = 0;
    await cue.play();
    appendSessionLog(`DFU voice cue: ${t("Let go now.")}`);
  } catch (reason) {
    appendSessionLog(`DFU voice cue unavailable: ${errorDetail(reason)}`);
  }
}

export function useDfuDetection(enabled: boolean, mode: "guide" | "retry") {
  const [scan, setScan] = React.useState<DfuScan | null>(null);
  const [error, setError] = React.useState<string | null>(null);

  React.useEffect(() => {
    if (!enabled) return;
    let active = true;
    const detect = watchDfu(mode);
    const cue = new Audio(cues[`../assets/dfu/${document.documentElement.lang}.wav`]);
    let timer: ReturnType<typeof setTimeout> | undefined;
    const poll = async () => {
      try {
        await beginMacDfuGuard();
        const found = await discoverDevices();
        if (!active) return;
        const result = detect(found);
        setScan(result);
        setError(null);
        if (result.arrived) {
          void playReleaseCue(cue);
        } else if (!result.device && !cue.paused) {
          cue.pause();
        }
      } catch (error) {
        if (!active) return;
        setScan(null);
        setError(errorDetail(error));
      }
      if (active) timer = setTimeout(poll, 500);
    };
    void poll();
    // A later enable starts from no scan, not from what the last poll saw.
    return () => {
      active = false;
      clearTimeout(timer);
      cue.pause();
      setScan(null);
      setError(null);
    };
  }, [enabled, mode]);

  const message = error ?? scan?.message ?? "Waiting for your iPod…";
  const lastMessage = React.useRef("");
  React.useEffect(() => {
    if (!enabled || lastMessage.current === message) return;
    lastMessage.current = message;
    appendSessionLog(`DFU discovery: ${message}`);
  }, [enabled, message]);

  return {
    device: scan?.device ?? null,
    connection: scan?.connection ?? null,
    message: nativeMessage(message),
    scanned: scan !== null,
    failed: error !== null,
  };
}
