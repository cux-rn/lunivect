/*
 * Lunivect Platform - native Win32 multi-format MIME clipboard (RFC-0026 §3, KI-404).
 * SPDX-License-Identifier: MIT
 *
 * Independent of SDL3 (modeled after raw_input_win32.c): writes all formats eagerly to the
 * Win32 clipboard via a lazy process-local HWND_MESSAGE owner window so payloads remain valid
 * after lnv_platform_destroy (and process exit), custom MIME types interoperate across processes
 * via RegisterClipboardFormatA, and zero-byte / exact byte lengths are preserved via a private
 * sidecar format ("Lunivect.ClipboardLengths.v1").
 */
#include "platform_internal.h"

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>

#include <limits.h>
#include <string.h>

#define LNV_WIN32_CLIP_OPEN_RETRIES_      12u
#define LNV_WIN32_CLIP_OPEN_SLEEP_MS_     5u
#define LNV_WIN32_CLIP_SIDECAR_MAGIC_     0x314C434Cu /* "LCL1" */
#define LNV_WIN32_CLIP_FLAG_EMPTY_PLACE_  1u
#define LNV_WIN32_CLIP_FLAG_DIBV5_        2u
#define LNV_WIN32_CLIP_MAX_ENUM_          4096u
#define LNV_WIN32_CLIP_BMP_FILE_HDR_SIZE_ 14u
#define LNV_WIN32_CLIP_DIB_MIN_HDR_SIZE_  40u
#define LNV_WIN32_CLIP_DIBV5_HDR_SIZE_    124u

static UINT lnv_win32_clip_fmt_png_(void)
{
    static LnvAtomicU32 cached;
    uint32_t v = lnv_atomic_load_u32(&cached, LNV_ORDER_ACQUIRE);
    if (v == 0u) {
        UINT f = RegisterClipboardFormatW(L"PNG");
        if (f != 0u) {
            lnv_atomic_store_u32(&cached, (uint32_t)f, LNV_ORDER_RELEASE);
            v = (uint32_t)f;
        }
    }
    return (UINT)v;
}

static UINT lnv_win32_clip_fmt_sidecar_(void)
{
    static LnvAtomicU32 cached;
    uint32_t v = lnv_atomic_load_u32(&cached, LNV_ORDER_ACQUIRE);
    if (v == 0u) {
        UINT f = RegisterClipboardFormatW(L"Lunivect.ClipboardLengths.v1");
        if (f != 0u) {
            lnv_atomic_store_u32(&cached, (uint32_t)f, LNV_ORDER_RELEASE);
            v = (uint32_t)f;
        }
    }
    return (UINT)v;
}

static uint16_t lnv_win32_clip_rd_u16_(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8u));
}

static uint32_t lnv_win32_clip_rd_u32_(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8u) |
           ((uint32_t)p[2] << 16u) |
           ((uint32_t)p[3] << 24u);
}

static uint64_t lnv_win32_clip_rd_u64_(const uint8_t *p)
{
    return (uint64_t)lnv_win32_clip_rd_u32_(p) |
           ((uint64_t)lnv_win32_clip_rd_u32_(p + 4u) << 32u);
}

static void lnv_win32_clip_wr_u16_(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
}

static void lnv_win32_clip_wr_u32_(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
    p[2] = (uint8_t)((v >> 16u) & 0xFFu);
    p[3] = (uint8_t)((v >> 24u) & 0xFFu);
}

static void lnv_win32_clip_wr_u64_(uint8_t *p, uint64_t v)
{
    lnv_win32_clip_wr_u32_(p, (uint32_t)(v & 0xFFFFFFFFull));
    lnv_win32_clip_wr_u32_(p + 4u, (uint32_t)(v >> 32u));
}

static HWND lnv_win32_clip_ensure_hwnd_(LnvPlatform *p)
{
    HWND hwnd;
    if (p->win32_clip_hwnd != NULL) return (HWND)p->win32_clip_hwnd;
    hwnd = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);
    if (hwnd != NULL) p->win32_clip_hwnd = (void *)hwnd;
    return hwnd;
}

static LnvResult lnv_win32_clip_open_(LnvPlatform *p, const char *fn)
{
    HWND hwnd = lnv_win32_clip_ensure_hwnd_(p);
    uint32_t attempt;
    DWORD last_err = 0u;
    if (hwnd == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_IO, "%s: CreateWindowExW(HWND_MESSAGE) failed (err=%lu)",
                                  fn, (unsigned long)GetLastError());
    }
    for (attempt = 0u; attempt < LNV_WIN32_CLIP_OPEN_RETRIES_; ++attempt) {
        if (OpenClipboard(hwnd)) return LNV_OK;
        /* Capture last error immediately before Sleep and skip trailing sleep (35#10). */
        last_err = GetLastError();
        if (attempt + 1u < LNV_WIN32_CLIP_OPEN_RETRIES_) {
            Sleep(LNV_WIN32_CLIP_OPEN_SLEEP_MS_);
        }
    }
    return lnv_platform_fail_(p, LNV_ERR_BUSY, "%s: OpenClipboard busy after %u retries (err=%lu)",
                              fn, (unsigned)LNV_WIN32_CLIP_OPEN_RETRIES_, (unsigned long)last_err);
}

static HGLOBAL lnv_win32_clip_alloc_bytes_(const void *src, size_t size, bool zero_placeholder)
{
    size_t alloc_sz = zero_placeholder ? 1u : size;
    HGLOBAL hMem;
    void *dst;
    if (alloc_sz == 0u) alloc_sz = 1u;
    hMem = GlobalAlloc(GMEM_MOVEABLE, alloc_sz);
    if (hMem == NULL) return NULL;
    dst = GlobalLock(hMem);
    if (dst == NULL) {
        GlobalFree(hMem);
        return NULL;
    }
    if (zero_placeholder || size == 0u) {
        ((uint8_t *)dst)[0] = 0u;
    } else {
        memcpy(dst, src, size);
    }
    GlobalUnlock(hMem);
    return hMem;
}

/* Convert valid NUL-free UTF-8 bytes to NUL-terminated UTF-16LE with standalone LF -> CRLF
 * (matching SDL3's WIN_SetClipboardText / Win32 CF_UNICODETEXT convention). */
