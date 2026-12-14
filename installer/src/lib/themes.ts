import { t } from "./i18n.ts";
import catalog from "./themeCatalog.json" with { type: "json" };

export const landscapes = catalog.filter((preset) => preset.image);
export const originals = catalog.filter((preset) => !preset.image);

type Preset = (typeof catalog)[number];

export interface ThemeChoice {
  preset: Preset;
  artwork?: { preview: string; pixels: number[] };
  options: Omit<Preset, "id" | "image"> & {
    playerLight: boolean;
    menuLight: boolean;
    poster: boolean;
    blur: boolean;
    fill: boolean;
    compact: boolean;
  };
}

// Only localize the preset's display name. A custom name belongs to the user.
const presetLabels: Record<string, string> = {
  "Blossom Sky": t("Blossom Sky"),
  Highlands: t("Highlands"),
  Icefall: t("Icefall"),
  Nocturne: t("Nocturne"),
  Parasol: t("Parasol"),
  "The Alps": t("The Alps"),
  Current: t("Current"),
  Horizon: t("Horizon"),
  Poppy: t("Poppy"),
  "Solar Flare": t("Solar Flare"),
  Nova: t("Nova"),
  Genesis: t("Genesis"),
  Gravity: t("Gravity"),
  Original: t("Original"),
  Ocean: t("Ocean"),
  Paper: t("Paper"),
  Dusk: t("Dusk"),
  Blossom: t("Blossom"),
  Grove: t("Grove"),
  Glacier: t("Glacier"),
  Ember: t("Ember"),
  Lagoon: t("Lagoon"),
};

export function themeName({ options, preset }: ThemeChoice) {
  return options.name || presetLabels[preset.name] || preset.name;
}

export function presetChoice(preset: Preset): ThemeChoice {
  const { id, image, ...palette } = preset;
  return {
    preset,
    options: {
      ...palette,
      name: "",
      playerLight: false,
      menuLight: false,
      poster: !!image,
      blur: false,
      fill: !!image,
      compact: false,
    },
  };
}

export function withArtwork(choice: ThemeChoice, artwork?: ThemeChoice["artwork"]): ThemeChoice {
  const { preset, options } = choice;
  return {
    preset,
    artwork,
    options: {
      ...options,
      blur: false,
      playerLight: artwork || preset.image ? options.playerLight : options.menuLight,
    },
  };
}

// Only the fixed-size crop goes to the installer, never the source, path or preview URL.
export function installTheme({ preset, options, artwork }: ThemeChoice) {
  return { base: preset.id, ...options, ...(artwork && { pixels: artwork.pixels }) };
}

export const darkAccents = {
  "#ffffff": "White",
  "#ffc17a": "Apricot",
  "#ff978d": "Coral",
  "#f39fc7": "Rose",
  "#d0aeff": "Lilac",
  "#90d9ff": "Sky",
  "#81f5ca": "Mint",
  "#d3ed79": "Lime",
};
export const lightAccents = {
  "#101010": "Ink",
  "#763408": "Copper",
  "#982f17": "Brick",
  "#8c184a": "Berry",
  "#532389": "Violet",
  "#0b447d": "Ocean",
  "#094c40": "Pine",
  "#355416": "Moss",
};

const colorNames: Record<string, string> = { ...darkAccents, ...lightAccents };
for (const preset of catalog) {
  colorNames[preset.night] = preset.nightName;
  colorNames[preset.day] = preset.dayName;
}
const hues = [
  "Red",
  "Orange",
  "Yellow",
  "Lime",
  "Green",
  "Mint",
  "Cyan",
  "Azure",
  "Blue",
  "Violet",
  "Magenta",
  "Rose",
];

export function colorName(color: string) {
  if (colorNames[color]) return colorNames[color];
  const rgb = Number.parseInt(color.slice(1), 16);
  const r = rgb >> 16;
  const g = (rgb >> 8) & 255;
  const b = rgb & 255;
  const max = Math.max(r, g, b);
  const min = Math.min(r, g, b);
  const range = max - min;
  if (range < 15) {
    if (max < 40) return "Black";
    if (max < 100) return "Charcoal";
    if (max > 235) return "White";
    return max > 175 ? "Silver" : "Gray";
  }
  const hue = max === r ? (g - b) / range : max === g ? 2 + (b - r) / range : 4 + (r - g) / range;
  const shade = max + min < 180 ? "Deep " : max + min > 355 ? "Pale " : "";
  return shade + hues[(Math.round(hue * 2) + 12) % 12];
}

