/*
 * Lunivect benchmarks - a picture of what was drawn, to see that it is what is meant to be measured.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_BENCH_PICTURE_H
#define LUNIVECT_BENCH_PICTURE_H

#include "lunivect/core.h"

/* Rows of `pitch` bytes with four components for a pixel, written as a PPM file (three components). */
static inline bool bench_picture_write(const char *path, const uint8_t *px, uint32_t pitch, uint32_t w, uint32_t h)
{
    LnvStrBuf file;
    LnvResult r;
    uint32_t x, y;
    lnv_strbuf_init(&file, NULL);
    r = lnv_strbuf_appendf(&file, "P6\n%u %u\n255\n", (unsigned)w, (unsigned)h);
    for (y = 0u; y < h; ++y) {
        const uint8_t *row = px + (size_t)y * pitch;
        for (x = 0u; r == LNV_OK && x < w; ++x) r = lnv_strbuf_append(&file, lnv_str_make((const char *)row + (size_t)x * 4u, 3u));
    }
    if (r == LNV_OK) r = lnv_fs_write_all(path, lnv_strbuf_cstr(&file), file.len, LNV_FS_REPLACE);
    lnv_strbuf_destroy(&file);
    return r == LNV_OK;
}

#endif /* LUNIVECT_BENCH_PICTURE_H */
