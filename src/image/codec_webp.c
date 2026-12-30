/*
 * Lunivect Image - on-demand WebP codec (still via Wuffs, animated via VP8X/ANIM/ANMF + Wuffs)
 * (RFC-0049 §2, §3).
 * SPDX-License-Identifier: MIT
 */
#include "image_internal.h"

#include <string.h>

#if !defined(WUFFS_INCLUDE_GUARD)
#  define WUFFS_IMPLEMENTATION
#  define WUFFS_CONFIG__STATIC_FUNCTIONS
#  define WUFFS_CONFIG__MODULES
/* Omit BASE__CORE: image.c supplies the single definition of wuffs_base__* status strings. */
#  define WUFFS_CONFIG__MODULE__BASE__PIXCONV
#  define WUFFS_CONFIG__MODULE__BASE__INTERFACES
#  define WUFFS_CONFIG__MODULE__VP8
#  define WUFFS_CONFIG__MODULE__WEBP
/* What is static and in BASE__CORE is declared and never defined here. GCC says so at the end of the file, also for system headers, and
 * goes by what is ignored there: so there is no push and pop. */
#  if defined(__GNUC__) && !defined(__clang__)
#    pragma GCC diagnostic ignored "-Wunused-function"
#  endif
#  include <wuffs-v0.4.c>
#endif