static LnvResult lnv_win32_clip_utf8_to_hglobal_(LnvPlatform *p, const uint8_t *utf8, size_t utf8_len,
                                                 HGLOBAL *out_hmem)
{
    int wlen;
    WCHAR *tmp = NULL;
    size_t tmp_bytes = 0u;
    size_t out_wchars = 0u;
    size_t out_bytes = 0u;
    size_t i;
    HGLOBAL hMem;
    WCHAR *dst;

    *out_hmem = NULL;
    if (utf8_len == 0u) {
        hMem = GlobalAlloc(GMEM_MOVEABLE, sizeof(WCHAR));
        if (hMem == NULL) {
            return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_clipboard_set_data: GlobalAlloc failed");
        }
        dst = (WCHAR *)GlobalLock(hMem);
        if (dst == NULL) {
            GlobalFree(hMem);
            return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_clipboard_set_data: GlobalLock failed");
        }
        dst[0] = (WCHAR)0;
        GlobalUnlock(hMem);
        *out_hmem = hMem;
        return LNV_OK;
    }
    if (utf8_len > (size_t)INT_MAX) {
        return lnv_platform_fail_(p, LNV_ERR_LIMIT_EXCEEDED, "lnv_platform_clipboard_set_data: text exceeds INT_MAX");
    }
    wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)utf8, (int)utf8_len, NULL, 0);
    if (wlen <= 0) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_DATA, "lnv_platform_clipboard_set_data: invalid UTF-8");
    }
    if (lnv_mul_overflow_size((size_t)wlen, sizeof(WCHAR), &tmp_bytes)) {
        return lnv_platform_fail_(p, LNV_ERR_OVERFLOW, "lnv_platform_clipboard_set_data: UTF-16 size overflow");
    }
    tmp = (WCHAR *)lnv_alloc(p->allocator, tmp_bytes, LNV_ALIGNOF(WCHAR));
    if (tmp == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_clipboard_set_data: out of memory");
    }
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)utf8, (int)utf8_len, tmp, wlen) != wlen) {
        lnv_free(p->allocator, tmp, tmp_bytes, LNV_ALIGNOF(WCHAR));
        return lnv_platform_fail_(p, LNV_ERR_INVALID_DATA, "lnv_platform_clipboard_set_data: UTF-16 conversion failed");
    }
    for (i = 0u; i < (size_t)wlen; ++i) {
        size_t step = (tmp[i] == L'\n' && (i == 0u || tmp[i - 1u] != L'\r')) ? 2u : 1u;
        if (lnv_add_overflow_size(out_wchars, step, &out_wchars)) {
            lnv_free(p->allocator, tmp, tmp_bytes, LNV_ALIGNOF(WCHAR));
            return lnv_platform_fail_(p, LNV_ERR_OVERFLOW, "lnv_platform_clipboard_set_data: CRLF expansion overflow");
        }
    }
    if (lnv_add_overflow_size(out_wchars, 1u, &out_wchars) ||
        lnv_mul_overflow_size(out_wchars, sizeof(WCHAR), &out_bytes)) {
        lnv_free(p->allocator, tmp, tmp_bytes, LNV_ALIGNOF(WCHAR));
        return lnv_platform_fail_(p, LNV_ERR_OVERFLOW, "lnv_platform_clipboard_set_data: UTF-16 allocation overflow");
    }
    hMem = GlobalAlloc(GMEM_MOVEABLE, out_bytes);
    if (hMem == NULL) {
        lnv_free(p->allocator, tmp, tmp_bytes, LNV_ALIGNOF(WCHAR));
        return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_clipboard_set_data: GlobalAlloc failed");
    }
    dst = (WCHAR *)GlobalLock(hMem);
    if (dst == NULL) {
        GlobalFree(hMem);
        lnv_free(p->allocator, tmp, tmp_bytes, LNV_ALIGNOF(WCHAR));
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_clipboard_set_data: GlobalLock failed");
    }
    {
        WCHAR *cur = dst;
        for (i = 0u; i < (size_t)wlen; ++i) {
            if (tmp[i] == L'\n' && (i == 0u || tmp[i - 1u] != L'\r')) *cur++ = L'\r';
            *cur++ = tmp[i];
        }
        *cur = (WCHAR)0;
    }
    GlobalUnlock(hMem);
    lnv_free(p->allocator, tmp, tmp_bytes, LNV_ALIGNOF(WCHAR));
    *out_hmem = hMem;
    return LNV_OK;
}

/* Validate a DIB header and compute its compact prefix size (biSize + bitfield masks + palette).
 * Shared by both write (BMP -> CF_DIB/CF_DIBV5) and read (CF_DIB/CF_DIBV5 -> BMP) paths so
 * bfOffBits and palette/bitfield bounds stay bit-identical across both directions. */
LnvResult lnv_win32_clip_dib_prefix_size_(LnvPlatform *p, const uint8_t *dib, size_t dib_sz,
                                          const char *fn, uint32_t *out_bi_size,
                                          size_t *out_prefix_size)
{
    uint32_t bi_size, bi_comp, bi_clr_used;
    uint16_t bi_bpp;
    size_t mask_sz = 0u, pal_sz = 0u, color_table_sz = 0u, prefix_sz = 0u, rem = 0u;

    if (dib == NULL || dib_sz < LNV_WIN32_CLIP_DIB_MIN_HDR_SIZE_) {
        return p != NULL ? lnv_platform_fail_(p, LNV_ERR_INVALID_DATA, "%s: DIB payload too small", fn)
                         : LNV_ERR_INVALID_DATA;
    }
    bi_size = lnv_win32_clip_rd_u32_(dib);
    bi_bpp = lnv_win32_clip_rd_u16_(dib + 14u);
    bi_comp = lnv_win32_clip_rd_u32_(dib + 16u);
    bi_clr_used = lnv_win32_clip_rd_u32_(dib + 32u);
    if (bi_size < LNV_WIN32_CLIP_DIB_MIN_HDR_SIZE_ || (size_t)bi_size > dib_sz) {
        return p != NULL ? lnv_platform_fail_(p, LNV_ERR_INVALID_DATA, "%s: invalid DIB header size %u",
                                              fn, (unsigned)bi_size)
                         : LNV_ERR_INVALID_DATA;
    }
    rem = dib_sz - (size_t)bi_size;
    if (bi_comp == BI_RGB || bi_comp == BI_RLE8 || bi_comp == BI_RLE4) {
        if (bi_bpp == 1u || bi_bpp == 2u || bi_bpp == 4u || bi_bpp == 8u) {
            size_t colors = (bi_clr_used == 0u) ? ((size_t)1u << bi_bpp) : (size_t)bi_clr_used;
            if (lnv_mul_overflow_size(colors, 4u, &pal_sz)) {
                return p != NULL ? lnv_platform_fail_(p, LNV_ERR_INVALID_DATA, "%s: DIB palette size overflow", fn)
                                 : LNV_ERR_INVALID_DATA;
            }
        } else if (bi_bpp == 16u || bi_bpp == 24u || bi_bpp == 32u) {
            if (bi_clr_used != 0u && lnv_mul_overflow_size((size_t)bi_clr_used, 4u, &pal_sz)) {
                return p != NULL ? lnv_platform_fail_(p, LNV_ERR_INVALID_DATA, "%s: DIB palette size overflow", fn)
                                 : LNV_ERR_INVALID_DATA;
            }
        } else {
            return p != NULL ? lnv_platform_fail_(p, LNV_ERR_INVALID_DATA, "%s: invalid DIB bit count %u",
                                                  fn, (unsigned)bi_bpp)
                             : LNV_ERR_INVALID_DATA;
        }
    } else if (bi_comp == BI_BITFIELDS) {
        /* 3 DWORD masks follow a 40-byte BITMAPINFOHEADER; V2..V5 headers (>= 52B) embed masks inside biSize. */
        if (bi_size == LNV_WIN32_CLIP_DIB_MIN_HDR_SIZE_) {
            mask_sz = 12u;
        } else if (bi_size < 52u) {
            return p != NULL ? lnv_platform_fail_(p, LNV_ERR_INVALID_DATA,
                                                  "%s: BI_BITFIELDS DIB header size %u too small",
                                                  fn, (unsigned)bi_size)
                             : LNV_ERR_INVALID_DATA;
        }
        if (bi_clr_used != 0u && lnv_mul_overflow_size((size_t)bi_clr_used, 4u, &pal_sz)) {
            return p != NULL ? lnv_platform_fail_(p, LNV_ERR_INVALID_DATA, "%s: DIB palette size overflow", fn)
                             : LNV_ERR_INVALID_DATA;
        }
    } else if (bi_comp == 6u /* BI_ALPHABITFIELDS */) {
        if (bi_size == LNV_WIN32_CLIP_DIB_MIN_HDR_SIZE_) {
            mask_sz = 16u;
        } else if (bi_size < 56u) {
            return p != NULL ? lnv_platform_fail_(p, LNV_ERR_INVALID_DATA,
                                                  "%s: BI_ALPHABITFIELDS DIB header size %u too small",
                                                  fn, (unsigned)bi_size)
                             : LNV_ERR_INVALID_DATA;
        }
        if (bi_clr_used != 0u && lnv_mul_overflow_size((size_t)bi_clr_used, 4u, &pal_sz)) {
            return p != NULL ? lnv_platform_fail_(p, LNV_ERR_INVALID_DATA, "%s: DIB palette size overflow", fn)
                             : LNV_ERR_INVALID_DATA;
        }
    } else if (bi_comp == BI_JPEG || bi_comp == BI_PNG) {
        if (bi_clr_used != 0u && lnv_mul_overflow_size((size_t)bi_clr_used, 4u, &pal_sz)) {
            return p != NULL ? lnv_platform_fail_(p, LNV_ERR_INVALID_DATA, "%s: DIB palette size overflow", fn)
                             : LNV_ERR_INVALID_DATA;
        }
    } else {
        return p != NULL ? lnv_platform_fail_(p, LNV_ERR_INVALID_DATA, "%s: unknown DIB compression %u",
                                              fn, (unsigned)bi_comp)
                         : LNV_ERR_INVALID_DATA;
    }
    if (lnv_add_overflow_size(mask_sz, pal_sz, &color_table_sz) || color_table_sz > rem ||
        lnv_add_overflow_size((size_t)bi_size, color_table_sz, &prefix_sz)) {
        return p != NULL ? lnv_platform_fail_(p, LNV_ERR_INVALID_DATA,
                                              "%s: DIB bitfields/palette exceeds payload bounds", fn)
                         : LNV_ERR_INVALID_DATA;
    }
    if (out_bi_size != NULL) *out_bi_size = bi_size;
    *out_prefix_size = prefix_sz;
    return LNV_OK;
}

