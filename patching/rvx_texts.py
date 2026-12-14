# SPDX-License-Identifier: GPL-3.0-only
"""The RVX runtime's texts, payload/rvx/translations/<tag>.toml, with the
[stock] words first (rvx-sdk/translations.py): translations.h with the
runtime's RV_TEXT_<key> ids, rvx-sdk/rv_text.h with the stock ids every
extension builds against, and one pool per language for the asset trailer."""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "rvx-sdk"))
import translations

SDK = Path(__file__).resolve().parents[1] / "rvx-sdk"
NAME = "RenewOS"  # id 1 of the runtime's pools


def catalog(source):
    """The runtime's texts under `source`, the payload folder."""
    return translations.Catalog(
        source / "rvx" / translations.FOLDER, NAME, "", core=True
    )


def write(directory, texts, sdk=SDK):
    """Writes translations.h into `directory` and rv_text.h into the SDK when
    either changed: the SDK ships the stock ids, so a change there is an SDK
    change."""
    for out, text in (
        (Path(directory) / "translations.h", texts.header(symbol=False)),
        (Path(sdk) / "rv_text.h", translations.stock_header(texts)),
    ):
        if not out.exists() or out.read_text() != text:
            out.write_text(text)
