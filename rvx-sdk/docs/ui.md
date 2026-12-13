# User interface

An extension declares its UI in the descriptor and the core draws it as stock screens. Each setting, screen and entry is one `rv_ui.h` macro, named after the kind it builds: `RV_ROW_PUSH` builds an `RV_ROW_KIND_PUSH` row, `RV_SCREEN_LIST` an `RV_SCREEN_KIND_LIST` screen. Every label, title, caption, paragraph, message and button is a text id, `RV_TEXT(key)` from the extension's `translations/en.toml` or a stock word of the core's; see [Translations](translations.md). The `_text` callbacks beside them give text made at run time.

## Rows

| Row | What it does |
|---|---|
| `RV_ROW_PUSH(label, screen)` | opens one of the extension's screens |
| `RV_ROW_ACTION(label, fn)` | calls `fn` |
| `RV_ROW_SETTING(label, key)` | shows a setting's value; flips a bool, steps a labelled int to its next label or opens the setting's screen |
| `RV_ROW_INFO(label, text)` | shows `text` (or `label`); does nothing when chosen |
| `RV_ROW_STOCK(stock)` | moves one of Apple's Settings rows (an `RV_SETTINGS_*`) into the list; see [Moved stock rows](menus.md#moved-stock-rows) |

Every row macro takes `.id = "name"` after its arguments. Other extensions anchor [hosted entries](menus.md#hosted-entries) on that name.

## Settings

`RV_SETTING_BOOL`, `RV_SETTING_INT`, `RV_SETTING_LABELLED`, `RV_SETTING_CHOICE`, `RV_SETTING_SLIDER` and `RV_SETTING_MULTI` declare a setting. The last four take its labels. An `RV_ROW_SETTING` row shows it. Choice, multi-choice and slider settings get a generated screen. See [Settings](settings.md).

## Screens

| Screen | What the user sees |
|---|---|
| `RV_SCREEN_LIST(id, title, rows)` | a menu, full width or beside the Settings preview pane as the screen it opens from decides; `.layout` overrides |
| `RV_SCREEN_LIST_PANES(id, title, rows, panes)` | the same with an `rv_pane` per row, shown while the row is highlighted; see [List panes](#list-panes) |
| `RV_SCREEN_CHOICE(id, title, key, labels)`, `RV_SCREEN_MULTI_CHOICE(...)`, `RV_SCREEN_SLIDER(...)` | a screen over the setting `key`, with its own title; see [Setting screens](#setting-screens) |
| `RV_SCREEN_TEXT(id, title, paragraphs)` | a text page with every paragraph of `paragraphs` |
| `RV_SCREEN_DYNAMIC_LIST(id, title, count, row)` | rows from callbacks, with an inline or stacked detail; `.dynamic.select` when choosing a row does something |
| `RV_SCREEN_CANVAS(id, title, draw, input)` | the extension draws and reads wheel and key input |
| `RV_SCREEN_STOCK(id, title, screen)` | one of Apple's screens with its controller and bindings, under the extension's title. `RV_STOCK_SCREEN_GAMES` is Apple's Games list, the list Extras > Games shows |
| `RV_SCREEN_DIALOG(id, title, message, detail, buttons, chosen)` | a question with one to three buttons, as the stock EU Volume Limit question, see [Dialogs](#dialogs) |
| `RV_SCREEN_PROGRESS(id, title, message, detail, bar)` | work in progress: a message and a detail line or a bar, as the stock disk-mode screen, see [Progress screens](#progress-screens) |

### List panes

Each `rv_pane` of `RV_SCREEN_LIST_PANES` gives the caption and icon shown while its row is highlighted.

- `.caption` (an id) and `.bitmap` are static.
- `.caption_text` and `.bitmap_for` compute them.
- `.caption_setting = key` shows the setting's caption or label, as on a menu pane.
- The icon stands on the system's box, the background the stock Settings pane draws behind its icons.
- A row without a bitmap, or with `.plain_icon`, leaves the box out.

### Setting screens

`RV_SCREEN_CHOICE`, `RV_SCREEN_MULTI_CHOICE` and `RV_SCREEN_SLIDER` show a setting.

- In the split layout, a choice screen's pane names the highlighted choice under its `.bitmap`, like Settings > EQ.
- When the setting has [captions or `.caption_text`](settings.md#labels), the pane shows the highlighted choice's caption.
- A choice the setting's [`.available`](settings.md#labels) hides has no row.

### Screen fields

| Screen field | |
|---|---|
| `.layout` | `RV_LAYOUT_FULL` or `RV_LAYOUT_SPLIT` for a list kind; `RV_LAYOUT_AUTO` follows the screen it opens from |
| `.list.available = fn` | on a list: `fn(ctx, row)` decides whether row `row` of `rows` shows, asked each time the screen opens and on `rv_ui_refresh`; a hidden row keeps its index, pane and `.id`, and rows hosted after it take its place |
| `.transition` | how a slider or canvas opens; see the table below |
| `.canvas.background` | for a canvas, what shows behind its drawing and the title bar: `RV_BACKGROUND_ROLE(role)`, `RV_BACKGROUND_BITMAP("asset")` or `RV_BACKGROUND_ABOUT`; NULL is `RV_COLOR_BACKGROUND` |
| `.caption`, `.caption_text`, `.bitmap` | the line of text and the icon beside a list in the split layout; the callback gives the line as it is now |
| `.title_text` | the title as it is now, for a screen whose title is made at run time; `.title` may then be 0 |
| `.opened` | runs after the screen was pushed |
| `.closed` | runs after the screen closed for good; on a canvas, after the last call of its draw callback, so free drawing resources there. A screen of any other kind may get callbacks after `.closed`, while it slides out; they get a NULL controller, arg, item and list, and row -1. |
| `.settled` | for a slider or canvas, runs once per push when the open transition ended. With `RV_TRANSITION_REVEAL` the title bar starts to drop in then, in 90 ms |
| `.dynamic.detail` | `RV_DETAIL_BESIDE` (the default), `RV_DETAIL_BELOW` or `RV_DETAIL_BELOW_SUBMENU` for a dynamic list's detail text |

| `.transition` | Opens |
|---|---|
| `RV_TRANSITION_SLIDE` | as Settings > About |
| `RV_TRANSITION_FROM_PANE` | from a split list, as Extras > Stopwatch; from anywhere else as `RV_TRANSITION_SLIDE`; closes as Settings > About |
| `RV_TRANSITION_REVEAL` | over the Main, Music and Videos menus, as Music > Cover Flow; over any other screen as `RV_TRANSITION_SLIDE` |

A row's `.text`, when set, gives the label each time the row is drawn, for a value that changes. It returns `const char *`: the text of an id comes from `rv_text(self, id)`.

Screen ids are local to the extension. `rv_ui_push(self, id, arg)` opens one from the UI task. `rv_ui_pop` closes the extension's own top screen. Labels and paragraphs are read from the module while a screen is open. Keep them valid for that time. A text page's `.text.paragraph_text(ctx, index)` gives paragraph `index` as it is now, NULL for the declared one.

## Entries

`RV_MENU_ENTRY(menu, after, row)` puts a row into a stock menu. `RV_MENUS_ENTRY(menus, 0, row)` puts it into every menu of a mask of `RV_MENU_BIT(menu)` bits. See [Menu placement](menus.md).

The menus are `RV_MENU_MAIN`, `RV_MENU_MUSIC`, `RV_MENU_EXTRAS`, `RV_MENU_SETTINGS` and `RV_MENU_VIDEOS`. The context menus are `RV_MENU_NOW_PLAYING_CONTEXT`, `RV_MENU_SONG_CONTEXT`, `RV_MENU_ALBUM_CONTEXT`, `RV_MENU_ARTIST_CONTEXT`, `RV_MENU_PODCAST_EPISODE_CONTEXT`, `RV_MENU_ITUNES_U_EPISODE_CONTEXT`, `RV_MENU_AUDIOBOOK_CONTEXT`, `RV_MENU_MOVIE_CONTEXT`, `RV_MENU_TV_EPISODE_CONTEXT` and `RV_MENU_VIDEO_PLAYLIST_CONTEXT`. A context menu row receives the item in its `rv_context`.

| Entry field | |
|---|---|
| `.pane`, `.extra` | the menu pane's content, an `RV_PANE(...)` and an `RV_PANE_EXTRA(...)`, see [Menu placement](menus.md#the-pane) |
| `.preview` | on a Main row, `RV_PREVIEW_MUSIC` or `RV_PREVIEW_VIDEOS`: without a pane, the row shows the stock Music or Videos pane |
| `.shown_by` | a bool setting that shows the row; Settings > Main Menu and Music Menu flip it |
| `.available` | decides whether a context menu offers the row, each time it opens |
| `.host`, `.host_screen`, `.host_after` | an extension's manifest id, one of its list screens and a row id in it: the row goes after that row while that extension runs, into the entry's menu otherwise; see [Hosted entries](menus.md#hosted-entries) |

## Callbacks and `rv_context`

Every UI callback receives a `struct rv_context`.

| Field | |
|---|---|
| `self` | the extension's handle |
| `controller` | the Apple controller of the screen or menu, for Apple calls |
| `arg` | what `rv_ui_push` passed; NULL for a screen a row opened |
| `item`, `row`, `list` | in a context menu's action: the song, episode, audiobook or video (NULL on the album and artist menus), the model row (-1 on an "All" row) and the list controller (NULL for Now Playing). A screen the context row opens, by push or from its action, keeps all three until it closes. So does any screen opened above it. Elsewhere `item` and `list` are NULL and `row` is -1 |

## Dynamic lists

| | |
|---|---|
| `.dynamic.count(ctx)`, the macro's `count` | the number of rows |
| `.dynamic.row(ctx, index, &detail)`, the macro's `row` | row `index`'s label; sets `*detail` to its detail text or NULL |
| `.dynamic.select(ctx, index)` | Select on row `index`; returns 1 to close the screen |
| `.dynamic.initial` | the row the list opens on. Without it the highlight can start at the row the previous list had highlighted |
| `.dynamic.status(ctx, index)` | `RV_ROW_STATUS_NONE` or `RV_ROW_STATUS_PLAYING`; the core supplies the stock speaker icons |
| `.dynamic.empty` | a centred message (an id) when the row count is zero |
| `rv_ui_refresh(self, id)` | re-reads the rows and the empty message |
| `rv_ui_select(self, id, row)` | highlights a row, clamped to the count, immediately or when a covered screen becomes active again |

An empty list has no selection.

## Redraws

`rv_ui_refresh(self, NULL)` re-reads every open screen of the extension. It also re-reads the panes that last showed one of its rows, its list screens' per-row panes and its [status indicators](indicators.md).

`rv_ui_redraw(self)` redraws everything on screen, after a colour or artwork change. `rv_ui_redraw_count()` counts those redraws. An extension that keeps something made from the colours or the stock artwork makes it again when the count changes.

## Context menus

`RV_SCREEN_CONTEXT(rows)` goes after the other arguments of an `RV_SCREEN_LIST` or `RV_SCREEN_DYNAMIC_LIST`: `RV_SCREEN_LIST("main", RV_TEXT(title), rows, RV_SCREEN_CONTEXT(context_rows))`. Each entry of `context_rows` is `RV_CONTEXT_ROW(row, .available = predicate)` with an action or push row. A long press of Select shows them, then the system's Cancel row. Rows past the 16th are left out. Unavailable rows are hidden. Action and push rows get the highlighted row in `ctx->row`:

- on a dynamic list, its index;
- on a list, its index in `rows`, the one `.list.available` gets;
- on a hosted row, -1.

## Dialogs

`RV_SCREEN_DIALOG` shows `message` in bold and `detail` under it (0 for none). The labels of the `buttons` array, text ids, go in the option bar. `.dialog.message_text` and `.dialog.detail_text` give either as it is now.

| | |
|---|---|
| `.dialog.initial` | the button highlighted when the dialog opens, the first by default |
| `chosen(ctx, index)` | Select on button `index`; returns 1 to close the dialog, 0 to leave it up until `rv_ui_pop` closes it, and 0 when it pushed or popped a screen itself. NULL: Select closes it |
| Menu | closes the dialog without calling `chosen` |

The core's own Reload/Later dialog for the music library is `rv_media_library_reload_offer`, see [Library reload](media.md#library-reload).

## Progress screens

`RV_SCREEN_PROGRESS` shows Apple's sync spinner and `message` in the large font. Under it goes `detail` or, with a `bar` callback, a progress bar. `.progress.message_text` and `.progress.detail_text` give either as it is now.

- With both, `detail` shows while `bar` reports a maximum of 0.
- The bar replaces `detail` once the maximum is above 0.
- The core asks `bar(ctx, &value, &maximum)` every 250 ms while the screen shows, and on `rv_ui_refresh`. A worker only updates its counters.
- `message` and `detail` are read on every draw. `rv_ui_refresh` redraws them after a change.

| | |
|---|---|
| `bar` | NULL shows no bar; whether there is one is fixed when the screen is first built. It must not push or pop a screen |
| `.progress.cancel` | Menu's release; returns 1 to close the screen, 0 to leave it up until `rv_ui_pop`, and 0 when it pushed or popped a screen itself. NULL: Menu does nothing |
| other buttons | do nothing, so Previous, Next and Play-Pause leave playback alone while the screen shows |

The extension closes the screen with `rv_ui_pop` once the work is done.

## Canvases

A canvas draws with the `rv_gfx_` exports inside its draw callback. Outside it they draw nothing. There `rv_gfx_measure` and `rv_gfx_line_height` return 0. `rv_gfx_color`, `rv_gfx_mix`, `rv_gfx_stock_text` and `rv_gfx_stock_tint` work anywhere.

| Call | Draws or returns |
|---|---|
| `rv_gfx_fill(&rect, color)` | a rectangle; an alpha below 0xff blends |
| `rv_gfx_bar(&rect)` | the selection bar across any rectangle |
| `rv_gfx_text`, `rv_gfx_text_in` | text in a stock font, at a point or on one line in a rectangle |
| `rv_gfx_measure`, `rv_gfx_line_height` | a text's width and a font's line height |
| `rv_gfx_paragraph` | wrapped text; returns the y below the last line |
| `rv_gfx_row` | a list row, `RV_GFX_ROW_HEIGHT` tall |
| `rv_gfx_bitmap` | a bitmap asset |
| `rv_gfx_bmap` | a BMap the extension made or holds |
| `rv_gfx_bmap_rows`, `rv_gfx_bmap_rows_blend` | the top rows of a BMap, tinted or at an opacity |
| `rv_gfx_bmap_tile` | a BMap repeated across a width |
| `rv_gfx_about_top` | the top of Settings > About, at `RV_GFX_ABOUT_TOP_Y` where stock has it |
| `rv_gfx_clip()` | the part of the canvas this draw covers |
| `rv_gfx_color(role)`, `rv_gfx_mix(from, to, weight)` | a colour role, and a mix between two colours |
| `rv_gfx_stock_text(color)` | the colour a stock label drawn in `color` takes in the current look |
| `rv_gfx_stock_tint(color)` | the same for a Settings icon mask |

Fonts are `RV_FONT_TITLE` (the title bar's), `RV_FONT_TEXT` (the text pages') and `RV_FONT_LARGE` (the preview pane's large caption). `rv_gfx_text_in` aligns by `RV_ALIGN_LEFT`, `RV_ALIGN_CENTER` or `RV_ALIGN_RIGHT`.

One extension at a time may replace the colour roles for every canvas with `rv_ui_set_colors`, as a theme does. The `RV_COLOR_SELECTION_*` roles are the selection bar's top line, gradient and bottom line. Fixed colours stay as given. The [canvas kit](canvas.md) adds palettes, plots, value cells and [computed pictures](canvas.md#pictures).

The core paints a canvas's background over the whole screen before each draw. The draw callback gets the area below the title bar, with y = 0 at its top.

- The background is a colour role, the background of Settings > About as the theme draws it, or a bitmap asset on `RV_COLOR_BACKGROUND`.
- A bitmap background has its top left at the screen's. A full-screen bitmap is 320 x 240.
- The bitmap stays decoded while the screen is open and while it closes.

Input is wheel and key events. A `struct rv_input` has `kind` (`RV_INPUT_WHEEL`, `_PRESS`, `_RELEASE`, `_HOLD`, `_LONG_PRESS`), `button` (`RV_BUTTON_CENTER`, `_MENU`, `_PREVIOUS`, `_NEXT`, `_PLAY`) and `delta` (signed wheel steps; for `RV_INPUT_HOLD`, 1 when the switch locked). `RV_INPUT_LONG_PRESS` arrives after a key is held for about a second, with no release after it. `RV_INPUT_HOLD` arrives when the hold switch moves. The input callback returns 1 for a consumed event. A release goes where its press went, whatever the callback returns.

Holding Menu normally returns to the system. A canvas with `.menu_hold = 1` (API 2.18) receives the long press first. Return 1 to handle it or 0 to keep the system action. To give a tap and a hold different actions, consume the press and perform the tap action only on release.

Set `.wheel_motion = 1` on a canvas to receive `RV_INPUT_MOTION` before the usual wheel steps. Its `delta` is signed motion in wheel positions (96 per turn), before list acceleration. Return 1 to consume it, or 0 to use the standard step handling. Canvases without this option receive only the standard events.

`rv_ui_invalidate(self, &rect)` redraws part of the canvas, NULL all of it.

## Timers

`rv_timer_start(self, ms, repeat, callback, arg)`, called on the UI task, calls `callback(arg)` on the UI task after `ms`. With `repeat` it calls it every `ms` after that. It returns NULL when the heap is full.

- `rv_timer_stop(self, timer)` ends one.
- A one-shot timer ends by itself once it fired. Stop it only before then.
- `rv_timer_cancel(self, &timer)` stops a timer the extension keeps and clears it.
- The core stops a module's timers before the module unloads.

## Resource ids

Screens and entries are limited by the heap. `rv_resource_string` and `rv_resource_bmap` each take one of the extension's 4,096 resource ids. They return 0 once those run out. Memory from `rv_alloc` counts against the extension and shows in Settings > Extensions. `rv_heap_free_bytes()` returns the bytes free on the Apple heap across all its free blocks. The largest single block may be smaller.
