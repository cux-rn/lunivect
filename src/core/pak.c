/*
 * Lunivect Core - .lnvpak v1 read-only archive loader, LnvFileSystem adapter, and builder
 * (RFC-0020 §7, specs/lnvpak-format.md).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core/pak.h"
#include "lunivect/core/overflow.h"
#include "lunivect/core/text.h"
#include "lunivect/core/thread.h"
#include "os.h"

#include <string.h>

/* ==== Format Constants =================================================================== */

#define PAK_HEADER_SIZE_    64u
#define PAK_TOC_ENTRY_SIZE_ 48u
#define PAK_FORMAT_VERSION_ 1u
#define PAK_FILE_MAGIC_     0x4C504B46u /* 'LPKF' */

#define PAK_BACKING_BORROWED_MEM_ 0u
#define PAK_BACKING_OWNED_MEM_    1u
#define PAK_BACKING_MAPPED_       2u
#define PAK_BACKING_STREAM_       3u

/* ==== Little-Endian Field Helpers (never cast or memcpy raw bytes to C structs) ========== */

static uint16_t pak_rd_u16_(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t pak_rd_u32_(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t pak_rd_u64_(const uint8_t *p)
{
    return (uint64_t)pak_rd_u32_(p) | ((uint64_t)pak_rd_u32_(p + 4) << 32);
}

static void pak_wr_u16_(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void pak_wr_u32_(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void pak_wr_u64_(uint8_t *p, uint64_t v)
{
    pak_wr_u32_(p, (uint32_t)(v & 0xFFFFFFFFu));
    pak_wr_u32_(p + 4, (uint32_t)(v >> 32));
}

/* ==== Hashing & Canonical Path Validation (specs/lnvpak-format.md §4–§5) ================= */

static uint64_t pak_fnv1a64_(const char *s, size_t len)
{
    uint64_t h = UINT64_C(0xCBF29CE484222325);
    size_t i;
    for (i = 0u; i < len; ++i) {
        h ^= (uint64_t)(unsigned char)s[i];
        h *= UINT64_C(0x00000100000001B3);
    }
    return h;
}

static unsigned char pak_ascii_lower_(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') ? (unsigned char)(c - 'A' + 'a') : c;
}

static uint64_t pak_fnv1a64_ascii_lower_(const char *s, size_t len)
{
    uint64_t h = UINT64_C(0xCBF29CE484222325);
    size_t i;
    for (i = 0u; i < len; ++i) {
        h ^= (uint64_t)pak_ascii_lower_((unsigned char)s[i]);
        h *= UINT64_C(0x00000100000001B3);
    }
    return h;
}

static bool pak_ascii_ieq_(const char *a, size_t a_len, const char *b, size_t b_len)
{
    size_t i;
    if (a_len != b_len) return false;
    for (i = 0u; i < a_len; ++i) {
        if (pak_ascii_lower_((unsigned char)a[i]) != pak_ascii_lower_((unsigned char)b[i])) {
            return false;
        }
    }
    return true;
}

static bool pak_is_canonical_path_(const char *s, size_t len)
{
    size_t i = 0u;
    bool first_segment = true;
    if (s == NULL || len == 0u || len > LNV_PAK_MAX_PATH_LEN) return false;
    if (s[0] == '/' || s[len - 1u] == '/') return false;
    if (!lnv_utf8_validate(s, len, NULL)) return false;

    while (i < len) {
        size_t seg_start = i;
        size_t seg_len;
        while (i < len && s[i] != '/') {
            unsigned char c = (unsigned char)s[i];
            if (c <= 0x1Fu || c == 0x7Fu || c == '\\') return false;
            if (first_segment && c == ':') return false;
            ++i;
        }
        seg_len = i - seg_start;
        if (seg_len == 0u) return false; /* empty segment ('//') */
        if (seg_len == 1u && s[seg_start] == '.') return false;
        if (seg_len == 2u && s[seg_start] == '.' && s[seg_start + 1u] == '.') return false;
        first_segment = false;
        if (i < len) ++i; /* skip '/' */
    }
    return true;
}

static uint32_t pak_header_crc_(const uint8_t hdr[PAK_HEADER_SIZE_])
{
    static const uint8_t zeros[4] = {0u, 0u, 0u, 0u};
    uint32_t crc = lnv_crc32c_update(0u, hdr, 56u);
    crc = lnv_crc32c_update(crc, zeros, 4u);
    return lnv_crc32c_update(crc, hdr + 60u, 4u);
}

static bool pak_u64_fits_size_(uint64_t v)
{
#if SIZE_MAX < UINT64_MAX
    return v <= (uint64_t)SIZE_MAX;
#else
    LNV_UNUSED(v);
    return true;
#endif
}

/* ==== Internal Structures ================================================================ */

typedef struct PakEntry_ {
    uint64_t path_hash;
    uint32_t path_off;
    uint32_t path_len;
    uint64_t data_offset;
    uint64_t stored_size;
    uint64_t unpacked_size;
    uint32_t data_crc32c;
    uint8_t  compression;
    uint8_t  asset_kind;
} PakEntry_;

typedef struct PakSpan_ {
    uint64_t start;
    uint64_t end;
} PakSpan_;

struct LnvPak {
    const LnvAllocator  *alloc;
    uint32_t             flags;
    uint32_t             backing_kind;

    /* Backing storage: memory/mapped pointer (NULL when PAK_BACKING_STREAM_) */
    const uint8_t       *backing_data;
    uint64_t             backing_size;
    uint8_t             *owned_buf;   /* non-NULL iff PAK_BACKING_OWNED_MEM_ */

    /* Backing FS (used for unmap in MAPPED mode, and locked seek+read in STREAM mode) */
    const LnvFileSystem *backing_fs;
    LnvFile             *stream_file; /* non-NULL iff PAK_BACKING_STREAM_ */
    LnvMutex             stream_lock;
    bool                 stream_lock_init;

    /* Parsed TOC & owned path pool */
    PakEntry_           *entries;
    uint32_t             entry_count;
    char                *path_pool;
    size_t               path_pool_size;

    /* Embedded borrowed LnvFileSystem view */
    LnvFileSystem        vfs;
};

typedef struct PakFileHandle_ {
    uint32_t      magic;
    const LnvPak *pak;
    uint32_t      entry_index;
    uint64_t      pos;
    uint32_t      running_crc;
    bool          crc_tracking;
    bool          crc_verified;
} PakFileHandle_;

/* ==== Deterministic Heapsort Helpers (zero recursion, zero global state) ================= */

static void pak_sift_down_spans_(PakSpan_ *a, size_t start, size_t end)
{
    size_t root = start;
    while (root * 2u + 1u < end) {
        size_t child = root * 2u + 1u;
        size_t swap_idx = root;
        if (a[swap_idx].start < a[child].start) swap_idx = child;
        if (child + 1u < end && a[swap_idx].start < a[child + 1u].start) swap_idx = child + 1u;
        if (swap_idx == root) return;
        {
            PakSpan_ tmp = a[root];
            a[root] = a[swap_idx];
            a[swap_idx] = tmp;
        }
        root = swap_idx;
    }
}

static void pak_sort_spans_(PakSpan_ *a, size_t n)
{
    size_t i;
    if (n < 2u) return;
    for (i = n / 2u; i > 0u; --i) {
        pak_sift_down_spans_(a, i - 1u, n);
    }
    for (i = n - 1u; i > 0u; --i) {
        PakSpan_ tmp = a[0];
        a[0] = a[i];
        a[i] = tmp;
        pak_sift_down_spans_(a, 0u, i);
    }
}

/* ==== Stream Reading Helper ============================================================== */

static LnvResult pak_fs_read_exact_(const LnvFileSystem *fs, LnvFile *file, void *dst, size_t len)
{
    size_t total = 0u;
    uint8_t *out = (uint8_t *)dst;
    while (total < len) {
        size_t got = 0u;
        LnvResult r = fs->read(fs->user, file, out + total, len - total, &got);
        if (r != LNV_OK) return r;
        if (got == 0u) return LNV_ERR_INVALID_DATA; /* unexpected EOF */
        total += got;
    }
    return LNV_OK;
}

static LnvResult pak_read_archive_range_(const LnvPak *pak, uint64_t offset, void *dst, size_t len)
{
    if (len == 0u) return LNV_OK;
    if (pak->backing_data != NULL) {
        memcpy(dst, pak->backing_data + (size_t)offset, len);
        return LNV_OK;
    }
    {
        /* Cast off const only for internal synchronization mutex on stream_file. */
        LnvPak *mpak = NULL;
        LnvResult r;
        memcpy(&mpak, &pak, sizeof(mpak));
        lnv_mutex_lock(&mpak->stream_lock);
        r = mpak->backing_fs->seek(mpak->backing_fs->user, mpak->stream_file, offset);
        if (r == LNV_OK) {
            r = pak_fs_read_exact_(mpak->backing_fs, mpak->stream_file, dst, len);
        }
        lnv_mutex_unlock(&mpak->stream_lock);
        return r;
    }
}

/* ==== LnvFileSystem Adapter for LnvPak =================================================== */

static LnvResult pak_vfs_open_read_(void *user, const char *path, LnvFile **out_file)
{
    const LnvPak *pak = (const LnvPak *)user;
    uint32_t idx = 0u;
    PakFileHandle_ *fh;
    LnvResult r;
    if (out_file == NULL) return LNV_ERR_INVALID_ARGUMENT;
    *out_file = NULL;
    if (pak == NULL || path == NULL) return LNV_ERR_INVALID_ARGUMENT;

    r = lnv_pak_find(pak, path, &idx);
    if (r != LNV_OK) return r;

    fh = (PakFileHandle_ *)lnv_alloc(pak->alloc, sizeof(PakFileHandle_), LNV_ALIGNOF(PakFileHandle_));
    if (fh == NULL) return LNV_ERR_OUT_OF_MEMORY;
    fh->magic = PAK_FILE_MAGIC_;
    fh->pak = pak;
    fh->entry_index = idx;
    fh->pos = 0u;
    fh->running_crc = 0u;
    fh->crc_tracking = (pak->flags & LNV_PAK_SKIP_ENTRY_CRC) == 0u;
    fh->crc_verified = false;
    *out_file = (LnvFile *)(void *)fh;
    return LNV_OK;
}

static LnvResult pak_vfs_read_(void *user, LnvFile *file, void *dst, size_t size, size_t *out_read)
{
    const LnvPak *pak = (const LnvPak *)user;
    PakFileHandle_ *fh = (PakFileHandle_ *)(void *)file;
    const PakEntry_ *e;
    uint64_t avail;
    size_t to_read;
    LnvResult r;
    if (out_read == NULL) return LNV_ERR_INVALID_ARGUMENT;
    *out_read = 0u;
    if (pak == NULL || fh == NULL || fh->magic != PAK_FILE_MAGIC_ || fh->pak != pak) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (size > 0u && dst == NULL) return LNV_ERR_INVALID_ARGUMENT;

    e = &pak->entries[fh->entry_index];
    avail = (fh->pos < e->unpacked_size) ? (e->unpacked_size - fh->pos) : 0u;
    to_read = (uint64_t)size < avail ? size : (size_t)avail;

    if (to_read > 0u) {
        r = pak_read_archive_range_(pak, e->data_offset + fh->pos, dst, to_read);
        if (r != LNV_OK) {
            fh->crc_tracking = false;
            fh->crc_verified = false;
            return r;
        }
        fh->pos += (uint64_t)to_read;
        if (fh->crc_tracking) {
            fh->running_crc = lnv_crc32c_update(fh->running_crc, dst, to_read);
        }
    }

    if (fh->crc_tracking && fh->pos == e->unpacked_size) {
        fh->crc_tracking = false;
        if (fh->running_crc != e->data_crc32c) {
            fh->crc_verified = false;
            *out_read = 0u;
            return LNV_ERR_INVALID_DATA;
        }
        fh->crc_verified = true;
    }

    *out_read = to_read;
    return LNV_OK;
}

static LnvResult pak_vfs_size_(void *user, LnvFile *file, uint64_t *out_size)
{
    const LnvPak *pak = (const LnvPak *)user;
    PakFileHandle_ *fh = (PakFileHandle_ *)(void *)file;
    if (out_size == NULL) return LNV_ERR_INVALID_ARGUMENT;
    *out_size = 0u;
    if (pak == NULL || fh == NULL || fh->magic != PAK_FILE_MAGIC_ || fh->pak != pak) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    *out_size = pak->entries[fh->entry_index].unpacked_size;
    return LNV_OK;
}

static void pak_vfs_close_(void *user, LnvFile *file)
{
    const LnvPak *pak = (const LnvPak *)user;
    PakFileHandle_ *fh = (PakFileHandle_ *)(void *)file;
    if (pak == NULL || fh == NULL || fh->magic != PAK_FILE_MAGIC_ || fh->pak != pak) return;
    fh->magic = 0u;
    lnv_free(pak->alloc, fh, sizeof(PakFileHandle_), LNV_ALIGNOF(PakFileHandle_));
}

static LnvResult pak_vfs_map_(void *user, LnvFile *file, const void **out_data, uint64_t *out_size)
{
    const LnvPak *pak = (const LnvPak *)user;
    PakFileHandle_ *fh = (PakFileHandle_ *)(void *)file;
    const PakEntry_ *e;
    const uint8_t *ptr;
    if (out_data == NULL || out_size == NULL) return LNV_ERR_INVALID_ARGUMENT;
    *out_data = NULL;
    *out_size = 0u;
    if (pak == NULL || fh == NULL || fh->magic != PAK_FILE_MAGIC_ || fh->pak != pak) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (pak->backing_data == NULL) {
        return LNV_ERR_UNSUPPORTED;
    }
    e = &pak->entries[fh->entry_index];
    if (e->unpacked_size == 0u) {
        if ((pak->flags & LNV_PAK_SKIP_ENTRY_CRC) == 0u && e->data_crc32c != 0u) {
            return LNV_ERR_INVALID_DATA;
        }
        *out_data = NULL;
        *out_size = 0u;
        return LNV_OK;
    }
    if (!pak_u64_fits_size_(e->data_offset) || !pak_u64_fits_size_(e->unpacked_size)) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    ptr = pak->backing_data + (size_t)e->data_offset;
    if ((pak->flags & LNV_PAK_SKIP_ENTRY_CRC) == 0u) {
        if (lnv_crc32c(ptr, (size_t)e->unpacked_size) != e->data_crc32c) {
            return LNV_ERR_INVALID_DATA;
        }
    }
    *out_data = ptr;
    *out_size = e->unpacked_size;
    return LNV_OK;
}

static void pak_vfs_unmap_(void *user, const void *data, uint64_t size)
{
    LNV_UNUSED(user);
    LNV_UNUSED(data);
    LNV_UNUSED(size);
}

static LnvResult pak_vfs_seek_(void *user, LnvFile *file, uint64_t offset)
{
    const LnvPak *pak = (const LnvPak *)user;
    PakFileHandle_ *fh = (PakFileHandle_ *)(void *)file;
    const PakEntry_ *e;
    if (pak == NULL || fh == NULL || fh->magic != PAK_FILE_MAGIC_ || fh->pak != pak) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    e = &pak->entries[fh->entry_index];
    if (offset > e->unpacked_size) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    fh->pos = offset;
    fh->crc_tracking = false;
    fh->crc_verified = false;
    return LNV_OK;
}

static void pak_init_vfs_(LnvPak *pak)
{
    pak->vfs.size = (uint32_t)sizeof(LnvFileSystem);
    pak->vfs.open_read = pak_vfs_open_read_;
    pak->vfs.read = pak_vfs_read_;
    pak->vfs.file_size = pak_vfs_size_;
    pak->vfs.close = pak_vfs_close_;
    pak->vfs.user = pak;
    if (pak->backing_data != NULL) {
        pak->vfs.map = pak_vfs_map_;
        pak->vfs.unmap = pak_vfs_unmap_;
    } else {
        pak->vfs.map = NULL;
        pak->vfs.unmap = NULL;
    }
    pak->vfs.seek = pak_vfs_seek_;
}

/* ==== Archive Header + TOC Validation & Parsing ========================================== */

static LnvResult pak_parse_and_validate_(LnvPak *pak, uint64_t actual_size, uint64_t max_archive_bytes)
{
    uint8_t hdr[PAK_HEADER_SIZE_];
    uint16_t format_version, hdr_flags;
    uint32_t entry_count, toc_crc32c, header_crc32c, hdr_reserved;
    uint64_t total_size, toc_offset, toc_size, path_pool_offset, path_pool_size;
    uint64_t toc_table_bytes, expected_ppo, tmp_sum;
    uint8_t *toc_buf = NULL;
    size_t toc_buf_size = 0u;
    const uint8_t *toc_view = NULL;
    PakSpan_ *spans = NULL;
    size_t span_count = 0u;
    uint32_t i;
    LnvResult r = LNV_OK;

    if (actual_size > max_archive_bytes) return LNV_ERR_LIMIT_EXCEEDED;
    if (actual_size < PAK_HEADER_SIZE_) return LNV_ERR_INVALID_DATA;

    r = pak_read_archive_range_(pak, 0u, hdr, PAK_HEADER_SIZE_);
    if (r != LNV_OK) return r;

    if (hdr[0] != 'L' || hdr[1] != 'N' || hdr[2] != 'V' || hdr[3] != 'P') {
        return LNV_ERR_INVALID_DATA;
    }
    format_version = pak_rd_u16_(hdr + 4);
    hdr_flags = pak_rd_u16_(hdr + 6);
    if (format_version != PAK_FORMAT_VERSION_ || hdr_flags != 0u) {
        return LNV_ERR_UNSUPPORTED;
    }
    hdr_reserved = pak_rd_u32_(hdr + 60);
    if (hdr_reserved != 0u) {
        return LNV_ERR_INVALID_DATA;
    }
    header_crc32c = pak_rd_u32_(hdr + 56);
    if (pak_header_crc_(hdr) != header_crc32c) {
        return LNV_ERR_INVALID_DATA;
    }

    entry_count = pak_rd_u32_(hdr + 8);
    toc_crc32c = pak_rd_u32_(hdr + 12);
    total_size = pak_rd_u64_(hdr + 16);
    toc_offset = pak_rd_u64_(hdr + 24);
    toc_size = pak_rd_u64_(hdr + 32);
    path_pool_offset = pak_rd_u64_(hdr + 40);
    path_pool_size = pak_rd_u64_(hdr + 48);

    if (entry_count > LNV_PAK_MAX_ENTRIES) return LNV_ERR_LIMIT_EXCEEDED;
    if (total_size > max_archive_bytes) return LNV_ERR_LIMIT_EXCEEDED;
    if (total_size < PAK_HEADER_SIZE_ || total_size != actual_size) return LNV_ERR_INVALID_DATA;

    if ((toc_offset & 7u) != 0u || toc_offset < PAK_HEADER_SIZE_ || toc_offset > total_size) {
        return LNV_ERR_INVALID_DATA;
    }
    if (toc_size > LNV_PAK_MAX_TOC_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    if (lnv_add_overflow_u64(toc_offset, toc_size, &tmp_sum) || tmp_sum != total_size) {
        return LNV_ERR_INVALID_DATA;
    }
    if (lnv_mul_overflow_u64((uint64_t)entry_count, PAK_TOC_ENTRY_SIZE_, &toc_table_bytes)) {
        return LNV_ERR_INVALID_DATA;
    }
    if (lnv_add_overflow_u64(toc_offset, toc_table_bytes, &expected_ppo) ||
        path_pool_offset != expected_ppo) {
        return LNV_ERR_INVALID_DATA;
    }
    if (path_pool_size > LNV_PAK_MAX_PATH_POOL_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    if (lnv_add_overflow_u64(path_pool_offset, path_pool_size, &tmp_sum) || tmp_sum > total_size) {
        return LNV_ERR_INVALID_DATA;
    }

    if (toc_size == 0u) {
        if (toc_crc32c != 0u || entry_count != 0u || path_pool_size != 0u) {
            return LNV_ERR_INVALID_DATA;
        }
        return LNV_OK;
    }

    if (!pak_u64_fits_size_(toc_size) || !pak_u64_fits_size_(path_pool_size)) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }

    /* Obtain contiguous TOC + Path Pool view and verify toc_crc32c. */
    if (pak->backing_data != NULL) {
        toc_view = pak->backing_data + (size_t)toc_offset;
    } else {
        toc_buf_size = (size_t)toc_size;
        toc_buf = (uint8_t *)lnv_alloc(pak->alloc, toc_buf_size, 1u);
        if (toc_buf == NULL) return LNV_ERR_OUT_OF_MEMORY;
        r = pak_read_archive_range_(pak, toc_offset, toc_buf, toc_buf_size);
        if (r != LNV_OK) goto cleanup;
        toc_view = toc_buf;
    }

    if (lnv_crc32c(toc_view, (size_t)toc_size) != toc_crc32c) {
        r = LNV_ERR_INVALID_DATA;
        goto cleanup;
    }

    if (entry_count == 0u) {
        /* No entries, valid TOC CRC already checked. */
        goto cleanup;
    }

    if (path_pool_size == 0u) {
        r = LNV_ERR_INVALID_DATA;
        goto cleanup;
    }

    pak->path_pool_size = (size_t)path_pool_size;
    pak->path_pool = (char *)lnv_alloc(pak->alloc, pak->path_pool_size, 1u);
    if (pak->path_pool == NULL) {
        r = LNV_ERR_OUT_OF_MEMORY;
        goto cleanup;
    }
    memcpy(pak->path_pool, toc_view + (size_t)toc_table_bytes, pak->path_pool_size);

    pak->entries = (PakEntry_ *)lnv_alloc_array(pak->alloc, entry_count, sizeof(PakEntry_), LNV_ALIGNOF(PakEntry_));
    if (pak->entries == NULL) {
        r = LNV_ERR_OUT_OF_MEMORY;
        goto cleanup;
    }
    pak->entry_count = entry_count;

    spans = (PakSpan_ *)lnv_alloc_array(pak->alloc, entry_count, sizeof(PakSpan_), LNV_ALIGNOF(PakSpan_));
    if (spans == NULL) {
        r = LNV_ERR_OUT_OF_MEMORY;
        goto cleanup;
    }

    for (i = 0u; i < entry_count; ++i) {
        const uint8_t *rec = toc_view + (size_t)i * PAK_TOC_ENTRY_SIZE_;
        PakEntry_ *e = &pak->entries[i];
        uint16_t rec_reserved;
        uint64_t path_end, data_end;
        const char *path_ptr;

        e->path_hash = pak_rd_u64_(rec + 0);
        e->path_off = pak_rd_u32_(rec + 8);
        e->path_len = pak_rd_u32_(rec + 12);
        e->data_offset = pak_rd_u64_(rec + 16);
        e->stored_size = pak_rd_u64_(rec + 24);
        e->unpacked_size = pak_rd_u64_(rec + 32);
        e->data_crc32c = pak_rd_u32_(rec + 40);
        e->compression = rec[44];
        e->asset_kind = rec[45];
        rec_reserved = pak_rd_u16_(rec + 46);

        if (rec_reserved != 0u) {
            r = LNV_ERR_INVALID_DATA;
            goto cleanup;
        }
        if (e->compression != 0u) {
            r = LNV_ERR_UNSUPPORTED;
            goto cleanup;
        }
        if (e->stored_size > LNV_PAK_MAX_ENTRY_BYTES || e->unpacked_size > LNV_PAK_MAX_ENTRY_BYTES) {
            r = LNV_ERR_LIMIT_EXCEEDED;
            goto cleanup;
        }
        if (e->stored_size != e->unpacked_size) {
            r = LNV_ERR_INVALID_DATA;
            goto cleanup;
        }
        if ((e->data_offset & 7u) != 0u || e->data_offset < PAK_HEADER_SIZE_) {
            r = LNV_ERR_INVALID_DATA;
            goto cleanup;
        }
        if (lnv_add_overflow_u64(e->data_offset, e->stored_size, &data_end) || data_end > toc_offset) {
            r = LNV_ERR_INVALID_DATA;
            goto cleanup;
        }

        if (e->path_len == 0u || e->path_len > LNV_PAK_MAX_PATH_LEN) {
            r = LNV_ERR_INVALID_DATA;
            goto cleanup;
        }
        if (lnv_add_overflow_u64((uint64_t)e->path_off, (uint64_t)e->path_len, &path_end) ||
            lnv_add_overflow_u64(path_end, 1u, &path_end) ||
            path_end > path_pool_size) {
            r = LNV_ERR_INVALID_DATA;
            goto cleanup;
        }
        path_ptr = pak->path_pool + e->path_off;
        if (path_ptr[e->path_len] != '\0') {
            r = LNV_ERR_INVALID_DATA;
            goto cleanup;
        }
        if (!pak_is_canonical_path_(path_ptr, e->path_len)) {
            r = LNV_ERR_INVALID_DATA;
            goto cleanup;
        }
        if (pak_fnv1a64_(path_ptr, e->path_len) != e->path_hash) {
            r = LNV_ERR_INVALID_DATA;
            goto cleanup;
        }

        if (i > 0u) {
            const PakEntry_ *prev = &pak->entries[i - 1u];
            const char *prev_path = pak->path_pool + prev->path_off;
            if (prev->path_hash > e->path_hash) {
                r = LNV_ERR_INVALID_DATA;
                goto cleanup;
            }
            if (prev->path_hash == e->path_hash && strcmp(prev_path, path_ptr) >= 0) {
                r = LNV_ERR_INVALID_DATA;
                goto cleanup;
            }
        }

        if (e->stored_size > 0u) {
            spans[span_count].start = e->data_offset;
            spans[span_count].end = data_end;
            ++span_count;
        }
    }

    /* Verify non-overlapping payloads across all non-empty entries (O(N log N)). */
    if (span_count >= 2u) {
        size_t s;
        pak_sort_spans_(spans, span_count);
        for (s = 1u; s < span_count; ++s) {
            if (spans[s - 1u].end > spans[s].start) {
                r = LNV_ERR_INVALID_DATA;
                goto cleanup;
            }
        }
    }

cleanup:
    if (spans != NULL) {
        lnv_free(pak->alloc, spans, (size_t)entry_count * sizeof(PakSpan_), LNV_ALIGNOF(PakSpan_));
    }
    if (toc_buf != NULL) {
        lnv_free(pak->alloc, toc_buf, toc_buf_size, 1u);
    }
    return r;
}

/* ==== Public Reader API ================================================================== */

static LnvResult pak_validate_open_desc_(const LnvPakOpenDesc *desc, uint32_t *out_flags, bool *out_copy)
{
    LnvPakOpenDesc d;
    size_t copy_n;
    *out_flags = 0u;
    *out_copy = false;
    if (desc == NULL) return LNV_OK;
    if (desc->size < LNV_PAK_OPEN_DESC_SIZE_1_0) return LNV_ERR_INVALID_ARGUMENT;
    memset(&d, 0, sizeof(d));
    copy_n = desc->size < sizeof(d) ? desc->size : sizeof(d);
    memcpy(&d, desc, copy_n);
    if ((d.flags & ~LNV_PAK_SKIP_ENTRY_CRC) != 0u) return LNV_ERR_INVALID_ARGUMENT;
    *out_flags = d.flags;
    *out_copy = d.copy_memory;
    return LNV_OK;
}

LnvResult lnv_pak_open_fs(LnvContext *ctx, const LnvFileSystem *fs, const char *path,
                          const LnvPakOpenDesc *desc, LnvPak **out_pak)
{
    const LnvAllocator *alloc;
    const LnvFileSystem *use_fs;
    uint32_t flags = 0u;
    bool copy_ignored = false;
    LnvFile *f = NULL;
    uint64_t fsize = 0u;
    LnvPak *pak = NULL;
    LnvResult r;

    if (out_pak != NULL) *out_pak = NULL;
    if (ctx == NULL || path == NULL || out_pak == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = pak_validate_open_desc_(desc, &flags, &copy_ignored);
    if (r != LNV_OK) return r;

    use_fs = fs != NULL ? fs : lnv_native_file_system();
    if (use_fs->size < LNV_FILE_SYSTEM_SIZE_1_0
        || use_fs->open_read == NULL || use_fs->read == NULL || use_fs->file_size == NULL || use_fs->close == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    alloc = lnv_context_allocator(ctx);
    r = use_fs->open_read(use_fs->user, path, &f);
    if (r != LNV_OK) return r;

    r = use_fs->file_size(use_fs->user, f, &fsize);
    if (r != LNV_OK) {
        use_fs->close(use_fs->user, f);
        return r;
    }
    if (fsize > LNV_PAK_MAX_FILE_BYTES) {
        use_fs->close(use_fs->user, f);
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    if (fsize < PAK_HEADER_SIZE_) {
        use_fs->close(use_fs->user, f);
        return LNV_ERR_INVALID_DATA;
    }

    pak = (LnvPak *)lnv_alloc(alloc, sizeof(LnvPak), LNV_ALIGNOF(LnvPak));
    if (pak == NULL) {
        use_fs->close(use_fs->user, f);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(pak, 0, sizeof(*pak));
    pak->alloc = alloc;
    pak->flags = flags;
    pak->backing_fs = use_fs;

    /* Strategy 1: zero-copy map if supported and <= LNV_PAK_MAX_MEMORY_BYTES. */
    if (LNV_DESC_HAS(use_fs, LnvFileSystem, unmap)
        && use_fs->map != NULL && use_fs->unmap != NULL && fsize <= LNV_PAK_MAX_MEMORY_BYTES && pak_u64_fits_size_(fsize)) {
        const void *mapped = NULL;
        uint64_t mapped_sz = 0u;
        LnvResult mr = use_fs->map(use_fs->user, f, &mapped, &mapped_sz);
        if (mr == LNV_OK && mapped != NULL && mapped_sz == fsize) {
            use_fs->close(use_fs->user, f);
            f = NULL;
            pak->backing_kind = PAK_BACKING_MAPPED_;
            pak->backing_data = (const uint8_t *)mapped;
            pak->backing_size = mapped_sz;
        } else if (mr == LNV_OK && mapped != NULL) {
            use_fs->unmap(use_fs->user, mapped, mapped_sz);
        }
    }

    /* Strategy 2: streaming seek + read (supports full 4 GiB archives without buffering). */
    if (pak->backing_data == NULL && use_fs->seek != NULL) {
        r = lnv_mutex_init(&pak->stream_lock);
        if (r != LNV_OK) {
            use_fs->close(use_fs->user, f);
            lnv_pak_destroy(pak);
            return r;
        }
        pak->stream_lock_init = true;
        pak->backing_kind = PAK_BACKING_STREAM_;
        pak->stream_file = f;
        pak->backing_size = fsize;
        f = NULL;
    }

    /* Strategy 3: forward-only custom FS without map/seek -> buffer into memory (<= 1 GiB). */
    if (pak->backing_data == NULL && pak->stream_file == NULL) {
        if (fsize > LNV_PAK_MAX_MEMORY_BYTES || !pak_u64_fits_size_(fsize)) {
            use_fs->close(use_fs->user, f);
            lnv_pak_destroy(pak);
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        pak->owned_buf = (uint8_t *)lnv_alloc(alloc, (size_t)fsize, 1u);
        if (pak->owned_buf == NULL) {
            use_fs->close(use_fs->user, f);
            lnv_pak_destroy(pak);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        pak->backing_kind = PAK_BACKING_OWNED_MEM_;
        pak->backing_data = pak->owned_buf;
        pak->backing_size = fsize;
        r = pak_fs_read_exact_(use_fs, f, pak->owned_buf, (size_t)fsize);
        use_fs->close(use_fs->user, f);
        f = NULL;
        if (r != LNV_OK) {
            lnv_pak_destroy(pak);
            return r;
        }
    }

    pak_init_vfs_(pak);
    r = pak_parse_and_validate_(pak, fsize, LNV_PAK_MAX_FILE_BYTES);
    if (r != LNV_OK) {
        lnv_pak_destroy(pak);
        return r;
    }
    *out_pak = pak;
    return LNV_OK;
}

LnvResult lnv_pak_open_memory(LnvContext *ctx, const void *data, size_t size,
                              const LnvPakOpenDesc *desc, LnvPak **out_pak)
{
    const LnvAllocator *alloc;
    uint32_t flags = 0u;
    bool copy_mem = false;
    LnvPak *pak = NULL;
    LnvResult r;

    if (out_pak != NULL) *out_pak = NULL;
    if (ctx == NULL || out_pak == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (size > 0u && data == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = pak_validate_open_desc_(desc, &flags, &copy_mem);
    if (r != LNV_OK) return r;

    if ((uint64_t)size > LNV_PAK_MAX_MEMORY_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    if (size < PAK_HEADER_SIZE_) return LNV_ERR_INVALID_DATA;

    alloc = lnv_context_allocator(ctx);
    pak = (LnvPak *)lnv_alloc(alloc, sizeof(LnvPak), LNV_ALIGNOF(LnvPak));
    if (pak == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(pak, 0, sizeof(*pak));
    pak->alloc = alloc;
    pak->flags = flags;

    if (copy_mem) {
        pak->owned_buf = (uint8_t *)lnv_alloc(alloc, size, 1u);
        if (pak->owned_buf == NULL) {
            lnv_pak_destroy(pak);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memcpy(pak->owned_buf, data, size);
        pak->backing_kind = PAK_BACKING_OWNED_MEM_;
        pak->backing_data = pak->owned_buf;
    } else {
        pak->backing_kind = PAK_BACKING_BORROWED_MEM_;
        pak->backing_data = (const uint8_t *)data;
    }
    pak->backing_size = (uint64_t)size;
    pak_init_vfs_(pak);

    r = pak_parse_and_validate_(pak, (uint64_t)size, LNV_PAK_MAX_MEMORY_BYTES);
    if (r != LNV_OK) {
        lnv_pak_destroy(pak);
        return r;
    }
    *out_pak = pak;
    return LNV_OK;
}

void lnv_pak_destroy(LnvPak *pak)
{
    const LnvAllocator *alloc;
    if (pak == NULL) return;
    alloc = pak->alloc;

    if (pak->entries != NULL) {
        lnv_free(alloc, pak->entries, (size_t)pak->entry_count * sizeof(PakEntry_), LNV_ALIGNOF(PakEntry_));
    }
    if (pak->path_pool != NULL) {
        lnv_free(alloc, pak->path_pool, pak->path_pool_size, 1u);
    }
    if (pak->backing_kind == PAK_BACKING_OWNED_MEM_ && pak->owned_buf != NULL) {
        lnv_free(alloc, pak->owned_buf, (size_t)pak->backing_size, 1u);
    } else if (pak->backing_kind == PAK_BACKING_MAPPED_ && pak->backing_data != NULL &&
               pak->backing_fs != NULL && pak->backing_fs->unmap != NULL) {
        pak->backing_fs->unmap(pak->backing_fs->user, pak->backing_data, pak->backing_size);
    } else if (pak->backing_kind == PAK_BACKING_STREAM_ && pak->stream_file != NULL &&
               pak->backing_fs != NULL && pak->backing_fs->close != NULL) {
        pak->backing_fs->close(pak->backing_fs->user, pak->stream_file);
    }
    if (pak->stream_lock_init) {
        lnv_mutex_destroy(&pak->stream_lock);
    }
    lnv_free(alloc, pak, sizeof(LnvPak), LNV_ALIGNOF(LnvPak));
}

uint32_t lnv_pak_entry_count(const LnvPak *pak)
{
    return pak != NULL ? pak->entry_count : 0u;
}

LnvResult lnv_pak_entry_info(const LnvPak *pak, uint32_t index, LnvPakEntryInfo *out_info)
{
    const PakEntry_ *e;
    if (out_info != NULL) memset(out_info, 0, sizeof(*out_info));
    if (pak == NULL || out_info == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (index >= pak->entry_count) return LNV_ERR_INVALID_ARGUMENT;
    e = &pak->entries[index];
    out_info->path = pak->path_pool + e->path_off;
    out_info->path_len = e->path_len;
    out_info->unpacked_size = e->unpacked_size;
    out_info->crc32c = e->data_crc32c;
    out_info->compression = e->compression;
    out_info->asset_kind = e->asset_kind <= LNV_PAK_ASSET_DATA ? e->asset_kind : LNV_PAK_ASSET_RAW;
    return LNV_OK;
}

LnvResult lnv_pak_find(const LnvPak *pak, const char *canonical_path, uint32_t *out_index)
{
    size_t len;
    uint64_t h;
    uint32_t lo, hi;
    if (out_index != NULL) *out_index = 0u;
    if (pak == NULL || canonical_path == NULL || out_index == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (pak->entry_count == 0u) return LNV_ERR_NOT_FOUND;

    len = strlen(canonical_path);
    if (len == 0u || len > LNV_PAK_MAX_PATH_LEN) return LNV_ERR_NOT_FOUND;
    h = pak_fnv1a64_(canonical_path, len);

    lo = 0u;
    hi = pak->entry_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        const PakEntry_ *e = &pak->entries[mid];
        int cmp;
        if (e->path_hash < h) {
            lo = mid + 1u;
            continue;
        }
        if (e->path_hash > h) {
            hi = mid;
            continue;
        }
        cmp = strcmp(pak->path_pool + e->path_off, canonical_path);
        if (cmp < 0) {
            lo = mid + 1u;
        } else if (cmp > 0) {
            hi = mid;
        } else {
            *out_index = mid;
            return LNV_OK;
        }
    }
    return LNV_ERR_NOT_FOUND;
}

LnvResult lnv_pak_read_entry(const LnvPak *pak, uint32_t index, void *out_buf, size_t buf_size,
                             size_t *out_bytes_read)
{
    const PakEntry_ *e;
    size_t sz;
    LnvResult r;
    if (out_bytes_read != NULL) *out_bytes_read = 0u;
    if (pak == NULL || out_bytes_read == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (index >= pak->entry_count) return LNV_ERR_INVALID_ARGUMENT;

    e = &pak->entries[index];
    if (!pak_u64_fits_size_(e->unpacked_size)) return LNV_ERR_LIMIT_EXCEEDED;
    sz = (size_t)e->unpacked_size;
    if (buf_size < sz) return LNV_ERR_LIMIT_EXCEEDED;
    if (sz > 0u && out_buf == NULL) return LNV_ERR_INVALID_ARGUMENT;

    r = pak_read_archive_range_(pak, e->data_offset, out_buf, sz);
    if (r != LNV_OK) return r;

    if ((pak->flags & LNV_PAK_SKIP_ENTRY_CRC) == 0u) {
        uint32_t actual_crc = sz > 0u ? lnv_crc32c(out_buf, sz) : 0u;
        if (actual_crc != e->data_crc32c) {
            *out_bytes_read = 0u;
            return LNV_ERR_INVALID_DATA;
        }
    }
    *out_bytes_read = sz;
    return LNV_OK;
}

const LnvFileSystem *lnv_pak_as_file_system(const LnvPak *pak)
{
    return pak != NULL ? &pak->vfs : NULL;
}

bool lnv_pak_file_crc_verified(const LnvFile *file)
{
    const PakFileHandle_ *fh = (const PakFileHandle_ *)(const void *)file;
    if (fh == NULL || fh->magic != PAK_FILE_MAGIC_) return false;
    return fh->crc_verified;
}

/* ==== Builder Implementation ============================================================= */

typedef struct PakBuildItem_ {
    char    *path;
    uint32_t path_len;
    uint64_t path_hash;
    uint64_t lower_hash;
    uint8_t *data;
    size_t   size;
    uint32_t data_crc32c;
    uint8_t  asset_kind;
} PakBuildItem_;

struct LnvPakBuilder {
    const LnvAllocator *alloc;
    PakBuildItem_      *items;
    uint32_t            count;
    uint32_t            cap;
    /* Open-addressing index table keyed by ASCII-lowercased path hash (slot stores idx + 1; 0 = empty) */
    uint32_t           *case_slots;
    uint32_t            case_cap;
};

static LnvResult pak_builder_rehash_case_(LnvPakBuilder *b, uint32_t new_cap)
{
    uint32_t *slots = (uint32_t *)lnv_alloc_array(b->alloc, new_cap, sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    uint32_t i, mask = new_cap - 1u;
    if (slots == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(slots, 0, (size_t)new_cap * sizeof(uint32_t));
    for (i = 0u; i < b->count; ++i) {
        uint32_t pos = (uint32_t)(b->items[i].lower_hash & (uint64_t)mask);
        while (slots[pos] != 0u) pos = (pos + 1u) & mask;
        slots[pos] = i + 1u;
    }
    if (b->case_slots != NULL) {
        lnv_free(b->alloc, b->case_slots, (size_t)b->case_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    b->case_slots = slots;
    b->case_cap = new_cap;
    return LNV_OK;
}

static bool pak_builder_has_case_collision_(const LnvPakBuilder *b, const char *path, size_t len, uint64_t lhash)
{
    uint32_t mask, pos;
    if (b->case_cap == 0u) return false;
    mask = b->case_cap - 1u;
    pos = (uint32_t)(lhash & (uint64_t)mask);
    while (b->case_slots[pos] != 0u) {
        const PakBuildItem_ *it = &b->items[b->case_slots[pos] - 1u];
        if (it->lower_hash == lhash && pak_ascii_ieq_(it->path, it->path_len, path, len)) {
            return true;
        }
        pos = (pos + 1u) & mask;
    }
    return false;
}

LnvResult lnv_pak_builder_create(LnvContext *ctx, LnvPakBuilder **out_builder)
{
    const LnvAllocator *alloc;
    LnvPakBuilder *b;
    if (out_builder != NULL) *out_builder = NULL;
    if (ctx == NULL || out_builder == NULL) return LNV_ERR_INVALID_ARGUMENT;
    alloc = lnv_context_allocator(ctx);
    b = (LnvPakBuilder *)lnv_alloc(alloc, sizeof(LnvPakBuilder), LNV_ALIGNOF(LnvPakBuilder));
    if (b == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(b, 0, sizeof(*b));
    b->alloc = alloc;
    *out_builder = b;
    return LNV_OK;
}

void lnv_pak_builder_destroy(LnvPakBuilder *builder)
{
    const LnvAllocator *alloc;
    uint32_t i;
    if (builder == NULL) return;
    alloc = builder->alloc;
    for (i = 0u; i < builder->count; ++i) {
        if (builder->items[i].path != NULL) {
            lnv_free(alloc, builder->items[i].path, (size_t)builder->items[i].path_len + 1u, 1u);
        }
        if (builder->items[i].data != NULL) {
            lnv_free(alloc, builder->items[i].data, builder->items[i].size, 1u);
        }
    }
    if (builder->items != NULL) {
        lnv_free(alloc, builder->items, (size_t)builder->cap * sizeof(PakBuildItem_), LNV_ALIGNOF(PakBuildItem_));
    }
    if (builder->case_slots != NULL) {
        lnv_free(alloc, builder->case_slots, (size_t)builder->case_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    lnv_free(alloc, builder, sizeof(LnvPakBuilder), LNV_ALIGNOF(LnvPakBuilder));
}

LnvResult lnv_pak_builder_add_bytes(LnvPakBuilder *builder, const char *canonical_path,
                                    uint8_t asset_kind, const void *data, size_t size)
{
    size_t plen;
    uint64_t lhash;
    char *path_copy = NULL;
    uint8_t *data_copy = NULL;
    LnvResult r;

    if (builder == NULL || canonical_path == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (size > 0u && data == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if ((uint64_t)size > LNV_PAK_MAX_ENTRY_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    if (builder->count >= LNV_PAK_MAX_ENTRIES) return LNV_ERR_LIMIT_EXCEEDED;

    plen = strlen(canonical_path);
    if (!pak_is_canonical_path_(canonical_path, plen)) return LNV_ERR_INVALID_ARGUMENT;

    lhash = pak_fnv1a64_ascii_lower_(canonical_path, plen);
    if (pak_builder_has_case_collision_(builder, canonical_path, plen, lhash)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    if (builder->count == builder->cap) {
        uint32_t new_cap = builder->cap == 0u ? 16u : builder->cap * 2u;
        PakBuildItem_ *ni;
        if (new_cap > LNV_PAK_MAX_ENTRIES) new_cap = LNV_PAK_MAX_ENTRIES;
        ni = (PakBuildItem_ *)lnv_alloc_array(builder->alloc, new_cap, sizeof(PakBuildItem_), LNV_ALIGNOF(PakBuildItem_));
        if (ni == NULL) return LNV_ERR_OUT_OF_MEMORY;
        if (builder->items != NULL) {
            memcpy(ni, builder->items, (size_t)builder->count * sizeof(PakBuildItem_));
            lnv_free(builder->alloc, builder->items, (size_t)builder->cap * sizeof(PakBuildItem_), LNV_ALIGNOF(PakBuildItem_));
        }
        builder->items = ni;
        builder->cap = new_cap;
    }

    if (builder->case_cap == 0u || (builder->count + 1u) * 2u > builder->case_cap) {
        uint32_t new_cc = builder->case_cap == 0u ? 32u : builder->case_cap * 2u;
        r = pak_builder_rehash_case_(builder, new_cc);
        if (r != LNV_OK) return r;
    }

    path_copy = (char *)lnv_alloc(builder->alloc, plen + 1u, 1u);
    if (path_copy == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memcpy(path_copy, canonical_path, plen + 1u);

    if (size > 0u) {
        data_copy = (uint8_t *)lnv_alloc(builder->alloc, size, 1u);
        if (data_copy == NULL) {
            lnv_free(builder->alloc, path_copy, plen + 1u, 1u);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memcpy(data_copy, data, size);
    }

    {
        uint32_t idx = builder->count++;
        PakBuildItem_ *it = &builder->items[idx];
        uint32_t mask = builder->case_cap - 1u;
        uint32_t pos = (uint32_t)(lhash & (uint64_t)mask);

        it->path = path_copy;
        it->path_len = (uint32_t)plen;
        it->path_hash = pak_fnv1a64_(canonical_path, plen);
        it->lower_hash = lhash;
        it->data = data_copy;
        it->size = size;
        it->data_crc32c = size > 0u ? lnv_crc32c(data_copy, size) : 0u;
        it->asset_kind = asset_kind;

        while (builder->case_slots[pos] != 0u) pos = (pos + 1u) & mask;
        builder->case_slots[pos] = idx + 1u;
    }
    return LNV_OK;
}

static bool pak_build_item_less_(const PakBuildItem_ *items, uint32_t a, uint32_t b)
{
    if (items[a].path_hash != items[b].path_hash) {
        return items[a].path_hash < items[b].path_hash;
    }
    return strcmp(items[a].path, items[b].path) < 0;
}

static void pak_sift_down_order_(const PakBuildItem_ *items, uint32_t *order, size_t start, size_t end)
{
    size_t root = start;
    while (root * 2u + 1u < end) {
        size_t child = root * 2u + 1u;
        size_t swap_idx = root;
        if (pak_build_item_less_(items, order[swap_idx], order[child])) swap_idx = child;
        if (child + 1u < end && pak_build_item_less_(items, order[swap_idx], order[child + 1u])) {
            swap_idx = child + 1u;
        }
        if (swap_idx == root) return;
        {
            uint32_t tmp = order[root];
            order[root] = order[swap_idx];
            order[swap_idx] = tmp;
        }
        root = swap_idx;
    }
}

static void pak_sort_order_(const PakBuildItem_ *items, uint32_t *order, size_t n)
{
    size_t i;
    if (n < 2u) return;
    for (i = n / 2u; i > 0u; --i) {
        pak_sift_down_order_(items, order, i - 1u, n);
    }
    for (i = n - 1u; i > 0u; --i) {
        uint32_t tmp = order[0];
        order[0] = order[i];
        order[i] = tmp;
        pak_sift_down_order_(items, order, 0u, i);
    }
}

typedef struct PakBuildLayout_ {
    uint32_t *order;
    uint64_t *data_offsets;
    uint32_t *path_offsets;
    uint64_t  toc_offset;
    uint64_t  path_pool_offset;
    uint64_t  path_pool_size;
    uint64_t  toc_size;
    uint64_t  total_size;
} PakBuildLayout_;

static void pak_layout_free_(const LnvAllocator *alloc, uint32_t count, PakBuildLayout_ *L)
{
    if (L->order != NULL) {
        lnv_free(alloc, L->order, (size_t)count * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    if (L->data_offsets != NULL) {
        lnv_free(alloc, L->data_offsets, (size_t)count * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    }
    if (L->path_offsets != NULL) {
        lnv_free(alloc, L->path_offsets, (size_t)count * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    memset(L, 0, sizeof(*L));
}

static LnvResult pak_compute_layout_(const LnvPakBuilder *b, uint64_t max_total_bytes, PakBuildLayout_ *L)
{
    uint32_t i;
    uint64_t cur = PAK_HEADER_SIZE_;
    uint64_t pp = 0u;
    uint64_t toc_table_bytes;

    memset(L, 0, sizeof(*L));
    if (b->count > 0u) {
        L->order = (uint32_t *)lnv_alloc_array(b->alloc, b->count, sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
        L->data_offsets = (uint64_t *)lnv_alloc_array(b->alloc, b->count, sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
        L->path_offsets = (uint32_t *)lnv_alloc_array(b->alloc, b->count, sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
        if (L->order == NULL || L->data_offsets == NULL || L->path_offsets == NULL) {
            pak_layout_free_(b->alloc, b->count, L);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        for (i = 0u; i < b->count; ++i) L->order[i] = i;
        pak_sort_order_(b->items, L->order, b->count);

        for (i = 0u; i < b->count; ++i) {
            const PakBuildItem_ *it = &b->items[L->order[i]];
            uint64_t padded, next_cur;
            L->data_offsets[i] = cur;
            if (lnv_add_overflow_u64((uint64_t)it->size, 7u, &padded)) {
                pak_layout_free_(b->alloc, b->count, L);
                return LNV_ERR_LIMIT_EXCEEDED;
            }
            padded &= ~UINT64_C(7);
            if (lnv_add_overflow_u64(cur, padded, &next_cur) || next_cur > max_total_bytes) {
                pak_layout_free_(b->alloc, b->count, L);
                return LNV_ERR_LIMIT_EXCEEDED;
            }
            cur = next_cur;

            if (pp > UINT32_MAX) {
                pak_layout_free_(b->alloc, b->count, L);
                return LNV_ERR_LIMIT_EXCEEDED;
            }
            L->path_offsets[i] = (uint32_t)pp;
            if (lnv_add_overflow_u64(pp, (uint64_t)it->path_len + 1u, &pp) ||
                pp > LNV_PAK_MAX_PATH_POOL_BYTES) {
                pak_layout_free_(b->alloc, b->count, L);
                return LNV_ERR_LIMIT_EXCEEDED;
            }
        }
    }

    L->toc_offset = cur;
    if (lnv_mul_overflow_u64((uint64_t)b->count, PAK_TOC_ENTRY_SIZE_, &toc_table_bytes)) {
        pak_layout_free_(b->alloc, b->count, L);
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    if (lnv_add_overflow_u64(L->toc_offset, toc_table_bytes, &L->path_pool_offset)) {
        pak_layout_free_(b->alloc, b->count, L);
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    L->path_pool_size = pp;
    if (lnv_add_overflow_u64(toc_table_bytes, pp, &L->toc_size) || L->toc_size > LNV_PAK_MAX_TOC_BYTES) {
        pak_layout_free_(b->alloc, b->count, L);
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    if (lnv_add_overflow_u64(L->toc_offset, L->toc_size, &L->total_size) || L->total_size > max_total_bytes) {
        pak_layout_free_(b->alloc, b->count, L);
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    return LNV_OK;
}

static void pak_encode_header_(uint8_t hdr[PAK_HEADER_SIZE_], uint32_t entry_count, uint32_t toc_crc32c,
                               const PakBuildLayout_ *L)
{
    memset(hdr, 0, PAK_HEADER_SIZE_);
    hdr[0] = 'L';
    hdr[1] = 'N';
    hdr[2] = 'V';
    hdr[3] = 'P';
    pak_wr_u16_(hdr + 4, PAK_FORMAT_VERSION_);
    pak_wr_u16_(hdr + 6, 0u);
    pak_wr_u32_(hdr + 8, entry_count);
    pak_wr_u32_(hdr + 12, toc_crc32c);
    pak_wr_u64_(hdr + 16, L->total_size);
    pak_wr_u64_(hdr + 24, L->toc_offset);
    pak_wr_u64_(hdr + 32, L->toc_size);
    pak_wr_u64_(hdr + 40, L->path_pool_offset);
    pak_wr_u64_(hdr + 48, L->path_pool_size);
    pak_wr_u32_(hdr + 56, 0u);
    pak_wr_u32_(hdr + 60, 0u);
    pak_wr_u32_(hdr + 56, pak_header_crc_(hdr));
}

static void pak_encode_toc_entry_(uint8_t rec[PAK_TOC_ENTRY_SIZE_], const PakBuildItem_ *it,
                                  uint32_t path_off, uint64_t data_offset)
{
    memset(rec, 0, PAK_TOC_ENTRY_SIZE_);
    pak_wr_u64_(rec + 0, it->path_hash);
    pak_wr_u32_(rec + 8, path_off);
    pak_wr_u32_(rec + 12, it->path_len);
    pak_wr_u64_(rec + 16, data_offset);
    pak_wr_u64_(rec + 24, (uint64_t)it->size);
    pak_wr_u64_(rec + 32, (uint64_t)it->size);
    pak_wr_u32_(rec + 40, it->data_crc32c);
    rec[44] = 0u; /* compression = NONE */
    rec[45] = it->asset_kind;
    pak_wr_u16_(rec + 46, 0u);
}

LnvResult lnv_pak_builder_write_memory(LnvPakBuilder *builder, const LnvAllocator *allocator,
                                       uint8_t **out_data, size_t *out_size)
{
    const LnvAllocator *out_alloc;
    PakBuildLayout_ L;
    uint8_t *buf;
    uint32_t i, toc_crc = 0u;
    LnvResult r;

    if (out_data != NULL) *out_data = NULL;
    if (out_size != NULL) *out_size = 0u;
    if (builder == NULL || out_data == NULL || out_size == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (allocator != NULL
        && (allocator->size < LNV_ALLOCATOR_SIZE_1_0 || allocator->alloc == NULL || allocator->free == NULL)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    out_alloc = allocator != NULL ? allocator : lnv_default_allocator();
    r = pak_compute_layout_(builder, LNV_PAK_MAX_MEMORY_BYTES, &L);
    if (r != LNV_OK) return r;
    if (!pak_u64_fits_size_(L.total_size)) {
        pak_layout_free_(builder->alloc, builder->count, &L);
        return LNV_ERR_LIMIT_EXCEEDED;
    }

    buf = (uint8_t *)lnv_alloc(out_alloc, (size_t)L.total_size, 1u);
    if (buf == NULL) {
        pak_layout_free_(builder->alloc, builder->count, &L);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(buf, 0, (size_t)L.total_size);

    /* Copy payloads */
    for (i = 0u; i < builder->count; ++i) {
        const PakBuildItem_ *it = &builder->items[L.order[i]];
        if (it->size > 0u) {
            memcpy(buf + (size_t)L.data_offsets[i], it->data, it->size);
        }
    }

    /* Encode TOC entries and path pool */
    for (i = 0u; i < builder->count; ++i) {
        const PakBuildItem_ *it = &builder->items[L.order[i]];
        uint8_t *rec = buf + (size_t)L.toc_offset + (size_t)i * PAK_TOC_ENTRY_SIZE_;
        pak_encode_toc_entry_(rec, it, L.path_offsets[i], L.data_offsets[i]);
        memcpy(buf + (size_t)L.path_pool_offset + (size_t)L.path_offsets[i], it->path, (size_t)it->path_len + 1u);
    }

    if (L.toc_size > 0u) {
        toc_crc = lnv_crc32c(buf + (size_t)L.toc_offset, (size_t)L.toc_size);
    }
    pak_encode_header_(buf, builder->count, toc_crc, &L);

    *out_data = buf;
    *out_size = (size_t)L.total_size;
    pak_layout_free_(builder->alloc, builder->count, &L);
    return LNV_OK;
}

/* ---- Native OS streaming writer for lnv_pak_builder_write_file -------------------------- */

#if defined(LNV_PLATFORM_WINDOWS)

static LnvResult pak_os_win_err_(DWORD e)
{
    switch (e) {
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION: return LNV_ERR_ACCESS_DENIED;
    case ERROR_PATH_NOT_FOUND:
    case ERROR_FILE_NOT_FOUND:
    case ERROR_INVALID_NAME: return LNV_ERR_NOT_FOUND;
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_OUTOFMEMORY: return LNV_ERR_OUT_OF_MEMORY;
    default: return LNV_ERR_IO;
    }
}

static LnvResult pak_os_write_all_(HANDLE h, const void *src, size_t len)
{
    size_t total = 0u;
    const uint8_t *p = (const uint8_t *)src;
    while (total < len) {
        DWORD chunk = (DWORD)((len - total) > 0x40000000u ? 0x40000000u : (len - total));
        DWORD wrote = 0u;
        if (!WriteFile(h, p + total, chunk, &wrote, NULL) || wrote == 0u) {
            return pak_os_win_err_(GetLastError());
        }
        total += (size_t)wrote;
    }
    return LNV_OK;
}

LnvResult lnv_pak_builder_write_file(LnvPakBuilder *builder, const char *native_path)
{
    WCHAR wide_stack[512];
    WCHAR *wide = wide_stack;
    size_t path_len, wlen = 0u;
    HANDLE h = INVALID_HANDLE_VALUE;
    PakBuildLayout_ L;
    uint8_t hdr[PAK_HEADER_SIZE_];
    static const uint8_t pad_zeros[8] = {0u};
    uint32_t i, toc_crc = 0u;
    LARGE_INTEGER zero_pos;
    LnvResult r;

    if (builder == NULL || native_path == NULL) return LNV_ERR_INVALID_ARGUMENT;
    path_len = strlen(native_path);
    if (path_len == 0u) return LNV_ERR_INVALID_ARGUMENT;

    r = lnv_utf8_to_utf16(native_path, path_len, NULL, 0u, &wlen);
    if (r != LNV_OK) return LNV_ERR_INVALID_ARGUMENT;
    if (wlen >= 32767u) return LNV_ERR_LIMIT_EXCEEDED;
    if (wlen + 1u > LNV_ARRAY_COUNT(wide_stack)) {
        wide = (WCHAR *)lnv_alloc_array(builder->alloc, wlen + 1u, sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
        if (wide == NULL) return LNV_ERR_OUT_OF_MEMORY;
    }
    (void)lnv_utf8_to_utf16(native_path, path_len, (uint16_t *)wide, wlen, &wlen);
    wide[wlen] = 0;

    r = pak_compute_layout_(builder, LNV_PAK_MAX_FILE_BYTES, &L);
    if (r != LNV_OK) {
        if (wide != wide_stack) lnv_free(builder->alloc, wide, (wlen + 1u) * sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
        return r;
    }

    h = CreateFileW(wide, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        r = pak_os_win_err_(GetLastError());
        goto cleanup;
    }

    /* Placeholder header */
    memset(hdr, 0, sizeof(hdr));
    r = pak_os_write_all_(h, hdr, sizeof(hdr));
    if (r != LNV_OK) goto cleanup;

    /* Entry payloads with 8-byte zero padding */
    for (i = 0u; i < builder->count; ++i) {
        const PakBuildItem_ *it = &builder->items[L.order[i]];
        size_t pad = (8u - (it->size & 7u)) & 7u;
        if (it->size > 0u) {
            r = pak_os_write_all_(h, it->data, it->size);
            if (r != LNV_OK) goto cleanup;
        }
        if (pad > 0u) {
            r = pak_os_write_all_(h, pad_zeros, pad);
            if (r != LNV_OK) goto cleanup;
        }
    }

    /* TOC table + streaming toc_crc32c */
    for (i = 0u; i < builder->count; ++i) {
        const PakBuildItem_ *it = &builder->items[L.order[i]];
        uint8_t rec[PAK_TOC_ENTRY_SIZE_];
        pak_encode_toc_entry_(rec, it, L.path_offsets[i], L.data_offsets[i]);
        toc_crc = lnv_crc32c_update(toc_crc, rec, sizeof(rec));
        r = pak_os_write_all_(h, rec, sizeof(rec));
        if (r != LNV_OK) goto cleanup;
    }

    /* Path pool + streaming toc_crc32c */
    for (i = 0u; i < builder->count; ++i) {
        const PakBuildItem_ *it = &builder->items[L.order[i]];
        size_t plen1 = (size_t)it->path_len + 1u;
        toc_crc = lnv_crc32c_update(toc_crc, it->path, plen1);
        r = pak_os_write_all_(h, it->path, plen1);
        if (r != LNV_OK) goto cleanup;
    }

    /* Finalize header at offset 0 */
    zero_pos.QuadPart = 0;
    if (!SetFilePointerEx(h, zero_pos, NULL, FILE_BEGIN)) {
        r = pak_os_win_err_(GetLastError());
        goto cleanup;
    }
    pak_encode_header_(hdr, builder->count, toc_crc, &L);
    r = pak_os_write_all_(h, hdr, sizeof(hdr));

cleanup:
    if (h != INVALID_HANDLE_VALUE) {
        (void)CloseHandle(h);
        if (r != LNV_OK) (void)DeleteFileW(wide);
    }
    if (wide != wide_stack) {
        lnv_free(builder->alloc, wide, (wlen + 1u) * sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
    }
    pak_layout_free_(builder->alloc, builder->count, &L);
    return r;
}

#else

static LnvResult pak_os_errno_(int e)
{
    switch (e) {
    case ENOENT:
    case ENOTDIR: return LNV_ERR_NOT_FOUND;
    case EACCES:
    case EPERM: return LNV_ERR_ACCESS_DENIED;
    case ENOMEM: return LNV_ERR_OUT_OF_MEMORY;
    case ENAMETOOLONG: return LNV_ERR_LIMIT_EXCEEDED;
    default: return LNV_ERR_IO;
    }
}

static LnvResult pak_os_write_all_(int fd, const void *src, size_t len)
{
    size_t total = 0u;
    const uint8_t *p = (const uint8_t *)src;
    while (total < len) {
        size_t chunk = (len - total) > 0x40000000u ? 0x40000000u : (len - total);
        ssize_t wrote = write(fd, p + total, chunk);
        if (wrote < 0) {
            if (errno == EINTR) continue;
            return pak_os_errno_(errno);
        }
        if (wrote == 0) return LNV_ERR_IO;
        total += (size_t)wrote;
    }
    return LNV_OK;
}

LnvResult lnv_pak_builder_write_file(LnvPakBuilder *builder, const char *native_path)
{
    int fd = -1;
    PakBuildLayout_ L;
    uint8_t hdr[PAK_HEADER_SIZE_];
    static const uint8_t pad_zeros[8] = {0u};
    uint32_t i, toc_crc = 0u;
    LnvResult r;

    if (builder == NULL || native_path == NULL || native_path[0] == '\0') {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    r = pak_compute_layout_(builder, LNV_PAK_MAX_FILE_BYTES, &L);
    if (r != LNV_OK) return r;

    do {
        fd = open(native_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        r = pak_os_errno_(errno);
        pak_layout_free_(builder->alloc, builder->count, &L);
        return r;
    }

    memset(hdr, 0, sizeof(hdr));
    r = pak_os_write_all_(fd, hdr, sizeof(hdr));
    if (r != LNV_OK) goto cleanup;

    for (i = 0u; i < builder->count; ++i) {
        const PakBuildItem_ *it = &builder->items[L.order[i]];
        size_t pad = (8u - (it->size & 7u)) & 7u;
        if (it->size > 0u) {
            r = pak_os_write_all_(fd, it->data, it->size);
            if (r != LNV_OK) goto cleanup;
        }
        if (pad > 0u) {
            r = pak_os_write_all_(fd, pad_zeros, pad);
            if (r != LNV_OK) goto cleanup;
        }
    }

    for (i = 0u; i < builder->count; ++i) {
        const PakBuildItem_ *it = &builder->items[L.order[i]];
        uint8_t rec[PAK_TOC_ENTRY_SIZE_];
        pak_encode_toc_entry_(rec, it, L.path_offsets[i], L.data_offsets[i]);
        toc_crc = lnv_crc32c_update(toc_crc, rec, sizeof(rec));
        r = pak_os_write_all_(fd, rec, sizeof(rec));
        if (r != LNV_OK) goto cleanup;
    }

    for (i = 0u; i < builder->count; ++i) {
        const PakBuildItem_ *it = &builder->items[L.order[i]];
        size_t plen1 = (size_t)it->path_len + 1u;
        toc_crc = lnv_crc32c_update(toc_crc, it->path, plen1);
        r = pak_os_write_all_(fd, it->path, plen1);
        if (r != LNV_OK) goto cleanup;
    }

    if (lseek(fd, 0, SEEK_SET) == (off_t)-1) {
        r = pak_os_errno_(errno);
        goto cleanup;
    }
    pak_encode_header_(hdr, builder->count, toc_crc, &L);
    r = pak_os_write_all_(fd, hdr, sizeof(hdr));

cleanup:
    if (fd >= 0) {
        (void)close(fd);
        if (r != LNV_OK) (void)unlink(native_path);
    }
    pak_layout_free_(builder->alloc, builder->count, &L);
    return r;
}

#endif
