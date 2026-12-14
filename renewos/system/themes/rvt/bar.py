# SPDX-License-Identifier: GPL-3.0-only
"""The selection bar's colours derived from the selection colour: a gradient as
light as the stock bar's, fitted so the iPod's 16-bit rows step evenly."""

import functools

# Brightness on the iPod's scale: 54 R + 183 G + 19 B, white 255 * 256.
WEIGHTS = (54, 183, 19)
WHITE = 255 * 256
# The stock bar's gradient runs from #09a4e1 to #0063d3.
STOCK_START = 34773
STOCK_END = 22126
# The top line is the start moved toward white by this / 255.
TOP_LINE_LIFT = 100
# The firmware fills the gradient one RGB565 row at a time. Per channel, row i
# is start - floor(i * step / 128) with step = trunc((start - end) * 128 /
# ROWS). The last row stops one step short of the end colour.
ROWS = 24
CHANNEL_BITS = (5, 6, 5)
# The fit moves each end channel by up to one RGB565 level. Both ends stay
# within this much brightness of the derived colours.
END_TOLERANCE = 1.5 * 256
# Steps above this brightness show as a band; that is one green level.
STEP_LIMIT = 2.95
STEP_PENALTY = 3
HUE_PENALTY = 2


def parse(color: str) -> tuple[int, int, int]:
    value = bytes.fromhex(color.removeprefix("#"))
    return value[0], value[1], value[2]


def hex_color(color) -> str:
    return "#" + bytes(color).hex()


def brightness(color) -> int:
    return sum(w * c for w, c in zip(WEIGHTS, color))


def mix(color, to, weight: int) -> tuple:
    """Each channel moved toward `to` by weight / 255, rounded like the
    extension's color_mix."""
    return tuple(
        (a * (255 - weight) + b * weight + 127) // 255 for a, b in zip(color, to)
    )


def at_brightness(color, target: int) -> tuple:
    """The colour's channels scaled to `target`, keeping the hue. Past the
    brightest such colour, it is mixed toward white."""
    have = brightness(color)
    if not have:
        return (min(target // 256, 255),) * 3
    peak = max(color)
    if peak * target <= 255 * have:
        return tuple(c * target // have for c in color)
    full = tuple(c * 255 // peak for c in color)
    rest = WHITE - brightness(full)
    weight = -(-(target - brightness(full)) * 255 // rest) if rest else 0
    return tuple(a + (255 - a) * weight // 255 for a in full)


def rows(start: int, end: int, channel: int) -> list[int]:
    """One channel of the gradient as the firmware draws it, expanded from
    RGB565 to 8 bits."""
    step = int((start - end) * 128 / ROWS)
    bits = CHANNEL_BITS[channel]
    out = []
    for i in range(ROWS):
        level = (start - i * step // 128) >> (8 - bits)
        out.append(level << (8 - bits) | level >> (2 * bits - 8))
    return out


def fit(start: tuple, end: tuple) -> tuple[tuple, tuple]:
    """start and end moved by up to one RGB565 level per channel so the rows'
    brightness falls in even steps, searching two channels at a time."""
    # Per channel: (ends, weighted rows, hue drift), one entry per distinct row
    # sequence, keeping the smallest drift.
    choices = []
    for channel in range(3):
        level = 1 << (8 - CHANNEL_BITS[channel])
        derived = rows(start[channel], end[channel], channel)
        options = {}
        for a in range(start[channel] - level, start[channel] + level + 1):
            for b in range(end[channel] - level, end[channel] + level + 1):
                if 0 <= a <= 255 and 0 <= b <= 255:
                    drawn = rows(a, b, channel)
                    drift = sum(((x - y) / level) ** 2 for x, y in zip(drawn, derived))
                    weighted = tuple(WEIGHTS[channel] * x for x in drawn)
                    if weighted not in options or drift < options[weighted][2]:
                        options[weighted] = ((a, b), weighted, drift / ROWS)
        choices.append(list(options.values()))
    picked = [next(option for option in choices[c] if option[2] == 0) for c in range(3)]
    first = sum(option[1][0] for option in picked)
    last = sum(option[1][-1] for option in picked)
    steps = ROWS - 1
    limit = STEP_LIMIT * 256

    def cost(light, drift):
        if (
            abs(light[0] - first) > END_TOLERANCE
            or abs(light[-1] - last) > END_TOLERANCE
        ):
            return None
        deltas = [x - y for x, y in zip(light, light[1:])]
        total = light[0] - light[-1]
        spread = (sum(d * d for d in deltas) - total * total / steps) / 65536
        over = max(max(deltas) - limit, 0) / 256
        return spread + STEP_PENALTY * over * over * ROWS + HUE_PENALTY * drift

    def total(options):
        return [sum(column) for column in zip(*(option[1] for option in options))]

    best = cost(total(picked), sum(option[2] for option in picked))
    improved = True
    while improved:
        improved = False
        for one, two in ((0, 1), (1, 2), (0, 2)):
            held = picked[3 - one - two]
            for first_option in choices[one]:
                base = [x + y for x, y in zip(held[1], first_option[1])]
                base_drift = held[2] + first_option[2]
                for second_option in choices[two]:
                    light = [x + y for x, y in zip(base, second_option[1])]
                    value = cost(light, base_drift + second_option[2])
                    if value is not None and value < best - 1e-12:
                        best, improved = value, True
                        picked = list(picked)
                        picked[one], picked[two] = first_option, second_option
    return tuple(p[0][0] for p in picked), tuple(p[0][1] for p in picked)


@functools.cache
def derive(selection: str, flat: bool = False) -> tuple[str, str, str]:
    """Start, end and top line for a selection colour. A flat bar is the
    selection colour throughout. The end is at most as bright as the
    selection colour."""
    if flat:
        return (selection,) * 3
    color = parse(selection)
    start = at_brightness(color, STOCK_START)
    end = at_brightness(color, min(STOCK_END, brightness(color)))
    start, end = fit(start, end)
    return (
        hex_color(start),
        hex_color(end),
        hex_color(mix(start, (255, 255, 255), TOP_LINE_LIFT)),
    )
