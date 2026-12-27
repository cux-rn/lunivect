/*
 * Lunivect Platform - which formats of Windows stand for which MIME types (RFC-0040 §7.3).
 * SPDX-License-Identifier: MIT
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

#include "win32_formats.h"

#include <limits.h>
#include <string.h>

#define LNV_W32_DIB_HEAD_   40u      /* BITMAPINFOHEADER */
#define LNV_W32_DIBV5_HEAD_ 124u     /* BITMAPV5HEADER */

/* ==== The table =================================================================================================== */

typedef enum LnvW32Type_ { LNV_W32_OTHER_, LNV_W32_PLAIN_, LNV_W32_PAGE_, LNV_W32_LIST_, LNV_W32_PNG_, LNV_W32_BMP_ } LnvW32Type_;

static LnvW32Type_ lnv_w32_type_(const char *type)
{
    if (lnv_platform_mime_is_plain_utf8_(type)) return LNV_W32_PLAIN_;
    if (strcmp(type, "text/html") == 0 || _stricmp(type, "text/html;charset=utf-8") == 0) return LNV_W32_PAGE_;
    if (strcmp(type, "text/uri-list") == 0) return LNV_W32_LIST_;
    if (strcmp(type, "image/png") == 0) return LNV_W32_PNG_;
    if (strcmp(type, "image/bmp") == 0) return LNV_W32_BMP_;
    return LNV_W32_OTHER_;
}

int lnv_w32_rank_(LnvW32Kind_ kind)
{
    return kind == LNV_W32_DIBV5_ ? (int)LNV_W32_DIB_ : (int)kind;   /* the one that is listed first; Windows has made the other */
}

bool lnv_w32_same_type_(const char *a, const char *b)
{
    const LnvW32Type_ t = lnv_w32_type_(a);
    return t == lnv_w32_type_(b) && (t != LNV_W32_OTHER_ || _stricmp(a, b) == 0);
}

/* A name always has the same number while the user is logged on. */
static UINT lnv_w32_id_(LnvAtomicU32 *cached, const char *name)
{
    uint32_t id = lnv_atomic_load_u32(cached, LNV_ORDER_ACQUIRE);
    if (id == 0u) {
        id = (uint32_t)RegisterClipboardFormatA(name);
        if (id != 0u) lnv_atomic_store_u32(cached, id, LNV_ORDER_RELEASE);
    }
    return (UINT)id;
}

static UINT lnv_w32_id_png_(void)
{
    static LnvAtomicU32 cached;
    return lnv_w32_id_(&cached, "PNG");
}

static UINT lnv_w32_id_html_(void)
{
    static LnvAtomicU32 cached;
    return lnv_w32_id_(&cached, "HTML Format");
}

uint32_t lnv_w32_formats_of_(const char *type, LnvW32Format_ out[LNV_W32_FORMATS_PER_TYPE_])
{
    uint32_t n = 0u;
    switch (lnv_w32_type_(type)) {
    case LNV_W32_PLAIN_:
        out[n].id = CF_UNICODETEXT;
        out[n++].kind = LNV_W32_TEXT_;
        return n;
    case LNV_W32_PAGE_:
        out[n].id = lnv_w32_id_html_();
        out[n].kind = LNV_W32_HTML_;
        return out[n].id != 0u ? n + 1u : n;
    case LNV_W32_PNG_:
        out[n].id = lnv_w32_id_png_();
        out[n].kind = LNV_W32_BYTES_;
        return out[n].id != 0u ? n + 1u : n;
    case LNV_W32_BMP_:
        out[n].id = CF_DIBV5;
        out[n++].kind = LNV_W32_DIBV5_;
        out[n].id = CF_DIB;
        out[n++].kind = LNV_W32_DIB_;
        return n;
    case LNV_W32_LIST_:         /* files for everybody, and the list as it is: it can have more than files in it */
        out[n].id = CF_HDROP;
        out[n++].kind = LNV_W32_FILES_;
        break;
    default:
        break;
    }
    out[n].id = RegisterClipboardFormatA(type);
    out[n].kind = LNV_W32_BYTES_;
    return out[n].id != 0u ? n + 1u : n;
}

