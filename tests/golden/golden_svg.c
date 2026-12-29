/*
 * Lunivect tests - Pictures of Ext::Svg and of resvg 0.50.0, side by side (T6-PAR-11, RFC-0056 section 9).
 * SPDX-License-Identifier: MIT
 *
 * The other suites compare Lunivect with an older Lunivect. Here the expected pictures are of another program that reads SVG:
 * tests/golden/ref/resvg/, made by tools/golden/resvg_refs.py. The two smooth edges in different ways, so a pixel has to be between the
 * darkest and the brightest of the nine pixels around it in the other picture, two levels aside; and the average of the picture has to be
 * the same up to 0.1 levels, which finds a line of 1.1 pixels where one of 1.0 should be. What is allowed more has a reason:
 *   chords    a curve is drawn as lines up to a quarter of a pixel inside of it, which shows most on lines of one pixel
 *   seam      two smooth edges lie in the same pixel; resvg's picture is an average of 8 x 8 pixels, where they are apart
 *   inner     in the inner angle of a stroke, a pixel gets the larger part of the two lines and not both
 *   turn      a colour of a gradient between two pixels
 *   rounding  a group of half the opacity is a level off
 */
#define SF_W 900
#define SF_H 500
#define SF_PITCH 3840u
#include "../render2d/styles_fixture.h"
#include "lunivect/ext/svg.h"
#include "golden.h"

#define GS_TILE 100
#define GS_COLUMNS (SF_W / GS_TILE)

static const struct GsPicture {
    const char *name;
    int apart;          /* levels that a pixel may be outside of the nine pixels */
    float mean;         /* and the average of the picture from the other average, in levels */
} gs_pictures[] = {
    {"arcs", 22, 0.45f},                              /* chords */
    {"caps", 2, 0.10f},
    {"clip_many", 2, 0.10f},
    {"clip_nested", 2, 0.20f},                       /* chords */
    {"clip_simple", 2, 0.15f},                       /* chords */
    {"closed_strokes", 2, 0.10f},
    {"colors", 2, 0.10f},
    {"crossing", 2, 0.10f},
    {"curves", 30, 0.20f},                            /* chords */
    {"dashes", 2, 0.10f},
    {"gradient_alpha", 5, 0.10f},                    /* turn */
    {"gradient_stroke", 2, 0.10f},
    {"holes", 2, 0.10f},
    {"icon_filled_24", 2, 0.20f},                    /* chords */
    {"icon_gear_16", 8, 0.10f},                      /* chords */
    {"icon_home_100", 2, 0.10f},
    {"icon_home_16", 58, 0.10f},                      /* inner */
    {"icon_home_24", 2, 0.10f},
    {"icon_search_16", 20, 0.10f},                    /* chords */
    {"illustration", 4, 0.25f},                      /* chords */
    {"joins", 2, 0.10f},
    {"letters", 2, 0.30f},                           /* chords */
    {"linear", 5, 0.10f},                            /* turn */
    {"linear_spread", 2, 0.10f},
    {"mask_alpha", 2, 0.10f},
    {"mask_bright", 2, 0.15f},                       /* rounding */
    {"mask_gradient", 2, 0.10f},
    {"mask_group", 2, 0.10f},
    {"mask_region", 2, 0.10f},
    {"nested_svg", 2, 0.10f},
    {"opacity", 2, 0.25f},                           /* rounding */
    {"opacity_strokes", 2, 0.20f},                   /* chords */
    {"radial", 6, 0.10f},                            /* turn */
    {"radial_squashed", 5, 0.10f},                   /* turn */
    {"shapes", 2, 0.10f},
    {"star_evenodd", 4, 0.10f},                      /* seam */
    {"star_nonzero", 2, 0.10f},
    {"stroke_transform", 32, 0.10f},                  /* seam */
    {"styles", 2, 0.10f},
    {"transforms", 2, 0.10f},
    {"use", 18, 0.10f},                               /* chords */
    {"view_huge", 2, 0.10f},
    {"view_meet", 2, 0.10f},
    {"view_slice", 2, 0.10f},
    {"view_tiny", 2, 0.10f},
};
#define GS_COUNT ((int)(sizeof(gs_pictures) / sizeof(gs_pictures[0])))

