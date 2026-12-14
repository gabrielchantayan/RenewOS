# SPDX-License-Identifier: GPL-3.0-only
"""The style prefix of an appearance pack: colour roles, rendering flags, one
palette per named accent and one tint byte per catalog bitmap."""

import struct
from importlib.resources import files

import tomllib

from rvt import bar, rvtfile

ROLES = rvtfile.ROLES
TINT_ROLES = rvtfile.TINT_ROLES
ACCENTS = rvtfile.ACCENTS
# The accent palette slots are the TOML keys of the roles they replace.
ACCENT_SLOTS = rvtfile.ACCENT_SLOTS
if any(slot not in ROLES for slot in ACCENT_SLOTS):
    raise ValueError("accent slots do not name roles of rvt.h")
STYLE_BYTES = rvtfile.STYLE_BYTES
FLAGS_OFFSET = rvtfile.STYLE_FLAGS
PALETTE_OFFSET = rvtfile.STYLE_PALETTES
TINT_OFFSET = rvtfile.STYLE_TINTS

# The selection bar's roles, derived from `selection` unless a theme sets them.
BAR_ROLES = ("selection_start", "selection_end", "selection_top_line")
# Roles mixed from two others unless a theme sets them: (from, to, weight),
# each channel moved from `from` toward `to` by weight / 255. From Classic
# light's black text, dim and paragraph are Apple's row detail #6d6d6d and
# paragraph #474747. RepriseOS payload/rvx/graphics.c holds the same Classic
# light values.
MIXED_ROLES = {
    "dim": ("text", "background", 109),
    "paragraph": ("text", "background", 71),
    "fill": ("background", "text", 28),
    "separator": ("background", "text", 46),
}
# accent_wash is the background moved toward accent_fill by this / 255. A
# dark background takes the larger weight.
WASH = "accent_wash"
WASH_WEIGHT = {"light": 40, "dark": 64}
DERIVED_ROLES = (*BAR_ROLES, *MIXED_ROLES, WASH)
# The roles each derived role is computed from.
SOURCES = {
    **{role: ("selection",) for role in BAR_ROLES},
    **{role: (first, second) for role, (first, second, _) in MIXED_ROLES.items()},
    WASH: ("background", "accent_fill"),
}
if any(role not in ROLES for role in DERIVED_ROLES):
    raise ValueError("the derived roles are not roles of rvt.h")
if any(role not in ACCENT_SLOTS for role in (*BAR_ROLES, WASH)):
    raise ValueError("the accent-following derived roles are not accent slots of rvt.h")

# The accent that follows each appearance's text colour. Themes cannot set it;
# classic.toml gives it the bar roles only.
MONO = "mono"
if MONO not in ACCENTS:
    raise ValueError("rvt.h has no mono accent")

ALL_FLAGS = sum(rvtfile.FLAGS.values())
# The lowest contrast of a text and background pair that passes.
CONTRAST_MINIMUM = 4.5


def mixed(first: str, second: str, weight: int) -> str:
    """first moved toward second by weight / 255, rounded like the iPod."""
    return bar.hex_color(bar.mix(bar.parse(first), bar.parse(second), weight))


def derive_roles(colors: dict, flat: bool = False) -> dict:
    """Every derived role from the base roles in colors."""
    out = dict(zip(BAR_ROLES, bar.derive(colors["selection"], flat)))
    for role, (first, second, weight) in MIXED_ROLES.items():
        out[role] = mixed(colors[first], colors[second], weight)
    background = colors["background"]
    # Dark as the iPod reads it: brightness below 128 of 255.
    dark = bar.brightness(bar.parse(background)) < 128 * 256
    out[WASH] = mixed(
        background, colors["accent_fill"], WASH_WEIGHT["dark" if dark else "light"]
    )
    return out


def with_derived(colors: dict, flat: bool = False, keep=()) -> dict:
    """colors with every derived role filled in, except the roles in `keep`."""
    derived = derive_roles(colors, flat)
    return colors | {role: value for role, value in derived.items() if role not in keep}


