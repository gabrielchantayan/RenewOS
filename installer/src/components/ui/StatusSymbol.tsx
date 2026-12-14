import { useContext, useId } from "react";
import { SystemSymbolContext } from "../../lib/systemAppearance";
import "./AquaControls.css";

const symbols = {
  information: {
    edge: "#164990",
    body: "#1686ed",
    light: "#93edff",
    mark: "M39 20a4.5 4.5 0 1 0 .01 0M32 33h11v22h5v3H32v-3h4V36h-4Z",
  },
  success: {
    edge: "#26631e",
    body: "#40ae26",
    light: "#c4ff84",
    mark: "M20 40l5-5 10 10 21-23 5 5-26 29Z",
  },
  warning: {
    edge: "#b67907",
    body: "#ffbf19",
    light: "#fff784",
    mark: "M35 31q0-6 5-6t5 6l-2 17h-6ZM40 54a4.5 4.5 0 1 0 .01 0",
  },
};

interface StatusSymbolProps {
  tone: keyof typeof symbols;
}

export function StatusSymbol({ tone }: StatusSymbolProps) {
  const image = useContext(SystemSymbolContext)[tone];
  const id = useId();
  const { edge, body, light, mark } = symbols[tone];
  const warning = tone === "warning";

  return (
    <svg className="aqua-symbol" viewBox="0 0 80 80" aria-hidden="true">
      <defs>
        <radialGradient id={`${id}-glass`} cx="50%" cy="79%" r="72%">
          <stop stopColor={light} />
          <stop offset=".56" stopColor={body} />
          <stop offset="1" stopColor={edge} />
        </radialGradient>
        <linearGradient id={`${id}-shine`} x2="0" y2="1">
          <stop stopColor="white" stopOpacity=".92" />
          <stop offset="1" stopColor="white" stopOpacity=".08" />
        </linearGradient>
        <mask id={id} style={{ maskType: image ? "alpha" : "luminance" }}>
          {image ? (
            <image href={image} width="80" height="80" />
          ) : (
            <>
              {warning ? (
                <path fill="white" d="M34 10q6-10 12 0l31 54q5 9-6 9H9q-11 0-6-9Z" />
              ) : (
                <circle fill="white" cx="40" cy="40" r="36" />
              )}
              <path fill="black" d={mark} />
            </>
          )}
        </mask>
      </defs>
      {warning ? (
        <path d="M34 23h12l8 43H26Z" fill="#312009" />
      ) : (
        <circle cx="40" cy="40" r="26" fill="white" />
      )}
      <g mask={`url(#${id})`}>
        <rect width="80" height="80" fill={`url(#${id}-glass)`} />
        <path
          fill={`url(#${id}-shine)`}
          d={warning ? "M35 15q5-10 10 0l15 27q-22 7-40 0Z" : "M11 31a29 24 0 0 1 58 0q-29 17-58 0"}
        />
      </g>
    </svg>
  );
}
