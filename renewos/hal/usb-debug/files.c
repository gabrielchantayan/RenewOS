/* SPDX-License-Identifier: GPL-3.0-only */
#include "files.h"
#include "osos-2.0.5.h"
#include "rv_api.h"
#include "rv_libc.h"
#include "../../../payload/native/bindings.h"
#include "../../../payload/usb_mode.h"

#define FILE_LIMIT (32u * 1024u * 1024u)
#define PATH_LIMIT 240u
#define SESSION_US 30000000u
#define SLICE_US 4000u
#define SLICE_BLOCKS 16u
#define BOOTSTRAP "/Reprise/Extensions/000-usb-debug.rvx"
#define CANONICAL "/Reprise/Extensions/usb-debug.rvx"
#define FNV_INIT 2166136261u

enum { IDLE, BUSY, OK, FAILED };
enum { OPEN_READ, WRITE_BLOCK, OPEN_WRITE, COMMIT, ABORT, CLOSE = 8, RETIRE, READ_BLOCK };
enum { MISSING = -43, BAD_TRANSFER = -1001, BAD_SIZE = -1002, BAD_HASH = -1003,
       RESTORE_FAILED = -1004, EXPIRED = -1005, DIFFERENT_BOOTSTRAP = -1006 };
struct path {
    uint16_t volume;
    char text[258];
};

/* Only USB writes the request, then publishes BUSY. Only the UI task accesses
 * native handles. It publishes the result last, including on cancellation. */
static volatile uint8_t state, active;
static uint16_t session;
static uint32_t op, chunk, total, size, expected_hash, last_activity;
static int error;
static struct path target, stage, backup;
static void *handle;
static int staging;

/* The UI task keeps the input in handle and (for copies or comparisons)
 * a second open file across turns. Only the progress snapshot crosses tasks. */
static struct {
    enum file_phase phase;
    void *second;
    uint32_t done, bytes, hash;
    uint32_t old_size, old_hash;
    int replacing, touched, failure;
} job;
static uint32_t progress_phase, progress_bytes;

/* RVX relocation only guarantees word alignment, not DMA line alignment. */
static uint8_t storage[FILE_TRANSFER + 31];
uint8_t *files_buffer(void)
{
    return (uint8_t *)(((uintptr_t)storage + 31u) & ~(uintptr_t)31u);
}

int files_active(void)
{
    return active;
}

static int valid_path(const uint8_t *path, uint32_t bytes)
{
    if (bytes <= 9 || bytes > PATH_LIMIT || memcmp(path, "/Reprise/", 9))
        return 0;
    uint32_t start = 9;
    for (uint32_t i = start; i <= bytes; i++) {
        if (i == bytes || path[i] == '/') {
            if (i == start || path[i-1] == '.' || path[i-1] == ' ')
                return 0;
            start = i + 1;
        } else if (path[i] < 32 || path[i] == '\\' || path[i] == ':' || path[i] == '*' ||
                   path[i] == '?' || path[i] == '"' || path[i] == '<' || path[i] == '>' ||
                   path[i] == '|') {
            return 0;
        }
    }
    return 1;
}

static void publish(int rc)
{
    error = rc;
    last_activity = Clock_GetMicroseconds();
    __asm__ volatile("" ::: "memory");
    state = rc ? FAILED : OK;
}

int files_accept(uint16_t kind, uint16_t nonce, uint32_t bytes)
{
    if (!nonce || state == BUSY || !bytes || bytes > FILE_TRANSFER)
        return 0;
    if (kind == WRITE_BLOCK)
        return active && nonce == session && staging && state == OK && bytes <= size - total;
    return !active && ((kind == OPEN_READ && bytes <= PATH_LIMIT) ||
                       (kind == OPEN_WRITE && bytes > 8 && bytes <= PATH_LIMIT + 8));
}

int files_receive(uint16_t kind, uint16_t nonce, uint32_t bytes, int complete)
{
    if (!files_accept(kind, nonce, bytes))
        return 0;
    session = nonce;
    if (!complete) {
        publish(BAD_TRANSFER);
        return 0;
    }
    chunk = bytes;
    op = kind;
    active = 1;
    __asm__ volatile("" ::: "memory");
    state = BUSY;
    return 1;
}