typedef struct GsSheet {
    LnvDrawing *drawings[sizeof(gs_pictures) / sizeof(gs_pictures[0])];
    unsigned char *want;    /* like SfFx::px */
} GsSheet;

static const char *gs_folder(void)
{
    const char *v = getenv("LNV_GOLDEN_REF_DIR");
    return v != NULL && v[0] != '\0' ? v : LNV_GOLDEN_REF_DIR;
}

static LnvRect gs_place(int i, float w, float h) { return lnv_rect((float)(i % GS_COLUMNS * GS_TILE), (float)(i / GS_COLUMNS * GS_TILE), w, h); }

static void gs_draw(LnvCanvas *c, void *user)
{
    const GsSheet *s = (const GsSheet *)user;
    int i;
    for (i = 0; i < GS_COUNT; ++i) {
        LnvVec2 size;
        if (s->drawings[i] == NULL) continue;
        size = lnv_drawing_size(s->drawings[i]);
        lnv_canvas_draw_drawing(c, s->drawings[i], gs_place(i, size.x, size.y), NULL);
    }
}

static bool gs_load(const SfFx *f, GsSheet *s, int i)
{
    LnvSvgDesc desc = lnv_svg_desc_default();
    LnvSvgReport report = lnv_svg_report_init();
    char path[512], err[256];
    unsigned char *rgba = NULL;
    void *file = NULL;
    uint32_t w = 0u, h = 0u, y;
    size_t size = 0u;
    const LnvRect at = gs_place(i, 0.0f, 0.0f);
    LnvResult r;
    (void)snprintf(path, sizeof(path), "%s/resvg/%s.svg", gs_folder(), gs_pictures[i].name);
    r = lnv_fs_read_all(lnv_native_file_system(), path, NULL, 1u << 20, &file, &size);
    if (r != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "%s: %s", path, lnv_result_name(r));
        return false;
    }
    desc.data = file;
    desc.data_size = size;
    r = lnv_svg_load(f->ctx, &desc, &s->drawings[i], &report);
    lnv_free(lnv_default_allocator(), file, size + 1u, 1u);
    if (r != LNV_OK || report.left_out != 0u) {
        lnv_test_failf(__FILE__, __LINE__, "%s: %s, %s", path, lnv_result_name(r), report.message);
        return false;
    }
    (void)snprintf(path, sizeof(path), "%s/resvg/%s.png", gs_folder(), gs_pictures[i].name);
    if (!golden_png_read(path, &rgba, &w, &h, err, sizeof(err)) || w > GS_TILE || h > GS_TILE) {
        lnv_test_failf(__FILE__, __LINE__, "%s: %s", path, rgba == NULL ? err : "larger than a tile");
        free(rgba);
        return false;
    }
    for (y = 0u; y < h; ++y) memcpy(s->want + ((size_t)at.y + y) * SF_PITCH + (size_t)at.x * 4u, rgba + (size_t)y * w * 4u, (size_t)w * 4u);
    free(rgba);
    return true;
}

/* How far the pixels of `a` are outside of the nine around them in `b`, in a tile. */
static int gs_outside(const unsigned char *a, const unsigned char *b, int i, int *at_x, int *at_y)
{
    const int left = i % GS_COLUMNS * GS_TILE, top = i / GS_COLUMNS * GS_TILE;
    int x, y, k, dx, dy, worst = 0;
    for (y = 0; y < GS_TILE; ++y) {
        for (x = 0; x < GS_TILE; ++x) {
            for (k = 0; k < 3; ++k) {
                const int v = a[(size_t)(top + y) * SF_PITCH + (size_t)(left + x) * 4u + (size_t)k];
                int low = 255, high = 0, d;
                for (dy = -1; dy <= 1; ++dy) {
                    for (dx = -1; dx <= 1; ++dx) {
                        int o;
                        if (x + dx < 0 || x + dx >= GS_TILE || y + dy < 0 || y + dy >= GS_TILE) continue;
                        o = b[(size_t)(top + y + dy) * SF_PITCH + (size_t)(left + x + dx) * 4u + (size_t)k];
                        if (o < low) low = o;
                        if (o > high) high = o;
                    }
                }
                d = v < low ? low - v : v > high ? v - high : 0;
                if (d <= worst) continue;
                worst = d;
                *at_x = x;
                *at_y = y;
            }
        }
    }
    return worst;
}