/* Strip 14-byte BITMAPFILEHEADER (and any gap before bfOffBits) from an image/bmp payload and
 * allocate a compact CF_DIB or CF_DIBV5 HGLOBAL. Reports the compact BMP size (14 + compact DIB)
 * for sidecar recording. */
static LnvResult lnv_win32_clip_bmp_to_hglobal_(LnvPlatform *p, const uint8_t *bmp, size_t bmp_size,
                                                UINT *out_fmt, HGLOBAL *out_hmem,
                                                size_t *out_exact_bmp_size)
{
    uint32_t bi_size = 0u;
    uint32_t bf_off_bits;
    const uint8_t *raw_dib;
    size_t raw_dib_size;
    size_t dib_prefix = 0u;
    size_t compact_off = 0u;
    size_t pixel_size = 0u;
    size_t compact_dib_size = 0u;
    size_t compact_bmp_size = 0u;
    HGLOBAL hMem;
    uint8_t *dst;
    LnvResult r;

    *out_fmt = 0u;
    *out_hmem = NULL;
    *out_exact_bmp_size = 0u;
    if (bmp == NULL || bmp_size < LNV_WIN32_CLIP_BMP_FILE_HDR_SIZE_ + LNV_WIN32_CLIP_DIB_MIN_HDR_SIZE_ ||
        bmp[0] != (uint8_t)'B' || bmp[1] != (uint8_t)'M') {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_DATA,
                                  "lnv_platform_clipboard_set_data: image/bmp lacks a valid 14-byte BM header + DIB");
    }
    raw_dib = bmp + LNV_WIN32_CLIP_BMP_FILE_HDR_SIZE_;
    raw_dib_size = bmp_size - LNV_WIN32_CLIP_BMP_FILE_HDR_SIZE_;
    r = lnv_win32_clip_dib_prefix_size_(p, raw_dib, raw_dib_size, "lnv_platform_clipboard_set_data",
                                        &bi_size, &dib_prefix);
    if (r != LNV_OK) return r;

    if (lnv_add_overflow_size(LNV_WIN32_CLIP_BMP_FILE_HDR_SIZE_, dib_prefix, &compact_off)) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_DATA,
                                  "lnv_platform_clipboard_set_data: image/bmp compact offset overflow");
    }
    bf_off_bits = lnv_win32_clip_rd_u32_(bmp + 10u);
    if ((size_t)bf_off_bits < compact_off || (size_t)bf_off_bits > bmp_size) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_DATA,
                                  "lnv_platform_clipboard_set_data: image/bmp has invalid bfOffBits %u (compact=%zu, size=%zu)",
                                  (unsigned)bf_off_bits, compact_off, bmp_size);
    }

    pixel_size = bmp_size - (size_t)bf_off_bits;
    if (lnv_add_overflow_size(dib_prefix, pixel_size, &compact_dib_size) ||
        lnv_add_overflow_size(LNV_WIN32_CLIP_BMP_FILE_HDR_SIZE_, compact_dib_size, &compact_bmp_size)) {
        return lnv_platform_fail_(p, LNV_ERR_OVERFLOW,
                                  "lnv_platform_clipboard_set_data: compact DIB size overflow");
    }

    hMem = GlobalAlloc(GMEM_MOVEABLE, compact_dib_size);
    if (hMem == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_clipboard_set_data: GlobalAlloc failed");
    }
    dst = (uint8_t *)GlobalLock(hMem);
    if (dst == NULL) {
        GlobalFree(hMem);
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_clipboard_set_data: GlobalLock failed");
    }
    memcpy(dst, raw_dib, dib_prefix);
    if (pixel_size > 0u) {
        memcpy(dst + dib_prefix, bmp + (size_t)bf_off_bits, pixel_size);
    }
    GlobalUnlock(hMem);

    *out_fmt = (bi_size >= LNV_WIN32_CLIP_DIBV5_HDR_SIZE_) ? (UINT)CF_DIBV5 : (UINT)CF_DIB;
    *out_hmem = hMem;
    *out_exact_bmp_size = compact_bmp_size;
    return LNV_OK;
}

typedef struct LnvWin32ClipPrepared_ {
    UINT fmt;
    HGLOBAL hmem;
} LnvWin32ClipPrepared_;

