# RenewOS Installer

Desktop app for installing RenewOS and managing themes and optional extensions on an iPod Classic.
It verifies the firmware, backs up NOR/SysCfg and installs the bootloader, firmware,
companion loader, system image and theme together. Installing or updating RenewOS
does not install extensions. No extensions are needed to boot or play music.
All supported models use Apple firmware **2.0.5** as the base.

## Compatibility

- iPod Classic 6G, 6.5G and 7G.
- FAT32 or clean, case-insensitive HFS+ on a supported iPod disk layout.

## Install

The installer uses your computer’s language. To change it, choose **Language**
in the sidebar before you start. This also changes the spoken DFU instructions,
not the language on your iPod.

Check [GitHub releases](https://github.com/gabrielchantayan/RenewOS/releases)
for RenewOS Installer. Choose **Install RenewOS** or **Update RenewOS** and select
**`iPod_38.2.0.5.ipsw`** for any supported model, even if the iPod runs older
Apple firmware. The installer verifies the included RenewOS package without
downloading firmware. Official signed
installers can also check for a newer installer. Local builds run offline.
Updates preserve your preferences. Legacy installations remain on disk for rollback.

To enter DFU mode, plug in your iPod and unlock the Hold switch. Hold down **Menu**
and the **center button** as your iPod restarts. Release both buttons when you hear
or see **“Let go now.”** This usually takes about 12 seconds. It’s normal for the
screen to stay black in DFU mode.

Cancel during checks, decryption or hashing. Once the first write starts,
keep the iPod connected until the operation finishes. If a transfer fails,
do not boot RenewOS with a partial set of files. Choose **Repair RenewOS**
and re-enter DFU. If the bootloader handoff has started, wait for the restart
before entering DFU again.

On Linux, the Debian and RPM packages include `70-renewos.rules`. If the app
asks to enable USB access, authorize the request with your desktop's polkit
agent. If necessary, install `src-tauri/linux/70-renewos.rules` in
`/etc/udev/rules.d/` as root, run `udevadm control --reload-rules` and reconnect
the iPod.

On macOS, the installer keeps the system from moving the iPod out of DFU mode
while the DFU, checks and installation screens are shown: it sets the
`ignore-devices` user default of `AMPDevicesAgent` and `AMPDeviceDiscoveryAgent`
and puts the previous values back afterwards, or on the next start after a
crash. Other Apple devices are also ignored by those agents while it is set.
When the keys cannot be set, the session log says so and the install goes on.

## Uninstall

Choose **Restore Original Firmware** and follow the DFU instructions. The installer
restores Apple's bootloader and deletes RenewOS, its extensions and their
settings; your music stays. Choose to keep the files to restore only the
bootloader and preserve your settings for a later install. You can cancel
until file removal or the bootloader handoff starts.

## Device diagnostics and recovery

Mount a working RenewOS iPod and choose **Device diagnostics**. This offline
check reads the firmware hashes, extension requirements and library snapshot
checksums without changing the iPod. After testing a boot, confirm that it
worked to save a recovery point on this computer. The activated firmware, loader,
system image and theme must match a verified installation from this computer.

Choose **Repair RenewOS**, select the Apple firmware and complete the DFU checks.
Choose **Repair interrupted update** to reactivate verified previous files on
the iPod if the update did not finish. **Restore confirmed RenewOS** restores
the firmware, loader, system image and theme from a recovery point on this
computer. Neither option replaces the bootloader or rolls back extensions.
Choose **Reinstall RenewOS** to install the selected package instead.
Check extension compatibility after a repair.

## Manage themes

Mount a RenewOS iPod and choose **Manage Themes**. Pick a preset or create a
theme with your own artwork. Choose **Apply theme**, then restart your iPod.
You can also choose a theme during the first installation.

## Manage extensions

Connect your iPod running RenewOS and let the volume mount. Choose **Manage
Extensions** to install, update or remove Homebrew and iAP Auth Bypass from
the included package. You can also install trusted local `.rvx` extensions and
homebrew game ZIPs. Choose **Restart iPod** to load your changes. The system
interface, library and codecs are not removable extensions.

## Development

Built with Tauri and React. Requires Python 3.11+, Node.js, pnpm, Rust, the Tauri platform
prerequisites, libusb, and pkg-config. Cargo uses the local Rust crates in
`host/crates`. Build the installer from the RenewOS checkout with
`tools/build_renew_installer.py` to include the firmware package and its checksum.
To work on the in-tree app without bundled firmware, run these commands from `installer/`:

```sh
pnpm install --frozen-lockfile
pnpm tauri dev
```

## Build and check

```sh
pnpm check
cargo test --manifest-path src-tauri/Cargo.toml --locked -j 8
```

The About screen shows `COPYING` and `src-tauri/THIRD-PARTY-LICENSES`, which lists the licence of every third-party Rust crate and npm package the app ships, plus libusb and the Windows WebView2 loader. Regenerate it after changing dependencies and check the licence policy:

```sh
python3 scripts/third_party.py   # needs cargo-about 0.8.4 and pnpm install
cargo deny --manifest-path src-tauri/Cargo.toml --locked check licenses
```

## Support

[Support the original installer author on Ko-fi](https://ko-fi.com/lgreitis).
