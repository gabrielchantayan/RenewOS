# Manifest

`manifest.toml` names the extension, its modules and its assets. The docstring of `manifest.py` in the SDK gives the full format with every rule.

| Key | |
|---|---|
| `id` | `[a-z][a-z0-9_-]{0,31}`; the file name before `.rvx`; the core stores the extension's settings under it. `reprise`, `core`, `rv` and ids starting with `rv-` or `rv_` are reserved |
| `name`, `description` | what Settings > Extensions shows; the description is one plain sentence. A [language file](translations.md) translates both under `["@manifest"]` |
| `version`, `author`, `license` | shown on the extension's page; `license` is one of `GPL-3.0-only`, `GPL-3.0-or-later`, `GPL-2.0-or-later`, `LGPL-2.1-or-later`, `LGPL-3.0-only`, `LGPL-3.0-or-later`, `MIT`, `BSD-2-Clause`, `BSD-3-Clause`, `Apache-2.0`, `MPL-2.0`, `0BSD` or `Zlib` |
| `repository` | an `https://` URL of at most 167 characters where listeners report problems; the crash screen shows it when the extension crashes |
| `api` | the oldest core API major.minor the extension runs on, see [Versions](modules.md#versions) |
| `category` | where Settings > Extensions lists it: `effects`, `media`, `codecs`, `system` or `other`; not for a library |
| `library` | optional: `true` for a library, which other extensions call and Settings > Extensions lists under Libraries; see [Libraries](modules.md#libraries) |
| `stability` | optional: `alpha`, `beta` or `stable`, the author's word |
| `note` | optional: one line under the version, such as "Ported from Rockbox" |
| `content` | optional: a folder under `/RenewOS/` the extension reads, or a list of up to four. A name is a capital letter and 1 to 15 lower-case letters or digits, such as `Themes`. `Extensions`, `Data`, `Settings`, `Firmware`, `System`, `Previous` and `Crashes` are the core's. One extension owns a folder: a second extension that names it fails to start |
| `[libraries]` | optional: two lists, `required` and `optional`, of the library ids whose functions the modules call; at most four ids in all; see [Libraries](modules.md#libraries) |
| `exports` | a library's functions, by C name |
| `[[module]]` | one table per module, at most 15. The first is `name = "main"`, `trigger = "always"`. Each other one has a unique `name` (`[a-z0-9_-]+`), a `trigger` of `screen` or `manual`, for `screen` a `screens` list of the screen ids that load it, and optionally `preload`; see [Triggers](modules.md#triggers) |
| `[[asset]]` | `name`, `file`, and optionally `kind`, `preload` and `compress`, see [Assets](assets.md) |
| `[[site]]` | a raw hook site, see [Raw sites](raw-sites.md) |

Extension Info lists a category it has no row for under Other.

```toml
id = "balance"
name = "Balance"
description = "Shift the sound towards the left or right ear in decibel steps, or play one ear only."
version = "0.1.0"
author = "RepriseOS contributors"
license = "GPL-3.0-only"
repository = "https://github.com/RepriseOS/extensions"
api = "2.12"
category = "effects"

[[module]]
name = "main"
trigger = "always"

[[module]]
name = "editor"
trigger = "screen"
screens = ["editor"]

[[asset]]
name = "settings-balance"
file = "assets/settings-balance.png"
kind = "icon"
```
