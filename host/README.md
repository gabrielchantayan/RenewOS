# RenewOS host tools

Rust libraries and CLI for iPod firmware and device operations.
See [current hardware support](../README.md).

- `renewos-device`: DFU checks, NOR backups, AES decryption, storage inspection,
  verified file uploads, and bootloader installation.
- `renewos-bundle`: signed downloads, local ZIP loading, IPSW/AUPD preparation,
  and firmware assembly.
- `renewos-cli`: the `renewos` command for device and bundle operations.

Requires Rust, libusb, and pkg-config. Run from `host/`:

```sh
cargo run -- --help
cargo run -- devices
cargo run -- check
cargo run -- nor-dump --output nor.bin
cargo run -- mac-dfu-guard
cargo run -- debug info
cargo run -- firmware inspect --ipsw /path/to/firmware.ipsw
cargo run -- firmware extract --ipsw /path/to/firmware.ipsw --output osos.img1
cargo run -- decrypt --input osos.img1 --output osos-body.bin
cargo test --workspace -j 8
```

Device commands other than `debug` use BootROM DFU. Select an iPod with
`--device BUS:ADDRESS`; use `--json` for machine-readable results.
Decryption outputs the IMG1 body with AES padding. Raw ciphertext accepts
`--skip-bytes`, `--offset`, and `--size`.

On macOS, `AMPDevicesAgent` sends Apple's recovery image to an iPod in BootROM
DFU, which leaves it in recovery mode. The agent and Finder's
`AMPDeviceDiscoveryAgent` skip devices while their `ignore-devices` user default
is true, so DFU commands set it in both domains while they run and put the
previous values back afterwards. The previous values go to `mac-dfu-guard.plist`
under the shared application support directory used by earlier installers. A lock on
`mac-dfu-guard.lock` marks a live session, and a start restores a marker whose
lock is free. A restore only touches keys that are still `true`. The iPod is
unprotected between commands and while it enters DFU, so run
`renewos mac-dfu-guard` in a second terminal first and stop it with Ctrl-C when
done. Only one holder exists at a time; DFU commands refuse to run while the
desktop installer holds the keys.

## USB Debug

`renewos debug` talks to the built-in USB Debug service over vendor control
requests in normal mode. `renewos debug --help` lists the commands.
Turn on Debugging in Settings > System > USB Debug first (Settings > USB Debug in Classic).
The iPod does not answer while it is off. While Debugging is on, its Disk Mode setting takes precedence over
Settings > System > USB Mode. Disk Mode in USB Debug, or
`renewos debug disk-mode on`, lets a computer mount the iPod. Turning it off
does not eject a mounted disk; safely eject it on the computer.

Turn Disk Mode off for file transfers. `get` accepts `/RenewOS/` and, for
baseline reads, `/Reprise/`, `/Revola/` and `/.scrobbler.log`. Writes require
verified readback and cannot target a legacy tree or `/RenewOS/Previous/`.
User files formerly under `/Reprise/Data/Extensions/renewos/` now live in
`/RenewOS/Data/`. Examples (local outputs must not already exist):

```sh
renewos debug get /Reprise/boot_stage.txt baseline.txt
renewos debug library-timing --baseline baseline.txt --json
renewos debug install library.db /RenewOS/Data/library.db
renewos debug install renewos.bin /RenewOS/Firmware/renewos.bin --system system.rsi --reset
```

For the last command, use files from the same build. Omit `--system` only
when the installed system matches the firmware. The host verifies the indexed
services, the active loader and each upload before writing `active.bin` last.
A single-file update to `system.rsi` must match the installed firmware. Keep
power connected; a failed transfer may require repair in the desktop installer.
`debug extensions` lists optional RVXs only, not the built-in shell or services.

| Command | Limits |
|---|---|
| `scroll` | injects wheel movements, not exact row counts; it synchronises against Apple's wheel state and refuses firmware other than the pinned image |
| screen parsing, `goto` | describe and navigate the current UI; a screen check and a later input are not atomic. Scrolling Now Playing changes volume |
| `time-site` | stops timing after success or failure; if the stop is not acknowledged the command fails and warns that timing may still be active |
| `library-timing` | reads the current boot log, or a saved stage log with `--boot-json`. Compare a matching library with `--baseline`; exceeding either budget exits 2. |
| `wait --until stable` | requires two matching screenshots; exits 2 on timeout rather than reporting the last image as stable. |

Use `renewos debug library-timing --budget-ms 30000 --menu-budget-ms 70000 --json` after a cached boot and USB reload. Compare the same player, tracks and cache state. Stage durations overlap; do not sum them.

The wheel addresses and display offsets in
`crates/renewos-device/src/debug/symbols.rs` come from the firmware header.
Regenerate them from the repository root after the header changes, and never
edit them by hand:

```sh
python3 tools/debug_symbols.py rvx-sdk/osos-2.0.5.h
```

## Bundles and DFU transfers

Build the upload helper with [`usb-helper/build.py`](../usb-helper/build.py).
`upload` accepts `--helper DIR` or `--bundle DIR --key FILE`; `bundle` provides
`inspect`, `sign`, `fetch`, and `assemble`. Key files contain hex-encoded keys.

RenewOS release bundles require installer 0.4.0 or later. The default install
uses `/RenewOS/Firmware/{renewos.bin,loader.bin,active.bin}`, a single
`/RenewOS/System/system.rsi` and `/RenewOS/Themes/renew-dark.rvt`. Homebrew and
iAP authentication bypass are optional; neither is needed for startup.
`bundle assemble` emits the personalized firmware pair, `active.bin`, the
NOR installer and an assembly report. The system and theme are release assets;
a local build places them under `build/renew-ui/RenewOS/`.

Use the desktop installer for a first installation or recovery. A developer
DFU firmware `upload` takes exactly the five default files above, with
`--overwrite`, the marker last, and a current migration helper. The host checks
the firmware/system pairing, personalized loader and activation checksums
before preparing the disk. It uploads the marker separately after verified DFU
return. Ordinary data uploads do not activate firmware or change the bootloader.
The RenewOS uninstaller leaves `/Reprise/` and `/Revola/` intact.

Offline input replay uses `RENEWOS_ASSEMBLY_ROOT` with preserved 2.0.5 inputs.
ZIP replay additionally takes `RENEWOS_TEST_IPSW`, `RENEWOS_TEST_PACKAGE`,
`RENEWOS_ASSEMBLY_BUILD`, and optionally `RENEWOS_TEST_NOR` for another device.
Schema 2 bundles target Classic hardware independently of its original Apple
firmware. OSOS and AUPD come from 2.0.5; NOR supplies the device identity.

GPL-3.0-only; see [COPYING](COPYING). DFU code derives from
[wInd3x](https://github.com/freemyipod/wInd3x) by Serge “q3k” Bazanski;
the helper uses [Rockbox](https://github.com/Rockbox/rockbox) drivers.
