#ifndef RENEWOS_V2_UI_FIGMA_SPEC_H
#define RENEWOS_V2_UI_FIGMA_SPEC_H

#include <stdint.h>

/* Framebuffer dimensions */
#define UI_FB_W 320
#define UI_FB_H 240

/* RGB888 -> RGB565 helper */
#define UI_RGB565(r, g, b) \
    ((uint16_t)((((uint32_t)(r) & 0xF8u) << 8) | \
                (((uint32_t)(g) & 0xFCu) << 3) | \
                (((uint32_t)(b) & 0xF8u) >> 3)))

/* Exact iPod OS.fig palette */
#define UI_COL_BLACK          UI_RGB565(0x00, 0x00, 0x00) /* #000000 */
#define UI_COL_WHITE          UI_RGB565(0xFF, 0xFF, 0xFF) /* #FFFFFF */
#define UI_COL_TEXT_PRIMARY   UI_RGB565(0xFF, 0xFF, 0xFF) /* #FFFFFF */
#define UI_COL_TEXT_SECONDARY UI_RGB565(0x99, 0x99, 0x99) /* #999999 */
#define UI_COL_PILL_BG        UI_RGB565(0x1F, 0x1F, 0x1F) /* #1F1F1F */
#define UI_COL_SCROLL_RAIL    UI_RGB565(0x19, 0x19, 0x19)
#define UI_COL_SCROLL_THUMB   UI_RGB565(0x78, 0x78, 0x7C)
#define UI_COL_PLACEHOLDER    UI_RGB565(0x1C, 0x1C, 0x1C) /* #1C1C1C */
#define UI_COL_PROG_BG_BLUR   UI_RGB565(0x73, 0x73, 0x73) /* #737373 */
#define UI_COL_PROG_BG_DARK   UI_RGB565(0x33, 0x33, 0x33) /* #333333 */
#define UI_COL_PROG_FILL      UI_RGB565(0xFF, 0xFF, 0xFF) /* #FFFFFF */

/* Status Bar (y = 0..42, ZERO title text) */
#define UI_STATUS_H           42
#define UI_STATUS_PLAY_X      15
#define UI_STATUS_PLAY_Y      6
#define UI_STATUS_PAUSE_X     17
#define UI_STATUS_PAUSE_Y     6
#define UI_STATUS_HOLD_X      35
#define UI_STATUS_HOLD_Y      7
#define UI_STATUS_CLOCK_CX    160
#define UI_STATUS_CLOCK_Y     5
#define UI_STATUS_BATT_X      281
#define UI_STATUS_BATT_Y      6

/* Full-width List Viewport (ZERO sidebar, ZERO chevrons) */
#define UI_LIST_TOP           42
#define UI_LIST_BOTTOM        238
#define UI_PILL_X             13
#define UI_PILL_W             275 /* x = 13..288 */
#define UI_PILL_R             10

/* Text Row Geometry */
#define UI_TEXT_ROW_H         26
#define UI_TEXT_ROW_PITCH     28
#define UI_TEXT_ROW_TEXT_X    24
#define UI_TEXT_ROW_VAL_RX    276 /* right-aligned settings value */
#define UI_TRACK_NUM_X        24
#define UI_TRACK_TITLE_X      52

/* Album Row Geometry (4 rows at 42, 91, 140, 189 -> bottom 237 <= 240) */
#define UI_ALBUM_ROW_H        48
#define UI_ALBUM_ROW_PITCH    49
#define UI_ALBUM_ART_X        20
#define UI_ALBUM_ART_Y_OFF    4
#define UI_ALBUM_ART_SIZE     40
#define UI_ALBUM_ART_R        10
#define UI_ALBUM_TEXT_X       68
#define UI_ALBUM_TITLE_Y_OFF  4
#define UI_ALBUM_SUB_Y_OFF    25

/* Scrollbar (x = 302, w = 4, y = 45..224, h = 179) */
#define UI_SCROLL_X           302
#define UI_SCROLL_W           4
#define UI_SCROLL_Y           45
#define UI_SCROLL_H           179
#define UI_SCROLL_R           2

/* Now Playing */
#define UI_NP_ART_X           17
#define UI_NP_ART_Y           50
#define UI_NP_ART_SIZE        129
#define UI_NP_ART_R           10
#define UI_NP_TEXT_X          159
#define UI_NP_TEXT_W          146
#define UI_NP_LOSSLESS_X      159
#define UI_NP_LOSSLESS_Y      156
#define UI_NP_PROG_X          16
#define UI_NP_PROG_Y          198
#define UI_NP_PROG_W          288
#define UI_NP_PROG_H          4
#define UI_NP_PROG_R          2
#define UI_NP_TIME_Y          209
#define UI_NP_TIME_LX         17
#define UI_NP_TIME_RX         303
#define UI_NP_SCRIM_KEEP_PCT  45 /* 55% darkened => 45% brightness kept */

/* Cover Flow (iPod OS floating 3D decks + mirror floor reflections) */
#define UI_CF_CENTER_X        98
#define UI_CF_CENTER_Y        44
#define UI_CF_CENTER_SIZE     124
#define UI_CF_CENTER_R        6
#define UI_CF_REFL_H          34
#define UI_CF_TITLE_Y         192
#define UI_CF_ARTIST_Y        211

#endif /* RENEWOS_V2_UI_FIGMA_SPEC_H */