static void lnv_win32_clip_free_prepared_(LnvWin32ClipPrepared_ *arr, uint32_t n)
{
    uint32_t i;
    for (i = 0u; i < n; ++i) {
        if (arr[i].hmem != NULL) {
            GlobalFree(arr[i].hmem);
            arr[i].hmem = NULL;
        }
    }
}

/* Query the private sidecar ("Lunivect.ClipboardLengths.v1") while clipboard is open. */
static bool lnv_win32_clip_sidecar_lookup_(const char *canon, size_t canon_len,
                                           uint64_t *out_exact_size, uint16_t *out_flags)
{
    UINT sc_fmt = lnv_win32_clip_fmt_sidecar_();
    HANDLE hMem;
    size_t mem_sz;
    const uint8_t *buf;
    uint32_t magic, count, i;
    size_t off;

    if (sc_fmt == 0u || !IsClipboardFormatAvailable(sc_fmt)) return false;
    hMem = GetClipboardData(sc_fmt);
    if (hMem == NULL) return false;
    mem_sz = GlobalSize(hMem);
    if (mem_sz < 8u) return false;
    buf = (const uint8_t *)GlobalLock(hMem);
    if (buf == NULL) return false;

    magic = lnv_win32_clip_rd_u32_(buf);
    count = lnv_win32_clip_rd_u32_(buf + 4u);
    if (magic != LNV_WIN32_CLIP_SIDECAR_MAGIC_ || count > LNV_CLIPBOARD_MAX_MIME_TYPES) {
        GlobalUnlock(hMem);
        return false;
    }
    off = 8u;
    for (i = 0u; i < count; ++i) {
        uint16_t mlen, flags;
        uint64_t exact_sz;
        size_t next_off = 0u;
        if (mem_sz - off < 12u) break;
        mlen = lnv_win32_clip_rd_u16_(buf + off);
        flags = lnv_win32_clip_rd_u16_(buf + off + 2u);
        exact_sz = lnv_win32_clip_rd_u64_(buf + off + 4u);
        off += 12u;
        if (lnv_add_overflow_size(off, (size_t)mlen, &next_off) || next_off > mem_sz) break;
        if ((size_t)mlen == canon_len && memcmp(buf + off, canon, canon_len) == 0) {
            if (out_exact_size != NULL) *out_exact_size = exact_sz;
            if (out_flags != NULL) *out_flags = flags;
            GlobalUnlock(hMem);
            return true;
        }
        off = next_off;
    }
    GlobalUnlock(hMem);
    return false;
}

LnvResult lnv_win32_clipboard_set_data_(LnvPlatform *p, const LnvClipboardItem *items, uint32_t count)
{
    /* +1 slot for the exact-length sidecar format */
    LnvWin32ClipPrepared_ prepared[LNV_CLIPBOARD_MAX_MIME_TYPES + 1u];
    uint32_t prep_count = 0u;
    uint32_t i;
    bool has_unicode_text = false;
    bool has_dib = false;
    bool dib_is_v5 = false;
    size_t bmp_exact_size = 0u;
    size_t sidecar_bytes = 8u;
    uint32_t sidecar_count = 0u;
    LnvResult r;

    memset(prepared, 0, sizeof(prepared));

    /* Phase 1: pre-allocate & convert ALL HGLOBALs before touching OpenClipboard / EmptyClipboard. */
    for (i = 0u; i < count; ++i) {
        char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
        size_t clen = 0u;
        size_t rec_sz = 0u;
        UINT fmt = 0u;
        HGLOBAL hMem = NULL;

        (void)lnv_platform_mime_canonicalize_(items[i].mime_type, canon, &clen);
        if (lnv_add_overflow_size(12u, clen, &rec_sz) ||
            lnv_add_overflow_size(sidecar_bytes, rec_sz, &sidecar_bytes)) {
            lnv_win32_clip_free_prepared_(prepared, prep_count);
            return lnv_platform_fail_(p, LNV_ERR_OVERFLOW, "lnv_platform_clipboard_set_data: sidecar overflow");
        }
        sidecar_count++;

        if (lnv_platform_mime_is_plain_utf8_(canon)) {
            /* Both text/plain and text/plain;charset=utf-8 map to CF_UNICODETEXT; write once. */
            if (has_unicode_text) continue;
            r = lnv_win32_clip_utf8_to_hglobal_(p, items[i].data, items[i].size, &hMem);
            if (r != LNV_OK) {
                lnv_win32_clip_free_prepared_(prepared, prep_count);
                return r;
            }
            fmt = CF_UNICODETEXT;
            has_unicode_text = true;
        } else if (strcmp(canon, "image/bmp") == 0) {
            if (has_dib) continue;
            r = lnv_win32_clip_bmp_to_hglobal_(p, items[i].data, items[i].size, &fmt, &hMem, &bmp_exact_size);
            if (r != LNV_OK) {
                lnv_win32_clip_free_prepared_(prepared, prep_count);
                return r;
            }
            has_dib = true;
            dib_is_v5 = (fmt == CF_DIBV5);
        } else if (strcmp(canon, "image/png") == 0) {
            fmt = lnv_win32_clip_fmt_png_();
            if (fmt == 0u) {
                lnv_win32_clip_free_prepared_(prepared, prep_count);
                return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_clipboard_set_data: RegisterClipboardFormat(PNG) failed");
            }
            hMem = lnv_win32_clip_alloc_bytes_(items[i].data, items[i].size, items[i].size == 0u);
            if (hMem == NULL) {
                lnv_win32_clip_free_prepared_(prepared, prep_count);
                return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_clipboard_set_data: GlobalAlloc failed");
            }
        } else {
            fmt = RegisterClipboardFormatA(canon);
            if (fmt == 0u) {
                lnv_win32_clip_free_prepared_(prepared, prep_count);
                return lnv_platform_fail_(p, LNV_ERR_IO,
                                          "lnv_platform_clipboard_set_data: RegisterClipboardFormatA('%s') failed",
                                          canon);
            }
            hMem = lnv_win32_clip_alloc_bytes_(items[i].data, items[i].size, items[i].size == 0u);
            if (hMem == NULL) {
                lnv_win32_clip_free_prepared_(prepared, prep_count);
                return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_clipboard_set_data: GlobalAlloc failed");
            }
        }
        prepared[prep_count].fmt = fmt;
        prepared[prep_count].hmem = hMem;
        prep_count++;
    }

    /* Build exact-length sidecar HGLOBAL. */
    {
        UINT sc_fmt = lnv_win32_clip_fmt_sidecar_();
        HGLOBAL hSc;
        uint8_t *sc_dst;
        size_t off = 8u;
        if (sc_fmt == 0u) {
            lnv_win32_clip_free_prepared_(prepared, prep_count);
            return lnv_platform_fail_(p, LNV_ERR_IO,
                                      "lnv_platform_clipboard_set_data: RegisterClipboardFormat(sidecar) failed");
        }
        hSc = GlobalAlloc(GMEM_MOVEABLE, sidecar_bytes);
        if (hSc == NULL) {
            lnv_win32_clip_free_prepared_(prepared, prep_count);
            return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_clipboard_set_data: GlobalAlloc failed");
        }
        sc_dst = (uint8_t *)GlobalLock(hSc);
        if (sc_dst == NULL) {
            GlobalFree(hSc);
            lnv_win32_clip_free_prepared_(prepared, prep_count);
            return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_clipboard_set_data: GlobalLock failed");
        }
        lnv_win32_clip_wr_u32_(sc_dst, LNV_WIN32_CLIP_SIDECAR_MAGIC_);
        lnv_win32_clip_wr_u32_(sc_dst + 4u, sidecar_count);
        for (i = 0u; i < count; ++i) {
            char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
            size_t clen = 0u;
            uint16_t flags = (items[i].size == 0u) ? (uint16_t)LNV_WIN32_CLIP_FLAG_EMPTY_PLACE_ : 0u;
            uint64_t record_size = (uint64_t)items[i].size;
            (void)lnv_platform_mime_canonicalize_(items[i].mime_type, canon, &clen);
            if (strcmp(canon, "image/bmp") == 0) {
                if (dib_is_v5) flags |= (uint16_t)LNV_WIN32_CLIP_FLAG_DIBV5_;
                record_size = (uint64_t)bmp_exact_size;
            }
            lnv_win32_clip_wr_u16_(sc_dst + off, (uint16_t)clen);
            lnv_win32_clip_wr_u16_(sc_dst + off + 2u, flags);
            lnv_win32_clip_wr_u64_(sc_dst + off + 4u, record_size);
            memcpy(sc_dst + off + 12u, canon, clen);
            off += 12u + clen;
        }
        GlobalUnlock(hSc);
        prepared[prep_count].fmt = sc_fmt;
        prepared[prep_count].hmem = hSc;
        prep_count++;
    }

    /* Phase 2: open clipboard, empty once, publish all pre-allocated handles eagerly. */
    r = lnv_win32_clip_open_(p, "lnv_platform_clipboard_set_data");
    if (r != LNV_OK) {
        lnv_win32_clip_free_prepared_(prepared, prep_count);
        return r;
    }
    if (!EmptyClipboard()) {
        DWORD err = GetLastError();
        CloseClipboard();
        lnv_win32_clip_free_prepared_(prepared, prep_count);
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_clipboard_set_data: EmptyClipboard failed (err=%lu)",
                                  (unsigned long)err);
    }
    for (i = 0u; i < prep_count; ++i) {
        bool injected_fail = (p->win32_clip_fail_at_for_test != 0u && (i + 1u) == p->win32_clip_fail_at_for_test);
        if (injected_fail || SetClipboardData(prepared[i].fmt, prepared[i].hmem) == NULL) {
            DWORD err = injected_fail ? (DWORD)ERROR_GEN_FAILURE : GetLastError();
            /* Clear any previously published formats from this batch so other processes never observe
             * a partial clipboard without its sidecar (KI-404). */
            (void)EmptyClipboard();
            CloseClipboard();
            lnv_win32_clip_free_prepared_(prepared, prep_count);
            return lnv_platform_fail_(p, LNV_ERR_IO,
                                      "lnv_platform_clipboard_set_data: SetClipboardData(fmt=%u) failed (err=%lu)",
                                      (unsigned)prepared[i].fmt, (unsigned long)err);
        }
        /* Ownership transferred to Windows upon SetClipboardData success. */
        prepared[i].hmem = NULL;
    }
    CloseClipboard();
    return LNV_OK;
}

