/*
 * Fuzz target: an SVG file from any bytes (T6-PAR-11, RFC-0056 §9).
 * SPDX-License-Identifier: MIT
 *
 * Invariants checked (abort on violation): the output is NULL exactly after an error; what comes out is always a drawing that
 * lnv_drawing_create takes; strict is the same data, or an error exactly if something was left out; what is read also looks like an
 * SVG file to lnv_svg_detect; a report is only of what is in the file; with memory that runs out at some point there is an error or
 * the same result, and nothing is left over.
 */
#include "lunivect/ext/svg.h"

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#define FZ_REQUIRE(cond) do { if (!(cond)) abort(); } while (0)

/* ---- Memory that is counted, and runs out ---- */

static long g_left = -1;               /* allocations before there is no more; < 0: always */
static long g_blocks;

static bool fz_more_(void)
{
    if (g_left == 0) return false;
    if (g_left > 0) --g_left;
    return true;
}
static void *fz_alloc_(void *user, size_t size, size_t align)
{
    void *p = align <= 16u && fz_more_() ? malloc(size) : NULL;
    (void)user;
    if (p != NULL) ++g_blocks;
    return p;
}
static void *fz_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    (void)old_size;
    if (ptr == NULL) return fz_alloc_(user, new_size, align);
    return fz_more_() ? realloc(ptr, new_size) : NULL;
}
static void fz_free_(void *user, void *ptr, size_t size, size_t align)
{
    (void)user;
    (void)size;
    (void)align;
    if (ptr != NULL) --g_blocks;
    free(ptr);
}

static void fz_log_(void *user, const LnvLogRecord *rec)
{
    (void)user;
    (void)rec;
}

static void fz_message_(const LnvSvgReport *r, size_t size)
{
    uint32_t i;
    FZ_REQUIRE(memchr(r->message, '\0', sizeof(r->message)) != NULL && lnv_utf8_validate(r->message, strlen(r->message), NULL));
    FZ_REQUIRE((r->left_out >> 12) == 0u && r->line <= size + 1u && r->column <= size + 1u);
    for (i = 0u; i < 16u; ++i) FZ_REQUIRE((r->lines[i] != 0u) == ((r->left_out >> i & 1u) != 0u) && r->lines[i] <= size + 1u);
}

static LnvResult fz_compile_(LnvContext *ctx, const uint8_t *data, size_t size, LnvSvgFlags flags, uint8_t **out, size_t *out_size, LnvSvgReport *report)
{
    LnvSvgDesc desc = lnv_svg_desc_default();
    LnvResult r;
    desc.data = data;
    desc.data_size = size;
    desc.flags = flags;
    desc.limits.max_drawn = 4096u;     /* so that no input takes long */
    desc.limits.max_points = 16384u;
    *report = lnv_svg_report_init();
    r = lnv_svg_compile(ctx, &desc, out, out_size, report);
    FZ_REQUIRE((r == LNV_OK) == (*out != NULL) && (r == LNV_OK) == (*out_size != 0u));
    fz_message_(report, size);
    return r;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const LnvAllocator alloc = {(uint32_t)sizeof(LnvAllocator), fz_alloc_, fz_realloc_, fz_free_, NULL};
    static LnvContext *ctx;
    static LnvLogSink quiet;
    LnvSvgReport report, strict_report;
    uint8_t *out = NULL, *again = NULL;
    size_t out_size = 0u, again_size = 0u;
    LnvResult r, strict;
    uint32_t hash = 2166136261u;
    long before;
    size_t i;
    if (ctx == NULL) {
        LnvContextDesc desc = lnv_context_desc_default();
        quiet = lnv_log_sink_init();
        quiet.write = fz_log_;
        desc.allocator = &alloc;
        desc.log = &quiet;
        FZ_REQUIRE(lnv_context_create(&desc, &ctx) == LNV_OK);
    }
    before = g_blocks;
    r = fz_compile_(ctx, data, size, 0u, &out, &out_size, &report);
    if (r == LNV_OK) {
        LnvDrawingDesc desc = lnv_drawing_desc_default();
        const LnvDrawingPart *parts[3];
        LnvDrawing *drawing = NULL;
        parts[0] = lnv_drawing_part_fills();
        parts[1] = lnv_drawing_part_strokes();
        parts[2] = lnv_drawing_part_masks();
        desc.data = out;
        desc.data_size = out_size;
        desc.parts = parts;
        desc.part_count = 3u;
        FZ_REQUIRE(lnv_drawing_create(ctx, &desc, &drawing) == LNV_OK);
        lnv_drawing_release(drawing);
        FZ_REQUIRE(lnv_svg_detect(data, size));
    } else {
        FZ_REQUIRE(r == LNV_ERR_INVALID_DATA || r == LNV_ERR_UNSUPPORTED || r == LNV_ERR_LIMIT_EXCEEDED);
    }

    strict = fz_compile_(ctx, data, size, LNV_SVG_STRICT, &again, &again_size, &strict_report);
    if (r != LNV_OK || report.left_out == 0u) {
        FZ_REQUIRE(strict == r && again_size == out_size && (out == NULL || memcmp(out, again, out_size) == 0));
    } else {
        FZ_REQUIRE(strict == LNV_ERR_UNSUPPORTED && strict_report.left_out == report.left_out && strict_report.line == report.line);
    }
    lnv_free(lnv_context_allocator(ctx), again, again_size, 4u);

    for (i = 0u; i < size; ++i) hash = (hash ^ data[i]) * 16777619u;
    g_left = (long)(hash % 64u);
    strict = fz_compile_(ctx, data, size, 0u, &again, &again_size, &strict_report);
    g_left = -1;
    if (strict != LNV_ERR_OUT_OF_MEMORY) FZ_REQUIRE(strict == r && again_size == out_size && (out == NULL || memcmp(out, again, out_size) == 0));
    lnv_free(lnv_context_allocator(ctx), again, again_size, 4u);
    lnv_free(lnv_context_allocator(ctx), out, out_size, 4u);
    FZ_REQUIRE(g_blocks == before);
    return 0;
}