int files_command(uint16_t command, uint16_t nonce)
{
    if (!nonce || state == BUSY)
        return 0;
    if (command == RETIRE && !active) {
        session = nonce;
        active = 1;
    } else if (!active || nonce != session || (state != OK && command != ABORT)) {
        return 0;
    } else if (command & 0x8000) {
        uint32_t n = command & 0x7fff;
        if (staging || !n || n > FILE_TRANSFER || n > size - total)
            return 0;
        chunk = n;
        command = READ_BLOCK;
    } else if (command != ABORT && command != (staging ? COMMIT : CLOSE)) {
        return 0;
    }
    op = command;
    if (op == COMMIT)
        progress_phase = progress_bytes = 0;
    __asm__ volatile("" ::: "memory");
    state = BUSY;
    return 1;
}

uint8_t *files_status(uint16_t nonce)
{
    static uint32_t reply[3];
    if (nonce != session)
        return NULL;
    uint32_t irq = rv_irq_save();
    reply[0] = state;
    if (reply[0] == BUSY && op == COMMIT) {
        reply[1] = progress_phase;
        reply[2] = progress_bytes;
    } else {
        reply[1] = (uint32_t)error;
        reply[2] = op == OPEN_READ ? size : total;
    }
    rv_irq_restore(irq);
    return (uint8_t *)reply;
}

uint8_t *files_reply(uint16_t nonce, uint32_t bytes)
{
    return active && nonce == session && state == OK && op == READ_BLOCK && bytes == chunk
               ? files_buffer() : NULL;
}

/* Same mounted-volume flush as payload/eject.c. FileVolume_Flush instead
 * drains every user, including music handles held for the entire boot. */
RV_ARM static int flush(void)
{
    if (!cfw_disk_idle())
        return EXPIRED;
    uint32_t access[4];
    ((void (*)(void *, unsigned))OSOS_VOLUME_ACCESS_INIT)(access, 0);
    void *fs = ((void *(*)(void *, int))OSOS_VOLUME_ACCESS_GET)(access, 1);
    int status = BAD_TRANSFER;
    if (fs && cfw_disk_idle()) {
        void **vtable = *(void ***)fs;
        status = ((int (*)(void *))vtable[OSOS_VOLUME_FLUSH_SLOT / 4])(fs);
    }
    ((void (*)(void *))OSOS_VOLUME_ACCESS_DESTROY)(access);
    return status;
}

static int close_file(void **f, int rc)
{
    if (*f) {
        int result = cfw_disk_idle() ? File_CloseLegacyHandle(*f) : EXPIRED;
        *f = NULL;
        if (!rc)
            return result;
    }
    return rc;
}

static int close_pair(int rc)
{
    rc = close_file(&job.second, rc);
    return close_file(&handle, rc);
}

static int open_read(struct path *p, void **out, uint32_t *bytes)
{
    if (!cfw_disk_idle())
        return EXPIRED;
    void *f;
    int rc = File_OpenLegacyPath(p, 0x64617461, 1, &f);
    if (rc)
        return rc;
    rc = cfw_disk_idle() ? File_GetLegacyHandleSize(f, bytes) : EXPIRED;
    if (rc || *bytes > FILE_LIMIT)
        return close_file(&f, rc ? rc : BAD_SIZE);
    *out = f;
    return 0;
}

static int remove_path(struct path *p)
{
    return cfw_disk_idle() ? File_DeleteLegacyPath(p) : EXPIRED;
}

static int create(struct path *p, void **out)
{
    /* Mode 2 creates, but does not truncate. */
    int rc = remove_path(p);
    if (rc && rc != MISSING)
        return rc;
    if (p == &target)
        job.touched = 1;
    if (!cfw_disk_idle())
        return EXPIRED;
    void *f;
    rc = File_OpenLegacyPath(p, 0x64617461, 2, &f);
    if (!rc)
        *out = f;
    return rc;
}

static int read_exact(void *f, uint8_t *buf, uint32_t bytes)
{
    if (!cfw_disk_idle())
        return EXPIRED;
    uint32_t got = 0;
    int rc = File_ReadLegacyHandle(f, buf, bytes, 0, &got);
    return rc ? rc : got == bytes ? 0 : BAD_SIZE;
}

static int write_exact(void *f, uint32_t bytes)
{
    if (!cfw_disk_idle())
        return EXPIRED;
    uint32_t wrote = 0;
    int rc = File_WriteLegacyHandle(f, files_buffer(), bytes, 1, &wrote);
    return rc ? rc : wrote == bytes ? 0 : BAD_SIZE;
}