bool lnv_w32_type_of_(UINT id, char out_type[LNV_TRANSFER_MAX_TYPE_LEN + 1u], LnvW32Kind_ *out_kind)
{
    char name[LNV_CLIPBOARD_MAX_MIME_LEN + 2u];
    const char *type = NULL;
    LnvW32Type_ t;
    int n;
    switch (id) {
    case CF_UNICODETEXT: type = "text/plain"; *out_kind = LNV_W32_TEXT_; break;
    case CF_TEXT: type = "text/plain"; *out_kind = LNV_W32_ANSI_; break;
    case CF_DIBV5: type = "image/bmp"; *out_kind = LNV_W32_DIBV5_; break;
    case CF_DIB: type = "image/bmp"; *out_kind = LNV_W32_DIB_; break;
    case CF_HDROP: type = "text/uri-list"; *out_kind = LNV_W32_FILES_; break;
    default:
        if (id < 0xC000u) return false;                    /* the others that Windows defines */
        if (id == lnv_w32_id_png_()) {
            type = "image/png";
            *out_kind = LNV_W32_BYTES_;
        } else if (id == lnv_w32_id_html_()) {
            type = "text/html";
            *out_kind = LNV_W32_HTML_;
        }
        break;
    }
    if (type != NULL) {
        memcpy(out_type, type, strlen(type) + 1u);
        return true;
    }
    n = GetClipboardFormatNameA(id, name, (int)sizeof(name));
    if (n <= 0 || (size_t)n > LNV_CLIPBOARD_MAX_MIME_LEN) return false;
    name[n] = '\0';
    if (!lnv_platform_mime_canonicalize_(name, out_type, NULL)) return false;
    t = lnv_w32_type_(out_type);
    *out_kind = t == LNV_W32_PLAIN_ || t == LNV_W32_PAGE_ ? LNV_W32_UTF8_ : LNV_W32_BYTES_;
    return true;
}

/* ==== To Windows ================================================================================================== */

static LnvResult lnv_w32_no_(LnvResult r, const char *why, const char **out_why)
{
    if (out_why != NULL) *out_why = why;
    return r;
}

/* `size` bytes for Windows, open for writing: GlobalUnlock them when they are full. */
static uint8_t *lnv_w32_block_(size_t size, HGLOBAL *out)
{
    uint8_t *mem;
    *out = GlobalAlloc(GMEM_MOVEABLE, size > 0u ? size : 1u);     /* one of size 0 would count as none */
    if (*out == NULL) return NULL;
    mem = (uint8_t *)GlobalLock(*out);
    if (mem == NULL) {
        GlobalFree(*out);
        *out = NULL;
    } else if (size == 0u) {
        mem[0] = 0u;
    }
    return mem;
}

static LnvResult lnv_w32_encode_text_(const uint8_t *data, size_t size, HGLOBAL *out, const char **out_why)
{
    const char *text = (const char *)data;
    size_t units = 0u, more = 0u, i, to;
    uint16_t *w;
    if (size > 0u && memchr(data, 0, size) != NULL) return lnv_w32_no_(LNV_ERR_INVALID_DATA, "a NUL in the text", out_why);
    if (lnv_utf8_to_utf16(text, size, NULL, 0u, &units) != LNV_OK) return lnv_w32_no_(LNV_ERR_INVALID_DATA, "the text is not UTF-8", out_why);
    for (i = 0u; i < size; ++i) {
        if (text[i] == '\n' && (i == 0u || text[i - 1u] != '\r')) ++more;
    }
    if (units > (SIZE_MAX / 2u - 1u) / 2u) return lnv_w32_no_(LNV_ERR_OVERFLOW, "too much text", out_why);   /* more <= units */
    w = (uint16_t *)(void *)lnv_w32_block_((units + more + 1u) * 2u, out);
    if (w == NULL) return lnv_w32_no_(LNV_ERR_OUT_OF_MEMORY, "out of memory", out_why);
    (void)lnv_utf8_to_utf16(text, size, w, units, &units);
    w[units + more] = 0u;
    for (i = units, to = units + more; i > 0u && to > i; ) {   /* make room for every CR, from the end */
        --i;
        w[--to] = w[i];
        if (w[i] == '\n' && (i == 0u || w[i - 1u] != '\r')) w[--to] = '\r';
    }
    GlobalUnlock(*out);
    return LNV_OK;
}

