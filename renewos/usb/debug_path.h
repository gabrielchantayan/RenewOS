/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdbool.h>
#include "rv_libc.h"

/* Byte-counted, volume-relative paths. Neither the staged writer nor a delete
 * may touch a previous installation, including through a FAT short name. */
static inline bool renew_debug_path(const uint8_t *path, size_t bytes, bool reading)
{
    static const char root[] = "RenewOS/", reprise[] = "Reprise/", revola[] = "Revola/";
    static const char log[] = ".scrobbler.log", previous[] = "previous";
    if (reading && bytes == sizeof log - 1 && !memcmp(path, log, bytes))
        return true;
    size_t start;
    if (bytes > sizeof root - 1 && !memcmp(path, root, sizeof root - 1))
        start = sizeof root - 1;
    else if (reading && bytes > sizeof reprise - 1 && !memcmp(path, reprise, sizeof reprise - 1))
        start = sizeof reprise - 1;
    else if (reading && bytes > sizeof revola - 1 && !memcmp(path, revola, sizeof revola - 1))
        start = sizeof revola - 1;
    else
        return false;
    if (!reading && bytes - start >= sizeof previous - 1) {
        size_t i = 0;
        while (i < sizeof previous - 1 && (path[start + i] | 32) == previous[i])
            ++i;
        if (i == sizeof previous - 1 && (start + i == bytes || path[start + i] == '/'))
            return false;
    }
    for (size_t i = start; i <= bytes; ++i) {
        if (i == bytes || path[i] == '/') {
            if (i == start || path[i - 1] == '.' || path[i - 1] == ' ')
                return false;
            start = i + 1;
        } else if (path[i] < 32 || path[i] == 127 || path[i] == '\\' || path[i] == ':' ||
                   path[i] == '*' || path[i] == '?' || path[i] == '"' || path[i] == '<' ||
                   path[i] == '>' || path[i] == '|' || path[i] == '~') {
            return false;
        }
    }
    return true;
}
