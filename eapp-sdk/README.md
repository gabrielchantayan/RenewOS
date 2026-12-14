# eApp SDK

The SDK for games and apps that run on an iPod Classic under RenewOS. The Homebrew extension lists the packages under Extras.

The licences are [LICENSE-MIT](LICENSE-MIT) and [COPYING](COPYING). [NOTICE](NOTICE) lists the sources.

## Layout

| Path | Contents |
|---|---|
| the root | The headers an app includes (`eapp.h` and the `eapp_*.h` beside it), `eapp.mk`, and `eapp-pack` with its Python module `eapp_package.py` |
| `runtime/` | The runtime linked into every image: startup, import list, host calls, drawing |
| `include/` | The Khronos OpenGL ES 1.1 headers |
| `firmware/` | The firmware symbols header: host interface ids, types and image limits |
| `examples/` | Example apps |
| `tests/` | Checks that run on the computer: the runtime against host stand-ins, and `eapp-pack`. `tests/device/` holds apps that run checks on an iPod |
| `docs/` | How to write and package an app |

## Build

Building an app requires GNU make, Python 3 and Rockbox's `arm-elf-eabi-` GCC 9.5.0. An app's Makefile includes `$(SDK)/eapp.mk` from this checkout.

Running `tests/run.py` also requires a C compiler with AddressSanitizer. `HOST_CC` names it, `cc` by default.

```sh
make -C examples/hello CROSS_COMPILE=/path/to/arm-elf-eabi-
python3 tests/run.py
```

## Versions

`EAPP_SDK_MAJOR` and `EAPP_SDK_MINOR` in `eapp.h` are the SDK version an app builds against.

## Documentation

[docs/](docs/README.md) covers writing, building and packaging an app.

## License

The headers, `runtime/` and `examples/` are MIT (LICENSE-MIT); an app that links the runtime ships a copy. `eapp.mk`, `eapp-pack`, `tests/` and the symbols header in `firmware/` are GPL-3.0-only (COPYING). NOTICE lists what the repository contains.
