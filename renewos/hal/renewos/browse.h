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
/* Only indices change. Native dates, when needed, are keyed by UI track ID. */
int browse_sort(struct rv_sort_choices choices, uint32_t (*added)(unsigned));
void browse_close(void);
