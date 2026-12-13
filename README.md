<h1 align="center">RenewOS</h1>

<p align="center">Custom firmware for iPod classic 6G, 6.5G and 7G. Apple’s player, with FLAC and Rockbox library support.</p>

<p align="center">
  <img src="showcase/themes/original-home.png" width="32%" alt="Home in Original dark mode">
  <img src="showcase/renewos/now-playing.png" width="32%" alt="The Pot by TOOL playing in Original">
  <img src="showcase/renewos/cover-flow.png" width="32%" alt="Flower of the soul by Liana Flores in Paper Cover Flow">
</p>

<p align="center">
  <a href="https://github.com/gabrielchantayan/RenewOS/releases">Downloads</a> ·
  <a href="#install">Install</a> ·
  <a href="showcase/renewos/README.md">Screenshots</a> ·
  <a href="showcase/themes/README.md">Themes</a> ·
  <a href="CHANGELOG.md">Changelog</a>
</p>

## Install

1. Back up your music. Use a standard iPod disk layout with FAT32 or clean, case-insensitive HFS+.
2. Download the [RenewOS Installer for macOS](https://github.com/gabrielchantayan/RenewOS/releases). Open it and select Apple’s `iPod_38.2.0.5.ipsw` for any supported model. Never use firmware from another iPod.
3. Follow the installer prompts to install or upgrade. If upgrading from RepriseOS, leave the standalone Appearance extension disabled.

RenewOS starts by default. Choose **Settings → UI Mode → Classic** to switch interfaces. Select **Use RenewOS** to return.

At startup, hold **Menu** for Apple firmware or **Play/Pause** for Rockbox if installed. [Startup and recovery](docs/boot.md)

## Music

- Play FLAC, MP3, AAC and Apple Lossless without copying or converting files.
- Browse Rockbox folders with or without iTunes. RenewOS follows Rockbox scan paths and `database.ignore` / `database.unignore` markers. Your music, Rockbox files and Apple index stay untouched.
- Browse by **Album Artist** or pick **Random Album** under an artist. Artwork comes from embedded images first, then the album folder.
- Open M3U and M3U8 playlists. **Lossless** and **Compilations** appear automatically for matching tracks.
- Sort songs, albums, albums by artist and Cover Flow separately. Saved playlists keep their order.
- [Large libraries](docs/memory.md) share artwork to save memory. The limit is 65,535 tracks, memory permitting.

## Queue

Hold **Center** on a song, album, artist, genre, playlist or Cover Flow card.

| Action | Result |
| --- | --- |
| **Queue** | Play the selection once. |
| **Add to Playlist** | Keep it in the current list without editing saved playlists. |
| **Next**, **Last**, **Shuffled** | Choose where to insert it. |
| **Replace** | Replace the upcoming tracks. |

Open **Queue** from Home or hold **Center** in Now Playing. Select a song to jump to it. Hold **Center** to remove a song that isn’t playing.

**Settings → Play Mode** stops after one album or continues to the next.

## Appearance and controls

<p align="center">
  <img src="showcase/simulator/ocean-appearance.png" width="32%" alt="Ocean appearance settings in the simulator">
  <img src="showcase/simulator/blossom-music.png" width="32%" alt="Blossom Music menu in the simulator">
  <img src="showcase/simulator/ember-settings.png" width="32%" alt="Ember settings in the simulator">
</p>

- **Appearance:** [Nine themes](showcase/themes/README.md), eleven accents, light or dark mode, high contrast, and solid or blurred artwork backgrounds.
- **Main Menu and Music Menu:** Hide entries or reset each menu. Settings stays on Home. Music keeps at least one item.
- **Language:** Changes both interfaces. Armenian (Հայերեն) applies only to RenewOS.
- **Click Wheel:** Adjust sensitivity, acceleration and its starting speed. Enable paging or wraparound. Send clicks to the speaker, headphones, both or neither.
- **Button Shortcuts:** Reassign long presses on all five buttons. By default, hold **Menu** for Home, **Play/Pause** for Now Playing or **Center** for actions.

## Sound and extensions

- **Device → Volume:** Set a limit or choose the perceptual curve for finer control at low volume. A 0% limit mutes with RenewOS. Without the extension, the minimum limit is about 10%.
- **EQ → Custom:** Adjust five bands during playback with the Equalizer extension.
- **Last.fm Scrobbling:** Import plays and skips from `/.scrobbler.log` with a desktop scrobbler. Nothing uploads automatically.
- **Extensions → USB Mode:** Choose **Charge Only** to keep listening or **Mass Storage** to transfer files. Hold any wheel button while connecting to override the mode once.
- **USB Debug:** Transfer files, capture screens and restart the iPod.
- **Classic extensions:** File details, editable Up Next, apps, games, EU volume controls and support for accessories without Apple’s authentication chip.

## Development

[Build the installer](tools/build_renew_installer.py) · [Host tools](host/README.md) · [Extension SDK](rvx-sdk/README.md) · [App and game SDK](eapp-sdk/README.md) · [Firmware notes](docs/README.md)

## Credits

RenewOS is a fork of [RepriseOS](https://github.com/RepriseOS/repriseos). [Support the original team on Ko-fi](https://ko-fi.com/lgreitis).

- [Rockbox](https://github.com/Rockbox/rockbox): bootloader, dual-boot installer and uninstaller, and USB helper drivers.
- [wInd3x](https://github.com/freemyipod/wInd3x) by Serge “q3k” Bazanski: BootROM exploit, DFU protocol and payload assembler ported to Rust in `reprise-device`.
