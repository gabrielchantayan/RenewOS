# Changelog

Notable changes to RenewOS follow [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).
Releases use `VERSION.HOTFIX`: a new version starts at `.0`, and fixes for that version increment the second number.

## [Unreleased]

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

[Unreleased]: https://github.com/gabrielchantayan/RenewOS/compare/v1.2...HEAD
[1.2]: https://github.com/gabrielchantayan/RenewOS/compare/v1.1...v1.2
[1.1]: https://github.com/gabrielchantayan/RenewOS/compare/v1.0...v1.1
[1.0]: https://github.com/gabrielchantayan/RenewOS/releases/tag/v1.0
