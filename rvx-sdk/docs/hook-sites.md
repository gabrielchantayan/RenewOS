# Hook sites

A hook site is a place in Apple's code that an extension binds a handler to by id. The core patches a site when its first handler binds. It restores the site when the last handler unbinds.

## Site ids

A named site's id is the 32-bit FNV-1a hash of its name, such as `Preferences_LoadFile_call`. `rv_sites.h` defines each id as `RV_SITE_<name>`. A raw site's id is `RV_RAW_SITE(n)`, for the n-th `[[site]]` of the manifest. See [Raw sites](raw-sites.md).

## Site rows

`payload/rvx/site_table.inc` in the RenewOS repository lists the named sites. Each row is `{id, address, stock word, kind, chain, argc, copy}`, with the site name in a comment.

| Field | Meaning |
|---|---|
| id | the site id |
| address | the patched word |
| stock word | the word Apple has there; the first bind refuses any other word, except at a word the RenewOS core patches itself |
| kind | what the word is, see [Kinds](#kinds) |
| chain | 1 when several filters may share the site, 0 for an exclusive site |
| argc | Apple's register arguments in the low four bits, its stack arguments in the high four; `20` (0x14) is four register arguments and one stack argument |
| copy | 0 for most sites; see below |

A nonzero `copy` hands the handler arguments from other registers, such as callee-saved ones. Bits 0-15 hold four bits per argument 0 to 3, naming the register that supplies it. 0 keeps the argument's own register. Bits 16-19 name a register the site adds after Apple's arguments. The handler reads that value with `rv_hook_added(next)`.

## Kinds

| Kind | Patches | At the chain end |
|---|---|---|
| `CALL` over a `BL` or `BLX` | a call | `rv_hook_next` calls Apple's original target |
| `BRANCH` | the `B` that is a tail-call thunk | as `CALL` |
| `VTABLE` | a pointer in a vtable or table | `rv_hook_next` calls Apple's original function |
| `ENTRY` | the first word of a function, or the first two when the function is out of branch range | `rv_hook_next` runs Apple's function |
| `CALL` over another instruction | an instruction on an exclusive site | `rv_hook_next` returns 0; the handler does the replaced instruction's work |
| `INSERT` | an ordinary instruction | `rv_hook_next` returns 0; the core restores every register and the flags and discards the handler's result |
| `WORD` | an instruction, constant or table entry | replace hooks only; `RV_HOOK_WORD` or `RV_HOOK_POINTER` gives the word |

Raw sites use `call` (a `BL`), `vtable` and `word`.

## Handlers

A handler receives Apple's arguments followed by `next`. `next` arrives in the register after the last register argument. With four register arguments, `next` is the first stack argument, ahead of Apple's stack arguments. A handler gets at most seven values. `next` is valid during the handler call only. The handler's result returns in r0. r1-r3 keep their values for Apple's code.

| Mode | Behaviour |
|---|---|
| filter | may continue with `rv_hook_next(next, ...)` or return without it; filters on a chained site run lowest priority first, equal priorities in binding order |
| replace | exclusive; a second handler or filter on the site is a conflict |

`rv_hook_next(next, a, b, c, d, e, f)` takes six values after `next`. Pass 0 for the ones the site lacks: `rv_hook_next(next, a, b, 0, 0, 0, 0)`. On a site that adds a value, pass Apple's arguments alone to `rv_hook_next`. A handler may unbind itself once its `rv_hook_next` has returned.

A handler must lie in the text of one of the extension's modules. A failed bind of a descriptor hook stops the module from loading. When a module unloads, the core removes the bindings whose hook or handler lies in its image.

## Raw sites

A manifest declares up to eight [raw sites](raw-sites.md). They are exclusive. [Raw sites](raw-sites.md#checks) lists the checks a bind makes.

## Adding a named site

Propose a named site to the RenewOS repository when other extensions could use it too:

1. Name the function and the patch site in `rvx-sdk/osos-2.0.5.h` and `osos-2.0.5.ld`.
2. Add the row to `payload/rvx/site_table.inc` with the FNV-1a id and the name in its comment. The core has 256 hook vectors. The named sites take one each. Raw sites bind to the rest.
3. Add `RV_SITE_<name>` with the same id to `rv_sites.h`.
