# Modules

A module is one ELF, linked at 0 with `rvx.lds` and relocated into the Apple heap by the loader. Every module exports `rv_module_entry` (type `rv_module_entry_fn`), which returns a `struct rv_descriptor`. Modules other than `main` may return NULL if they declare no hooks or screens.

## Descriptor

| Field | |
|---|---|
| `size` | `sizeof(struct rv_descriptor)` as built; the core refuses another size |
| `hooks`, `hook_count` | `RV_HOOKS(array)`; bound in order; a conflict fails the load. Settings > Extensions names the extension that holds the site |
| `settings`, `setting_count` | `RV_SETTINGS(array)` |
| `screens`, `screen_count` | `RV_SCREENS(array)` |
| `entries`, `entry_count` | `RV_ENTRIES(array)` |
| `indicators`, `indicator_count` | `RV_INDICATORS(array)`, see [Status indicators](indicators.md) |
| `unload` | called before the hooks are unbound; may be NULL |
| `setting_changed` | see [Settings](settings.md); may be NULL |
| `service` | a table of the module's own functions for the extension's other modules and, for `main`, for other extensions; see [Services](#services); may be NULL |

## Versions

`RV_API_MAJOR` and `RV_API_MINOR` in `rv_api.h` name the SDK. The manifest's `api` is the oldest core the extension runs on.

- A core older than the manifest's `api` leaves the extension off.
- `rvx-pack` refuses an `api` newer than the SDK, of another major, or below 2.12.
- Until the first release a minor may change a layout. The core refuses an image packed with an SDK older than the last such change.

The core's services are exports of the library `core`. Every build imports from it without listing it. `core.toml` names each export with the API it appeared in. A module carries only the services it calls. An export newer than the manifest's `api` is an optional function: see [Optional functions](#optional-functions).

## Triggers

| `trigger` in the manifest | Loaded | Unloaded |
|---|---|---|
| `always` | at boot; only the first module, `main` | when the iPod restarts |
| `screen` | when a push looks up one of the ids in its `screens` list | when its last screen closes, unless `preload = "always"` |
| `manual` | `rv_module_load` | on `rv_module_unload` once its last screen closes, unless `preload = "always"` |

A non-main module's hooks and screens are bound when it loads and dropped when it unloads.

A started extension's main module stays loaded until the iPod restarts. When a start fails, the core releases the loaded modules, highest manifest index first and `main` last. Each module's `unload` runs as it is released.

`preload = "always"` loads a module with `main` and keeps it resident. An `optional` (default) or `never` module loads on its trigger. Reopening an unloaded screen runs its module entry again with fresh static storage. Keep state that must survive closing the screen in `main` or in an extension setting.

## Services

Each module's symbols are private. A module exposes functions by pointing its descriptor's `service` at a table. `rv_module_service(self, module)` returns that pointer, or NULL while the module is unloaded. Module 0 is `main`. A manual module can fetch `main`'s table in its entry. The table stays valid while the extension is loaded. `rv_module_unload` keeps no count. One module should own each load and unload pair.

Between extensions, `rv_extension_service(id)` returns the `service` of the main module of the extension with manifest id `id` while it runs, or NULL. Call it on the UI task each time the table is needed. Use it for a dependency the caller works without. An extension that needs another to work lists it under `[libraries]`. The provider declares the table's struct and its manifest id in a header the caller includes.

```c
struct worker_service { int (*run)(const struct job *job); };
/* in the manual module */
static const struct worker_service service = {run};
static const struct rv_descriptor module = {.size = sizeof module, .service = &service};
/* in main, after rv_module_load(self, 1) */
const struct worker_service *worker = rv_module_service(self, 1);
```

## Libraries

A library is an extension whose functions other extensions call directly.

- Its manifest says `library = true`, has no `category` and lists the functions in `exports`. Settings > Extensions lists it under Libraries.
- Each export name starts with the library's id and an underscore: `dsp_biquad` for `dsp`. A `-` in the id is written as `_`. The `rv_` prefix is the core's.
- A library has one module, no raw sites, no content folders and no `[libraries]`. Its entry returns NULL, or a descriptor with hooks and an unload callback.
- A library's hooks stay bound while it is loaded.
- A caller lists the library's id under `[libraries]`, as `required` or `optional`. It lists at most four ids in all.
- `rv.mk` finds the library's directory under `LIBRARY_PATH` (`..` by default) and adds it to the include path.
- The core starts the listed libraries before the extension.
- Library code runs on the task that calls it.
- A static inside the library is shared by every caller.

```toml
# dsp/manifest.toml
library = true
exports = ["dsp_biquad", "dsp_limiter_run"]

# equalizer/manifest.toml
[libraries]
required = ["dsp"]
```

Declare the exports in the library's header with the name in parentheses: `int32_t (example_double)(int32_t value);`. Leave out `RV_MODULE_CALL`, the short-call attribute `rv_libc.h` puts on code linked into the calling module. Imports resolve by name alone. A changed export signature gets a new name; the old one stays.

| Settings > Extensions shows | When |
|---|---|
| Needs dsp | the required library `dsp` is missing |
| Needs a newer dsp | `dsp` lacks a function the extension calls |

The `dsp` extension of the extensions repository is a library. The audio effects there call it.

## Optional functions

A function from an `optional` library, or a core export newer than the manifest's `api`, may be missing. The core then leaves that import NULL and loads the extension. Such a function is declared weak. A bare call to it is a compile error. Call it with `RV_OPTIONAL`, with a fallback for a missing function. Or test it and call it with the name in parentheses:

```c
value = RV_OPTIONAL(example_double, 0, 21);
RV_OPTIONAL(example_log, (void)0, "text");

if (example_double)
    value = (example_double)(21);
```

An optional library's function is NULL when the library is missing, failed to load or lacks the function. Extensions and their libraries start at boot. An optional library installed later is used from the next boot. A function of a `required` library is always present. A test against one is a compile error.

## The `reprise` library

RenewOS provides the compatibility library `reprise` itself. List it under `optional`. `reprise.toml` declares it and `reprise.h` declares its functions. RenewOS also provides the `codec` and `dsp` libraries through the system image. Do not install standalone copies.

| Function | Returns |
|---|---|
| `reprise_legacy_preference(key, data, capacity)` | the stored value of an old firmware preference, copied into `data`; the bytes copied, 0 when absent |
| `reprise_extension_count()` | the number of optional extensions, refused files included; built-in services are never counted |
| `reprise_extension(index, &out)` | an installed extension: its manifest texts, its state or the reason it fails to start, and the heap it holds and has held at most; 0 past the last |
| `reprise_extension_library(index, n, &optional)` | the id of manifest library `n` of extension `index`, required ones first; NULL past the last |
| `reprise_core_bytes()` | the heap of the runtime image, built-in services and their screens |

The Extension Info extension shows these in Settings > Extensions.

## Build rules

`rv.mk` builds Thumb with `-mlong-calls -fno-pic -fno-jump-tables`. Modules link no C library beyond `rv_libc.h`. `rv.mk` reads the id, the modules in their order, the listed libraries and the asset files from `manifest.toml`. `rvx-pack` matches each ELF to its module by name. It refuses a relocation other than `R_ARM_ABS32` words and branches within the module. It also refuses relocations outside the text and data sections that `rvx.lds` loads, debug information aside. Calls into firmware must be long calls, because a branch only reaches its target from the address the module was linked at.

| Variable | |
|---|---|
| `<module>_SOURCES` | C and assembly sources, built as Thumb |
| `<module>_ARM_SOURCES` | sources built as ARM with `-marm -fno-optimize-sibling-calls` |
| `EXTRA_CFLAGS` | more compiler flags; set before the include |
| `EXTRA_CFLAGS := -DRV_LIBC_ARM` | `memcpy`, `memmove` and `memset` as ARM code that moves aligned runs four words at a time, about 440 bytes more; for a module that moves many bytes per second, such as an audio decoder |
| `LIBRARY_PATH` | the directory holding the listed libraries' directories, each with its `manifest.toml` and header, except the libraries the SDK declares; `..` by default |
| `ASSETS` | the asset files the package depends on; the manifest's by default |
| `TRANSLATIONS` | `translations/*.toml`, see [Translations](translations.md); `rv_format` reads `%2$u` when there is a language besides English |

Flags for some objects go after the include, as target-specific variables: `$(OUT)/main/vendor/%.o: CFLAGS += -w` for Thumb objects under `vendor/`, `$(OUT)/main-arm/vendor/%.o: ARM_CFLAGS += -w` for ARM ones. Opus, Vorbis and WavPack build Rockbox's decoders this way.

`make check` runs `tests/run.py` with the SDK when the extension has one.

## ARM

Thumb is the default because it saves RAM. Use ARM only in these cases, with a comment saying why:

| Case | Why |
|---|---|
| DSP and hot loops | the ARMv5TE multiply-accumulate and saturating instructions (SMULxy, SMLAxy, QADD) and the one-instruction 32 x 32 to 64-bit `smull` exist only in ARM state |
| Calls into Apple routines that return with `mov pc, lr` | such a return lands in ARM state, so a Thumb caller crashes; the call must come from an ARM function and must be a plain call, without tail-call optimisation |

Mark single functions `RV_ARM`, or list whole files in `<module>_ARM_SOURCES`.

## Hooks

| Declaration | |
|---|---|
| `RV_HOOK_FILTER(site, fn)` | a handler that may call `rv_hook_next` to continue |
| `RV_HOOK_FILTER_AT(site, fn, priority)` | the same at an explicit priority; an audio effect on the output PCM site passes its `RV_AUDIO_STAGE_*` value |
| `RV_HOOK_REPLACE(site, fn)` | an exclusive handler; a second claim on the site is a conflict |
| `RV_HOOK_WORD(site, word)` | an exclusive instruction replacement at a word site |
| `RV_HOOK_POINTER(site, object)` | the address of the module's own `object` at a word site that holds one |

`site` is an `RV_SITE_*` id from `rv_sites.h`. [Hook sites](hook-sites.md) describes the handler convention, `rv_hook_next` and `rv_hook_added`.

`rv_hook_bind(self, &hook)` and `rv_hook_unbind(self, &hook)` bind and unbind a hook beyond the descriptor's at run time, for a group of sites an extension switches on and off.

| `rv_hook_bind` returns | When |
|---|---|
| `RV_OK` | bound |
| `RV_BAD_SITE` | no site with that id in this core, or a raw site that fails a check, see [Raw sites](raw-sites.md#checks) |
| `RV_CONFLICT` | the site is exclusive and taken, a replace handler meets another handler, or the site holds a word other than the stock word |
| `RV_ALREADY_BOUND` | the extension already has the handler at the site, from a descriptor or a previous `rv_hook_bind` |
| `RV_BAD_ARGUMENT` | the handler is NULL, neither ARM nor Thumb code, or outside the extension's module text |
| `RV_NO_MEMORY` | the heap is full, or the core's 256 bindings are in use |

`rv_hook_unbind` unbinds only hooks bound with `rv_hook_bind`.

When a module unloads, the core unbinds every hook whose `struct rv_hook` or handler lies in its image, word patches included.

A handler that picks a view by id passes the id through `rv_ui_stock_view` first; see [The pane](menus.md#the-pane).

## Resources for Apple tables

`rv_resource_string(self, text)` returns a string resource id for `text`. Use it for tables Apple reads by resource id, such as a row added with `RV_HOOK_POINTER`.

`rv_resource_bmap(self, bmap)` returns a bitmap resource id for a copy of a BMap the extension built. Use it for an Apple view that names its bitmap by resource id.

- `rv_resource_bmap_update(self, id, bmap)` copies a BMap of the same size over it in place. The views on it draw the new pixels when they next redraw.
- A BMap of another size replaces the copy under the same id. First point every view that shows the id elsewhere.
- The copy stays until the iPod restarts, as a string resource does.
- `rv_resource_string` and `rv_resource_bmap` return 0 when the ids or the heap run out.
- `rv_resource_bmap` and `rv_resource_bmap_update` return 0 for a BMap whose rows and palette overrun its payload.
- Each string or bitmap resource takes one of the extension's resource ids; see [Resource ids](ui.md#resource-ids).
- Make a copy built from stock artwork again when [`rv_ui_redraw_count()`](ui.md#redraws) changes.
