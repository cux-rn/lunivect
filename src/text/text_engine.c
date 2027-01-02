/*
 * Lunivect Text - engine, font blobs, SFNT metadata/metrics and font collections (RFC-0008).
 * SPDX-License-Identifier: MIT
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1 /* O_CLOEXEC */
#endif
#include "text_internal.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include <SheenBidi/SheenBidi.h>

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#else
#  include <errno.h>
#  include <fcntl.h>
#  include <sys/mman.h>
#  include <sys/stat.h>
#  include <unistd.h>
#  if defined(__APPLE__)
#    include <TargetConditionals.h>
#  endif
#endif

/* ---- Common helpers -------------------------------------------------------------------------- */

void *lnv_text_alloc_zero_(const LnvAllocator *alloc, size_t size, size_t align)
{
    void *p = lnv_alloc(alloc, size, align);
    if (p != NULL && size > 0u) memset(p, 0, size);
    return p;
}

LnvResult lnv_text_fail_(LnvTextEngine *e, LnvResult err, const char *fmt, ...)
{
    char buf[512];
    va_list args;
    if (e == NULL || e->ctx == NULL) return err;
    va_start(args, fmt);
    (void)vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    return lnv_context_fail(e->ctx, err, "%s", buf);
}

static uint16_t read_u16_be(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static int16_t read_i16_be(const uint8_t *p)
{
    return (int16_t)read_u16_be(p);
}

static uint32_t read_u32_be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* ---- Refcounted font byte blobs -------------------------------------------------------------- */

static LnvResult text_blob_create_common(const LnvAllocator *alloc, const uint8_t *data, size_t size,
                                         size_t alloc_size, size_t alloc_align, bool owned, uint64_t content_hash,
                                         LnvTextBlob_ **out_blob)
{
    LnvTextBlob_ *b;
    hb_blob_t *hb;

    *out_blob = NULL;
    if (data == NULL || size == 0u) return LNV_ERR_INVALID_ARGUMENT;
    if (size > LNV_TEXT_MAX_FONT_BYTES) return LNV_ERR_LIMIT_EXCEEDED;

    b = (LnvTextBlob_ *)lnv_text_alloc_zero_(alloc, sizeof(LnvTextBlob_), LNV_TEXT_ALIGNOF(LnvTextBlob_));
    if (b == NULL) return LNV_ERR_OUT_OF_MEMORY;

    hb = hb_blob_create((const char *)data, (unsigned int)size, HB_MEMORY_MODE_READONLY, NULL, NULL);
    if (hb == NULL || hb == hb_blob_get_empty()) {
        if (hb != NULL) hb_blob_destroy(hb);
        lnv_free(alloc, b, sizeof(LnvTextBlob_), LNV_TEXT_ALIGNOF(LnvTextBlob_));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    hb_blob_make_immutable(hb);

    b->alloc = alloc;
    b->data = data;
    b->size = size;
    b->alloc_size = alloc_size;
    b->alloc_align = alloc_align;
    b->owned = owned;
    b->content_hash = content_hash != 0u ? content_hash : lnv_hash_bytes(data, size, 0x54455854424C4F42ull);
    lnv_atomic_store_u32(&b->refs, 1u, LNV_ORDER_RELAXED);
    b->hb_blob = hb;

    *out_blob = b;
    return LNV_OK;
}

LnvResult lnv_text_blob_create_owned_(const LnvAllocator *alloc, uint8_t *data, size_t size, LnvTextBlob_ **out_blob)
{
    LnvResult r = text_blob_create_common(alloc, data, size, size, 16u, true, 0u, out_blob);
    if (r != LNV_OK && data != NULL && size > 0u) {
        lnv_free(alloc, data, size, 16u);
    }
    return r;
}

LnvResult lnv_text_blob_create_borrowed_(const LnvAllocator *alloc, const void *data, size_t size,
                                         LnvTextBlob_ **out_blob)
{
    return text_blob_create_common(alloc, (const uint8_t *)data, size, 0u, 0u, false, 0u, out_blob);
}

LnvResult lnv_text_blob_from_file_(const LnvAllocator *alloc, const char *path, LnvTextBlob_ **out_blob)
{
    void *buf = NULL;
    size_t sz = 0u;
    LnvResult r;

    *out_blob = NULL;
    if (path == NULL || path[0] == '\0') return LNV_ERR_INVALID_ARGUMENT;

    r = lnv_fs_read_all(lnv_native_file_system(), path, alloc, LNV_TEXT_MAX_FONT_BYTES, &buf, &sz);
    if (r == LNV_ERR_NOT_FOUND || r == LNV_ERR_ACCESS_DENIED) return LNV_ERR_IO;
    if (r != LNV_OK) return r;
    if (sz == 0u) {
        if (buf != NULL) lnv_free(alloc, buf, 1u, 1u);
        return LNV_ERR_INVALID_DATA;
    }
    r = text_blob_create_common(alloc, (const uint8_t *)buf, sz, sz + 1u, 1u, true, 0u, out_blob);
    if (r != LNV_OK) {
        lnv_free(alloc, buf, sz + 1u, 1u);
    }
    return r;
}

static LnvAtomicU64 g_lnv_text_mapped_;

uint64_t lnv_text_mapped_bytes_(void) { return lnv_atomic_load_u64(&g_lnv_text_mapped_, LNV_ORDER_RELAXED); }

#if defined(_WIN32)
LnvResult lnv_text_blob_map_file_w_(const LnvAllocator *alloc, const wchar_t *wpath, LnvTextBlob_ **out_blob)
{
    HANDLE h, hm;
    LARGE_INTEGER fsize;
    void *data;
    size_t sz, head;
    LnvResult r;

    *out_blob = NULL;
    if (wpath == NULL || wpath[0] == L'\0') return LNV_ERR_INVALID_ARGUMENT;
    h = CreateFileW(wpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return LNV_ERR_IO;
    if (!GetFileSizeEx(h, &fsize) || fsize.QuadPart <= 0) {
        CloseHandle(h);
        return LNV_ERR_IO;
    }
    if ((uint64_t)fsize.QuadPart > LNV_TEXT_MAX_FONT_BYTES) {
        CloseHandle(h);
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    sz = (size_t)fsize.QuadPart;
    hm = CreateFileMappingW(h, NULL, PAGE_READONLY, 0u, 0u, NULL);
    CloseHandle(h);
    if (hm == NULL) return LNV_ERR_IO;
    data = MapViewOfFile(hm, FILE_MAP_READ, 0u, 0u, 0u);
    CloseHandle(hm);
    if (data == NULL) return LNV_ERR_IO;
    /* Hash only the leading table directory / checksums so large CJK TTCs do not fault every page at open. */
    head = sz < 65536u ? sz : 65536u;
    r = text_blob_create_common(alloc, (const uint8_t *)data, sz, 0u, 0u, true,
                                lnv_hash_bytes(data, head, (uint64_t)sz) | 1u, out_blob);
    if (r != LNV_OK) {
        (void)UnmapViewOfFile(data);
        return r;
    }
    (*out_blob)->mapped = true;
    (void)lnv_atomic_fetch_add_u64(&g_lnv_text_mapped_, (uint64_t)sz, LNV_ORDER_RELAXED);
    return LNV_OK;
}
#else
static bool text_file_can_mmap_(const char *path, const struct stat *st)
{
    if (!S_ISREG(st->st_mode)) return false;
#if defined(__APPLE__) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE
    LNV_UNUSED(path);
    return true;
#else
    if (geteuid() == 0) {
#if defined(__APPLE__)
        if (strncmp(path, "/System/", 8u) == 0) return true;
#endif
        return (st->st_mode & 0222u) == 0u;
    }
    if (st->st_uid == geteuid()) return false;
    if (access(path, W_OK) == 0) return false;
    return errno == EACCES || errno == EROFS;
#endif
}

LnvResult lnv_text_blob_map_or_read_file_(const LnvAllocator *alloc, const char *path, LnvTextBlob_ **out_blob)
{
    struct stat st;
    void *data;
    size_t head;
    LnvResult r;
    int fd;

    *out_blob = NULL;
    if (path == NULL || path[0] == '\0') return LNV_ERR_INVALID_ARGUMENT;
#ifdef O_CLOEXEC
    fd = open(path, O_RDONLY | O_CLOEXEC);
#else
    fd = open(path, O_RDONLY);
    if (fd >= 0) (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
#endif
    if (fd < 0) return LNV_ERR_IO;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) {
        (void)close(fd);
        return lnv_text_blob_from_file_(alloc, path, out_blob);
    }
    if ((uint64_t)st.st_size > LNV_TEXT_MAX_FONT_BYTES) {
        (void)close(fd);
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    if (!text_file_can_mmap_(path, &st)) {
        (void)close(fd);
        return lnv_text_blob_from_file_(alloc, path, out_blob);
    }
    data = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    (void)close(fd);
    if (data == MAP_FAILED) {
        /* Mapping failed: fall back to reading the file into memory without error (KI-2113). */
        return lnv_text_blob_from_file_(alloc, path, out_blob);
    }
    /* Hash only the leading table directory / checksums so large TTCs do not fault every page at open. */
    head = (size_t)st.st_size < 65536u ? (size_t)st.st_size : 65536u;
    r = text_blob_create_common(alloc, (const uint8_t *)data, (size_t)st.st_size, 0u, 0u, true,
                                lnv_hash_bytes(data, head, (uint64_t)st.st_size) | 1u, out_blob);
    if (r != LNV_OK) {
        (void)munmap(data, (size_t)st.st_size);
        return r;
    }
    (*out_blob)->mapped = true;
    (void)lnv_atomic_fetch_add_u64(&g_lnv_text_mapped_, (uint64_t)st.st_size, LNV_ORDER_RELAXED);
    return LNV_OK;
}
#endif

void lnv_text_blob_retain_(LnvTextBlob_ *blob)
{
    if (blob != NULL) {
        (void)lnv_atomic_fetch_add_u32(&blob->refs, 1u, LNV_ORDER_RELAXED);
    }
}

void lnv_text_blob_release_(LnvTextBlob_ *blob)
{
    const LnvAllocator *alloc;
    if (blob == NULL) return;
    if (lnv_atomic_fetch_sub_u32(&blob->refs, 1u, LNV_ORDER_ACQ_REL) > 1u) return;

    alloc = blob->alloc;
    if (blob->hb_blob != NULL) hb_blob_destroy(blob->hb_blob);
    if (blob->mapped) {
#if defined(_WIN32)
        (void)UnmapViewOfFile((LPCVOID)blob->data);
#else
        (void)munmap((void *)(uintptr_t)blob->data, blob->size);
#endif
        (void)lnv_atomic_fetch_sub_u64(&g_lnv_text_mapped_, (uint64_t)blob->size, LNV_ORDER_RELAXED);
    }
    if (blob->owned && blob->data != NULL && blob->alloc_size > 0u) {
        lnv_free(alloc, (void *)(uintptr_t)blob->data, blob->alloc_size, blob->alloc_align);
    }
    lnv_free(alloc, blob, sizeof(LnvTextBlob_), LNV_TEXT_ALIGNOF(LnvTextBlob_));
}

/* ---- Font files that nobody uses any more (KI-2113) ------------------------------------------ */

uint32_t lnv_text_trim_files_(LnvTextEngine *engine, LnvTextCachedFile_ *files, uint32_t count)
{
    bool owner = lnv_thread_current_id() == engine->owner_thread;
    uint32_t i = 0u;
    while (i < count) {
        /* A file whose references are all in caches cannot get another one: that would come from here, under the lock. */
        uint32_t cached = 1u + (owner ? lnv_text_raster_uses_(engine, files[i].blob) : 0u);
        if (lnv_atomic_load_u32(&files[i].blob->refs, LNV_ORDER_ACQUIRE) == cached) {
            lnv_text_blob_release_(files[i].blob);
            files[i] = files[--count];
        } else {
            ++i;
        }
    }
    return count;
}

void lnv_text_drop_unused_files_(LnvTextEngine *engine)
{
    if (engine->plat != NULL) lnv_text_plat_trim_files_(engine->plat, engine);
    if (engine->ft_lib != NULL && lnv_thread_current_id() == engine->owner_thread) lnv_text_raster_drop_unused_(engine);
}

/* ---- Thread-safe SFNT table parsing (name, OS/2, hhea, post) --------------------------------- */

static float os2_width_class_to_percent(uint16_t width_class)
{
    static const float table[10] = {
        100.0f, 50.0f, 62.5f, 75.0f, 87.5f, 100.0f, 112.5f, 125.0f, 150.0f, 200.0f
    };
    return (width_class >= 1u && width_class <= 9u) ? table[width_class] : 100.0f;
}

bool lnv_text_sfnt_extract_name_id_(const uint8_t *tbl, uint32_t tbl_len, uint16_t want_id,
                                    char *out_utf8, size_t out_cap)
{
    uint16_t count, str_off, i;
    int best_score = -1;
    uint16_t best_plat = 0u, best_off = 0u, best_len = 0u;

    if (tbl == NULL || tbl_len < 6u || out_cap < 2u) return false;
    count = read_u16_be(tbl + 2u);
    str_off = read_u16_be(tbl + 4u);
    if ((uint32_t)str_off > tbl_len) return false;
    if (6u + (uint32_t)count * 12u > tbl_len) return false;

    for (i = 0u; i < count; ++i) {
        const uint8_t *rec = tbl + 6u + (uint32_t)i * 12u;
        uint16_t plat = read_u16_be(rec + 0u);
        uint16_t enc = read_u16_be(rec + 2u);
        uint16_t lang = read_u16_be(rec + 4u);
        uint16_t nid = read_u16_be(rec + 6u);
        uint16_t slen = read_u16_be(rec + 8u);
        uint16_t soff = read_u16_be(rec + 10u);
        int score = -1;

        if (nid != want_id || slen == 0u) continue;
        if ((uint32_t)str_off + (uint32_t)soff + (uint32_t)slen > tbl_len) continue;

        if (plat == 3u && (enc == 1u || enc == 10u)) {
            score = (lang == 0x0409u) ? 100 : 80;
        } else if (plat == 0u) {
            score = 70;
        } else if (plat == 1u && enc == 0u) {
            score = (lang == 0u) ? 50 : 30;
        }
        if (score > best_score) {
            best_score = score;
            best_plat = plat;
            best_off = soff;
            best_len = slen;
        }
    }

    if (best_score < 0) return false;

    {
        const uint8_t *src = tbl + (uint32_t)str_off + (uint32_t)best_off;
        size_t out_pos = 0u;
        if (best_plat == 1u) {
            /* MacRoman ASCII subset (sufficient for family names). */
            uint16_t k;
            for (k = 0u; k < best_len && out_pos + 1u < out_cap; ++k) {
                uint8_t ch = src[k];
                out_utf8[out_pos++] = (ch >= 0x20u && ch < 0x7Fu) ? (char)ch : '?';
            }
            out_utf8[out_pos] = '\0';
            return out_pos > 0u;
        } else {
            (void)lnv_text_utf16be_to_utf8_(src, (uint32_t)best_len, out_utf8, out_cap);
            return out_utf8[0] != '\0';
        }
    }
}

bool lnv_text_utf16be_to_utf8_(const uint8_t *src, uint32_t len, char *out_utf8, size_t out_cap)
{
    uint32_t k = 0u;
    size_t out_pos = 0u;
    bool all = true;
    while (k + 1u < len) {
        uint32_t cp = read_u16_be(src + k);
        char enc_buf[4];
        size_t n;
        k += 2u;
        if (cp >= 0xD800u && cp <= 0xDBFFu && k + 1u < len) {
            uint32_t lo = read_u16_be(src + k);
            if (lo >= 0xDC00u && lo <= 0xDFFFu) {
                cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                k += 2u;
            }
        }
        n = lnv_utf8_encode(cp, enc_buf);
        if (out_pos + n >= out_cap) {
            all = false;
            break;
        }
        memcpy(out_utf8 + out_pos, enc_buf, n);
        out_pos += n;
    }
    out_utf8[out_pos] = '\0';
    return all;
}

#if defined(LNV_TEXT_NATIVE_GLYPHS_)
static bool sfnt_has_table(hb_face_t *hf, hb_tag_t tag)
{
    hb_blob_t *const table = hb_face_reference_table(hf, tag);
    const bool has = hb_blob_get_length(table) > 0u;
    hb_blob_destroy(table);
    return has;
}
#endif

static int text_ascii_icmp_(const char *a, const char *b)
{
    if (a == NULL) a = "";
    if (b == NULL) b = "";
    while (*a != '\0' && *b != '\0') {
        unsigned char ca = (unsigned char)*a++;
        unsigned char cb = (unsigned char)*b++;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb + ('a' - 'A'));
        if (ca != cb) return (int)ca - (int)cb;
    }
    {
        unsigned char ca = (unsigned char)*a;
        unsigned char cb = (unsigned char)*b;
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca + ('a' - 'A'));
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb + ('a' - 'A'));
        return (int)ca - (int)cb;
    }
}

static void sfnt_parse_metadata_and_metrics(LnvFontFace *face, const char *override_family)
{
    hb_face_t *hf = face->hb_face;
    uint16_t upem = (uint16_t)hb_face_get_upem(hf);
    float inv_upem;
    hb_blob_t *b_name, *b_os2, *b_hhea, *b_post, *b_head;
    unsigned int len = 0u;
    const uint8_t *p;
    bool has_typo = false;
    float hhea_asc = 0.0f, hhea_desc = 0.0f, hhea_gap = 0.0f;
    char file_family[128];

    if (upem == 0u) upem = 1000u;
    face->upem = upem;
    inv_upem = 1.0f / (float)upem;

    face->weight = 400u;
    face->style = LNV_FONT_STYLE_NORMAL;
    face->stretch = 100.0f;

    /* Extract the file's own family name (name ID 16, else ID 1) so we know whether the OS split it. */
    file_family[0] = '\0';
    b_name = hb_face_reference_table(hf, HB_TAG('n', 'a', 'm', 'e'));
    p = (const uint8_t *)hb_blob_get_data(b_name, &len);
    if (!lnv_text_sfnt_extract_name_id_(p, len, 16u, file_family, sizeof(file_family))) {
        (void)lnv_text_sfnt_extract_name_id_(p, len, 1u, file_family, sizeof(file_family));
    }
    hb_blob_destroy(b_name);

    /* Family name: override (from OS font enumerator) -> SFNT name ID 16 -> ID 1. */
    if (override_family != NULL && override_family[0] != '\0') {
        (void)snprintf(face->family, sizeof(face->family), "%s", override_family);
        face->fixed_opsz = (file_family[0] != '\0' && text_ascii_icmp_(override_family, file_family) != 0);
    } else {
        (void)snprintf(face->family, sizeof(face->family), "%s", file_family);
        face->fixed_opsz = false;
    }

    /* head: macStyle fallback for bold/italic if OS/2 is absent */
    b_head = hb_face_reference_table(hf, HB_TAG('h', 'e', 'a', 'd'));
    p = (const uint8_t *)hb_blob_get_data(b_head, &len);
    if (p != NULL && len >= 46u) {
        uint16_t mac_style = read_u16_be(p + 44u);
        if ((mac_style & 0x1u) != 0u) face->weight = 700u;
        if ((mac_style & 0x2u) != 0u) face->style = LNV_FONT_STYLE_ITALIC;
    }
    hb_blob_destroy(b_head);

    /* hhea: default vertical metrics */
    b_hhea = hb_face_reference_table(hf, HB_TAG('h', 'h', 'e', 'a'));
    p = (const uint8_t *)hb_blob_get_data(b_hhea, &len);
    if (p != NULL && len >= 10u) {
        int16_t asc = read_i16_be(p + 4u);
        int16_t desc = read_i16_be(p + 6u);
        int16_t gap = read_i16_be(p + 8u);
        hhea_asc = (float)asc * inv_upem;
        hhea_desc = (float)(-desc) * inv_upem; /* positive downward */
        if (hhea_desc < 0.0f) hhea_desc = (float)desc * inv_upem;
        hhea_gap = (float)gap * inv_upem;
        if (hhea_gap < 0.0f) hhea_gap = 0.0f;
    }
    hb_blob_destroy(b_hhea);

    face->unit_metrics.ascent = hhea_asc;
    face->unit_metrics.descent = hhea_desc;
    face->unit_metrics.line_gap = hhea_gap;

    /* OS/2: weight, width, style, strikeout, x-height, cap-height, and USE_TYPO_METRICS (RFC-0008 §4) */
    b_os2 = hb_face_reference_table(hf, HB_TAG('O', 'S', '/', '2'));
    p = (const uint8_t *)hb_blob_get_data(b_os2, &len);
    if (p != NULL && len >= 74u) {
        uint16_t version = read_u16_be(p + 0u);
        uint16_t weight_cls = read_u16_be(p + 4u);
        uint16_t width_cls = read_u16_be(p + 6u);
        int16_t strike_size = read_i16_be(p + 26u);
        int16_t strike_pos = read_i16_be(p + 28u);
        uint16_t fs_sel = read_u16_be(p + 62u);
        int16_t typo_asc = read_i16_be(p + 68u);
        int16_t typo_desc = read_i16_be(p + 70u);
        int16_t typo_gap = read_i16_be(p + 72u);

        if (weight_cls >= 1u && weight_cls <= 1000u) {
            face->weight = weight_cls;
        }
        face->stretch = os2_width_class_to_percent(width_cls);

        if ((fs_sel & 0x0001u) != 0u) {
            face->style = LNV_FONT_STYLE_ITALIC;
        } else if ((fs_sel & 0x0200u) != 0u) {
            face->style = LNV_FONT_STYLE_OBLIQUE;
        } else {
            face->style = LNV_FONT_STYLE_NORMAL;
        }

        /* Bit 7 = USE_TYPO_METRICS (RFC-0008 §4) */
        if ((fs_sel & 0x0080u) != 0u) {
            has_typo = true;
            face->unit_metrics.ascent = (float)typo_asc * inv_upem;
            face->unit_metrics.descent = (float)(-typo_desc) * inv_upem;
            if (face->unit_metrics.descent < 0.0f) face->unit_metrics.descent = (float)typo_desc * inv_upem;
            face->unit_metrics.line_gap = (float)typo_gap * inv_upem;
            if (face->unit_metrics.line_gap < 0.0f) face->unit_metrics.line_gap = 0.0f;
        }

        if (strike_size > 0) {
            face->unit_metrics.strikeout_thickness = (float)strike_size * inv_upem;
            face->unit_metrics.strikeout_position = (float)strike_pos * inv_upem;
        }
        if (version >= 2u && len >= 90u) {
            int16_t sx_height = read_i16_be(p + 86u);
            int16_t s_cap_height = read_i16_be(p + 88u);
            if (sx_height > 0) face->unit_metrics.x_height = (float)sx_height * inv_upem;
            if (s_cap_height > 0) face->unit_metrics.cap_height = (float)s_cap_height * inv_upem;
        }
    }
    hb_blob_destroy(b_os2);
    (void)has_typo;

    /* post: underline position & thickness */
    b_post = hb_face_reference_table(hf, HB_TAG('p', 'o', 's', 't'));
    p = (const uint8_t *)hb_blob_get_data(b_post, &len);
    if (p != NULL && len >= 12u) {
        int16_t u_pos = read_i16_be(p + 8u);
        int16_t u_thick = read_i16_be(p + 10u);
        face->unit_metrics.underline_position = (float)u_pos * inv_upem;
        if (u_thick > 0) face->unit_metrics.underline_thickness = (float)u_thick * inv_upem;
    }
    hb_blob_destroy(b_post);

    /* Reasonable fallbacks for missing optional metrics */
    if (face->unit_metrics.underline_thickness <= 0.0f) {
        face->unit_metrics.underline_thickness = 0.05f;
        face->unit_metrics.underline_position = -0.10f;
    }
    if (face->unit_metrics.strikeout_thickness <= 0.0f) {
        face->unit_metrics.strikeout_thickness = face->unit_metrics.underline_thickness;
        face->unit_metrics.strikeout_position = face->unit_metrics.ascent * 0.35f;
    }
    if (face->unit_metrics.x_height <= 0.0f) {
        face->unit_metrics.x_height = face->unit_metrics.ascent * 0.55f;
    }
    if (face->unit_metrics.cap_height <= 0.0f) {
        face->unit_metrics.cap_height = face->unit_metrics.ascent * 0.75f;
    }

    face->is_variable = hb_ot_var_has_data(hf) != 0;

    /* Detect color glyph tables (RFC-0008 §7): COLR+CPAL, and CBDT/CBLC or sbix PNG strikes. */
    {
        hb_blob_t *b_colr = hb_face_reference_table(hf, HB_TAG('C', 'O', 'L', 'R'));
        hb_blob_t *b_cpal = hb_face_reference_table(hf, HB_TAG('C', 'P', 'A', 'L'));
        unsigned int colr_len = hb_blob_get_length(b_colr);
        unsigned int cpal_len = hb_blob_get_length(b_cpal);
        hb_blob_destroy(b_colr);
        hb_blob_destroy(b_cpal);
        face->has_colr = (colr_len >= 14u && cpal_len >= 12u);
        face->has_bitmap_color = (hb_ot_color_has_png(hf) != 0);
#if defined(LNV_HAS_IMAGE)
        face->has_color = face->has_colr || face->has_bitmap_color;
#else
        face->has_color = face->has_colr;
#endif
    }
#if defined(LNV_TEXT_NATIVE_GLYPHS_)
    face->system_draws = sfnt_has_table(hf, HB_TAG('h', 'v', 'g', 'l')) && !sfnt_has_table(hf, HB_TAG('g', 'l', 'y', 'f')) &&
                         !sfnt_has_table(hf, HB_TAG('C', 'F', 'F', ' ')) && !sfnt_has_table(hf, HB_TAG('C', 'F', 'F', '2'));
#endif
}

static bool sfnt_header_looks_valid(const uint8_t *data, size_t size)
{
    uint32_t tag;
    if (data == NULL || size < 12u) return false;
    tag = read_u32_be(data);
    return tag == 0x00010000u || tag == 0x4F54544Fu /* 'OTTO' */ ||
           tag == 0x74727565u /* 'true' */ || tag == 0x74746366u /* 'ttcf' */;
}

static uint64_t hash_variations(const LnvFontVariation *vars, uint32_t count)
{
    LnvFontVariation sorted[32];
    const LnvFontVariation *src = vars;
    uint64_t h = 0x5641525348415348ull;
    uint32_t i, j;
    if (vars == NULL || count == 0u) return 0u;
    /* Canonicalize axis order so DirectWrite and HarfBuzz axis lists hash identically. */
    if (count <= 32u) {
        for (i = 0u; i < count; ++i) {
            LnvFontVariation v = vars[i];
            if (v.value == 0.0f) v.value = 0.0f;
            j = i;
            while (j > 0u && sorted[j - 1u].tag > v.tag) {
                sorted[j] = sorted[j - 1u];
                --j;
            }
            sorted[j] = v;
        }
        src = sorted;
    }
    for (i = 0u; i < count; ++i) {
        float val = src[i].value == 0.0f ? 0.0f : src[i].value;
        uint32_t bits = 0u;
        memcpy(&bits, &val, sizeof(bits));
        h = lnv_hash_u64(h ^ ((uint64_t)src[i].tag << 32) ^ (uint64_t)bits);
    }
    return h;
}

static uint32_t engine_assign_face_id(LnvTextEngine *e, uint64_t blob_hash, uint32_t face_index, uint64_t var_hash)
{
    uint32_t i, id = 0u;
    lnv_mutex_lock(&e->lock);
    for (i = 0u; i < e->face_id_count; ++i) {
        const LnvTextFaceIdEntry_ *en = &e->face_ids[i];
        if (en->blob_hash == blob_hash && en->face_index == face_index && en->var_hash == var_hash) {
            id = en->face_id;
            lnv_mutex_unlock(&e->lock);
            return id;
        }
    }
    id = lnv_context_next_id(e->ctx);
    if (id == 0u) {
        lnv_mutex_unlock(&e->lock);
        return 0u;
    }
    if (e->face_id_count == e->face_id_cap) {
        uint32_t new_cap = e->face_id_cap == 0u ? 64u : e->face_id_cap * 2u;
        size_t old_bytes = (size_t)e->face_id_cap * sizeof(LnvTextFaceIdEntry_);
        size_t new_bytes = 0u;
        if (!lnv_mul_overflow_size((size_t)new_cap, sizeof(LnvTextFaceIdEntry_), &new_bytes)) {
            LnvTextFaceIdEntry_ *na = (LnvTextFaceIdEntry_ *)lnv_alloc(e->alloc, new_bytes,
                                                                       LNV_TEXT_ALIGNOF(LnvTextFaceIdEntry_));
            if (na != NULL) {
                if (e->face_ids != NULL) {
                    memcpy(na, e->face_ids, old_bytes);
                    lnv_free(e->alloc, e->face_ids, old_bytes, LNV_TEXT_ALIGNOF(LnvTextFaceIdEntry_));
                }
                e->face_ids = na;
                e->face_id_cap = new_cap;
            }
        }
    }
    if (e->face_id_count < e->face_id_cap) {
        LnvTextFaceIdEntry_ *en = &e->face_ids[e->face_id_count++];
        en->blob_hash = blob_hash;
        en->face_index = face_index;
        en->var_hash = var_hash;
        en->face_id = id;
    }
    lnv_mutex_unlock(&e->lock);
    return id;
}

/* ---- LnvFontFace creation & destruction ------------------------------------------------------ */

LnvResult lnv_text_face_create_(LnvTextEngine *engine, LnvTextBlob_ *blob, uint32_t face_index,
                                const char *override_family, const LnvFontVariation *vars, uint32_t var_count,
                                bool validate_with_ft, LnvFontFace **out_face)
{
    LnvFontFace *face;
    hb_face_t *hf = NULL;
    hb_font_t *hfont = NULL;
    hb_blob_t *head_tbl;
    unsigned int head_len = 0u;

    *out_face = NULL;
    if (engine == NULL || blob == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!sfnt_header_looks_valid(blob->data, blob->size)) return LNV_ERR_INVALID_DATA;

    /* Owner-thread eager FreeType validation for untrusted application font sources (RFC-0008 §2). */
    if (validate_with_ft) {
        FT_Face ft_check = NULL;
        FT_Error fterr = FT_New_Memory_Face((FT_Library)engine->ft_lib, (const FT_Byte *)blob->data,
                                            (FT_Long)blob->size, (FT_Long)face_index, &ft_check);
        if (fterr != 0 || ft_check == NULL) return LNV_ERR_INVALID_DATA;
        FT_Done_Face(ft_check);
    }

    hf = hb_face_create(blob->hb_blob, face_index);
    if (hf == NULL || hf == hb_face_get_empty()) {
        if (hf != NULL) hb_face_destroy(hf);
        return LNV_ERR_INVALID_DATA;
    }
    head_tbl = hb_face_reference_table(hf, HB_TAG('h', 'e', 'a', 'd'));
    (void)hb_blob_get_data(head_tbl, &head_len);
    hb_blob_destroy(head_tbl);
    if (head_len < 54u || hb_face_get_glyph_count(hf) == 0u || hb_face_get_upem(hf) == 0u) {
        hb_face_destroy(hf);
        return LNV_ERR_INVALID_DATA;
    }
    hb_face_make_immutable(hf);

    hfont = hb_font_create(hf);
    if (hfont == NULL || hfont == hb_font_get_empty()) {
        if (hfont != NULL) hb_font_destroy(hfont);
        hb_face_destroy(hf);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    hb_ot_font_set_funcs(hfont);

    if (vars != NULL && var_count > 0u) {
        hb_variation_t stack_vars[16];
        hb_variation_t *hv = stack_vars;
        uint32_t i;
        if (var_count > 16u) {
            hv = (hb_variation_t *)lnv_alloc(engine->alloc, (size_t)var_count * sizeof(hb_variation_t),
                                             LNV_TEXT_ALIGNOF(hb_variation_t));
            if (hv == NULL) {
                hb_font_destroy(hfont);
                hb_face_destroy(hf);
                return LNV_ERR_OUT_OF_MEMORY;
            }
        }
        for (i = 0u; i < var_count; ++i) {
            hv[i].tag = (hb_tag_t)vars[i].tag;
            hv[i].value = vars[i].value;
        }
        hb_font_set_variations(hfont, hv, var_count);
        if (hv != stack_vars) {
            lnv_free(engine->alloc, hv, (size_t)var_count * sizeof(hb_variation_t), LNV_TEXT_ALIGNOF(hb_variation_t));
        }
    }
    hb_font_make_immutable(hfont);

    face = (LnvFontFace *)lnv_text_alloc_zero_(engine->alloc, sizeof(LnvFontFace), LNV_TEXT_ALIGNOF(LnvFontFace));
    if (face == NULL) {
        hb_font_destroy(hfont);
        hb_face_destroy(hf);
        return LNV_ERR_OUT_OF_MEMORY;
    }

    if (vars != NULL && var_count > 0u) {
        size_t vbytes = (size_t)var_count * sizeof(LnvFontVariation);
        face->variations = (LnvFontVariation *)lnv_alloc(engine->alloc, vbytes, LNV_TEXT_ALIGNOF(LnvFontVariation));
        if (face->variations == NULL) {
            lnv_free(engine->alloc, face, sizeof(LnvFontFace), LNV_TEXT_ALIGNOF(LnvFontFace));
            hb_font_destroy(hfont);
            hb_face_destroy(hf);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memcpy(face->variations, vars, vbytes);
        face->variation_count = var_count;
    }

    lnv_text_blob_retain_(blob);
    face->owner_engine = engine;
    face->blob = blob;
    face->face_index = face_index;
    face->hb_face = hf;
    face->hb_font = hfont;
    face->variation_hash = hash_variations(vars, var_count);
    sfnt_parse_metadata_and_metrics(face, override_family);

    /* Apply explicit variation axis overrides to face descriptors when variable. */
    if (face->is_variable && vars != NULL && var_count > 0u) {
        uint32_t i;
        for (i = 0u; i < var_count; ++i) {
            if (vars[i].tag == LNV_FONT_TAG('w', 'g', 'h', 't')) {
                float w = vars[i].value;
                if (!(w >= 1.0f)) w = 1.0f; /* also NaN: never convert it to uint16_t */
                if (w > 1000.0f) w = 1000.0f;
                face->weight = (uint16_t)(w + 0.5f);
            } else if (vars[i].tag == LNV_FONT_TAG('w', 'd', 't', 'h')) {
                if (vars[i].value > 0.0f) face->stretch = vars[i].value;
            } else if (vars[i].tag == LNV_FONT_TAG('i', 't', 'a', 'l') && vars[i].value >= 0.5f) {
                face->style = LNV_FONT_STYLE_ITALIC;
            } else if (vars[i].tag == LNV_FONT_TAG('s', 'l', 'n', 't') && fabsf(vars[i].value) >= 1.0f) {
                if (face->style == LNV_FONT_STYLE_NORMAL) face->style = LNV_FONT_STYLE_OBLIQUE;
            }
        }
    }

    face->id = engine_assign_face_id(engine, blob->content_hash, face_index, face->variation_hash);
    if (face->id == 0u) {
        lnv_text_face_destroy_(engine, face);
        return lnv_text_fail_(engine, LNV_ERR_LIMIT_EXCEEDED, "lnv_text_face_create_: context id space exhausted");
    }
    *out_face = face;
    return LNV_OK;
}

void lnv_text_face_destroy_(LnvTextEngine *engine, LnvFontFace *face)
{
    if (face == NULL) return;
    if (face->hb_font != NULL) hb_font_destroy(face->hb_font);
    if (face->hb_face != NULL) hb_face_destroy(face->hb_face);
    if (face->variations != NULL && face->variation_count > 0u) {
        lnv_free(engine->alloc, face->variations, (size_t)face->variation_count * sizeof(LnvFontVariation),
                 LNV_TEXT_ALIGNOF(LnvFontVariation));
    }
    lnv_text_blob_release_(face->blob);
    lnv_free(engine->alloc, face, sizeof(LnvFontFace), LNV_TEXT_ALIGNOF(LnvFontFace));
}

/* ---- Dynamic face cache inside LnvFontCollection (thread-safe, pointer-stable) --------------- */

static bool face_cache_matches_(const LnvFontFace *f, uint64_t blob_hash, uint32_t face_index,
                                uint64_t vhash, const char *override_family)
{
    if (f->blob->content_hash != blob_hash || f->face_index != face_index || f->variation_hash != vhash) {
        return false;
    }
    if (override_family != NULL && override_family[0] != '\0') {
        return strcmp(f->family, override_family) == 0;
    }
    return !f->fixed_opsz;
}

const LnvFontFace *lnv_text_collection_cache_face_(LnvFontCollection *col, LnvTextBlob_ *blob, uint32_t face_index,
                                                   const char *override_family, const LnvFontVariation *vars,
                                                   uint32_t var_count)
{
    uint64_t vhash = hash_variations(vars, var_count);
    LnvTextFaceBlock_ *blk;
    uint32_t i;
    LnvFontFace *created = NULL;

    if (col == NULL || blob == NULL) return NULL;

    lnv_mutex_lock(&col->dynamic_lock);
    for (blk = col->dynamic_head; blk != NULL; blk = blk->next) {
        for (i = 0u; i < blk->count; ++i) {
            LnvFontFace *f = blk->faces[i];
            if (face_cache_matches_(f, blob->content_hash, face_index, vhash, override_family)) {
                lnv_mutex_unlock(&col->dynamic_lock);
                return f;
            }
        }
    }
    lnv_mutex_unlock(&col->dynamic_lock);

    if (lnv_text_face_create_(col->engine, blob, face_index, override_family, vars, var_count, false, &created) != LNV_OK) {
        return NULL;
    }

    lnv_mutex_lock(&col->dynamic_lock);
    /* Re-check in case another thread raced and inserted the identical face. */
    for (blk = col->dynamic_head; blk != NULL; blk = blk->next) {
        for (i = 0u; i < blk->count; ++i) {
            LnvFontFace *f = blk->faces[i];
            if (face_cache_matches_(f, blob->content_hash, face_index, vhash, override_family)) {
                lnv_mutex_unlock(&col->dynamic_lock);
                lnv_text_face_destroy_(col->engine, created);
                return f;
            }
        }
    }

    if (col->dynamic_head == NULL || col->dynamic_head->count == LNV_TEXT_FACE_BLOCK_CAP) {
        LnvTextFaceBlock_ *nb = (LnvTextFaceBlock_ *)lnv_text_alloc_zero_(
            col->engine->alloc, sizeof(LnvTextFaceBlock_), LNV_TEXT_ALIGNOF(LnvTextFaceBlock_));
        if (nb == NULL) {
            lnv_mutex_unlock(&col->dynamic_lock);
            lnv_text_face_destroy_(col->engine, created);
            return NULL;
        }
        nb->next = col->dynamic_head;
        col->dynamic_head = nb;
    }
    col->dynamic_head->faces[col->dynamic_head->count++] = created;
    lnv_mutex_unlock(&col->dynamic_lock);
    return created;
}

/* ---- Engine lifecycle ------------------------------------------------------------------------ */

static void engine_drain_retired_ft(LnvTextEngine *e)
{
    uint32_t i;
    lnv_mutex_lock(&e->lock);
    for (i = 0u; i < e->retired_ft_count; ++i) {
        if (e->retired_ft_faces[i] != NULL) {
            FT_Done_Face((FT_Face)e->retired_ft_faces[i]);
        }
    }
    e->retired_ft_count = 0u;
    lnv_mutex_unlock(&e->lock);
}

static LnvResult engine_init_fallback_cache(LnvTextEngine *e, uint32_t max_entries)
{
    uint32_t bcap = 16u;
    size_t nbytes = 0u, bbytes = 0u;
    uint32_t i;
    LnvTextFallbackNode_ *nodes;
    uint32_t *buckets;

    /* lnv_text_engine_create rejects larger values; the index keeps at least half of its
     * buckets empty so every open-addressing probe terminates. */
    if (max_entries < 16u) max_entries = 16u;
    if (max_entries > LNV_TEXT_MAX_FALLBACK_CACHE_ENTRIES) return LNV_ERR_INVALID_ARGUMENT;
    while (bcap < max_entries * 2u) bcap <<= 1u;

    if (lnv_mul_overflow_size((size_t)max_entries, sizeof(LnvTextFallbackNode_), &nbytes) ||
        lnv_mul_overflow_size((size_t)bcap, sizeof(uint32_t), &bbytes)) {
        return LNV_ERR_OUT_OF_MEMORY;
    }

    nodes = (LnvTextFallbackNode_ *)lnv_text_alloc_zero_(e->alloc, nbytes, LNV_TEXT_ALIGNOF(LnvTextFallbackNode_));
    if (nodes == NULL) return LNV_ERR_OUT_OF_MEMORY;
    buckets = (uint32_t *)lnv_alloc(e->alloc, bbytes, LNV_TEXT_ALIGNOF(uint32_t));
    if (buckets == NULL) {
        lnv_free(e->alloc, nodes, nbytes, LNV_TEXT_ALIGNOF(LnvTextFallbackNode_));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    for (i = 0u; i < bcap; ++i) buckets[i] = UINT32_MAX;
    /* Publish pointers and capacities together: lnv_text_engine_destroy frees by capacity. */
    e->fb_nodes = nodes;
    e->fb_buckets = buckets;
    e->fb_node_cap = max_entries;
    e->fb_bucket_cap = bcap;
    e->fb_node_used = 0u;
    e->fb_lru_head = UINT32_MAX;
    e->fb_lru_tail = UINT32_MAX;
    e->fb_free_head = UINT32_MAX;
    return LNV_OK;
}

/* Drop every fallback entry of a released collection. Purged nodes are unlinked from the LRU list
 * (keeping the order of the survivors) and pushed onto the free list that fb_cache_put reuses
 * first, so a purge returns its slots to the cache instead of shrinking it for good. */
static void engine_purge_fallback_for_collection(LnvTextEngine *e, uint64_t col_id)
{
    uint32_t i;
    bool removed = false;
    if (e == NULL || e->fb_nodes == NULL) return;
    lnv_mutex_lock(&e->lock);
    for (i = 0u; i < e->fb_node_used; ++i) {
        LnvTextFallbackNode_ *n = &e->fb_nodes[i];
        if (!n->occupied || n->key.collection_id != col_id) continue;
        if (n->prev != UINT32_MAX) e->fb_nodes[n->prev].next = n->next;
        else e->fb_lru_head = n->next;
        if (n->next != UINT32_MAX) e->fb_nodes[n->next].prev = n->prev;
        else e->fb_lru_tail = n->prev;
        n->occupied = false;
        n->face = NULL;
        n->prev = UINT32_MAX;
        n->next = e->fb_free_head; /* the free list is threaded through `next` */
        e->fb_free_head = i;
        removed = true;
    }
    if (removed) {
        uint32_t mask = e->fb_bucket_cap - 1u;
        for (i = 0u; i < e->fb_bucket_cap; ++i) e->fb_buckets[i] = UINT32_MAX;
        for (i = 0u; i < e->fb_node_used; ++i) {
            const LnvTextFallbackNode_ *n = &e->fb_nodes[i];
            uint64_t h;
            uint32_t s;
            if (!n->occupied) continue;
            h = lnv_hash_u64(n->key.collection_id ^ n->key.cluster_hash ^ n->key.query_hash ^
                             ((uint64_t)n->key.presentation * 0x9E3779B97F4A7C15ull));
            s = (uint32_t)h & mask;
            while (e->fb_buckets[s] != UINT32_MAX) s = (s + 1u) & mask;
            e->fb_buckets[s] = i;
        }
    }
    lnv_mutex_unlock(&e->lock);
}

LnvResult lnv_text_engine_create(LnvContext *ctx, const LnvTextEngineDesc *desc, LnvTextEngine **out_engine)
{
    const LnvAllocator *alloc;
    LnvTextEngineDesc d;
    LnvTextEngine *e;
    FT_Library ft_lib = NULL;
    LnvResult res;
    LnvFontCollectionDesc sys_desc;

    if (out_engine != NULL) *out_engine = NULL;
    if (ctx == NULL || out_engine == NULL) return LNV_ERR_INVALID_ARGUMENT;

    alloc = lnv_context_allocator(ctx);
    memset(&d, 0, sizeof(d));
    if (desc != NULL) {
        if (!LNV_DESC_HAS(desc, LnvTextEngineDesc, flags)) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_text_engine_create: desc->size %u is too small", (unsigned)desc->size);
        }
        d = *desc;
    }
    if ((d.flags & ~(uint32_t)LNV_TEXT_ENGINE_REPORT_MISSING) != 0u) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_text_engine_create: unknown flags 0x%x", (unsigned)d.flags);
    }
    if (d.fallback_cache_entries > LNV_TEXT_MAX_FALLBACK_CACHE_ENTRIES) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_text_engine_create: fallback_cache_entries %u exceeds %u",
                                (unsigned)d.fallback_cache_entries, (unsigned)LNV_TEXT_MAX_FALLBACK_CACHE_ENTRIES);
    }

    lnv_text_init_unibreak_once_();

    e = (LnvTextEngine *)lnv_text_alloc_zero_(alloc, sizeof(LnvTextEngine), LNV_TEXT_ALIGNOF(LnvTextEngine));
    if (e == NULL) return LNV_ERR_OUT_OF_MEMORY;

    e->ctx = ctx;
    e->alloc = alloc;
    e->owner_thread = lnv_thread_current_id();
    e->shaping_cache_bytes = d.shaping_cache_bytes == 0u ? LNV_TEXT_DEFAULT_SHAPING_CACHE_BYTES : d.shaping_cache_bytes;
    e->fallback_cache_entries =
        d.fallback_cache_entries == 0u ? LNV_TEXT_DEFAULT_FALLBACK_CACHE_ENTRIES : d.fallback_cache_entries;
    e->flags = d.flags;
    lnv_atomic_store_u32(&e->ft_cache_gen, 0u, LNV_ORDER_RELAXED);

    res = lnv_mutex_init(&e->lock);
    if (res != LNV_OK) {
        lnv_free(alloc, e, sizeof(LnvTextEngine), LNV_TEXT_ALIGNOF(LnvTextEngine));
        return res;
    }
    res = lnv_mutex_init(&e->scratch_lock);
    if (res != LNV_OK) {
        lnv_mutex_destroy(&e->lock);
        lnv_free(alloc, e, sizeof(LnvTextEngine), LNV_TEXT_ALIGNOF(LnvTextEngine));
        return res;
    }
    res = lnv_mutex_init(&e->shape_lock);
    if (res != LNV_OK) {
        lnv_mutex_destroy(&e->scratch_lock);
        lnv_mutex_destroy(&e->lock);
        lnv_free(alloc, e, sizeof(LnvTextEngine), LNV_TEXT_ALIGNOF(LnvTextEngine));
        return res;
    }
    e->shape_bytes_limit = (size_t)e->shaping_cache_bytes;
    e->shape_bucket_cap = 2048u;
    e->shape_buckets = (LnvTextShapeEntry_ **)lnv_text_alloc_zero_(
        alloc, (size_t)e->shape_bucket_cap * sizeof(LnvTextShapeEntry_ *), LNV_TEXT_ALIGNOF(LnvTextShapeEntry_ *));
    if (e->shape_buckets == NULL) {
        lnv_mutex_destroy(&e->shape_lock);
        lnv_mutex_destroy(&e->scratch_lock);
        lnv_mutex_destroy(&e->lock);
        lnv_free(alloc, e, sizeof(LnvTextEngine), LNV_TEXT_ALIGNOF(LnvTextEngine));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    lnv_context_object_created(ctx);

    if (FT_Init_FreeType(&ft_lib) != 0 || ft_lib == NULL) {
        lnv_text_engine_destroy(e);
        return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_text_engine_create: FT_Init_FreeType failed");
    }
    e->ft_lib = ft_lib;

    res = engine_init_fallback_cache(e, e->fallback_cache_entries);
    if (res != LNV_OK) {
        lnv_text_engine_destroy(e);
        return res;
    }

    res = lnv_text_plat_create_(alloc, e->default_lang, sizeof(e->default_lang), &e->plat);
    if (res != LNV_OK) {
        lnv_text_engine_destroy(e);
        return lnv_context_fail(ctx, res, "lnv_text_engine_create: platform font backend init failed");
    }

    if (d.default_lang != NULL && d.default_lang[0] != '\0') {
        (void)snprintf(e->default_lang, sizeof(e->default_lang), "%s", d.default_lang);
    } else if (e->default_lang[0] == '\0') {
        (void)snprintf(e->default_lang, sizeof(e->default_lang), "en");
    }

    memset(&sys_desc, 0, sizeof(sys_desc));
    sys_desc.size = (uint32_t)sizeof(sys_desc);
    res = lnv_font_collection_create(e, &sys_desc, &e->system_fonts);
    if (res != LNV_OK) {
        lnv_text_engine_destroy(e);
        return res;
    }

    *out_engine = e;
    return LNV_OK;
}

void lnv_text_engine_destroy(LnvTextEngine *e)
{
    const LnvAllocator *alloc;
    if (e == NULL) return;
    alloc = e->alloc;

    if (e->system_fonts != NULL) {
        lnv_font_collection_release(e->system_fonts);
        e->system_fonts = NULL;
    }
    if (e->ft_lib != NULL) {
        lnv_text_raster_destroy_(e);
        engine_drain_retired_ft(e);
        FT_Done_FreeType((FT_Library)e->ft_lib);
        e->ft_lib = NULL;
    }
    if (e->retired_ft_faces != NULL) {
        lnv_free(alloc, e->retired_ft_faces, (size_t)e->retired_ft_cap * sizeof(void *), LNV_TEXT_ALIGNOF(void *));
    }
    if (e->plat != NULL) {
        lnv_text_plat_destroy_(e->plat, alloc);
        e->plat = NULL;
    }
    if (e->fb_buckets != NULL) {
        lnv_free(alloc, e->fb_buckets, (size_t)e->fb_bucket_cap * sizeof(uint32_t), LNV_TEXT_ALIGNOF(uint32_t));
    }
    if (e->fb_nodes != NULL) {
        lnv_free(alloc, e->fb_nodes, (size_t)e->fb_node_cap * sizeof(LnvTextFallbackNode_),
                 LNV_TEXT_ALIGNOF(LnvTextFallbackNode_));
    }
    if (e->face_ids != NULL) {
        lnv_free(alloc, e->face_ids, (size_t)e->face_id_cap * sizeof(LnvTextFaceIdEntry_),
                 LNV_TEXT_ALIGNOF(LnvTextFaceIdEntry_));
    }
    lnv_text_shape_cache_destroy_(e);
    if (e->shape_buckets != NULL) {
        lnv_free(alloc, e->shape_buckets, (size_t)e->shape_bucket_cap * sizeof(LnvTextShapeEntry_ *),
                 LNV_TEXT_ALIGNOF(LnvTextShapeEntry_ *));
        e->shape_buckets = NULL;
    }
    {
        uint32_t si;
        for (si = 0u; si < e->scratch_count; ++si) {
            if (e->scratch_hb[si] != NULL) hb_buffer_destroy(e->scratch_hb[si]);
            if (e->scratch_script[si] != NULL) SBScriptLocatorRelease((SBScriptLocatorRef)e->scratch_script[si]);
        }
        e->scratch_count = 0u;
    }
    lnv_mutex_destroy(&e->shape_lock);
    lnv_mutex_destroy(&e->scratch_lock);
    lnv_mutex_destroy(&e->lock);
    lnv_context_object_destroyed(e->ctx);
    lnv_free(alloc, e, sizeof(LnvTextEngine), LNV_TEXT_ALIGNOF(LnvTextEngine));
}

void lnv_text_scratch_acquire_(LnvTextEngine *engine, hb_buffer_t **out_hb, void **out_script_loc)
{
    hb_buffer_t *hb = NULL;
    void *sl = NULL;
    if (engine != NULL) {
        lnv_mutex_lock(&engine->scratch_lock);
        if (engine->scratch_count > 0u) {
            engine->scratch_count--;
            hb = engine->scratch_hb[engine->scratch_count];
            sl = engine->scratch_script[engine->scratch_count];
            engine->scratch_hb[engine->scratch_count] = NULL;
            engine->scratch_script[engine->scratch_count] = NULL;
        }
        lnv_mutex_unlock(&engine->scratch_lock);
    }
    if (hb == NULL) hb = hb_buffer_create();
    if (sl == NULL) sl = (void *)SBScriptLocatorCreate();
    *out_hb = hb;
    *out_script_loc = sl;
}

void lnv_text_scratch_release_(LnvTextEngine *engine, hb_buffer_t *hb, void *script_loc)
{
    bool stored = false;
    if (hb != NULL) hb_buffer_clear_contents(hb);
    if (script_loc != NULL) SBScriptLocatorReset((SBScriptLocatorRef)script_loc);
    if (engine != NULL) {
        lnv_mutex_lock(&engine->scratch_lock);
        if (engine->scratch_count < LNV_TEXT_SCRATCH_POOL_CAP) {
            engine->scratch_hb[engine->scratch_count] = hb;
            engine->scratch_script[engine->scratch_count] = script_loc;
            engine->scratch_count++;
            stored = true;
        }
        lnv_mutex_unlock(&engine->scratch_lock);
    }
    if (!stored) {
        if (hb != NULL) hb_buffer_destroy(hb);
        if (script_loc != NULL) SBScriptLocatorRelease((SBScriptLocatorRef)script_loc);
    }
}

void lnv_text_shape_cache_destroy_(LnvTextEngine *engine)
{
    LnvTextShapeEntry_ *cur;
    if (engine == NULL) return;
    cur = engine->shape_head;
    while (cur != NULL) {
        LnvTextShapeEntry_ *next = cur->lru_next;
        if (cur->text_bytes != NULL && cur->text_len > 0u) {
            lnv_free(engine->alloc, cur->text_bytes, (size_t)cur->text_len, 1u);
        }
        if (cur->glyphs != NULL && cur->glyph_count > 0u) {
            lnv_free(engine->alloc, cur->glyphs, (size_t)cur->glyph_count * sizeof(LnvTextShapedGlyph_),
                     LNV_TEXT_ALIGNOF(LnvTextShapedGlyph_));
        }
        lnv_free(engine->alloc, cur, sizeof(LnvTextShapeEntry_), LNV_TEXT_ALIGNOF(LnvTextShapeEntry_));
        cur = next;
    }
    engine->shape_head = NULL;
    engine->shape_tail = NULL;
    engine->shape_bytes_used = 0u;
    if (engine->shape_buckets != NULL && engine->shape_bucket_cap > 0u) {
        memset(engine->shape_buckets, 0, (size_t)engine->shape_bucket_cap * sizeof(LnvTextShapeEntry_ *));
    }
}

LnvFontCollection *lnv_text_engine_system_fonts(LnvTextEngine *engine)
{
    return engine != NULL ? engine->system_fonts : NULL;
}

/* ---- Font collections ------------------------------------------------------------------------ */

static LnvResult collection_append_app_face(const LnvAllocator *alloc, LnvFontFace ***arr, uint32_t *count,
                                            uint32_t *cap, LnvFontFace *face)
{
    if (*count == *cap) {
        uint32_t nc = *cap == 0u ? 8u : (*cap) * 2u;
        size_t ob = (size_t)(*cap) * sizeof(LnvFontFace *);
        size_t nb = 0u;
        LnvFontFace **na;
        if (lnv_mul_overflow_size((size_t)nc, sizeof(LnvFontFace *), &nb)) return LNV_ERR_OUT_OF_MEMORY;
        na = (LnvFontFace **)lnv_alloc(alloc, nb, LNV_TEXT_ALIGNOF(LnvFontFace *));
        if (na == NULL) return LNV_ERR_OUT_OF_MEMORY;
        if (*arr != NULL) {
            memcpy(na, *arr, ob);
            lnv_free(alloc, *arr, ob, LNV_TEXT_ALIGNOF(LnvFontFace *));
        }
        *arr = na;
        *cap = nc;
    }
    (*arr)[(*count)++] = face;
    return LNV_OK;
}

LnvResult lnv_font_collection_create(LnvTextEngine *engine, const LnvFontCollectionDesc *desc,
                                     LnvFontCollection **out_collection)
{
    LnvFontCollectionDesc d;
    LnvFontCollection *col;
    LnvFontFace **faces = NULL;
    uint32_t face_count = 0u, face_cap = 0u;
    uint32_t i;
    LnvResult res = LNV_OK;

    if (out_collection != NULL) *out_collection = NULL;
    if (engine == NULL || out_collection == NULL) {
        return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT, "lnv_font_collection_create: NULL argument");
    }
    if (lnv_thread_current_id() != engine->owner_thread) {
        return lnv_text_fail_(engine, LNV_ERR_WRONG_THREAD,
                              "lnv_font_collection_create: must be called on engine owner thread");
    }
    engine_drain_retired_ft(engine);

    memset(&d, 0, sizeof(d));
    if (desc != NULL) {
        if (!LNV_DESC_HAS(desc, LnvFontCollectionDesc, flags)) {
            return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT,
                                  "lnv_font_collection_create: desc->size %u is too small", (unsigned)desc->size);
        }
        d = *desc;
    }
    if ((d.flags & ~(uint32_t)(LNV_FONT_COLLECTION_NO_SYSTEM | LNV_FONT_COLLECTION_OWN_SYSTEM_FONTS)) != 0u) {
        return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT,
                              "lnv_font_collection_create: unknown flags 0x%x", (unsigned)d.flags);
    }
    if (d.source_count > 0u && d.sources == NULL) {
        return lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT,
                              "lnv_font_collection_create: source_count > 0 with NULL sources");
    }

    for (i = 0u; i < d.source_count; ++i) {
        const LnvFontSource *src = &d.sources[i];
        LnvTextBlob_ *blob = NULL;
        unsigned int num_faces, fi;

        if (src->path != NULL && src->data != NULL) {
            res = lnv_text_fail_(engine, LNV_ERR_INVALID_ARGUMENT,
                                 "lnv_font_collection_create: source[%u] sets both path and data", (unsigned)i);
            goto fail;
        }
        if (src->path != NULL) {
            res = lnv_text_blob_from_file_(engine->alloc, src->path, &blob);
        } else if (src->data != NULL) {
            if (src->data_size == 0u) {
                res = LNV_ERR_INVALID_ARGUMENT;
            } else {
                res = lnv_text_blob_create_borrowed_(engine->alloc, src->data, src->data_size, &blob);
            }
        } else {
            res = LNV_ERR_INVALID_ARGUMENT;
        }
        if (res != LNV_OK) {
            (void)lnv_text_fail_(engine, res, "lnv_font_collection_create: failed to load source[%u]", (unsigned)i);
            goto fail;
        }

        num_faces = hb_face_count(blob->hb_blob);
        if (num_faces == 0u) {
            lnv_text_blob_release_(blob);
            res = lnv_text_fail_(engine, LNV_ERR_INVALID_DATA,
                                 "lnv_font_collection_create: source[%u] has 0 font faces", (unsigned)i);
            goto fail;
        }
        if (num_faces > LNV_TEXT_MAX_COLLECTION_FACES) {
            lnv_text_blob_release_(blob);
            res = lnv_text_fail_(engine, LNV_ERR_LIMIT_EXCEEDED,
                                 "lnv_font_collection_create: source[%u] has %u font faces (max %u)",
                                 (unsigned)i, num_faces, (unsigned)LNV_TEXT_MAX_COLLECTION_FACES);
            goto fail;
        }

        for (fi = 0u; fi < num_faces; ++fi) {
            LnvFontFace *face = NULL;
            res = lnv_text_face_create_(engine, blob, fi, NULL, NULL, 0u, true, &face);
            if (res != LNV_OK) {
                lnv_text_blob_release_(blob);
                (void)lnv_text_fail_(engine, res, "lnv_font_collection_create: source[%u] face %u invalid",
                                     (unsigned)i, (unsigned)fi);
                goto fail;
            }
            res = collection_append_app_face(engine->alloc, &faces, &face_count, &face_cap, face);
            if (res != LNV_OK) {
                lnv_text_face_destroy_(engine, face);
                lnv_text_blob_release_(blob);
                goto fail;
            }
        }
        lnv_text_blob_release_(blob);
    }

    col = (LnvFontCollection *)lnv_text_alloc_zero_(engine->alloc, sizeof(LnvFontCollection),
                                                    LNV_TEXT_ALIGNOF(LnvFontCollection));
    if (col == NULL) {
        res = LNV_ERR_OUT_OF_MEMORY;
        goto fail;
    }

    res = lnv_mutex_init(&col->dynamic_lock);
    if (res != LNV_OK) {
        lnv_free(engine->alloc, col, sizeof(LnvFontCollection), LNV_TEXT_ALIGNOF(LnvFontCollection));
        goto fail;
    }

    lnv_mutex_lock(&engine->lock);
    col->collection_id = ++engine->next_collection_id;
    lnv_mutex_unlock(&engine->lock);

    col->engine = engine;
    lnv_atomic_store_u32(&col->refs, 1u, LNV_ORDER_RELAXED);
    col->no_system = (d.flags & LNV_FONT_COLLECTION_NO_SYSTEM) != 0u;

    /* Shrink app_faces to exact count so we know the exact allocation size on destroy. */
    if (face_count > 0u) {
        if (face_count == face_cap) {
            col->app_faces = faces;
        } else {
            size_t exact = (size_t)face_count * sizeof(LnvFontFace *);
            col->app_faces = (LnvFontFace **)lnv_alloc(engine->alloc, exact, LNV_TEXT_ALIGNOF(LnvFontFace *));
            if (col->app_faces == NULL) {
                lnv_mutex_destroy(&col->dynamic_lock);
                lnv_free(engine->alloc, col, sizeof(LnvFontCollection), LNV_TEXT_ALIGNOF(LnvFontCollection));
                res = LNV_ERR_OUT_OF_MEMORY;
                goto fail;
            }
            memcpy(col->app_faces, faces, exact);
            lnv_free(engine->alloc, faces, (size_t)face_cap * sizeof(LnvFontFace *), LNV_TEXT_ALIGNOF(LnvFontFace *));
        }
        col->app_face_count = face_count;
    }

    if (!col->no_system && (d.flags & LNV_FONT_COLLECTION_OWN_SYSTEM_FONTS) == 0u && engine->system_fonts != NULL) {
        col->system_ref = engine->system_fonts;
        lnv_font_collection_retain(col->system_ref);
    }

    *out_collection = col;
    return LNV_OK;

