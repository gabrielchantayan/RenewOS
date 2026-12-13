# SPDX-License-Identifier: GPL-3.0-only

import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import tomllib

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "rvx-sdk"))
import manifest
import rvx
import translations

MANIFEST = """id = "probe"
name = "Probe"
description = "d"
version = "1"
author = "a"
license = "GPL-3.0-only"
repository = "https://github.com/RepriseOS/repriseos"
category = "other"
api = "{api}"

[[module]]
name = "main"
trigger = "always"
"""


class PackTests(unittest.TestCase):
    def pack(self, api):
        with tempfile.TemporaryDirectory() as directory:
            toml = Path(directory) / "probe" / "manifest.toml"
            toml.parent.mkdir()
            toml.write_text(MANIFEST.format(api=api))
            rvx.pack(
                "", Path(directory) / "probe.rvx", toml, [], manifest.OLDEST_API, None
            )

    def test_module_size_includes_zero_fill(self):
        symbols = dict(zip(rvx.SYMBOLS, (4, 8, 2 * 1024 * 1024, 0)))
        image = rvx.module_image(symbols, bytes(8), [])
        self.assertEqual(sum(rvx.MODULE.unpack_from(image)[:3]), 2 * 1024 * 1024)
        symbols["__bss_end"] += 4
        with self.assertRaisesRegex(ValueError, "limit is 2097152"):
            rvx.module_image(symbols, bytes(8), [])

    def test_refuses_a_manifest_below_the_layout_floor(self):
        for api in ("1.101", "2.11"):
            with (
                self.subTest(api),
                self.assertRaisesRegex(ValueError, 'set api = "2.12" or newer'),
            ):
                self.pack(api)

    def test_accepts_a_manifest_at_the_layout_floor(self):
        # Past the API checks the packer wants an ELF per module.
        with self.assertRaisesRegex(
            ValueError, "the manifest's modules are main, in that order"
        ):
            self.pack("2.12")

    def test_stale_literals_name_english_texts_but_not_content_folders(self):
        class Catalog:
            english = {"apps": "Apps", "off": "Off", "on": "On"}

        image = b"\0Apps\0Off\0On\0Offset\0"
        payload = rvx.MODULE.pack(len(image), 0, 0, 0, 0, 0, 0) + image
        self.assertEqual(rvx.stale_literals(payload, Catalog), ["Apps", "Off"])
        self.assertEqual(rvx.stale_literals(payload, Catalog, ["Apps"]), ["Off"])

    def test_text_count_must_match_the_pool(self):
        class Catalog:
            count = 5

        def check(found):
            with patch.object(rvx, "symbols", return_value=found):
                rvx.check_text_count("", "main.elf", Catalog)

        check({translations.COUNT_SYMBOL: 5})
        with self.assertRaisesRegex(ValueError, "built with 4 text ids.*has 5"):
            check({translations.COUNT_SYMBOL: 4})
        with self.assertRaisesRegex(ValueError, "carries no"):
            check({})


class RepositoryTests(unittest.TestCase):
    def compile(self, repository):
        document = tomllib.loads(MANIFEST.format(api="2.5"))
        if repository is None:
            del document["repository"]
        else:
            document["repository"] = repository
        return manifest.compile_manifest(document)

    def test_accepts_an_https_url_up_to_the_report_limit(self):
        self.compile("https://" + "a" * 159)

    def test_refuses_other_repositories(self):
        for value in (
            None,
            "",
            "http://example.org",
            "https://",
            "https://" + "a" * 160,
        ):
            with self.subTest(value), self.assertRaisesRegex(ValueError, "repository"):
                self.compile(value)


class CategoryTests(unittest.TestCase):
    def header(self, api="2.6", **change):
        document = {**tomllib.loads(MANIFEST.format(api=api)), **change}
        for key in [k for k, v in change.items() if v is None]:
            del document[key]
        return manifest.HEADER.unpack_from(manifest.compile_manifest(document))

    def test_codecs_is_six(self):
        self.assertEqual(self.header(category="codecs")[-4], 6)

    def test_library_has_the_flag_and_no_category(self):
        header = self.header(
            category=None, library=True, exports=["probe_f"], stability="beta"
        )
        self.assertEqual((header[3], header[-4]), (manifest.LIBRARY | 2, 0))

    def test_refuses_bad_categories_and_libraries(self):
        cases = {
            "unknown category": {"category": "fx"},
            "retired library value": {"category": "library"},
            "missing category": {"category": None},
            "library with a category": {"library": True, "exports": ["probe_f"]},
            "library not a boolean": {"library": "yes"},
        }
        for name, change in cases.items():
            with self.subTest(name), self.assertRaises(ValueError):
                self.header(**change)

    def test_refuses_the_flag_and_codecs_below_2_6(self):
        for change in (
            {"category": "codecs"},
            {"category": None, "library": True, "exports": ["probe_f"]},
        ):
            with self.subTest(change), self.assertRaisesRegex(ValueError, "2.6"):
                self.header(api="2.5", **change)


if __name__ == "__main__":
    unittest.main()
