/* SPDX-License-Identifier: GPL-3.0-only */

#include "config.h"
#include "system.h"
#include "file.h"
#include "dir.h"
#include "file_internal.h"
#include "disk.h"
#include "fat.h"
#include "ata.h"
#include "errno.h"
#include "string.h"
#include "upload.h"
#include "hfs-upload.h"
#include "sha256.h"
#include "crc32.h"
#include "renew_layout.h"

UPLOAD_CONFIG_QUALIFIER struct upload_config upload_config = {.tag = "REPRISE-UPLOAD2"};
/* The file being handled: the image config first, then each NEXT request. */
static struct upload_config current;
static int fd = -1;
static bool hfs, mounted, writes_enabled, closed, more;

struct file_digest {
    uint32_t size;
    uint8_t sha256[32];
};

/* HFS+ files staged since the last publish, read back after it. */
static struct {
    char path[192];
    struct file_digest digest;
} batch[HFS_BATCH];

static uint64_t data_start, data_end;
static char temporary[64];
static bool swept_staging;
static struct sha256 hash;

#define PREVIOUS RENEW_ROOT "/Previous"
#define DEFAULT_THEME RENEW_ROOT "/Themes/renew-dark.rvt"
#define PREVIOUS_ACTIVE PREVIOUS "/Firmware/active.bin"
#define MIGRATION_RECEIPT RENEW_ROOT "/Firmware/migration-v1.done"
#define RECEIPT_DATA "RenewOS migration v1\n"
#define MIGRATION_FAILED (-359)
#define UNSAFE_ACTIVATION (-360)
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

/* Keep each loader before its image: the low bit identifies the file in
   removal reports; the index identifies its bit in inspection reports. */
static const char *const firmware_files[] = {
    RENEW_LOADER,
    RENEW_FIRMWARE,
    "/Reprise/Firmware/loader.bin",
    "/Reprise/Firmware/reprise.bin",
    "/cfw-loader.bin",
    "/osos-cfw.bin",
};

static int exists(const char *path)
{
    return hfs ? hfs_upload_exists(path) : file_exists(path);
}

static bool under(const char *path, const char *root)
{
    size_t n = strlen(root);
    return !strncasecmp(path, root, n) && (!path[n] || path[n] == '/');
}

/* Enabled only after the partition layout and mounted volume agree. */
int upload_write_allowed(uint64_t sector, int count)
{
    if (!writes_enabled || count <= 0 || sector < data_start || sector >= data_end ||
        (uint64_t)count > data_end - sector) {
        UPLOAD_RESULT->rejected++;
        return 0;
    }
    return 1;
}

static bool path_valid(const char *path, bool allow_utf8)
{
    if (path[0] != '/' || !path[1])
        return false;
    unsigned start = 1;
    for (unsigned i = 1; i < 192; ++i) {
        unsigned c = (unsigned char)path[i];
        if (c == '/' || !c) {
            unsigned n = i - start;
            if (!n || (n == 1 && path[start] == '.') ||
                (n == 2 && path[start] == '.' && path[start + 1] == '.') ||
                path[i - 1] == '.' || path[i - 1] == ' ')
                return false;
            if (!c)
                return true;
            start = i + 1;
        } else if (c < 32 || c == 127 || (!allow_utf8 && c > 127) ||
                   strchr("\\:*?\"<>|", c))
            return false;
    }
    return false;
}

void upload_fail(int rc)
{
    if (!UPLOAD_RESULT->rc) {
        UPLOAD_RESULT->rc = rc;
        UPLOAD_RESULT->error_no = errno;
    }
    UPLOAD_RESULT->state = 4;
}

void upload_close(void)
{
    if (closed)
        return;
    closed = true;
    if (hfs_upload_staged())
        upload_fail(-318);
    if (fd >= 0) {
        int result = close(fd);
        fd = -1;
        if (result)
            upload_fail(-320);
    }
    if (mounted) {
        int result = disk_unmount_all();
        mounted = false;
        if (result != 1)
            upload_fail(-321);
    }
    writes_enabled = false;
    ata_sleepnow();
}

static bool current_valid(void)
{
    memcpy(UPLOAD_RESULT->path, current.path, sizeof(current.path));
    UPLOAD_RESULT->size = current.size;
    return path_valid(current.path, false) && strncasecmp(current.path, "/.reprise-", 10) &&
           strncasecmp(current.path, "/.renewos-", 10) && current.size <= UPLOAD_LIMIT;
}

static void prepare_file(void)
{
    const char *path = current.path;
    if (under(path, "/Reprise") || under(path, "/Revola") ||
        under(path, PREVIOUS) || under(path, firmware_files[4]) ||
        under(path, firmware_files[5])) {
        upload_fail(-302);
        return;
    }
    /* An update must have saved the previous set and disarmed the boot
       marker before publishing a replacement. Activate only in its own batch. */
    if ((!strcasecmp(path, RENEW_ACTIVE) &&
         (current.size != 16 || more || hfs_upload_staged())) ||
        ((!strcasecmp(path, firmware_files[0]) || !strcasecmp(path, firmware_files[1]) ||
          !strcasecmp(path, RENEW_SYSTEM) || !strcasecmp(path, RENEW_ACTIVE)) &&
         exists(RENEW_ACTIVE) != 0)) {
        upload_fail(UNSAFE_ACTIVATION);
        return;
    }
    if (hfs) {
        int rc = hfs_upload_plan(current.path, current.size, current.overwrite);
        if (rc)
            upload_fail(rc);
        else
            UPLOAD_RESULT->state = 1;
        return;
    }
    sector_t free_kib;
    if (!fat_size(IF_MV(0, ) NULL, &free_kib) ||
        (uint64_t)free_kib * 1024 <
            (uint64_t)current.size + fat_get_cluster_size(IF_MV(0))) {
        upload_fail(-322);
        return;
    }
    if (!current.overwrite && file_exists(current.path)) {
        upload_fail(-304);
        return;
    }
    UPLOAD_RESULT->state = 1;
}