static LnvResult lnv_win32_clip_read_text_open_(LnvPlatform *p, uint8_t **out_data, size_t *out_size, bool fail_on_missing)
{
    if (IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        HANDLE hMem = GetClipboardData(CF_UNICODETEXT);
        size_t mem_bytes, max_wchars, wlen = 0u;
        const WCHAR *wstr;
        int utf8_len;
        uint8_t *buf;
        if (hMem == NULL) {
            return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_clipboard_get_data: GetClipboardData(CF_UNICODETEXT) failed");
        }
        mem_bytes = GlobalSize(hMem);
        if (mem_bytes < sizeof(WCHAR)) {
            *out_data = NULL;
            *out_size = 0u;
            return LNV_OK;
        }
        wstr = (const WCHAR *)GlobalLock(hMem);
        if (wstr == NULL) {
            return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_clipboard_get_data: GlobalLock(CF_UNICODETEXT) failed");
        }
        max_wchars = mem_bytes / sizeof(WCHAR);
        {
            /* Bound scan to LNV_CLIPBOARD_MAX_BYTES + 1: each non-NUL UTF-16 unit yields >= 1 UTF-8 byte (35#2). */
            size_t scan_limit = (size_t)LNV_CLIPBOARD_MAX_BYTES + 1u;
            if (max_wchars < scan_limit) scan_limit = max_wchars;
            while (wlen < scan_limit && wstr[wlen] != (WCHAR)0) ++wlen;
        }
        if (wlen == 0u) {
            GlobalUnlock(hMem);
            *out_data = NULL;
            *out_size = 0u;
            return LNV_OK;
        }
        if (wlen > (size_t)LNV_CLIPBOARD_MAX_BYTES || wlen > (size_t)INT_MAX) {
            GlobalUnlock(hMem);
            return lnv_platform_fail_(p, LNV_ERR_LIMIT_EXCEEDED,
                                      "lnv_platform_clipboard_get_data: CF_UNICODETEXT exceeds %u byte limit",
                                      (unsigned)LNV_CLIPBOARD_MAX_BYTES);
        }
        utf8_len = WideCharToMultiByte(CP_UTF8, 0, wstr, (int)wlen, NULL, 0, NULL, NULL);
        if (utf8_len <= 0) {
            GlobalUnlock(hMem);
            return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_clipboard_get_data: WideCharToMultiByte failed");
        }
        if ((size_t)utf8_len > (size_t)LNV_CLIPBOARD_MAX_BYTES) {
            GlobalUnlock(hMem);
            return lnv_platform_fail_(p, LNV_ERR_LIMIT_EXCEEDED,
                                      "lnv_platform_clipboard_get_data: text (%d bytes) exceeds %u byte limit",
                                      utf8_len, (unsigned)LNV_CLIPBOARD_MAX_BYTES);
        }
        buf = (uint8_t *)lnv_platform_clip_alloc_(p, (size_t)utf8_len, 1u);
        if (buf == NULL) {
            GlobalUnlock(hMem);
            return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_clipboard_get_data: out of memory");
        }
        if (WideCharToMultiByte(CP_UTF8, 0, wstr, (int)wlen, (char *)buf, utf8_len, NULL, NULL) != utf8_len) {
            GlobalUnlock(hMem);
            lnv_platform_clipboard_free(p, buf);
            return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_clipboard_get_data: WideCharToMultiByte failed");
        }
        GlobalUnlock(hMem);
        *out_data = buf;
        *out_size = (size_t)utf8_len;
        return LNV_OK;
    }
    if (IsClipboardFormatAvailable(CF_TEXT)) {
        HANDLE hMem = GetClipboardData(CF_TEXT);
        size_t mem_bytes, alen = 0u, wbytes = 0u;
        const char *astr;
        int wlen, utf8_len;
        WCHAR *wbuf;
        uint8_t *buf;
        if (hMem == NULL) {
            return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_clipboard_get_data: GetClipboardData(CF_TEXT) failed");
        }
        mem_bytes = GlobalSize(hMem);
        if (mem_bytes == 0u) {
            *out_data = NULL;
            *out_size = 0u;
            return LNV_OK;
        }
        astr = (const char *)GlobalLock(hMem);
        if (astr == NULL) {
            return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_clipboard_get_data: GlobalLock(CF_TEXT) failed");
        }
        while (alen < mem_bytes && astr[alen] != '\0') ++alen;
        if (alen == 0u) {
            GlobalUnlock(hMem);
            *out_data = NULL;
            *out_size = 0u;
            return LNV_OK;
        }
        if (alen > (size_t)INT_MAX) {
            GlobalUnlock(hMem);
            return lnv_platform_fail_(p, LNV_ERR_LIMIT_EXCEEDED, "lnv_platform_clipboard_get_data: CF_TEXT exceeds INT_MAX");
        }
        wlen = MultiByteToWideChar(CP_ACP, 0, astr, (int)alen, NULL, 0);
        if (wlen <= 0) {
            GlobalUnlock(hMem);
            return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_clipboard_get_data: CP_ACP decode failed");
        }
        if ((size_t)wlen > (size_t)LNV_CLIPBOARD_MAX_BYTES) {
            GlobalUnlock(hMem);
            return lnv_platform_fail_(p, LNV_ERR_LIMIT_EXCEEDED,
                                      "lnv_platform_clipboard_get_data: CF_TEXT exceeds %u byte limit",
                                      (unsigned)LNV_CLIPBOARD_MAX_BYTES);
        }
        if (lnv_mul_overflow_size((size_t)wlen, sizeof(WCHAR), &wbytes)) {
            GlobalUnlock(hMem);
            return lnv_platform_fail_(p, LNV_ERR_LIMIT_EXCEEDED, "lnv_platform_clipboard_get_data: CF_TEXT size overflow");
        }
        wbuf = (WCHAR *)lnv_alloc(p->allocator, wbytes, LNV_ALIGNOF(WCHAR));
        if (wbuf == NULL) {
            GlobalUnlock(hMem);
            return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_clipboard_get_data: out of memory");
        }
        if (MultiByteToWideChar(CP_ACP, 0, astr, (int)alen, wbuf, wlen) != wlen) {
            lnv_free(p->allocator, wbuf, wbytes, LNV_ALIGNOF(WCHAR));
            GlobalUnlock(hMem);
            return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_clipboard_get_data: CP_ACP decode failed");
        }
        GlobalUnlock(hMem);
        utf8_len = WideCharToMultiByte(CP_UTF8, 0, wbuf, wlen, NULL, 0, NULL, NULL);
        if (utf8_len <= 0 || (size_t)utf8_len > (size_t)LNV_CLIPBOARD_MAX_BYTES) {
            lnv_free(p->allocator, wbuf, wbytes, LNV_ALIGNOF(WCHAR));
            return lnv_platform_fail_(p, utf8_len <= 0 ? LNV_ERR_IO : LNV_ERR_LIMIT_EXCEEDED,
                                      "lnv_platform_clipboard_get_data: UTF-8 conversion failed or exceeded limit");
        }
        buf = (uint8_t *)lnv_platform_clip_alloc_(p, (size_t)utf8_len, 1u);
        if (buf == NULL) {
            lnv_free(p->allocator, wbuf, wbytes, LNV_ALIGNOF(WCHAR));
            return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_clipboard_get_data: out of memory");
        }
        if (WideCharToMultiByte(CP_UTF8, 0, wbuf, wlen, (char *)buf, utf8_len, NULL, NULL) != utf8_len) {
            lnv_free(p->allocator, wbuf, wbytes, LNV_ALIGNOF(WCHAR));
            lnv_platform_clipboard_free(p, buf);
            return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_clipboard_get_data: UTF-8 conversion failed");
        }
        lnv_free(p->allocator, wbuf, wbytes, LNV_ALIGNOF(WCHAR));
        *out_data = buf;
        *out_size = (size_t)utf8_len;
        return LNV_OK;
    }
    if (!fail_on_missing) {
        *out_data = NULL;
        *out_size = 0u;
        return LNV_ERR_NOT_FOUND;
    }
    return lnv_platform_fail_(p, LNV_ERR_NOT_FOUND, "lnv_platform_clipboard_get_data: text format is not on the clipboard");
}

