/*
 * Lunivect Platform - native Win32 multi-format MIME clipboard (RFC-0026 §3, KI-404).
 * SPDX-License-Identifier: MIT
 *
 * Independent of SDL3 (modeled after raw_input_win32.c): writes all formats eagerly to the
 * Win32 clipboard via a lazy process-local HWND_MESSAGE owner window so payloads remain valid
 * after lnv_platform_destroy (and process exit), custom MIME types interoperate across processes
 * via RegisterClipboardFormatA, and zero-byte / exact byte lengths are preserved via a private
 * sidecar format ("Lunivect.ClipboardLengths.v1"). Which format stands for which type is in
 * win32_formats.c; content that is made when somebody asks for it is in clipboard_offer_win32.c.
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

#include "clipboard_win32.h"

#include <string.h>

#define LNV_WIN32_CLIP_SIDECAR_MAGIC_     0x314C434Cu /* "LCL1" */
#define LNV_WIN32_CLIP_MAX_ENUM_          4096u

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

HWND lnv_win32_clip_ensure_hwnd_(LnvPlatform *p)
{
    HWND hwnd;
    if (p->win32_clip_hwnd != NULL) return (HWND)p->win32_clip_hwnd;
    hwnd = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);
    if (hwnd != NULL) p->win32_clip_hwnd = (void *)hwnd;
    return hwnd;
}

LnvResult lnv_win32_clip_open_(LnvPlatform *p, uint32_t tries, const char *fn)
{
    HWND hwnd = lnv_win32_clip_ensure_hwnd_(p);
    const DWORD begin = GetTickCount();
    uint32_t attempt;
    DWORD last_err = 0u;
    if (hwnd == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_IO, "%s: CreateWindowExW(HWND_MESSAGE) failed (err=%lu)",
                                  fn, (unsigned long)GetLastError());
    }
    for (attempt = 0u; attempt < tries; ++attempt) {
        if (OpenClipboard(hwnd)) return LNV_OK;
        /* Capture last error immediately before Sleep and skip trailing sleep (35#10). */
        last_err = GetLastError();
        if (attempt + 1u < tries) {
            const uint32_t made = p->clip_made;
            /* Whoever has it open can be waiting for content that this thread has to make. */
            if (p->clip_wait != NULL) p->clip_wait(LNV_WIN32_CLIP_TRY_MS_);
            else Sleep(LNV_WIN32_CLIP_TRY_MS_);
            /* That one is not hanging, but reading: start to count again. Not for ever: this thread stops meanwhile, and that one can
             * take its time for each of up to 128 formats. */
            if (p->clip_made != made && GetTickCount() - begin < LNV_WIN32_CLIP_READING_MS_) attempt = 0u;
        }
    }
    return lnv_platform_fail_(p, LNV_ERR_BUSY, "%s: OpenClipboard busy after %u retries (err=%lu)",
                              fn, (unsigned)tries, (unsigned long)last_err);
}

/* ==== Exact lengths ================================================================================================ */

