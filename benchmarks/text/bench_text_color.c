/*
 * Lunivect Text COLRv1 color glyph rasterization benchmark (T2-TEXT-02, RFC-0008 §7).
 * Measures per-glyph median rasterization time at 32 px and 128 px on the 51 PoC-T2 emoji corpus
 * using Windows Segoe UI Emoji (or a caller-supplied --font path; falls back to synthetic COLRv1
 * when run as a CI smoke test on hosts without seguiemj.ttf).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"
#include "lunivect/text.h"
#include "test_color_fonts.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const k_emoji_corpus[51] = {
    "\xF0\x9F\x98\x80", "\xF0\x9F\x98\x82", "\xF0\x9F\xA5\xB0", "\xF0\x9F\x98\x8E", "\xF0\x9F\xA4\xAF",
    "\xF0\x9F\xA5\xB6", "\xF0\x9F\xA4\xA0", "\xF0\x9F\xA5\xBA", "\xF0\x9F\xAB\xA0", "\xF0\x9F\x98\x88",
    "\xF0\x9F\x91\x8D", "\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBB", "\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD",
    "\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBF", "\xF0\x9F\x91\x8B", "\xF0\x9F\x91\x8B\xF0\x9F\x8F\xBE",
    "\xF0\x9F\x99\x8F", "\xF0\x9F\x99\x8F\xF0\x9F\x8F\xBC",
    "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7\xE2\x80\x8D\xF0\x9F\x91\xA6",
    "\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x92\xBB", "\xF0\x9F\xA7\x91\xE2\x80\x8D\xF0\x9F\x9A\x80",
    "\xF0\x9F\x8F\xB3\xEF\xB8\x8F\xE2\x80\x8D\xF0\x9F\x8C\x88",
    "\xF0\x9F\x8F\xB3\xEF\xB8\x8F\xE2\x80\x8D\xE2\x9A\xA7\xEF\xB8\x8F",
    "\xF0\x9F\x90\x88\xE2\x80\x8D\xE2\xAC\x9B", "\xE2\x9D\xA4\xEF\xB8\x8F\xE2\x80\x8D\xF0\x9F\x94\xA5",
    "\xF0\x9F\x98\xAE\xE2\x80\x8D\xF0\x9F\x92\xA8",
    "\xF0\x9F\x87\xBA\xF0\x9F\x87\xB8", "\xF0\x9F\x87\xAF\xF0\x9F\x87\xB5", "\xF0\x9F\x87\xA8\xF0\x9F\x87\xB3",
    "\xF0\x9F\x87\xAC\xF0\x9F\x87\xA7", "\xF0\x9F\x87\xA9\xF0\x9F\x87\xAA", "\xF0\x9F\x87\xAB\xF0\x9F\x87\xB7",
    "\xF0\x9F\x8C\x88", "\xF0\x9F\x94\xA5", "\xF0\x9F\x92\x8E", "\xF0\x9F\x8E\xA8",
    "\xF0\x9F\x9A\x80", "\xF0\x9F\x8E\xB8", "\xF0\x9F\x8C\xB8", "\xF0\x9F\x8D\x95",
    "\xE2\x9A\xBD", "\xF0\x9F\x8F\x86", "\xF0\x9F\x8E\x89", "\xF0\x9F\x94\xAE",
    "\xF0\x9F\xA6\x8B", "\xF0\x9F\x8C\x8D", "\xE2\x98\x80\xEF\xB8\x8F", "\xF0\x9F\x8C\x99",
    "\xF0\x9F\x8D\xA6", "\xF0\x9F\x8E\x90", "\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\xA6\xB1"
};

static int cmp_double(const void *a, const void *b)
{
    double da = *(const double *)a;
    double db = *(const double *)b;
    return da < db ? -1 : (da > db ? 1 : 0);
}

int main(int argc, char **argv)
{
    const char *font_path = NULL;
    int rounds = 5;
    bool use_synth = false;
    uint8_t *synth_ttf = NULL;
    size_t synth_sz = 0u;
    LnvContext *ctx = NULL;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    LnvFontSource src;
    LnvFontCollectionDesc fcd;
    const LnvFontFace *face = NULL;
    uint32_t gids[51];
    uint32_t glyph_count = 0u;
    static const float sizes[2] = {32.0f, 128.0f};
    int ai, si;

    for (ai = 1; ai < argc; ++ai) {
        if (strcmp(argv[ai], "--font") == 0 && ai + 1 < argc) {
            font_path = argv[++ai];
        } else if (strcmp(argv[ai], "--rounds") == 0 && ai + 1 < argc) {
            rounds = atoi(argv[++ai]);
            if (rounds < 1) rounds = 1;
            if (rounds > 51) rounds = 51;
        } else if (strcmp(argv[ai], "--synthetic") == 0) {
            use_synth = true;
        }
    }

    if (!use_synth && font_path == NULL) {
#if defined(_WIN32)
        FILE *fp = fopen("C:/Windows/Fonts/seguiemj.ttf", "rb");
        if (fp != NULL) {
            fclose(fp);
            font_path = "C:/Windows/Fonts/seguiemj.ttf";
        } else {
            use_synth = true;
        }
#else
        use_synth = true;
#endif
    }

    if (lnv_context_create(NULL, &ctx) != LNV_OK) return 1;
    if (lnv_text_engine_create(ctx, NULL, &eng) != LNV_OK) {
        lnv_context_destroy(ctx);
        return 1;
    }

    memset(&src, 0, sizeof(src));
    if (use_synth) {
        synth_ttf = lnv_build_synth_colrv1_ttf("BenchCOLRv1", &synth_sz);
        src.data = synth_ttf;
        src.data_size = synth_sz;
    } else {
        src.path = font_path;
    }
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    if (lnv_font_collection_create(eng, &fcd, &col) != LNV_OK) {
        fprintf(stderr, "bench-text-color: failed to load font\n");
        lnv_text_engine_destroy(eng);
        lnv_context_destroy(ctx);
        free(synth_ttf);
        return 1;
    }

    if (use_synth) {
        LnvTextStyle st;
        LnvTextLayoutDesc ld;
        LnvTextLayout *ly = NULL;
        LnvGlyphRun run;
        uint32_t i;
        memset(&st, 0, sizeof(st));
        st.font.family = "BenchCOLRv1";
        st.size = 32.0f;
        st.color = lnv_color8(255u, 255u, 255u, 255u);
        memset(&ld, 0, sizeof(ld));
        ld.size = (uint32_t)sizeof(ld);
        ld.fonts = col;
        ld.text = "S";
        ld.text_len = 1u;
        ld.styles = &st;
        ld.style_count = 1u;
        if (lnv_text_layout_create(eng, &ld, &ly) == LNV_OK && lnv_text_layout_run(ly, 0u, &run)) {
            face = run.face;
        }
        lnv_text_layout_destroy(ly);
        for (i = 1u; i <= 41u; ++i) gids[glyph_count++] = i;
    } else {
        LnvTextStyle st;
        uint32_t i;
        memset(&st, 0, sizeof(st));
        st.font.family = "Segoe UI Emoji";
        st.size = 32.0f;
        st.color = lnv_color8(255u, 255u, 255u, 255u);
        for (i = 0u; i < 51u; ++i) {
            LnvTextLayoutDesc ld;
            LnvTextLayout *ly = NULL;
            LnvGlyphRun run;
            memset(&ld, 0, sizeof(ld));
            ld.size = (uint32_t)sizeof(ld);
            ld.fonts = col;
            ld.text = k_emoji_corpus[i];
            ld.text_len = strlen(k_emoji_corpus[i]);
            ld.styles = &st;
            ld.style_count = 1u;
            if (lnv_text_layout_create(eng, &ld, &ly) == LNV_OK && lnv_text_layout_run(ly, 0u, &run) &&
                run.glyph_count >= 1u) {
                if (face == NULL) face = run.face;
                gids[glyph_count++] = run.glyphs[0];
            }
            lnv_text_layout_destroy(ly);
        }
    }

    if (face == NULL || glyph_count == 0u) {
        fprintf(stderr, "bench-text-color: no glyphs resolved\n");
        lnv_font_collection_release(col);
        lnv_text_engine_destroy(eng);
        lnv_context_destroy(ctx);
        free(synth_ttf);
        return 1;
    }

    printf("bench-text-color: source=%s glyphs=%u rounds=%d\n", use_synth ? "synthetic-colrv1" : "system-seguiemj",
           (unsigned)glyph_count, rounds);

    for (si = 0; si < 2; ++si) {
        double times_ms[51];
        uint32_t color_glyphs = 0u;
        int r;
        uint32_t gi;

        /* Warmup pass */
        for (gi = 0u; gi < glyph_count; ++gi) {
            LnvGlyphRasterDesc rd;
            LnvGlyphBitmap bm;
            memset(&rd, 0, sizeof(rd));
            rd.size_px = sizes[si];
            rd.mode = LNV_GLYPH_RASTER_COLOR;
            if (lnv_text_rasterize_glyph(eng, face, gids[gi], &rd, &bm) != LNV_OK) {
                fprintf(stderr, "bench-text-color: rasterize failed for gid=%u\n", (unsigned)gids[gi]);
                return 2;
            }
            if (bm.format == LNV_GLYPH_BITMAP_RGBA8_PREMUL) color_glyphs++;
        }

        for (r = 0; r < rounds; ++r) {
            uint64_t t0 = lnv_time_now_ns();
            for (gi = 0u; gi < glyph_count; ++gi) {
                LnvGlyphRasterDesc rd;
                LnvGlyphBitmap bm;
                memset(&rd, 0, sizeof(rd));
                rd.size_px = sizes[si];
                rd.mode = LNV_GLYPH_RASTER_COLOR;
                (void)lnv_text_rasterize_glyph(eng, face, gids[gi], &rd, &bm);
            }
            times_ms[r] = (double)(lnv_time_now_ns() - t0) * 1e-6;
        }
        qsort(times_ms, (size_t)rounds, sizeof(double), cmp_double);
        {
            double med_total = times_ms[rounds / 2];
            double per_glyph = med_total / (double)glyph_count;
            printf("  size=%.0f px: total_median=%.3f ms  per_glyph=%.4f ms (%.1f us)  color_glyphs=%u/%u\n",
                   (double)sizes[si], med_total, per_glyph, per_glyph * 1000.0, (unsigned)color_glyphs,
                   (unsigned)glyph_count);
        }
    }

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(synth_ttf);
    return 0;
}
