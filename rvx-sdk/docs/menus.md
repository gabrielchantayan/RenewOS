# Menu placement

`RV_MENU_ENTRY(menu, after, row)` places a row in a stock menu after an anchor from `rv_menus.h` for that menu.

- An `after` of `0` places the row after the menu's default anchor, listed below. On Main the entry then sits at root level in the Main Menu editor. In a context menu the row follows the stock rows.
- `RV_MENUS_ENTRY(menus, 0, row)` places the same row in every menu of a mask, such as `RV_MENU_BIT(RV_MENU_SONG_CONTEXT) | RV_MENU_BIT(RV_MENU_AUDIOBOOK_CONTEXT)`.
- An anchor belongs to one menu. A mask of several menus needs an `after` of 0.

| Menu | Default anchor |
|---|---|
| Main | Sleep |
| Music | Search |
| Extras | Stopwatch |
| Settings | Legal |
| Videos | Settings |

In Settings > Main Menu an entry takes its anchor's indentation. `RV_MAIN_AUDIOBOOKS`, for example, places a row under Music, between Audiobooks and Search.

## A row on Music and on Main

To offer a Music item on the Main Menu too, declare both entries, as Apple does for Search. Give each its own `shown_by` setting. The Music entry alone adds nothing to Main.

```c
static const struct rv_menu_entry entries[] = {
    RV_MENU_ENTRY(RV_MENU_MUSIC, RV_MUSIC_AUDIOBOOKS, RV_ROW_PUSH(RV_TEXT(queue), "queue"),
                  .shown_by = KEY_IN_MUSIC),
    RV_MENU_ENTRY(RV_MENU_MAIN, RV_MAIN_AUDIOBOOKS, RV_ROW_PUSH(RV_TEXT(queue), "queue"),
                  .shown_by = KEY_IN_MAIN, .preview = RV_PREVIEW_MUSIC),
};

static const struct rv_setting settings[] = {
    RV_SETTING_BOOL(KEY_IN_MUSIC, RV_TEXT(queue_in_music), 1),
    RV_SETTING_BOOL(KEY_IN_MAIN, RV_TEXT(queue_in_main_menu), 0),
};
```

The keys must be distinct and nonzero. `.preview = RV_PREVIEW_MUSIC` gives the Main row the stock Music pane (below).

An Extras item on Main works the same way with matching anchors, such as `RV_EXTRAS_STOPWATCH` and `RV_MAIN_STOPWATCH`. `RV_MENU_VIDEOS` places a row in Main > Videos after an `RV_VIDEOS_*` anchor, by default after Settings. Video anchors on Main, such as `RV_MAIN_MOVIES`, place a Main Menu row.

## The pane

Main, Music, Videos, Extras and Settings show a pane beside the list.

### Stock Music and Videos pane

A music or video item without a `.pane` or `.extra` shows the stock Music or Videos pane. That pane shows the library count, artwork when Menu Covers is on, or "No Music" or "No Videos" for an empty library.

- Rows in Music and Videos are such items.
- On Main, a row needs `.preview = RV_PREVIEW_MUSIC` or `RV_PREVIEW_VIDEOS`. The core reads `.preview` on Main only.
- A `.pane` or `.extra` gives the row its own pane.
- Whether a row shows the stock pane or its own is decided when the menu loads.
- A row with its own pane keeps it. Its `.bitmap_for` returning NULL shows the caption alone.

### An entry's own pane

`.pane = RV_PANE(...)` sets the pane's content.

| Field | |
|---|---|
| `.bitmap` | a picture from the extension's [assets](assets.md); its size picks the pane's shape |
| `.caption` | the line under the picture |
| `.caption_setting = key` | with neither `.caption` nor `.caption_text`, a caption that names a setting's value; see below |
| `.plain_icon` | 1 shows the bitmap without the system's box |

`.extra = RV_PANE_EXTRA(...)` adds fields that some shapes show.

| Field | |
|---|---|
| `.line` | the line over the 130 x 128 picture |
| `.number` | the large digits under the 130 x 128 picture |
| `.badge` | the 20 x 16 badge of the 146 x 110 pane |

`.caption_text`, `.line_text`, `.number_text`, `.bitmap_for` and `.badge_for` compute these values. The core calls them when the row is highlighted. It calls them again on `rv_ui_refresh(self, NULL)` while a pane shows the row, for example from a timer.

`.caption_setting = key` shows the setting's label. For a setting with [captions or `.caption_text`](settings.md#labels) it shows its value's caption. For a bool or an unlabelled int it shows On or Off. The caption follows the setting when it changes.

Captions take the stock capitalisation: a word or a title-cased phrase, like Apple's "3 Games" and "Adjust Your Sound". Examples: "Says Hello", "Make It Your Own".

A row with no picture takes a default shape. On Main, Music and Videos it is the 119 x 119 shape, for a row with other pane fields or a Main row without `.preview`. Under Extras it is the 142 x 87 shape. Under Settings it is the icon shape without the box. Music and Videos rows without pane fields show the stock pane. Pictures are `kind = "picture"` assets. The badge is a `kind = "badge"` asset.

| Picture | Shows | Where |
|---|---|---|
| 78 x 121 mask, `kind = "icon"` | the label, the caption below and the icon on the system's box (or without it, with the pane's `.plain_icon`) | Settings only; every Settings row |
| 119 x 119 | the picture with the caption beneath | Main, Music, Videos, Extras, Settings |
| 142 x 87 | the picture with the caption beneath | Main, Music, Videos, Extras, Settings |
| 130 x 128 | the label as a title line at the top, `.line` over the picture with `.number` in large digits under it, the caption beneath | Main, Music, Videos, Extras, Settings |
| 146 x 110 | the picture with the caption beneath it on a line about 90 pixels wide, and the badge before it | Main, Music, Videos, Extras, Settings |
| 132 x 145 | the picture in the clock's box over the World Clock pane's world map, the caption on the date line | Music, Videos, Extras, Settings |

