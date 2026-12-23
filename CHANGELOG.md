# Changelog

Notable changes to RenewOS follow [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).
Releases use `VERSION.HOTFIX`: a new version starts at `.0`, and fixes for that version increment the second number.

## [Unreleased]

## [4.0] - 2026-12-23

### Added

- **Settings → Display & Motion → Screen Off on Lock** turns off the backlight immediately when you lock the iPod. It’s off by default.

### Changed

- Settings now fits on one screen: Playback, Sound, Display & Motion, Appearance, Controls, Library and System. Find themes under **Appearance → Themes** and switch to Classic under **System → UI Mode**.
- In audiobooks, **Next** skips to the next chapter. **Previous** restarts the current chapter, or goes back one if you press it in the first three seconds.
- Audiobooks and podcasts use smoother transitions at speeds above 1× to reduce robotic-sounding speech.
- Use the RenewOS Installer to upgrade the firmware and system image together. Existing backlight settings still apply when you unlock the iPod.

## [3.0] - 2026-12-14

### Added

- **Settings → Appearance** now includes 18 landscapes and nine originals. Press Play to customize a theme or preview its settings. Choose or create a theme with your own artwork in the installer.
- In **Settings → Audiobooks**, choose author groups or all books, show completion, switch between chapter and book progress, show chapter details and hide missing covers. Hold Center in Now Playing to jump to a chapter or file.
- The RenewOS Installer now has a Snow Leopard interface, direct setup, localized spoken cues when an iPod enters DFU mode and 23 languages. The iPod adds Vietnamese alongside the RenewOS-only Armenian option.

### Changed

- RenewOS now includes the interface, audio controls, codecs, library and USB Debug. Use the installer to upgrade: the firmware, bootloader and system image must change together. Copying individual extensions no longer updates these features, and remove the old RenewOS or Appearance extension.
- New installations use `/RenewOS/`. Hold Previous at startup to skip optional extensions, or Previous and Next together for minimal recovery.

## [2.0] - 2026-12-14

### Added

- Browse Audiobooks and Podcasts from Home as separate libraries with books by author and shows by date. Resume automatically, keep played state and save bookmarks without adding listening history.
- Press Center twice during audiobook or podcast playback to choose 0.5× to 2× speed in 0.25× steps. Music keeps normal pitch and speed.
- RenewOS creates missing Music, Audiobooks, Podcasts, Playlists and Recordings folders at the root on first boot or upgrade. Existing folders and files stay in place.
- Hold Previous or Next in Cover Flow and music lists to jump to the next or previous letter, year or date at increasing speed.

### Changed

- Cover Flow responds to the wheel at half speed, with one album per tap and smooth reversal.
- Fast wheel turns keep every step in a burst and skip intermediate animation frames.

### Fixed

- Audiobooks and podcasts no longer disturb music shuffle, repeat or the saved queue.

## [1.4] - 2026-12-14

### Changed

- RenewOS prepares the first covers for Albums and Cover Flow at startup, then loads the rest in the background. Press Menu to go straight to Home. Background preparation pauses during playback.

### Fixed

- Albums and Cover Flow now reuse saved previews when you scroll or jump ahead. The selected cover sharpens as its full-size image loads.
- Large JPEG covers take less time to prepare. RenewOS checks saved artwork against the original music and rebuilds damaged previews without modifying your songs.

## [1.3] - 2026-12-14

### Added

- Music → Explore brings together search, folders, listening history, saved playlists, song options and library health. History is optional.
- Save a queue, bookmark a position, jump by letter, view lyrics and chapters, or set a sleep timer.
- Play Opus and Ogg Vorbis files directly. Use Track or Album ReplayGain for music with gain tags, or leave it off to keep the original levels.
- Choose reduced motion, scheduled light and dark modes, automatic return to Now Playing, custom palettes and fonts, and headphone EQ profiles.

### Changed