// The short English color names are part of the theme payload, not just labels.
const colorLabels: Record<string, string> = {
  Apricot: t("Apricot"),
  Aqua: t("Aqua"),
  Azure: t("Azure"),
  Berry: t("Berry"),
  Black: t("Black"),
  Blue: t("Blue"),
  Blush: t("Blush"),
  Breeze: t("Breeze"),
  Brick: t("Brick"),
  Charcoal: t("Charcoal"),
  Chestnut: t("Chestnut"),
  Citron: t("Citron"),
  Cobalt: t("Cobalt"),
  Copper: t("Copper"),
  Coral: t("Coral"),
  Cyan: t("Cyan"),
  Emerald: t("Emerald"),
  Fern: t("Fern"),
  Fir: t("Fir"),
  Forest: t("Forest"),
  Frost: t("Frost"),
  Glacier: t("Glacier"),
  Gold: t("Gold"),
  Grape: t("Grape"),
  Gray: t("Gray"),
  Green: t("Green"),
  Honey: t("Honey"),
  "Ice Blue": t("Ice Blue"),
  Ink: t("Ink"),
  Iris: t("Iris"),
  Juniper: t("Juniper"),
  Lavender: t("Lavender"),
  Lilac: t("Lilac"),
  Lime: t("Lime"),
  Magenta: t("Magenta"),
  Marine: t("Marine"),
  Midnight: t("Midnight"),
  Mint: t("Mint"),
  Mist: t("Mist"),
  Moss: t("Moss"),
  Mulberry: t("Mulberry"),
  Navy: t("Navy"),
  Ocean: t("Ocean"),
  Olive: t("Olive"),
  Orange: t("Orange"),
  Paprika: t("Paprika"),
  Peach: t("Peach"),
  Pear: t("Pear"),
  Petal: t("Petal"),
  Pine: t("Pine"),
  Pink: t("Pink"),
  Pistachio: t("Pistachio"),
  Plum: t("Plum"),
  Red: t("Red"),
  Rose: t("Rose"),
  Ruby: t("Ruby"),
  Rust: t("Rust"),
  Salmon: t("Salmon"),
  Sapphire: t("Sapphire"),
  Seafoam: t("Seafoam"),
  Sienna: t("Sienna"),
  Silver: t("Silver"),
  Sky: t("Sky"),
  Slate: t("Slate"),
  Spring: t("Spring"),
  Spruce: t("Spruce"),
  Teal: t("Teal"),
  Turquoise: t("Turquoise"),
  Umber: t("Umber"),
  Violet: t("Violet"),
  Walnut: t("Walnut"),
  Wheat: t("Wheat"),
  White: t("White"),
  Wine: t("Wine"),
  Yellow: t("Yellow"),
};

export function colorLabel(name: string) {
  if (name.startsWith("Deep ")) return t("Deep {color}", { color: colorLabels[name.slice(5)] });
  if (name.startsWith("Pale ")) return t("Pale {color}", { color: colorLabels[name.slice(5)] });
  return colorLabels[name] ?? name;
}

function rgb565(color: string) {
  const rgb = Number.parseInt(color.slice(1), 16);
  return ((rgb >> 8) & 0xf800) | ((rgb >> 5) & 0x7e0) | ((rgb >> 3) & 31);
}

// Match the player's RGB565 blends, including the tinted selection and secondary text.
function readable(background: string, accent: string, light: boolean) {
  const bg = rgb565(background);
  const fg = rgb565(accent);
  function luminance(alpha: number) {
    function channel(shift: number, mask: number) {
      const a = (bg >> shift) & mask;
      const b = (fg >> shift) & mask;
      const c = ((a * (32 - alpha) + b * alpha) >> 5) / mask;
      return Math.round(10000 * (c <= 0.04045 ? c / 12.92 : ((c + 0.055) / 1.055) ** 2.4));
    }
    return 5000000 + 2126 * channel(11, 31) + 7152 * channel(5, 63) + 722 * channel(0, 31);
  }
  return light
    ? Math.min(luminance(0), luminance(6)) >= 4.5 * Math.max(luminance(27), luminance(32))
    : Math.min(luminance(27), luminance(32)) >= 4.5 * Math.max(luminance(0), luminance(6));
}

export function themeError(options: ThemeChoice["options"]) {
  const name = options.name.trim();
  if (/\p{Cc}/u.test(name)) return t("Remove control characters from the theme name.");
  if (new TextEncoder().encode(name).length > 31)
    return t("Shorten the theme name to 31 UTF-8 bytes.");
  if (!readable(options.dark, options.night, false)) {
    return t("Dark mode needs 4.5:1 contrast. Darken the background or lighten the accent.");
  }
  if (!readable(options.light, options.day, true)) {
    return t("Light mode needs 4.5:1 contrast. Lighten the background or darken the accent.");
  }
}

export async function cropArtwork(file: File) {
  if (!["image/jpeg", "image/png", "image/webp"].includes(file.type)) {
    throw new Error("Choose a JPEG, PNG or WebP image.");
  }
  const image = new Image();
  image.src = URL.createObjectURL(file);
  try {
    await image.decode();
    const canvas = document.createElement("canvas");
    canvas.width = 320;
    canvas.height = 240;
    const ctx = canvas.getContext("2d", { alpha: false });
    if (!ctx) throw new Error("Image editing is unavailable.");
    const scale = Math.min(image.naturalWidth / 320, image.naturalHeight / 240);
    const width = 320 * scale;
    const height = 240 * scale;
    ctx.imageSmoothingQuality = "high";
    ctx.drawImage(
      image,
      (image.naturalWidth - width) / 2,
      (image.naturalHeight - height) / 2,
      width,
      height,
      0,
      0,
      320,
      240,
    );
    const { data } = ctx.getImageData(0, 0, 320, 240);
    const pixels = new Array<number>(320 * 240);
    for (let i = 0; i < pixels.length; i++) {
      const offset = i * 4;
      pixels[i] =
        ((data[offset] & 248) << 8) | ((data[offset + 1] & 252) << 3) | (data[offset + 2] >> 3);
    }
    return { preview: canvas.toDataURL(), pixels };
  } finally {
    URL.revokeObjectURL(image.src);
  }
}