/* Yield between blocks even on a very fast volume. A single native call
 * (notably a flush or disk spin-up) cannot itself be preempted here. */
static int stream_slice(void)
{
    uint8_t *buf = files_buffer();
    uint32_t start = Clock_GetMicroseconds();
    uint32_t block = op == RETIRE ? FILE_TRANSFER / 2 : FILE_TRANSFER;
    for (unsigned i = 0; i < SLICE_BLOCKS && job.done < job.bytes; ++i) {
        uint32_t n = job.bytes - job.done;
        if (n > block)
            n = block;
        int rc = read_exact(handle, buf, n);
        if (rc)
            return rc;
        if (op == RETIRE) {
            rc = read_exact(job.second, buf + block, n);
            if (!rc && memcmp(buf, buf + block, n))
                rc = DIFFERENT_BOOTSTRAP;
        } else {
            uint32_t h = job.hash;
            for (uint32_t j = 0; j < n; ++j)
                h = (h ^ buf[j]) * 16777619u;
            job.hash = h;
            if (job.second)
                rc = write_exact(job.second, n);
        }
        if (rc)
            return rc;
        job.done += n;
        if (Clock_GetMicroseconds() - start >= SLICE_US)
            break;
    }
    return 0;
}

/* No reliable OSOS rename. Open and size-check the source before touching
 * the destination. Preserve the last verified .rvbak across power loss;
 * replacing the live file itself is NOT atomic. */
static int start_pass(enum file_phase phase)
{
    struct path *from = &target, *to = NULL;
    uint32_t bytes;
    switch (phase) {
    case VERIFY_STAGE: from = &stage; break;
    case COPY_BACKUP: to = &backup; break;
    case VERIFY_BACKUP: from = &backup; break;
    case INSTALL: from = &stage; to = &target; break;
    case RESTORE: from = &backup; to = &target; break;
    case VERIFY_INSTALL:
    case VERIFY_RESTORE: break;
    default: return BAD_TRANSFER;
    }
    int rc = open_read(from, &handle, &bytes);
    if (phase == COPY_BACKUP && rc == MISSING)
        return start_pass(INSTALL);
    if (rc)
        return rc;
    if (phase == COPY_BACKUP) {
        job.replacing = 1;
        job.old_size = bytes;
    }
    int original = phase == COPY_BACKUP || phase == VERIFY_BACKUP || phase >= RESTORE;
    if (bytes != (original ? job.old_size : size))
        return BAD_SIZE;
    job.phase = phase;
    job.done = 0;
    job.bytes = bytes;
    job.hash = FNV_INIT;
    return to ? create(to, &job.second) : 0;
}

/* One metadata transition or one streaming slice. A successful transition
 * leaves the next source open unless final readback completed. */
static int advance_commit(void)
{
    if (job.phase == QUEUED) {
        if (total != size)
            return BAD_SIZE;
        int rc = close_file(&handle, 0);
        if (!rc)
            rc = flush();
        return rc ? rc : start_pass(VERIFY_STAGE);
    }
    if (job.done < job.bytes)
        return stream_slice();

    int copied = job.second != NULL;
    int rc = close_pair(0);
    if (rc)
        return rc;
    if (job.phase == COPY_BACKUP)
        job.old_hash = job.hash;
    int original = job.phase == VERIFY_BACKUP || job.phase >= RESTORE;
    if (job.phase != COPY_BACKUP && job.hash != (original ? job.old_hash : expected_hash))
        return BAD_HASH;
    if (copied && (rc = flush()))
        return rc;
    if (job.phase == VERIFY_INSTALL || job.phase == VERIFY_RESTORE) {
        job.touched = 0;
        return 0;
    }
    return start_pass(job.phase + 1);
}

/* Cancellation before replacement only drops the stage. Once the live
 * path has changed, finish rollback even if Debugging was switched off.
 * Check both restore passes against the *original* fingerprint. */
static int commit_slice(int allowed)
{
    int rc = allowed || job.phase >= RESTORE ? advance_commit() : EXPIRED;
    if (!rc || !job.touched)
        return rc;
    if (job.phase >= RESTORE)
        return RESTORE_FAILED;
    close_pair(rc);
    if (!job.replacing) {
        int removed = remove_path(&target);
        if ((removed && removed != MISSING) || flush())
            return RESTORE_FAILED;
        job.touched = 0;
        return rc;
    }
    job.failure = rc;
    return start_pass(RESTORE) ? RESTORE_FAILED : 0;
}