/* Split the batch bit off the mode: only uploads take it. */
static bool take_mode(void)
{
    more = current.overwrite & UPLOAD_MORE;
    current.overwrite &= ~UPLOAD_MORE;
    return !more || current.overwrite <= 1;
}

static bool load_config(void)
{
    const volatile uint8_t *source = (const volatile uint8_t *)&upload_config;
    for (unsigned i = 0; i < sizeof(current); ++i)
        ((uint8_t *)&current)[i] = source[i];
    if (current_valid() && take_mode() &&
        (current.overwrite <= 3 || current.overwrite == PREPARE_INSTALL ||
         ((current.overwrite == RESTORE_PREVIOUS || current.overwrite == REMOVE_LEGACY) &&
          !current.size)))
        return true;
    upload_fail(-302);
    return false;
}

#define REMOVE_DEPTH 8
static char tree[256];

/* Sweep only the selected product's exact nonce staging names. */
static bool staged_name(const char *name)
{
    const char *prefix = current.overwrite == REMOVE_LEGACY ? ".reprise-" : ".renewos-";
    if (strlen(name) != 9 + 32 + 5 || strncasecmp(name, prefix, 9) ||
        strcasecmp(name + 9 + 32, ".part"))
        return false;
    for (unsigned i = 9; i < 9 + 32; ++i)
        if (!strchr("0123456789abcdefABCDEF", name[i]))
            return false;
    return true;
}

static bool firmware_path(const char *path)
{
    for (unsigned i = 0; i < COUNT(firmware_files); ++i)
        if (!strcasecmp(path, firmware_files[i]))
            return true;
    return false;
}

/* Append the child of tree[length] after the first `skip` children to tree. Returns 1
   for a directory, 0 for a file, -1 when none is left and -2 on error. The directory
   is closed before the caller deletes anything. */
static int first_child(size_t length, bool staged, unsigned skip)
{
    DIR *dir = opendir(length ? tree : "/");
    if (!dir)
        return -2;
    int kind = -1;
    struct DIRENT *entry;
    while ((entry = readdir(dir))) {
        const char *name = entry->d_name;
        if (!strcmp(name, ".") || !strcmp(name, "..") || (staged && !staged_name(name)))
            continue;
        if (skip) {
            skip--;
            continue;
        }
        size_t n = strlen(name);
        if (length + 1 + n >= sizeof(tree)) {
            kind = -2;
            break;
        }
        tree[length] = '/';
        memcpy(tree + length + 1, name, n + 1);
        kind = dir_get_info(dir, entry).attribute & ATTR_DIRECTORY ? 1 : 0;
        break;
    }
    if (closedir(dir)) {
        tree[length] = 0;
        kind = -2;
    }
    return kind;
}

static unsigned remove_staged_files(void)
{
    unsigned bits = 0, skip = 0;
    for (int kind; (kind = first_child(0, true, skip)) >= 0;) {
        if (kind == 1) {
            skip++;
        } else if (remove(tree)) {
            skip++;
            bits |= 128;
        } else {
            bits |= 8;
        }
    }
    return bits;
}

/* Deletes what it can below tree[length], skipping the firmware files and anything
   that refuses to go, so one stuck entry never stops the rest. The caller removes the
   directory itself. */
static void remove_tree(size_t length, unsigned depth)
{
    unsigned skip = 0;
    for (int kind; (kind = first_child(length, false, skip)) >= 0; tree[length] = 0) {
        if (kind == 1) {
            if (depth < REMOVE_DEPTH)
                remove_tree(strlen(tree), depth + 1);
            if (rmdir(tree))
                skip++;
        } else if (firmware_path(tree) || remove(tree)) {
            skip++;
        }
    }
}

/* Explicit uninstall only. Migration never deletes a legacy installation. */
static const char *const folders[] = {
    RENEW_ROOT, "/Reprise", "/Revola/Extensions", "/Revola/Data"};
/* The theme packs releases through 0.4.0 read. Their folders go once they are empty;
   /Revola and /themes likewise, so anything else there stays. */
static const char *const theme_packs[] = {"/themes/default/theme.bin",
                                          "/themes/dark/theme.bin"};
static const char *const parents[] = {
    RENEW_ROOT "/Firmware", RENEW_ROOT, "/Reprise/Firmware", "/Reprise",
    "/Revola/Extensions", "/Revola/Data", "/Revola", "/themes/default",
    "/themes/dark", "/themes"};

/* existing_files bits 0-3 report what was deleted: companion, firmware, the folders and
   theme packs, staged uploads; bits 4-7 report the same four when something of them
   remains. Missing entries are neither. The loader/image pairs go last; the
   host restores Apple's bootloader whatever remains. */
static void remove_installation(void)
{
    uint32_t *bits = &STORAGE_RESULT->existing_files;
    writes_enabled = true;
    bool had = false, left = false;
    bool legacy = current.overwrite == REMOVE_LEGACY;
    for (unsigned i = legacy; i < (legacy ? COUNT(folders) : 1); ++i) {
        strcpy(tree, folders[i]);
        if (dir_exists(tree)) {
            had = true;
            remove_tree(strlen(tree), 0);
        }
    }
    for (unsigned i = 0; legacy && i < COUNT(theme_packs); ++i)
        if (file_exists(theme_packs[i])) {
            had = true;
            if (remove(theme_packs[i]))
                left = true;
        }
    for (unsigned i = legacy ? 2 : 0; i < (legacy ? COUNT(firmware_files) : 2); ++i)
        if (file_exists(firmware_files[i]))
            *bits |= remove(firmware_files[i]) ? 16u << (i & 1) : 1u << (i & 1);
    for (unsigned i = legacy ? 2 : 0; i < (legacy ? COUNT(parents) : 2); ++i)
        if (dir_exists(parents[i]) && rmdir(parents[i]) && i < 6)
            left = true;
    if (had)
        *bits |= left ? 64 : 4;
    *bits |= remove_staged_files();
    writes_enabled = false;
}

#define MAX_EXTENSIONS 200
#define EXTENSIONS ((struct extension_entry *)UPLOAD_DATA)

static unsigned extension_count;
static bool have_inventory;
static uint8_t rvx_prefix[1052], rvx_chunk[2048];