fail:
    for (i = 0u; i < face_count; ++i) {
        lnv_text_face_destroy_(engine, faces[i]);
    }
    if (faces != NULL) {
        lnv_free(engine->alloc, faces, (size_t)face_cap * sizeof(LnvFontFace *), LNV_TEXT_ALIGNOF(LnvFontFace *));
    }
    return res;
}

void lnv_font_collection_retain(LnvFontCollection *collection)
{
    if (collection != NULL) {
        (void)lnv_atomic_fetch_add_u32(&collection->refs, 1u, LNV_ORDER_RELAXED);
    }
}

void lnv_font_collection_release(LnvFontCollection *collection)
{
    LnvTextEngine *e;
    LnvTextFaceBlock_ *blk;
    uint32_t i;

    if (collection == NULL) return;
    if (lnv_atomic_fetch_sub_u32(&collection->refs, 1u, LNV_ORDER_ACQ_REL) > 1u) return;

    e = collection->engine;
    /* Invalidate any cached borrowed-buffer FT_Face before the caller can free borrowed bytes. */
    (void)lnv_atomic_fetch_add_u32(&e->ft_cache_gen, 1u, LNV_ORDER_RELEASE);
    if (e->ft_lib != NULL && lnv_thread_current_id() == e->owner_thread) {
        lnv_text_raster_flush_borrowed_(e);
    }
    engine_purge_fallback_for_collection(e, collection->collection_id);

    for (i = 0u; i < collection->app_face_count; ++i) {
        lnv_text_face_destroy_(e, collection->app_faces[i]);
    }
    if (collection->app_faces != NULL) {
        lnv_free(e->alloc, collection->app_faces, (size_t)collection->app_face_count * sizeof(LnvFontFace *),
                 LNV_TEXT_ALIGNOF(LnvFontFace *));
    }

    blk = collection->dynamic_head;
    while (blk != NULL) {
        LnvTextFaceBlock_ *next = blk->next;
        for (i = 0u; i < blk->count; ++i) {
            lnv_text_face_destroy_(e, blk->faces[i]);
        }
        lnv_free(e->alloc, blk, sizeof(LnvTextFaceBlock_), LNV_TEXT_ALIGNOF(LnvTextFaceBlock_));
        blk = next;
    }

    if (collection->system_ref != NULL) {
        lnv_font_collection_release(collection->system_ref);
    }
    lnv_mutex_destroy(&collection->dynamic_lock);
    lnv_free(e->alloc, collection, sizeof(LnvFontCollection), LNV_TEXT_ALIGNOF(LnvFontCollection));
    lnv_text_drop_unused_files_(e);
    /* On another thread than the owner's, fonts that the rasterizer has open are left: the owner looks after them. */
    (void)lnv_atomic_fetch_add_u32(&e->ft_cache_gen, 1u, LNV_ORDER_RELEASE);
}

