import ipodClassic from "../assets/iPodClassic.png";
import { t } from "../lib/i18n.ts";
import type { ThemeChoice } from "../lib/themes";

const album = "/solar-flare.webp";
const rows = [
  [
    t("Music"),
    "M9 18V6l12-3v12M9 9l12-3M9 18a3.5 2.5 0 1 1-7 0 3.5 2.5 0 1 1 7 0M21 15a3.5 2.5 0 1 1-7 0 3.5 2.5 0 1 1 7 0",
  ],
  [t("Audiobooks"), "M12 6Q7 3 2 5v14q5-2 10 1 5-3 10-1V5q-5-2-10 1v14"],
  [
    t("Podcasts"),
    "M10 15q2-2 4 0l-1 6h-2ZM8 14a6 6 0 1 1 8 0m-11 3a10 10 0 1 1 14 0M11 10a1 1 0 1 1 2 0 1 1 0 1 1-2 0",
  ],
  [t("Playlists"), "M3 5h17M3 10h9M3 15h6M16 18V9l5-1M16 18a3 2 0 1 1-6 0 3 2 0 1 1 6 0"],
  [t("Now Playing"), "M3 15v-3a9 9 0 0 1 18 0v3M3 13h4v7H5q-2 0-2-2Zm18 0h-4v7h2q2 0 2-2Z"],
  ["Cover Flow", "M3 7h13v14H3ZM6 4h13v14M9 1h13v14"],
  [
    t("Shuffle Songs"),
    "M3 6h3c6 0 6 12 12 12h3M3 18h3q2 0 4-3m4-6q2-3 4-3h3M18 3l3 3-3 3m0 6 3 3-3 3",
  ],
  [t("Queue"), "M3 4h18M3 10h18M3 16h12M3 21h12m3-4 4 2-4 2Z"],
];

export function ThemePreview({ choice, menus }: { choice: ThemeChoice; menus: boolean }) {
  const { preset, artwork, options } = choice;
  const light = menus ? options.menuLight : options.playerLight;
  const bg = light ? options.light : options.dark;
  const accent = light ? options.day : options.night;
  const ink = light ? "#121315" : "#fff";
  const scenery = artwork?.preview ?? preset.image;
  const { fill, compact, poster, blur } = options;
  const rowHeight = compact ? 26 : 29;
  const size = poster ? 46 : 119;
  const y = poster ? 140 : 50;
  const veil = poster ? 0.04 : 0.63;
  return (
    <div className="theme-preview" aria-hidden="true">
      <div className="relative aspect-square h-full shrink-0 drop-shadow-md">
        <img className="absolute inset-0 size-full" src={ipodClassic} alt="" draggable={false} />
        <svg
          className="absolute top-[6.25%] left-[26.56%] w-[46.875%] rounded-xs tabular-nums"
          viewBox="0 0 320 240"
          fill={ink}
          aria-hidden="true"
        >
          <rect width="320" height="240" fill={bg} />
          {!menus && (scenery || blur) && (
            <>
              <linearGradient id="player-veil" x2="0" y2="1">
                <stop stopColor={bg} stopOpacity="0.45" />
                <stop offset="0.25" stopColor={bg} stopOpacity={veil} />
                <stop offset="0.46" stopColor={bg} stopOpacity={veil} />
                <stop offset="0.79" stopColor={bg} stopOpacity="0.82" />
                <stop offset="1" stopColor={bg} stopOpacity="0.95" />
              </linearGradient>
              <image
                href={scenery ?? album}
                x={blur ? -40 : 0}
                y={blur ? -30 : 0}
                width={blur ? 400 : 320}
                height={blur ? 300 : 240}
                style={blur ? { filter: "blur(15px)" } : undefined}
              />
              <rect width="320" height="240" fill="url(#player-veil)" />
            </>
          )}
          <path d="M17 9v13l11-6.5Z" />
          <text x="160" y="20" fontSize="14" fontWeight="600" textAnchor="middle">
            9:41
          </text>
          <rect x="278" y="10" width="22" height="11" rx="3" stroke={ink} fill="none" />
          <rect x="280" y="12" width="14" height="7" rx="1" />
          <rect x="302" y="13" width="2" height="5" rx="1" />
          {menus ? (
            <g transform="translate(12 30)" fontSize={compact ? 15 : 16} fontWeight="530">
              <rect width="296" height={rowHeight} rx="8" fill={accent} opacity={fill ? 1 : 0.19} />
              {rows.map(([title, path], index) => {
                if (!compact && index === 7) return null;
                const selected = index === 0 && fill;
                return (
                  <g key={title} transform={`translate(11 ${rowHeight * (index + 0.5)})`}>
                    <path
                      d={path}
                      transform="translate(0 -8) scale(.67)"
                      fill="none"
                      stroke={selected ? bg : accent}
                      strokeWidth="1.85"
                      strokeLinecap="round"
                      strokeLinejoin="round"
                    />
                    <text x="26" y="5" fill={selected ? bg : ink}>
                      {title}
                    </text>
                  </g>
                );
              })}
            </g>
          ) : (
            <g transform="translate(16 0)">
              <clipPath id="album-corners">
                <rect y={y} width={size} height={size} rx={poster ? 6 : 9} />
              </clipPath>
              <image
                href={album}
                y={y}
                width={size}
                height={size}
                clipPath="url(#album-corners)"
                preserveAspectRatio="xMidYMid slice"
              />
              <text x={size + 12} y={poster ? 159 : 106} fontSize="20" fontWeight="650">
                Slow Motion
              </text>
              <text x={size + 12} y={poster ? 180 : 128} fontSize="15" fill={accent}>
                Velvet Coast
              </text>
              <rect y="198" width="288" height="4" rx="2" opacity="0.28" />
              <rect y="198" width="110" height="4" rx="2" fill={accent} />
              <circle cx="110" cy="200" r="5" fill={accent} />
              <text y="224" fontSize="12">
                1:42
              </text>
              <text x="288" y="224" fontSize="12" textAnchor="end">
                −2:46
              </text>
            </g>
          )}
        </svg>
      </div>
    </div>
  );
}