static uint16_t lnv_webp_le16_(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t lnv_webp_le24_(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
}

static uint32_t lnv_webp_le32_(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void lnv_webp_put_le24_(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
}

static void lnv_webp_put_le32_(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static LnvResult lnv_webp_status_(LnvContext *ctx, const char *fn, wuffs_base__status st)
{
    const char *msg = wuffs_base__status__message(&st);
    LnvResult r = (msg != NULL && strstr(msg, "unsupported") != NULL) ? LNV_ERR_UNSUPPORTED : LNV_ERR_INVALID_DATA;
    return lnv_context_fail(ctx, r, "%s: %s", fn, msg != NULL ? msg : "WebP decoder error");
}

static bool lnv_webp_is_animated_(const uint8_t *p, size_t size)
{
    return size >= 30u && memcmp(p + 12, "VP8X", 4u) == 0 && lnv_webp_le32_(p + 16) >= 10u && (p[20] & 0x02u) != 0u;
}

/* Decode a single still WebP byte stream into a pre-allocated straight RGBA8 buffer `dst` of size
 * `want_w * want_h * 4` (if `want_w > 0`, checks decoded dimensions match). */
static LnvResult lnv_webp_decode_wuffs_(LnvContext *ctx, const char *fn, const LnvAllocator *alloc,
                                        wuffs_webp__decoder *dec, size_t dec_size,
                                        const uint8_t *src_bytes, size_t src_size,
                                        bool expect_alpha, uint32_t want_w, uint32_t want_h,
                                        uint8_t *dst, size_t dst_bytes,
                                        uint8_t **io_work, size_t *io_work_cap)
{
    wuffs_base__io_buffer src;
    wuffs_base__image_config ic;
    wuffs_base__frame_config fc;
    wuffs_base__pixel_buffer pb;
    wuffs_base__status st;
    uint32_t w, h;
    uint64_t pixels, work_len, work_cap;

    st = wuffs_webp__decoder__initialize(dec, dec_size, WUFFS_VERSION, WUFFS_INITIALIZE__DEFAULT_OPTIONS);
    if (!wuffs_base__status__is_ok(&st)) return lnv_webp_status_(ctx, fn, st);

    src = wuffs_base__ptr_u8__reader((uint8_t *)(uintptr_t)src_bytes, src_size, true);
    memset(&ic, 0, sizeof(ic));
    st = wuffs_webp__decoder__decode_image_config(dec, &ic, &src);
    if (!wuffs_base__status__is_ok(&st)) return lnv_webp_status_(ctx, fn, st);

    w = wuffs_base__pixel_config__width(&ic.pixcfg);
    h = wuffs_base__pixel_config__height(&ic.pixcfg);
    if (w != want_w || h != want_h) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "%s: WebP frame size mismatch (%ux%u vs %ux%u)",
                                fn, (unsigned)w, (unsigned)h, (unsigned)want_w, (unsigned)want_h);
    }

    memset(&fc, 0, sizeof(fc));
    st = wuffs_webp__decoder__decode_frame_config(dec, &fc, &src);
    if (!wuffs_base__status__is_ok(&st)) return lnv_webp_status_(ctx, fn, st);

    pixels = (uint64_t)w * (uint64_t)h;
    work_len = wuffs_webp__decoder__workbuf_len(dec).max_incl;
    /* Wuffs VP8X sets VP8's HAS_ALPHA_SIDE_CHANNEL quirk only inside decode_frame when it sees
     * the ALPH chunk, adding w*h bytes to the workbuf requirement after workbuf_len() was queried. */
    if (expect_alpha && work_len <= UINT64_MAX - pixels) work_len += pixels;
    work_cap = pixels > (UINT64_MAX - LNV_IMAGE_WORK_FIXED_) / LNV_IMAGE_WORK_PER_PIXEL_
                   ? UINT64_MAX
                   : pixels * LNV_IMAGE_WORK_PER_PIXEL_ + LNV_IMAGE_WORK_FIXED_;
    if (work_len > work_cap || work_len > (uint64_t)SIZE_MAX) {
        return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED, "%s: WebP decoder asks for %llu bytes of work memory",
                                fn, (unsigned long long)work_len);
    }

    if (work_len > *io_work_cap) {
        uint8_t *nw = (uint8_t *)lnv_alloc(alloc, (size_t)work_len, 16u);
        if (nw == NULL) return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory (WebP work)", fn);
        if (*io_work != NULL) lnv_free(alloc, *io_work, *io_work_cap, 16u);
        *io_work = nw;
        *io_work_cap = (size_t)work_len;
    }

    /* A damaged file can leave parts of either unwritten: nothing that was in this memory before may show in the picture. */
    memset(dst, 0, dst_bytes);
    if (expect_alpha) memset(*io_work, 0, (size_t)work_len);
    wuffs_base__pixel_config__set(&ic.pixcfg, WUFFS_BASE__PIXEL_FORMAT__RGBA_NONPREMUL,
                                  WUFFS_BASE__PIXEL_SUBSAMPLING__NONE, w, h);
    st = wuffs_base__pixel_buffer__set_from_slice(&pb, &ic.pixcfg, wuffs_base__make_slice_u8(dst, dst_bytes));
    if (!wuffs_base__status__is_ok(&st)) return lnv_webp_status_(ctx, fn, st);

    st = wuffs_webp__decoder__decode_frame(dec, &pb, &src, WUFFS_BASE__PIXEL_BLEND__SRC,
                                           wuffs_base__make_slice_u8(*io_work, (size_t)work_len), NULL);
    if (!wuffs_base__status__is_ok(&st)) return lnv_webp_status_(ctx, fn, st);
    if (!expect_alpha) {      /* what the header says counts, a lossless picture may say something else (KI-2257) */
        size_t i;
        for (i = 3u; i < dst_bytes; i += 4u) dst[i] = 255u;
    }
    return LNV_OK;
}

/* Where the VP8L chunk of a still picture is that has a VP8X with the alpha flag, and its size with the header; 0: it has none. */
static size_t lnv_webp_lossless_in_vp8x_(const uint8_t *p, size_t size, size_t *out_off)
{
    size_t off = 12u;
    if (size < 30u || memcmp(p + 12, "VP8X", 4u) != 0 || (p[20] & 0x12u) != 0x10u) return 0u;
    while (off < size && size - off >= 8u) {
        const size_t len = lnv_webp_le32_(p + off + 4u);
        if (len > size - off - 8u) return 0u;
        if (memcmp(p + off, "VP8L", 4u) == 0) {
            *out_off = off;
            return 8u + len;
        }
        if (memcmp(p + off, "VP8 ", 4u) == 0 || memcmp(p + off, "ALPH", 4u) == 0) return 0u;
        off += 8u + len + (len & 1u);
    }
    return 0u;
}

/* As lnv_webp_decode_wuffs_. Wuffs refuses a lossless picture with alpha behind a VP8X chunk, which is how files are written that also
 * have a profile or EXIF data (KI-2245): it gets the picture alone. */