/* A bitmap with the head that the format has to have. */
static LnvResult lnv_w32_encode_dib_(bool v5, const uint8_t *bmp, size_t size, HGLOBAL *out, const char **out_why)
{
    uint32_t head = 0u, compression;
    size_t prefix = 0u, pixels = 0u, masks, to_masks = 0u, to_head, colors;
    const uint8_t *dib;
    uint8_t *mem;
    LnvResult r = lnv_clip_bmp_inspect_(bmp, size, &head, &prefix, &pixels, out_why);
    if (r != LNV_OK) return r;
    dib = bmp + 14u;
    compression = (uint32_t)dib[16];                                      /* it is known, so it is small */
    masks = head != LNV_W32_DIB_HEAD_ ? 0u : compression == BI_BITFIELDS ? 12u : compression == 6u ? 16u : 0u;
    colors = prefix - head - masks;
    if (v5 ? head >= LNV_W32_DIBV5_HEAD_ : head < LNV_W32_DIBV5_HEAD_) {
        to_head = head;
        to_masks = masks;
    } else if (v5) {
        to_head = LNV_W32_DIBV5_HEAD_;
    } else {
        to_head = LNV_W32_DIB_HEAD_;
        to_masks = compression == BI_BITFIELDS ? 12u : compression == 6u ? 16u : 0u;
    }
    mem = lnv_w32_block_(to_head + to_masks + colors + (size - pixels), out);
    if (mem == NULL) return lnv_w32_no_(LNV_ERR_OUT_OF_MEMORY, "out of memory", out_why);
    if (to_head == head) {
        memcpy(mem, dib, (size_t)head + masks);
    } else if (v5) {
        BITMAPV5HEADER h;
        memset(&h, 0, sizeof(h));
        memcpy(&h, dib, (size_t)head + masks);                            /* the masks have their place right behind 40 bytes */
        h.bV5Size = LNV_W32_DIBV5_HEAD_;
        if (compression == 6u) h.bV5Compression = BI_BITFIELDS;
        if (head < 108u) h.bV5CSType = LCS_sRGB;
        h.bV5Intent = LCS_GM_IMAGES;
        memcpy(mem, &h, sizeof(h));
    } else {
        memcpy(mem, dib, LNV_W32_DIB_HEAD_ + to_masks);
        mem[0] = (uint8_t)LNV_W32_DIB_HEAD_;
        mem[1] = mem[2] = mem[3] = 0u;
    }
    if (colors > 0u) memcpy(mem + to_head + to_masks, dib + head + masks, colors);
    if (size > pixels) memcpy(mem + to_head + to_masks + colors, bmp + pixels, size - pixels);
    GlobalUnlock(*out);
    return LNV_OK;
}

static LnvResult lnv_w32_encode_files_(const LnvClipConv_ *conv, const uint8_t *data, size_t size, HGLOBAL *out, const char **out_why)
{
    const LnvAllocator *a = lnv_default_allocator();
    LnvTransferFiles_ files;
    size_t need = 0u;
    LnvResult r = conv->list_decode(a, data, size, true, &files);
    if (r != LNV_OK) return lnv_w32_no_(r, "too many files", out_why);
    if (files.count == 0u || files.skipped > 0u) {
        r = lnv_w32_no_(LNV_ERR_UNSUPPORTED, "not only local files", out_why);
    } else {
        r = conv->files_encode(files.paths, files.count, NULL, 0u, &need);
        if (r == LNV_OK) {
            uint8_t *mem = lnv_w32_block_(need, out);
            if (mem == NULL) {
                r = LNV_ERR_OUT_OF_MEMORY;
            } else {
                (void)conv->files_encode(files.paths, files.count, mem, need, &need);
                GlobalUnlock(*out);
            }
        }
        if (r != LNV_OK && out_why != NULL) *out_why = "cannot make a list of files";
    }
    lnv_transfer_files_free_(a, &files);
    return r;
}