const struct extension_entry *upload_extension_entry(unsigned index)
{
    return have_inventory && index <= extension_count ? EXTENSIONS + index : NULL;
}

static uint32_t little(const uint8_t *p)
{
    return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

struct inventory_folder {
    const char *path;
    unsigned number;
};

static void inventory_identity(struct extension_entry *entry, uint64_t bytes,
                               uint32_t hash)
{
    const uint8_t *h = rvx_prefix, *m = h + 28;
    uint32_t ml = little(h + 16), count = little(h + 20), modules = little(m + 16),
             sites = little(m + 20);
    if (little(h) != 0x30585652 || little(h + 4) != 1 || hash != little(h + 24) ||
        ml < 56 || ml > 1024 || !count || count > 4096 ||
        28 + ((ml + 3) & ~3u) + count * 20 > bytes || little(m) != 0x464d5652 ||
        little(m + 4) != 5 || !modules || modules > 15 || modules > count || sites > 8)
        return;
    unsigned strings = 56 + modules * 8 + sites * 12, idoff = m[28] | (m[29] << 8);
    if (little(m + 8) > little(h + 8) ||
        (little(m + 8) >> 16) != (little(h + 8) >> 16) || m[ml - 1] != 0 ||
        (m[52] | (m[53] << 8)) > 4 || (m[54] | (m[55] << 8)) > (m[52] | (m[53] << 8)))
        return;
    if (strings >= ml || little(m + 24) != ml - strings || idoff >= ml - strings)
        return;
    const uint8_t *id = m + strings + idoff;
    unsigned i = 0;
    while (i < ml - strings - idoff && i < sizeof entry->id && id[i]) {
        unsigned c = id[i];
        if (!(c >= 'a' && c <= 'z') &&
            !(i && ((c >= '0' && c <= '9') || c == '-' || c == '_')))
            return;
        ++i;
    }
    if (i && i < sizeof entry->id && i < ml - strings - idoff) {
        memcpy(entry->id, id, i);
        entry->sdk = little(h + 8);
        entry->target = little(h + 12);
        entry->minimum = little(m + 8);
    }
}

static int inventory_file(const char *name, const uint8_t *fork, void *context)
{
    struct inventory_folder *folder = context;
    size_t len = strlen(name);
    if (len < 5 || strcasecmp(name + len - 4, ".rvx") || !strncmp(name, "._", 2))
        return 0;
    if (extension_count == MAX_EXTENSIONS || len >= sizeof EXTENSIONS[0].name)
        return -358;
    struct extension_entry *entry = &EXTENSIONS[extension_count++];
    memset(entry, 0, sizeof *entry);
    memcpy(entry->name, name, len + 1);
    entry->folder = folder->number;
    int input = -1, rc = 0;
    uint64_t bytes;
    if (fork) {
        bytes = 0;
        for (unsigned i = 0; i < 8; i++)
            bytes = (bytes << 8) | fork[i];
    } else {
        char path[256];
        size_t parent = strlen(folder->path);
        memcpy(path, folder->path, parent);
        path[parent] = '/';
        memcpy(path + parent + 1, name, len + 1);
        input = open(path, O_RDONLY);
        if (input < 0)
            return -358;
        bytes = filesize(input);
    }
    if (bytes < 84 || bytes > 16u * 1024 * 1024)
        goto done;
    uint32_t hash = 2166136261u;
    for (uint32_t pos = 0; pos < bytes;) {
        unsigned n = MIN(bytes - pos, sizeof rvx_chunk);
        if (fork ? hfs_upload_fork_read(fork, pos, rvx_chunk, n) != 0
                 : read(input, rvx_chunk, n) != (int)n) {
            rc = -358;
            goto done;
        }
        if (pos < sizeof rvx_prefix)
            memcpy(rvx_prefix + pos, rvx_chunk, MIN(n, sizeof rvx_prefix - pos));
        for (unsigned j = pos ? 0 : 28; j < n; j++)
            hash = (hash ^ rvx_chunk[j]) * 16777619u;
        pos += n;
    }
    inventory_identity(entry, bytes, hash);
done:
    if (input >= 0 && close(input))
        rc = -358;
    return rc;
}

static int migration_receipt(void)
{
    const char expected[] = RECEIPT_DATA;
    char actual[sizeof expected];
    int found = exists(MIGRATION_RECEIPT);
    if (found <= 0)
        return found;
    if (hfs) {
        uint32_t n;
        if (hfs_upload_open(MIGRATION_RECEIPT, &n))
            return -358;
        if (n != sizeof expected - 1)
            return 0;
        if (hfs_upload_read(0, actual, n))
            return -358;
    } else {
        int f = open(MIGRATION_RECEIPT, O_RDONLY);
        if (f < 0)
            return -358;
        off_t size = filesize(f);
        if (size != (off_t)sizeof expected - 1)
            return close(f) || size < 0 ? -358 : 0;
        int n = read(f, actual, sizeof actual);
        if (close(f) || n != (int)sizeof expected - 1)
            return -358;
    }
    /* Torn receipts can be safely replaced after create-only migration.
       A read failure, in contrast, must not be mistaken for a missing file. */
    return !memcmp(actual, expected, sizeof expected - 1);
}

static int inventory_extensions(void)
{
    extension_count = 0;
    have_inventory = false;
    int receipt = migration_receipt();
    if (receipt < 0)
        return receipt;
    struct inventory_folder folders[] = {{RENEW_EXTENSIONS, 4},
                                         {"/Reprise/Extensions", 1},
                                         {"/Revola/Extensions", 2}};
    for (unsigned i = 0; i < COUNT(folders); ++i) {
        struct inventory_folder *folder = &folders[i];
        int rc = 0;
        if (hfs)
            rc = hfs_upload_list(folder->path, true, inventory_file, folder);
        else if (dir_exists(folder->path)) {
            DIR *dir = opendir(folder->path);
            if (!dir)
                return -358;
            struct DIRENT *ent;
            while ((ent = readdir(dir)) && !rc) {
                if (!(dir_get_info(dir, ent).attribute & ATTR_DIRECTORY))
                    rc = inventory_file(ent->d_name, NULL, folder);
            }
            if (closedir(dir))
                rc = -358;
        }
        if (rc)
            return rc;
    }
    memset(EXTENSIONS + extension_count, 0, sizeof EXTENSIONS[0]);
    EXTENSIONS[extension_count].folder = receipt ? 3 : 0;
    have_inventory = true;
    return 0;
}

/* The same report as remove_installation, in one catalog rebuild. HFS+
   uploads leave no unfinished files. */
static int remove_hfs_installation(void)
{
    uint32_t *bits = &STORAGE_RESULT->existing_files;
    bool legacy = current.overwrite == REMOVE_LEGACY;
    struct hfs_removal set[HFS_REMOVE_ROOTS];
    _Static_assert(COUNT(folders) + COUNT(theme_packs) + COUNT(firmware_files) <=
                   HFS_REMOVE_ROOTS, "installation root limit");
    unsigned n = 0;
    for (unsigned i = legacy; i < (legacy ? COUNT(folders) : 1); ++i)
        set[n++] = (struct hfs_removal){folders[i], true, 0};
    for (unsigned i = 0; legacy && i < COUNT(theme_packs); ++i)
        set[n++] = (struct hfs_removal){theme_packs[i], false, 0};
    unsigned other = n;
    for (unsigned i = legacy ? 2 : 0; i < (legacy ? COUNT(firmware_files) : 2); ++i)
        set[n++] = (struct hfs_removal){firmware_files[i], false, 0};
    writes_enabled = true;
    int rc = hfs_upload_remove(set, n);
    writes_enabled = false;
    if (rc)
        return rc;
    bool had = false, left = false;
    for (unsigned i = 0; i < other; ++i) {
        had |= set[i].outcome != 0;
        left |= set[i].outcome == 1;
    }
    if (had)
        *bits |= left ? 64 : 4;
    for (unsigned i = 0; i < n - other; ++i)
        if (set[other + i].outcome)
            *bits |= set[other + i].outcome == 2 ? 1u << (i & 1) : 16u << (i & 1);
    return 0;
}

static int prepare_install(bool restore);

static int inspect_storage(void)
{
    const char *const extra[] = {RENEW_SYSTEM, RENEW_ACTIVE, PREVIOUS_ACTIVE};
    for (unsigned i = 0; i < COUNT(firmware_files) + COUNT(extra); ++i) {
        int found = exists(i < COUNT(firmware_files) ? firmware_files[i]
                                                      : extra[i - COUNT(firmware_files)]);
        if (found < 0)
            return found;
        if (found)
            STORAGE_RESULT->existing_files |= 1u << i;
    }
    return inventory_extensions();
}

static int check_space(void)
{
    uint64_t overhead;
    if (hfs) {
        STORAGE_RESULT->free_bytes = hfs_upload_free_bytes();
        overhead = hfs_upload_overhead();
    } else {
        sector_t free_kib;
        if (!fat_size(IF_MV(0, ) NULL, &free_kib))
            return -322;
        STORAGE_RESULT->free_bytes = (uint64_t)free_kib * 1024;
        overhead = fat_get_cluster_size(IF_MV(0));
    }
    uint64_t available = STORAGE_RESULT->free_bytes;
    return overhead > available || available - overhead < current.size ? -322 : 0;
}

static void storage_operation(unsigned bytes)
{
    STORAGE_RESULT->start = data_start;
    STORAGE_RESULT->end = data_end;
    STORAGE_RESULT->sector_bytes = bytes;
    STORAGE_RESULT->existing_files = 0;
    int rc = check_space();
    if (current.overwrite == 3 || current.overwrite == REMOVE_LEGACY) {
        /* Removal must work on a full disk. */
        rc = 0;
        if (hfs)
            rc = remove_hfs_installation();
        else
            remove_installation();
    } else if (!rc && current.overwrite == 2) {
        rc = inspect_storage();
    } else if (!rc) {
        writes_enabled = true;
        if (!hfs)
            remove_staged_files();
        rc = prepare_install(current.overwrite == RESTORE_PREVIOUS);
        writes_enabled = false;
    }
    if (rc)
        upload_fail(rc);
    else
        UPLOAD_RESULT->state = 4;
}

/* The disk holds an HFS+ volume, behind an Apple Partition Map at the start of
   the disk or after the hidden firmware partition. Returns false, without
   touching the result, when there is none. */
bool upload_prepare_hfs(uint64_t sectors)
{
    uint64_t free_bytes;
    int rc = hfs_upload_mount(sectors, &data_start, &data_end, &free_bytes);
    if (rc == HFS_UPLOAD_NOT_FOUND)
        return false;
    if (!load_config())
        return true;
    if (rc) {
        upload_fail(rc);
        return true;
    }
    hfs = true;
    if (current.overwrite < 2) {
        prepare_file();
        return true;
    }
    storage_operation(512);
    return true;
}

void upload_prepare(uint64_t start, uint64_t end, unsigned bytes)
{
    if (!load_config())
        return;
    const char hex[] = "0123456789abcdef";
    memcpy(temporary, "/.renewos-", 10);
    for (unsigned i = 0; i < 16; ++i) {
        temporary[10 + 2 * i] = hex[UPLOAD_RESULT->nonce[i] >> 4];
        temporary[11 + 2 * i] = hex[UPLOAD_RESULT->nonce[i] & 15];
    }
    memcpy(temporary + 42, ".part", 6);
    filesystem_init();
    int mounts = disk_mount_all();
    mounted = mounts > 0;
    struct partinfo p;
    bool match = false;
    for (int i = 0; i < 4; ++i)
        if (disk_partinfo(i, &p) && (p.type == 0x0b || p.type == 0x0c) &&
            p.start == start && p.size == end - start)
            match = true;
    if (mounts != 1 || !match ||
        (unsigned)fat_get_bytes_per_sector(IF_MV(0)) != bytes) {
        upload_fail(-303);
        return;
    }
    data_start = start;
    data_end = end;
    if (current.overwrite < 2) {
        prepare_file();
        return;
    }
    storage_operation(bytes);
}

/* Queues another file on the mounted volume once the previous one is complete.
   `next` carries the nonce where the image config carries its tag. */
void upload_next(const struct upload_config *next)
{
    if (UPLOAD_RESULT->state != 4 || UPLOAD_RESULT->rc || current.overwrite > 1)
        return;
    memcpy(&current, next, sizeof(current));
    UPLOAD_RESULT->received = 0;
    UPLOAD_RESULT->written = 0;
    UPLOAD_RESULT->verified = 0;
    UPLOAD_RESULT->error_no = 0;
    UPLOAD_RESULT->rejected = 0;
    memset(UPLOAD_RESULT->source_sha256, 0, sizeof(UPLOAD_RESULT->source_sha256));
    memset(UPLOAD_RESULT->disk_sha256, 0, sizeof(UPLOAD_RESULT->disk_sha256));
    if (!current_valid() || !take_mode() || current.overwrite > 1) {
        upload_fail(-302);
        return;
    }
    prepare_file();
}

static void begin_readback(void)
{
    sha256_final(&hash, UPLOAD_RESULT->source_sha256);
    for (unsigned i = 0; i < 32; ++i)
        if (UPLOAD_RESULT->source_sha256[i] != current.sha256[i]) {
            upload_fail(-305);
            return;
        }
    if (hfs) {
        if (ata_flush()) {
            upload_fail(-306);
            return;
        }
        sha256_init(&hash);
        UPLOAD_RESULT->state = 3;
        return;
    }
    if (fsync(fd)) {
        upload_fail(-306);
        return;
    }
    int rc = close(fd);
    fd = -1;
    if (rc) {
        upload_fail(-307);
        return;
    }
    upload_close();
    if (UPLOAD_RESULT->rc)
        return;
    closed = false;
    int mounts = disk_mount_all();
    mounted = mounts > 0;
    if (mounts != 1) {
        upload_fail(-308);
        return;
    }
    fd = open(temporary, O_RDONLY);
    if (fd < 0 || filesize(fd) != (off_t)current.size) {
        upload_fail(-309);
        return;
    }
    sha256_init(&hash);
    UPLOAD_RESULT->state = 3;
}

void upload_start(void)
{
    writes_enabled = true;
    if (hfs) {
        sha256_init(&hash);
        if (!current.size)
            begin_readback();
        return;
    }
    if (!swept_staging) {
        remove_staged_files();
        swept_staging = true;
    }
    fd = open(temporary, O_WRONLY | O_CREAT | O_EXCL, 0666);
    if (fd < 0) {
        upload_fail(-310);
        return;
    }
    sha256_init(&hash);
    if (!current.size)
        begin_readback();
}

void upload_write(unsigned bytes)
{
    if ((!hfs && fd < 0) || bytes > UPLOAD_CHUNK ||
        bytes > current.size - UPLOAD_RESULT->written) {
        upload_fail(-311);
        return;
    }
    sha256_update(&hash, UPLOAD_DATA, bytes);
    ssize_t n = bytes;
    if (hfs) {
        if (hfs_upload_data(UPLOAD_RESULT->written, UPLOAD_DATA, bytes, true))
            n = -1;
    } else {
        n = write(fd, UPLOAD_DATA, bytes);
    }
    if (n > 0)
        UPLOAD_RESULT->written += n;
    if (n != (ssize_t)bytes) {
        upload_fail(-312);
        return;
    }
    if (UPLOAD_RESULT->written == current.size)
        begin_readback();
}

static int create_parents(const char *path)
{
    char parent[sizeof(current.path)];
    strcpy(parent, path);
    for (char *slash = strchr(parent + 1, '/'); slash; slash = strchr(slash + 1, '/')) {
        *slash = 0;
        if (!dir_exists(parent) && mkdir(parent))
            return -1;
        *slash = '/';
    }
    return 0;
}

/* Read a file under its final name, the one the bootloader opens, and hash it
   again. Its data was verified before the rename or the HFS+ publish, so a
   mismatch here is a directory or allocation fault of the path. */
static int readback(const char *path, uint32_t expected, const uint8_t *sha256)
{
    uint32_t size;
    if (hfs ? hfs_upload_open(path, &size) != 0 : (fd = open(path, O_RDONLY)) < 0)
        return -1;
    if (!hfs)
        size = filesize(fd);
    struct sha256 again;
    sha256_init(&again);
    bool ok = size == expected;
    for (unsigned pos = 0; ok && pos < size;) {
        unsigned count = MIN(size - pos, UPLOAD_CHUNK);
        ok = hfs ? hfs_upload_read(pos, UPLOAD_DATA, count) == 0
                 : read(fd, UPLOAD_DATA, count) == (ssize_t)count;
        sha256_update(&again, UPLOAD_DATA, count);
        pos += count;
    }
    uint8_t digest[32];
    sha256_final(&again, digest);
    int rc = 0;
    if (!hfs) {
        rc = close(fd);
        fd = -1;
    }
    return !ok || rc || memcmp(digest, sha256, 32);
}

/* Storage modes run before USB starts. Use its transfer buffer to stream
   copies: no whole user files, firmware or catalog images live in RAM. */
static int open_source(const char *path, uint32_t *size)
{
    if (hfs)
        return hfs_upload_open(path, size);
    int f = open(path, O_RDONLY);
    if (f < 0)
        return MIGRATION_FAILED;
    off_t n = filesize(f);
    if ((uint64_t)n > UPLOAD_LIMIT) {
        close(f);
        return MIGRATION_FAILED;
    }
    *size = n;
    return f;
}

static bool read_source(int f, uint32_t pos, void *buf, unsigned n)
{
    return hfs ? !hfs_upload_read(pos, buf, n) : read(f, buf, n) == (ssize_t)n;
}

static int read_exact(const char *path, void *buf, unsigned n)
{
    uint32_t size;
    int f = open_source(path, &size);
    if (f < 0)
        return f;
    int rc = size != n ? UNSAFE_ACTIVATION :
             read_source(f, 0, buf, n) ? 0 : MIGRATION_FAILED;
    if (!hfs && close(f))
        rc = MIGRATION_FAILED;
    return rc;
}

static int publish_batch(void)
{
    unsigned staged = hfs_upload_staged();
    if (!staged)
        return 0;
    int rc = hfs_upload_commit();
    for (unsigned i = 0; !rc && i < staged; ++i) {
        const struct file_digest *d = &batch[i].digest;
        if (readback(batch[i].path, d->size, d->sha256)) {
            memcpy(UPLOAD_RESULT->path, batch[i].path, sizeof(UPLOAD_RESULT->path));
            rc = -317;
        }
    }
    return rc;
}

/* Stage missing user files or a replacement backup/restore file. An inline
   source is used only for the small local checksum record. */
static int copy_file(const char *from, const char *to, const void *data,
                     struct file_digest *digest, bool replace)
{
    if (!replace) {
        int found = exists(to);
        if (found)
            return found < 0 ? found : 0;
    }
    int src = -1, out = -1, rc = 0;
    if (!data) {
        src = open_source(from, &digest->size);
        if (src < 0)
            return src;
    }
    if (hfs) {
        rc = hfs_upload_plan(to, digest->size, replace);
    } else {
        out = open(temporary, O_WRONLY | O_CREAT | O_EXCL, 0666);
        if (out < 0)
            rc = MIGRATION_FAILED;
    }
    sha256_init(&hash);
    for (unsigned pos = 0; !rc && pos < digest->size;) {
        unsigned n = MIN(digest->size - pos, UPLOAD_CHUNK);
        if (data)
            memcpy(UPLOAD_DATA, (const uint8_t *)data + pos, n);
        else if (!read_source(src, pos, UPLOAD_DATA, n)) {
            rc = MIGRATION_FAILED;
            break;
        }
        sha256_update(&hash, UPLOAD_DATA, n);
        if (hfs ? hfs_upload_data(pos, UPLOAD_DATA, n, true) != 0
                : write(out, UPLOAD_DATA, n) != (ssize_t)n)
            rc = MIGRATION_FAILED;
        pos += n;
    }
    if (!hfs && src >= 0 && close(src))
        rc = MIGRATION_FAILED;
    if (out >= 0) {
        if (!rc && fsync(out))
            rc = MIGRATION_FAILED;
        if (close(out))
            rc = MIGRATION_FAILED;
    }
    if (rc)
        return rc;
    sha256_final(&hash, digest->sha256);
    if (hfs) {
        /* Never publish bad data that a resumed create-only copy would skip. */
        sha256_init(&hash);
        for (unsigned pos = 0; pos < digest->size;) {
            unsigned n = MIN(digest->size - pos, UPLOAD_CHUNK);
            if (hfs_upload_data(pos, UPLOAD_DATA, n, false))
                return MIGRATION_FAILED;
            sha256_update(&hash, UPLOAD_DATA, n);
            pos += n;
        }
        uint8_t actual[32];
        sha256_final(&hash, actual);
        if (memcmp(actual, digest->sha256, sizeof actual))
            return -314;
        unsigned i = hfs_upload_staged() - 1;
        strcpy(batch[i].path, to);
        batch[i].digest = *digest;
        return i + 1 == HFS_BATCH ? publish_batch() : 0;
    }
    if (readback(temporary, digest->size, digest->sha256) ||
        create_parents(to) || (!replace && file_exists(to)) || rename(temporary, to) ||
        readback(to, digest->size, digest->sha256))
        return MIGRATION_FAILED;
    return 0;
}

/* The directory iterator cannot survive a catalog publish. Collect names
   before opening any files; use a packed work queue instead of recursion on
   the bootloader stack. Refuse oversized or unrepresentable trees, never
   truncate a path or mark a partial migration complete. */
static char pending[1024 * 1024];
static unsigned pending_end;

static int queue_child(const char *parent, const char *name, bool directory)
{
    if (!strcmp(name, ".") || !strcmp(name, "..") || !strncmp(name, "._", 2) ||
        !strcasecmp(name, ".DS_Store"))
        return 0;
    size_t prefix = strlen(parent), len = strlen(name);
    if (strchr(name, '/') || prefix + len + 2 > sizeof(current.path) ||
        prefix + len + 3 > sizeof(pending) - pending_end)
        return MIGRATION_FAILED;
    char *path = pending + pending_end + 1;
    memcpy(path, parent, prefix);
    path[prefix] = '/';
    memcpy(path + prefix + 1, name, len + 1);
    /* Rockbox supplies UTF-8 names on FAT. The HFS+ writer can only insert
       printable ASCII keys in the correct Unicode catalog order. */
    if (!path_valid(path, !hfs))
        return MIGRATION_FAILED;
    if (under(path, "/Reprise/Firmware") || under(path, "/Reprise/Extensions") ||
        under(path, "/Reprise/System") || under(path, "/Reprise/Previous"))
        return 0;
    pending[pending_end] = directory;
    pending_end += prefix + len + 3;
    return 0;
}

static int queue_hfs(const char *name, const uint8_t *fork, void *parent)
{
    return queue_child(parent, name, !fork);
}

static int list_children(char *parent)
{
    if (hfs)
        return hfs_upload_list(parent, false, queue_hfs, parent);
    if (!dir_exists(parent))
        return 0;
    DIR *dir = opendir(parent);
    if (!dir)
        return MIGRATION_FAILED;
    int rc = 0;
    while (!rc) {
        errno = 0;
        struct DIRENT *entry = readdir(dir);
        if (!entry) {
            if (errno)
                rc = MIGRATION_FAILED;
            break;
        }
        rc = queue_child(parent, entry->d_name,
                         dir_get_info(dir, entry).attribute & ATTR_DIRECTORY);
    }
    return closedir(dir) ? MIGRATION_FAILED : rc;
}

static int migrate_tree(const char *root, const char *destination)
{
    pending_end = 1 + strlen(root);
    strcpy(pending, root);
    int rc = list_children(pending);
    for (unsigned i = 1 + strlen(root); !rc && i < pending_end;) {
        bool folder = pending[i++];
        char *path = pending + i;
        i += strlen(path) + 1;
        if (folder) {
            rc = list_children(path);
            continue;
        }
        const char *relative = path + strlen(root);
        const char *base = destination;
        if (under(relative, "/Data/Extensions/renewos")) {
            base = RENEW_DATA;
            relative += sizeof("/Data/Extensions/renewos") - 1;
        }
        char target[sizeof(current.path)];
        if (strlen(base) + strlen(relative) >= sizeof target)
            return MIGRATION_FAILED;
        strcpy(target, base);
        strcpy(target + strlen(base), relative);
        struct file_digest digest;
        rc = copy_file(path, target, NULL, &digest, false);
    }
    return rc ? rc : publish_batch();
}

/* The 16-byte boot marker covers the pair, not system.rsi. Before activating
   or replacing a backup, also check that each RSM body still matches the
   exact RSI1 index pinned in that firmware. Stream even the largest service. */
enum { SERVICE_COUNT = 14, INDEX_RECORD = 44 };
static uint8_t system_index[8 + SERVICE_COUNT * INDEX_RECORD];

static int verify_system(int input, uint32_t size)
{
    if (size < sizeof system_index || size > 32u * 1024 * 1024)
        return UNSAFE_ACTIVATION;
    if (!read_source(input, 0, system_index, sizeof system_index))
        return MIGRATION_FAILED;
    if (memcmp(system_index, "RSI1", 4) || little(system_index + 4) != SERVICE_COUNT)
        return UNSAFE_ACTIVATION;
    uint32_t pos = sizeof system_index;
    for (unsigned i = 0; i < SERVICE_COUNT; ++i) {
        const uint8_t *entry = system_index + 8 + i * INDEX_RECORD;
        uint32_t length = little(entry + 36), expected = little(entry + 40);
        if (little(entry + 32) != pos || length < 84 || length % 4 ||
            length > size - pos || length > 16u * 1024 * 1024)
            return UNSAFE_ACTIVATION;
        uint32_t sum = 2166136261u;
        for (uint32_t offset = 0; offset < length;) {
            unsigned n = MIN(length - offset, UPLOAD_CHUNK);
            if (!read_source(input, pos + offset, UPLOAD_DATA, n))
                return MIGRATION_FAILED;
            if (!offset && (memcmp(UPLOAD_DATA, "RSM1", 4) || little(UPLOAD_DATA + 4) != 1 ||
                            little(UPLOAD_DATA + 24) != expected))
                return UNSAFE_ACTIVATION;
            for (unsigned j = offset ? 0 : 28; j < n; ++j)
                sum = (sum ^ UPLOAD_DATA[j]) * 16777619u;
            offset += n;
        }
        if (sum != expected)
            return UNSAFE_ACTIVATION;
        pos += length;
    }
    return pos == size ? 0 : UNSAFE_ACTIVATION;
}

/* The activation record is exactly the bootloader's little-endian
   (image length, IEEE CRC32, loader length, IEEE CRC32) tuple. */
static int check_activation(const uint8_t marker[16])
{
    const char *const required[] = {
        RENEW_SYSTEM, DEFAULT_THEME, RENEW_LOADER, RENEW_FIRMWARE};
    for (unsigned i = 0; i < COUNT(required); ++i) {
        int found = exists(required[i]);
        if (found != 1)
            return found < 0 ? found : UNSAFE_ACTIVATION;
    }
    uint32_t bytes;
    int input = open_source(RENEW_SYSTEM, &bytes);
    if (input < 0)
        return input;
    int result = verify_system(input, bytes);
    if (!hfs && close(input))
        result = MIGRATION_FAILED;
    if (result)
        return result;
    bool pinned = false;
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t size, crc = UINT32_MAX;
        int f = open_source(firmware_files[1 - i], &size);
        if (f < 0)
            return f;
        int rc = size && size == little(marker + 8 * i) ? 0 : UNSAFE_ACTIVATION;
        unsigned carry = 0;
        for (uint32_t pos = 0; !rc && pos < size;) {
            unsigned n = MIN(size - pos, UPLOAD_CHUNK - carry);
            if (!read_source(f, pos, UPLOAD_DATA + carry, n)) {
                rc = MIGRATION_FAILED;
                break;
            }
            crc = crc_32r(UPLOAD_DATA + carry, n, crc);
            pos += n;
            if (!i && !pinned) {
                /* Preserve a partial index straddling two chunks. The linked
                   index is an array of 32-bit-aligned firmware records. */
                unsigned end = n + carry;
                for (unsigned j = 0; j + sizeof system_index <= end; j += 4)
                    if (UPLOAD_DATA[j] == 'R' &&
                        !memcmp(UPLOAD_DATA + j, system_index, sizeof system_index)) {
                        pinned = true;
                        break;
                    }
                if (!pinned && pos < size) {
                    carry = sizeof system_index - 4;
                    memmove(UPLOAD_DATA, UPLOAD_DATA + end - carry, carry);
                }
            }
        }
        if (!hfs && close(f))
            rc = MIGRATION_FAILED;
        if (rc)
            return rc;
        if (!pinned || ~crc != little(marker + 8 * i + 4))
            return UNSAFE_ACTIVATION;
    }
    return 0;
}