static LnvResult lnv_webp_decode_single_into_(LnvContext *ctx, const char *fn, const LnvAllocator *alloc,
                                              wuffs_webp__decoder *dec, size_t dec_size,
                                              const uint8_t *src_bytes, size_t src_size,
                                              bool expect_alpha, uint32_t want_w, uint32_t want_h,
                                              uint8_t *dst, size_t dst_bytes,
                                              uint8_t **io_work, size_t *io_work_cap)
{
    size_t off = 0u, total;
    const size_t len = lnv_webp_lossless_in_vp8x_(src_bytes, src_size, &off);
    uint8_t *alone;
    LnvResult r;
    if (len == 0u) {
        return lnv_webp_decode_wuffs_(ctx, fn, alloc, dec, dec_size, src_bytes, src_size, expect_alpha, want_w, want_h, dst, dst_bytes, io_work,
                                      io_work_cap);
    }
    total = 12u + len + (len & 1u);   /* less than src_size + 2 */
    alone = (uint8_t *)lnv_alloc(alloc, total, 16u);
    if (alone == NULL) return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory (WebP)", fn);
    memcpy(alone, "RIFF", 4u);
    lnv_webp_put_le32_(alone + 4u, (uint32_t)(total - 8u));
    memcpy(alone + 8u, "WEBP", 4u);
    memcpy(alone + 12u, src_bytes + off, len);
    if ((len & 1u) != 0u) alone[total - 1u] = 0u;
    r = lnv_webp_decode_wuffs_(ctx, fn, alloc, dec, dec_size, alone, total, expect_alpha, want_w, want_h, dst, dst_bytes, io_work, io_work_cap);
    lnv_free(alloc, alone, total, 16u);
    return r;
}

/* Parse the inner chunks of an ANMF payload (after its 16-byte header) and wrap them as a
 * standalone still WebP in `*io_synth` so Wuffs can decode the frame. */
static LnvResult lnv_webp_wrap_anmf_payload_(LnvContext *ctx, const char *fn, const LnvAllocator *alloc,
                                             const uint8_t *payload, size_t payload_len,
                                             uint32_t fw, uint32_t fh,
                                             uint8_t **io_synth, size_t *io_synth_cap,
                                             size_t *out_len, bool *out_has_alph)
{
    const uint8_t *alph_ptr = NULL, *img_ptr = NULL;
    size_t alph_sz = 0u, img_sz = 0u, pos = 0u, total = 0u, riff_body = 0u;
    bool img_is_vp8l = false;
    uint8_t *dst;

    while (payload_len >= pos && payload_len - pos >= 8u) {
        const uint8_t *tag = payload + pos;
        uint32_t csz = lnv_webp_le32_(payload + pos + 4u);
        size_t padded;
        if ((size_t)csz > payload_len - pos - 8u) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "%s: truncated chunk inside WebP ANMF", fn);
        }
        padded = (size_t)csz + (size_t)(csz & 1u);
        if (memcmp(tag, "ALPH", 4u) == 0) {
            if (alph_ptr != NULL || img_ptr != NULL) {
                return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "%s: invalid ALPH order in WebP ANMF", fn);
            }
            alph_ptr = payload + pos;
            alph_sz = csz;
        } else if (memcmp(tag, "VP8 ", 4u) == 0) {
            if (img_ptr != NULL) return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "%s: duplicate bitstream in WebP ANMF", fn);
            img_ptr = payload + pos;
            img_sz = csz;
            img_is_vp8l = false;
        } else if (memcmp(tag, "VP8L", 4u) == 0) {
            if (img_ptr != NULL || alph_ptr != NULL) {
                return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "%s: invalid VP8L/ALPH combination in WebP ANMF", fn);
            }
            img_ptr = payload + pos;
            img_sz = csz;
            img_is_vp8l = true;
        }
        if (padded > payload_len - pos - 8u) {
            pos = payload_len;
        } else {
            pos += 8u + padded;
        }
    }

    if (img_ptr == NULL) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "%s: missing VP8/VP8L chunk in WebP ANMF", fn);
    }

    {
        size_t alph_total = alph_ptr != NULL ? (8u + alph_sz + (alph_sz & 1u)) : 0u;
        size_t img_total = 8u + img_sz + (img_sz & 1u);
        size_t hdr = alph_ptr != NULL ? 30u : 12u; /* RIFF(12) + optional VP8X(18) */
        if (lnv_add_overflow_size(hdr, alph_total, &total) || lnv_add_overflow_size(total, img_total, &total) ||
            total < 12u || (total - 8u) > UINT32_MAX) {
            return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED, "%s: WebP ANMF frame size overflow", fn);
        }
        riff_body = total - 8u;
    }

    if (total > *io_synth_cap) {
        uint8_t *nb = (uint8_t *)lnv_alloc(alloc, total, 16u);
        if (nb == NULL) return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory (WebP frame)", fn);
        if (*io_synth != NULL) lnv_free(alloc, *io_synth, *io_synth_cap, 16u);
        *io_synth = nb;
        *io_synth_cap = total;
    }

    dst = *io_synth;
    memcpy(dst, "RIFF", 4u);
    lnv_webp_put_le32_(dst + 4u, (uint32_t)riff_body);
    memcpy(dst + 8u, "WEBP", 4u);
    pos = 12u;
    if (alph_ptr != NULL) {
        memcpy(dst + pos, "VP8X", 4u);
        lnv_webp_put_le32_(dst + pos + 4u, 10u);
        dst[pos + 8u] = 0x10u; /* alpha flag */
        dst[pos + 9u] = 0u;
        dst[pos + 10u] = 0u;
        dst[pos + 11u] = 0u;
        lnv_webp_put_le24_(dst + pos + 12u, fw - 1u);
        lnv_webp_put_le24_(dst + pos + 15u, fh - 1u);
        pos += 18u;
        memcpy(dst + pos, alph_ptr, 8u + alph_sz);
        pos += 8u + alph_sz;
        if ((alph_sz & 1u) != 0u) dst[pos++] = 0u;
    }
    memcpy(dst + pos, img_ptr, 8u + img_sz);
    pos += 8u + img_sz;
    if ((img_sz & 1u) != 0u) dst[pos++] = 0u;

    *out_len = total;
    *out_has_alph = (alph_ptr != NULL) || img_is_vp8l;
    return LNV_OK;
}