LnvResult lnv_w32_encode_(const LnvClipConv_ *conv, LnvW32Kind_ kind, const uint8_t *data, size_t size, HGLOBAL *out,
                          const char **out_why)
{
    LnvStrBuf page;
    uint8_t *mem;
    *out = NULL;
    if (out_why != NULL) *out_why = "";
    switch (kind) {
    case LNV_W32_TEXT_:
        return lnv_w32_encode_text_(data, size, out, out_why);
    case LNV_W32_DIB_:
    case LNV_W32_DIBV5_:
        return lnv_w32_encode_dib_(kind == LNV_W32_DIBV5_, data, size, out, out_why);
    case LNV_W32_FILES_:
        if (conv == NULL) break;
        return lnv_w32_encode_files_(conv, data, size, out, out_why);
    case LNV_W32_HTML_: {
        LnvResult r;
        if (conv == NULL) break;
        lnv_strbuf_init(&page, NULL);
        r = conv->html_encode(data, size, &page);
        if (r == LNV_OK) {
            mem = lnv_w32_block_(page.len, out);
            if (mem != NULL) {
                memcpy(mem, page.data, page.len);
                GlobalUnlock(*out);
            } else {
                r = LNV_ERR_OUT_OF_MEMORY;
            }
        }
        lnv_strbuf_destroy(&page);
        return r == LNV_OK ? r : lnv_w32_no_(r, "cannot make HTML Format", out_why);
    }
    case LNV_W32_BYTES_:
        mem = lnv_w32_block_(size, out);
        if (mem == NULL) return lnv_w32_no_(LNV_ERR_OUT_OF_MEMORY, "out of memory", out_why);
        if (size > 0u) memcpy(mem, data, size);
        GlobalUnlock(*out);
        return LNV_OK;
    default:
        break;
    }
    return lnv_w32_no_(LNV_ERR_UNSUPPORTED, "no such format", out_why);
}

/* ==== From Windows ================================================================================================ */

void lnv_w32_bytes_free_(const LnvAllocator *alloc, LnvW32Bytes_ *b)
{
    if (b->data != NULL) lnv_free(alloc, b->data, b->cap, 1u);
    memset(b, 0, sizeof(*b));
}

static LnvResult lnv_w32_bytes_(const LnvAllocator *alloc, LnvW32Bytes_ *b, size_t size)
{
    if (size == 0u) return LNV_OK;
    b->data = (uint8_t *)lnv_alloc(alloc, size, 1u);
    if (b->data == NULL) return LNV_ERR_OUT_OF_MEMORY;
    b->size = b->cap = size;
    return LNV_OK;
}