static int retire_bootstrap(void)
{
    if (!handle) {
        total = 0;
        memcpy(target.text, BOOTSTRAP, sizeof BOOTSTRAP);
        memcpy(backup.text, CANONICAL, sizeof CANONICAL);
        int rc = open_read(&target, &handle, &job.bytes);
        if (rc)
            return rc == MISSING ? 0 : rc;
        uint32_t n;
        rc = open_read(&backup, &job.second, &n);
        if (!rc && (!n || n != job.bytes))
            rc = DIFFERENT_BOOTSTRAP;
        return rc;
    }
    if (job.done < job.bytes)
        return stream_slice();
    int rc = close_pair(0);
    if (!rc)
        rc = remove_path(&target);
    return rc ? rc : flush();
}

static int begin(void)
{
    uint8_t *buf = files_buffer();
    uint32_t header = op == OPEN_WRITE ? 8 : 0;
    uint32_t bytes = chunk - header;
    total = size = 0;
    /* Uploaders can export the Rockbox-compatible log. No other root
     * paths, nor any writes outside /Reprise, are accepted. */
    static const char log[] = "/.scrobbler.log";
    int export_log = op == OPEN_READ && bytes == sizeof log - 1 && !memcmp(buf, log, bytes);
    if (!export_log && !valid_path(buf + header, bytes))
        return BAD_TRANSFER;
    memcpy(target.text, buf + header, bytes);
    target.text[bytes] = 0;
    if (op == OPEN_READ)
        return open_read(&target, &handle, &size);
    memcpy(&size, buf, 4);
    memcpy(&expected_hash, buf + 4, 4);
    if (size > FILE_LIMIT)
        return BAD_SIZE;
    memcpy(stage.text, target.text, bytes);
    memcpy(stage.text + bytes, ".rvpart", 8);
    memcpy(backup.text, target.text, bytes);
    memcpy(backup.text + bytes, ".rvbak", 7);
    int rc = create(&stage, &handle);
    staging = !rc;
    return rc;
}

static int finish(int rc)
{
    /* Normal handoff stops us before unbinding the refusal. After an
     * unexpected unmount neither a stale handle nor its paths are usable;
     * a later upload recreates the staging file. */
    rc = close_pair(rc);
    if (staging) {
        int result = remove_path(&stage);
        if (!rc)
            rc = result;
        staging = 0;
    }
    if (!cfw_disk_idle())
        rc = job.touched ? RESTORE_FAILED : EXPIRED;
    memset(&job, 0, sizeof job);
    active = 0;
    return rc;
}

int files_apply(int allowed)
{
    if (state != BUSY)
        return 0;
    __asm__ volatile("" ::: "memory");
    int rc = EXPIRED;
    if (cfw_disk_idle() && (allowed || op == COMMIT)) {
        switch (op) {
        case OPEN_READ:
        case OPEN_WRITE:
            rc = begin();
            break;
        case WRITE_BLOCK:
        case READ_BLOCK:
            rc = op == WRITE_BLOCK ? write_exact(handle, chunk)
                                   : read_exact(handle, files_buffer(), chunk);
            if (!rc)
                total += chunk;
            break;
        case COMMIT:
            rc = commit_slice(allowed);
            if (!rc && handle) {
                uint32_t irq = rv_irq_save();
                progress_phase = job.phase;
                progress_bytes = job.done;
                rv_irq_restore(irq);
                return 1;
            }
            if (!rc)
                rc = job.failure;
            break;
        case RETIRE:
            rc = retire_bootstrap();
            if (!rc && handle)
                return 1;
            break;
        case CLOSE:
            rc = total == size ? 0 : BAD_SIZE;
            break;
        case ABORT:
            rc = 0;
            break;
        }
    }
    if (rc || op == COMMIT || op == ABORT || op == CLOSE || op == RETIRE)
        rc = finish(rc);
    publish(rc);
    return 0;
}

int files_stop(void)
{
    if (!active)
        return 0;
    state = BUSY;
    return files_apply(0);
}

void files_expire(void)
{
    uint32_t irq = rv_irq_save();
    int expired = active && (!cfw_disk_idle() ||
                             (state != BUSY && Clock_GetMicroseconds() - last_activity > SESSION_US));
    if (expired)
        state = BUSY;
    rv_irq_restore(irq);
    if (expired)
        files_stop();
}