def palette_with_derived(
    palette: dict, colors: dict, flat: bool = False, keep=()
) -> dict:
    """An accent palette with its derived slots filled in, except the slots in
    `keep`. The derivation reads the palette laid over the appearance's
    colours."""
    resolved = with_derived(colors | palette, flat, keep)
    return {slot: resolved[slot] for slot in ACCENT_SLOTS}


def kept(fixed, before: dict, after: dict, flat: bool = False) -> set:
    """The roles of `fixed` that keep their value: the base roles, and each
    derived role whose sources have the same colour in `after` as in `before`.
    flat_selection derives the bar roles."""
    return {
        role
        for role in fixed
        if role not in DERIVED_ROLES
        or not (flat and role in BAR_ROLES)
        and all(after[source] == before[source] for source in SOURCES[role])
    }


def load_classic() -> tuple[dict, dict]:
    """The Classic colours and built-in accents of rvt/data/classic.toml, per
    appearance. The colours include every derived role. Each accent holds the
    slots the file sets."""
    document = tomllib.loads((files("rvt") / "data" / "classic.toml").read_text())
    colors, accents = {}, {}
    for appearance in rvtfile.APPEARANCES:
        table = document[appearance]
        base = table["colors"]
        if set(base) | set(DERIVED_ROLES) != set(ROLES) or set(base) & set(
            DERIVED_ROLES
        ):
            raise ValueError(
                f"classic.toml {appearance}.colors must set the base roles"
            )
        colors[appearance] = with_derived(
            {role: base[role] for role in ROLES if role in base}
        )
        accents[appearance] = table["accents"]
        if list(accents[appearance]) != list(ACCENTS):
            raise ValueError(f"classic.toml {appearance}.accents must list {ACCENTS}")
        for name, slots in accents[appearance].items():
            if name == MONO:
                if set(slots) != set(BAR_ROLES):
                    raise ValueError(f"classic.toml {appearance}.accents.{name}")
            elif not {"accent_fill", "accent_text"} <= set(slots) <= set(ACCENT_SLOTS):
                raise ValueError(f"classic.toml {appearance}.accents.{name}")
    return colors, accents


# Classic light and dark with their derived roles, and the built-in accents.
COLOR_DEFAULTS, ACCENT_BUILTIN = load_classic()


def rgb(color):
    return bytes.fromhex(color.removeprefix("#"))


def accent_builtin(name: str, appearance: str) -> tuple[str, str]:
    """Built-in fill and text of an accent for one appearance."""
    builtin = ACCENT_BUILTIN[appearance][name]
    return builtin["accent_fill"], builtin["accent_text"]


def accent_palette(name: str, appearance: str, colors: dict[str, str]) -> dict:
    """The slots an accent sets before derivation. accent_fill and selection
    take the built-in fill, accent_text and icon_tint the built-in text,
    on_accent the appearance's own. Mono takes text for all four and
    background for on_accent. Slots the accent sets in classic.toml replace
    these."""
    builtin = ACCENT_BUILTIN[appearance][name]
    slots = ("accent_fill", "accent_text", "selection", "on_accent", "icon_tint")
    if name == MONO:
        text = colors["text"]
        values = (text, text, text, colors["background"], text)
    else:
        fill, text = builtin["accent_fill"], builtin["accent_text"]
        values = (fill, text, fill, colors["on_accent"], text)
    return dict(zip(slots, values)) | builtin


def contrast(first: str, second: str) -> float:
    """WCAG contrast ratio of two #rrggbb colours."""

    def luminance(color):
        linear = [
            v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4
            for v in (c / 255 for c in rgb(color))
        ]
        return sum(v * w for v, w in zip(linear, (0.2126, 0.7152, 0.0722)))

    low, high = sorted((luminance(first), luminance(second)))
    return (high + 0.05) / (low + 0.05)


CONTRAST_PAIRS = (
    ("text", "background"),
    ("accent_text", "background"),
    ("on_accent", "selection"),
    ("on_accent", "accent_fill"),
)


