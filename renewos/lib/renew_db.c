/* SPDX-License-Identifier: GPL-3.0-only */
#include "renew_db.h"

/* --- Freestanding memory & string helpers --- */

static void rdb_memcpy(void *dst, const void *src, size_t n)
{
    if (n == 0u) {
        return;
    }
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0u; i < n; i++) {
        d[i] = s[i];
    }
}

static void rdb_memset(void *dst, uint8_t val, size_t n)
{
    if (n == 0u) {
        return;
    }
    uint8_t *d = (uint8_t *)dst;
    for (size_t i = 0u; i < n; i++) {
        d[i] = val;
    }
}

static bool rdb_memeq(const void *a, const void *b, size_t n)
{
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;
    for (size_t i = 0u; i < n; i++) {
        if (pa[i] != pb[i]) {
            return false;
        }
    }
    return true;
}

static size_t rdb_strlen(const char *s)
{
    size_t n = 0u;
    while (s[n] != '\0') {
        n++;
    }
    return n;
}

static int rdb_strcmp_exact(const char *a, const char *b)
{
    const unsigned char *pa = (const unsigned char *)a;
    const unsigned char *pb = (const unsigned char *)b;
    while (*pa != '\0' && *pa == *pb) {
        pa++;
        pb++;
    }
    return (int)*pa - (int)*pb;
}

static bool rdb_is_blank(const char *s)
{
    if (!s) {
        return true;
    }
    while (*s != '\0') {
        unsigned char c = (unsigned char)*s;
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
            return false;
        }
        s++;
    }
    return true;
}

static const char *rdb_path_basename(const char *path)
{
    if (rdb_is_blank(path)) {
        return "Untitled";
    }
    const char *base = path;
    for (const char *p = path; *p != '\0'; p++) {
        if (*p == '/' || *p == '\\') {
            base = p + 1;
        }
    }
    return rdb_is_blank(base) ? path : base;
}

/* --- UTF-8 decoding & Unicode case folding --- */

