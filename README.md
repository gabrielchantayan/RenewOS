# RepriseOS

RepriseOS adds features to Apple's original iPod firmware while retaining its
familiar interface and playback system. This repository contains the patches,
reverse engineering, and tools used to build and package it.

Builds use Apple **2.0.5** for all supported Classic hardware, with each device's
own identity in its companion.

## Compatibility

- iPod Classic 6G, 6.5G and 7G.
- FAT32 or clean, case-insensitive HFS+ on a supported iPod disk layout.

<a id="revola-extensions"></a>

## RVX extensions

RepriseOS 0.4.0 supports RVX extensions. Connect the iPod, let it mount, then choose
**Manage extensions** in RepriseOS Installer 0.3.0 to install from the
[extension catalog](https://repriseos.com/extensions/). Choose **Restart iPod** to load your changes.

For a manual install, copy the trusted `.rvx` and its dependencies to `/Reprise/Extensions/`,
eject and restart. RepriseOS also reads `/Revola/Extensions/`. The Reprise copy takes
priority when both folders contain the same extension ID.

Developers can build extensions for Apple 2.0.5 with the [RepriseOS RVX SDK](rvx-sdk/README.md).

## Repository layout

- `payload/`: OSOS features, C patch declarations, and UI definitions.
- [`rvx-sdk/`](rvx-sdk/README.md): headers, build tools, and an example for RVX extensions.
- [`eapp-sdk/`](eapp-sdk/README.md): SDK for games and apps on Apple's eApp host; packages go to `/Reprise/Games/<id>/` and `/Reprise/Apps/<id>/` for the Homebrew extension.
- [`nes/`](nes/README.md): InfoNES port on that SDK.
- `patching/`: Python recipe builder, native UI generation, and framework tests.
- `firmware/`: pinned Apple inputs, hardware eligibility and native UI metadata.
- `loader/` and `patches/`: Apple companion loader and Rockbox bootloader patches.
- `usb-helper/`: FAT32 and HFS+ transfer, readback verification, and DFU return.
- `host/`: Rust device library, IPSW/AUPD preparation, bundle assembly, and CLI.
- `tools/`: firmware builds, release bundle export, and Ghidra import/export.
- `ghidra/`: tracked firmware analysis.

Boot selection: **no buttons → RepriseOS**, **Menu → Apple OS**,
**Play/Pause → Rockbox**. RepriseOS loads `/Reprise/Firmware/reprise.bin` and
`/Reprise/Firmware/loader.bin`. See [firmware references](docs/README.md),
[boot sequence](docs/boot.md) and [host tools](host/README.md).

## Install

Download RepriseOS Installer from [the website](https://repriseos.com/download/)
or [GitHub releases](https://github.com/RepriseOS/installer/releases).
Use **`iPod_38.2.0.5.ipsw`** for every supported Classic. The installed Apple
firmware can be older. Follow the app's DFU instructions; it downloads the
RepriseOS package and builds a companion using that iPod's identity.

`/Reprise/Firmware/reprise.bin` and `loader.bin` can also be replaced in disk
mode. An iPod installed while they lived at the disk root needs one run of the
installer first, which replaces the bootloader.

## Features

**Settings → USB Mode** selects **Mass Storage** (the default) or **Charge Only**.
Hold any click-wheel button while plugging into a computer to use the opposite
mode for that connection without changing the saved setting.
Charge Only leaves playback and browsing available. In Mass Storage, the iPod
shows **USB Connected**; safely eject it on the computer before unplugging.
USB Debug, when enabled, uses its own Disk Mode setting.

Appearance (Dark Mode, accent colours and themes from `/Reprise/Themes`),
Night Shift, Album Artists, File Info, Playback Queue (Play Next, Play Last
and Up Next), Equalizer (the five-band custom EQ), Clicker Modes, iAP Auth
Bypass, EU Volume Limit and Homebrew (apps and games from `/Reprise/Apps` and
`/Reprise/Games`) are extensions in the
[extension catalog](https://repriseos.com/extensions/). Themes are built with
the compiler in the
[extensions repository](https://github.com/RepriseOS/extensions/tree/main/themes).

The runtime also sizes Apple's block cache and read-ahead by disk type, shares
identical artwork thumbnails and counts tracks in a word, so libraries past
35,000 tracks with artwork, and past 65,535 at all, play ([memory](docs/memory.md)).

## Build

Requires Python 3.11+, Git, Make, Perl, a host C compiler, and Rockbox's
`arm-elf-eabi-` GCC 9.5.0 toolchain. Rust tools require Cargo, libusb, and
pkg-config. Use Xcode Command Line Tools on macOS or libusb development headers
on Linux.

```sh
python3.11 tools/setup.py
cargo build --manifest-path host/Cargo.toml --release -j 8
python3.11 tools/import_inputs.py --ipsw /path/to/iPod_38.2.0.5.ipsw \
  --osos /path/to/osos.bin --aupd /path/to/aupd-body.bin \
  --out /path/to/new-inputs
python3.11 tools/build.py --inputs /path/to/new-inputs --nor /path/to/device-nor.bin \
  --cross-prefix /path/to/bin/arm-elf-eabi-
```

Firmware builds use the inputs in [the firmware manifest](firmware/apple.json).
Outputs go to `build/`, intermediates to `.build/`. Individual targets:
`osos`, `osos-recipe`, `loader`, `loader-recipe`, `bootloader`. `tools/setup.py`
prepares pinned dependencies under `vendor/`; all project tooling lives in this repository.

`osos-recipe` and `loader-recipe` produce JSON recipes and compiled data without
Apple inputs. `osos` and `loader` also assemble images with local inputs through
the shared Rust assembler and require Cargo.

## Distribution

```sh
python3.11 tools/release.py --cross-prefix /path/to/bin/arm-elf-eabi- --jobs 8
```

This builds `build/releases/classic/repriseos.zip` without Apple firmware inputs.
Bundles contain compiled patches, assembly recipes, the NOR installer, and the
USB helper. Assembly combines them with the 2.0.5 IPSW-derived inputs and the
device's NOR identity. Installer 0.2.0 introduced schema 2. The 0.4.0 firmware
bundle requires Installer 0.2.8 or later. Use Installer 0.3.0 or later to manage extensions.
Local ZIPs use compatibility and hash checks. Downloaded releases use signed manifests. Never copy a
personalized companion between devices. Resources currently come from the
installed Apple resource partition; dedicated resources are deferred.

### RenewOS installer

With Node.js, pnpm and the [Tauri prerequisites](https://v2.tauri.app/start/prerequisites/)
installed, build the installer from this checkout:

```sh
python3.11 tools/build_renew_installer.py --cross-prefix /path/to/bin/arm-elf-eabi-
```

The macOS output is `build/renew-installer/RenewOS Installer.app`. The installer
includes the RenewOS package and still needs an Apple 2.0.5 IPSW. RenewOS
replaces Appearance. The installer includes Album Artists, USB Debug, Codec
and FLAC. It preserves a previously installed Appearance file for rollback
rather than installing another copy. Use Settings → UI Mode to return to Classic.

Tap Center to open a list or play a song. The first row of a library list
picks at random **within that list**. For example, **Random Artist** opens
an artist, **Random Album** opens one of their albums, and **Random Song**
plays a track from that album without changing Shuffle. Press Menu to go
back and pick again.

Hold Center on a song, album, artist, genre, playlist or Cover Flow card
to **Add to Playlist** (keep it
in the current playback list) or **Queue** (play once). Insert follows the
last insertion; Next goes immediately after the playing song. Last appends,
Shuffled picks a random position, and Replace replaces the upcoming songs.
An empty queue starts playing the selection. This does not edit M3U files.

Open **Queue** on Home or hold Center in Now Playing. Tap a row to play
it, or hold Center to remove a nonplaying row. The dot marks the current
song. In USB Debug, `reprise debug long-press select` sends the same hold.

**Settings → Last.fm Scrobbling** controls the same log as Classic’s
Playback Log. Turning it off keeps existing entries. Plays and skips are
recorded when the song ends or changes. For songs longer than 30 seconds,
listening to half the song or four minutes, whichever comes first, earns
an `L` (listened); shorter listens are `S` (skipped).

Import the hidden `/.scrobbler.log` at the disk root into an Audioscrobbler
1.1-compatible desktop uploader. With USB Debug on and Disk Mode off, you
can instead export it to a new local file:

```sh
reprise debug get /.scrobbler.log scrobbler.log
```

The iPod doesn’t sign in or upload automatically.

To build just the UI, run `tools/build_renew_ui.py` with the same cross-prefix.
The active extensions are in `build/renew-ui/Reprise/Extensions/`; leave
`Extensions.disabled/appearance.rvx` disabled. Keep this build for release
review. A local installer is a candidate, not proof of device acceptance.

For a tagged RenewOS release, pass `--renew-ui-dir build/renew-ui/Reprise`
to `tools/release.py` and `--renew-device-evidence /path/to/device.json` to
both `tools/release.py` and `tools/release_assets.py`. The schema 1 record
must include every `V2_SCREENS` and `V2_CHECKS` result in `tools/renew_acceptance.py`.
Use the SHA-256 values from the package manifest for `osos_recipe`, `osos_data`
and every file key under `extensions` and `renewos_assets`. Include the
disabled file’s SHA-256 under `appearance` as well.

Ordinary builds do not include Apple font or symbol files. A separate local
macOS build accepts `--private-apple-assets` with absolute
`RENEWOS_SF_ROUNDED_FONT` and `RENEWOS_SF_SYMBOLS_DIR` paths to inputs separately
licensed for iPod embedding. It requires Pillow and fonttools, and publishes
to `build/renew-installer-private/`. Use a TrueType font, or set
`RENEWOS_ALLOW_FONT_CONVERSION=1` and install FontForge only if the license
permits converting the supplied face. Do not distribute the private build.

## Ghidra

Ghidra tooling requires 12.1.4 and JDK 21+;
set `GHIDRA_INSTALL_DIR` and `JAVA_HOME`, then build `reprise-cli` as above.

```sh
python3.11 tools/ghidra.py import --target firmware-2.0.5 \
  --inputs /path/to/decrypted-inputs --project /path/to/new-project
python3.11 tools/ghidra.py export --project /path/to/new-project
```

Import and export default to the 41 programs for 2.0.5, the only tracked analysis.
Import restores saved annotations by default; `--fresh` creates new analysis.
Alternatively supply `--ipsw FILE --osos DECRYPTED_FILE --aupd DECRYPTED_BODY`
for 2.0.5. Historical 2.0.1/2.0.4 programs require an explicit `--target`;
restore their analysis from Git history or use `--fresh` with preserved plaintext
inputs. Local historical exports are ignored by Git.
Preparation is offline and requires supported plaintext firmware. Import verifies
a temporary project before publishing it and requires a new destination directory.
Save and close Ghidra before exporting. Use `--analysis DIR` for a separate
annotation directory. Logs are in `.build/ghidra-*.log`; all tools expose `--help`.

## Credits

- [Rockbox](https://github.com/Rockbox/rockbox) contributors: the bootloader,
  dual-boot installer and uninstaller, and hardware drivers used by the USB
  helper.
- [wInd3x](https://github.com/freemyipod/wInd3x) by Serge “q3k” Bazanski:
  the BootROM exploit, DFU protocol, and payload assembler code ported from Go
  to Rust in `reprise-device`, including `payload.rs` and `dfu.rs`.

## Support

♥ [Support on Ko-fi](https://ko-fi.com/lgreitis). Help fund my questionable iPod purchases.
