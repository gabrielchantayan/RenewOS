import { Button as BaseButton } from "@base-ui/react/button";
import React from "react";
import { t } from "../../lib/i18n.ts";

import { getSessionLog, subscribeToSessionLog } from "../../lib/sessionLog";

const DebugLog: React.FC = () => {
  const entries = React.useSyncExternalStore(subscribeToSessionLog, getSessionLog);
  const [open, setOpen] = React.useState(false);
  const [copyStatus, setCopyStatus] = React.useState("");
  const scrollRef = React.useRef<HTMLPreElement>(null);
  const triggerRef = React.useRef<HTMLButtonElement>(null);
  const followLogRef = React.useRef(true);
  const panelId = React.useId();
  const logText = React.useMemo(() => (open ? entries.join("\n") : ""), [open, entries]);
  const close = React.useCallback(() => {
    setOpen(false);
    triggerRef.current?.focus();
  }, []);

  React.useEffect(() => {
    if (!open) return;
    scrollRef.current?.focus();
    const onKeyDown = (event: KeyboardEvent) => {
      if (event.key === "Escape") {
        event.preventDefault();
        close();
      }
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [open, close]);

  React.useEffect(() => {
    if (open && logText && followLogRef.current && scrollRef.current) {
      scrollRef.current.scrollTop = scrollRef.current.scrollHeight;
    }
  }, [open, logText]);

  React.useEffect(() => {
    if (!copyStatus) return;
    const timeout = window.setTimeout(() => setCopyStatus(""), 2000);
    return () => window.clearTimeout(timeout);
  }, [copyStatus]);

  const copyLog = async () => {
    try {
      await navigator.clipboard.writeText(logText);
      setCopyStatus(t("Copied"));
    } catch {
      setCopyStatus(t("Select log to copy"));
    }
  };

  return (
    <React.Fragment>
      <BaseButton
        ref={triggerRef}
        aria-expanded={open}
        aria-controls={panelId}
        onClick={() => setOpen((previous) => !previous)}
        className="aqua-button log-toggle"
      >
        {t("Installation log")}{" "}
        <span aria-hidden="true" className="ml-2">
          {open ? "▴" : "▾"}
        </span>
      </BaseButton>
      <section
        id={panelId}
        aria-label={t("Installation log")}
        hidden={!open}
        className="installation-log"
      >
        <div className="installation-log-toolbar flex items-center justify-between px-3 py-1">
          <strong>{t("Installation log")}</strong>
          <BaseButton
            onClick={copyLog}
            disabled={!entries.length}
            className="aqua-button aqua-button-compact"
          >
            {copyStatus || t("Copy log")}
          </BaseButton>
        </div>
        <pre
          ref={scrollRef}
          role="log"
          aria-live="off"
          // biome-ignore lint/a11y/noNoninteractiveTabindex: Allow keyboard scrolling in the log.
          tabIndex={0}
          aria-label={t("Complete installation session log")}
          className="h-[min(23vh,15rem)] overflow-auto bg-white px-3 py-1 font-mono text-[11px] leading-4 whitespace-pre-wrap break-words text-body outline-none focus-visible:ring-2 focus-visible:ring-focus/50 focus-visible:ring-inset"
          onScroll={(event) => {
            const { scrollHeight, scrollTop, clientHeight } = event.currentTarget;
            followLogRef.current = scrollHeight - scrollTop - clientHeight < 24;
          }}
        >
          {logText || t("No events recorded yet.")}
        </pre>
        <span className="sr-only" role="status">
          {copyStatus}
        </span>
      </section>
    </React.Fragment>
  );
};

export { DebugLog };