/* Scan top-level RIFF chunks of an animated WebP: locates ANIM loop_count, first ANMF offset,
 * and total ANMF count (zero allocations). */
static LnvResult lnv_webp_scan_anim_(LnvContext *ctx, const char *fn, const uint8_t *p, size_t size,
                                     size_t *out_end, uint32_t *out_loop_count, uint32_t *out_frame_count,
                                     size_t *out_first_anmf)
{
    uint32_t riff_sz = lnv_webp_le32_(p + 4u);
    size_t end = size, pos = 12u;
    bool seen_anim = false;
    uint32_t loop_count = 0u, frame_count = 0u;
    size_t first_anmf = 0u;

    if (riff_sz < 4u) return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "%s: invalid WebP RIFF size", fn);
    if (size > 8u && riff_sz < size - 8u) end = (size_t)riff_sz + 8u;

    while (end >= pos && end - pos >= 8u) {
        const uint8_t *tag = p + pos;
        uint32_t csz = lnv_webp_le32_(p + pos + 4u);
        size_t padded;
        if ((size_t)csz > end - pos - 8u) {
            /* If we already have at least one valid ANMF, stop scanning here so later truncated
             * frames fail on next() rather than create() (RFC-0049 §3). */
            if (frame_count > 0u) break;
            return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "%s: truncated WebP chunk", fn);
        }
        padded = (size_t)csz + (size_t)(csz & 1u);
        if (memcmp(tag, "ANIM", 4u) == 0) {
            if (csz < 6u) return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "%s: short WebP ANIM chunk", fn);
            loop_count = lnv_webp_le16_(p + pos + 12u);
            seen_anim = true;
        } else if (memcmp(tag, "ANMF", 4u) == 0) {
            if (frame_count == 0u) first_anmf = pos;
            frame_count++;
        }
        if (padded > end - pos - 8u) {
            pos = end;
        } else {
            pos += 8u + padded;
        }
    }

    if (!seen_anim || frame_count == 0u) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "%s: animated WebP missing ANIM or ANMF", fn);
    }
    *out_end = end;
    *out_loop_count = loop_count;
    *out_frame_count = frame_count;
    *out_first_anmf = first_anmf;
    return LNV_OK;
}