static LnvResult lnv_win32_clip_read_bmp_open_(LnvPlatform *p, uint8_t **out_data, size_t *out_size)
{
    UINT fmt = 0u;
    UINT alt_fmt = 0u;
    HANDLE hMem;
    size_t mem_sz, dib_sz, bmp_sz = 0u, dib_prefix = 0u, off_bits = 0u;
    uint64_t sc_exact = 0ull;
    uint16_t sc_flags = 0u;
    bool has_sc = lnv_win32_clip_sidecar_lookup_("image/bmp", 9u, &sc_exact, &sc_flags);
    const uint8_t *dib;
    uint8_t *bmp;
    LnvResult r;

    /* Windows auto-synthesizes CF_DIBV5 from CF_DIB (and vice versa). When our sidecar is present,
     * prefer the exact DIB format that was originally written so exact-size metadata matches it.
     * For external apps, pick whichever of CF_DIB / CF_DIBV5 appears first in EnumClipboardFormats
     * (native format precedes synthesized format) to avoid lossy OS conversion. */
    if (has_sc) {
        UINT preferred = ((sc_flags & LNV_WIN32_CLIP_FLAG_DIBV5_) != 0u) ? (UINT)CF_DIBV5 : (UINT)CF_DIB;
        UINT fallback = (preferred == CF_DIBV5) ? (UINT)CF_DIB : (UINT)CF_DIBV5;
        if (IsClipboardFormatAvailable(preferred)) {
            fmt = preferred;
            if (IsClipboardFormatAvailable(fallback)) alt_fmt = fallback;
        } else if (IsClipboardFormatAvailable(fallback)) {
            fmt = fallback;
            has_sc = false;
        }
    } else {
        UINT cur = 0u;
        uint32_t iters = 0u;
        while (iters < LNV_WIN32_CLIP_MAX_ENUM_ && (cur = EnumClipboardFormats(cur)) != 0u) {
            iters++;
            if (cur == CF_DIBV5 || cur == CF_DIB) {
                fmt = cur;
                alt_fmt = (cur == CF_DIBV5) ? (UINT)CF_DIB : (UINT)CF_DIBV5;
                if (!IsClipboardFormatAvailable(alt_fmt)) alt_fmt = 0u;
                break;
            }
        }
        if (fmt == 0u) {
            if (IsClipboardFormatAvailable(CF_DIBV5)) {
                fmt = CF_DIBV5;
                if (IsClipboardFormatAvailable(CF_DIB)) alt_fmt = CF_DIB;
            } else if (IsClipboardFormatAvailable(CF_DIB)) {
                fmt = CF_DIB;
            }
        }
    }
    if (fmt == 0u) {
        return lnv_platform_fail_(p, LNV_ERR_NOT_FOUND, "lnv_platform_clipboard_get_data: image/bmp is not on the clipboard");
    }

    hMem = GetClipboardData(fmt);
    if (hMem == NULL && alt_fmt != 0u) {
        fmt = alt_fmt;
        has_sc = false;
        hMem = GetClipboardData(fmt);
    }
    if (hMem == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_clipboard_get_data: GetClipboardData(DIB) failed");
    }
    mem_sz = GlobalSize(hMem);
    dib_sz = mem_sz;
    if (has_sc &&
        sc_exact >= (uint64_t)(LNV_WIN32_CLIP_BMP_FILE_HDR_SIZE_ + LNV_WIN32_CLIP_DIB_MIN_HDR_SIZE_)) {
        uint64_t exact_dib = sc_exact - (uint64_t)LNV_WIN32_CLIP_BMP_FILE_HDR_SIZE_;
        if (exact_dib <= (uint64_t)mem_sz) dib_sz = (size_t)exact_dib;
    }
    if (dib_sz < LNV_WIN32_CLIP_DIB_MIN_HDR_SIZE_) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_DATA, "lnv_platform_clipboard_get_data: DIB payload too small");
    }
    if (lnv_add_overflow_size(dib_sz, LNV_WIN32_CLIP_BMP_FILE_HDR_SIZE_, &bmp_sz) ||
        bmp_sz > (size_t)LNV_CLIPBOARD_MAX_BYTES) {
        return lnv_platform_fail_(p, LNV_ERR_LIMIT_EXCEEDED,
                                  "lnv_platform_clipboard_get_data: reconstructed BMP exceeds %u byte limit",
                                  (unsigned)LNV_CLIPBOARD_MAX_BYTES);
    }
    dib = (const uint8_t *)GlobalLock(hMem);
    if (dib == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_clipboard_get_data: GlobalLock(DIB) failed");
    }
    r = lnv_win32_clip_dib_prefix_size_(p, dib, dib_sz, "lnv_platform_clipboard_get_data", NULL, &dib_prefix);
    if (r != LNV_OK) {
        GlobalUnlock(hMem);
        return r;
    }
    if (lnv_add_overflow_size(LNV_WIN32_CLIP_BMP_FILE_HDR_SIZE_, dib_prefix, &off_bits) || off_bits > bmp_sz) {
        GlobalUnlock(hMem);
        return lnv_platform_fail_(p, LNV_ERR_INVALID_DATA,
                                  "lnv_platform_clipboard_get_data: reconstructed BMP bfOffBits out of bounds");
    }

    bmp = (uint8_t *)lnv_platform_clip_alloc_(p, bmp_sz, 1u);
    if (bmp == NULL) {
        GlobalUnlock(hMem);
        return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_clipboard_get_data: out of memory");
    }
    bmp[0] = (uint8_t)'B';
    bmp[1] = (uint8_t)'M';
    lnv_win32_clip_wr_u32_(bmp + 2u, (uint32_t)bmp_sz);
    lnv_win32_clip_wr_u16_(bmp + 6u, 0u);
    lnv_win32_clip_wr_u16_(bmp + 8u, 0u);
    lnv_win32_clip_wr_u32_(bmp + 10u, (uint32_t)off_bits);
    memcpy(bmp + LNV_WIN32_CLIP_BMP_FILE_HDR_SIZE_, dib, dib_sz);
    GlobalUnlock(hMem);
    *out_data = bmp;
    *out_size = bmp_sz;
    return LNV_OK;
}