/* ---- Font face queries ----------------------------------------------------------------------- */

void lnv_font_face_metrics(const LnvFontFace *face, float size, LnvFontMetrics *out_metrics)
{
    if (out_metrics == NULL) return;
    memset(out_metrics, 0, sizeof(*out_metrics));
    if (face == NULL || !isfinite(size) || size <= 0.0f) return;

    out_metrics->ascent = face->unit_metrics.ascent * size;
    out_metrics->descent = face->unit_metrics.descent * size;
    out_metrics->line_gap = face->unit_metrics.line_gap * size;
    out_metrics->underline_position = face->unit_metrics.underline_position * size;
    out_metrics->underline_thickness = face->unit_metrics.underline_thickness * size;
    out_metrics->strikeout_position = face->unit_metrics.strikeout_position * size;
    out_metrics->strikeout_thickness = face->unit_metrics.strikeout_thickness * size;
    out_metrics->x_height = face->unit_metrics.x_height * size;
    out_metrics->cap_height = face->unit_metrics.cap_height * size;
}

LnvContext *lnv_text_engine_context(const LnvTextEngine *engine)
{
    return engine != NULL ? engine->ctx : NULL;
}

uint32_t lnv_font_face_id(const LnvFontFace *face)
{
    return face != NULL ? face->id : 0u;
}

const char *lnv_font_face_family(const LnvFontFace *face)
{
    return face != NULL ? face->family : "";
}

bool lnv_font_face_has_color(const LnvFontFace *face)
{
    return face != NULL ? face->has_color : false;
}
