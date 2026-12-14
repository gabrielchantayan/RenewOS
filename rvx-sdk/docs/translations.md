# Translations

Every text an extension's descriptors show is a text id, `rv_text_id`, a 16-bit number. The extension writes its English texts in `translations/en.toml`, beside `manifest.toml`. The build turns each key of that file into an id. Other files in `translations/` translate the texts. The extension needs `api = "2.12"` or newer.

## en.toml

`en.toml` names each English text with a snake_case key:

```toml
sleep_timer = "Sleep Timer"
off = "Off"
minutes = "%lu Minutes"
```

`RV_TEXT(key)` is the id of a key. Tables group keys. `RV_TEXT` takes the table path and the key, separated by commas:

```toml
sleep_timer = "Sleep Timer"
up_next = "Up Next"

[dialog]
question = "Clear Up Next?"
detail = "The items after the current one are removed from the queue."
```

```c
RV_SCREEN_DYNAMIC_LIST("timer", RV_TEXT(sleep_timer), count, row),
RV_SCREEN_DIALOG("clear", RV_TEXT(up_next), RV_TEXT(dialog, question), RV_TEXT(dialog, detail),
                 buttons, chosen),
```

`RV_TEXT(dialog, question)` expands to `RV_TEXT_dialog_question`. The build writes that macro from `en.toml`. A key that `en.toml` lacks fails to compile.

## Other languages

`translations/<tag>.toml` gives the same keys the text of one language. `de.toml` holds German. Its `["@manifest"]` table translates the manifest's `name` and `description`. Bare keys come first in a file: in TOML every key after a table header belongs to that table.

```toml
sleep_timer = "Sleep-Timer"
minutes = "%lu Minuten"

["@manifest"]
name = "Sleep-Timer"
description = "Stellt den Sleep-Timer im Kontextmenü von „Sie hören“ ein."
```

`<tag>` is a language, `de`, or a language and region, `zh_TW`. Settings > Language offers the locales `en_US ja_JP cs_CZ da_DK de_DE es_ES fr_FR el_GR it_IT hu_HU nl_NL no_NO pt_PT ru_RU pl_PL fi_FI sv_SE tr_TR ko_KR zh_CN zh_TW`.

| Rule | |
|---|---|
| `en.toml` holds the keys | every other file is keyed by them; English is `en.toml` alone |
| A file named after the language serves every region of it | `de.toml` serves `de_DE` |
| Chinese is `zh_CN` or `zh_TW` | the iPod offers both; each needs its own script |
| A key missing from a file comes from the language file, then from English | a `de_DE` pool takes it from `de_DE.toml`, then `de.toml`, then `en.toml` |
| A language file without `["@manifest"]` shows the manifest's English name and description | `en.toml` has no `["@manifest"]`; the manifest is its English |

## Text pools

rvx-pack packs one text pool per language into the `.rvx`, English included. A pool holds every text of the extension in one language, indexed by id. An extension without a `translations` folder gets an English pool with its name and description.

The iPod's language setting picks the pool. When the extension starts, the core reads the pool of the iPod's locale, such as `de_DE`. Without one, it reads the pool of the language, `de`, then the English pool.

Id 0 is no text. Ids 1 and 2 are the manifest's name and description, `RV_TEXT_MANIFEST_NAME` and `RV_TEXT_MANIFEST_DESCRIPTION`. The keys follow from 3, in the order of `en.toml`. Each build numbers them again, so keys may be added or reordered anywhere in the file.

Settings > Extensions names an extension from ids 1 and 2 of its pool, also when it failed to start.

## Keys

| Rule | |
|---|---|
| Keys and tables are `[a-z][a-z0-9_]*` | the table path and the key join with `_` into one C name: `RV_TEXT(dialog, question)` is `RV_TEXT_dialog_question` |
| Up to four levels | `RV_TEXT` takes up to four names |
| Two paths that join to one name are an error | `dialog_question` beside `[dialog] question` |
| A key named like a table goes into the table | TOML forbids both. By convention the key is `label`: `RV_TEXT(accent, label)` is the setting's name, `RV_TEXT(accent, blue)` a value |
| A top-level table named `@...` belongs to rvx-pack | `["@manifest"]` is the only one, in a language file |
| A changed meaning gets a new key | a translation of the old key would stay |
| Plurals are keys by convention | `minutes_one = "%lu Minute"` and `minutes = "%lu Minutes"`, chosen in code |

Screen ids, row ids, `host`, `host_screen`, `host_after`, asset names, extension ids, paths and file names, such as a theme's `.rvt` names, stay strings.

## Stock words

The core has a pool of its own. It holds words many extensions show. `RV_TEXT_STOCK(key)` is the id of one. A stock word takes no space in the extension's pool.

```c
static const rv_text_id labels[] = {RV_TEXT_STOCK(off), RV_TEXT_STOCK(on), RV_TEXT_STOCK(auto)};
```

`rv_text.h` lists every stock word with its English.

A stock word's id is compiled into the extension. The core adds new stock words at the end of its list. A stock word keeps its id. On a core that lacks the word, it shows as empty text.

