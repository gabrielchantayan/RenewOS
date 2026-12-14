import { useId } from "react";
import carton from "../../../renewos.svg";

export function InstallerArtwork({ className }: { className?: string }) {
  return <img src={carton} alt="" draggable={false} className={className} />;
}

type ToolName =
  | "install"
  | "update"
  | "themes"
  | "extensions"
  | "repair"
  | "uninstall"
  | "diagnostics"
  | "about";

function toolGlyph(name: ToolName, id: string) {
  const fill = `url(#${id})`;
  switch (name) {
    case "install":
      return (
        <g>
          <defs>
            <linearGradient id={id} x2="0" y2="1">
              <stop stopColor="#d6ff87" />
              <stop offset=".46" stopColor="#73d334" />
              <stop offset="1" stopColor="#228613" />
            </linearGradient>
          </defs>
          <path d="M2 14.5h16v4H2Z" fill="#969da6" stroke="#505661" />
          <path d="M3 15.5h14" stroke="#fff" />
          <path d="M4 17h8" stroke="#363941" />
          <circle cx="16" cy="17" r=".8" fill="#c2ff5b" />
          <path d="M7 1.5h6v6h4.5L10 15 2.5 7.5H7Z" fill={fill} stroke="#357419" />
          <path d="M8 7V2.5h4M5 8.5h3" fill="none" stroke="#f0ffca" />
        </g>
      );
    case "update":
      return (
        <g>
          <defs>
            <linearGradient id={id} x2="0" y2="1">
              <stop stopColor="#aef4ff" />
              <stop offset=".5" stopColor="#34a5f2" />
              <stop offset="1" stopColor="#1656c0" />
            </linearGradient>
          </defs>
          <path
            d="M1.5 9a8.6 8.6 0 0 1 14.8-5L18.5 2v7h-7l2.4-2.5A5.3 5.3 0 0 0 5 9Zm17 2a8.6 8.6 0 0 1-14.8 5l-2.2 2v-7h7l-2.4 2.5A5.3 5.3 0 0 0 15 11Z"
            fill={fill}
            stroke="#1a5895"
          />
          <path d="M3 7.5a7.5 7.5 0 0 1 13-2M2.5 15v-3h4m10 0h1" fill="none" stroke="#eafcff" />
        </g>
      );
    case "themes":
      return (
        <g>
          <defs>
            <linearGradient id={id} x2=".3" y2="1">
              <stop stopColor="#fffde9" />
              <stop offset=".62" stopColor="#ffdf9b" />
              <stop offset="1" stopColor="#bd7d3d" />
            </linearGradient>
          </defs>
          <path
            d="M17.8 8C17 2 10 0 5 3S-.3 13.5 5 17c4 2.6 9.5 1.5 8.2-1.6-1.7-4.1 5.3-2.2 4.6-7.4ZM12 8a1.5 1.5 0 1 1-3 0 1.5 1.5 0 0 1 3 0Z"
            fillRule="evenodd"
            fill={fill}
            stroke="#956331"
          />
          <g strokeWidth=".65">
            <circle cx="10" cy="4" r="1.6" fill="#ffbb14" stroke="#c27a00" />
            <circle cx="5.4" cy="6.3" r="1.8" fill="#fd3933" stroke="#a91512" />
            <circle cx="4.4" cy="11.3" r="1.8" fill="#6bc332" stroke="#37842c" />
            <circle cx="8.3" cy="15" r="1.8" fill="#2782ea" stroke="#124698" />
          </g>
          <path
            d="M11 12 18 1q1.8-.8 1 1.4L13 13Z"
            fill="#ad5220"
            stroke="#6c371c"
            strokeWidth=".8"
          />
          <path d="m13.5 9-2.2 3.4" stroke="#d7e3f2" strokeWidth="2.2" />
          <path d="M12.5 12c-.3 3-2.6 2-3.8 3.1.3-3.2 1.4-4.5 3.8-3.1Z" fill="#343547" />
        </g>
      );
    case "extensions":
      return (
        <g>
          <defs>
            <linearGradient id={id} x1=".2" x2=".6" y2="1">
              <stop stopColor="#f2d7ff" />
              <stop offset=".45" stopColor="#b58bf4" />
              <stop offset="1" stopColor="#6340b7" />
            </linearGradient>
          </defs>
          <path
            d="M2 5.5h4.5C4-1 14-1 11.5 5.5H15V10c5.5-2.8 5.5 6 0 3.7v4.8h-5C13 13 4 13 6.5 18.5H2V14c5 2 5-6 0-4Z"
            fill={fill}
            stroke="#583487"
          />
          <path
            d="M3 8V6.5h4.5M7.1 4a1.8 1.8 0 0 1 3.5-.7M11 6.5h3V9"
            fill="none"
            stroke="#fff"
            strokeOpacity=".85"
          />
        </g>
      );
    case "repair":
      return (
        <g>
          <defs>
            <linearGradient id={id} x1=".28" y1=".28" x2=".72" y2=".72">
              <stop stopColor="#7f8fa0" />
              <stop offset=".27" stopColor="#f7fcff" />
              <stop offset=".5" stopColor="#c4d2e0" />
              <stop offset=".73" stopColor="#8190a0" />
              <stop offset="1" stopColor="#ecf5ff" />
            </linearGradient>
          </defs>
          <path
            d="M15.5 1.5 12 5l.6 2.4L15 8l3.5-3.5a5.4 5.4 0 0 1-6.8 6.8l-6.3 6.5a2.4 2.4 0 0 1-3.3-3.4l6.6-6.2a5.4 5.4 0 0 1 6.8-6.7Z"
            fill={fill}
            stroke="#495969"
          />
          <path d="M9.8 6.7Q9.5 3 13 2.6M3 15l6-5.6" fill="none" stroke="#fff" />
          <circle cx="4.1" cy="15.9" r="1.1" fill="#3c4b5c" />
        </g>
      );
    case "uninstall":
      return (
        <g>
          <defs>
            <linearGradient id={id} x2="0" y2="1">
              <stop stopColor="#fff19a" />
              <stop offset=".5" stopColor="#ffad36" />
              <stop offset="1" stopColor="#e16615" />
            </linearGradient>
          </defs>
          <path
            d="M1.5 2.5 4 5A8.2 8.2 0 1 1 3 14l3-1.5A5 5 0 1 0 6.4 7.4L9 10H1.5Z"
            fill={fill}
            stroke="#a45413"
          />
          <path d="M5 5.5a7.2 7.2 0 0 1 12 3M2.5 5v4H6" fill="none" stroke="#fff8c5" />
          <path
            d="M10.5 7.5v3l2 1.5"
            fill="none"
            stroke="#7c491e"
            strokeWidth="1.5"
            strokeLinecap="round"
          />
        </g>
      );
    case "diagnostics":
      return (
        <g>
          <defs>
            <linearGradient id={id} x2="0" y2="1">
              <stop stopColor="#567079" />
              <stop offset=".45" stopColor="#223b44" />
              <stop offset="1" stopColor="#06141b" />
            </linearGradient>
          </defs>
          <path d="M8 14h4l1 3 2 1H5l2-1Z" fill="#abb4bf" stroke="#606b77" />
          <rect x=".8" y="2" width="18.4" height="13.5" rx="1.6" fill="#d9dfe5" stroke="#495462" />
          <rect x="2" y="3.3" width="16" height="10.5" rx=".7" fill={fill} />
          <path
            d="M6 4v9m4-9v9m4-9v9M3 6h14M3 11h14"
            stroke="#9bd3be"
            strokeOpacity=".3"
            strokeWidth=".6"
          />
          <path
            d="M2.5 9h4L8 5l2.5 7L13 7l1 2h3.5"
            fill="none"
            stroke="#78ff8e"
            strokeWidth="1.5"
          />
        </g>
      );
    case "about":
      return (
        <g>
          <defs>
            <radialGradient id={id} cx=".5" cy=".84" r=".8">
              <stop stopColor="#63e5ff" />
              <stop offset=".58" stopColor="#1781ed" />
              <stop offset="1" stopColor="#134eb8" />
            </radialGradient>
          </defs>
          <circle cx="10" cy="10" r="8.7" fill={fill} stroke="#15468b" />
          <ellipse cx="10" cy="6" rx="6.3" ry="3.8" fill="#fff" opacity=".37" />
          <circle cx="10" cy="5.9" r="1.55" fill="#fff" />
          <path d="M7.5 8.5h4v6h1.4V16H7.4v-1.5h1.4V10H7.5Z" fill="#fff" />
        </g>
      );
  }
}

export function ToolIcon({ name, className }: { name: ToolName; className?: string }) {
  const id = useId();
  return (
    <svg
      aria-hidden="true"
      className={className}
      width="20"
      height="20"
      viewBox="0 0 20 20"
      strokeLinejoin="round"
    >
      {toolGlyph(name, id)}
    </svg>
  );
}