static int disarm(const char *path)
{
    int found = exists(path);
    if (found <= 0)
        return found;
    if (hfs) {
        struct hfs_removal item = {path, false, 0};
        int rc = hfs_upload_remove(&item, 1);
        if (rc)
            return rc;
        if (item.outcome != 2)
            return UNSAFE_ACTIVATION;
    } else if (remove(path) || ata_flush())
        return UNSAFE_ACTIVATION;
    return exists(path) == 0 ? 0 : UNSAFE_ACTIVATION;
}

#define CHECKSUMS PREVIOUS "/checksums.bin"
static const struct {
    const char *live, *previous;
    bool optional;
} snapshot[] = {
    {RENEW_LOADER, PREVIOUS "/Firmware/loader.bin", false},
    {RENEW_FIRMWARE, PREVIOUS "/Firmware/renewos.bin", false},
    {RENEW_SYSTEM, PREVIOUS "/System/system.rsi", false},
    {DEFAULT_THEME, PREVIOUS "/Themes/renew-dark.rvt", false},
    {RENEW_ROOT "/Themes/renew-ui.ttf", PREVIOUS "/Themes/renew-ui.ttf", true},
    {RENEW_DATA "/Theme.rnt", PREVIOUS "/Data/Theme.rnt", true},
};

/* Previous is not a boot path. Publish its activation only after verifying
   every file and its checksum record. A cut during backup leaves the live
   set active; a cut during installation or restore leaves Previous intact. */