## Text at run time

These callbacks return a `const char *`:

| Descriptor | Callbacks |
|---|---|
| row | `.text` |
| setting | `.label_text`, `.caption_text` |
| pane, `RV_PANE` | `.caption_text` |
| menu entry's `.extra`, `RV_PANE_EXTRA` | `.line_text`, `.number_text` |
| indicator | `.text` |
| screen | `.title_text`, `.caption_text`, `.dynamic.row`, `.dialog.message_text`, `.dialog.detail_text`, `.progress.message_text`, `.progress.detail_text`, `.text.paragraph_text` |

A callback gets the text of an id with `rv_text`:

| Call | |
|---|---|
| `rv_text(self, id)` | the text of `id` in the iPod's language; `""` for 0 and for an id the pool lacks. `self` is the extension's handle, `ctx->self` in a callback. Any task |
| `rv_text_locale()` | the iPod's locale, such as `"en_US"` or `"de_DE"`, or the tag of a language Apple lacks |
| `rv_language_set(self, tag)` | `tag`, such as `"uk_UA"`, replaces the iPod's locale for the core and every extension; `NULL` returns to Apple's. One extension at a time holds a tag. UI task |

A template goes through `rv_format`:

```c
rv_format(label, sizeof label, rv_text(self, RV_TEXT(minutes)), minutes);
```

A pointer `rv_text` returns stays valid until the iPod restarts, across language switches. A switch leaves it on the old language. The next call gives the new one. Rows and panes read their ids on every draw and follow at once.

The core adds every character of the pools in the iPod's language, its own and each extension's, to the fonts of menus, titles, dialogs and text pages. It does so at boot, after each music library load and on a language switch. A character outside every pool and outside Apple's own texts can be missing from the fonts.

## New languages

The Languages extension adds rows to Settings > Language for languages Apple lacks, such as `vi_VN`, and for regional variants, such as `de_CH`. Each package translates its own text into such a language:

| Text | File |
|---|---|
| Apple's menus and screens | `apple/<tag>.toml` in the Languages extension, see its README |
| the runtime's texts | `payload/rvx/translations/<tag>.toml` in the RenewOS repository |
| an extension's texts | `translations/<tag>.toml` beside its manifest |

The language's locale then picks the files as above: `de_CH.toml`, then `de.toml`, then `en.toml`. `translations.py status <locale> --extensions <checkout>/extensions` counts the texts each package translates.

`rv_language_set` replaces the locale with the tag, and the pools follow as on a language switch. While a tag holds, a language Apple stores leaves the locale alone. The Languages extension stores the language's base, one of Apple's languages. A `NULL` tag returns to Apple's language.

## Templates

An extension with a language file besides `en.toml` gets an `rv_format` that reads numbered arguments: `%2$u` is the second argument. A translation reorders arguments with them. English templates number no conversion. A template that numbers one conversion numbers all of them and uses no `*`. A translation reads the same argument numbers as its English key, each with the same kind of conversion: `%d` or `%i`; `%u`, `%x` or `%X`; `%c`; `%s`.

## Memory

An extension holds the pool of the iPod's language from its start. The pool stays when the start fails. The pool takes a 4-byte count, 2 bytes per id, and its texts. Pools of different languages differ only in the text bytes. A switch to a language the extension holds no pool for reads that pool. The old pool stays until the iPod restarts. A switch to a language whose pool it holds reads nothing. rvx-pack prints each pool's size.

## Checks

rvx-pack stops on:

- a `translations` folder without `en.toml`, or with a file other than `.toml`
- a bad key name, a key deeper than four levels, two paths that join to one name
- an empty English text, a numbered English template, a character beyond U+FFFF
- an `@` table in `en.toml`, or one other than `["@manifest"]` in a language file
- a tag other than `<language>` or `<language>_<REGION>`, `zh` without a region, or English in any file but `en.toml`
- a translation that reads other arguments than its English key
- more than 32,764 keys, or a pool over 64 KB
- a module built against an `en.toml` with another number of keys, or built without the SDK's `rv.mk`

It warns about:

- a key a language file lacks, and an empty translation; both show in English
- a key a language file has that `en.toml` lacks
- a module that holds a literal equal to an English text of 3 or more characters, such as a callback returning `"Off"`; the folder names in the manifest's `content` are left out

## The runtime's texts

`payload/rvx/translations/en.toml` in the RenewOS repository names the runtime's own texts. The words of its `[stock]` table take the first ids. The language files beside it translate them. They list the stock words as bare keys, outside a table. The firmware build appends one pool per language to the asset trailer of `renewos.bin`, after the bitmaps. It writes `rv_text.h` from the `[stock]` table. The runtime reads its pool at boot, in the language the preferences file holds. It reads it again on a switch to a language it holds no pool for.

## Credits

The language switch sites were found with the notes in RepriseOS pull request 28 by zandercodes. The German of `Custom` and `Precut` comes from that pull request, as does the German of the Custom EQ and Play Next words in the extensions repository.