static LnvResult lnv_webp_decode_still_(LnvContext *ctx, const char *fn, const void *data, size_t size,
                                        const LnvImageDecodeDesc *dd, LnvImage *out_image)
{
    const LnvAllocator *alloc = lnv_context_allocator(ctx);
    const uint8_t *p = (const uint8_t *)data;
    LnvImageInfo info;
    wuffs_webp__decoder *dec = NULL;
    size_t dec_size = sizeof__wuffs_webp__decoder();
    size_t row = 0u, bytes = 0u, work_cap = 0u;
    uint8_t *px = NULL, *work = NULL;
    LnvResult r;

    /* Check header and dimension limits before allocating the WebP decoder or any pixels. */
    memset(&info, 0, sizeof(info));
    r = lnv_image_webp_info_(ctx, fn, p, size, &info);
    if (r != LNV_OK) return r;
    r = lnv_image_check_dims_(ctx, fn, info.width, info.height, &dd->limits,
                              LNV_IMAGE_DEFAULT_MAX_DIMENSION, LNV_IMAGE_DEFAULT_MAX_PIXELS, &row, &bytes);
    if (r != LNV_OK) return r;

    dec = (wuffs_webp__decoder *)lnv_alloc(alloc, dec_size, LNV_IMAGE_DECODER_ALIGN_);
    if (dec == NULL) return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory (WebP decoder)", fn);

    px = (uint8_t *)lnv_alloc(alloc, bytes, 16u);
    if (px == NULL) {
        lnv_free(alloc, dec, dec_size, LNV_IMAGE_DECODER_ALIGN_);
        return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory (%ux%u)", fn,
                                (unsigned)info.width, (unsigned)info.height);
    }

    if (lnv_webp_is_animated_(p, size)) {
        /* Animated WebP: decode and composite frame 0 onto transparent canvas (RFC-0049 §2). */
        size_t end = 0u, first_anmf = 0u, synth_cap = 0u, synth_len = 0u, sub_bytes = 0u;
        uint32_t loops = 0u, fcnt = 0u, csz, fx, fy, fw, fh;
        bool has_alph = false;
        uint8_t *synth = NULL, *sub_px = NULL;
        const uint8_t *ap;

        r = lnv_webp_scan_anim_(ctx, fn, p, size, &end, &loops, &fcnt, &first_anmf);
        if (r == LNV_OK) {
            csz = lnv_webp_le32_(p + first_anmf + 4u);
            if (csz < 16u || (size_t)csz > end - first_anmf - 8u) {
                r = lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "%s: truncated WebP ANMF frame 0", fn);
            } else {
                ap = p + first_anmf + 8u;
                fx = lnv_webp_le24_(ap) * 2u;
                fy = lnv_webp_le24_(ap + 3u) * 2u;
                fw = lnv_webp_le24_(ap + 6u) + 1u;
                fh = lnv_webp_le24_(ap + 9u) + 1u;
                if (fx >= info.width || fy >= info.height || fw > info.width - fx || fh > info.height - fy) {
                    r = lnv_context_fail(ctx, LNV_ERR_INVALID_DATA, "%s: WebP frame 0 out of bounds", fn);
                } else {
                    size_t sub_row = 0u;
                    r = lnv_webp_wrap_anmf_payload_(ctx, fn, alloc, ap + 16u, (size_t)csz - 16u, fw, fh,
                                                    &synth, &synth_cap, &synth_len, &has_alph);
                    if (r == LNV_OK &&
                        (lnv_mul_overflow_size((size_t)fw, 4u, &sub_row) ||
                         lnv_mul_overflow_size(sub_row, (size_t)fh, &sub_bytes))) {
                        r = lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED, "%s: WebP sub-frame size overflow", fn);
                    }
                    if (r == LNV_OK) {
                        sub_px = (uint8_t *)lnv_alloc(alloc, sub_bytes, 16u);
                        if (sub_px == NULL) r = lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory (sub-frame)", fn);
                    }
                    if (r == LNV_OK) {
                        r = lnv_webp_decode_single_into_(ctx, fn, alloc, dec, dec_size, synth, synth_len,
                                                         has_alph, fw, fh, sub_px, sub_bytes, &work, &work_cap);
                    }
                    if (r == LNV_OK) {
                        memset(px, 0, bytes);
                        /* As the animation does it, also where nothing can be seen (KI-2256). */
                        lnv_image_composite_rgba8_(px, info.width, sub_px, fx, fy, fw, fh, (ap[15] & 2u) != 0u);
                    }
                }
            }
        }
        if (sub_px != NULL) lnv_free(alloc, sub_px, sub_bytes, 16u);
        if (synth != NULL) lnv_free(alloc, synth, synth_cap, 16u);
    } else {
        r = lnv_webp_decode_single_into_(ctx, fn, alloc, dec, dec_size, p, size,
                                         info.has_alpha, info.width, info.height, px, bytes, &work, &work_cap);
    }

    if (work != NULL) lnv_free(alloc, work, work_cap, 16u);
    lnv_free(alloc, dec, dec_size, LNV_IMAGE_DECODER_ALIGN_);
    if (r != LNV_OK) {
        lnv_free(alloc, px, bytes, 16u);
        return r;
    }

    if (dd->alpha == LNV_IMAGE_ALPHA_PREMULTIPLIED && (info.has_alpha || lnv_webp_is_animated_(p, size))) {
        lnv_image_premultiply_rgba8(px, (size_t)info.width * (size_t)info.height);
    }
    out_image->width = info.width;
    out_image->height = info.height;
    out_image->stride = (uint32_t)row;
    out_image->alpha = dd->alpha;
    out_image->pixels = px;
    out_image->pixels_size = bytes;
    out_image->allocator = alloc;
    return LNV_OK;
}