# The accent entry of the theme's own colours, as Settings names it.
THEME_DEFAULT = "Theme Default"


def contrast_report(colors: dict, palettes: dict) -> list[dict]:
    """Contrast of each text/background pair for Theme Default and every accent."""
    report = []
    for name, palette in [(THEME_DEFAULT, {}), *palettes.items()]:
        resolved = colors | palette
        for foreground, background in CONTRAST_PAIRS:
            ratio = contrast(resolved[foreground], resolved[background])
            report.append(
                {
                    "accent": name,
                    "foreground": foreground,
                    "background": background,
                    "ratio": round(ratio, 3),
                    "passes": ratio >= CONTRAST_MINIMUM,
                }
            )
    return report


COVERAGES = ("alpha", "darkness", "solid")
COVERAGE_BITS = {
    "alpha": 0,
    "darkness": rvtfile.TINT_DARKNESS,
    "solid": rvtfile.TINT_SOLID,
}


def tint_byte(role: str, coverage: str = "alpha") -> int:
    return rvtfile.TINT_ROLE + TINT_ROLES.index(role) | COVERAGE_BITS[coverage]


def encode(colors: dict, flags: int, palettes: dict, tinted: dict) -> bytes:
    """The style prefix. tinted maps a catalog index to a tint role or a
    (role, coverage) pair."""
    if flags & ~ALL_FLAGS:
        raise ValueError(f"unknown rendering flags {flags:#x}")
    tints = bytearray(rvtfile.CATALOG_MAX)
    for index, tint in tinted.items():
        if not 0 <= index < rvtfile.CATALOG_MAX:
            raise ValueError(
                f"tinted catalog index {index} exceeds {rvtfile.CATALOG_MAX}"
            )
        role, coverage = tint if isinstance(tint, tuple) else (tint, "alpha")
        tints[index] = tint_byte(role, coverage)
    return (
        b"".join(rgb(colors[role]) + b"\xff" for role in ROLES)
        + struct.pack("<I", flags)
        + b"".join(
            rgb(palettes[name][slot]) + b"\xff"
            for name in ACCENTS
            for slot in ACCENT_SLOTS
        )
        + bytes(tints)
    )


def decode(data: bytes) -> dict:
    """Colours, flags, accent palettes and tinted bitmaps of a prefix."""
    if len(data) != STYLE_BYTES:
        raise ValueError(f"style prefix must be {STYLE_BYTES} bytes")
    if any(data[i] != 255 for i in range(3, TINT_OFFSET, 4) if i != FLAGS_OFFSET + 3):
        raise ValueError("style colours must be opaque")
    flags = struct.unpack_from("<I", data, FLAGS_OFFSET)[0]
    if flags & ~ALL_FLAGS:
        raise ValueError(f"unknown rendering flags {flags:#x}")
    at = PALETTE_OFFSET
    palettes = {}
    for name in ACCENTS:
        palettes[name] = {}
        for slot in ACCENT_SLOTS:
            palettes[name][slot] = "#" + data[at : at + 3].hex()
            at += 4
    tinted = {}
    for index, value in enumerate(data[TINT_OFFSET:]):
        if value == rvtfile.TINT_NONE:
            continue
        bits = value & (rvtfile.TINT_DARKNESS | rvtfile.TINT_SOLID)
        value &= ~bits
        coverage = next((c for c, b in COVERAGE_BITS.items() if b == bits), None)
        if coverage is None:
            raise ValueError(f"tint byte of bitmap {index} names two coverages")
        if rvtfile.TINT_ROLE <= value < rvtfile.TINT_ROLE + len(TINT_ROLES):
            tinted[index] = (TINT_ROLES[value - rvtfile.TINT_ROLE], coverage)
        else:
            raise ValueError(f"unknown tint byte {value} for bitmap {index}")
    return {
        "colors": {
            role: "#" + data[i * 4 : i * 4 + 3].hex() for i, role in enumerate(ROLES)
        },
        "rendering": flags,
        "accents": palettes,
        "tinted": tinted,
    }