static int transfer_snapshot(bool restore)
{
    struct file_digest saved[COUNT(snapshot)] = {0};
    uint8_t marker[16];
    const char *source = restore ? PREVIOUS_ACTIVE : RENEW_ACTIVE;
    const char *target = restore ? RENEW_ACTIVE : PREVIOUS_ACTIVE;
    int rc = read_exact(source, marker, sizeof marker);
    if (!restore) {
        if (!rc)
            rc = check_activation(marker);
        /* A missing file or mismatched marker cannot be a rollback target.
           Preserve Previous and allow repair. I/O failures still abort. */
        if (rc == UNSAFE_ACTIVATION)
            return 0;
        if (!rc)
            rc = disarm(PREVIOUS_ACTIVE);
    }
    if (rc)
        return rc;
    if (restore) {
        if (exists(RENEW_ACTIVE) != 0 || read_exact(CHECKSUMS, saved, sizeof saved))
            return UNSAFE_ACTIVATION;
        /* Check every backup before replacing any current file. */
        for (unsigned i = 0; i < COUNT(snapshot); ++i) {
            if (snapshot[i].optional && saved[i].size == UINT32_MAX)
                continue;
            if (readback(snapshot[i].previous, saved[i].size, saved[i].sha256))
                return UNSAFE_ACTIVATION;
        }
    }
    for (unsigned i = 0; i < COUNT(snapshot); ++i) {
        const char *live = snapshot[i].live, *old = snapshot[i].previous;
        if (snapshot[i].optional &&
            (restore ? saved[i].size == UINT32_MAX : !exists(live))) {
            saved[i].size = UINT32_MAX;
            continue;
        }
        struct file_digest actual;
        rc = copy_file(restore ? old : live, restore ? live : old, NULL, &actual, true);
        if (rc)
            return rc;
        if (restore && memcmp(&actual, &saved[i], sizeof actual))
            return UNSAFE_ACTIVATION;
        saved[i] = actual;
    }
    struct file_digest d = {.size = sizeof saved};
    if (!restore)
        rc = copy_file(NULL, CHECKSUMS, saved, &d, true);
    if (!rc)
        rc = publish_batch();
    if (!rc && restore)
        rc = check_activation(marker);
    if (!rc) {
        d.size = sizeof marker;
        rc = copy_file(NULL, target, marker, &d, false);
    }
    return rc ? rc : publish_batch();
}