/* Enumerate currently present clipboard formats without calling RegisterClipboardFormatA,
 * avoiding permanent exhaustion of the session-global atom table on read/query paths (35#5). */
static UINT lnv_win32_clip_find_open_fmt_(const char *canon)
{
    UINT fmt = 0u;
    uint32_t iters = 0u;
    while (iters < LNV_WIN32_CLIP_MAX_ENUM_ && (fmt = EnumClipboardFormats(fmt)) != 0u) {
        char name[LNV_CLIPBOARD_MAX_MIME_LEN + 2u];
        char fcanon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
        int n;
        iters++;
        n = GetClipboardFormatNameA(fmt, name, (int)sizeof(name));
        if (n > 0 && (size_t)n <= LNV_CLIPBOARD_MAX_MIME_LEN) {
            name[n] = '\0';
            if (lnv_platform_mime_canonicalize_(name, fcanon, NULL) && _stricmp(fcanon, canon) == 0) {
                return fmt;
            }
        }
    }
    return 0u;
}

LnvResult lnv_win32_clipboard_get_data_(LnvPlatform *p, const char *mime_type, uint8_t **out_data, size_t *out_size)
{
    char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    size_t clen = 0u;
    LnvResult r;
    if (!lnv_platform_mime_canonicalize_(mime_type, canon, &clen)) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "lnv_platform_clipboard_get_data: invalid MIME type");
    }

    r = lnv_win32_clip_open_(p, "lnv_platform_clipboard_get_data");
    if (r != LNV_OK) return r;

    if (lnv_platform_mime_is_plain_utf8_(canon)) {
        r = lnv_win32_clip_read_text_open_(p, out_data, out_size, true);
        CloseClipboard();
        return r;
    }
    if (strcmp(canon, "image/bmp") == 0) {
        r = lnv_win32_clip_read_bmp_open_(p, out_data, out_size);
        CloseClipboard();
        return r;
    }

    {
        UINT fmt = (strcmp(canon, "image/png") == 0) ? lnv_win32_clip_fmt_png_() : lnv_win32_clip_find_open_fmt_(canon);
        HANDLE hMem;
        size_t mem_sz, exact_sz;
        uint64_t sc_exact = 0ull;
        uint16_t sc_flags = 0u;
        const uint8_t *raw;
        uint8_t *buf;

        if (fmt == 0u || !IsClipboardFormatAvailable(fmt)) {
            CloseClipboard();
            return lnv_platform_fail_(p, LNV_ERR_NOT_FOUND,
                                      "lnv_platform_clipboard_get_data: format '%s' is not on the clipboard",
                                      mime_type);
        }
        hMem = GetClipboardData(fmt);
        if (hMem == NULL) {
            CloseClipboard();
            return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_clipboard_get_data: GetClipboardData failed");
        }
        mem_sz = GlobalSize(hMem);
        exact_sz = mem_sz;
        if (lnv_win32_clip_sidecar_lookup_(canon, clen, &sc_exact, &sc_flags)) {
            if (sc_exact == 0ull || (sc_flags & LNV_WIN32_CLIP_FLAG_EMPTY_PLACE_) != 0u) {
                CloseClipboard();
                *out_data = NULL;
                *out_size = 0u;
                return LNV_OK;
            }
            if (sc_exact <= (uint64_t)mem_sz) {
                exact_sz = (size_t)sc_exact;
            }
        }
        if (exact_sz > (size_t)LNV_CLIPBOARD_MAX_BYTES) {
            CloseClipboard();
            return lnv_platform_fail_(p, LNV_ERR_LIMIT_EXCEEDED,
                                      "lnv_platform_clipboard_get_data: payload (%zu bytes) exceeds %u byte limit",
                                      exact_sz, (unsigned)LNV_CLIPBOARD_MAX_BYTES);
        }
        if (exact_sz == 0u) {
            CloseClipboard();
            *out_data = NULL;
            *out_size = 0u;
            return LNV_OK;
        }
        raw = (const uint8_t *)GlobalLock(hMem);
        if (raw == NULL) {
            CloseClipboard();
            return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_clipboard_get_data: GlobalLock failed");
        }
        buf = (uint8_t *)lnv_platform_clip_alloc_(p, exact_sz, 1u);
        if (buf == NULL) {
            GlobalUnlock(hMem);
            CloseClipboard();
            return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_clipboard_get_data: out of memory");
        }
        memcpy(buf, raw, exact_sz);
        GlobalUnlock(hMem);
        CloseClipboard();
        *out_data = buf;
        *out_size = exact_sz;
        return LNV_OK;
    }
}

