<h1 align="center">RenewOS</h1>

<p align="center">Custom firmware for the iPod classic 6G, 6.5G and 7G. Apple’s player with FLAC and Rockbox library support.</p>

<p align="center">
  <img src="showcase/themes/original-home.png" width="32%" alt="Home in Original dark mode">
  <img src="showcase/renewos/now-playing.png" width="32%" alt="The Pot by TOOL playing in Original">
  <img src="showcase/renewos/cover-flow.png" width="32%" alt="Flower of the soul by Liana Flores in Paper Cover Flow">
</p>

<p align="center">
  <a href="https://github.com/gabrielchantayan/RenewOS/releases">Downloads</a> ·
  <a href="#install">Install</a> ·
  <a href="#features">Features</a> ·
  <a href="showcase/renewos/README.md">Screenshots</a> ·
  <a href="showcase/themes/README.md">Themes</a> ·
  <a href="CHANGELOG.md">Changelog</a>
</p>

## Install

1. Back up your music. Use a standard iPod disk layout with FAT32 or clean, case-insensitive HFS+.
2. Download the [RenewOS Installer](https://github.com/gabrielchantayan/RenewOS/releases). Select Apple’s `iPod_38.2.0.5.ipsw` for any supported model. Never use firmware built for another iPod.
3. Follow the prompts to install or upgrade. Use the installer for the first upgrade from RepriseOS or an older RenewOS build: the firmware, bootloader and required system image must change together. Keep your backup until you've tested a cold boot and playback.

RenewOS includes the interface, codecs, library, audio controls and USB tools. You can remove every optional extension and still use the player. Don't install the old RenewOS or Appearance extension.

RenewOS opens by default. Choose **Settings → System → UI Mode → Classic** to switch interfaces. Select **Use RenewOS** to return.

| Hold at startup | Boot into |
| --- | --- |
| Menu or the Hold switch | Original Apple firmware |
| Play/Pause | Rockbox, if installed |
| Previous | [RenewOS without optional extensions](docs/boot.md) |
| Previous + Next | Minimal recovery without the system image or extensions |

## Features

### Music

- **Formats:** FLAC, MP3, AAC and Apple Lossless. No copying or conversion.
- **Rockbox:** Browse folders with or without iTunes. Scans follow Rockbox paths and `database.ignore` / `database.unignore` markers. Music, Rockbox files and the Apple index stay untouched.
- **Browse:** Cover Flow, artists, album artists, albums, songs, genres and playlists. Album Artist keeps guest tracks together.
- **Artwork:** Embedded images first, then album folders. [Artwork caching](docs/memory.md) saves memory. Up to 65,535 tracks, depending on available memory.
- **Playlists:** M3U, M3U8 and automatic lists for compilations, decades, lossless music, long tracks and missing artwork.
- **Random picks:** Artist, album artist, album, genre, playlist or song. **Random Album** also works within one artist.
- **Sorting:** Order Cover Flow, albums, an artist’s albums and songs separately. Saved playlists keep their order.
- **Music → Explore:** Turn the wheel to search by the first letters of a title, artist or album, or browse folders from the scanned library. Hold **Center** in a list to jump to a letter.
- **Listening:** Favorites and bookmarks work without listening history. Turn history on in **Explore → Listening** for play counts, recent albums and resume positions. This is separate from scrobbling.
- **Library Health:** Check how many Apple and shared songs were found, whether a scan was incomplete, and how much time went into reading the cache, walking folders and importing tracks.

### Audiobooks and podcasts

On first boot or upgrade, RenewOS creates missing `/Music`, `/Audiobooks`, `/Podcasts`, `/Playlists` and `/Recordings` folders at the root. Existing folders and files stay in place. Rockbox scan paths and ignore markers still apply.

- **Audiobooks:** Try `/Audiobooks/Author/Book/01.mp3` or an unprotected M4B. Choose a file or embedded chapter, or press **Play** on a book to continue.
- **Settings → Playback → Audiobooks:** Browse by **Author** or choose **All Books** for one alphabetical list. **Show Completion** displays progress beside each book. If file lengths are missing, a partially played book shows **In Progress** instead of a percentage.
- **Now Playing:** **Progress Bar** switches the bar and both times between **Chapter** and **Book**. **Chapter Info** shows the current number and title when available. Files count as chapters in a multi-file book without chapter markers. A single file without markers keeps its usual progress bar. **Missing Cover** hides or shows the placeholder, not actual covers.
- **Chapter navigation:** Tap **Next** to jump to the next chapter. **Previous** restarts the current chapter, or goes back one if you’re in the first three seconds. At the edges of a file, the usual track controls apply.
- **Chapter list:** Hold **Center** in Now Playing, scroll to a chapter and press **Center** or **Play** to jump. **Menu** returns without seeking. If a book has both files and embedded chapters, **Book Files** switches to the file list. Set **Hold Center** to **Queue** to restore the queue shortcut. Custom Button Shortcuts take priority.
- **Podcasts:** Put episodes in `/Podcasts/Show/`. Open a show to see episodes newest first when dates are available. Both libraries remember progress without listening history.
- **Playback Speed:** Press **Center** twice in Now Playing, or open **Settings → Playback → Playback Speed**. Choose 0.5× to 2× in 0.25× steps. The choice applies to books and podcasts, not songs.

### Playback and queue

- **Now Playing:** Album art, lossless badge, elapsed and remaining time. Turn the wheel for volume. Press **Center** first to seek.
- **Play Mode:** Stop after one album or continue to the next. Shuffle songs or albums. Repeat one or all.
- **Queue:** Open from Home or hold **Center** in Now Playing (except when assigned to audiobook chapters). Select a track to jump to it. Hold **Center** to remove any track except the current one.
- **Song Options:** Hold **Center** on a song, or choose **Explore → Current Song**. Open its album or artist, check file details, mark it as a favorite, or view lyrics and chapters when available.
- **Saved Playlists:** Save a queue, including repeats and your position. Manage your lists in **Explore → Saved Playlists**. [Transfer playlists](tools/renew_playlists.py) as M3U8 without moving the songs.

Hold **Center** on a song, album, artist, genre, playlist or Cover Flow card:

| Action | What it does |
| --- | --- |
| Queue | Play once. |
| Add to Playlist | Keep in the current list. Saved playlists stay unchanged. |
| Next, Last, Shuffled | Choose where to insert the selection. |
| Replace | Replace upcoming tracks. |

### Settings

All seven categories fit on one screen. **Playback** includes shuffle, repeat, play mode, speed, audiobooks and the sleep timer. **Sound** groups EQ and volume controls. **Library** contains sorting, library health, scrobbling and the playback log. **System** includes About, language, date and time, USB, radio region, UI mode and reset.

### Appearance and controls

<p align="center">
  <img src="showcase/simulator/ocean-appearance.png" width="32%" alt="Ocean appearance settings in the simulator">
  <img src="showcase/simulator/blossom-music.png" width="32%" alt="Blossom Music menu in the simulator">
  <img src="showcase/simulator/ember-settings.png" width="32%" alt="Ember settings in the simulator">
</p>

- **Appearance → Themes:** Browse [18 landscapes and nine originals](showcase/themes/README.md). Center applies a theme. Press Play to customize, Center to change a setting, Play to preview, and Menu to go back. Landscapes can use different light and dark modes for menus and Now Playing. You can also create a theme with your own artwork in the installer.
- **Menus:** Customize or reset Home and Music separately. Settings stays on Home. Music keeps at least one item.
- **Language:** Set both interfaces together. Armenian (Հայերեն) and Vietnamese (Tiếng Việt) change only RenewOS.
- **Click Wheel:** Set sensitivity, acceleration and its starting speed. Enable paging or wraparound. Send clicks to the speaker, headphones, both or neither.
- **Button Shortcuts:** Reassign long presses on all five buttons. Defaults: **Menu** for Home, **Play/Pause** for Now Playing and **Center** for actions.
- **Fast browsing:** Hold **Previous** or **Next** in Cover Flow or a music list to jump by letter, year or date, depending on sort order. Keep holding to accelerate. Custom button shortcuts take priority. Tap to move one album in Cover Flow.
- **Display & Motion:** Set brightness and backlight timeout, reduce animation or set an idle delay for returning to Now Playing. Turn on **Screen Off on Lock** to switch the backlight off as soon as you slide Hold to lock. Unlocking uses your usual backlight setting.
- **Appearance:** Schedule light and dark modes with **Automatic Mode**. **Custom Style** lets you select a [palette or font](tools/build_renew_style.py) independently of the built-in themes.
- **System → Date & Time:** Set the date, time zone, 24-hour clock and time in the title bar.

### Sound and device

- **Volume:** Keep the native curve or use Perceptual for finer control at low levels.
- **Volume Limit:** Set a cap, lock it with a combination or use the EU limit. A 0% cap mutes playback.
- **EQ:** Choose a preset or tune five bands live. Save different profiles for up to four pairs of headphones.
- **Audio Processing:** ReplayGain is off by default. Choose Track or Album to use gain tags when available.
- **Playback settings:** Sound Check, audiobook and podcast speed, and radio region.
- **About:** Library and media counts, storage by category, device and accessory details. **RenewOS Info** shows firmware details and system status.

### Logging, USB and extensions

- **Last.fm Scrobbling:** Import plays and skips from `/.scrobbler.log` with a desktop scrobbler. Nothing uploads automatically.
- **Playback Log:** Include podcasts or audiobooks. Choose Scrobbler format or a detailed log with custom columns and ordering.
- **USB Mode:** Choose **Charge Only** to keep listening or **Mass Storage** to transfer files. Hold any wheel button while connecting to override the mode once.
- **USB Debug:** File transfers, screenshots, remote controls and restarts.
- **Classic:** File details and editable Up Next are built in. Optional extensions add homebrew apps and games and [accessories without Apple’s authentication chip](docs/iap-auth.md).

## Development

[Build the installer](tools/build_renew_installer.py) · [Host tools](host/README.md) · [Extension SDK](rvx-sdk/README.md) · [App and game SDK](eapp-sdk/README.md) · [Firmware notes](docs/README.md)

Use `python3.11 tools/renew_release.py --plan` to select a version. From a clean checkout with the dated changelog, run `python3.11 tools/renew_release.py VERSION.HOTFIX` on macOS to tag and build a local candidate. It does not push the tag or publish a release. Tag CI checks the RenewOS bundle; it does not sign or promote it.

`python3.11 tools/renew_release.py VERSION.HOTFIX --publish` tags, signs and publishes. To check device evidence, copy `build/renew-installer-release/classic/candidate.json` to a private `device.json`, add the [device observations](tools/renew_acceptance.py) for that exact build and pass `--evidence /path/to/device.json`. Test without optional extensions and with both Rockbox-only and mixed Apple/Rockbox libraries. Verify that music, playlists, scan markers, Rockbox files and the Apple index inventory are unchanged. Review the actual screens, playback, cold boot, recovery and timings. Keep captures and logs out of public uploads.

## Credits

RenewOS is a fork of [RepriseOS](https://github.com/RepriseOS/repriseos). [Support the original team on Ko-fi](https://ko-fi.com/lgreitis).

- [Rockbox](https://github.com/Rockbox/rockbox): bootloader, dual-boot installer and uninstaller, and USB helper drivers.
- [wInd3x](https://github.com/freemyipod/wInd3x) by Serge “q3k” Bazanski: BootROM exploit, DFU protocol and payload assembler ported to Rust in `renewos-device`.
