/*
 * Fuzz target: untrusted font loading, OpenType shaping (HarfBuzz hb-ot),
 * FreeType grayscale rasterization, and glyph outline extraction (T2-TEXT-01, RFC-0008).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"
#include "lunivect/text.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static LnvContext *g_fuzz_font_ctx = NULL;
static LnvTextEngine *g_fuzz_font_eng = NULL;

static void fuzz_font_noop_log(void *user, const LnvLogRecord *record)
{
    (void)user;
    (void)record;
}

static const LnvLogSink g_fuzz_font_log = {fuzz_font_noop_log, NULL, LNV_LOG_OFF};

static void fuzz_font_shutdown(void)
{
    if (g_fuzz_font_eng != NULL) {
        lnv_text_engine_destroy(g_fuzz_font_eng);
        g_fuzz_font_eng = NULL;
    }
    if (g_fuzz_font_ctx != NULL) {
        lnv_context_destroy(g_fuzz_font_ctx);
        g_fuzz_font_ctx = NULL;
    }
}

static bool fuzz_font_init(void)
{
    LnvContextDesc cd;
    if (g_fuzz_font_eng != NULL) return true;
    cd = lnv_context_desc_default();
    cd.log = &g_fuzz_font_log;
    if (lnv_context_create(&cd, &g_fuzz_font_ctx) != LNV_OK) return false;
    if (lnv_text_engine_create(g_fuzz_font_ctx, NULL, &g_fuzz_font_eng) != LNV_OK) {
        lnv_context_destroy(g_fuzz_font_ctx);
        g_fuzz_font_ctx = NULL;
        return false;
    }
    (void)atexit(fuzz_font_shutdown);
    return true;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    LnvFontSource src;
    LnvFontCollectionDesc fcd;
    LnvFontCollection *col = NULL;
    LnvTextStyle st;
    LnvTextLayoutDesc ld;
    LnvTextLayout *ly = NULL;
    uint32_t rc, ri, tested = 0u;

    if (size == 0u || size > (1u << 20)) return 0; /* cap per-input font at 1 MiB for fuzz speed */
    if (!fuzz_font_init()) return 0;

    memset(&src, 0, sizeof(src));
    src.data = data;
    src.data_size = size;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;

    if (lnv_font_collection_create(g_fuzz_font_eng, &fcd, &col) != LNV_OK) {
        return 0;
    }

    /* Shape a compact multi-script sample against the untrusted font. */
    memset(&st, 0, sizeof(st));
    st.font.family = "system-ui";
    st.size = 16.0f;
    st.color = lnv_color8(255u, 255u, 255u, 255u);

    memset(&ld, 0, sizeof(ld));
    ld.size = (uint32_t)sizeof(ld);
    ld.fonts = col;
    ld.text = "SFLRTB1 \xD7\xA9\xE3\x81\x82";
    ld.text_len = strlen(ld.text);
    ld.styles = &st;
    ld.style_count = 1u;
    ld.max_width = 120.0f;

    if (lnv_text_layout_create(g_fuzz_font_eng, &ld, &ly) == LNV_OK) {
        const LnvFontFace *first_face = NULL;
        rc = lnv_text_layout_run_count(ly);
        for (ri = 0u; ri < rc && tested < 8u; ++ri) {
            LnvGlyphRun gr;
            uint32_t gi;
            if (!lnv_text_layout_run(ly, ri, &gr) || gr.face == NULL) continue;
            if (first_face == NULL) first_face = gr.face;
            for (gi = 0u; gi < gr.glyph_count && tested < 8u; ++gi) {
                static const float k_color_sizes[3] = {16.0f, 32.0f, 64.0f};
                LnvGlyphRasterDesc rd;
                LnvGlyphBitmap bm;
                LnvPathData path;
                uint32_t si;

                memset(&rd, 0, sizeof(rd));
                rd.size_px = 16.0f;
                rd.subpixel_x = gi & 3u;
                rd.synthesis = (gi & 1u) ? (LNV_FONT_SYNTHETIC_BOLD | LNV_FONT_SYNTHETIC_ITALIC) : 0u;
                rd.mode = LNV_GLYPH_RASTER_GRAY;
                rd.hinting = (gi & 2u) ? LNV_GLYPH_HINTING_LIGHT : LNV_GLYPH_HINTING_NONE;
                (void)lnv_text_rasterize_glyph(g_fuzz_font_eng, gr.face, gr.glyphs[gi], &rd, &bm);

                /* Exercise COLOR rasterization (COLRv1/COLRv0/CBDT/sbix) at 3 sizes (RFC-0008 §7). */
                for (si = 0u; si < 3u; ++si) {
                    memset(&rd, 0, sizeof(rd));
                    rd.size_px = k_color_sizes[si];
                    rd.synthesis = (si == 2u) ? LNV_FONT_SYNTHETIC_ITALIC : 0u;
                    rd.mode = LNV_GLYPH_RASTER_COLOR;
                    rd.foreground = lnv_color8(200u, 120u, 60u, 220u);
                    rd.palette = si;
                    (void)lnv_text_rasterize_glyph(g_fuzz_font_eng, gr.face, gr.glyphs[gi], &rd, &bm);
                }

                if (lnv_text_glyph_outline(g_fuzz_font_eng, gr.face, gr.glyphs[gi], 32.0f, rd.synthesis, &path) ==
                    LNV_OK) {
                    if (lnv_path_validate(&path) != LNV_OK) {
                        abort();
                    }
                }
                tested++;
            }
        }
        /* Also directly probe the first 6 glyph IDs in COLOR mode at 3 sizes regardless of cmap. */
        if (first_face != NULL) {
            static const float k_probe_sizes[3] = {16.0f, 32.0f, 64.0f};
            uint32_t gid, si;
            for (gid = 1u; gid <= 6u; ++gid) {
                for (si = 0u; si < 3u; ++si) {
                    LnvGlyphRasterDesc rd;
                    LnvGlyphBitmap bm;
                    memset(&rd, 0, sizeof(rd));
                    rd.size_px = k_probe_sizes[si];
                    rd.mode = LNV_GLYPH_RASTER_COLOR;
                    rd.foreground = lnv_color8(180u, 90u, 220u, 255u);
                    (void)lnv_text_rasterize_glyph(g_fuzz_font_eng, first_face, gid, &rd, &bm);
                }
            }
        }
        lnv_text_layout_destroy(ly);
    }

    lnv_font_collection_release(col);
    return 0;
}
