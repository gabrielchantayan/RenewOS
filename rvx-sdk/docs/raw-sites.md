# Raw sites

For code no core site covers, a manifest can declare up to eight sites of its own. They are exclusive and checked against the firmware when a hook binds. They use the hook vectors the named sites leave free. Ask for a named site when others could use it too.

```toml
[[site]]
name = "coverflow_clear"     # a label for the site
address = 0x08123456         # the word to patch, from the pinned firmware
kind = "call"                # call, vtable or word
expected = 0xEB001234        # the word there; the core refuses a mismatch
argc = 2                     # register arguments, at most 4; 0 for word
```

Bind the n-th declared site as `RV_RAW_SITE(n)` in a hook declaration. `argc` is the number of Apple's register arguments the handler receives, from r0. Raw sites take register arguments only. [Hook sites](hook-sites.md) describes what each kind patches and where `next` arrives. To propose a shared site, see [Adding a named site](hook-sites.md#adding-a-named-site).

## Checks

| Binding a raw site checks |
|---|
| kind call, vtable or word; at most four register arguments, none for word |
| a word-aligned address from `0x08000000` to below `0x08b3b1b0` |
| an expected `BL` for a call site, and the expected word at the address |
| an address apart from the named sites and the words the RenewOS core patches itself |
| an address free of other extensions' raw sites |
| a free hook vector in the core |

A failed check returns `RV_BAD_SITE`. A word other than the expected one returns `RV_CONFLICT`.

| Refusal in Settings > Extensions | Cause |
|---|---|
| Site mismatch | the address holds a word other than the expected one |
| Conflict | the address is another extension's raw site; the refusal names that extension |
| Failed | the address is outside the OSOS image below the heap, a named site or one of the core's own patches, or no hook vector is free |

A released site can be bound again once its last handler is unbound.
