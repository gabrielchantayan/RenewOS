/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "internal.h"
#include "osos.h"

/* Keep the original whole-range transfer for a module image. Advance the
 * destination only on confirmed progress; the native API can short-read. */
static inline int package_read_exact(void *handle, u32 *offset, void *out, u32 bytes)
{
    uint8_t *dest = out;
    while (bytes) {
        u32 got = 0;
        int status = osos_file_read(handle, dest, bytes, &got);
        /* OSOS can report EOF (-39) with the final bytes. Never accept a
         * truncated range, a stalled read, or data accompanied by an I/O error. */
        if ((status && !(status == -39 && got == bytes)) || !got || got > bytes) {
            rvx_boot_log_pair("EXT READ OFFSET/STATUS:", *offset, (u32)status);
            return 0;
        }
        *offset += got;
        dest += got;
        bytes -= got;
    }
    return 1;
}