bool lnv_win32_clipboard_has_format_(LnvPlatform *p, const char *mime_type)
{
    char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    UINT fmt;
    HWND hwnd;
    if (!lnv_platform_mime_canonicalize_(mime_type, canon, NULL)) return false;
    if (lnv_platform_mime_is_plain_utf8_(canon)) {
        return IsClipboardFormatAvailable(CF_UNICODETEXT) != 0 || IsClipboardFormatAvailable(CF_TEXT) != 0;
    }
    if (strcmp(canon, "image/bmp") == 0) {
        return IsClipboardFormatAvailable(CF_DIBV5) != 0 || IsClipboardFormatAvailable(CF_DIB) != 0;
    }
    if (strcmp(canon, "image/png") == 0) {
        fmt = lnv_win32_clip_fmt_png_();
        return fmt != 0u && IsClipboardFormatAvailable(fmt) != 0;
    }
    hwnd = lnv_win32_clip_ensure_hwnd_(p);
    if (hwnd == NULL || !OpenClipboard(hwnd)) return false;
    fmt = lnv_win32_clip_find_open_fmt_(canon);
    CloseClipboard();
    return fmt != 0u;
}

LnvResult lnv_win32_clipboard_list_formats_(LnvPlatform *p, LnvStrBuf *out_nul_separated, uint32_t *out_count)
{
    UINT sc_fmt = lnv_win32_clip_fmt_sidecar_();
    UINT png_fmt = lnv_win32_clip_fmt_png_();
    LnvClipListBuilder_ b;
    UINT fmt = 0u;
    uint32_t iters = 0u;
    LnvResult r;

    r = lnv_win32_clip_open_(p, "lnv_platform_clipboard_list_formats");
    if (r != LNV_OK) return r;

    lnv_platform_clip_list_init_(&b, out_nul_separated);
    while (iters < LNV_WIN32_CLIP_MAX_ENUM_ && (fmt = EnumClipboardFormats(fmt)) != 0u) {
        iters++;
        if (sc_fmt != 0u && fmt == sc_fmt) continue;
        if (fmt == CF_UNICODETEXT || fmt == CF_TEXT) {
            r = lnv_platform_clip_list_add_(&b, "text/plain;charset=utf-8");
            if (r == LNV_OK) r = lnv_platform_clip_list_add_(&b, "text/plain");
        } else if (fmt == CF_DIB || fmt == CF_DIBV5) {
            r = lnv_platform_clip_list_add_(&b, "image/bmp");
        } else if (png_fmt != 0u && fmt == png_fmt) {
            r = lnv_platform_clip_list_add_(&b, "image/png");
        } else {
            char name[LNV_CLIPBOARD_MAX_MIME_LEN + 2u];
            int n = GetClipboardFormatNameA(fmt, name, (int)sizeof(name));
            if (n > 0 && (size_t)n <= LNV_CLIPBOARD_MAX_MIME_LEN) {
                name[n] = '\0';
                if (strchr(name, '/') != NULL) {
                    r = lnv_platform_clip_list_add_(&b, name);
                }
            }
        }
        if (r != LNV_OK) {
            CloseClipboard();
            return lnv_platform_fail_(p, r, "lnv_platform_clipboard_list_formats: out of memory");
        }
    }
    CloseClipboard();
    *out_count = b.count;
    return LNV_OK;
}

LnvResult lnv_win32_clipboard_clear_(LnvPlatform *p)
{
    LnvResult r = lnv_win32_clip_open_(p, "lnv_platform_clipboard_clear");
    if (r != LNV_OK) return r;
    if (!EmptyClipboard()) {
        DWORD err = GetLastError();
        CloseClipboard();
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_clipboard_clear: EmptyClipboard failed (err=%lu)",
                                  (unsigned long)err);
    }
    CloseClipboard();
    return LNV_OK;
}

LnvResult lnv_win32_clipboard_set_text_(LnvPlatform *p, const char *utf8)
{
    LnvClipboardItem item;
    item.mime_type = "text/plain;charset=utf-8";
    item.data = (const uint8_t *)utf8;
    item.size = strlen(utf8);
    return lnv_win32_clipboard_set_data_(p, &item, 1u);
}

LnvResult lnv_win32_clipboard_get_text_(LnvPlatform *p, LnvStrBuf *out)
{
    uint8_t *data = NULL;
    size_t sz = 0u;
    LnvResult r;
    /* Legacy get_text contract (RFC-0002): empty / non-text clipboard returns LNV_OK without
     * logging an error or overwriting lnv_context_last_error(). */
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT) && !IsClipboardFormatAvailable(CF_TEXT)) {
        return LNV_OK;
    }
    r = lnv_win32_clip_open_(p, "lnv_platform_clipboard_get_text");
    if (r != LNV_OK) return r;
    r = lnv_win32_clip_read_text_open_(p, &data, &sz, false);
    CloseClipboard();
    if (r == LNV_ERR_NOT_FOUND) return LNV_OK;
    if (r != LNV_OK) return r;
    if (data != NULL && sz > 0u) {
        r = lnv_strbuf_append(out, lnv_str_make((const char *)data, sz));
        lnv_platform_clipboard_free(p, data);
        if (r != LNV_OK) return lnv_platform_fail_(p, r, "lnv_platform_clipboard_get_text: out of memory");
    }
    return LNV_OK;
}

void lnv_win32_clipboard_destroy_(LnvPlatform *p)
{
    /* Destroy only our private HWND_MESSAGE owner window; NEVER clear the system clipboard. */
    if (p != NULL && p->win32_clip_hwnd != NULL) {
        (void)DestroyWindow((HWND)p->win32_clip_hwnd);
        p->win32_clip_hwnd = NULL;
    }
}

void lnv_win32_clip_set_fail_at_for_test_(LnvPlatform *p, uint32_t one_based_index)
{
    if (p != NULL) p->win32_clip_fail_at_for_test = one_based_index;
}

#endif /* _WIN32 */