- Reuse unchanged music metadata and artwork during scans. Show when a scan was incomplete instead of presenting it as an empty library.
- Preserve the active Classic playback mode when opening RenewOS and keep the previous queue if a replacement cannot be prepared.
- USB Debug reports transfer progress and identifies screenshots that did not settle.
- Update with the RenewOS Installer to get the matching firmware, interface and playback extensions. Your music stays in place; no conversion or library rebuild on the computer is needed.

### Fixed

- Keep high-resolution FLAC files in the library when their frame sizes exceed the previous read limit.
- Return to Classic instead of crashing or repeatedly reopening RenewOS if its font module is unavailable after a USB update.

## [1.2] - 2026-12-13

### Fixed

- Fixed a problem where the iPod could revert to its previous language after a restart. Choosing a language in RenewOS now saves it for both RenewOS and Classic, except for the RenewOS-only Armenian option.

## [1.1] - 2026-12-13

### Fixed

- Fixed a crash when choosing an iPod language, including switching from Armenian to French, that left the RenewOS interface unavailable after restarting.

## [1.0] - 2026-12-13

### Added

- RenewOS brings a new Home screen, music browser, Now Playing view and Cover Flow to the iPod classic 6G, 6.5G and 7G. It uses Apple's player and click-wheel controls.
- Browse Rockbox folders alongside an iTunes library or without an iTunes sync. RenewOS follows Rockbox scan paths and `database.ignore` / `database.unignore` markers without changing the music, Rockbox files or Apple index.
- Play FLAC alongside MP3, AAC and Apple Lossless without converting files. Artwork comes from embedded images first, then the album folder. Shared artwork saves memory in large libraries.
- Browse by Album Artist, open M3U and M3U8 playlists, find Lossless and Compilations lists, or pick a random album by one artist. Sort albums, songs and Cover Flow independently.
- Hold Center to queue a selection once or add it to the current playing list without editing saved playlists. Insert it next, last or shuffled, replace upcoming tracks, or jump to and remove queued songs. Play Mode can stop after an album or continue to the next one.
- Customize Home and Music menus, choose from nine appearance presets and eleven accents, or use high contrast and blurred album art. Adjust wheel acceleration, paging, wraparound and long presses on all five buttons.
- Choose a language for both interfaces, or use Armenian in RenewOS while keeping the previous language in Classic.
- Set a volume limit, use a perceptual volume curve for finer control at low levels and tune five bands with the Equalizer extension. Log plays and skips locally for import into a desktop scrobbler.
- Choose Charge Only to keep listening over USB or Mass Storage to transfer files. Hold a wheel button while connecting to override the choice once. USB Debug supports file transfers, screen captures and restarts.
- Use the RenewOS Installer for installation and upgrades. Back up your music first and supply Apple's `iPod_38.2.0.5.ipsw` for any supported model. The disk must use a standard iPod layout with FAT32 or clean, case-insensitive HFS+.

### Changed

- RenewOS opens by default. Choose **Settings → UI Mode → Classic** to switch interfaces and **Use RenewOS** to return. At startup, hold Menu for the original Apple firmware or Play/Pause for Rockbox if installed.
- When upgrading from RepriseOS, leave the standalone Appearance extension disabled. Use **Settings → Appearance** in RenewOS instead.

[Unreleased]: https://github.com/gabrielchantayan/RenewOS/compare/v4.0...HEAD
[4.0]: https://github.com/gabrielchantayan/RenewOS/compare/v3.0...v4.0
[3.0]: https://github.com/gabrielchantayan/RenewOS/compare/v2.0...v3.0
[2.0]: https://github.com/gabrielchantayan/RenewOS/compare/v1.4...v2.0
[1.4]: https://github.com/gabrielchantayan/RenewOS/compare/v1.3...v1.4
[1.3]: https://github.com/gabrielchantayan/RenewOS/compare/v1.2...v1.3
[1.2]: https://github.com/gabrielchantayan/RenewOS/compare/v1.1...v1.2
[1.1]: https://github.com/gabrielchantayan/RenewOS/compare/v1.0...v1.1
[1.0]: https://github.com/gabrielchantayan/RenewOS/releases/tag/v1.0