/* U+FFFD for half pairs of surrogates. */
static LnvResult lnv_w32_from_utf16_(const LnvAllocator *alloc, const WCHAR *w, size_t units, LnvW32Bytes_ *out)
{
    int n;
    LnvResult r;
    if (units == 0u) return LNV_OK;
    if (units > LNV_TRANSFER_MAX_BYTES) return LNV_ERR_LIMIT_EXCEEDED;     /* none gives less than a byte */
    n = WideCharToMultiByte(CP_UTF8, 0, w, (int)units, NULL, 0, NULL, NULL);
    if (n <= 0) return LNV_ERR_INVALID_DATA;
    if ((size_t)n > LNV_TRANSFER_MAX_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    r = lnv_w32_bytes_(alloc, out, (size_t)n);
    if (r == LNV_OK) (void)WideCharToMultiByte(CP_UTF8, 0, w, (int)units, (char *)out->data, n, NULL, NULL);
    return r;
}

static LnvResult lnv_w32_decode_ansi_(const LnvAllocator *alloc, const char *text, size_t size, LnvW32Bytes_ *out)
{
    const char *nul = (const char *)memchr(text, 0, size);
    const size_t len = nul != NULL ? (size_t)(nul - text) : size;
    WCHAR *w;
    LnvResult r;
    int cap, n;
    if (len == 0u) return LNV_OK;
    if (len > LNV_TRANSFER_MAX_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    cap = MultiByteToWideChar(CP_ACP, 0, text, (int)len, NULL, 0);
    if (cap <= 0) return LNV_ERR_INVALID_DATA;
    w = (WCHAR *)lnv_alloc(alloc, (size_t)cap * sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
    if (w == NULL) return LNV_ERR_OUT_OF_MEMORY;
    n = MultiByteToWideChar(CP_ACP, 0, text, (int)len, w, cap);
    r = n > 0 ? lnv_w32_from_utf16_(alloc, w, (size_t)n, out) : LNV_ERR_INVALID_DATA;
    lnv_free(alloc, w, (size_t)cap * sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
    return r;
}

/* HTML and text in UTF-8, which are repaired and end at the first NUL. */
static LnvResult lnv_w32_decode_utf8_(const LnvClipConv_ *conv, bool page, const LnvAllocator *alloc, const uint8_t *data, size_t size,
                                      LnvW32Bytes_ *out)
{
    LnvStrBuf sb;
    LnvResult r;
    lnv_strbuf_init(&sb, alloc);
    if (page) {
        r = conv->html_decode(data, size, &sb);
    } else {
        const size_t scan = size > LNV_TRANSFER_MAX_BYTES ? LNV_TRANSFER_MAX_BYTES + 1u : size;
        const uint8_t *nul = (const uint8_t *)memchr(data, 0, scan);
        const size_t len = nul != NULL ? (size_t)(nul - data) : scan;
        if (!lnv_transfer_utf8_sanitized_fits_(data, len, LNV_TRANSFER_MAX_BYTES, NULL)) r = LNV_ERR_LIMIT_EXCEEDED;
        else r = len == 0u ? LNV_OK : lnv_utf8_sanitize((const char *)data, len, &sb);
        if (r == LNV_OK && sb.len > LNV_TRANSFER_MAX_BYTES) r = LNV_ERR_LIMIT_EXCEEDED;
    }
    if (r == LNV_OK) r = lnv_w32_bytes_(alloc, out, sb.len);
    if (r == LNV_OK && sb.len > 0u) memcpy(out->data, sb.data, sb.len);
    lnv_strbuf_destroy(&sb);
    return r;
}

static LnvResult lnv_w32_decode_files_(const LnvClipConv_ *conv, const LnvAllocator *alloc, const uint8_t *data, size_t size,
                                       LnvW32Bytes_ *out, LnvTransferFiles_ *files)
{
    LnvTransferFiles_ f;
    size_t need = 0u;
    LnvResult r = conv->files_decode(alloc, data, size, &f);
    if (r != LNV_OK) return r;
    if (f.count > 0u) r = conv->list_encode(f.paths, f.count, LNV_TRANSFER_MAX_BYTES, NULL, 0u, &need);
    if (r == LNV_OK && need > 0u) r = lnv_w32_bytes_(alloc, out, need + 1u);     /* with a NUL at the end */
    if (r == LNV_OK && need > 0u) {
        (void)conv->list_encode(f.paths, f.count, LNV_TRANSFER_MAX_BYTES, (char *)out->data, need + 1u, &need);
        out->size = need;
    }
    if (r == LNV_OK && files != NULL) *files = f;
    else lnv_transfer_files_free_(alloc, &f);
    return r;
}

static LnvResult lnv_w32_decode_dib_(const LnvAllocator *alloc, const uint8_t *dib, size_t size, LnvW32Bytes_ *out, const char **out_why)
{
    size_t prefix = 0u, total;
    uint32_t v[2];
    uint32_t i;
    LnvResult r = lnv_clip_dib_prefix_(dib, size, NULL, &prefix, out_why);
    if (r != LNV_OK) return r;
    if (size > LNV_TRANSFER_MAX_BYTES - 14u) return LNV_ERR_LIMIT_EXCEEDED;
    total = size + 14u;
    r = lnv_w32_bytes_(alloc, out, total);
    if (r != LNV_OK) return r;
    memset(out->data, 0, 14u);
    out->data[0] = (uint8_t)'B';
    out->data[1] = (uint8_t)'M';
    v[0] = (uint32_t)total;
    v[1] = (uint32_t)(14u + prefix);
    for (i = 0u; i < 4u; ++i) {
        out->data[2u + i] = (uint8_t)(v[0] >> (8u * i));
        out->data[10u + i] = (uint8_t)(v[1] >> (8u * i));
    }
    memcpy(out->data + 14u, dib, size);
    return LNV_OK;
}

LnvResult lnv_w32_decode_(const LnvClipConv_ *conv, LnvW32Kind_ kind, const LnvAllocator *alloc, HGLOBAL block, size_t exact,
                          LnvW32Bytes_ *out, LnvTransferFiles_ *files, const char **out_why)
{
    const size_t whole = block != NULL ? GlobalSize(block) : 0u;
    const size_t size = exact < whole ? exact : whole;
    const uint8_t *mem;
    LnvResult r;
    memset(out, 0, sizeof(*out));
    if (files != NULL) memset(files, 0, sizeof(*files));
    if (out_why != NULL) *out_why = "";
    if (size == 0u) {
        if (kind == LNV_W32_DIB_ || kind == LNV_W32_DIBV5_ || kind == LNV_W32_HTML_ || kind == LNV_W32_FILES_) {
            return lnv_w32_no_(LNV_ERR_INVALID_DATA, "the content is damaged", out_why);
        }
        return LNV_OK;
    }
    mem = (const uint8_t *)GlobalLock(block);
    if (mem == NULL) return lnv_w32_no_(LNV_ERR_IO, "GlobalLock has failed", out_why);
    switch (kind) {
    case LNV_W32_TEXT_: {
        const WCHAR *w = (const WCHAR *)(const void *)mem;
        const size_t max = size / sizeof(WCHAR);
        size_t units = 0u;
        while (units < max && units <= LNV_TRANSFER_MAX_BYTES && w[units] != 0) ++units;
        r = lnv_w32_from_utf16_(alloc, w, units, out);
        break;
    }
    case LNV_W32_ANSI_: r = lnv_w32_decode_ansi_(alloc, (const char *)mem, size, out); break;
    case LNV_W32_HTML_:
        r = conv != NULL ? lnv_w32_decode_utf8_(conv, true, alloc, mem, size, out) : LNV_ERR_UNSUPPORTED;
        break;
    case LNV_W32_UTF8_: r = lnv_w32_decode_utf8_(conv, false, alloc, mem, size, out); break;
    case LNV_W32_FILES_: r = conv != NULL ? lnv_w32_decode_files_(conv, alloc, mem, size, out, files) : LNV_ERR_UNSUPPORTED; break;
    case LNV_W32_DIB_:
    case LNV_W32_DIBV5_: r = lnv_w32_decode_dib_(alloc, mem, size, out, out_why); break;
    default:
        r = size > LNV_TRANSFER_MAX_BYTES ? LNV_ERR_LIMIT_EXCEEDED : lnv_w32_bytes_(alloc, out, size);
        if (r == LNV_OK) memcpy(out->data, mem, size);
        break;
    }
    GlobalUnlock(block);
    if (r != LNV_OK && out_why != NULL && (*out_why)[0] == '\0') {
        *out_why = r == LNV_ERR_OUT_OF_MEMORY ? "out of memory" : r == LNV_ERR_LIMIT_EXCEEDED ? "too much content" : "the content is damaged";
    }
    return r;
}

#endif /* _WIN32 */
