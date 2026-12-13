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
    __asm__ volatile("" ::: "memory");
    state = BUSY;
    return 1;
}

uint8_t *files_status(uint16_t nonce)
{
    static uint32_t reply[3];
    if (nonce != session)
        return NULL;
    reply[0] = state;
    __asm__ volatile("" ::: "memory");
    reply[1] = (uint32_t)error;
    reply[2] = op == OPEN_READ ? size : total;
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
    uint32_t access[4];
    ((void (*)(void *, unsigned))OSOS_VOLUME_ACCESS_INIT)(access, 0);
    void *fs = ((void *(*)(void *, int))OSOS_VOLUME_ACCESS_GET)(access, 1);
    int status = BAD_TRANSFER;
    if (fs) {
        void **vtable = *(void ***)fs;
        status = ((int (*)(void *))vtable[OSOS_VOLUME_FLUSH_SLOT / 4])(fs);
    }
    ((void (*)(void *))OSOS_VOLUME_ACCESS_DESTROY)(access);
    return status;
}

static int close_file(void **f, int rc)
{
    if (*f) {
        int result = File_CloseLegacyHandle(*f);
        *f = NULL;
        if (!rc)
            return result;
    }
    return rc;
}

static int open_read(struct path *p, void **out, uint32_t *bytes)
{
    void *f;
    int rc = File_OpenLegacyPath(p, 0x64617461, 1, &f);
    if (rc)
        return rc;
    rc = File_GetLegacyHandleSize(f, bytes);
    if (rc || *bytes > FILE_LIMIT)
        return close_file(&f, rc ? rc : BAD_SIZE);
    *out = f;
    return 0;
}

static int create(struct path *p, void **out)
{
    /* Mode 2 creates, but does not truncate. */
    int rc = File_DeleteLegacyPath(p);
    if (rc && rc != MISSING)
        return rc;
    void *f;
    rc = File_OpenLegacyPath(p, 0x64617461, 2, &f);
    if (!rc)
        *out = f;
    return rc;
}

static int read_exact(void *f, uint8_t *buf, uint32_t bytes)
{
    uint32_t got = 0;
    int rc = File_ReadLegacyHandle(f, buf, bytes, 0, &got);
    return rc ? rc : got == bytes ? 0 : BAD_SIZE;
}

static int write_exact(void *f, uint32_t bytes)
{
    uint32_t wrote = 0;
    int rc = File_WriteLegacyHandle(f, files_buffer(), bytes, 1, &wrote);
    return rc ? rc : wrote == bytes ? 0 : BAD_SIZE;
}

/* Stream locally, never through the USB task. For a copy, fingerprint the
 * input and reopen the flushed destination before trusting it. */
static int stream(void *from, void *to, uint32_t bytes, uint32_t *hash)
{
    uint8_t *buf = files_buffer();
    uint32_t h = FNV_INIT;
    while (bytes) {
        uint32_t n = bytes < FILE_TRANSFER ? bytes : FILE_TRANSFER;
        int rc = read_exact(from, buf, n);
        if (rc)
            return rc;
        for (uint32_t i = 0; i < n; i++)
            h = (h ^ buf[i]) * 16777619u;
        if (to && (rc = write_exact(to, n)))
            return rc;
        bytes -= n;
    }
    *hash = h;
    return 0;
}

static int verify(struct path *p, uint32_t bytes, uint32_t hash)
{
    void *f = NULL;
    uint32_t n, actual;
    int rc = open_read(p, &f, &n);
    if (!rc && bytes != n)
        rc = BAD_SIZE;
    if (!rc)
        rc = stream(f, NULL, n, &actual);
    if (!rc && actual != hash)
        rc = BAD_HASH;
    return close_file(&f, rc);
}

static int copy_verified(void *from, struct path *dest, uint32_t bytes,
                         const uint32_t *expected)
{
    uint32_t hash;
    void *to = NULL;
    int rc = create(dest, &to);
    if (!rc)
        rc = stream(from, to, bytes, &hash);
    rc = close_file(&to, rc);
    rc = close_file(&from, rc);
    if (!rc && expected && hash != *expected)
        rc = BAD_HASH;
    if (!rc)
        rc = flush();
    return rc ? rc : verify(dest, bytes, hash);
}

/* No reliable OSOS rename. Keep the destination intact until both incoming
 * bytes and a rollback copy are on disk. The last .rvbak remains available
 * across power loss; replacing the live file itself is NOT atomic. */
static int commit(void)
{
    if (total != size)
        return BAD_SIZE;
    int rc = close_file(&handle, 0);
    if (!rc)
        rc = flush();
    if (!rc)
        rc = verify(&stage, size, expected_hash);
    if (rc)
        return rc;
    void *from = NULL;
    uint32_t n;
    rc = open_read(&target, &from, &n);
    int replacing = rc != MISSING;
    if (replacing) {
        if (rc)
            return rc;
        rc = copy_verified(from, &backup, n, NULL);
        if (rc)
            return rc;
    }
    rc = open_read(&stage, &from, &n);
    if (rc)
        return rc;
    if (n != size)
        return close_file(&from, BAD_SIZE);
    rc = copy_verified(from, &target, n, &expected_hash);
    if (rc) {
        if (replacing) {
            if (open_read(&backup, &from, &n) || copy_verified(from, &target, n, NULL))
                return RESTORE_FAILED;
        } else {
            File_DeleteLegacyPath(&target);
        }
    }
    return rc;
}

static int retire_bootstrap(void)
{
    struct path boot = {0, BOOTSTRAP}, installed = {0, CANONICAL};
    uint8_t *buf = files_buffer();
    void *a = NULL, *b = NULL;
    uint32_t n, left;
    int rc = open_read(&boot, &a, &left);
    if (rc == MISSING)
        return 0;
    if (!rc)
        rc = open_read(&installed, &b, &n);
    if (!rc && (!n || n != left))
        rc = DIFFERENT_BOOTSTRAP;
    while (!rc && left) {
        n = left < FILE_TRANSFER / 2 ? left : FILE_TRANSFER / 2;
        rc = read_exact(a, buf, n);
        if (!rc)
            rc = read_exact(b, buf + n, n);
        if (!rc && memcmp(buf, buf + n, n))
            rc = DIFFERENT_BOOTSTRAP;
        left -= n;
    }
    rc = close_file(&a, rc);
    rc = close_file(&b, rc);
    if (!rc)
        rc = File_DeleteLegacyPath(&boot);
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
    if (!cfw_disk_idle()) {
        handle = NULL;
        staging = 0;
        active = 0;
        return EXPIRED;
    }
    rc = close_file(&handle, rc);
    if (staging) {
        int result = File_DeleteLegacyPath(&stage);
        if (!rc)
            rc = result;
        staging = 0;
    }
    active = 0;
    return rc;
}

void files_apply(int allowed)
{
    if (state != BUSY)
        return;
    __asm__ volatile("" ::: "memory");
    int rc = BAD_TRANSFER;
    if (allowed && cfw_disk_idle()) {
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
            rc = commit();
            break;
        case RETIRE:
            total = 0;
            rc = retire_bootstrap();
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
}

void files_stop(void)
{
    if (active) {
        state = BUSY;
        publish(finish(EXPIRED));
    }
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
