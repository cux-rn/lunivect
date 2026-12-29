/*
 * Lunivect tests - lnv_add_svg and svgc (RFC-0056 §4): the pictures are in this program, and are the ones that lnv_svg_load makes.
 * SPDX-License-Identifier: MIT
 */
#include "svg_test.h"

#include "made_icons.h"        /* made while this is built */

#include "lunivect/core/fs.h"

#include <stdio.h>
#include <string.h>

static void test_added(void)
{
    static const struct {
        const char *name;
        LnvResult (*make)(LnvContext *ctx, LnvDrawing **out_drawing);
    } rows[] = {
#define ROW(name, make) {name, make},
        MADE_LIST(ROW)
#undef ROW
    };
    LnvContext *ctx = NULL;
    size_t i;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_CHECK_EQ_INT(LNV_ARRAY_COUNT(rows), 3);
    for (i = 0u; i < LNV_ARRAY_COUNT(rows); ++i) {
        LnvDrawing *made = NULL, *loaded = NULL;
        LnvSvgDesc desc = lnv_svg_desc_default();
        char path[512];
        void *file = NULL;
        size_t size = 0u;
        LNV_CHECK_OK(rows[i].make(ctx, &made));
        (void)snprintf(path, sizeof(path), "%s/%s.svg", LNV_SVG_TEST_DIR, rows[i].name);
        LNV_REQUIRE(lnv_fs_read_all(lnv_native_file_system(), path, NULL, 1u << 20, &file, &size) == LNV_OK);
        desc.data = file;
        desc.data_size = size;
        LNV_CHECK_OK(lnv_svg_load(ctx, &desc, &loaded, NULL));
        lnv_free(lnv_default_allocator(), file, size + 1u, 1u);
        LNV_REQUIRE(made != NULL && loaded != NULL);
        LNV_CHECK(lnv_drawing_size(made).x == lnv_drawing_size(loaded).x && lnv_drawing_size(made).y == lnv_drawing_size(loaded).y);
        LNV_CHECK(lnv_drawing_uses_current_color(made));
        lnv_drawing_release(made);
        lnv_drawing_release(loaded);
    }
    LNV_CHECK(strcmp(rows[0].name, "landscape") == 0);
    lnv_context_destroy(ctx);
}

LNV_TEST_SUITE(svgc) = {
    {"ext.svg.added", test_added},
};
LNV_TEST_SUITE_COUNT(svgc);