- In the 119 x 119, 142 x 87, 146 x 110 and 132 x 145 shapes a missing caption falls back to the label.
- The icon and 130 x 128 shapes show the label on a title line.
- A caption of `""` leaves the line blank.
- A picture of a size the menu has no pane for shows the caption alone. Examples are an icon outside Settings, or a picture an [asset provider](assets.md#asset-provider) serves at a different size.
- An Extras item mirrored onto Main uses the same picture in both.

The 142 x 87, 130 x 128, 146 x 110 and 132 x 145 panes copy Apple's templates. Their views take new ids. A [hook](modules.md#hooks) that tells views apart by id (`RV_FIELD(view, View_id, uint32_t)`) passes the id through `rv_ui_stock_view(view)` first. The call returns the stock view id each was copied from, and any other id unchanged.

### Characters in pane text

These lines use Apple's pane fonts. Those fonts leave characters out. The table lists the printable ASCII each one draws.

| Text | Draws |
|---|---|
| 146 x 110 caption | digits, the space, `.` and `/`, the capitals A, D to H, J to P, S and T, and the small letters except q and x |
| 130 x 128 `.line` and caption | every letter except capital X, digits, the space and `. , : - / % & ( ) '` |
| 130 x 128 `.number` | digits and `:`, about five of them; spaces are dropped, like the day on Apple's Calendars pane |

A count such as "12/40" suits the 146 x 110 caption. Text past its width is cut off.

## Hosted entries

An entry can put its row into another extension's list screen after one of that screen's rows, the way a stock entry follows an anchor.

- The host marks each row a guest may follow with an `.id`.
- The host needs no other code.
- The guest names the host's manifest id, the screen id and the row id.
- The guest's stock menu and anchor are the fallback.

```c
static const struct rv_row rows[] = {
    RV_ROW_PUSH(RV_TEXT(presets), "presets", .id = "presets"),
    RV_ROW_SETTING(RV_TEXT(limiter), KEY_LIMITER, .id = "limiter"),
};
```

The guest's entry:

```c
RV_MENU_ENTRY(RV_MENU_SETTINGS, RV_SETTINGS_EQ, RV_ROW_SETTING(RV_TEXT(crossfeed), KEY_MODE),
              .pane = RV_PANE(.caption_text = caption, .bitmap = RV_BITMAP("icon")),
              .host = "equalizer", .host_screen = "equalizer", .host_after = "limiter"),
```

| While | The row is |
|---|---|
| the host runs and has the screen and row | in the host's list after that row; guests after the same row follow it in the order they loaded |
| the host is missing or failed to start, or the screen or row id names nothing | in the stock menu after `after` |
| `.host_after` is NULL | after the host list's last row, so a host that gives no row an id takes guests at the end |
| `menus` is 0 (`RV_MENUS_ENTRY(0, 0, row, .host = ..., ...)`) | nowhere without the host |

- The screen must be one of the host's main module.
- An extension that names itself as host fails to load. Its own rows go into its own screen.
- A host row that `.list.available` hides keeps its anchor. Guests after it take its place.
- In both places the row behaves as a menu row. `.shown_by` applies, and `RV_ROW_SETTING` shows its value inline.
- A host list declared with `RV_SCREEN_LIST_PANES` shows the guest's `.pane` caption and icon beside it, like its own rows'. The box is left out for a guest whose pane has `.plain_icon` or no bitmap.
- A host list with one pane of its own keeps that pane.

The place is decided when the extensions start at boot. Installing or removing the host takes effect after a restart. A guest with `.shown_by` appears and disappears in an open host list as the setting changes.

A hosted entry takes one row record of the guest's memory. Once the host's list is built, it takes a 152-byte row copy as well.

## Moved stock rows

A list screen of the main module can take one of Apple's Settings rows: `RV_ROW_STOCK(RV_SETTINGS_SOUND_CHECK, .id = "sound-check")`. The list needs an `id`.

- While the extension is installed the row is in that list and hidden in Settings.
- Without the extension, after a restart, the row is back in Settings.
- Rows anchored on it in Settings keep their place. A hidden row keeps its anchor.
- The row stays Apple's in both places: its title, its value and what choosing it does.
- Sound Check flips in place. EQ opens its screen. Volume Limit opens its screen or the EU question. Both return to the list.
- In a list declared with `RV_SCREEN_LIST_PANES` the row's highlight shows its Settings pane. The `rv_pane` at its index is unused.

One extension at a time may move a row. A second that names the same row fails to load. Apple shows and hides Volume Limit and Radio Regions itself as their state changes. The copy in the list follows.

A canvas can present Settings without moving rows (API 2.17). Use `rv_ui_settings_visible(item)` for conditional stock items. Enumerate additional entries with `rv_ui_settings_label(index)` from zero until NULL, and read the labels again after language or visibility changes. `rv_ui_settings_panel(self, panel, RV_PANEL_OPEN, index)` opens the chosen entry in the active canvas. Use `rv_panel.h` for synchronous row reads, key events and teardown. The presenter owns scrolling and pixels; the provider owns the settings and their callbacks.

A moved row takes a 152-byte row copy once the list is built, the same as a declared row. In a split list it also takes a clone of its Settings layout.
