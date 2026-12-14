# SPDX-License-Identifier: GPL-3.0-only
"""Index RenewOS's English UI keys without embedding multilingual pools in ARM code."""

import json
import sys
from pathlib import Path

import tomllib
from translations import Catalog


def quote(text):
    return json.dumps(text, ensure_ascii=False)


def generate(host):
    ui = Path(__file__).resolve().parent
    stock = tomllib.loads((ui / "native_strings.toml").read_text(encoding="utf-8"))
    catalog = Catalog(ui.parent / "hal/renewos/translations")
    # The simulator has no firmware text service. Give it the same catalogs and fallback
    # order as the device. Apple resources stay on the iPod.
    extras = {
        text: index if host else f"RV_TEXT({key})"
        for index, (key, text) in enumerate(catalog.english.items())
    }
    if len(extras) != len(catalog.keys) or extras.keys() & stock.keys():
        raise ValueError("A UI label cannot name two translations")
    if host:
        print("static const struct host_locale {")
        print(f"    const char *tag; const char *text[{len(extras)}];")
        print("} locales[] = {")
        for tag in catalog.tags:
            print("    {", quote(tag), ", {")
            for key in catalog.keys:
                print(
                    "        "
                    + quote(catalog.lookup(tag, key, catalog.english[key]))
                    + ","
                )
            print("    }},")
        print("};")
    print("static const struct label labels[] = {")
    for text in sorted(stock.keys() | extras.keys()):
        if text in stock:
            resource, armenian, vietnamese = stock[text]
            if not armenian or not vietnamese:
                raise ValueError(f"Missing native label for {text!r}")
            print(
                f"    {{{quote(text)}, {resource:#x}, &(const struct native_text)"
                f"{{{quote(armenian)}, {quote(vietnamese)}}}}},"
            )
        else:
            print(f"    {{{quote(text)}, {extras[text]}, NULL}},")
    print("};")


if __name__ == "__main__":
    generate("--host" in sys.argv)