static double gs_mean(const unsigned char *a, int i)
{
    const int left = i % GS_COLUMNS * GS_TILE, top = i / GS_COLUMNS * GS_TILE;
    double sum = 0.0;
    int x, y, k;
    for (y = 0; y < GS_TILE; ++y) {
        for (x = 0; x < GS_TILE; ++x) {
            for (k = 0; k < 3; ++k) sum += a[(size_t)(top + y) * SF_PITCH + (size_t)(left + x) * 4u + (size_t)k];
        }
    }
    return sum / (3.0 * GS_TILE * GS_TILE);
}

static void gs_run(LnvGpuBackend backend, const char *backend_name)
{
    GsSheet s;
    SfFx f;
    int i;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    memset(&s, 0, sizeof(s));
    s.want = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    LNV_REQUIRE(s.want != NULL);
    memset(s.want, 255, (size_t)SF_PITCH * SF_H);
    for (i = 0; i < GS_COUNT; ++i) (void)gs_load(&f, &s, i);
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), gs_draw, &s));
    sf_read(&f);
    for (i = 0; i < GS_COUNT; ++i) {
        int x = 0, y = 0, x2 = 0, y2 = 0;
        const int out = gs_outside(f.px, s.want, i, &x, &y), missing = gs_outside(s.want, f.px, i, &x2, &y2);
        const double mean = gs_mean(f.px, i) - gs_mean(s.want, i);
        if (getenv("LNV_GOLDEN_KEEP") != NULL) printf("  %-18s %3d at (%d, %d), %3d at (%d, %d), %+.3f\n", gs_pictures[i].name, out, x, y, missing, x2, y2, mean);
        if (out > gs_pictures[i].apart || missing > gs_pictures[i].apart || fabs(mean) > (double)gs_pictures[i].mean) {
            lnv_test_failf(__FILE__, __LINE__, "%s, %s: %d outside of resvg's at (%d, %d), %d the other way at (%d, %d), the average is %+.3f from it", backend_name,
                           gs_pictures[i].name, out, x, y, missing, x2, y2, mean);
        }
        lnv_drawing_release(s.drawings[i]);
    }
    if (getenv("LNV_GOLDEN_KEEP") != NULL) {        /* one below the other: ours, resvg's */
        char name[96];
        FILE *o;
        (void)snprintf(name, sizeof(name), "svg-resvg-%s.rgba", backend_name);
        o = fopen(name, "wb");
        if (o != NULL) {
            fwrite(f.px, SF_PITCH, SF_H, o);
            fwrite(s.want, SF_PITCH, SF_H, o);
            fclose(o);
        }
    }
    free(s.want);
    sf_destroy(&f);
}

#define DEFINE_SVG_GOLDEN(name, backend_enum)                                                       \
    static void gs_##name##_resvg(void) { gs_run(backend_enum, #name); }                            \
    LNV_TEST_SUITE(golden_svg_##name) = {                                                           \
        {"golden." #name ".svg_resvg", gs_##name##_resvg},                                          \
    };                                                                                              \
    LNV_TEST_SUITE_COUNT(golden_svg_##name);

#if defined(LNV_GOLDEN_D3D11)
DEFINE_SVG_GOLDEN(d3d11, LNV_GPU_BACKEND_D3D11)
#endif
#if defined(LNV_GOLDEN_D3D12)
DEFINE_SVG_GOLDEN(d3d12, LNV_GPU_BACKEND_D3D12)
#endif
#if defined(LNV_GOLDEN_VULKAN)
DEFINE_SVG_GOLDEN(vulkan, LNV_GPU_BACKEND_VULKAN)
#endif
#if defined(LNV_GOLDEN_METAL)
DEFINE_SVG_GOLDEN(metal, LNV_GPU_BACKEND_METAL)
#endif
#if defined(LNV_GOLDEN_GLES3)
DEFINE_SVG_GOLDEN(gles3, LNV_GPU_BACKEND_GLES3)
#endif
