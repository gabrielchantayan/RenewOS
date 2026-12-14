/* SPDX-License-Identifier: GPL-3.0-only */
#include "playback_log_config.h"
#include "rv_libc.h"

static int space(char c)
{
    return c == ' ' || c == '\t' || c == '\r';
}

static char *trim(char *s)
{
    while (space(*s))
        s++;
    char *end = s;
    while (*end)
        end++;
    while (end > s && space(end[-1]))
        *--end = 0;
    return s;
}

static void columns(struct playback_log_config *config, char *value)
{
    uint8_t selected[PLAYBACK_LOG_COLUMN_COUNT];
    unsigned count = 0;
    uint32_t seen = 0;
    for (;;) {
        char *next = value;
        while (*next && *next != ',')
            next++;
        int last = !*next;
        *next = 0;
        char *name = trim(value);
        unsigned column = 0;
        while (column < PLAYBACK_LOG_COLUMN_COUNT &&
               strcmp(name, playback_log_column_names[column]))
            column++;
        if (column == PLAYBACK_LOG_COLUMN_COUNT || count == PLAYBACK_LOG_COLUMN_COUNT ||
            (seen & (1u << column)))
            return;
        seen |= 1u << column;
        selected[count++] = column;
        if (last)
            break;
        value = next + 1;
    }
    for (unsigned i = 0; i < count; i++)
        config->columns[i] = selected[i];
    config->column_count = count;
}

static void setting(struct playback_log_config *config, char *line)
{
    char *key = trim(line), *value = key;
    if (*key == '#')
        return;
    while (*value && *value != '=')
        value++;
    if (!*value)
        return;
    *value++ = 0;
    key = trim(key);
    value = trim(value);
    if (!strcmp(key, "format")) {
        if (!strcmp(value, "scrobbler"))
            config->format = PLAYBACK_LOG_SCROBBLER;
        else if (!strcmp(value, "detailed"))
            config->format = PLAYBACK_LOG_DETAILED;
        else if (!strcmp(value, "both"))
            config->format = (PLAYBACK_LOG_SCROBBLER | PLAYBACK_LOG_DETAILED);
    } else if (!strcmp(key, "columns")) {
        columns(config, value);
    } else if (!strcmp(value, "0") || !strcmp(value, "1")) {
        if (!strcmp(key, "include_podcasts"))
            config->podcasts = *value - '0';
        else if (!strcmp(key, "include_audiobooks"))
            config->audiobooks = *value - '0';
    }
}

void playback_log_config_parse(struct playback_log_config *config, const char *text,
                               uint32_t size)
{
    config->format = PLAYBACK_LOG_SCROBBLER;
    config->podcasts = config->audiobooks = 0;
    config->column_count = PLAYBACK_LOG_COLUMN_COUNT;
    for (unsigned i = 0; i < PLAYBACK_LOG_COLUMN_COUNT; i++)
        config->columns[i] = i;
    if (!text || size > PLAYBACK_LOG_CONFIG_MAX)
        return;
    char line[PLAYBACK_LOG_HEADER_MAX];
    unsigned used = 0;
    int invalid = 0;
    for (uint32_t i = 0; i <= size; i++) {
        if (i == size || text[i] == '\n') {
            line[used] = 0;
            if (!invalid)
                setting(config, line);
            used = 0;
            invalid = 0;
        } else if (!text[i] || used == sizeof(line) - 1) {
            invalid = 1;
        } else if (!invalid) {
            line[used++] = text[i];
        }
    }
}
