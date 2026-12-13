<h1 align="center">RenewOS</h1>

<p align="center">
  <strong>A new interface for the iPod classic, built on Apple’s original music player.</strong><br>
  Play FLAC, share music with Rockbox, and choose what plays next without stopping the song.
</p>

<p align="center">
  <img src="showcase/themes/paper-home.png" width="32%" alt="Home in Paper with Music selected">
  <img src="showcase/renewos/now-playing.png" width="32%" alt="Hello again by Liana Flores playing in Paper">
  <img src="showcase/renewos/cover-flow.png" width="32%" alt="Paper Cover Flow with Flower of the soul by Liana Flores selected"><br>
  <sub>Paper in the simulator · Home, Now Playing and Cover Flow</sub>
</p>

<p align="center">
  <a href="#getting-started">Getting started</a> ·
  <a href="showcase/renewos/README.md">Screenshots</a> ·
  <a href="showcase/themes/README.md">Theme gallery</a> ·
  <a href="https://github.com/gabrielchantayan/RenewOS/releases">Releases</a>
</p>

RenewOS is a fork of [RepriseOS](https://github.com/RepriseOS/repriseos) for the **iPod classic 6G, 6.5G, and 7G**. It keeps Apple’s playback system and familiar click-wheel controls. You can switch back to the Classic interface or boot the original Apple firmware.

## What’s new compared with stock iPod OS?

### One library for iTunes and Rockbox

Stock iPod OS expects music in Apple’s sync database. RenewOS also finds music in your folders automatically, even if you’ve never synced with iTunes. It follows Rockbox’s configured scan paths and `database.ignore` / `database.unignore` markers.

- **Play the original files.** FLAC joins MP3, AAC, and Apple Lossless. No copying or conversion is needed, and RenewOS leaves your music, Rockbox files, and Apple library index untouched.
- **Browse by Album Artist.** Find a whole album under its main artist, even when individual songs feature guests. RenewOS looks for embedded artwork first, then files like `cover.jpg` in the album folder.
- **Bring your playlists.** Open M3U and M3U8 files, or browse the automatic **Lossless** and **Compilations** lists when your library has matching tracks.
- **Pick at random without turning on Shuffle.** Open an artist and choose **Random Album** to pick from just their records. Press Menu to go back and roll again.

### Choose what plays next

Hold **Center** on a song, album, artist, genre, playlist, or Cover Flow card. Choose **Queue** to play it once, or **Add to Playlist** to keep it in the current playing list. Neither changes your saved playlist files.

| If you want to… | On the iPod |
| --- | --- |
| Hear a selection next, last, or somewhere in between | Choose **Next**, **Last**, or **Shuffled** in the insertion menu. **Replace** swaps out the upcoming tracks. |
| See what’s coming up | Open **Queue** from Home or hold **Center** in Now Playing. Tap a track to jump to it or hold **Center** to remove a track that isn’t playing. |
| Keep listening after an album ends | Set **Settings → Play Mode** to **Continue** for the next album in the list, or **Album Only** to stop. |

### Change the look and feel

<p align="center">
  <img src="showcase/themes/paper-appearance.png" width="32%" alt="Paper’s light Appearance menu with an amber accent">
  <img src="showcase/themes/ember-now-playing.png" width="32%" alt="Now Playing in Ember with a coral progress bar">
  <img src="showcase/themes/lagoon-cover-flow.png" width="32%" alt="Cover Flow in Lagoon on a seafoam background"><br>
  <sub>Simulator previews: Paper · Ember · Lagoon</sub>
</p>

Choose one of [nine presets](showcase/themes/README.md) in **Settings → Appearance**. Mix light or dark mode with any of eleven accent colours, turn on high contrast, and choose a solid background or blurred album art behind Now Playing.

- **Main Menu and Music Menu:** Under **Settings**, show or hide entries and reset each menu independently. Settings always stays on Home, and at least one item stays visible in Music.
- **Language:** Choose an iPod language in **Settings → Language** to change both interfaces. Choose **Հայերեն** for Armenian in RenewOS only. Switching back to Classic keeps your previous iPod language.
- **Click Wheel:** Adjust sensitivity, acceleration, and when it kicks in. Scroll by page or wrap from the end of a list to the beginning. Send clicks to the speaker, headphones, both, or neither.
- **Button Shortcuts:** By default, hold **Menu** for Home, **Play/Pause** for Now Playing, or **Center** for actions. Reassign long presses on all five buttons, including Previous and Next.

### Sound and sorting

- **Volume:** Under **Settings → Device**, adjust playback volume or set a separate **Volume Limit**. Both reach mute at 0%. A 0% limit requires the RenewOS extension; without it, the iPod enforces its native minimum of about 10%. Choose **Volume Curve → Perceptual** for finer wheel steps at quiet levels. This changes the controls, not the loudness of individual songs.
- **Equalizer:** With the Equalizer extension enabled, open **Settings → EQ → Custom** to tune five bands and hear changes as you turn the wheel.
- **Sorting:** Open **Settings → Device → Sort By** or **Settings → Extensions → Sorting** to choose separate orders for Cover Flow, Albums, albums within an artist, and Songs. Saved playlists keep their file order.

### Listening history, USB, and extensions

<p align="center">
  <img src="showcase/renewos/click-wheel.png" width="32%" alt="Click Wheel settings for sensitivity, acceleration, wraparound, and paging">
  <img src="showcase/renewos/playback-log.png" width="32%" alt="Playback Log in Scrobbler format with separate podcast and audiobook options">
  <img src="showcase/renewos/extensions.png" width="32%" alt="Extensions menu with USB Mode, Sorting, Playback Log, and USB Debug">
</p>

- **Last.fm scrobbling:** Turn on **Settings → Last.fm Scrobbling** to log plays and skips. Import `/.scrobbler.log` with a desktop scrobbler. The iPod doesn’t sign in or upload automatically.
- **Charge Only:** Keep listening and browsing while connected to a computer. Choose **Mass Storage** for file transfers under **Settings → Extensions → USB Mode**. Hold any wheel button while plugging in to switch modes for just that connection.
- **Classic extras:** The bundled extensions add file details, an editable **Up Next** list, and homebrew apps and games. There are also controls for the EU volume limit and support for accessories without Apple’s authentication chip.
- **Large libraries:** RenewOS [shares duplicate artwork and adjusts memory use](docs/memory.md) for hard drives and flash storage. The RenewOS interface supports up to 65,535 tracks; actual capacity depends on available memory.

## Getting started

1. **Check your iPod.** You’ll need a supported Classic with a standard iPod disk layout and either FAT32 or clean, case-insensitive HFS+. Back up your music before installing firmware.
2. **Use the RenewOS Installer.** Check [Releases](https://github.com/gabrielchantayan/RenewOS/releases) for a macOS build. Supply Apple’s `iPod_38.2.0.5.ipsw` for all three generations and follow the installer’s prompts. Never copy firmware built for another iPod.
3. **Start normally** to open RenewOS. To change just the interface, choose **Settings → UI Mode → Classic**. Select **Use RenewOS** to switch back.

To start a different system, hold **Menu** at boot for the original Apple firmware or **Play/Pause** for Rockbox if installed. See [startup and recovery](docs/boot.md) for more options.

## For developers

[Build the installer](tools/build_renew_installer.py) · [USB Debug and host tools](host/README.md) · [Write an extension](rvx-sdk/README.md) · [Build an app or game](eapp-sdk/README.md) · [Firmware notes](docs/README.md)

## Credits

- [The RepriseOS team](https://github.com/RepriseOS): for getting a lot of the hard part out of the way and providing a solid base for this fork
- [Rockbox](https://github.com/Rockbox/rockbox) contributors: the bootloader,
  dual-boot installer and uninstaller, and hardware drivers used by the USB
  helper.
- [wInd3x](https://github.com/freemyipod/wInd3x) by Serge “q3k” Bazanski:
  the BootROM exploit, DFU protocol, and payload assembler code ported from Go
  to Rust in `reprise-device`, including `payload.rs` and `dfu.rs`.

## Support

I have a stable-enough job; development is funded by my own personal cash. However, please do [support the upstream authors on Ko-fi](https://ko-fi.com/lgreitis). Help fund their questionable iPod purchases.
