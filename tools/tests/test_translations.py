# SPDX-License-Identifier: GPL-3.0-only
"""Text ids: the key files, the pools, the fallbacks and the generated headers."""

import struct
import sys
import tempfile
import tomllib
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "rvx-sdk"))
import translations

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from core_extensions import OPTIONAL_IDS, SYSTEM_IDS
from renew_sources import ROOT, component_source


def folder(files):
    directory = tempfile.TemporaryDirectory()
    path = Path(directory.name) / "translations"
    path.mkdir()
    for name, text in files.items():
        (path / name).write_text(text, encoding="utf-8")
    return directory, path


ENGLISH = 'sleep_timer = "Sleep Timer"\noff = "Off"\nminutes = "%lu Minutes"\n'


class TranslationsTests(unittest.TestCase):
    def catalog(self, files, **kwargs):
        directory, path = folder(files)
        with directory:
            return translations.Catalog(path, **kwargs)

    def test_ids_follow_the_english_order_after_the_reserved_three(self):
        c = self.catalog({"en.toml": ENGLISH}, name="Sleep Timer", description="Naps")
        self.assertEqual(c.keys, ["sleep_timer", "off", "minutes"])
        self.assertEqual(c.count, 6)
        self.assertEqual(
            c.texts("en"),
            ["", "Sleep Timer", "Naps", "Sleep Timer", "Off", "%lu Minutes"],
        )
        self.assertEqual(c.tags, ["en"])
        header = c.header()
        self.assertIn("#define RV_TEXT_sleep_timer 3\n", header)
        self.assertIn("#define RV_TEXT_minutes 5\n", header)
        self.assertIn("#define RV_TEXT_COUNT 6\n", header)
        self.assertIn(".set __rv_text_count, 6", header)
        self.assertNotIn("__asm__", c.header(symbol=False))

    def test_no_folder_is_the_reserved_ids_alone(self):
        c = translations.Catalog(
            Path("/nonexistent/translations"), "Hello", "Says hello"
        )
        self.assertFalse(c)
        self.assertEqual(c.count, 3)
        self.assertEqual(c.texts("en"), ["", "Hello", "Says hello"])
        self.assertEqual([name for name, _ in c.entries()], ["translations/en"])

    def test_pool_layout(self):
        c = self.catalog({"en.toml": 'off = "Off"\n'}, name="N", description="D")
        pool = c.pool("en")
        count = struct.unpack_from("<I", pool)[0]
        self.assertEqual(count, 4)
        offsets = struct.unpack_from("<4H", pool, 4)
        self.assertEqual(offsets[0], 12)
        texts = [pool[o:].split(b"\0", 1)[0].decode() for o in offsets]
        self.assertEqual(texts, ["", "N", "D", "Off"])
        self.assertEqual(pool[-1], 0)

    def test_languages_fall_back_to_the_language_then_english(self):
        c = self.catalog(
            {
                "en.toml": ENGLISH,
                "de.toml": 'sleep_timer = "Schlaftimer"\noff = "Aus"\n\n["@manifest"]\nname = "Schlaftimer"\n',
                "de_CH.toml": 'off = "Uus"\n',
            },
            name="Sleep Timer",
            description="Naps",
        )
        self.assertEqual(c.tags, ["en", "de", "de_CH"])
        self.assertEqual(
            c.texts("de")[1:],
            ["Schlaftimer", "Naps", "Schlaftimer", "Aus", "%lu Minutes"],
        )
        self.assertEqual(
            c.texts("de_CH")[1:],
            ["Schlaftimer", "Naps", "Schlaftimer", "Uus", "%lu Minutes"],
        )
        self.assertEqual(c.missing("de"), ["minutes"])
        self.assertEqual(c.missing("de_CH"), ["minutes"])
        self.assertEqual(len(c.warnings), 2)
        self.assertIn("lacks 1 of 3 keys", c.warnings[0])

    def test_stale_keys_warn_and_drop(self):
        c = self.catalog({"en.toml": ENGLISH, "de.toml": 'gone = "Weg"\noff = "Aus"\n'})
        self.assertEqual(c.languages["de"], {"off": "Aus"})
        self.assertTrue(any("'gone' is absent from en.toml" in w for w in c.warnings))

    def test_tags(self):
        for name in ("en_GB.toml", "zh.toml", "DE.toml", "de-CH.toml", "de.txt"):
            with self.subTest(name), self.assertRaises(ValueError):
                self.catalog({"en.toml": ENGLISH, name: 'off = "Aus"\n'})
        c = self.catalog({"en.toml": ENGLISH, "zh_TW.toml": 'off = "關"\n'})
        self.assertEqual(c.languages["zh_TW"], {"off": "關"})

    def test_english_file_rules(self):
        for text in (
            "off = 1\n",
            'off = ""\n',
            'Off = "Off"\n',
            '["@manifest"]\nname = "Mine"\n',
            'off = "O\\u0000ff"\n',
            'off = "Off \\U0001F600"\n',
            'dialog_yes = "Yes"\n[dialog]\nyes = "Yes"\n',
            'pair = "%2$u of %1$u"\n',
            'pair = "%1$u of %u"\n',
            '[a.b.c.d]\ne = "Five levels"\n',
            "not toml",
        ):
            with self.subTest(text), self.assertRaises(ValueError):
                self.catalog({"en.toml": text})
        with self.assertRaisesRegex(ValueError, "en.toml names the keys"):
            self.catalog({"de.toml": 'off = "Aus"\n'})
        with self.assertRaisesRegex(ValueError, "beyond U"):
            self.catalog({"en.toml": ENGLISH}, name="Naps \U0001f600")

    def test_tables_group_keys(self):
        english = 'up_next = "Up Next"\n[dialog]\nquestion = "Clear?"\n[dialog.detail]\nitems = "Gone."\n'
        c = self.catalog(
            {"en.toml": english, "de.toml": '[dialog]\nquestion = "Leeren?"\n'}
        )
        self.assertEqual(c.keys, ["up_next", "dialog_question", "dialog_detail_items"])
        self.assertEqual(c.texts("de")[3:], ["Up Next", "Leeren?", "Gone."])
        header = c.header()
        self.assertIn("#define RV_TEXT_dialog_question 4\n", header)
        self.assertIn("#define RV_TEXT_dialog_detail_items 5\n", header)
        c = self.catalog({"en.toml": '[a.b.c]\nd = "Four levels"\n'})
        self.assertEqual(c.keys, ["a_b_c_d"])

    def test_manifest_table_translates_name_and_description(self):
        c = self.catalog(
            {
                "en.toml": ENGLISH,
                "de.toml": 'off = "Aus"\n\n["@manifest"]\nname = "Schlaftimer"\n',
            },
            name="Sleep Timer",
            description="Naps",
        )
        self.assertEqual(c.texts("de")[1:3], ["Schlaftimer", "Naps"])
        self.assertEqual(c.languages["de"], {"off": "Aus"})
        for text in (
            '["@manifest"]\nname = 1\n',
            '["@manifest"]\ntitle = "x"\n',
            '["@manifest"]\nname = ""\n',
            '["@manifest"]\nname = "A\\u0000B"\n',
            '["@manifest"]\nname = "A \\U0001F600"\n',
            '"@manifest" = "x"\n',
            '["@other"]\nx = "y"\n',
            '[a.b.c.d]\ne = "Five levels"\n',
        ):
            with self.subTest(text), self.assertRaises(ValueError):
                self.catalog({"en.toml": ENGLISH, "de.toml": text})

    def test_arguments(self):
        self.assertEqual(
            translations.arguments("%u of %u"), {1: "unsigned", 2: "unsigned"}
        )
        self.assertEqual(
            translations.arguments("%2$u von %1$u"), {1: "unsigned", 2: "unsigned"}
        )
        self.assertEqual(
            translations.arguments("%*d%% %s"), {1: "int", 2: "int", 3: "text"}
        )
        self.assertEqual(translations.arguments("100% sure"), {})
        for text in ("%1$u and %u", "%1$*d", "%1$u %1$s"):
            with self.subTest(text), self.assertRaises(ValueError):
                translations.arguments(text)

    def test_templates_read_the_same_arguments(self):
        english = 'pair = "%u of %u"\n'
        self.catalog({"en.toml": english, "de.toml": 'pair = "%2$u von %1$u"\n'})
        for value in ("%u von", "%s von %u", "%2$u von %1$s", "%1$*u von %2$u"):
            with self.subTest(value), self.assertRaises(ValueError):
                self.catalog({"en.toml": english, "de.toml": f'pair = "{value}"\n'})

    def test_limits(self):
        many = "".join(f'k{i} = "x"\n' for i in range(translations.MAX_COUNT))
        with self.assertRaisesRegex(ValueError, "at most"):
            self.catalog({"en.toml": many})
        big = 'big = "' + "x" * (translations.MAX_BYTES) + '"\n'
        with self.assertRaisesRegex(ValueError, "at most 65536"):
            self.catalog({"en.toml": big}).pool("en")

    def test_core_stock_table_comes_first_and_makes_the_sdk_header(self):
        files = {
            "en.toml": 'usage = "Usage"\n[stock]\non = "On"\noff = "Off"\n',
            "de.toml": 'usage = "Speicher"\noff = "Aus"\n',
        }
        c = self.catalog(files, name="RenewOS", core=True)
        self.assertEqual(c.keys, ["on", "off", "usage"])
        self.assertEqual(c.stock, 2)
        self.assertEqual(c.texts("de")[3:], ["On", "Aus", "Speicher"])
        header = translations.stock_header(c)
        self.assertIn("typedef uint16_t rv_text_id;", header)
        self.assertIn("#define RV_TEXT_STOCK_BIT 0x8000", header)
        self.assertIn("#define RV_TEXT_2(a, b) RV_TEXT_##a##_##b", header)
        self.assertIn("#define RV_TEXT_STOCK_on (RV_TEXT_STOCK_BIT | 3)", header)
        self.assertIn("#define RV_TEXT_STOCK_off (RV_TEXT_STOCK_BIT | 4)", header)
        self.assertIn("#define RV_TEXT_MANIFEST_NAME 1", header)
        with self.assertRaisesRegex(ValueError, "names two texts"):
            self.catalog({"en.toml": 'on = "On"\n[stock]\non = "On"\n'}, core=True)

    def test_grouped_stock_words_keep_the_pool_order(self):
        english = 'usage = "Usage"\n[stock]\non = "On"\n[stock.move]\nup = "Move Up"\n'
        c = self.catalog(
            {"en.toml": english + '[stock.zoom]\nin = "Zoom In"\n'}, core=True
        )
        self.assertEqual(c.keys, ["on", "move_up", "zoom_in", "usage"])
        header = translations.stock_header(c)
        self.assertIn(
            '#define RV_TEXT_STOCK_move_up (RV_TEXT_STOCK_BIT | 4) /* "Move Up" */',
            header,
        )
        self.assertIn("#define RV_TEXT_STOCK_zoom_in (RV_TEXT_STOCK_BIT | 5)", header)
        self.assertNotIn("usage", header)

    def test_the_sdk_header_is_the_runtimes_stock_table(self):
        root = Path(__file__).resolve().parents[2]
        self.assertEqual(
            (root / "rvx-sdk/rv_text.h").read_text(),
            translations.stock_header(firmware_catalog(root)),
        )
        core = firmware_catalog(root)
        self.assertFalse([w for w in core.warnings if "stale" in w])

    def test_shipped_languages_have_complete_pools_without_fallback(self):
        core = firmware_catalog(ROOT)
        self.assertFalse(core.warnings)
        for identifier in (*SYSTEM_IDS, *OPTIONAL_IDS):
            with self.subTest(component=identifier):
                directory = component_source(identifier)
                spec = "system.toml" if identifier == "renewos" else "manifest.toml"
                manifest = tomllib.loads((directory / spec).read_text(encoding="utf-8"))
                catalog = translations.Catalog(
                    directory / "translations",
                    manifest["name"],
                    manifest["description"],
                )
                self.assertEqual(catalog.tags, core.tags)
                self.assertFalse(catalog.warnings)
                for tag in catalog.tags:
                    with self.subTest(language=tag):
                        if tag != "en":
                            self.assertEqual(
                                set(catalog.manifest[tag]), {"name", "description"}
                            )
                        self.assertTrue(all(t.strip() for t in catalog.texts(tag)[1:]))
                        self.assertLessEqual(
                            len(catalog.pool(tag)), translations.MAX_BYTES
                        )

    def test_sdk_api_reads_text_ids(self):
        root = Path(__file__).resolve().parents[2]
        api = (root / "rvx-sdk/rv_api.h").read_text()
        self.assertIn("rv_text_id label;", api)
        self.assertIn("const rv_text_id *labels;", api)
        self.assertIn(
            "const char *(rv_text)(rv_extension_handle self, rv_text_id id);", api
        )

    def test_pseudo_keeps_tables_and_conversions(self):
        directory, path = folder(
            {"en.toml": 'off = "Off"\n\n[dialog]\nquestion = "%lu left"\n'}
        )
        with directory:
            text = translations.pseudo(path / "en.toml")
            (path / "xx.toml").write_text(text, encoding="utf-8")
            c = translations.Catalog(path)
        self.assertEqual(c.missing("xx"), [])
        self.assertEqual(c.lookup("xx", "dialog_question", None), "%lu léft··")

    def test_coverage_counts_region_and_language_files(self):
        directory, path = folder(
            {
                "en.toml": ENGLISH,
                "uk.toml": 'off = "Вимк."\n',
                "uk_UA.toml": 'minutes = "%lu хв"\n',
            }
        )
        with directory:
            self.assertEqual(translations.coverage(path, "uk_UA"), (2, 3))
            self.assertEqual(translations.coverage(path, "uk"), (1, 3))


def firmware_catalog(root):
    return translations.Catalog(
        root / "payload/rvx/translations", "RenewOS", "", core=True
    )


if __name__ == "__main__":
    unittest.main()
