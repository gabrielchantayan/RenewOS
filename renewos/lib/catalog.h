/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

#include "art_worker.h"
#include "renew_db.h"
#include "rv_api.h"

/* UI task, after the native music load. Only *blob is owned by the caller;
 * release it with rv_free(self, *blob) after all DB views have been dropped. */
int renew_catalog_load(rv_extension_handle self, struct rdb *db, uint8_t **blob,
                       uint32_t *size);
enum art_decode_result renew_catalog_art(rv_extension_handle self, const struct rdb *db,
                                         uint32_t album_id, enum art_slot_kind kind,
                                         uint16_t *pixels, uint16_t width, uint16_t height);