/* ---- WebP animation driver (still 1-frame and VP8X/ANIM/ANMF) ------------------------------- */

typedef struct LnvWebpAnimDriver_ {
    wuffs_webp__decoder *dec;
    size_t dec_size;
    bool animated;
    bool still_yielded;
    size_t riff_end;
    size_t first_anmf;
    size_t cursor;
    /* Current ANMF chunk payload slice prepared by next_header and decoded by decode_frame. */
    const uint8_t *cur_payload;
    size_t cur_payload_len;
    uint8_t *work;
    size_t work_cap;
    uint8_t *synth;
    size_t synth_cap;
    uint8_t *sub_px;
    size_t sub_px_cap;
} LnvWebpAnimDriver_;

static LnvResult lnv_webp_anim_next_header_(LnvImageAnimation *a, LnvImageAnimFrameMeta_ *out_meta)
{
    LnvWebpAnimDriver_ *d = (LnvWebpAnimDriver_ *)a->driver;
    const uint8_t *p = a->data;

    if (!d->animated) {
        if (d->still_yielded) return LNV_ERR_NOT_FOUND;
        d->still_yielded = true;
        out_meta->x = 0u;
        out_meta->y = 0u;
        out_meta->w = a->info.width;
        out_meta->h = a->info.height;
        out_meta->duration_ns = LNV_IMAGE_DEFAULT_FRAME_NS_;
        out_meta->disposal = LNV_IMAGE_DISPOSE_NONE_;
        out_meta->overwrite = true;
        return LNV_OK;
    }

    while (d->cursor < d->riff_end) {
        uint32_t csz;
        size_t padded, pos = d->cursor;
        if (d->riff_end - pos < 8u) {
            return lnv_context_fail(a->ctx, LNV_ERR_INVALID_DATA, "lnv_image_animation_next: truncated WebP chunk header");
        }
        csz = lnv_webp_le32_(p + pos + 4u);
        if ((size_t)csz > d->riff_end - pos - 8u) {
            return lnv_context_fail(a->ctx, LNV_ERR_INVALID_DATA, "lnv_image_animation_next: truncated WebP chunk");
        }
        padded = (size_t)csz + (size_t)(csz & 1u);
        d->cursor = (padded > d->riff_end - pos - 8u) ? d->riff_end : (pos + 8u + padded);
        if (memcmp(p + pos, "ANMF", 4u) == 0) {
            const uint8_t *ap = p + pos + 8u;
            uint32_t fx, fy, fw, fh, dur_ms;
            uint8_t flags;
            if (csz < 16u) {
                return lnv_context_fail(a->ctx, LNV_ERR_INVALID_DATA, "lnv_image_animation_next: short WebP ANMF header");
            }
            fx = lnv_webp_le24_(ap) * 2u;
            fy = lnv_webp_le24_(ap + 3u) * 2u;
            fw = lnv_webp_le24_(ap + 6u) + 1u;
            fh = lnv_webp_le24_(ap + 9u) + 1u;
            /* Validate frame rect against canvas bounds BEFORE any allocation (RFC-0049 §3). */
            if (fx >= a->info.width || fy >= a->info.height ||
                fw > a->info.width - fx || fh > a->info.height - fy) {
                return lnv_context_fail(a->ctx, LNV_ERR_INVALID_DATA,
                                        "lnv_image_animation_next: WebP ANMF frame (%u,%u %ux%u) outside %ux%u canvas",
                                        fx, fy, fw, fh, a->info.width, a->info.height);
            }
            dur_ms = lnv_webp_le24_(ap + 12u);
            flags = ap[15];
            out_meta->x = fx;
            out_meta->y = fy;
            out_meta->w = fw;
            out_meta->h = fh;
            out_meta->duration_ns = lnv_image_anim_norm_duration_((int64_t)dur_ms * 1000000LL, false);
            out_meta->disposal = (flags & 1u) != 0u ? LNV_IMAGE_DISPOSE_BACKGROUND_ : LNV_IMAGE_DISPOSE_NONE_;
            /* WebP ANMF bit 1 (0x02): 0 = alpha-blend (SRC_OVER), 1 = do not blend (SRC overwrite). */
            out_meta->overwrite = (flags & 2u) != 0u;
            d->cur_payload = ap + 16u;
            d->cur_payload_len = (size_t)csz - 16u;
            return LNV_OK;
        }
    }
    return LNV_ERR_NOT_FOUND;
}