static int prepare_install(bool restore)
{
    if (restore)
        return transfer_snapshot(true);
    int receipt = migration_receipt();
    if (receipt < 0)
        return receipt;
    int rc = 0;
    if (!receipt) {
        rc = migrate_tree("/Reprise", RENEW_ROOT);
        if (!rc)
            rc = migrate_tree("/Revola/Data", RENEW_DATA);
    }
    if (rc)
        return rc;
    int active = exists(RENEW_ACTIVE);
    if (active < 0)
        return active;
    if (active)
        rc = transfer_snapshot(false);
    if (!rc)
        rc = check_space();
    if (!rc && active)
        rc = disarm(RENEW_ACTIVE);
    return rc;
}

void upload_verify_step(void)
{
    unsigned left = current.size - UPLOAD_RESULT->verified;
    unsigned count = MIN(left, UPLOAD_CHUNK);
    if (count) {
        ssize_t n = count;
        if (hfs) {
            if (hfs_upload_data(UPLOAD_RESULT->verified, UPLOAD_DATA, count, false))
                n = -1;
        } else {
            n = read(fd, UPLOAD_DATA, count);
        }
        if (n != (ssize_t)count) {
            upload_fail(-313);
            return;
        }
        sha256_update(&hash, UPLOAD_DATA, count);
        UPLOAD_RESULT->verified += count;
        return;
    }
    sha256_final(&hash, UPLOAD_RESULT->disk_sha256);
    if (memcmp(UPLOAD_RESULT->disk_sha256, UPLOAD_RESULT->source_sha256, 32)) {
        upload_fail(-314);
        return;
    }
    if (!strcasecmp(current.path, RENEW_ACTIVE)) {
        uint8_t marker[16];
        memcpy(marker, UPLOAD_DATA, sizeof marker);
        if (check_activation(marker)) {
            upload_fail(UNSAFE_ACTIVATION);
            return;
        }
    }
    if (hfs) {
        unsigned staged = hfs_upload_staged();
        memcpy(batch[staged - 1].path, UPLOAD_RESULT->path, sizeof(batch[0].path));
        batch[staged - 1].digest.size = current.size;
        memcpy(batch[staged - 1].digest.sha256, UPLOAD_RESULT->source_sha256, 32);
        int rc = more ? 0 : publish_batch();
        writes_enabled = false;
        if (rc)
            upload_fail(rc);
        else
            UPLOAD_RESULT->state = 4;
        return;
    }
    int rc = close(fd);
    fd = -1;
    if (rc) {
        upload_fail(-315);
        return;
    }
    if (!current.overwrite && file_exists(UPLOAD_RESULT->path)) {
        upload_fail(-304);
        return;
    }
    writes_enabled = true;
    if (create_parents(UPLOAD_RESULT->path) || rename(temporary, UPLOAD_RESULT->path)) {
        upload_fail(-316);
        return;
    }
    /* The volume stays mounted for the next file; the host's final request closes it. */
    writes_enabled = false;
    if (readback(UPLOAD_RESULT->path, current.size, UPLOAD_RESULT->source_sha256)) {
        upload_fail(-317);
        return;
    }
    UPLOAD_RESULT->state = 4;
}
