/* SPDX-License-Identifier: GPL-3.0-only */
#include "spoken.h"
#include "music_tools.h"
#include "player.h"
#include "progress.h"
#include "rv_libc.h"
#include "ui_locale.h"

/* Now Playing and its chapter picker share one immutable track snapshot.
 * Never repurpose the chapter reader while a panel is displaying its rows. */
static struct {
    int id, embedded, show_files;
    uint16_t *files;
    unsigned count, selected;
    uint64_t offset_ms, total_ms;
} book = {.id = -1};

void book_close(void)
{
    if (book.id < 0) return;
    release_chapters();
    if (book.files) rv_free(renew_shell->owner, book.files);
    memset(&book, 0, sizeof book);
    book.id = -1;
}

static void load_book(int id)
{
    const ui_library_t *lib = music_shell()->lib;
    book.id = id;
    book.embedded = read_chapters(id);
    if (lib->albums[lib->tracks[id].album_index].track_count <= 1) return;
    book.files = book_files(id, &book.count, &book.selected);
    if (!book.files) return;
    for (unsigned i = 0; i < book.count; ++i) {
        uint32_t duration = music_track(book.files[i])->duration_ms;
        if (!duration) {
            book.total_ms = 0; /* No truthful whole-book clock. */
            break;
        }
        if (i == book.selected) book.offset_ms = book.total_ms;
        book.total_ms += duration;
    }
}

static void clock_range(ui_book_status_t *status, uint64_t position, uint64_t duration)
{
    if (!duration || duration > (uint64_t)UINT32_MAX * 1000) return;
    if (position > duration) position = duration;
    status->duration_sec = (duration + 999) / 1000;
    status->elapsed_sec = position == duration ? status->duration_sec : position / 1000;
}

void book_update(ui_playback_t *playback, int allow_read)
{
    int id = playback->track_index;
    ui_book_status_t *status = &playback->book;
    *status = (ui_book_status_t){0};
    if (id != book.id) book_close();
    const struct rdb_track *track = id >= 0 ? music_track(id) : NULL;
    if (!track || !(track->flags & RDB_TRACK_FLAG_AUDIOBOOK)) return;
    status->active = 1;
    if (book.id < 0) {
        if (!allow_read) return; /* The next timer tick can open tags, never the wheel. */
        load_book(id);
    }
    uint32_t ms = player_elapsed_ms();
    int by_chapter = music_shell()->settings.books.chapter_progress;
    if (book.embedded > 0) {
        status->count = book.embedded;
        status->number = chapter_number(ms);
        if (status->number) {
            unsigned index = status->number - 1;
            status->title = chapter_title(index);
            if (by_chapter) {
                uint32_t start = chapter_row(NULL, index);
                uint32_t end = status->number < status->count ? chapter_row(NULL, index + 1)
                                                             : track->duration_ms;
                if (end > start) clock_range(status, ms - start, end - start);
            }
        }
    } else if (book.files) {
        status->number = book.selected + 1;
        status->count = book.count;
        status->title = music_shell()->lib->tracks[id].title;
    }
    if (!by_chapter && book.total_ms)
        clock_range(status, book.offset_ms + ms, book.total_ms);
}

static void picker_page(struct rv_panel *p, int files)
{
    book.show_files = files;
    if (files) {
        p->count = book.count;
        p->selected = book.selected;
    } else if (book.embedded > 0) {
        unsigned number = chapter_number(player_elapsed_ms());
        p->count = book.embedded + !!book.files;
        p->selected = (number ? number - 1 : 0) + !!book.files;
    } else {
        p->flags = RV_PANEL_READONLY;
        p->count = 1;
    }
}

int panel_book_chapters(struct rv_panel *p, int event, int arg)
{
    if (event == RV_PANEL_OPEN) {
        if (book.id < 0 || arg != book.id || (book.embedded < 0 && !book.files))
            return RV_PANEL_UNAVAILABLE;
        *p = (struct rv_panel){.meter = -1};
        picker_page(p, book.embedded <= 0 && book.files);
        return RV_PANEL_OK;
    }
    if (event == RV_PANEL_BACK) {
        if (!book.show_files || book.embedded <= 0) return RV_PANEL_CLOSE;
        picker_page(p, 0);
        return RV_PANEL_OK;
    }
    if (event != RV_PANEL_ROW && event != RV_PANEL_SELECT && event != RV_PANEL_PLAY)
        return RV_PANEL_OK;
    if ((unsigned)arg >= (unsigned)p->count) return RV_PANEL_UNAVAILABLE;
    if (p->flags & RV_PANEL_READONLY) {
        p->label = ui_tr("No Chapters");
        return RV_PANEL_OK;
    }
    if (!book.show_files && book.files) {
        if (!arg) {
            if (event == RV_PANEL_ROW) p->label = ui_tr("Book Files");
            else picker_page(p, 1);
            return RV_PANEL_OK;
        }
        --arg;
    }
    if (event == RV_PANEL_ROW) {
        if (book.show_files) {
            static char time[16];
            const ui_track_t *track = &music_shell()->lib->tracks[book.files[arg]];
            p->label = track->title;
            if (track->duration_sec) {
                rv_format_duration(time, sizeof time, track->duration_sec);
                p->value = time;
            }
        } else chapter_row(p, arg);
        return RV_PANEL_OK;
    }
    if (music_shell()->playback.track_index != book.id) return RV_PANEL_UNAVAILABLE;
    if (book.show_files && (unsigned)arg != book.selected) {
        if (!player_start_spoken(book.files, book.count, arg)) return RV_PANEL_UNAVAILABLE;
        progress_start(book.files[arg], 0);
    } else if (!player_seek_to(book.id, book.show_files ? 0 : chapter_row(NULL, arg))) {
        return RV_PANEL_UNAVAILABLE;
    }
    return RV_PANEL_CLOSE;
}