static LnvResult lnv_webp_anim_decode_frame_(LnvImageAnimation *a, const LnvImageAnimFrameMeta_ *meta)
{
    LnvWebpAnimDriver_ *d = (LnvWebpAnimDriver_ *)a->driver;
    size_t synth_len = 0u, sub_row = 0u, sub_bytes = 0u;
    bool has_alph = false;
    LnvResult r;

    if (!d->animated) {
        return lnv_webp_decode_single_into_(a->ctx, "lnv_image_animation_next", a->alloc,
                                            d->dec, d->dec_size, a->data, a->data_size,
                                            a->info.has_alpha, a->info.width, a->info.height,
                                            a->canvas, a->canvas_bytes, &d->work, &d->work_cap);
    }

    r = lnv_webp_wrap_anmf_payload_(a->ctx, "lnv_image_animation_next", a->alloc,
                                    d->cur_payload, d->cur_payload_len, meta->w, meta->h,
                                    &d->synth, &d->synth_cap, &synth_len, &has_alph);
    if (r != LNV_OK) return r;

    if (lnv_mul_overflow_size((size_t)meta->w, 4u, &sub_row) ||
        lnv_mul_overflow_size(sub_row, (size_t)meta->h, &sub_bytes)) {
        return lnv_context_fail(a->ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_image_animation_next: WebP sub-frame overflow");
    }
    if (sub_bytes > d->sub_px_cap) {
        uint8_t *nb = (uint8_t *)lnv_alloc(a->alloc, sub_bytes, 16u);
        if (nb == NULL) {
            return lnv_context_fail(a->ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_image_animation_next: out of memory (WebP sub-frame)");
        }
        if (d->sub_px != NULL) lnv_free(a->alloc, d->sub_px, d->sub_px_cap, 16u);
        d->sub_px = nb;
        d->sub_px_cap = sub_bytes;
    }

    r = lnv_webp_decode_single_into_(a->ctx, "lnv_image_animation_next", a->alloc,
                                     d->dec, d->dec_size, d->synth, synth_len,
                                     has_alph, meta->w, meta->h, d->sub_px, sub_bytes, &d->work, &d->work_cap);
    if (r != LNV_OK) return r;

    lnv_image_composite_rgba8_(a->canvas, a->info.width, d->sub_px, meta->x, meta->y, meta->w, meta->h, meta->overwrite);
    return LNV_OK;
}

static LnvResult lnv_webp_anim_rewind_(LnvImageAnimation *a)
{
    LnvWebpAnimDriver_ *d = (LnvWebpAnimDriver_ *)a->driver;
    d->still_yielded = false;
    d->cursor = d->first_anmf;
    d->cur_payload = NULL;
    d->cur_payload_len = 0u;
    return LNV_OK;
}

static void lnv_webp_anim_fini_(LnvImageAnimation *a)
{
    LnvWebpAnimDriver_ *d = (LnvWebpAnimDriver_ *)a->driver;
    if (d == NULL) return;
    if (d->sub_px != NULL) lnv_free(a->alloc, d->sub_px, d->sub_px_cap, 16u);
    if (d->synth != NULL) lnv_free(a->alloc, d->synth, d->synth_cap, 16u);
    if (d->work != NULL) lnv_free(a->alloc, d->work, d->work_cap, 16u);
    if (d->dec != NULL) lnv_free(a->alloc, d->dec, d->dec_size, LNV_IMAGE_DECODER_ALIGN_);
    d->sub_px = NULL;
    d->synth = NULL;
    d->work = NULL;
    d->dec = NULL;
}

static LnvResult lnv_webp_anim_init_driver_(LnvImageAnimation *a)
{
    LnvWebpAnimDriver_ *d = (LnvWebpAnimDriver_ *)a->driver;
    const uint8_t *p = a->data;
    size_t riff_end = a->data_size, first_anmf = 0u;
    uint32_t loop_count = 1u, frame_count = 1u;

    d->animated = lnv_webp_is_animated_(p, a->data_size);
    if (d->animated) {
        LnvResult r = lnv_webp_scan_anim_(a->ctx, "lnv_image_animation_create", p, a->data_size,
                                          &riff_end, &loop_count, &frame_count, &first_anmf);
        if (r != LNV_OK) return r;
    }
    d->dec_size = sizeof__wuffs_webp__decoder();
    d->dec = (wuffs_webp__decoder *)lnv_alloc(a->alloc, d->dec_size, LNV_IMAGE_DECODER_ALIGN_);
    if (d->dec == NULL) {
        return lnv_context_fail(a->ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_image_animation_create: out of memory (WebP decoder)");
    }
    d->riff_end = riff_end;
    d->first_anmf = first_anmf;
    d->cursor = first_anmf;
    return LNV_OK;
}

static const LnvImageAnimOps_ lnv_webp_anim_ops_ = {
    lnv_webp_anim_init_driver_,
    lnv_webp_anim_next_header_,
    lnv_webp_anim_decode_frame_,
    lnv_webp_anim_rewind_,
    lnv_webp_anim_fini_,
};

static LnvResult lnv_webp_anim_probe_(LnvContext *ctx, const void *data, size_t size,
                                      LnvImageAnimationInfo *out_info, const LnvImageAnimOps_ **out_ops,
                                      size_t *out_driver_size)
{
    const uint8_t *p = (const uint8_t *)data;
    LnvImageInfo hinfo;
    size_t riff_end = size, first_anmf = 0u;
    uint32_t loop_count = 1u, frame_count = 1u;
    LnvResult r;

    memset(&hinfo, 0, sizeof(hinfo));
    r = lnv_image_webp_info_(ctx, "lnv_image_animation_create", p, size, &hinfo);
    if (r != LNV_OK) return r;
    if (lnv_webp_is_animated_(p, size)) {
        r = lnv_webp_scan_anim_(ctx, "lnv_image_animation_create", p, size, &riff_end, &loop_count, &frame_count, &first_anmf);
        if (r != LNV_OK) return r;
    }
    out_info->format = LNV_IMAGE_FORMAT_WEBP;
    out_info->width = hinfo.width;
    out_info->height = hinfo.height;
    out_info->frame_count = frame_count;
    out_info->loop_count = loop_count;
    out_info->has_alpha = hinfo.has_alpha;
    *out_ops = &lnv_webp_anim_ops_;
    *out_driver_size = sizeof(LnvWebpAnimDriver_);
    return LNV_OK;
}

static const LnvImageCodec lnv_webp_codec_ = {
    LNV_IMAGE_CODEC_MAGIC_,
    LNV_IMAGE_FORMAT_WEBP,
    lnv_webp_decode_still_,
    lnv_webp_anim_probe_,
};

const LnvImageCodec *lnv_image_codec_webp(void)
{
    return &lnv_webp_codec_;
}
