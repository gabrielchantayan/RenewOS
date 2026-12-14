/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

#include "renew_db.h"
#include "rv_library_sorting.h"
#include "ui_shell.h"

#ifdef __arm__
#include "rv_api.h"
#else
typedef struct rv_extension_record *rv_extension_handle;
#endif

/* The mounted DB and album-ordered library bridge must outlive these views.
 * Playlist order is borrowed until another playlist opens. */
int browse_open(rv_extension_handle self, const struct rdb *db, ui_library_t *lib);
/* Optional before first playlist discovery. Only verified negative artwork
 * entries count as missing; a cold cache says nothing about the album. */
struct art_worker;
void browse_providers(const struct art_worker *worker, void (*notice)(const char *));
/* Byte-exact path -> global UI track ID (music, then spoken).
 * -1 missing, -2 index unavailable. */
int browse_track_path(const char *absolute);
/* In-place heapsort. Include the original ordinal in less to preserve ties. */
typedef int (*browse_less_fn)(unsigned a, unsigned b, const void *context);
void browse_sort_ids(uint16_t *ids, unsigned n, browse_less_fn less, const void *context);
/* Only indices change. Native dates, when needed, are keyed by UI track ID. */
int browse_sort(struct rv_sort_choices choices, uint32_t (*added)(unsigned));
/* Same folded initial for the letter picker and directional navigation. */
uint32_t browse_initial(const char *name);
int browse_can_jump(const ui_shell_t *sh);
int browse_jump(ui_shell_t *sh, int dir);
/* In-memory lookup, independent of shell navigation and playlist providers. */
int browse_group_delta(const ui_shell_t *sh, ui_index_t list, int dir);
void browse_close(void);
