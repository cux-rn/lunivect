/*
 * Lunivect tests - see svg_test.h; and the program of the tests of Ext::Svg.
 * SPDX-License-Identifier: MIT
 */
#include "svg_test.h"

#include <stdio.h>
#include <string.h>

LNV_DECLARE_SUITE(svg)
LNV_DECLARE_SUITE(svg_paint)
LNV_DECLARE_SUITE(svg_files)
#ifdef LNV_TEST_SVGC
LNV_DECLARE_SUITE(svgc)
#endif

static LnvResult compile(LnvContext *ctx, const char *file, LnvSvgFlags flags, uint8_t **data, size_t *size, LnvSvgReport *report)
{
    LnvSvgDesc desc = lnv_svg_desc_default();
    desc.data = file;
    desc.data_size = strlen(file);
    desc.flags = flags;
    *report = lnv_svg_report_init();
    return lnv_svg_compile(ctx, &desc, data, size, report);
}

/* `inside`: without the clip to 200 x 100 that is there when something reaches over the edge of the picture. */
static void check(const char *file, bool size, bool inside, const char *text, uint32_t left)
{
    static const char edge[] = "clip-rect 0 0 200 100\n", end[] = "pop\n";
    LnvContext *ctx = NULL;
    LnvSvgReport report;
    LnvDrawingDesc desc = lnv_drawing_desc_default();
    LnvDrawing *drawing = NULL;
    LnvStrBuf got;
    uint8_t *data = NULL;
    size_t n = 0u;
    LnvResult r;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    lnv_strbuf_init(&got, lnv_context_allocator(ctx));
    r = compile(ctx, file, 0u, &data, &n, &report);
    if (r != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "%s\n  is refused: %u:%u %s", file, (unsigned)report.line, (unsigned)report.column, report.message);
    } else {
        const LnvDrawingPart *parts[3];
        const char *s;
        size_t length;
        lnvd_text(data, size, &got);
        s = lnv_strbuf_cstr(&got);
        length = strlen(s);
        if (inside && strncmp(s, edge, sizeof(edge) - 1u) == 0 && length >= sizeof(edge) + sizeof(end) - 2u) {
            s += sizeof(edge) - 1u;
            length -= sizeof(edge) + sizeof(end) - 2u;
            LNV_CHECK(strcmp(s + length, end) == 0);
        }
        if (length != strlen(text) || memcmp(s, text, length) != 0) {
            lnv_test_failf(__FILE__, __LINE__, "%s\n  is\n%.*s  and not\n%s", file, (int)length, s, text);
        }
        if (report.left_out != left) {
            lnv_test_failf(__FILE__, __LINE__, "%s\n  leaves out 0x%x and not 0x%x: %s", file, (unsigned)report.left_out, (unsigned)left, report.message);
        }
        LNV_CHECK((report.left_out == 0u) == (report.count == 0u) && (report.count == 0u) == (report.line == 0u) && (report.count == 0u) == (report.message[0] == '\0'));
        parts[0] = lnv_drawing_part_fills();
        parts[1] = lnv_drawing_part_strokes();
        parts[2] = lnv_drawing_part_masks();
        desc.data = data;
        desc.data_size = n;
        desc.parts = parts;
        desc.part_count = 3u;
        LNV_CHECK_OK(lnv_drawing_create(ctx, &desc, &drawing));
        lnv_drawing_release(drawing);
    }
    lnv_free(lnv_context_allocator(ctx), data, n, 4u);
    lnv_strbuf_destroy(&got);
    lnv_context_destroy(ctx);
}

void svg_file(const char *file, bool size, const char *text, uint32_t left) { check(file, size, false, text, left); }

void svg_rows(const SvgRow *rows, size_t count)
{
    size_t i;
    for (i = 0u; i < count; ++i) {
        char file[4096];
        const int n = snprintf(file, sizeof(file),
                               "<svg xmlns='http://www.w3.org/2000/svg' xmlns:xlink='http://www.w3.org/1999/xlink' width='200' height='100'>%s</svg>", rows[i].body);
        LNV_REQUIRE(n > 0 && (size_t)n < sizeof(file));
        check(file, false, true, rows[i].text, rows[i].left);
    }
}

void svg_error(const char *file, LnvSvgFlags flags, LnvResult want, uint32_t line, uint32_t column, const char *about)
{
    LnvContext *ctx = NULL;
    LnvSvgReport report;
    uint8_t *data = (uint8_t *)(uintptr_t)1u;
    size_t n = 1u;
    LnvResult r;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    r = compile(ctx, file, flags, &data, &n, &report);
    if (r != want || report.line != line || report.column != column || strstr(report.message, about) == NULL) {
        lnv_test_failf(__FILE__, __LINE__, "%.300s\n  gives %d at %u:%u, \"%s\"\n  and not %d at %u:%u, \"%s\"", file, (int)r, (unsigned)report.line, (unsigned)report.column,
                       report.message, (int)want, (unsigned)line, (unsigned)column, about);
    }
    LNV_CHECK(data == NULL && n == 0u);
    LNV_CHECK(strstr(lnv_context_last_error(ctx), report.message) != NULL);
    lnv_context_destroy(ctx);
}

int main(int argc, char **argv)
{
    static const LnvTestSuiteRef suites[] = {
        LNV_SUITE_REF(svg),
        LNV_SUITE_REF(svg_paint),
        LNV_SUITE_REF(svg_files),
#ifdef LNV_TEST_SVGC
        LNV_SUITE_REF(svgc),
#endif
    };
    return lnv_test_run(suites, LNV_ARRAY_COUNT(suites), argc, argv);
}