static bool lnv_win32_clip_ieq_(const uint8_t *a, const char *b, size_t len)
{
    size_t i;
    for (i = 0u; i < len; ++i) {
        unsigned char ca = a[i];
        unsigned char cb = (unsigned char)b[i];
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb) return false;
    }
    return true;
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
        if ((size_t)mlen == canon_len && lnv_win32_clip_ieq_(buf + off, canon, canon_len)) {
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

HGLOBAL lnv_win32_clip_lengths_(const LnvWin32ClipLength_ *lengths, uint32_t count, UINT *out_fmt)
{
    size_t bytes = 8u, off = 8u;
    HGLOBAL block;
    uint8_t *dst;
    uint32_t i;
    *out_fmt = lnv_win32_clip_fmt_sidecar_();
    if (*out_fmt == 0u) return NULL;
    for (i = 0u; i < count; ++i) bytes += 12u + strlen(lengths[i].type);
    block = GlobalAlloc(GMEM_MOVEABLE, bytes);
    dst = block != NULL ? (uint8_t *)GlobalLock(block) : NULL;
    if (dst == NULL) {
        if (block != NULL) GlobalFree(block);
        return NULL;
    }
    lnv_win32_clip_wr_u32_(dst, LNV_WIN32_CLIP_SIDECAR_MAGIC_);
    lnv_win32_clip_wr_u32_(dst + 4u, count);
    for (i = 0u; i < count; ++i) {
        const size_t len = strlen(lengths[i].type);
        lnv_win32_clip_wr_u16_(dst + off, (uint16_t)len);
        lnv_win32_clip_wr_u16_(dst + off + 2u, lengths[i].flags);
        lnv_win32_clip_wr_u64_(dst + off + 4u, lengths[i].size);
        memcpy(dst + off + 12u, lengths[i].type, len);
        off += 12u + len;
    }
    GlobalUnlock(block);
    return block;
}

/* ==== Writing ====================================================================================================== */

typedef struct LnvWin32ClipPrepared_ {
    UINT fmt;
    HGLOBAL hmem;
} LnvWin32ClipPrepared_;

typedef struct LnvWin32ClipBatch_ {
    LnvWin32ClipPrepared_ prepared[LNV_W32_FORMATS_PER_TYPE_ * LNV_CLIPBOARD_MAX_MIME_TYPES + 1u];   /* +1: the lengths */
    uint32_t count;
    LnvWin32ClipLength_ lengths[LNV_CLIPBOARD_MAX_MIME_TYPES];
    char types[LNV_CLIPBOARD_MAX_MIME_TYPES][LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
} LnvWin32ClipBatch_;

static void lnv_win32_clip_free_batch_(LnvPlatform *p, LnvWin32ClipBatch_ *b)
{
    uint32_t i;
    for (i = 0u; i < b->count; ++i) {
        if (b->prepared[i].hmem != NULL) GlobalFree(b->prepared[i].hmem);
    }
    lnv_free(p->allocator, b, sizeof(*b), LNV_ALIGNOF(LnvWin32ClipBatch_));
}

static bool lnv_win32_clip_batch_has_(const LnvWin32ClipBatch_ *b, UINT fmt)
{
    uint32_t i;
    for (i = 0u; i < b->count; ++i) {
        if (b->prepared[i].fmt == fmt) return true;
    }
    return false;
}

/* All blocks for one item. */
static LnvResult lnv_win32_clip_prepare_(LnvPlatform *p, LnvWin32ClipBatch_ *b, uint32_t index, const LnvClipboardItem *item)
{
    static const char fn[] = "lnv_platform_clipboard_set_data";
    LnvW32Format_ fmts[LNV_W32_FORMATS_PER_TYPE_];
    LnvWin32ClipLength_ *len = &b->lengths[index];
    char *type = b->types[index];
    uint32_t n, k;
    (void)lnv_platform_mime_canonicalize_(item->mime_type, type, NULL);
    len->type = type;
    len->size = (uint64_t)item->size;
    len->flags = item->size == 0u ? (uint16_t)LNV_WIN32_CLIP_FLAG_EMPTY_PLACE_ : 0u;
    n = lnv_w32_formats_of_(type, fmts);
    if (n == 0u) return lnv_platform_fail_(p, LNV_ERR_IO, "%s: Windows has no room for the name '%s'", fn, type);
    for (k = 0u; k < n; ++k) {
        const LnvW32Kind_ kind = fmts[k].kind;
        const char *why = NULL;
        HGLOBAL hmem = NULL;
        LnvResult r;
        if (kind == LNV_W32_DIB_ || kind == LNV_W32_DIBV5_) {
            /* Only the one that it is: Windows makes the other one when somebody asks. */
            uint32_t head = 0u;
            size_t prefix = 0u, pixels = 0u;
            if (lnv_clip_bmp_inspect_(item->data, item->size, &head, &prefix, &pixels, NULL) == LNV_OK) {
                if ((head >= 124u) != (kind == LNV_W32_DIBV5_)) continue;
                len->size = (uint64_t)(14u + prefix + (item->size - pixels));
                if (head >= 124u) len->flags |= (uint16_t)LNV_WIN32_CLIP_FLAG_DIBV5_;
            }
        }
        if (lnv_win32_clip_batch_has_(b, fmts[k].id)) continue;
        r = lnv_w32_encode_(p->clip_conv, kind, item->data, item->size, &hmem, &why);
        /* There is the list as it is, too: for names of other hosts, and for more than fits into CF_HDROP. */
        if ((r == LNV_ERR_UNSUPPORTED || r == LNV_ERR_LIMIT_EXCEEDED) && kind == LNV_W32_FILES_) continue;
        if (r != LNV_OK) return lnv_platform_fail_(p, r, "%s: '%s': %s", fn, type, why);
        b->prepared[b->count].fmt = fmts[k].id;
        b->prepared[b->count].hmem = hmem;
        b->count++;
    }
    return LNV_OK;
}

LnvResult lnv_win32_clipboard_set_data_(LnvPlatform *p, const LnvClipboardItem *items, uint32_t count)
{
    static const char fn[] = "lnv_platform_clipboard_set_data";
    LnvWin32ClipBatch_ *b = (LnvWin32ClipBatch_ *)lnv_alloc(p->allocator, sizeof(*b), LNV_ALIGNOF(LnvWin32ClipBatch_));
    LnvResult r = LNV_OK;
    uint32_t i;
    if (b == NULL) return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    memset(b, 0, sizeof(*b));

    /* Phase 1: pre-allocate & convert ALL HGLOBALs before touching OpenClipboard / EmptyClipboard. */
    for (i = 0u; i < count && r == LNV_OK; ++i) r = lnv_win32_clip_prepare_(p, b, i, &items[i]);
    if (r == LNV_OK) {
        LnvWin32ClipPrepared_ *last = &b->prepared[b->count];
        last->hmem = lnv_win32_clip_lengths_(b->lengths, count, &last->fmt);
        if (last->hmem == NULL) r = lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: no memory for the lengths", fn);
        else b->count++;
    }

    /* Phase 2: open clipboard, empty once, publish all pre-allocated handles eagerly. */
    if (r == LNV_OK) r = lnv_win32_clip_open_(p, LNV_WIN32_CLIP_TRIES_, fn);
    if (r != LNV_OK) {
        lnv_win32_clip_free_batch_(p, b);
        return r;
    }
    if (!EmptyClipboard()) {
        r = lnv_platform_fail_(p, LNV_ERR_IO, "%s: EmptyClipboard failed (err=%lu)", fn, (unsigned long)GetLastError());
    }
    for (i = 0u; i < b->count && r == LNV_OK; ++i) {
        bool injected_fail = (p->win32_clip_fail_at_for_test != 0u && (i + 1u) == p->win32_clip_fail_at_for_test);
        if (injected_fail || SetClipboardData(b->prepared[i].fmt, b->prepared[i].hmem) == NULL) {
            DWORD err = injected_fail ? (DWORD)ERROR_GEN_FAILURE : GetLastError();
            /* Clear any previously published formats from this batch so other processes never observe
             * a partial clipboard without its sidecar (KI-404). */
            (void)EmptyClipboard();
            r = lnv_platform_fail_(p, LNV_ERR_IO, "%s: SetClipboardData(fmt=%u) failed (err=%lu)", fn,
                                   (unsigned)b->prepared[i].fmt, (unsigned long)err);
        } else {
            b->prepared[i].hmem = NULL;   /* Windows owns it now */
        }
    }
    CloseClipboard();
    lnv_win32_clip_free_batch_(p, b);
    return r;
}

LnvResult lnv_win32_clipboard_set_text_(LnvPlatform *p, const char *utf8)
{
    LnvClipboardItem item;
    item.mime_type = "text/plain;charset=utf-8";
    item.data = (const uint8_t *)utf8;
    item.size = strlen(utf8);
    return lnv_win32_clipboard_set_data_(p, &item, 1u);
}

LnvResult lnv_win32_clipboard_clear_(LnvPlatform *p)
{
    LnvResult r = lnv_win32_clip_open_(p, LNV_WIN32_CLIP_TRIES_, "lnv_platform_clipboard_clear");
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

/* ==== Reading ====================================================================================================== */

LnvResult lnv_win32_clip_read_(const LnvClipConv_ *conv, const LnvAllocator *alloc, const char *want,
                               char out_type[LNV_CLIPBOARD_MAX_MIME_LEN + 1u], LnvW32Bytes_ *out, const char **out_why)
{
    LnvW32Format_ found[4];
    const size_t want_len = strlen(want);
    const bool any = want_len >= 2u && want[want_len - 2u] == '/' && want[want_len - 1u] == '*';
    char type[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    uint32_t n = 0u, i, iters = 0u;
    HGLOBAL block = NULL;
    size_t exact = SIZE_MAX;
    UINT id = 0u;
    memset(out, 0, sizeof(*out));
    *out_why = "";
    type[0] = '\0';
    if (!any) memcpy(type, want, want_len + 1u);
    while (iters++ < LNV_WIN32_CLIP_MAX_ENUM_ && (id = EnumClipboardFormats(id)) != 0u) {
        char name[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
        LnvW32Format_ f;
        f.id = id;
        if (!lnv_w32_type_of_(id, name, &f.kind)) continue;
        if (type[0] == '\0') {
            if (want[0] != '*' && strncmp(name, want, want_len - 1u) != 0) continue;
            memcpy(type, name, sizeof(name));
        }
        if (!lnv_w32_same_type_(type, name) || n == LNV_ARRAY_COUNT(found)) continue;
        for (i = n++; i > 0u && lnv_w32_rank_(found[i - 1u].kind) > lnv_w32_rank_(f.kind); --i) found[i] = found[i - 1u];
        found[i] = f;
    }
    if (n == 0u) {
        *out_why = "it is not on the clipboard";
        return LNV_ERR_NOT_FOUND;
    }
    if (out_type != NULL) memcpy(out_type, type, sizeof(type));
    for (i = 0u; i < n && block == NULL; ++i) {
        SetLastError(0u);
        block = (HGLOBAL)GetClipboardData(found[i].id);
        if (block == NULL && GetLastError() == ERROR_TIMEOUT) {      /* 30 s; the next format would take as long again */
            *out_why = "the program that has offered it does not answer";
            return LNV_ERR_TIMEOUT;
        }
    }
    if (block == NULL) {
        *out_why = "the program that has offered it gives nothing";
        return LNV_ERR_IO;
    }
    id = found[i - 1u].id;
    if (found[i - 1u].kind == LNV_W32_BYTES_ || found[i - 1u].kind == LNV_W32_DIB_ || found[i - 1u].kind == LNV_W32_DIBV5_) {
        uint64_t size = 0u;
        uint16_t flags = 0u;
        if (lnv_win32_clip_sidecar_lookup_(type, strlen(type), &size, &flags)) {
            if (found[i - 1u].kind == LNV_W32_BYTES_) {
                if ((flags & LNV_WIN32_CLIP_FLAG_EMPTY_PLACE_) != 0u) size = 0u;
                if (size < (uint64_t)exact) exact = (size_t)size;
            } else if (((flags & LNV_WIN32_CLIP_FLAG_DIBV5_) != 0u) == (id == CF_DIBV5) && size > 14u + 40u) {
                exact = (size_t)(size - 14u);
            }
        }
    }
    return lnv_w32_decode_(conv, found[i - 1u].kind, alloc, block, exact, out, NULL, out_why);
}

LnvResult lnv_win32_clipboard_get_data_(LnvPlatform *p, const char *mime_type, uint8_t **out_data, size_t *out_size)
{
    static const char fn[] = "lnv_platform_clipboard_get_data";
    char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    LnvW32Bytes_ bytes;
    const char *why = "";
    LnvResult r;
    if (!lnv_platform_mime_canonicalize_(mime_type, canon, NULL)) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "%s: invalid MIME type", fn);
    }
    r = lnv_win32_clip_open_(p, LNV_WIN32_CLIP_TRIES_, fn);
    if (r != LNV_OK) return r;
    r = lnv_win32_clip_read_(p->clip_conv, p->allocator, canon, NULL, &bytes, &why);
    CloseClipboard();
    if (r == LNV_OK && bytes.size == 0u) lnv_w32_bytes_free_(p->allocator, &bytes);
    if (r == LNV_OK && bytes.data != NULL && lnv_platform_clip_track_(p, bytes.data, bytes.cap, 1u) != LNV_OK) {
        lnv_w32_bytes_free_(p->allocator, &bytes);
        r = LNV_ERR_OUT_OF_MEMORY;
        why = "out of memory";
    }
    if (r != LNV_OK) return lnv_platform_fail_(p, r, "%s: '%s': %s", fn, mime_type, why);
    *out_data = bytes.data;
    *out_size = bytes.size;
    return LNV_OK;
}

LnvResult lnv_win32_clipboard_get_text_(LnvPlatform *p, LnvStrBuf *out)
{
    static const char fn[] = "lnv_platform_clipboard_get_text";
    LnvW32Bytes_ bytes;
    const char *why = "";
    LnvResult r;
    /* Legacy get_text contract (RFC-0002): empty / non-text clipboard returns LNV_OK without
     * logging an error or overwriting lnv_context_last_error(). */
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT) && !IsClipboardFormatAvailable(CF_TEXT)) return LNV_OK;
    r = lnv_win32_clip_open_(p, LNV_WIN32_CLIP_TRIES_, fn);
    if (r != LNV_OK) return r;
    r = lnv_win32_clip_read_(NULL, p->allocator, "text/plain", NULL, &bytes, &why);
    CloseClipboard();
    if (r == LNV_ERR_NOT_FOUND) return LNV_OK;
    if (r == LNV_OK && bytes.size > 0u) {
        r = lnv_strbuf_append(out, lnv_str_make((const char *)bytes.data, bytes.size));
        why = "out of memory";
    }
    lnv_w32_bytes_free_(p->allocator, &bytes);
    return r == LNV_OK ? r : lnv_platform_fail_(p, r, "%s: %s", fn, why);
}

bool lnv_win32_clipboard_has_format_(LnvPlatform *p, const char *mime_type)
{
    char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    char name[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    LnvW32Kind_ kind;
    HWND hwnd;
    UINT id = 0u;
    uint32_t iters = 0u;
    bool found = false;
    if (!lnv_platform_mime_canonicalize_(mime_type, canon, NULL)) return false;
    if (IsClipboardFormatAvailable(CF_UNICODETEXT) || IsClipboardFormatAvailable(CF_TEXT)) {
        if (lnv_w32_same_type_(canon, "text/plain")) return true;            /* without opening it: others may have it open */
    }
    if ((IsClipboardFormatAvailable(CF_DIBV5) || IsClipboardFormatAvailable(CF_DIB)) && strcmp(canon, "image/bmp") == 0) return true;
    if (strcmp(canon, "image/png") == 0 || strcmp(canon, "text/html") == 0 || strcmp(canon, "text/uri-list") == 0) {
        LnvW32Format_ fmts[LNV_W32_FORMATS_PER_TYPE_];                       /* these names have a number in any case */
        uint32_t k, n = lnv_w32_formats_of_(canon, fmts);
        for (k = 0u; k < n; ++k) {
            if (IsClipboardFormatAvailable(fmts[k].id)) return true;
        }
    }
    hwnd = CountClipboardFormats() > 0 ? lnv_win32_clip_ensure_hwnd_(p) : NULL;
    if (hwnd == NULL || !OpenClipboard(hwnd)) return false;
    while (!found && iters++ < LNV_WIN32_CLIP_MAX_ENUM_ && (id = EnumClipboardFormats(id)) != 0u) {
        found = lnv_w32_type_of_(id, name, &kind) && lnv_w32_same_type_(canon, name);
    }
    CloseClipboard();
    return found;
}

LnvResult lnv_win32_clipboard_list_formats_(LnvPlatform *p, LnvStrBuf *out_nul_separated, uint32_t *out_count)
{
    LnvClipListBuilder_ b;
    UINT id = 0u;
    uint32_t iters = 0u;
    LnvResult r = lnv_win32_clip_open_(p, LNV_WIN32_CLIP_TRIES_, "lnv_platform_clipboard_list_formats");
    if (r != LNV_OK) return r;
    lnv_platform_clip_list_init_(&b, out_nul_separated);
    while (r == LNV_OK && iters++ < LNV_WIN32_CLIP_MAX_ENUM_ && (id = EnumClipboardFormats(id)) != 0u) {
        char name[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
        LnvW32Kind_ kind;
        if (!lnv_w32_type_of_(id, name, &kind)) continue;
        if (kind == LNV_W32_TEXT_ || kind == LNV_W32_ANSI_) r = lnv_platform_clip_list_add_(&b, "text/plain;charset=utf-8");
        if (r == LNV_OK) r = lnv_platform_clip_list_add_(&b, name);
    }
    CloseClipboard();
    if (r != LNV_OK) return lnv_platform_fail_(p, r, "lnv_platform_clipboard_list_formats: out of memory");
    *out_count = b.count;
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
