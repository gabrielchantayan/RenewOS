/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

#include "renew_db.h"
#include "ui_shell.h"

#ifdef __arm__
#include "rv_api.h"
#else
typedef struct rv_extension_record *rv_extension_handle;
#endif

/* The mounted DB and album-ordered library bridge must outlive these views.
 * Playlist order is borrowed until another playlist opens. */
int browse_open(rv_extension_handle self, const struct rdb *db, ui_library_t *lib);
void browse_close(void);
