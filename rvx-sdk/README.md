# RVX extension SDK

Build optional RenewOS extensions for iPod Classic OSOS 2.0.5 with RVX API 2.19. The
[license](COPYING), [notices](NOTICE) and [SDK reference](docs/README.md) are
included.

## Build the Hello example

From the SDK directory, with Python 3.11+, GNU Make and the Rockbox ARM GCC 9.5.0 toolchain on your PATH:

```sh
make -C examples/hello all SDK="$PWD" PYTHON=python3.11 CROSS_COMPILE=arm-elf-eabi-
```

Copy `examples/hello/build/hello.rvx` to `/RenewOS/Extensions/` on the iPod. Reboot into RenewOS and open **Settings → Hello** in Classic.