static uint32_t rdb_utf8_next(const char **pp)
{
    const unsigned char *s = (const unsigned char *)(*pp);
    uint32_t b0 = s[0];
    if (b0 < 0x80u) {
        *pp = (const char *)(s + 1);
        return b0;
    }
    if ((b0 & 0xE0u) == 0xC0u && b0 >= 0xC2u) {
        uint32_t b1 = s[1];
        if ((b1 & 0xC0u) == 0x80u) {
            *pp = (const char *)(s + 2);
            return ((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu);
        }
    } else if ((b0 & 0xF0u) == 0xE0u) {
        uint32_t b1 = s[1];
        if ((b1 & 0xC0u) == 0x80u) {
            uint32_t b2 = s[2];
            if ((b2 & 0xC0u) == 0x80u) {
                uint32_t cp =
                    ((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
                if (cp >= 0x0800u && (cp < 0xD800u || cp > 0xDFFFu)) {
                    *pp = (const char *)(s + 3);
                    return cp;
                }
            }
        }
    } else if ((b0 & 0xF8u) == 0xF0u && b0 <= 0xF4u) {
        uint32_t b1 = s[1];
        if ((b1 & 0xC0u) == 0x80u) {
            uint32_t b2 = s[2];
            if ((b2 & 0xC0u) == 0x80u) {
                uint32_t b3 = s[3];
                if ((b3 & 0xC0u) == 0x80u) {
                    uint32_t cp = ((b0 & 0x07u) << 18) | ((b1 & 0x3Fu) << 12) |
                                  ((b2 & 0x3Fu) << 6) | (b3 & 0x3Fu);
                    if (cp >= 0x10000u && cp <= 0x10FFFFu) {
                        *pp = (const char *)(s + 4);
                        return cp;
                    }
                }
            }
        }
    }
    /* Invalid UTF-8 byte: advance by 1, map outside valid Unicode range. */
    *pp = (const char *)(s + 1);
    return 0x110000u + b0;
}

static uint32_t rdb_fold_cp(uint32_t cp)
{
    if (cp >= (uint32_t)'A' && cp <= (uint32_t)'Z') {
        return cp + 32u;
    }
    if (cp < 0x80u) {
        return cp;
    }
    /* Latin-1 Supplement uppercase: À-Ö (0xC0..0xD6), Ø-Þ (0xD8..0xDE) */
    if ((cp >= 0x00C0u && cp <= 0x00D6u) || (cp >= 0x00D8u && cp <= 0x00DEu)) {
        return cp + 32u;
    }
    /* Latin Extended-A common pairs */
    if ((cp >= 0x0100u && cp <= 0x012Eu) || (cp >= 0x0132u && cp <= 0x0136u) ||
        (cp >= 0x014Au && cp <= 0x0176u)) {
        return ((cp & 1u) == 0u) ? (cp + 1u) : cp;
    }
    if ((cp >= 0x0139u && cp <= 0x0147u) || (cp >= 0x0179u && cp <= 0x017Du)) {
        return ((cp & 1u) == 1u) ? (cp + 1u) : cp;
    }
    if (cp == 0x0178u) {
        return 0x00FFu; /* Ÿ -> ÿ */
    }
    /* Greek uppercase */
    if ((cp >= 0x0391u && cp <= 0x03A1u) || (cp >= 0x03A3u && cp <= 0x03ABu)) {
        return cp + 32u;
    }
    /* Cyrillic uppercase */
    if (cp >= 0x0410u && cp <= 0x042Fu) {
        return cp + 32u;
    }
    if (cp == 0x0401u) {
        return 0x0451u; /* Ё -> ё */
    }
    return cp;
}

uint32_t rdb_fold_next(const char **p)
{
    return rdb_fold_cp(rdb_utf8_next(p));
}

int rdb_strcasecmp_utf8(const char *a, const char *b)
{
    if (!a) {
        a = "";
    }
    if (!b) {
        b = "";
    }
    while (*a != '\0' && *b != '\0') {
        uint32_t ca = rdb_fold_next(&a);
        uint32_t cb = rdb_fold_next(&b);
        if (ca != cb) {
            return (ca < cb) ? -1 : 1;
        }
    }
    if (*a == '\0' && *b == '\0') {
        return 0;
    }
    return (*a == '\0') ? -1 : 1;
}

/* --- FNV-1a 32-bit hashing --- */

#define RDB_FNV_OFFSET 2166136261u
#define RDB_FNV_PRIME  16777619u

/* A Mac can save decomposed names in M3U even when the FAT directory
 * contains composed UTF-8. Fold only after recomposing the filename. */
static uint32_t compose(uint32_t a, uint32_t b)
{
    static const struct { uint16_t first, second, result; } pairs[] = {
#include "../generated/path_pairs.inc"
    };
    if (b < 0x300 || b > 0xffff || a > 0xffff) return 0;
    /* Hangul uses algorithmic composition rather than table entries. */
    if (a - 0x1100 < 19 && b - 0x1161 < 21)
        return 0xac00 + ((a - 0x1100) * 21 + b - 0x1161) * 28;
    if (a - 0xac00 < 11172 && b - 0x11a8 < 27 && (a - 0xac00) % 28 == 0)
        return a + b - 0x11a7;
    unsigned lo = 0, hi = sizeof pairs / sizeof pairs[0];
    while (lo < hi) {
        unsigned mid = lo + (hi - lo) / 2;
        if (a == pairs[mid].first && b == pairs[mid].second) return pairs[mid].result;
        if (a < pairs[mid].first || (a == pairs[mid].first && b < pairs[mid].second))
            hi = mid;
        else
            lo = mid + 1;
    }
    return 0;
}

static uint32_t path_next(const char **s)
{
    uint32_t cp = rdb_utf8_next(s);
    while ((unsigned char)**s >= 0xcc) {
        const char *next = *s;
        uint32_t joined = compose(cp, rdb_utf8_next(&next));
        if (!joined) break;
        cp = joined;
        *s = next;
    }
    return rdb_fold_cp(cp);
}

uint32_t rdb_path_hash(const char *path)
{
    uint32_t h = RDB_FNV_OFFSET;
    while (*path) h = (h ^ path_next(&path)) * RDB_FNV_PRIME;
    return h;
}

bool rdb_path_equal(const char *a, const char *b)
{
    while (*a && *b)
        if (path_next(&a) != path_next(&b)) return false;
    return *a == *b;
}

static uint32_t rdb_fnv1a_bytes(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t h = RDB_FNV_OFFSET;
    for (size_t i = 0u; i < len; i++) {
        h ^= (uint32_t)p[i];
        h *= RDB_FNV_PRIME;
    }
    return h;
}

static uint32_t rdb_fnv1a_ci_utf8(const char *s)
{
    uint32_t h = RDB_FNV_OFFSET;
    while (*s != '\0') {
        uint32_t cp = rdb_fold_next(&s);
        h ^= (cp & 0xFFu);
        h *= RDB_FNV_PRIME;
        if (cp >= 0x100u) {
            h ^= ((cp >> 8) & 0xFFu);
            h *= RDB_FNV_PRIME;
            h ^= ((cp >> 16) & 0xFFu);
            h *= RDB_FNV_PRIME;
        }
    }
    return h;
}

static uint32_t rdb_hash_mix_u32(uint32_t h, uint32_t v)
{
    h ^= (v & 0xFFu);
    h *= RDB_FNV_PRIME;
    h ^= ((v >> 8) & 0xFFu);
    h *= RDB_FNV_PRIME;
    h ^= ((v >> 16) & 0xFFu);
    h *= RDB_FNV_PRIME;
    h ^= ((v >> 24) & 0xFFu);
    h *= RDB_FNV_PRIME;
    return h;
}

/* --- IEEE 802.3 CRC32 --- */

static const uint32_t k_crc32_table[256] = {
    0x00000000u, 0x77073096u, 0xEE0E612Cu, 0x990951BAu, 0x076DC419u, 0x706AF48Fu,
    0xE963A535u, 0x9E6495A3u, 0x0EDB8832u, 0x79DCB8A4u, 0xE0D5E91Eu, 0x97D2D988u,
    0x09B64C2Bu, 0x7EB17CBDu, 0xE7B82D07u, 0x90BF1D91u, 0x1DB71064u, 0x6AB020F2u,
    0xF3B97148u, 0x84BE41DEu, 0x1ADAD47Du, 0x6DDDE4EBu, 0xF4D4B551u, 0x83D385C7u,
    0x136C9856u, 0x646BA8C0u, 0xFD62F97Au, 0x8A65C9ECu, 0x14015C4Fu, 0x63066CD9u,
    0xFA0F3D63u, 0x8D080DF5u, 0x3B6E20C8u, 0x4C69105Eu, 0xD56041E4u, 0xA2677172u,
    0x3C03E4D1u, 0x4B04D447u, 0xD20D85FDu, 0xA50AB56Bu, 0x35B5A8FAu, 0x42B2986Cu,
    0xDBBBC9D6u, 0xACBCF940u, 0x32D86CE3u, 0x45DF5C75u, 0xDCD60DCFu, 0xABD13D59u,
    0x26D930ACu, 0x51DE003Au, 0xC8D75180u, 0xBFD06116u, 0x21B4F4B5u, 0x56B3C423u,
    0xCFBA9599u, 0xB8BDA50Fu, 0x2802B89Eu, 0x5F058808u, 0xC60CD9B2u, 0xB10BE924u,
    0x2F6F7C87u, 0x58684C11u, 0xC1611DABu, 0xB6662D3Du, 0x76DC4190u, 0x01DB7106u,
    0x98D220BCu, 0xEFD5102Au, 0x71B18589u, 0x06B6B51Fu, 0x9FBFE4A5u, 0xE8B8D433u,
    0x7807C9A2u, 0x0F00F934u, 0x9609A88Eu, 0xE10E9818u, 0x7F6A0DBBu, 0x086D3D2Du,
    0x91646C97u, 0xE6635C01u, 0x6B6B51F4u, 0x1C6C6162u, 0x856530D8u, 0xF262004Eu,
    0x6C0695EDu, 0x1B01A57Bu, 0x8208F4C1u, 0xF50FC457u, 0x65B0D9C6u, 0x12B7E950u,
    0x8BBEB8EAu, 0xFCB9887Cu, 0x62DD1DDFu, 0x15DA2D49u, 0x8CD37CF3u, 0xFBD44C65u,
    0x4DB26158u, 0x3AB551CEu, 0xA3BC0074u, 0xD4BB30E2u, 0x4ADFA541u, 0x3DD895D7u,
    0xA4D1C46Du, 0xD3D6F4FBu, 0x4369E96Au, 0x346ED9FCu, 0xAD678846u, 0xDA60B8D0u,
    0x44042D73u, 0x33031DE5u, 0xAA0A4C5Fu, 0xDD0D7CC9u, 0x5005713Cu, 0x270241AAu,
    0xBE0B1010u, 0xC90C2086u, 0x5768B525u, 0x206F85B3u, 0xB966D409u, 0xCE61E49Fu,
    0x5EDEF90Eu, 0x29D9C998u, 0xB0D09822u, 0xC7D7A8B4u, 0x59B33D17u, 0x2EB40D81u,
    0xB7BD5C3Bu, 0xC0BA6CADu, 0xEDB88320u, 0x9ABFB3B6u, 0x03B6E20Cu, 0x74B1D29Au,
    0xEAD54739u, 0x9DD277AFu, 0x04DB2615u, 0x73DC1683u, 0xE3630B12u, 0x94643B84u,
    0x0D6D6A3Eu, 0x7A6A5AA8u, 0xE40ECF0Bu, 0x9309FF9Du, 0x0A00AE27u, 0x7D079EB1u,
    0xF00F9344u, 0x8708A3D2u, 0x1E01F268u, 0x6906C2FEu, 0xF762575Du, 0x806567CBu,
    0x196C3671u, 0x6E6B06E7u, 0xFED41B76u, 0x89D32BE0u, 0x10DA7A5Au, 0x67DD4ACCu,
    0xF9B9DF6Fu, 0x8EBEEFF9u, 0x17B7BE43u, 0x60B08ED5u, 0xD6D6A3E8u, 0xA1D1937Eu,
    0x38D8C2C4u, 0x4FDFF252u, 0xD1BB67F1u, 0xA6BC5767u, 0x3FB506DDu, 0x48B2364Bu,
    0xD80D2BDAu, 0xAF0A1B4Cu, 0x36034AF6u, 0x41047A60u, 0xDF60EFC3u, 0xA867DF55u,
    0x316E8EEFu, 0x4669BE79u, 0xCB61B38Cu, 0xBC66831Au, 0x256FD2A0u, 0x5268E236u,
    0xCC0C7795u, 0xBB0B4703u, 0x220216B9u, 0x5505262Fu, 0xC5BA3BBEu, 0xB2BD0B28u,
    0x2BB45A92u, 0x5CB36A04u, 0xC2D7FFA7u, 0xB5D0CF31u, 0x2CD99E8Bu, 0x5BDEAE1Du,
    0x9B64C2B0u, 0xEC63F226u, 0x756AA39Cu, 0x026D930Au, 0x9C0906A9u, 0xEB0E363Fu,
    0x72076785u, 0x05005713u, 0x95BF4A82u, 0xE2B87A14u, 0x7BB12BAEu, 0x0CB61B38u,
    0x92D28E9Bu, 0xE5D5BE0Du, 0x7CDCEFB7u, 0x0BDBDF21u, 0x86D3D2D4u, 0xF1D4E242u,
    0x68DDB3F8u, 0x1FDA836Eu, 0x81BE16CDu, 0xF6B9265Bu, 0x6FB077E1u, 0x18B74777u,
    0x88085AE6u, 0xFF0F6A70u, 0x66063BCAu, 0x11010B5Cu, 0x8F659EFFu, 0xF862AE69u,
    0x616BFFD3u, 0x166CCF45u, 0xA00AE278u, 0xD70DD2EEu, 0x4E048354u, 0x3903B3C2u,
    0xA7672661u, 0xD06016F7u, 0x4969474Du, 0x3E6E77DBu, 0xAED16A4Au, 0xD9D65ADCu,
    0x40DF0B66u, 0x37D83BF0u, 0xA9BCAE53u, 0xDEBB9EC5u, 0x47B2CF7Fu, 0x30B5FFE9u,
    0xBDBDF21Cu, 0xCABAC28Au, 0x53B39330u, 0x24B4A3A6u, 0xBAD03605u, 0xCDD70693u,
    0x54DE5729u, 0x23D967BFu, 0xB3667A2Eu, 0xC4614AB8u, 0x5D681B02u, 0x2A6F2B94u,
    0xB40BBE37u, 0xC30C8EA1u, 0x5A05DF1Bu, 0x2D02EF8Du
};

static uint32_t rdb_crc32_update(uint32_t crc, const uint8_t *data, size_t len)
{
    for (size_t i = 0u; i < len; i++) {
        crc = (crc >> 8) ^ k_crc32_table[(crc ^ (uint32_t)data[i]) & 0xFFu];
    }
    return crc;
}

uint32_t rdb_crc32(const void *data, size_t len)
{
    if (!data || len == 0u) {
        return 0u;
    }
    return rdb_crc32_update(0xFFFFFFFFu, (const uint8_t *)data, len) ^ 0xFFFFFFFFu;
}

static uint32_t rdb_compute_blob_crc(const uint8_t *blob, size_t total_size)
{
    const size_t crc_off = offsetof(struct rdb_header, crc32);
    uint32_t crc = 0xFFFFFFFFu;
    crc = rdb_crc32_update(crc, blob, crc_off);
    crc = rdb_crc32_update(crc, blob + crc_off + sizeof(uint32_t),
                           total_size - (crc_off + sizeof(uint32_t)));
    return crc ^ 0xFFFFFFFFu;
}

/* --- Rockbox Album Artist resolution --- */

const char *rdb_resolve_album_artist(const char *album_artist, const char *artist)
{
    if (!rdb_is_blank(album_artist)) {
        return album_artist;
    }
    if (!rdb_is_blank(artist)) {
        return artist;
    }
    return "Unknown Artist";
}

const char *rdb_resolve_album_artist_tags(const struct rdb_artist_tags *tags)
{
    if (!tags) {
        return "Unknown Artist";
    }
    if (!rdb_is_blank(tags->album_artist)) {
        return tags->album_artist;
    }
    if (!rdb_is_blank(tags->tpe2)) {
        return tags->tpe2;
    }
    if (!rdb_is_blank(tags->aart)) {
        return tags->aart;
    }
    if (!rdb_is_blank(tags->artist)) {
        return tags->artist;
    }
    return "Unknown Artist";
}

/* --- Deterministic in-place heapsort for uint32_t arrays (O(1) stack) --- */

typedef int (*rdb_idx_cmp_fn)(uint32_t a, uint32_t b, const void *ctx);

static void rdb_sift_down(uint32_t *arr,
                          uint32_t start,
                          uint32_t end,
                          rdb_idx_cmp_fn cmp,
                          const void *ctx)
{
    if (end == 0u) {
        return;
    }
    uint32_t root = start;
    while (root <= (end - 1u) / 2u) {
        uint32_t child = root * 2u + 1u;
        uint32_t swap_idx = root;
        if (cmp(arr[swap_idx], arr[child], ctx) < 0) {
            swap_idx = child;
        }
        if (child + 1u <= end && cmp(arr[swap_idx], arr[child + 1u], ctx) < 0) {
            swap_idx = child + 1u;
        }
        if (swap_idx == root) {
            return;
        }
        uint32_t tmp = arr[root];
        arr[root] = arr[swap_idx];
        arr[swap_idx] = tmp;
        root = swap_idx;
    }
}

static void rdb_heapsort_u32(uint32_t *arr,
                             uint32_t n,
                             rdb_idx_cmp_fn cmp,
                             const void *ctx)
{
    if (n <= 1u) {
        return;
    }
    uint32_t start = n / 2u;
    while (start > 0u) {
        start--;
        rdb_sift_down(arr, start, n - 1u, cmp, ctx);
    }
    uint32_t end = n - 1u;
    while (end > 0u) {
        uint32_t tmp = arr[end];
        arr[end] = arr[0];
        arr[0] = tmp;
        end--;
        rdb_sift_down(arr, 0u, end, cmp, ctx);
    }
}

static void rdb_sorted_ids(uint32_t *ids, uint32_t n, rdb_idx_cmp_fn cmp,
                           const void *ctx)
{
    for (uint32_t i = 0u; i < n; i++) {
        ids[i] = i;
    }
    rdb_heapsort_u32(ids, n, cmp, ctx);
}

/* --- Allocator helpers --- */

static void *rdb_alloc(const struct rdb_allocator *a, size_t size)
{
    if (size == 0u) {
        return NULL;
    }
    return a->alloc(a->ctx, size);
}

static void rdb_free(const struct rdb_allocator *a, void *ptr)
{
    if (ptr) {
        a->free(a->ctx, ptr);
    }
}

/* --- Builder internal structures --- */

struct rdb_strpool {
    char *buf;
    uint32_t size;
    uint32_t cap;
    uint32_t *ht;
    uint32_t ht_cap;
    uint32_t ht_count;
};

struct rdb_entity_ht {
    uint32_t *slots;
    uint32_t cap;
    uint32_t count;
};

struct rdb_track_order {
    const struct rdb_track *tracks;
    const char *pool;
};

struct rdb_builder {
    const struct rdb_allocator *alloc;
    struct rdb_strpool pool;

    struct rdb_track *tracks;

    struct rdb_album_artist *aa;
    uint32_t aa_count;
    uint32_t aa_cap;
    struct rdb_entity_ht aa_ht;

    struct rdb_artist *ar;
    uint32_t ar_count;
    uint32_t ar_cap;
    struct rdb_entity_ht ar_ht;

    struct rdb_album *al;
    uint32_t al_count;
    uint32_t al_cap;
    struct rdb_entity_ht al_ht;

    struct rdb_genre *gn;
    uint32_t gn_count;
    uint32_t gn_cap;
    struct rdb_entity_ht gn_ht;
};

static enum rdb_status strpool_init(struct rdb_strpool *p,
                                    const struct rdb_allocator *alloc,
                                    uint32_t initial_buf_cap,
                                    uint32_t initial_ht_cap)
{
    p->buf = (char *)rdb_alloc(alloc, initial_buf_cap);
    if (!p->buf) {
        return RDB_ERR_NOMEM;
    }
    p->cap = initial_buf_cap;
    p->buf[0] = '\0';
    p->size = 1u;

    p->ht = (uint32_t *)rdb_alloc(alloc, (size_t)initial_ht_cap * sizeof(uint32_t));
    if (!p->ht) {
        return RDB_ERR_NOMEM;
    }
    p->ht_cap = initial_ht_cap;
    p->ht_count = 0u;
    for (uint32_t i = 0u; i < initial_ht_cap; i++) {
        p->ht[i] = RDB_INVALID_ID;
    }

    /* Insert empty string at offset 0. */
    uint32_t h = rdb_fnv1a_bytes("", 0u);
    p->ht[h & (p->ht_cap - 1u)] = 0u;
    p->ht_count = 1u;
    return RDB_OK;
}

static enum rdb_status strpool_rehash(struct rdb_strpool *p,
                                      const struct rdb_allocator *alloc)
{
    if (p->ht_cap > (UINT32_MAX / 2u)) {
        return RDB_ERR_OVERFLOW;
    }
    uint32_t new_cap = p->ht_cap * 2u;
#if SIZE_MAX <= UINT32_MAX
    if (new_cap > SIZE_MAX / sizeof(uint32_t)) {
        return RDB_ERR_OVERFLOW;
    }
#endif
    uint32_t *new_ht = (uint32_t *)rdb_alloc(alloc, (size_t)new_cap * sizeof(uint32_t));
    if (!new_ht) {
        return RDB_ERR_NOMEM;
    }
    for (uint32_t i = 0u; i < new_cap; i++) {
        new_ht[i] = RDB_INVALID_ID;
    }
    uint32_t mask = new_cap - 1u;
    for (uint32_t i = 0u; i < p->ht_cap; i++) {
        uint32_t off = p->ht[i];
        if (off == RDB_INVALID_ID) {
            continue;
        }
        const char *s = p->buf + off;
        uint32_t h = rdb_fnv1a_bytes(s, rdb_strlen(s));
        uint32_t slot = h & mask;
        while (new_ht[slot] != RDB_INVALID_ID) {
            slot = (slot + 1u) & mask;
        }
        new_ht[slot] = off;
    }
    rdb_free(alloc, p->ht);
    p->ht = new_ht;
    p->ht_cap = new_cap;
    return RDB_OK;
}

static enum rdb_status strpool_intern(struct rdb_strpool *p,
                                      const struct rdb_allocator *alloc,
                                      const char *s,
                                      uint32_t *out_off)
{
    if (!s || s[0] == '\0') {
        *out_off = 0u;
        return RDB_OK;
    }
    size_t len = rdb_strlen(s);
    if (len >= (size_t)UINT32_MAX - 1u) {
        return RDB_ERR_OVERFLOW;
    }
    uint32_t len32 = (uint32_t)len;
    uint32_t h = rdb_fnv1a_bytes(s, len);
    uint32_t mask = p->ht_cap - 1u;
    uint32_t slot = h & mask;
    while (p->ht[slot] != RDB_INVALID_ID) {
        uint32_t off = p->ht[slot];
        if (len32 < p->size - off && rdb_memeq(p->buf + off, s, len + 1u)) {
            *out_off = off;
            return RDB_OK;
        }
        slot = (slot + 1u) & mask;
    }

    /* Rehash before insert if load factor would exceed 50%. */
    if ((uint64_t)(p->ht_count + 1u) * 2u > (uint64_t)p->ht_cap) {
        enum rdb_status st = strpool_rehash(p, alloc);
        if (st != RDB_OK) {
            return st;
        }
        mask = p->ht_cap - 1u;
        slot = h & mask;
        while (p->ht[slot] != RDB_INVALID_ID) {
            slot = (slot + 1u) & mask;
        }
    }

    uint64_t needed = (uint64_t)p->size + (uint64_t)len32 + 1u;
    if (needed > (uint64_t)UINT32_MAX) {
        return RDB_ERR_OVERFLOW;
    }
    if (needed > (uint64_t)p->cap) {
        uint64_t new_cap = p->cap;
        while (new_cap < needed) {
            new_cap *= 2u;
        }
        if (new_cap > (uint64_t)UINT32_MAX) {
            new_cap = needed;
        }
        char *new_buf = (char *)rdb_alloc(alloc, (size_t)new_cap);
        if (!new_buf) {
            return RDB_ERR_NOMEM;
        }
        rdb_memcpy(new_buf, p->buf, p->size);
        rdb_free(alloc, p->buf);
        p->buf = new_buf;
        p->cap = (uint32_t)new_cap;
    }

    uint32_t new_off = p->size;
    rdb_memcpy(p->buf + new_off, s, len + 1u);
    p->size = (uint32_t)needed;
    p->ht[slot] = new_off;
    p->ht_count++;
    *out_off = new_off;
    return RDB_OK;
}

static enum rdb_status entity_ht_init(struct rdb_entity_ht *ht,
                                      const struct rdb_allocator *alloc,
                                      uint32_t cap)
{
    ht->slots = (uint32_t *)rdb_alloc(alloc, (size_t)cap * sizeof(uint32_t));
    if (!ht->slots) {
        return RDB_ERR_NOMEM;
    }
    for (uint32_t i = 0u; i < cap; i++) {
        ht->slots[i] = RDB_INVALID_ID;
    }
    ht->cap = cap;
    ht->count = 0u;
    return RDB_OK;
}

/* --- Entity interning (case-insensitive UTF-8) --- */

static enum rdb_status builder_grow_array(const struct rdb_allocator *alloc,
                                          void **arr,
                                          uint32_t count,
                                          uint32_t *cap,
                                          size_t elem_size)
{
    if (count < *cap) {
        return RDB_OK;
    }
    uint32_t new_cap = (*cap == 0u) ? 64u : (*cap * 2u);
    if (new_cap < *cap || (size_t)new_cap > SIZE_MAX / elem_size) {
        return RDB_ERR_OVERFLOW;
    }
    void *new_arr = rdb_alloc(alloc, (size_t)new_cap * elem_size);
    if (!new_arr) {
        return RDB_ERR_NOMEM;
    }
    if (*arr && count > 0u) {
        rdb_memcpy(new_arr, *arr, (size_t)count * elem_size);
    }
    rdb_free(alloc, *arr);
    *arr = new_arr;
    *cap = new_cap;
    return RDB_OK;
}

static uint32_t builder_aa_slot(const struct rdb_builder *b, const char *name)
{
    uint32_t mask = b->aa_ht.cap - 1u;
    uint32_t slot = rdb_fnv1a_ci_utf8(name) & mask;
    while (b->aa_ht.slots[slot] != RDB_INVALID_ID) {
        uint32_t id = b->aa_ht.slots[slot];
        if (rdb_strcasecmp_utf8(b->pool.buf + b->aa[id].name_off, name) == 0) {
            break;
        }
        slot = (slot + 1u) & mask;
    }
    return slot;
}

static enum rdb_status builder_intern_aa(struct rdb_builder *b,
                                         uint32_t name_off,
                                         uint32_t *out_id)
{
    const char *name = b->pool.buf + name_off;
    uint32_t slot = builder_aa_slot(b, name);
    if (b->aa_ht.slots[slot] != RDB_INVALID_ID) {
        *out_id = b->aa_ht.slots[slot];
        return RDB_OK;
    }

    if ((uint64_t)(b->aa_ht.count + 1u) * 2u > (uint64_t)b->aa_ht.cap) {
        uint32_t new_cap = b->aa_ht.cap * 2u;
        uint32_t *new_slots =
            (uint32_t *)rdb_alloc(b->alloc, (size_t)new_cap * sizeof(uint32_t));
        if (!new_slots) {
            return RDB_ERR_NOMEM;
        }
        for (uint32_t i = 0u; i < new_cap; i++) {
            new_slots[i] = RDB_INVALID_ID;
        }
        uint32_t nmask = new_cap - 1u;
        for (uint32_t i = 0u; i < b->aa_ht.cap; i++) {
            uint32_t id = b->aa_ht.slots[i];
            if (id == RDB_INVALID_ID) {
                continue;
            }
            uint32_t eh = rdb_fnv1a_ci_utf8(b->pool.buf + b->aa[id].name_off);
            uint32_t s = eh & nmask;
            while (new_slots[s] != RDB_INVALID_ID) {
                s = (s + 1u) & nmask;
            }
            new_slots[s] = id;
        }
        rdb_free(b->alloc, b->aa_ht.slots);
        b->aa_ht.slots = new_slots;
        b->aa_ht.cap = new_cap;
        slot = builder_aa_slot(b, name);
    }

    enum rdb_status st = builder_grow_array(
        b->alloc, (void **)&b->aa, b->aa_count, &b->aa_cap, sizeof(*b->aa));
    if (st != RDB_OK) {
        return st;
    }
    uint32_t id = b->aa_count++;
    rdb_memset(&b->aa[id], 0u, sizeof(b->aa[id]));
    b->aa[id].name_off = name_off;
    b->aa_ht.slots[slot] = id;
    b->aa_ht.count++;
    *out_id = id;
    return RDB_OK;
}

static enum rdb_status builder_intern_artist(struct rdb_builder *b,
                                             uint32_t name_off,
                                             uint32_t *out_id)
{
    const char *name = b->pool.buf + name_off;
    uint32_t h = rdb_fnv1a_ci_utf8(name);
    uint32_t mask = b->ar_ht.cap - 1u;
    uint32_t slot = h & mask;
    while (b->ar_ht.slots[slot] != RDB_INVALID_ID) {
        uint32_t id = b->ar_ht.slots[slot];
        if (rdb_strcasecmp_utf8(b->pool.buf + b->ar[id].name_off, name) == 0) {
            *out_id = id;
            return RDB_OK;
        }
        slot = (slot + 1u) & mask;
    }

    if ((uint64_t)(b->ar_ht.count + 1u) * 2u > (uint64_t)b->ar_ht.cap) {
        uint32_t new_cap = b->ar_ht.cap * 2u;
        uint32_t *new_slots =
            (uint32_t *)rdb_alloc(b->alloc, (size_t)new_cap * sizeof(uint32_t));
        if (!new_slots) {
            return RDB_ERR_NOMEM;
        }
        for (uint32_t i = 0u; i < new_cap; i++) {
            new_slots[i] = RDB_INVALID_ID;
        }
        uint32_t nmask = new_cap - 1u;
        for (uint32_t i = 0u; i < b->ar_ht.cap; i++) {
            uint32_t id = b->ar_ht.slots[i];
            if (id == RDB_INVALID_ID) {
                continue;
            }
            uint32_t eh = rdb_fnv1a_ci_utf8(b->pool.buf + b->ar[id].name_off);
            uint32_t s = eh & nmask;
            while (new_slots[s] != RDB_INVALID_ID) {
                s = (s + 1u) & nmask;
            }
            new_slots[s] = id;
        }
        rdb_free(b->alloc, b->ar_ht.slots);
        b->ar_ht.slots = new_slots;
        b->ar_ht.cap = new_cap;
        mask = nmask;
        slot = h & mask;
        while (b->ar_ht.slots[slot] != RDB_INVALID_ID) {
            slot = (slot + 1u) & mask;
        }
    }

    enum rdb_status st = builder_grow_array(
        b->alloc, (void **)&b->ar, b->ar_count, &b->ar_cap, sizeof(*b->ar));
    if (st != RDB_OK) {
        return st;
    }
    uint32_t id = b->ar_count++;
    rdb_memset(&b->ar[id], 0u, sizeof(b->ar[id]));
    b->ar[id].name_off = name_off;
    b->ar_ht.slots[slot] = id;
    b->ar_ht.count++;
    *out_id = id;
    return RDB_OK;
}

static enum rdb_status builder_intern_genre(struct rdb_builder *b,
                                            uint32_t name_off,
                                            uint32_t *out_id)
{
    const char *name = b->pool.buf + name_off;
    uint32_t h = rdb_fnv1a_ci_utf8(name);
    uint32_t mask = b->gn_ht.cap - 1u;
    uint32_t slot = h & mask;
    while (b->gn_ht.slots[slot] != RDB_INVALID_ID) {
        uint32_t id = b->gn_ht.slots[slot];
        if (rdb_strcasecmp_utf8(b->pool.buf + b->gn[id].name_off, name) == 0) {
            *out_id = id;
            return RDB_OK;
        }
        slot = (slot + 1u) & mask;
    }

    if ((uint64_t)(b->gn_ht.count + 1u) * 2u > (uint64_t)b->gn_ht.cap) {
        uint32_t new_cap = b->gn_ht.cap * 2u;
        uint32_t *new_slots =
            (uint32_t *)rdb_alloc(b->alloc, (size_t)new_cap * sizeof(uint32_t));
        if (!new_slots) {
            return RDB_ERR_NOMEM;
        }
        for (uint32_t i = 0u; i < new_cap; i++) {
            new_slots[i] = RDB_INVALID_ID;
        }
        uint32_t nmask = new_cap - 1u;
        for (uint32_t i = 0u; i < b->gn_ht.cap; i++) {
            uint32_t id = b->gn_ht.slots[i];
            if (id == RDB_INVALID_ID) {
                continue;
            }
            uint32_t eh = rdb_fnv1a_ci_utf8(b->pool.buf + b->gn[id].name_off);
            uint32_t s = eh & nmask;
            while (new_slots[s] != RDB_INVALID_ID) {
                s = (s + 1u) & nmask;
            }
            new_slots[s] = id;
        }
        rdb_free(b->alloc, b->gn_ht.slots);
        b->gn_ht.slots = new_slots;
        b->gn_ht.cap = new_cap;
        mask = nmask;
        slot = h & mask;
        while (b->gn_ht.slots[slot] != RDB_INVALID_ID) {
            slot = (slot + 1u) & mask;
        }
    }

    enum rdb_status st = builder_grow_array(
        b->alloc, (void **)&b->gn, b->gn_count, &b->gn_cap, sizeof(*b->gn));
    if (st != RDB_OK) {
        return st;
    }
    uint32_t id = b->gn_count++;
    rdb_memset(&b->gn[id], 0u, sizeof(b->gn[id]));
    b->gn[id].name_off = name_off;
    b->gn_ht.slots[slot] = id;
    b->gn_ht.count++;
    *out_id = id;
    return RDB_OK;
}

static uint32_t builder_album_slot(const struct rdb_builder *b, const char *name,
                                   uint32_t raw_aa_id, uint8_t kind)
{
    uint32_t mask = b->al_ht.cap - 1u;
    uint32_t slot = rdb_hash_mix_u32(rdb_fnv1a_ci_utf8(name), raw_aa_id) & mask;
    while (b->al_ht.slots[slot] != RDB_INVALID_ID) {
        uint32_t id = b->al_ht.slots[slot];
        if (b->al[id].album_artist_id == raw_aa_id &&
            (b->al[id].flags & RDB_TRACK_FLAG_SPOKEN) == kind &&
            rdb_strcasecmp_utf8(b->pool.buf + b->al[id].name_off, name) == 0) {
            break;
        }
        slot = (slot + 1u) & mask;
    }
    return slot;
}

static enum rdb_status builder_intern_album(struct rdb_builder *b,
                                            uint32_t album_name_off,
                                            uint32_t raw_aa_id, uint8_t kind,
                                            uint32_t *out_id)
{
    const char *name = b->pool.buf + album_name_off;
    uint32_t slot = builder_album_slot(b, name, raw_aa_id, kind);
    if (b->al_ht.slots[slot] != RDB_INVALID_ID) {
        *out_id = b->al_ht.slots[slot];
        return RDB_OK;
    }

    if ((uint64_t)(b->al_ht.count + 1u) * 2u > (uint64_t)b->al_ht.cap) {
        uint32_t new_cap = b->al_ht.cap * 2u;
        uint32_t *new_slots =
            (uint32_t *)rdb_alloc(b->alloc, (size_t)new_cap * sizeof(uint32_t));
        if (!new_slots) {
            return RDB_ERR_NOMEM;
        }
        for (uint32_t i = 0u; i < new_cap; i++) {
            new_slots[i] = RDB_INVALID_ID;
        }
        uint32_t nmask = new_cap - 1u;
        for (uint32_t i = 0u; i < b->al_ht.cap; i++) {
            uint32_t id = b->al_ht.slots[i];
            if (id == RDB_INVALID_ID) {
                continue;
            }
            uint32_t eh = rdb_hash_mix_u32(
                rdb_fnv1a_ci_utf8(b->pool.buf + b->al[id].name_off),
                b->al[id].album_artist_id);
            uint32_t s = eh & nmask;
            while (new_slots[s] != RDB_INVALID_ID) {
                s = (s + 1u) & nmask;
            }
            new_slots[s] = id;
        }
        rdb_free(b->alloc, b->al_ht.slots);
        b->al_ht.slots = new_slots;
        b->al_ht.cap = new_cap;
        slot = builder_album_slot(b, name, raw_aa_id, kind);
    }

    enum rdb_status st = builder_grow_array(
        b->alloc, (void **)&b->al, b->al_count, &b->al_cap, sizeof(*b->al));
    if (st != RDB_OK) {
        return st;
    }
    uint32_t id = b->al_count++;
    rdb_memset(&b->al[id], 0u, sizeof(b->al[id]));
    b->al[id].name_off = album_name_off;
    b->al[id].album_artist_id = raw_aa_id;
    b->al[id].flags = kind;
    b->al_ht.slots[slot] = id;
    b->al_ht.count++;
    *out_id = id;
    return RDB_OK;
}

/* --- Sort comparators --- */

static int cmp_str_off_ci(const char *pool, uint32_t off_a, uint32_t off_b)
{
    if (off_a == off_b) {
        return 0;
    }
    const char *sa = pool + off_a;
    const char *sb = pool + off_b;
    int c = rdb_strcasecmp_utf8(sa, sb);
    if (c != 0) {
        return c;
    }
    return rdb_strcmp_exact(sa, sb);
}

static int cmp_aa_idx(uint32_t a, uint32_t b, const void *ctx)
{
    const struct rdb_builder *bd = (const struct rdb_builder *)ctx;
    int c = cmp_str_off_ci(bd->pool.buf, bd->aa[a].name_off, bd->aa[b].name_off);
    if (c != 0) {
        return c;
    }
    return (a < b) ? -1 : ((a > b) ? 1 : 0);
}

static int cmp_ar_idx(uint32_t a, uint32_t b, const void *ctx)
{
    const struct rdb_builder *bd = (const struct rdb_builder *)ctx;
    int c = cmp_str_off_ci(bd->pool.buf, bd->ar[a].name_off, bd->ar[b].name_off);
    if (c != 0) {
        return c;
    }
    return (a < b) ? -1 : ((a > b) ? 1 : 0);
}

static int cmp_gn_idx(uint32_t a, uint32_t b, const void *ctx)
{
    const struct rdb_builder *bd = (const struct rdb_builder *)ctx;
    int c = cmp_str_off_ci(bd->pool.buf, bd->gn[a].name_off, bd->gn[b].name_off);
    if (c != 0) {
        return c;
    }
    return (a < b) ? -1 : ((a > b) ? 1 : 0);
}

static int cmp_al_idx(uint32_t a, uint32_t b, const void *ctx)
{
    const struct rdb_builder *bd = (const struct rdb_builder *)ctx;
    int c = cmp_str_off_ci(bd->pool.buf, bd->al[a].name_off, bd->al[b].name_off);
    if (c != 0) {
        return c;
    }
    /* Tie-break albums of the same name by sorted album_artist_id. */
    uint32_t aa_a = bd->al[a].album_artist_id;
    uint32_t aa_b = bd->al[b].album_artist_id;
    if (aa_a != aa_b) {
        return (aa_a < aa_b) ? -1 : 1;
    }
    return (a < b) ? -1 : ((a > b) ? 1 : 0);
}

static int cmp_album_track(uint32_t a, uint32_t b, const void *ctx)
{
    const struct rdb_track_order *order = ctx;
    const struct rdb_track *ta = &order->tracks[a];
    const struct rdb_track *tb = &order->tracks[b];
    if (ta->disc_number != tb->disc_number) {
        return (ta->disc_number < tb->disc_number) ? -1 : 1;
    }
    if (ta->track_number != tb->track_number) {
        return (ta->track_number < tb->track_number) ? -1 : 1;
    }
    int c = cmp_str_off_ci(order->pool, ta->title_off, tb->title_off);
    if (c != 0) {
        return c;
    }
    return (a < b) ? -1 : ((a > b) ? 1 : 0);
}

static int cmp_title_track(uint32_t a, uint32_t b, const void *ctx)
{
    const struct rdb_track_order *order = ctx;
    const struct rdb_track *ta = &order->tracks[a];
    const struct rdb_track *tb = &order->tracks[b];
    int c = cmp_str_off_ci(order->pool, ta->title_off, tb->title_off);
    if (c != 0) {
        return c;
    }
    if (ta->album_id != tb->album_id) {
        return (ta->album_id < tb->album_id) ? -1 : 1;
    }
    return cmp_album_track(a, b, ctx);
}

/* --- Pure 32-bit overflow-checked section placement (no __aeabi_lmul on ARM) --- */

static bool rdb_align4_u32(uint32_t val, uint32_t *out)
{
    if (val > UINT32_MAX - 3u) {
        return false;
    }
    *out = (val + 3u) & ~3u;
    return true;
}

static bool rdb_place_section(uint32_t *cursor,
                              uint32_t count,
                              uint32_t elem_size,
                              uint32_t max_count,
                              uint32_t *out_off)
{
    uint32_t aligned = 0u;
    if (!rdb_align4_u32(*cursor, &aligned) || count > max_count) {
        return false;
    }
    uint32_t bytes = count * elem_size;
    if (bytes > UINT32_MAX - aligned) {
        return false;
    }
    *out_off = aligned;
    *cursor = aligned + bytes;
    return true;
}

static void builder_release_hashes(struct rdb_builder *b)
{
    rdb_free(b->alloc, b->pool.ht);
    rdb_free(b->alloc, b->aa_ht.slots);
    rdb_free(b->alloc, b->ar_ht.slots);
    rdb_free(b->alloc, b->al_ht.slots);
    rdb_free(b->alloc, b->gn_ht.slots);
    b->pool.ht = NULL;
    b->aa_ht.slots = b->ar_ht.slots = b->al_ht.slots = b->gn_ht.slots = NULL;
}

static void builder_destroy(struct rdb_builder *b)
{
    builder_release_hashes(b);
    rdb_free(b->alloc, b->pool.buf);
    rdb_free(b->alloc, b->tracks);
    rdb_free(b->alloc, b->aa);
    rdb_free(b->alloc, b->ar);
    rdb_free(b->alloc, b->al);
    rdb_free(b->alloc, b->gn);
}

/* Keep only the first valid locator in album-track order. Until indexing,
 * first_track_idx is free to remember the winning input track. Intern even
 * losing paths in input order: their offsets are part of the RDB1 bytes. */
static enum rdb_status consider_art(struct rdb_builder *b, uint32_t tid,
                                    const struct rdb_track_input *in)
{
    const struct rdb_track *tr = &b->tracks[tid];
    uint32_t path = 0u;
    if (in->art_kind == RDB_ART_EMBEDDED || in->art_kind == RDB_ART_FOLDER) {
        if (!rdb_is_blank(in->art_path)) {
            enum rdb_status st = strpool_intern(&b->pool, b->alloc, in->art_path, &path);
            if (st != RDB_OK) {
                return st;
            }
        } else if (in->art_kind == RDB_ART_EMBEDDED) {
            path = tr->path_off;
        }
        if (path == 0u) {
            return RDB_OK;
        }
    } else if (in->art_kind != RDB_ART_CACHE) {
        return RDB_OK;
    }

    struct rdb_album *al = &b->al[tr->album_id];
    const struct rdb_track_order order = {b->tracks, b->pool.buf};
    if (al->art_kind == RDB_ART_NONE || cmp_album_track(tid, al->first_track_idx, &order) < 0) {
        al->first_track_idx = tid;
        al->art_kind = in->art_kind;
        al->art_str_off = path;
        al->art_offset = in->art_kind == RDB_ART_FOLDER ? 0u : in->art_offset;
        al->art_length = in->art_kind == RDB_ART_CACHE ? 0u : in->art_length;
    }
    return RDB_OK;
}

/* Probe the live intern tables once per cached seed album. Even a library
 * full of "Unknown Album" needs no repeated scans of equal-title runs. */
static void inherit_art(struct rdb_builder *b, const struct rdb *seed)
{
    for (uint32_t i = 0u; i < seed->album_count; i++) {
        const struct rdb_album *old = &seed->albums[i];
        if (old->art_kind != RDB_ART_CACHE) {
            continue;
        }
        const struct rdb_album_artist *aa = &seed->album_artists[old->album_artist_id];
        const char *artist = rdb_str(seed, aa->name_off);
        uint32_t aa_id = b->aa_ht.slots[builder_aa_slot(b, artist)];
        if (aa_id == RDB_INVALID_ID) {
            continue;
        }
        const char *title = rdb_str(seed, old->name_off);
        uint8_t kind = old->flags & RDB_TRACK_FLAG_SPOKEN;
        uint32_t id = b->al_ht.slots[builder_album_slot(b, title, aa_id, kind)];
        if (id != RDB_INVALID_ID && b->al[id].art_kind == RDB_ART_NONE) {
            b->al[id].art_kind = RDB_ART_CACHE;
            b->al[id].art_offset = old->art_offset;
        }
    }
}

/* Every entity has at least one track, so title_order can hold any one
 * permutation. Copy straight to the final table and leave the reverse map
 * in the raw row's now-unused first_* field until we fix the foreign keys. */
static void write_entities(struct rdb_builder *b, uint8_t *blob,
                           const struct rdb_header *h)
{
    struct rdb_album_artist *aa = (struct rdb_album_artist *)(blob + h->album_artists_off);
    struct rdb_artist *ar = (struct rdb_artist *)(blob + h->artists_off);
    struct rdb_album *al = (struct rdb_album *)(blob + h->albums_off);
    struct rdb_genre *gn = (struct rdb_genre *)(blob + h->genres_off);
    struct rdb_track *tracks = (struct rdb_track *)(blob + h->tracks_off);
    uint32_t *order = (uint32_t *)(blob + h->title_order_off);

    rdb_sorted_ids(order, b->aa_count, cmp_aa_idx, b);
    for (uint32_t i = 0u; i < b->aa_count; i++) {
        aa[i] = b->aa[order[i]];
        b->aa[order[i]].first_album = i;
    }

    rdb_sorted_ids(order, b->ar_count, cmp_ar_idx, b);
    for (uint32_t i = 0u; i < b->ar_count; i++) {
        ar[i] = b->ar[order[i]];
        b->ar[order[i]].first_track_idx = i;
    }

    rdb_sorted_ids(order, b->gn_count, cmp_gn_idx, b);
    for (uint32_t i = 0u; i < b->gn_count; i++) {
        gn[i] = b->gn[order[i]];
        b->gn[order[i]].first_track_idx = i;
    }

    /* Equal album names break ties by sorted album artist. */
    for (uint32_t i = 0u; i < b->al_count; i++) {
        b->al[i].album_artist_id = b->aa[b->al[i].album_artist_id].first_album;
    }
    rdb_sorted_ids(order, b->al_count, cmp_al_idx, b);
    for (uint32_t i = 0u; i < b->al_count; i++) {
        al[i] = b->al[order[i]];
        b->al[order[i]].first_track_idx = i;
        aa[al[i].album_artist_id].album_count++;
    }

    rdb_memcpy(tracks, b->tracks, (size_t)h->track_count * sizeof(*tracks));
    for (uint32_t i = 0u; i < h->track_count; i++) {
        struct rdb_track *tr = &tracks[i];
        tr->album_artist_id = b->aa[tr->album_artist_id].first_album;
        tr->artist_id = b->ar[tr->artist_id].first_track_idx;
        tr->album_id = b->al[tr->album_id].first_track_idx;
        tr->genre_id = b->gn[tr->genre_id].first_track_idx;
    }
}

static void write_indexes(uint8_t *blob, const struct rdb_header *h)
{
    struct rdb_album_artist *aa = (struct rdb_album_artist *)(blob + h->album_artists_off);
    struct rdb_artist *ar = (struct rdb_artist *)(blob + h->artists_off);
    struct rdb_album *al = (struct rdb_album *)(blob + h->albums_off);
    struct rdb_genre *gn = (struct rdb_genre *)(blob + h->genres_off);
    const struct rdb_track *tracks = (const struct rdb_track *)(blob + h->tracks_off);
    const struct rdb_track_order order = {tracks, (const char *)(blob + h->string_pool_off)};
    uint32_t *aa_albums = (uint32_t *)(blob + h->album_artist_albums_off);
    uint32_t *album_tracks = (uint32_t *)(blob + h->album_tracks_off);
    uint32_t *artist_tracks = (uint32_t *)(blob + h->artist_tracks_off);
    uint32_t *genre_tracks = (uint32_t *)(blob + h->genre_tracks_off);
    uint32_t *title_order = (uint32_t *)(blob + h->title_order_off);
    uint32_t *cursor = title_order; /* Reuse until the last sort. */

    uint32_t pos = 0u;
    for (uint32_t i = 0u; i < h->album_artist_count; i++) {
        aa[i].first_album = pos;
        cursor[i] = pos;
        pos += aa[i].album_count;
    }
    for (uint32_t i = 0u; i < h->album_count; i++) {
        aa_albums[cursor[al[i].album_artist_id]++] = i;
    }

    pos = 0u;
    for (uint32_t i = 0u; i < h->album_count; i++) {
        al[i].first_track_idx = pos;
        cursor[i] = pos;
        pos += al[i].track_count;
    }
    for (uint32_t i = 0u; i < h->track_count; i++) {
        album_tracks[cursor[tracks[i].album_id]++] = i;
    }

    /* Artist order is album ID, then the album's own disc/track/title/ID
     * order. Scatter each sorted slice without disturbing that order. */
    pos = 0u;
    for (uint32_t i = 0u; i < h->artist_count; i++) {
        ar[i].first_track_idx = pos;
        cursor[i] = pos;
        pos += ar[i].track_count;
    }
    for (uint32_t i = 0u; i < h->album_count; i++) {
        uint32_t *slice = album_tracks + al[i].first_track_idx;
        rdb_heapsort_u32(slice, al[i].track_count, cmp_album_track, &order);
        for (uint32_t j = 0u; j < al[i].track_count; j++) {
            uint32_t tid = slice[j];
            if (!al[i].year) {
                al[i].year = tracks[tid].year;
            }
            artist_tracks[cursor[tracks[tid].artist_id]++] = tid;
        }
    }

    /* Genre order adds album artist before album ID. Walk its album index,
     * still bucketing individual tracks for albums with multiple genres. */
    pos = 0u;
    for (uint32_t i = 0u; i < h->genre_count; i++) {
        gn[i].first_track_idx = pos;
        cursor[i] = pos;
        pos += gn[i].track_count;
    }
    for (uint32_t i = 0u; i < h->album_count; i++) {
        const struct rdb_album *album = &al[aa_albums[i]];
        const uint32_t *slice = album_tracks + album->first_track_idx;
        for (uint32_t j = 0u; j < album->track_count; j++) {
            uint32_t tid = slice[j];
            genre_tracks[cursor[tracks[tid].genre_id]++] = tid;
        }
    }

    rdb_sorted_ids(title_order, h->track_count, cmp_title_track, &order);
}

static const struct rdb_track_input *array_track(void *ctx, uint32_t index)
{
    return &((const struct rdb_track_input *)ctx)[index];
}

enum rdb_status renew_db_build(const struct rdb_track_input *tracks,
                               uint32_t track_count,
                               const struct rdb_allocator *alloc,
                               uint8_t **out_blob,
                               size_t *out_size)
{
    if (track_count && !tracks)
        return RDB_ERR_INVALID_ARG;
    return renew_db_build_stream(array_track, (void *)tracks, track_count, NULL,
                                 alloc, out_blob, out_size);
}

enum rdb_status renew_db_build_stream(rdb_source_fn read_track, void *context,
                                      uint32_t track_count, const struct rdb *artwork,
                                      const struct rdb_allocator *alloc,
                                      uint8_t **out_blob, size_t *out_size)
{
    if (!alloc || !alloc->alloc || !alloc->free || !out_blob || !out_size ||
        (track_count && !read_track)) {
        return RDB_ERR_INVALID_ARG;
    }

    *out_blob = NULL;
    *out_size = 0u;

    /* Even without entities and strings, four index entries accompany each track. */
    if (track_count > (UINT32_MAX - sizeof(struct rdb_header)) /
                          (sizeof(struct rdb_track) + 4u * sizeof(uint32_t))) {
        return RDB_ERR_OVERFLOW;
    }

    struct rdb_builder b;
    rdb_memset(&b, 0u, sizeof(b));
    b.alloc = alloc;
    b.pool.size = 1u; /* Empty DB still stores the empty string. */
    enum rdb_status st = RDB_OK;

    if (track_count > 0u) {
        st = strpool_init(&b.pool, alloc, 4096u, 256u);
        if (st != RDB_OK) {
            goto cleanup;
        }
        b.tracks =
            (struct rdb_track *)rdb_alloc(alloc, (size_t)track_count * sizeof(*b.tracks));
        if (!b.tracks) {
            st = RDB_ERR_NOMEM;
            goto cleanup;
        }

        st = entity_ht_init(&b.aa_ht, alloc, 128u);
        if (st != RDB_OK) {
            goto cleanup;
        }
        st = entity_ht_init(&b.ar_ht, alloc, 128u);
        if (st != RDB_OK) {
            goto cleanup;
        }
        st = entity_ht_init(&b.al_ht, alloc, 256u);
        if (st != RDB_OK) {
            goto cleanup;
        }
        st = entity_ht_init(&b.gn_ht, alloc, 64u);
        if (st != RDB_OK) {
            goto cleanup;
        }

        /* Pass 1: intern strings and deduplicate entities. */
        for (uint32_t i = 0u; i < track_count; i++) {
            const struct rdb_track_input *in = read_track(context, i);
            if (!in) {
                st = RDB_ERR_CORRUPT;
                goto cleanup;
            }
            struct rdb_track *tr = &b.tracks[i];

            const char *path_str = in->path ? in->path : "";
            const char *title_str =
                rdb_is_blank(in->title) ? rdb_path_basename(path_str) : in->title;
            const char *artist_str =
                !rdb_is_blank(in->artist)
                    ? in->artist
                    : (!rdb_is_blank(in->album_artist) ? in->album_artist
                                                       : "Unknown Artist");
            const char *aa_str =
                rdb_resolve_album_artist(in->album_artist, artist_str);
            const char *album_str =
                rdb_is_blank(in->album) ? "Unknown Album" : in->album;
            const char *genre_str =
                rdb_is_blank(in->genre) ? "Unknown Genre" : in->genre;

            st = strpool_intern(&b.pool, alloc, path_str, &tr->path_off);
            if (st != RDB_OK) {
                goto cleanup;
            }
            st = strpool_intern(&b.pool, alloc, title_str, &tr->title_off);
            if (st != RDB_OK) {
                goto cleanup;
            }
            st = strpool_intern(&b.pool, alloc, artist_str, &tr->artist_off);
            if (st != RDB_OK) {
                goto cleanup;
            }
            st = strpool_intern(&b.pool, alloc, aa_str, &tr->album_artist_off);
            if (st != RDB_OK) {
                goto cleanup;
            }
            st = strpool_intern(&b.pool, alloc, album_str, &tr->album_off);
            if (st != RDB_OK) {
                goto cleanup;
            }
            st = strpool_intern(&b.pool, alloc, genre_str, &tr->genre_off);
            if (st != RDB_OK) {
                goto cleanup;
            }

            uint32_t raw_aa = 0u;
            uint32_t raw_ar = 0u;
            uint32_t raw_al = 0u;
            uint32_t raw_gn = 0u;

            st = builder_intern_aa(&b, tr->album_artist_off, &raw_aa);
            if (st != RDB_OK) {
                goto cleanup;
            }
            st = builder_intern_artist(&b, tr->artist_off, &raw_ar);
            if (st != RDB_OK) {
                goto cleanup;
            }
            uint8_t kind = in->flags & RDB_TRACK_FLAG_SPOKEN;
            st = builder_intern_album(&b, tr->album_off, raw_aa, kind, &raw_al);
            if (st != RDB_OK) {
                goto cleanup;
            }
            st = builder_intern_genre(&b, tr->genre_off, &raw_gn);
            if (st != RDB_OK) {
                goto cleanup;
            }

            tr->album_id = raw_al;
            tr->album_artist_id = raw_aa;
            tr->artist_id = raw_ar;
            tr->genre_id = raw_gn;

            tr->duration_ms = in->duration_ms;
            tr->sample_rate = in->sample_rate;
            tr->disc_number = in->disc_number;
            tr->track_number = in->track_number;
            tr->year = in->year;
            tr->bitrate_kbps = kind ? (uint16_t)in->published : in->bitrate_kbps;
            tr->bit_depth = kind ? (uint8_t)(in->published >> 16) : in->bit_depth;
            tr->codec = in->codec;
            tr->flags = in->flags;
            tr->reserved = kind ? (uint8_t)(in->published >> 24) : 0u;

            b.aa[raw_aa].track_count++;
            b.ar[raw_ar].track_count++;
            b.al[raw_al].track_count++;
            b.gn[raw_gn].track_count++;

            if ((in->flags & RDB_TRACK_FLAG_COMPILATION) != 0u) {
                b.al[raw_al].flags |= (uint8_t)RDB_ALBUM_FLAG_COMPILATION;
            }

            if (in->art_kind != RDB_ART_NONE) {
                st = consider_art(&b, i, in);
                if (st != RDB_OK) {
                    goto cleanup;
                }
            }
        }

        if (artwork) {
            inherit_art(&b, artwork);
        }
        builder_release_hashes(&b);
    }

    /* The layout is now fixed. No scratch allocations after this point. */
    struct rdb_header hdr;
    rdb_memset(&hdr, 0u, sizeof(hdr));
    hdr.magic = RDB_MAGIC;
    hdr.version = RDB_VERSION;
    hdr.header_size = (uint32_t)sizeof(struct rdb_header);
    hdr.flags = 0u;
    hdr.track_count = track_count;
    hdr.album_artist_count = b.aa_count;
    hdr.artist_count = b.ar_count;
    hdr.album_count = b.al_count;
    hdr.genre_count = b.gn_count;
    hdr.string_pool_size = b.pool.size;

    uint32_t cur = (uint32_t)sizeof(struct rdb_header);
    if (!rdb_place_section(&cur, track_count, (uint32_t)sizeof(struct rdb_track),
                           UINT32_MAX / (uint32_t)sizeof(struct rdb_track),
                           &hdr.tracks_off) ||
        !rdb_place_section(&cur, b.aa_count, (uint32_t)sizeof(struct rdb_album_artist),
                           UINT32_MAX / (uint32_t)sizeof(struct rdb_album_artist),
                           &hdr.album_artists_off) ||
        !rdb_place_section(&cur, b.ar_count, (uint32_t)sizeof(struct rdb_artist),
                           UINT32_MAX / (uint32_t)sizeof(struct rdb_artist),
                           &hdr.artists_off) ||
        !rdb_place_section(&cur, b.al_count, (uint32_t)sizeof(struct rdb_album),
                           UINT32_MAX / (uint32_t)sizeof(struct rdb_album),
                           &hdr.albums_off) ||
        !rdb_place_section(&cur, b.gn_count, (uint32_t)sizeof(struct rdb_genre),
                           UINT32_MAX / (uint32_t)sizeof(struct rdb_genre),
                           &hdr.genres_off) ||
        !rdb_place_section(&cur, track_count, (uint32_t)sizeof(uint32_t),
                           UINT32_MAX / (uint32_t)sizeof(uint32_t),
                           &hdr.album_tracks_off) ||
        !rdb_place_section(&cur, track_count, (uint32_t)sizeof(uint32_t),
                           UINT32_MAX / (uint32_t)sizeof(uint32_t),
                           &hdr.artist_tracks_off) ||
        !rdb_place_section(&cur, b.al_count, (uint32_t)sizeof(uint32_t),
                           UINT32_MAX / (uint32_t)sizeof(uint32_t),
                           &hdr.album_artist_albums_off) ||
        !rdb_place_section(&cur, track_count, (uint32_t)sizeof(uint32_t),
                           UINT32_MAX / (uint32_t)sizeof(uint32_t),
                           &hdr.genre_tracks_off) ||
        !rdb_place_section(&cur, track_count, (uint32_t)sizeof(uint32_t),
                           UINT32_MAX / (uint32_t)sizeof(uint32_t),
                           &hdr.title_order_off) ||
        !rdb_place_section(&cur, b.pool.size, 1u, UINT32_MAX, &hdr.string_pool_off) ||
        !rdb_align4_u32(cur, &hdr.total_size)) {
        st = RDB_ERR_OVERFLOW;
        goto cleanup;
    }

    uint8_t *blob = (uint8_t *)rdb_alloc(alloc, (size_t)hdr.total_size);
    if (!blob) {
        st = RDB_ERR_NOMEM;
        goto cleanup;
    }

    /* Zero trailing alignment padding (at most 3 bytes after string pool). */
    if (hdr.total_size > hdr.string_pool_off + hdr.string_pool_size) {
        rdb_memset(blob + hdr.string_pool_off + hdr.string_pool_size, 0u,
                   (size_t)(hdr.total_size -
                            (hdr.string_pool_off + hdr.string_pool_size)));
    }

    rdb_memcpy(blob, &hdr, sizeof(hdr));
    rdb_memcpy(blob + hdr.string_pool_off, b.pool.buf ? b.pool.buf : "", b.pool.size);
    write_entities(&b, blob, &hdr);
    builder_destroy(&b);
    write_indexes(blob, &hdr);

    /* Finalize CRC32 over header (excluding crc32 field) + payload. */
    uint32_t crc = rdb_compute_blob_crc(blob, (size_t)hdr.total_size);
    rdb_memcpy(blob + offsetof(struct rdb_header, crc32), &crc, sizeof(crc));

    *out_blob = blob;
    *out_size = (size_t)hdr.total_size;
    return RDB_OK;

cleanup:
    builder_destroy(&b);
    return st;
}

/* --- Zero-copy mount & validator --- */

static bool rdb_check_section(uint32_t off,
                              uint32_t count,
                              uint32_t elem_size,
                              uint32_t max_count,
                              uint32_t min_off,
                              uint32_t total_size)
{
    if ((off & 3u) != 0u || off < min_off || off > total_size || count > max_count) {
        return false;
    }
    uint32_t bytes = count * elem_size;
    if (bytes > total_size - off) {
        return false;
    }
    return true;
}

static bool rdb_check_slice(uint32_t first, uint32_t count, uint32_t limit)
{
    return (first <= limit) && (count <= limit - first);
}

enum rdb_status renew_db_mount(struct rdb *db, const void *blob, size_t blob_size)
{
    if (!db || !blob) {
        return RDB_ERR_INVALID_ARG;
    }
    rdb_memset(db, 0u, sizeof(*db));

    if (((uintptr_t)blob & 3u) != 0u) {
        return RDB_ERR_ALIGNMENT;
    }
    if (blob_size < sizeof(struct rdb_header)) {
        return RDB_ERR_TRUNCATED;
    }
    if (blob_size > (size_t)UINT32_MAX) {
        return RDB_ERR_OVERFLOW;
    }

    const uint8_t *base = (const uint8_t *)blob;
    const struct rdb_header *hdr = (const struct rdb_header *)blob;

    if (hdr->magic != RDB_MAGIC) {
        return RDB_ERR_BAD_MAGIC;
    }
    if (hdr->version != RDB_VERSION) {
        return RDB_ERR_BAD_VERSION;
    }
    if (hdr->header_size != (uint32_t)sizeof(struct rdb_header) || hdr->flags != 0u) {
        return RDB_ERR_CORRUPT;
    }
    if (hdr->total_size != (uint32_t)blob_size) {
        return RDB_ERR_TRUNCATED;
    }

    /* Verify integrity via CRC32 before trusting any internal offsets. */
    uint32_t computed_crc = rdb_compute_blob_crc(base, blob_size);
    if (computed_crc != hdr->crc32) {
        return RDB_ERR_BAD_CRC;
    }

    const uint32_t min_off = hdr->header_size;
    const uint32_t total = hdr->total_size;

    if (!rdb_check_section(hdr->tracks_off, hdr->track_count,
                           (uint32_t)sizeof(struct rdb_track),
                           UINT32_MAX / (uint32_t)sizeof(struct rdb_track), min_off,
                           total) ||
        !rdb_check_section(hdr->album_artists_off, hdr->album_artist_count,
                           (uint32_t)sizeof(struct rdb_album_artist),
                           UINT32_MAX / (uint32_t)sizeof(struct rdb_album_artist),
                           min_off, total) ||
        !rdb_check_section(hdr->artists_off, hdr->artist_count,
                           (uint32_t)sizeof(struct rdb_artist),
                           UINT32_MAX / (uint32_t)sizeof(struct rdb_artist), min_off,
                           total) ||
        !rdb_check_section(hdr->albums_off, hdr->album_count,
                           (uint32_t)sizeof(struct rdb_album),
                           UINT32_MAX / (uint32_t)sizeof(struct rdb_album), min_off,
                           total) ||
        !rdb_check_section(hdr->genres_off, hdr->genre_count,
                           (uint32_t)sizeof(struct rdb_genre),
                           UINT32_MAX / (uint32_t)sizeof(struct rdb_genre), min_off,
                           total) ||
        !rdb_check_section(hdr->album_tracks_off, hdr->track_count,
                           (uint32_t)sizeof(uint32_t),
                           UINT32_MAX / (uint32_t)sizeof(uint32_t), min_off, total) ||
        !rdb_check_section(hdr->artist_tracks_off, hdr->track_count,
                           (uint32_t)sizeof(uint32_t),
                           UINT32_MAX / (uint32_t)sizeof(uint32_t), min_off, total) ||
        !rdb_check_section(hdr->album_artist_albums_off, hdr->album_count,
                           (uint32_t)sizeof(uint32_t),
                           UINT32_MAX / (uint32_t)sizeof(uint32_t), min_off, total) ||
        !rdb_check_section(hdr->genre_tracks_off, hdr->track_count,
                           (uint32_t)sizeof(uint32_t),
                           UINT32_MAX / (uint32_t)sizeof(uint32_t), min_off, total) ||
        !rdb_check_section(hdr->title_order_off, hdr->track_count,
                           (uint32_t)sizeof(uint32_t),
                           UINT32_MAX / (uint32_t)sizeof(uint32_t), min_off, total) ||
        !rdb_check_section(hdr->string_pool_off, hdr->string_pool_size, 1u, UINT32_MAX,
                           min_off, total)) {
        return RDB_ERR_CORRUPT;
    }

    /* String pool must contain at least "" at 0 and end with NUL. */
    if (hdr->string_pool_size == 0u) {
        return RDB_ERR_CORRUPT;
    }
    const char *sp = (const char *)(base + hdr->string_pool_off);
    if (sp[0] != '\0' || sp[hdr->string_pool_size - 1u] != '\0') {
        return RDB_ERR_CORRUPT;
    }

    const struct rdb_track *tracks =
        (hdr->track_count > 0u) ? (const struct rdb_track *)(base + hdr->tracks_off)
                                : NULL;
    const struct rdb_album_artist *aas =
        (hdr->album_artist_count > 0u)
            ? (const struct rdb_album_artist *)(base + hdr->album_artists_off)
            : NULL;
    const struct rdb_artist *ars =
        (hdr->artist_count > 0u) ? (const struct rdb_artist *)(base + hdr->artists_off)
                                 : NULL;
    const struct rdb_album *als =
        (hdr->album_count > 0u) ? (const struct rdb_album *)(base + hdr->albums_off)
                                : NULL;
    const struct rdb_genre *gns =
        (hdr->genre_count > 0u) ? (const struct rdb_genre *)(base + hdr->genres_off)
                                : NULL;
    const uint32_t *album_tracks =
        (hdr->track_count > 0u) ? (const uint32_t *)(base + hdr->album_tracks_off)
                                : NULL;
    const uint32_t *artist_tracks =
        (hdr->track_count > 0u) ? (const uint32_t *)(base + hdr->artist_tracks_off)
                                : NULL;
    const uint32_t *aa_albums =
        (hdr->album_count > 0u)
            ? (const uint32_t *)(base + hdr->album_artist_albums_off)
            : NULL;
    const uint32_t *genre_tracks =
        (hdr->track_count > 0u) ? (const uint32_t *)(base + hdr->genre_tracks_off)
                                : NULL;
    const uint32_t *title_order =
        (hdr->track_count > 0u) ? (const uint32_t *)(base + hdr->title_order_off)
                                : NULL;

    /* Validate referential integrity so O(1) queries can never go OOB. */
    const uint32_t sp_size = hdr->string_pool_size;
    for (uint32_t i = 0u; i < hdr->album_artist_count; i++) {
        if (aas[i].name_off >= sp_size ||
            !rdb_check_slice(aas[i].first_album, aas[i].album_count, hdr->album_count)) {
            return RDB_ERR_CORRUPT;
        }
    }
    for (uint32_t i = 0u; i < hdr->artist_count; i++) {
        if (ars[i].name_off >= sp_size ||
            !rdb_check_slice(ars[i].first_track_idx, ars[i].track_count,
                             hdr->track_count)) {
            return RDB_ERR_CORRUPT;
        }
    }
    for (uint32_t i = 0u; i < hdr->album_count; i++) {
        if (als[i].name_off >= sp_size || als[i].art_str_off >= sp_size ||
            als[i].album_artist_id >= hdr->album_artist_count ||
            als[i].art_kind > (uint8_t)RDB_ART_CACHE ||
            !rdb_check_slice(als[i].first_track_idx, als[i].track_count,
                             hdr->track_count)) {
            return RDB_ERR_CORRUPT;
        }
    }
    for (uint32_t i = 0u; i < hdr->genre_count; i++) {
        if (gns[i].name_off >= sp_size ||
            !rdb_check_slice(gns[i].first_track_idx, gns[i].track_count,
                             hdr->track_count)) {
            return RDB_ERR_CORRUPT;
        }
    }
    for (uint32_t i = 0u; i < hdr->album_count; i++) {
        if (aa_albums[i] >= hdr->album_count) {
            return RDB_ERR_CORRUPT;
        }
    }
    for (uint32_t i = 0u; i < hdr->track_count; i++) {
        const struct rdb_track *tr = &tracks[i];
        if (tr->path_off >= sp_size || tr->title_off >= sp_size ||
            tr->artist_off >= sp_size || tr->album_artist_off >= sp_size ||
            tr->album_off >= sp_size || tr->genre_off >= sp_size ||
            tr->album_id >= hdr->album_count ||
            tr->album_artist_id >= hdr->album_artist_count ||
            tr->artist_id >= hdr->artist_count || tr->genre_id >= hdr->genre_count) {
            return RDB_ERR_CORRUPT;
        }
        if (album_tracks[i] >= hdr->track_count ||
            artist_tracks[i] >= hdr->track_count ||
            genre_tracks[i] >= hdr->track_count || title_order[i] >= hdr->track_count) {
            return RDB_ERR_CORRUPT;
        }
    }

    db->blob = base;
    db->blob_size = hdr->total_size;
    db->track_count = hdr->track_count;
    db->album_artist_count = hdr->album_artist_count;
    db->artist_count = hdr->artist_count;
    db->album_count = hdr->album_count;
    db->genre_count = hdr->genre_count;
    db->string_pool_size = hdr->string_pool_size;
    db->tracks = tracks;
    db->album_artists = aas;
    db->artists = ars;
    db->albums = als;
    db->genres = gns;
    db->album_tracks = album_tracks;
    db->artist_tracks = artist_tracks;
    db->album_artist_albums = aa_albums;
    db->genre_tracks = genre_tracks;
    db->title_order = title_order;
    db->string_pool = sp;
    return RDB_OK;
}
