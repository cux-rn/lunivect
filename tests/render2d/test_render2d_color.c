/*
 * Lunivect Render2D tests - colour management (RFC-0055): HDR and wide-gamut video, targets in extended sRGB, wide colours, the pass
 * from such a target to the screen (T6-REF-01).
 * SPDX-License-Identifier: MIT
 *
 * The reference knows nothing of the shaders: the formulas of SMPTE ST 2084, ITU-R BT.2100 and BT.2390 are written once more here, in
 * double precision, and the matrices are made of the chromaticities.
 */
#define SF_W 160
#define SF_H 120
#define SF_PITCH 1280u     /* 160 half-float pixels, and a multiple of LNV_GPU_COPY_PITCH_ALIGNMENT */
#include "styles_fixture.h"
#include "lunivect/render2d_effects.h"

#define CO_COUNT(a) (sizeof(a) / sizeof((a)[0]))

#if defined(LNV_TEST_RENDER2D_INTERNAL)
float lnv_r2d_take_light_(LnvRender2D *r);   /* render2d.c; App asks with it what the frame needs */
#endif

/* ---- The reference ---------------------------------------------------------------------------- */

typedef struct CoMat {
    double m[3][3];
} CoMat;

static CoMat co_mul(const CoMat *a, const CoMat *b)
{
    CoMat r;
    int i, j;
    for (i = 0; i < 3; ++i) {
        for (j = 0; j < 3; ++j) r.m[i][j] = a->m[i][0] * b->m[0][j] + a->m[i][1] * b->m[1][j] + a->m[i][2] * b->m[2][j];
    }
    return r;
}

static CoMat co_inverse(const CoMat *a)
{
    CoMat r;
    int i, j;
    double det = 0.0;
    for (i = 0; i < 3; ++i) {
        for (j = 0; j < 3; ++j) {
            int a0 = (j + 1) % 3, a1 = (j + 2) % 3, b0 = (i + 1) % 3, b1 = (i + 2) % 3;
            r.m[i][j] = a->m[a0][b0] * a->m[a1][b1] - a->m[a0][b1] * a->m[a1][b0];
        }
    }
    for (i = 0; i < 3; ++i) det += a->m[0][i] * r.m[i][0];
    for (i = 0; i < 3; ++i) {
        for (j = 0; j < 3; ++j) r.m[i][j] /= det;
    }
    return r;
}

/* Linear RGB with these primaries (x, y of red, green, blue) and the white D65 to XYZ. */
static CoMat co_to_xyz(const double p[6])
{
    static const double white[3] = {0.3127 / 0.3290, 1.0, (1.0 - 0.3127 - 0.3290) / 0.3290};
    CoMat c, inv;
    int i, k;
    for (k = 0; k < 3; ++k) {
        double x = p[k * 2], y = p[k * 2 + 1];
        c.m[0][k] = x / y;
        c.m[1][k] = 1.0;
        c.m[2][k] = (1.0 - x - y) / y;
    }
    inv = co_inverse(&c);
    for (k = 0; k < 3; ++k) {
        double s = inv.m[k][0] * white[0] + inv.m[k][1] * white[1] + inv.m[k][2] * white[2];
        for (i = 0; i < 3; ++i) c.m[i][k] *= s;
    }
    return c;
}

static const double CO_SRGB[6] = {0.640, 0.330, 0.300, 0.600, 0.150, 0.060};
static const double CO_P3[6] = {0.680, 0.320, 0.265, 0.690, 0.150, 0.060};
static const double CO_BT2020[6] = {0.708, 0.292, 0.170, 0.797, 0.131, 0.046};

static void co_to_srgb(LnvColorPrimaries from, const double in[3], double out[3])
{
    CoMat a, b;
    int i;
    if (from != LNV_COLOR_PRIMARIES_BT2020 && from != LNV_COLOR_PRIMARIES_P3_D65) {
        memcpy(out, in, 3 * sizeof(double));
        return;
    }
    a = co_to_xyz(CO_SRGB);
    a = co_inverse(&a);
    b = co_to_xyz(from == LNV_COLOR_PRIMARIES_BT2020 ? CO_BT2020 : CO_P3);
    a = co_mul(&a, &b);
    for (i = 0; i < 3; ++i) out[i] = a.m[i][0] * in[0] + a.m[i][1] * in[1] + a.m[i][2] * in[2];
}

static double co_encode(double x)
{
    double a = fabs(x), e = a <= 0.0031308 ? 12.92 * a : 1.055 * pow(a, 1.0 / 2.4) - 0.055;
    return x < 0.0 ? -e : e;
}

static double co_decode(double x)
{
    double a = fabs(x), e = a <= 0.04045 ? a / 12.92 : pow((a + 0.055) / 1.055, 2.4);
    return x < 0.0 ? -e : e;
}

static double co_sat(double x) { return x < 0.0 ? 0.0 : x > 1.0 ? 1.0 : x; }

static double co_pq_encode(double nits)
{
    double y = pow(nits / 10000.0, 2610.0 / 16384.0);
    return pow((3424.0 / 4096.0 + 2413.0 / 128.0 * y) / (1.0 + 2392.0 / 128.0 * y), 2523.0 / 32.0);
}

static double co_pq_decode(double e)
{
    double p = pow(e, 32.0 / 2523.0), n = p - 3424.0 / 4096.0;
    return 10000.0 * pow((n > 0.0 ? n : 0.0) / (2413.0 / 128.0 - 2392.0 / 128.0 * p), 16384.0 / 2610.0);
}

/* Light of a display with 1000 cd/m2. */
static void co_hlg(const double e[3], double out[3])
{
    double s[3], y;
    int i;
    for (i = 0; i < 3; ++i) s[i] = e[i] <= 0.5 ? e[i] * e[i] / 3.0 : (exp((e[i] - 0.55991073) / 0.17883277) + 0.28466892) / 12.0;
    y = 0.2627 * s[0] + 0.6780 * s[1] + 0.0593 * s[2];
    for (i = 0; i < 3; ++i) out[i] = y > 0.0 ? 1000.0 * pow(y, 0.2) * s[i] : 0.0;
}

/* What the light `nits` of content whose brightest is `peak` becomes on a screen whose brightest is `top` (BT.2390 section 5.4.1). */
static double co_eetf(double nits, double peak, double top)
{
    double pk = co_pq_encode(peak), m = co_pq_encode(top) / pk, e = co_pq_encode(nits) / pk, ks = 1.5 * m - 0.5, t;
    if (peak <= top) return nits;
    if (e > 1.0) e = 1.0;
    if (e < ks) return nits;
    t = (e - ks) / (1.0 - ks);
    e = (2 * t * t * t - 3 * t * t + 1) * ks + (t * t * t - 2 * t * t + t) * (1.0 - ks) + (3 * t * t - 2 * t * t * t) * m;
    return co_pq_decode(e * pk);
}

typedef struct CoScreen {
    double white, headroom;
    bool extended;
} CoScreen;

/* A pixel of a video with the signal `rgb`, sRGB-encoded as the target stores it. */
static void co_video(const double signal[3], LnvColorTransfer transfer, LnvColorPrimaries primaries, double peak, const CoScreen *s,
                     double out[3])
{
    double c[3], light[3], lin[3], m, f;
    int i;
    for (i = 0; i < 3; ++i) c[i] = co_sat(signal[i]);
    if (transfer == LNV_COLOR_TRANSFER_PQ || transfer == LNV_COLOR_TRANSFER_HLG) {
        if (transfer == LNV_COLOR_TRANSFER_PQ) {
            for (i = 0; i < 3; ++i) light[i] = co_pq_decode(c[i]);
        } else {
            co_hlg(c, light);
        }
        m = light[0] > light[1] ? light[0] : light[1];
        if (light[2] > m) m = light[2];
        f = m > 0.0 ? co_eetf(m, peak, s->white * s->headroom) / m : 1.0;
        for (i = 0; i < 3; ++i) lin[i] = light[i] * f / s->white;
    } else {
        if (primaries != LNV_COLOR_PRIMARIES_BT2020 && primaries != LNV_COLOR_PRIMARIES_P3_D65) {
            memcpy(out, c, sizeof(c));
            return;
        }
        for (i = 0; i < 3; ++i) lin[i] = co_decode(c[i]);
    }
    co_to_srgb(primaries, lin, c);
    if (!s->extended) {
        double y = 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2], lo = c[0] < c[1] ? c[0] : c[1];
        if (c[2] < lo) lo = c[2];
        if (lo < 0.0) {
            f = y / (y - lo);
            for (i = 0; i < 3; ++i) c[i] = y + (c[i] - y) * f;
        }
        for (i = 0; i < 3; ++i) c[i] = co_sat(c[i]);
    }
    for (i = 0; i < 3; ++i) out[i] = co_encode(c[i]);
}

/* ---- Pictures ---------------------------------------------------------------------------------- */

static double co_half(const unsigned char *p)
{
    uint32_t h = (uint32_t)p[0] | ((uint32_t)p[1] << 8);
    uint32_t e = (h >> 10) & 31u, m = h & 1023u;
    double v = e == 0u ? ldexp((double)m, -24) : e == 31u ? (m != 0u ? NAN : HUGE_VAL) : ldexp((double)(m + 1024u), (int)e - 25);
    return (h & 0x8000u) != 0u ? -v : v;
}

/* Draw with this encoding, white and headroom, and read the result back. */
static LnvResult co_render(SfFx *f, LnvGpuEncoding encoding, float white, float headroom, LnvColor8 clear, SfDraw draw, void *user)
{
    LnvRender2DTarget t;
    LnvCanvas *c = NULL;
    LnvResult r;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    memset(&t, 0, sizeof(t));
    t.size = (uint32_t)sizeof(t);
    t.texture = f->rt;
    t.load = LNV_GPU_LOAD_CLEAR;
    t.clear_color = clear;
    t.content_scale = 1.0f;
    t.encoding = encoding;
    t.white_nits = white;
    t.headroom = headroom;
    LNV_CHECK_OK(lnv_gpu_begin_frame(f->dev, NULL));
    r = lnv_render2d_begin(f->r2d, &t, &c);
    if (r == LNV_OK) {
        LnvResult err;
        draw(c, user);
        err = lnv_canvas_error(c);
        r = lnv_render2d_end(f->r2d, c, NULL);
        if (err != LNV_OK) r = err;
    }
    LNV_CHECK_OK(lnv_gpu_end_frame(f->dev));
    LNV_CHECK_OK(lnv_gpu_begin_frame(f->dev, NULL));
    if (lnv_gpu_acquire_command_buffer(f->dev, &cmd) == LNV_OK) {
        memset(&reg, 0, sizeof(reg));
        reg.width = SF_W;
        reg.height = SF_H;
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, f->rt, &reg, f->rb, 0u, SF_PITCH);
        LNV_CHECK_OK(lnv_gpu_submit(f->dev, cmd));
    }
    LNV_CHECK_OK(lnv_gpu_end_frame(f->dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(f->dev));
    LNV_CHECK_OK(lnv_gpu_buffer_read(f->dev, f->rb, 0u, f->px, (uint64_t)SF_PITCH * SF_H));
    return r;
}

static LnvGpuTexture co_texture(SfFx *f, LnvGpuFormat fmt, uint32_t w, uint32_t h, const void *data, uint32_t pitch)
{
    LnvGpuTextureDesc td;
    LnvGpuTextureData init;
    LnvGpuTexture tex = {0};
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = fmt;
    td.width = w;
    td.height = h;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
    td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
    td.array_layers = 1u;
    init.data = data;
    init.row_pitch = pitch;
    LNV_CHECK_OK(lnv_gpu_texture_create(f->dev, &td, &init, &tex));
    return tex;
}

/* ---- HDR video (section 9) --------------------------------------------------------------------- */

#define CO_CELL 4                      /* pixels; two of chroma */
#define CO_COLS (SF_W / CO_CELL)
#define CO_ROWS (SF_H / CO_CELL)

/* A picture of 40 x 30 colours in 10 bits, as dav1d gives it. */
typedef struct CoFilm {
    uint16_t y[SF_W * SF_H], u[SF_W * SF_H / 4], v[SF_W * SF_H / 4];
    LnvGpuYuvFrame frame;
    LnvColor8 tint;
    float opacity;
    bool round_clip;
} CoFilm;

static uint32_t co_random(uint32_t *state)
{
    *state = *state * 1664525u + 1013904223u;
    return *state >> 8;
}

static void co_film_cell(const CoFilm *s, int col, int row, int yuv[3])
{
    yuv[0] = s->y[row * CO_CELL * SF_W + col * CO_CELL];
    yuv[1] = s->u[row * (CO_CELL / 2) * (SF_W / 2) + col * (CO_CELL / 2)];
    yuv[2] = s->v[row * (CO_CELL / 2) * (SF_W / 2) + col * (CO_CELL / 2)];
}

/* Greys in the first 10 rows, random colours below. */
static void co_film_fill(CoFilm *s)
{
    uint32_t seed = 7u;
    int col, row, i, j;
    memset(s, 0, sizeof(*s));
    for (row = 0; row < CO_ROWS; ++row) {
        for (col = 0; col < CO_COLS; ++col) {
            int n = row * CO_COLS + col, y, u, v;
            if (row < 10) {
                y = n * 1023 / (10 * CO_COLS - 1);
                u = v = 512;
            } else {
                y = (int)(co_random(&seed) % 1024u);
                u = 512 + ((int)(co_random(&seed) % 1024u) - 512) * (row % 3 + 1) / 3;
                v = 512 + ((int)(co_random(&seed) % 1024u) - 512) * (row % 3 + 1) / 3;
            }
            for (j = 0; j < CO_CELL; ++j) {
                for (i = 0; i < CO_CELL; ++i) {
                    s->y[(row * CO_CELL + j) * SF_W + col * CO_CELL + i] = (uint16_t)y;
                    s->u[(row * CO_CELL + j) / 2 * (SF_W / 2) + (col * CO_CELL + i) / 2] = (uint16_t)u;
                    s->v[(row * CO_CELL + j) / 2 * (SF_W / 2) + (col * CO_CELL + i) / 2] = (uint16_t)v;
                }
            }
        }
    }
    s->tint = lnv_color8(255, 255, 255, 255);
    s->opacity = 1.0f;
}

static void co_film_upload(SfFx *f, CoFilm *s)
{
    LnvGpuYuvFrame *y = &s->frame;
    y->size = (uint32_t)sizeof(*y);
    y->planes[0] = co_texture(f, LNV_GPU_FORMAT_R16_UNORM, SF_W, SF_H, s->y, SF_W * 2u);
    y->planes[1] = co_texture(f, LNV_GPU_FORMAT_R16_UNORM, SF_W / 2, SF_H / 2, s->u, SF_W);
    y->planes[2] = co_texture(f, LNV_GPU_FORMAT_R16_UNORM, SF_W / 2, SF_H / 2, s->v, SF_W);
    y->plane_count = 3u;
    y->layout = LNV_YUV_LAYOUT_I420_10LE;
    y->color_space.matrix = LNV_COLOR_MATRIX_BT2020_NCL;
    y->color_space.range = LNV_COLOR_RANGE_FULL;
    y->width = SF_W;
    y->height = SF_H;
}

static void co_film_free(SfFx *f, CoFilm *s)
{
    int i;
    for (i = 0; i < 3; ++i) lnv_gpu_texture_destroy(f->dev, s->frame.planes[i]);
}

static void co_film_draw(LnvCanvas *c, void *user)
{
    const CoFilm *s = (const CoFilm *)user;
    lnv_canvas_push_opacity(c, s->opacity);
    if (s->round_clip) lnv_canvas_push_clip_rounded_rect(c, lnv_rect(0.0f, 0.0f, SF_W, SF_H), lnv_corner_radii(3.0f));
    lnv_canvas_draw_yuv(c, &s->frame, lnv_rect(0.0f, 0.0f, SF_W, SF_H), s->tint, LNV_CANVAS_SAMPLING_NEAREST);
    if (s->round_clip) lnv_canvas_pop(c);
    lnv_canvas_pop(c);
}

static void co_film_signal(const CoFilm *s, int col, int row, double rgb[3])
{
    int yuv[3];
    double y, cb, cr;
    co_film_cell(s, col, row, yuv);
    y = yuv[0] / 1023.0;
    cb = (yuv[1] - 512) / 1023.0;
    cr = (yuv[2] - 512) / 1023.0;
    rgb[0] = y + 1.4746 * cr;
    rgb[1] = y - 0.2627 * 1.4746 / 0.6780 * cr - 0.0593 * 1.8814 / 0.6780 * cb;
    rgb[2] = y + 1.8814 * cb;
}

/* What is on the target against the reference: at most `tolerance` / 255 apart, or as much of a value above 1. */
static void co_film_check(SfFx *f, const CoFilm *s, bool half, const CoScreen *screen, double peak, double tolerance, const char *what)
{
    int col, row, k, bad = 0;
    double worst = 0.0;
    LnvColorPrimaries pri = s->frame.primaries;
    LnvColorTransfer trc = s->frame.color_space.transfer;
    double a = s->tint.a / 255.0 * s->opacity;
    double tint[3];
    tint[0] = s->tint.r / 255.0 * a;
    tint[1] = s->tint.g / 255.0 * a;
    tint[2] = s->tint.b / 255.0 * a;
    if (pri == LNV_COLOR_PRIMARIES_UNKNOWN) pri = trc >= LNV_COLOR_TRANSFER_PQ ? LNV_COLOR_PRIMARIES_BT2020 : LNV_COLOR_PRIMARIES_BT709;
    for (row = 0; row < CO_ROWS; ++row) {
        for (col = 0; col < CO_COLS; ++col) {
            double sig[3], want[3];
            const unsigned char *p = f->px + (size_t)(row * CO_CELL + 1) * SF_PITCH + (size_t)(col * CO_CELL + 1) * (half ? 8u : 4u);
            if (s->round_clip && (row == 0 || row == CO_ROWS - 1) && (col == 0 || col == CO_COLS - 1)) continue;
            co_film_signal(s, col, row, sig);
            co_video(sig, trc, pri, peak, screen, want);
            for (k = 0; k < 3; ++k) {
                double got = half ? co_half(p + k * 2) : p[k] / 255.0, d = fabs(got - want[k] * tint[k]) * 255.0;
                double most = fabs(want[k]) > 1.0 ? tolerance * fabs(want[k]) : tolerance;
                if (d <= most) continue;
                if (bad++ < 6) {
                    printf("  %s: colour (%d, %d) component %d: signal %.4f %.4f %.4f, want %.4f, got %.4f\n", what, col, row, k, sig[0],
                           sig[1], sig[2], want[k] * tint[k], got);
                }
                if (!(d <= worst)) worst = d;
            }
        }
    }
    if (bad != 0) lnv_test_failf(__FILE__, __LINE__, "%s: %d components are wrong, by up to %.2f / 255", what, bad, worst);
}

/* The table of RFC-0055 section 9 is what the reference gives, in cd/m2. */
static void test_color_reference(void)
{
    static const double table[4][6] = {
        /* content, screen, then what 100, 203, 400 and 1000 become */
        {1000.0, 203.0, 99.4, 159.0, 193.6, 203.0},
        {4000.0, 203.0, 85.9, 127.9, 163.8, 193.7},
        {1000.0, 406.0, 100.0, 203.0, 352.3, 406.0},
        {1000.0, 600.0, 100.0, 203.0, 400.0, 600.0},
    };
    static const double light[4] = {100.0, 203.0, 400.0, 1000.0};
    double e[3] = {0.75, 0.75, 0.75}, l[3];
    double red[3] = {1.0, 0.0, 0.0}, out[3];
    int i, k;
    for (i = 0; i < 4; ++i) {
        for (k = 0; k < 4; ++k) {
            double got = co_eetf(light[k], table[i][0], table[i][1]);
            if (fabs(got - table[i][2 + k]) > 0.06) {
                lnv_test_failf(__FILE__, __LINE__, "%g of %g on %g: %g, not %g", light[k], table[i][0], table[i][1], got, table[i][2 + k]);
            }
        }
    }
    LNV_CHECK(fabs(co_pq_decode(co_pq_encode(203.0)) - 203.0) < 1e-6);
    LNV_CHECK(fabs(co_pq_encode(100.0) - 0.5081) < 1e-4);       /* BT.2408, table 1 */
    LNV_CHECK(fabs(co_pq_encode(10000.0) - 1.0) < 1e-9);
    co_hlg(e, l);
    LNV_CHECK(fabs(l[0] - 203.0) < 0.6);                        /* the reference white of BT.2408 is 75 % of HLG */
    co_to_srgb(LNV_COLOR_PRIMARIES_BT2020, red, out);
    LNV_CHECK(fabs(out[0] - 1.660491) < 1e-6 && fabs(out[1] + 0.124550) < 1e-6 && fabs(out[2] + 0.018151) < 1e-6);
    co_to_srgb(LNV_COLOR_PRIMARIES_P3_D65, red, out);
    LNV_CHECK(fabs(out[0] - 1.224940) < 1e-6 && fabs(out[1] + 0.042057) < 1e-6 && fabs(out[2] + 0.019638) < 1e-6);
}

/* PQ and HLG on an ordinary target, on one with the curve in the format, and with other whites. */
static void run_color_video(LnvGpuBackend backend)
{
    static CoFilm s;
    static const struct {
        LnvColorTransfer transfer;
        float max_content, mastering;
        double peak;
    } films[] = {
        {LNV_COLOR_TRANSFER_PQ, 0.0f, 0.0f, 1000.0},
        {LNV_COLOR_TRANSFER_PQ, 4000.0f, 1000.0f, 4000.0},      /* the brightest pixel, not what the screen of the studio had */
        {LNV_COLOR_TRANSFER_PQ, 0.0f, 2000.0f, 2000.0},
        {LNV_COLOR_TRANSFER_PQ, 90.0f, 0.0f, 203.0},            /* never less than white */
        {LNV_COLOR_TRANSFER_PQ, -1.0f, 1e9f, 10000.0},
        {LNV_COLOR_TRANSFER_HLG, 400.0f, 400.0f, 1000.0},       /* it is defined with 1000 */
    };
    SfFx f;
    CoScreen screen = {203.0, 1.0, false};
    size_t i;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    co_film_fill(&s);
    co_film_upload(&f, &s);
    for (i = 0u; i < CO_COUNT(films); ++i) {
        char what[64];
        snprintf(what, sizeof(what), "film %u", (unsigned)i);
        s.frame.color_space.transfer = films[i].transfer;
        s.frame.hdr.max_content_nits = films[i].max_content;
        s.frame.hdr.mastering_max_nits = films[i].mastering;
        LNV_CHECK_OK(co_render(&f, LNV_GPU_ENCODING_FROM_FORMAT, 0.0f, 0.0f, lnv_color8(0, 0, 0, 255), co_film_draw, &s));
        co_film_check(&f, &s, false, &screen, films[i].peak, 1.6, what);
    }
    /* A brighter white, on which less has to give way. Headroom is only for extended targets. */
    s.frame.color_space.transfer = LNV_COLOR_TRANSFER_PQ;
    memset(&s.frame.hdr, 0, sizeof(s.frame.hdr));
    screen.white = 600.0;
    LNV_CHECK_OK(co_render(&f, LNV_GPU_ENCODING_FROM_FORMAT, 600.0f, 4.0f, lnv_color8(0, 0, 0, 255), co_film_draw, &s));
    co_film_check(&f, &s, false, &screen, 1000.0, 1.6, "white 600");
    /* What a program says that was built before there were primaries, and one that measures nonsense. */
    screen.white = 203.0;
    s.frame.size = (uint32_t)LNV_SIZE_THROUGH(LnvGpuYuvFrame, src_height);
    s.frame.hdr.max_content_nits = 4000.0f;
    LNV_CHECK_OK(co_render(&f, LNV_GPU_ENCODING_FROM_FORMAT, NAN, NAN, lnv_color8(0, 0, 0, 255), co_film_draw, &s));
    co_film_check(&f, &s, false, &screen, 1000.0, 1.6, "small frame");
    s.frame.size = (uint32_t)sizeof(s.frame);
    /* The tint, the opacity and the number of a clip travel another way than those of ordinary video. */
    s.tint = lnv_color8(255, 128, 3, 200);
    s.opacity = 0.7f;
    s.round_clip = true;
    LNV_CHECK_OK(co_render(&f, LNV_GPU_ENCODING_FROM_FORMAT, 0.0f, 0.0f, lnv_color8(0, 0, 0, 255), co_film_draw, &s));
    co_film_check(&f, &s, false, &screen, 4000.0, 1.6, "tint");
    s.frame.primaries = LNV_COLOR_PRIMARIES_P3_D65 + 1u;
    LNV_CHECK_EQ_INT(co_render(&f, LNV_GPU_ENCODING_FROM_FORMAT, 0.0f, 0.0f, lnv_color8(0, 0, 0, 255), co_film_draw, &s),
                     LNV_ERR_INVALID_ARGUMENT);
    f.warnings = 0;   /* that */
    co_film_free(&f, &s);
    sf_destroy(&f);
}

/* An extended target keeps what sRGB does not have, up to its headroom; ordinary video looks the same on all targets. */
static void run_color_video_wide(LnvGpuBackend backend)
{
    static CoFilm s;
    static const float headrooms[] = {1.0f, 2.0f, 5.0f};
    SfFx f;
    CoScreen screen = {203.0, 1.0, true};
    size_t i;
    int k;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA16_FLOAT)) return;
    co_film_fill(&s);
    co_film_upload(&f, &s);
    for (i = 0u; i < CO_COUNT(headrooms); ++i) {
        for (k = 0; k < 2; ++k) {
            char what[64];
            snprintf(what, sizeof(what), "%s, headroom %g", k == 0 ? "PQ" : "HLG", (double)headrooms[i]);
            s.frame.color_space.transfer = k == 0 ? LNV_COLOR_TRANSFER_PQ : LNV_COLOR_TRANSFER_HLG;
            screen.headroom = headrooms[i];
            LNV_CHECK_OK(co_render(&f, LNV_GPU_ENCODING_EXTENDED_SRGB, 203.0f, headrooms[i], lnv_color8(0, 0, 0, 255), co_film_draw, &s));
            co_film_check(&f, &s, true, &screen, 1000.0, 1.0, what);
#if defined(LNV_TEST_RENDER2D_INTERNAL)
            LNV_CHECK(fabsf(lnv_r2d_take_light_(f.r2d) - 1000.0f / 203.0f) < 0.01f);
#endif
        }
    }
    s.frame.color_space.transfer = LNV_COLOR_TRANSFER_SDR_SRGB;
    for (k = 0; k <= (int)LNV_COLOR_PRIMARIES_P3_D65; ++k) {
        char what[64];
        snprintf(what, sizeof(what), "SDR, primaries %d", k);
        s.frame.primaries = (LnvColorPrimaries)k;
        LNV_CHECK_OK(co_render(&f, LNV_GPU_ENCODING_EXTENDED_SRGB, 203.0f, 2.0f, lnv_color8(0, 0, 0, 255), co_film_draw, &s));
        co_film_check(&f, &s, true, &screen, 0.0, 0.6, what);
    }
    co_film_free(&f, &s);
    sf_destroy(&f);
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    co_film_upload(&f, &s);
    s.frame.color_space.transfer = LNV_COLOR_TRANSFER_UNKNOWN;
    screen.extended = false;
    for (k = 0; k <= (int)LNV_COLOR_PRIMARIES_P3_D65; ++k) {
        s.frame.primaries = (LnvColorPrimaries)k;
        LNV_CHECK_OK(co_render(&f, LNV_GPU_ENCODING_FROM_FORMAT, 0.0f, 0.0f, lnv_color8(0, 0, 0, 255), co_film_draw, &s));
        co_film_check(&f, &s, false, &screen, 0.0, 1.0, "SDR on 8 bits");
    }
    co_film_free(&f, &s);
    sf_destroy(&f);
}

/* ---- Wide colours (sections 4 and 5) ----------------------------------------------------------- */

typedef struct CoPixel {
    double c[4];
} CoPixel;

static CoPixel co_at(const SfFx *f, int x, int y)
{
    CoPixel p;
    int i;
    for (i = 0; i < 4; ++i) p.c[i] = co_half(f->px + (size_t)y * SF_PITCH + (size_t)x * 8u + (size_t)i * 2u);
    return p;
}

/* What an extended target holds for `w`: with the curve of sRGB, premultiplied; too bright a colour is scaled down, all of it. */
static CoPixel co_stored(LnvColor w, double headroom)
{
    static const double to_p3[3][3] = {{0.8224619688, 0.1775380312, 0.0}, {0.0331941989, 0.9668058011, 0.0}, {0.0170826307, 0.0723974407, 0.9105199286}};
    double in[3], light = 0.0, k = 1.0;
    CoPixel p;
    int i;
    in[0] = w.r;
    in[1] = w.g;
    in[2] = w.b;
    for (i = 0; i < 3; ++i) {
        double v = to_p3[i][0] * in[0] + to_p3[i][1] * in[1] + to_p3[i][2] * in[2];
        if (v > light) light = v;
    }
    if (light > headroom) k = headroom / light;
    for (i = 0; i < 3; ++i) p.c[i] = co_encode(in[i] * k) * w.a;
    p.c[3] = w.a;
    return p;
}

static CoPixel co_mix(CoPixel a, CoPixel b, double t)
{
    int i;
    for (i = 0; i < 4; ++i) a.c[i] += (b.c[i] - a.c[i]) * t;
    return a;
}

/* `p` over opaque black. */
static void co_expect(const SfFx *f, int x, int y, CoPixel p, double tolerance, const char *what)
{
    CoPixel got = co_at(f, x, y);
    if (!(fabs(got.c[0] - p.c[0]) <= tolerance && fabs(got.c[1] - p.c[1]) <= tolerance && fabs(got.c[2] - p.c[2]) <= tolerance)) {
        lnv_test_failf(__FILE__, __LINE__, "%s at %d, %d: %.4f %.4f %.4f, not %.4f %.4f %.4f", what, x, y, got.c[0], got.c[1], got.c[2],
                       p.c[0], p.c[1], p.c[2]);
    }
}

typedef struct CoPaints {
    LnvColor red, glare, dim;      /* the red of Display P3; three times white, half transparent; an ordinary colour */
    LnvWideStop three[3], two[2];
    bool plain;                    /* with what lnv_color_fit_srgb8 makes of them */
} CoPaints;

static LnvPaint co_paint(const CoPaints *s, LnvColor w)
{
    return s->plain ? lnv_paint_solid(lnv_color_fit_srgb8(w)) : lnv_paint_wide(w);
}

static LnvPaint co_gradient(const CoPaints *s, LnvPaintKind kind, LnvVec2 p0, LnvVec2 p1, const LnvWideStop *stops, uint32_t count,
                            LnvGradientStop *plain)
{
    LnvPaint p = lnv_paint_solid(lnv_color8(255, 255, 255, 255));
    uint32_t i;
    p.kind = kind;
    p.p0 = p0;
    p.p1 = p1;
    p.radius = 20.0f;
    if (!s->plain) return lnv_paint_wide_stops(p, stops, count);
    for (i = 0u; i < count; ++i) {
        plain[i].offset = stops[i].stop.offset;
        plain[i].color = lnv_color_fit_srgb8(stops[i].color);
    }
    p.stops = plain;
    p.stop_count = count;
    return p;
}

static void co_paints_init(CoPaints *s)
{
    memset(s, 0, sizeof(*s));
    s->red = lnv_color_p3(1.0f, 0.0f, 0.0f, 1.0f);
    s->glare.r = s->glare.g = 3.0f;
    s->glare.b = 1.5f;
    s->glare.a = 0.5f;
    s->dim.g = 0.25f;
    s->dim.b = 0.5f;
    s->dim.a = 1.0f;
    s->three[0] = lnv_wide_stop(0.0f, s->red);
    s->three[1] = lnv_wide_stop(0.25f, lnv_color_light(s->dim, 5.0f));
    s->three[2] = lnv_wide_stop(1.0f, s->dim);
    s->two[0] = lnv_wide_stop(0.0f, s->dim);
    s->two[1] = lnv_wide_stop(1.0f, s->red);
}

static void co_draw_paints(LnvCanvas *c, void *user)
{
    const CoPaints *s = (const CoPaints *)user;
    LnvGradientStop plain[3][3];
    LnvPaint red = co_paint(s, s->red), glare = co_paint(s, s->glare), g;
    LnvCanvasPaint cp;
    LnvCanvasShape shape;
    LnvStroke line;
    memset(&line, 0, sizeof(line));
    line.width = 6.0f;
    lnv_canvas_fill_rect(c, lnv_rect(0.0f, 0.0f, 20.0f, 20.0f), &red);
    lnv_canvas_fill_rounded_rect(c, lnv_rect(20.0f, 0.0f, 20.0f, 20.0f), lnv_corner_radii(4.0f), &glare);
    lnv_canvas_stroke_line(c, lnv_vec2(44.0f, 10.0f), lnv_vec2(76.0f, 10.0f), &line, &red);
    lnv_canvas_fill_ellipse(c, lnv_rect(80.0f, 0.0f, 20.0f, 20.0f), &glare);
    g = co_gradient(s, LNV_PAINT_LINEAR_GRADIENT, lnv_vec2(0.0f, 0.0f), lnv_vec2(160.0f, 0.0f), s->three, 3u, plain[0]);
    lnv_canvas_fill_rect(c, lnv_rect(0.0f, 24.0f, 160.0f, 20.0f), &g);
    g = co_gradient(s, LNV_PAINT_LINEAR_GRADIENT, lnv_vec2(0.0f, 0.0f), lnv_vec2(160.0f, 0.0f), s->two, 2u, plain[1]);
    lnv_canvas_push_opacity(c, 0.5f);
    lnv_canvas_fill_rect(c, lnv_rect(0.0f, 48.0f, 160.0f, 20.0f), &g);
    lnv_canvas_pop(c);
    g = co_gradient(s, LNV_PAINT_RADIAL_GRADIENT, lnv_vec2(24.0f, 96.0f), lnv_vec2(24.0f, 96.0f), s->three, 3u, plain[2]);
    lnv_canvas_fill_rect(c, lnv_rect(4.0f, 76.0f, 40.0f, 40.0f), &g);
    g.kind = (g.kind & ~3u) | LNV_PAINT_DIAMOND_GRADIENT;
    g.p0 = lnv_vec2(74.0f, 96.0f);
    cp = lnv_canvas_paint_from(g);
    shape = lnv_canvas_shape_rect(lnv_rect(54.0f, 76.0f, 40.0f, 40.0f));
    lnv_canvas_fill_shape(c, &shape, &cp);
}

static void co_check_paints(const SfFx *f, const CoPaints *s, double headroom)
{
    CoPixel three[3], two[2], half;
    int x, i;
    for (i = 0; i < 3; ++i) three[i] = co_stored(s->three[i].color, headroom);
    for (i = 0; i < 2; ++i) two[i] = co_stored(s->two[i].color, headroom);
    co_expect(f, 10, 10, co_stored(s->red, headroom), 1e-3, "a rectangle");
    co_expect(f, 30, 10, co_stored(s->glare, headroom), 1e-3, "a rounded rectangle");
    co_expect(f, 60, 10, co_stored(s->red, headroom), 1e-3, "a line");
    co_expect(f, 90, 10, co_stored(s->glare, headroom), 1e-3, "an ellipse");
    for (x = 3; x < 160; x += 11) {
        double t = (x + 0.5) / 160.0;
        co_expect(f, x, 34, t < 0.25 ? co_mix(three[0], three[1], t / 0.25) : co_mix(three[1], three[2], (t - 0.25) / 0.75), 0.012,
                  "a gradient of three colours");
        half = co_mix(two[0], two[1], t);
        for (i = 0; i < 4; ++i) half.c[i] *= 0.5;
        co_expect(f, x, 58, half, 0.004, "a gradient of two");
    }
    for (x = 26; x < 42; x += 5) {
        double t = (x + 0.5 - 24.0) / 20.0;   /* on the lines through the centre both are |x| / 20; half a pixel beside them, nearly */
        CoPixel p = t < 0.25 ? co_mix(three[0], three[1], t / 0.25) : co_mix(three[1], three[2], (t - 0.25) / 0.75);
        co_expect(f, x, 96, p, 0.05, "a radial gradient");
        t = (x + 0.5 - 24.0 + 0.5) / 20.0;
        p = t < 0.25 ? co_mix(three[0], three[1], t / 0.25) : co_mix(three[1], three[2], (t - 0.25) / 0.75);
        co_expect(f, x + 50, 96, p, 0.05, "a diamond gradient");
    }
}

#if defined(LNV_TEST_RENDER2D_INTERNAL)
static void co_draw_one_gradient(LnvCanvas *c, void *user)
{
    const CoPaints *s = (const CoPaints *)user;
    const LnvPaint g = co_gradient(s, LNV_PAINT_LINEAR_GRADIENT, lnv_vec2(0.0f, 0.0f), lnv_vec2(160.0f, 0.0f), s->three, 3u, NULL);
    lnv_canvas_fill_rect(c, lnv_rect(0.0f, 24.0f, 160.0f, 20.0f), &g);
}

static void co_draw_ordinary(LnvCanvas *c, void *user)
{
    LnvPaint p = lnv_paint_solid(lnv_color8(255, 255, 255, 255));
    LNV_UNUSED(user);
    lnv_canvas_fill_rect(c, lnv_rect(0.0f, 0.0f, 20.0f, 20.0f), &p);
}
#endif

static void co_draw_wrong(LnvCanvas *c, void *user)
{
    LnvCanvasPaint p = lnv_canvas_paint_from(lnv_paint_wide(lnv_color_p3(1.0f, 0.0f, 0.0f, 1.0f)));
    LnvCanvasShape shape = lnv_canvas_shape_rect(lnv_rect(0.0f, 0.0f, 20.0f, 20.0f));
    p.paint.kind = *(const LnvPaintKind *)user;
    lnv_canvas_fill_shape(c, &shape, &p);
}

static void run_color_paint(LnvGpuBackend backend)
{
    static const float headrooms[] = {4.0f, 8.0f, 1.0f, 4.0f};   /* the table of gradients has to notice */
    static const LnvPaintKind wrong[] = {LNV_PAINT_PATTERN | LNV_PAINT_WIDE, 0x200u, LNV_PAINT_WIDE | 7u};
    const LnvColor8 black = lnv_color8(0, 0, 0, 255);
    CoPaints s;
    SfFx f;
    size_t i;
    co_paints_init(&s);
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA16_FLOAT)) return;
    for (i = 0u; i < CO_COUNT(headrooms); ++i) {
        LNV_CHECK_OK(co_render(&f, LNV_GPU_ENCODING_EXTENDED_SRGB, 0.0f, headrooms[i], black, co_draw_paints, &s));
        co_check_paints(&f, &s, headrooms[i]);
#if defined(LNV_TEST_RENDER2D_INTERNAL)
        {
            const float light = lnv_r2d_take_light_(f.r2d);   /* what was asked for, not what the headroom left; from the table, too */
            if (fabsf(light - 3.0f) > 1e-3f) lnv_test_failf(__FILE__, __LINE__, "headroom %g: light %g, not 3", (double)headrooms[i], (double)light);
            LNV_CHECK(lnv_r2d_take_light_(f.r2d) == 0.0f);
        }
#endif
    }
#if defined(LNV_TEST_RENDER2D_INTERNAL)
    for (i = 0u; i < 3u; ++i) {   /* of a table that is there already, too */
        LNV_CHECK_OK(co_render(&f, LNV_GPU_ENCODING_EXTENDED_SRGB, 0.0f, 4.0f, black, co_draw_one_gradient, &s));
        LNV_CHECK(fabsf(lnv_r2d_take_light_(f.r2d) - 2.3668f) < 0.01f);   /* 5 times (0, 0.25, 0.5), in Display P3 */
    }
    LNV_CHECK_OK(co_render(&f, LNV_GPU_ENCODING_EXTENDED_SRGB, 0.0f, 4.0f, black, co_draw_ordinary, NULL));
    LNV_CHECK(lnv_r2d_take_light_(f.r2d) <= 1.0f);
#endif
    for (i = 0u; i < CO_COUNT(wrong); ++i) {
        LnvPaintKind kind = wrong[i];
        LNV_CHECK(co_render(&f, LNV_GPU_ENCODING_EXTENDED_SRGB, 0.0f, 4.0f, black, co_draw_wrong, &kind) == LNV_ERR_INVALID_ARGUMENT);
    }
    s.red.r = NAN;             /* counts as 0 */
    s.glare.a = NAN;           /* not to be seen */
    LNV_CHECK_OK(co_render(&f, LNV_GPU_ENCODING_EXTENDED_SRGB, 0.0f, 4.0f, black, co_draw_paints, &s));
    {
        const CoPixel red = co_at(&f, 10, 10), glare = co_at(&f, 30, 10);
        LNV_CHECK(red.c[0] == 0.0 && glare.c[0] == 0.0 && glare.c[3] == 1.0);
    }
    sf_destroy(&f);
    /* A target that cannot show them: what lnv_color_fit_srgb8 of them looks like, to the bit. */
    co_paints_init(&s);
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    {
        unsigned char *want = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
        LNV_REQUIRE(want != NULL);
        s.plain = true;
        LNV_CHECK_OK(sf_render(&f, 1.0f, black, co_draw_paints, &s));
        sf_read(&f);
        memcpy(want, f.px, (size_t)SF_PITCH * SF_H);
        LNV_CHECK(want[10u * SF_PITCH + 40u] == 255u && want[10u * SF_PITCH + 41u] == 11u);
        s.plain = false;
        LNV_CHECK_OK(sf_render(&f, 1.0f, black, co_draw_paints, &s));
        sf_read(&f);
        LNV_CHECK(memcmp(want, f.px, (size_t)SF_PITCH * SF_H) == 0);
        free(want);
    }
    sf_destroy(&f);
}

/* ---- Filters and blend modes (section 6) ------------------------------------------------------- */

/* Four patches that sRGB does not have, and an ordinary one. A filter lies on them, or a layer of one colour with a blend mode. */
#define CO_PATCHES 5

typedef struct CoSteps {
    LnvColor patch[CO_PATCHES];
    const LnvFilterOp *filter;
    LnvCanvasBlend blend;
    const LnvColor8 *over;         /* of the layer with `blend`; NULL: none */
    bool beside;                   /* the layer has something in it, but not where the patches are */
} CoSteps;

static void co_draw_steps(LnvCanvas *c, void *user)
{
    const CoSteps *s = (const CoSteps *)user;
    LnvCanvasLayer l = lnv_canvas_layer_default();
    int i;
    l.bounds = lnv_rect(0.0f, 0.0f, 160.0f, 40.0f);
    if (s->filter != NULL) {
        l.filters = s->filter;
        l.filter_count = 1u;
        lnv_canvas_push_layer(c, &l);
    }
    for (i = 0; i < CO_PATCHES; ++i) {
        const LnvPaint p = lnv_paint_wide(s->patch[i]);
        lnv_canvas_fill_rect(c, lnv_rect(32.0f * (float)i, 0.0f, 32.0f, 32.0f), &p);
    }
    if (s->filter != NULL) lnv_canvas_pop(c);
    if (s->over != NULL) {
        const LnvPaint p = lnv_paint_solid(*s->over);
        l = lnv_canvas_layer_default();
        l.bounds = lnv_rect(0.0f, 0.0f, 160.0f, 40.0f);
        l.blend = s->blend;
        lnv_canvas_push_blend_layer(c, &l);
        lnv_canvas_fill_rect(c, lnv_rect(0.0f, s->beside ? 34.0f : 0.0f, 160.0f, s->beside ? 6.0f : 32.0f), &p);
        lnv_canvas_pop(c);
    }
}

typedef enum CoWant { CO_SAME, CO_BLACK, CO_GREY, CO_FINITE } CoWant;

static void co_check_steps(SfFx *f, const CoSteps *s, CoWant want, double tolerance, const char *what)
{
    CoSteps steps = *s;
    int i, k;
    LNV_CHECK_OK(co_render(f, LNV_GPU_ENCODING_EXTENDED_SRGB, 0.0f, 8.0f, lnv_color8(0, 0, 0, 255), co_draw_steps, &steps));
    for (i = 0; i < CO_PATCHES; ++i) {
        const CoPixel in = co_stored(s->patch[i], 8.0), got = co_at(f, 32 * i + 16, 16);
        bool good = true;
        for (k = 0; k < 3; ++k) {
            const double w = want == CO_BLACK ? 0.0 : want == CO_GREY ? got.c[0] : in.c[k];
            if (!(fabs(got.c[k]) < 100.0)) good = false;   /* and not NaN */
            if (want != CO_FINITE && !(fabs(got.c[k] - w) <= tolerance)) good = false;
        }
        if (!good) {
            lnv_test_failf(__FILE__, __LINE__, "%s, patch %d: %.4f %.4f %.4f became %.4f %.4f %.4f", what, i, in.c[0], in.c[1], in.c[2],
                           got.c[0], got.c[1], got.c[2]);
        }
    }
}

static void co_draw_added(LnvCanvas *c, void *user)
{
    LnvCanvasLayer l = lnv_canvas_layer_default();
    LnvPaint grey = lnv_paint_solid(lnv_color8(102, 102, 102, 255)), light = lnv_paint_solid(lnv_color8(204, 51, 0, 255));
    LnvFilterOp still = lnv_filter_saturate(1.0f);
    int i;
    LNV_UNUSED(user);
    lnv_canvas_fill_rect(c, lnv_rect(0.0f, 0.0f, 160.0f, 120.0f), &grey);
    l.bounds = lnv_rect(0.0f, 0.0f, 160.0f, 120.0f);
    for (i = 0; i < 2; ++i) {   /* a plain group, and one with a filter */
        if (i == 1) {
            l.filters = &still;
            l.filter_count = 1u;
        }
        lnv_canvas_push_layer(c, &l);
        lnv_canvas_push_blend(c, LNV_CANVAS_BLEND_ADD);
        lnv_canvas_fill_rect(c, lnv_rect(20.0f + 60.0f * (float)i, 20.0f, 40.0f, 40.0f), &light);
        lnv_canvas_fill_rect(c, lnv_rect(20.0f + 60.0f * (float)i, 20.0f, 40.0f, 40.0f), &light);
        lnv_canvas_pop(c);
        lnv_canvas_pop(c);
    }
}

static void run_color_filters(LnvGpuBackend backend)
{
    if (!sf_has_filters()) return;
    static const float identity[20] = {1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0};
    static const float middle[9] = {0, 0, 0, 0, 1, 0, 0, 0, 0};
    static const struct {
        LnvCanvasBlend blend;
        bool white;                /* the colour that such a layer has to have to change nothing; else black */
    } neutral[] = {
        {LNV_CANVAS_BLEND_MULTIPLY, true}, {LNV_CANVAS_BLEND_DARKEN, true}, {LNV_CANVAS_BLEND_COLOR_BURN, true},
        {LNV_CANVAS_BLEND_DIVIDE, true}, {LNV_CANVAS_BLEND_LINEAR_BURN, true}, {LNV_CANVAS_BLEND_SCREEN, false},
        {LNV_CANVAS_BLEND_LIGHTEN, false}, {LNV_CANVAS_BLEND_COLOR_DODGE, false}, {LNV_CANVAS_BLEND_DIFFERENCE, false},
        {LNV_CANVAS_BLEND_EXCLUSION, false}, {LNV_CANVAS_BLEND_SUBTRACT, false}, {LNV_CANVAS_BLEND_ADD, false},
    };
    const LnvColor8 black = lnv_color8(0, 0, 0, 255), white = lnv_color8(255, 255, 255, 255), blue = lnv_color8(40, 90, 220, 200);
    unsigned char curve[256 * 4], ramp[256 * 4], cube[16 * 16 * 16 * 4];
    LnvGpuTexture tex[3];
    LnvFilterOp op;
    CoSteps s;
    SfFx f;
    uint32_t i;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA16_FLOAT)) return;
    memset(&s, 0, sizeof(s));
    s.patch[0] = lnv_color_p3(1.0f, 0.0f, 0.0f, 1.0f);
    s.patch[1] = lnv_color_p3(0.0f, 1.0f, 0.0f, 1.0f);
    s.patch[2] = lnv_color_light(lnv_color_p3(1.0f, 1.0f, 1.0f, 1.0f), 4.0f);
    s.patch[3] = lnv_color_light(lnv_color_p3(1.0f, 0.4f, 0.1f, 1.0f), 3.0f);
    s.patch[4].g = 0.2f;
    s.patch[4].b = 0.6f;
    s.patch[4].a = 1.0f;
    for (i = 0u; i < 256u; ++i) {
        memset(curve + i * 4u, (int)i, 4u);
        memset(ramp + i * 4u, (int)i, 3u);
        ramp[i * 4u + 3u] = 255u;
    }
    for (i = 0u; i < 4096u; ++i) {   /* N * N x N: red fastest, then blue in the same row */
        const uint32_t x = i % 256u, y = i / 256u;
        cube[i * 4u] = (unsigned char)(x % 16u * 17u);
        cube[i * 4u + 1u] = (unsigned char)(y * 17u);
        cube[i * 4u + 2u] = (unsigned char)(x / 16u * 17u);
        cube[i * 4u + 3u] = 255u;
    }
    tex[0] = co_texture(&f, LNV_GPU_FORMAT_RGBA8_UNORM, 256u, 1u, curve, 1024u);
    tex[1] = co_texture(&f, LNV_GPU_FORMAT_RGBA8_UNORM, 256u, 1u, ramp, 1024u);
    tex[2] = co_texture(&f, LNV_GPU_FORMAT_RGBA8_UNORM, 256u, 16u, cube, 1024u);

    /* What changes nothing changes nothing here, too. */
    s.filter = &op;
    op = lnv_filter_color_matrix(identity);
    co_check_steps(&f, &s, CO_SAME, 2e-3, "a matrix that changes nothing");
    op = lnv_filter_color_lut(tex[0], LNV_FILTER_LUT_CURVES);
    co_check_steps(&f, &s, CO_SAME, 0.02, "curves that change nothing");
    op = lnv_filter_color_lut(tex[2], LNV_FILTER_LUT_CUBE);
    co_check_steps(&f, &s, CO_SAME, 0.02, "a cube that changes nothing");
    op = lnv_effect_hsl(0.0f, 0.0f, 0.0f);
    co_check_steps(&f, &s, CO_SAME, 0.01, "hue, saturation and lightness by 0");
    op = lnv_effect_convolve(middle, 1.0f, 0.0f);
    co_check_steps(&f, &s, CO_SAME, 2e-3, "a kernel that changes nothing");
    /* No colour is left where there should be none. */
    op = lnv_filter_color_lut(tex[1], LNV_FILTER_LUT_GRADIENT);
    co_check_steps(&f, &s, CO_GREY, 2e-3, "a black and white table");
    op = lnv_effect_hsl(0.0f, -1.0f, 0.0f);
    co_check_steps(&f, &s, CO_GREY, 2e-3, "no saturation");
    op = lnv_effect_hsl(0.0f, 0.0f, -1.0f);
    co_check_steps(&f, &s, CO_BLACK, 2e-3, "no lightness");
    s.filter = NULL;

    for (i = 0u; i < CO_COUNT(neutral); ++i) {
        char what[48];
        snprintf(what, sizeof(what), "mode %u with its neutral colour", (unsigned)neutral[i].blend);
        s.blend = neutral[i].blend;
        s.over = neutral[i].white ? &white : &black;
        co_check_steps(&f, &s, CO_SAME, 2e-3, what);
    }
    s.blend = LNV_CANVAS_BLEND_MULTIPLY;
    s.over = &black;
    co_check_steps(&f, &s, CO_BLACK, 1e-3, "black multiplied with");
    s.blend = LNV_CANVAS_BLEND_SATURATION;
    co_check_steps(&f, &s, CO_GREY, 2e-3, "the saturation of black");
    for (i = 0u; i <= LNV_CANVAS_BLEND_LIGHTER_COLOR; ++i) {
        char what[48];
        s.blend = (LnvCanvasBlend)i;
        s.over = &blue;
        s.beside = true;
        snprintf(what, sizeof(what), "beside a layer with mode %u", (unsigned)i);
        co_check_steps(&f, &s, CO_SAME, 1e-3, what);
        s.beside = false;
        snprintf(what, sizeof(what), "mode %u", (unsigned)i);
        co_check_steps(&f, &s, CO_FINITE, 0.0, what);
    }

    /* In half floats two opaque things that are added have an alpha of 2. The layer must not take that from what is behind it. */
    LNV_CHECK_OK(co_render(&f, LNV_GPU_ENCODING_EXTENDED_SRGB, 0.0f, 4.0f, black, co_draw_added, NULL));
    for (i = 0u; i < 2u; ++i) {
        const CoPixel got = co_at(&f, 40 + 60 * (int)i, 40);
        CoPixel sum;
        sum.c[0] = 1.6;
        sum.c[1] = 0.4;
        sum.c[2] = 0.0;
        sum.c[3] = 1.0;
        co_expect(&f, 40 + 60 * (int)i, 40, sum, 2e-3, i == 0u ? "a layer of added light" : "added light with a filter");
        LNV_CHECK(fabs(got.c[3] - 1.0) < 1e-3);
    }
    for (i = 0u; i < 3u; ++i) lnv_gpu_texture_destroy(f.dev, tex[i]);
    sf_destroy(&f);
}

/* ---- From half floats to the screen (section 7) ------------------------------------------------ */

static uint16_t co_to_half(double v)
{
    const uint16_t sign = v < 0.0 ? 0x8000u : 0u;
    int e;
    double m;
    if (isnan(v)) return 0x7E00u;
    v = fabs(v);
    if (v >= 65520.0) return (uint16_t)(sign | 0x7C00u);
    m = frexp(v, &e);                      /* 0.5 .. 1 */
    if (v == 0.0 || e < -13) return (uint16_t)(sign | (uint16_t)floor(ldexp(v, 24) + 0.5));
    return (uint16_t)(sign + (((uint32_t)(e + 14)) << 10) + (uint32_t)floor((m * 2.0 - 1.0) * 1024.0 + 0.5));
}

/* One pixel, by the words of the RFC. */
static CoPixel co_output(CoPixel p, LnvGpuColorSpace space, double white, double headroom)
{
    CoMat to_xyz = co_to_xyz(CO_SRGB), to_2020, from_2020, to_p3;
    const double a = isnan(p.c[3]) ? 0.0 : co_sat(p.c[3]);
    double light[3], out[3], k = 0.0;
    CoMat wide = co_to_xyz(CO_BT2020), p3 = co_to_xyz(CO_P3), inv;
    int i, j;
    inv = co_inverse(&wide);
    to_2020 = co_mul(&inv, &to_xyz);
    from_2020 = co_inverse(&to_2020);
    inv = co_inverse(&p3);
    to_p3 = co_mul(&inv, &to_xyz);
    for (i = 0; i < 3; ++i) {
        if (isnan(p.c[i])) p.c[i] = 0.0;
        if (p.c[i] > k) k = p.c[i];
    }
    k /= 1.1 * co_encode(headroom);        /* light on a transparent place: not divided by its alpha */
    if (k < a) k = a;
    if (k > 1.0) k = 1.0;
    for (i = 0; i < 3; ++i) light[i] = k > 0.0 ? co_decode(p.c[i] / k) : 0.0;
    if (space == LNV_GPU_COLOR_SPACE_SCRGB_LINEAR) {
        for (i = 0; i < 3; ++i) {
            out[i] = 0.0;
            for (j = 0; j < 3; ++j) out[i] += to_2020.m[i][j] * light[j];
            if (out[i] > headroom) out[i] = headroom;
        }
        for (i = 0; i < 3; ++i) {
            p.c[i] = 0.0;
            for (j = 0; j < 3; ++j) p.c[i] += from_2020.m[i][j] * out[j];
            p.c[i] *= k * white;
        }
    } else {
        for (i = 0; i < 3; ++i) {
            out[i] = light[i];
            if (space == LNV_GPU_COLOR_SPACE_DISPLAY_P3) {
                out[i] = 0.0;
                for (j = 0; j < 3; ++j) out[i] += to_p3.m[i][j] * light[j];
            }
            p.c[i] = co_sat(co_encode(co_sat(out[i])) * k);
        }
    }
    p.c[3] = a;
    return p;
}

static LnvResult co_output_run(SfFx *f, const LnvRender2DOutputDesc *desc, bool own)
{
    LnvGpuCommandBuffer *cmd = NULL;
    LnvResult r;
    LNV_CHECK_OK(lnv_gpu_begin_frame(f->dev, NULL));
    if (own) LNV_CHECK_OK(lnv_gpu_acquire_command_buffer(f->dev, &cmd));
    r = lnv_render2d_output(f->r2d, cmd, desc);
    if (own) LNV_CHECK_OK(lnv_gpu_submit(f->dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f->dev));
    return r;
}

static void run_color_output(LnvGpuBackend backend)
{
    static const struct {
        LnvGpuColorSpace space;
        float white, headroom;
        double tolerance;          /* of eight bits: of 1/255; the dither moves by up to 0.45 */
    } cases[] = {
        {LNV_GPU_COLOR_SPACE_SCRGB_LINEAR, 1.0f, 1.0f, 0.003}, {LNV_GPU_COLOR_SPACE_SCRGB_LINEAR, 3.0f, 1.5f, 0.003},
        {LNV_GPU_COLOR_SPACE_SCRGB_LINEAR, 2.5f, 8.0f, 0.003}, {LNV_GPU_COLOR_SPACE_DISPLAY_P3, 1.0f, 1.0f, 1.05},
        {LNV_GPU_COLOR_SPACE_SRGB, 1.0f, 1.0f, 0.6},
    };
    static uint16_t half[SF_W * SF_H * 4];
    static CoPixel in[SF_W * SF_H];
    static const double odd[8][4] = {
        {1.0, 1.0, 1.0, 1.0}, {0.0, 0.0, 0.0, 0.0}, {0.6, 0.3, 0.1, 0.0}, {0.9, 0.5, 0.0, 0.2},
        {1.0931, -0.2268, -0.1501, 1.0}, {(double)NAN, 0.5, 0.25, 1.0}, {0.5, 0.25, 0.125, 0.5}, {3.0, 3.0, 3.0, 1.0},
    };
    uint32_t seed = 11u, i;
    size_t n;
    for (i = 0u; i < SF_W * SF_H; ++i) {
        const double a = co_random(&seed) % 4u == 0u ? co_random(&seed) % 1000u / 1000.0 : 1.0;
        const double top = i % 3u == 0u ? 2.4 : 1.0;
        int k;
        for (k = 0; k < 4; ++k) {
            double v = k == 3 ? a : (co_random(&seed) % 1100u / 1000.0 - 0.1) * top * a;
            if (i < 8u * 40u) v = odd[i % 8u][k];
            half[i * 4u + (uint32_t)k] = co_to_half(v);
            in[i].c[k] = co_half((const unsigned char *)&half[i * 4u + (uint32_t)k]);
        }
    }
    for (n = 0u; n < CO_COUNT(cases); ++n) {
        const bool linear = cases[n].space == LNV_GPU_COLOR_SPACE_SCRGB_LINEAR;
        LnvRender2DOutputDesc d = lnv_render2d_output_desc_default();
        LnvGpuTexture source, other;
        double worst = 0.0;
        uint32_t at = 0u;
        int channel = 0;
        SfFx f;
        if (!sf_init(&f, backend, linear ? LNV_GPU_FORMAT_RGBA16_FLOAT : LNV_GPU_FORMAT_RGBA8_UNORM)) return;
        source = co_texture(&f, LNV_GPU_FORMAT_RGBA16_FLOAT, SF_W, SF_H, half, SF_W * 8u);
        other = co_texture(&f, LNV_GPU_FORMAT_RGBA16_FLOAT, SF_W - 1u, SF_H, half, SF_W * 8u);
        d.source = source;
        d.target = f.rt;
        d.color_space = cases[n].space;
        d.white = cases[n].white;
        d.headroom = cases[n].headroom;
        LNV_CHECK_OK(co_output_run(&f, &d, n % 2u == 0u));
        sf_read(&f);
        for (i = 0u; i < SF_W * SF_H; ++i) {
            const CoPixel want = co_output(in[i], cases[n].space, cases[n].white, linear ? cases[n].headroom : 1.0);
            const unsigned char *p = f.px + (size_t)(i / SF_W) * SF_PITCH;
            int k;
            for (k = 0; k < 4; ++k) {
                const double got = linear ? co_half(p + (size_t)(i % SF_W) * 8u + (size_t)k * 2u) : p[(size_t)(i % SF_W) * 4u + (size_t)k];
                double off = linear ? fabs(got - want.c[k]) / (1.0 + fabs(want.c[k])) : fabs(got - want.c[k] * 255.0);
                if (isnan(got)) off = 1e9;
                if (off > worst) {
                    worst = off;
                    at = i;
                    channel = k;
                }
            }
        }
        if (worst > cases[n].tolerance) {
            const CoPixel want = co_output(in[at], cases[n].space, cases[n].white, linear ? cases[n].headroom : 1.0);
            lnv_test_failf(__FILE__, __LINE__, "case %u: %.4f %.4f %.4f %.4f should be %.4f %.4f %.4f %.4f, component %d is %.4f away",
                           (unsigned)n, in[at].c[0], in[at].c[1], in[at].c[2], in[at].c[3], want.c[0], want.c[1], want.c[2], want.c[3],
                           channel, worst);
        }

        /* A grey between two levels of 8 bits, over which P3 has to go in steps that nobody sees. sRGB comes from 8 bits, mostly, and stays. */
        if (!linear) {
            static uint16_t flat[SF_W * SF_H * 4];
            LnvGpuTexture grey;
            double sum = 0.0;
            int low = 255, high = 0;
            for (i = 0u; i < SF_W * SF_H * 4u; ++i) flat[i] = co_to_half(i % 4u == 3u ? 1.0 : 100.5 / 255.0);
            grey = co_texture(&f, LNV_GPU_FORMAT_RGBA16_FLOAT, SF_W, SF_H, flat, SF_W * 8u);
            d.source = grey;
            LNV_CHECK_OK(co_output_run(&f, &d, false));
            sf_read(&f);
            for (i = 0u; i < 64u; ++i) {
                const int v = f.px[(size_t)(i / 8u) * SF_PITCH + (size_t)(i % 8u) * 4u];
                sum += v / 64.0;
                if (v < low) low = v;
                if (v > high) high = v;
            }
            if (cases[n].space == LNV_GPU_COLOR_SPACE_DISPLAY_P3) LNV_CHECK(low == 100 && high == 101 && fabs(sum - 100.5) < 0.15);
            else LNV_CHECK(low == high);
            lnv_gpu_texture_destroy(f.dev, grey);
            d.source = source;
        }

        /* Mistakes. */
        LNV_CHECK(co_output_run(&f, NULL, false) == LNV_ERR_INVALID_ARGUMENT);
        d.size = 8u;
        LNV_CHECK(co_output_run(&f, &d, false) == LNV_ERR_INVALID_ARGUMENT);
        d.size = (uint32_t)sizeof(d);
        d.color_space = linear ? LNV_GPU_COLOR_SPACE_DISPLAY_P3 : LNV_GPU_COLOR_SPACE_SCRGB_LINEAR;   /* of the other format */
        LNV_CHECK(co_output_run(&f, &d, false) == LNV_ERR_INVALID_ARGUMENT);
        d.color_space = 3u;
        LNV_CHECK(co_output_run(&f, &d, false) == LNV_ERR_INVALID_ARGUMENT);
        d.color_space = cases[n].space;
        d.source = other;          /* a column less */
        LNV_CHECK(co_output_run(&f, &d, false) == LNV_ERR_INVALID_ARGUMENT);
        d.source = f.rt;
        LNV_CHECK(co_output_run(&f, &d, false) == LNV_ERR_INVALID_ARGUMENT);
        d.source = source;
        d.target = source;
        LNV_CHECK(co_output_run(&f, &d, false) == LNV_ERR_INVALID_ARGUMENT);
        lnv_gpu_texture_destroy(f.dev, other);
        lnv_gpu_texture_destroy(f.dev, source);
        d.source = other;
        d.target = f.rt;
        LNV_CHECK(co_output_run(&f, &d, false) == LNV_ERR_STALE_HANDLE);
        sf_destroy(&f);
    }
}

/* ---- Pictures in half floats (sections 4.5 and 8.3) --------------------------------------------- */

#define CO_TEXELS 8

typedef struct CoPicture {
    double texel[CO_TEXELS][4];   /* straight, extended sRGB */
    LnvRender2DImage plain, hdr;  /* the same pixels; `hdr` says how bright they are */
    LnvColor8 tint;
    float opacity;
} CoPicture;

static void co_draw_picture(LnvCanvas *c, void *user)
{
    const CoPicture *s = (const CoPicture *)user;
    const LnvRect part = lnv_rect(2.0f, 0.0f, 1.0f, 1.0f);
    LnvMat3 turn;
    int row;
    for (row = 0; row < 2; ++row) {
        const LnvRender2DImage image = row == 0 ? s->plain : s->hdr;
        const float y = (float)row * 40.0f;
        lnv_canvas_draw_image(c, image, NULL, lnv_rect(0.0f, y, 80.0f, 10.0f), lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_NEAREST);
        lnv_canvas_push_opacity(c, s->opacity);
        lnv_canvas_draw_image(c, image, NULL, lnv_rect(0.0f, y + 10.0f, 80.0f, 10.0f), s->tint, LNV_CANVAS_SAMPLING_NEAREST);
        lnv_canvas_pop(c);
        lnv_canvas_draw_image(c, image, &part, lnv_rect(100.0f, y, 11.0f, 11.0f), lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_LINEAR);
        turn = lnv_mat3_rotate(0.05f);   /* not along the pixels */
        turn.m[6] = 130.5f;
        turn.m[7] = y + 10.5f;
        lnv_canvas_push_transform(c, &turn);
        lnv_canvas_draw_image(c, image, &part, lnv_rect(-10.0f, -10.0f, 20.0f, 20.0f), lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_LINEAR);
        lnv_canvas_pop(c);
        lnv_canvas_push_clip_rounded_rect(c, lnv_rect(100.0f, y + 15.0f, 20.0f, 20.0f), lnv_corner_radii(10.0f));
        lnv_canvas_draw_image(c, image, &part, lnv_rect(100.0f, y + 15.0f, 20.0f, 20.0f), lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_NEAREST);
        lnv_canvas_pop(c);
    }
}

/* What `texel` becomes over opaque black, as the target stores it. `map`: with the tone curve. */
static CoPixel co_picture(const double texel[4], bool map, double peak, const CoScreen *s, bool linear, LnvColor8 tint, double opacity)
{
    const double t[3] = {tint.r / 255.0, tint.g / 255.0, tint.b / 255.0};
    double v[3], a = texel[3] < 1.0 ? texel[3] : 1.0, m = 0.0, f, y, lo;
    CoPixel p;
    int i;
    for (i = 0; i < 3; ++i) v[i] = isnan(texel[i]) ? 0.0 : texel[i];
    if (map) {
        for (i = 0; i < 3; ++i) {
            v[i] = co_decode(v[i]);
            if (v[i] > m) m = v[i];
        }
        f = m > 0.0 ? co_eetf(m * s->white, peak, s->white * s->headroom) / (m * s->white) : 1.0;
        for (i = 0; i < 3; ++i) v[i] *= f;
        if (!s->extended) {
            y = 0.2126 * v[0] + 0.7152 * v[1] + 0.0722 * v[2];
            lo = v[0] < v[1] ? v[0] : v[1];
            if (v[2] < lo) lo = v[2];
            for (i = 0; i < 3 && lo < 0.0; ++i) v[i] = y + (v[i] - y) * y / (y - lo);
        }
        for (i = 0; i < 3; ++i) v[i] = co_encode(v[i]);
    }
    a *= tint.a / 255.0 * opacity;
    for (i = 0; i < 3; ++i) {
        v[i] = (s->extended ? v[i] : co_sat(v[i])) * t[i];
        p.c[i] = (linear ? co_decode(v[i]) : v[i]) * a;
    }
    p.c[3] = 1.0;
    return p;
}

static void co_check_picture(const SfFx *f, const CoPicture *s, double max_light, const CoScreen *screen, bool linear, bool bytes, const char *what)
{
    const LnvColor8 white = lnv_color8(255, 255, 255, 255);
    int row, i, k, n;
    for (row = 0; row < 2; ++row) {
        const bool map = row == 1 && max_light > screen->headroom;
        CoPixel in_circle = co_picture(s->texel[2], map, max_light * screen->white, screen, linear, white, 1.0), corner = in_circle;
        corner.c[0] = corner.c[1] = corner.c[2] = 0.0;   /* clipped off: the black below */
        if (!bytes) {
            co_expect(f, 110, row * 40 + 25, in_circle, 0.004, what);
            co_expect(f, 101, row * 40 + 16, corner, 0.0005, what);
            co_expect(f, 118, row * 40 + 33, corner, 0.0005, what);
        }
        for (i = 0; i < CO_TEXELS * 2 + 2; ++i) {
            const double *texel = s->texel[i < CO_TEXELS * 2 ? i % CO_TEXELS : 2];
            const bool second = i >= CO_TEXELS && i < CO_TEXELS * 2;
            const int x = i < CO_TEXELS * 2 ? (i % CO_TEXELS) * 10 + 5 : i == CO_TEXELS * 2 ? 105 : 130, y = row * 40 + (second ? 15 : i > CO_TEXELS * 2 ? 10 : 5);
            const CoPixel want = co_picture(texel, map, max_light * screen->white, screen, linear, second ? s->tint : white, second ? s->opacity : 1.0);
            if (!bytes) {
                co_expect(f, x, y, want, i > CO_TEXELS * 2 ? 0.012 : 0.004, what);   /* where a texel is met to 1 / 256 only */
                continue;
            }
            for (k = 0, n = 0; k < 3; ++k) {
                if (fabs(f->px[(size_t)y * SF_PITCH + (size_t)x * 4u + (size_t)k] - want.c[k] * 255.0) > 1.01) ++n;
            }
            if (n != 0) {
                const unsigned char *p = f->px + (size_t)y * SF_PITCH + (size_t)x * 4u;
                lnv_test_failf(__FILE__, __LINE__, "%s at %d, %d: %u %u %u, not %.1f %.1f %.1f", what, x, y, p[0], p[1], p[2], want.c[0] * 255.0,
                               want.c[1] * 255.0, want.c[2] * 255.0);
            }
        }
    }
}

static void run_color_pictures(LnvGpuBackend backend)
{
    static const CoScreen screens[] = {{203.0, 1.0, true}, {203.0, 2.0, true}, {100.0, 3.0, true}, {203.0, 8.0, true}};
    const LnvColor8 black = lnv_color8(0, 0, 0, 255);
    const double max_light = 5.0;
    CoPicture s;
    uint16_t half[CO_TEXELS][4];
    int pass, i, k;
    memset(&s, 0, sizeof(s));
    s.tint = lnv_color8(128, 255, 64, 200);
    s.opacity = 0.5f;
    for (i = 0; i < CO_TEXELS; ++i) s.texel[i][0] = s.texel[i][1] = s.texel[i][2] = 0.5, s.texel[i][3] = 1.0;
    s.texel[1][0] = 1.0930;     /* the red of P3 */
    s.texel[1][1] = -0.2267;
    s.texel[1][2] = -0.1501;
    for (k = 0; k < 3; ++k) s.texel[2][k] = co_encode(5.0);
    s.texel[3][0] = co_encode(5.0);
    s.texel[3][1] = co_encode(1.0);
    s.texel[3][2] = co_encode(-0.1);
    for (k = 0; k < 3; ++k) s.texel[4][k] = co_encode(3.0);
    s.texel[4][3] = 0.5;
    s.texel[5][3] = 0.0;
    s.texel[6][0] = NAN;
    s.texel[7][3] = 1.5;
    for (i = 0; i < CO_TEXELS; ++i) {
        for (k = 0; k < 4; ++k) half[i][k] = co_to_half(s.texel[i][k]);
    }
    for (pass = 0; pass < 2; ++pass) {   /* half floats; 8 bits */
        SfFx f;
        LnvRender2DImageDesc id = lnv_render2d_image_desc_default();
        LnvRender2DImage none;
        CoScreen screen = {203.0, 1.0, false};
        size_t n;
        if (!sf_init(&f, backend, pass == 0 ? LNV_GPU_FORMAT_RGBA16_FLOAT : LNV_GPU_FORMAT_RGBA8_UNORM)) return;
        id.width = CO_TEXELS;
        id.height = 1u;
        id.format = LNV_RENDER2D_IMAGE_RGBA16F;
        id.pixels = half;
        LNV_CHECK_OK(lnv_render2d_image_create(f.r2d, &id, &s.plain));
        LNV_CHECK_OK(lnv_render2d_image_create_hdr(f.r2d, &id, (float)max_light, &s.hdr));
        for (n = 0u; n < CO_COUNT(screens) && pass == 0; ++n) {
            LNV_CHECK_OK(co_render(&f, LNV_GPU_ENCODING_EXTENDED_SRGB, (float)screens[n].white, (float)screens[n].headroom, black, co_draw_picture, &s));
            co_check_picture(&f, &s, max_light, &screens[n], false, false, "extended");
#if defined(LNV_TEST_RENDER2D_INTERNAL)
            LNV_CHECK(lnv_r2d_take_light_(f.r2d) == (float)max_light);
#endif
        }
        LNV_CHECK_OK(co_render(&f, LNV_GPU_ENCODING_FROM_FORMAT, 0.0f, 0.0f, black, co_draw_picture, &s));
        co_check_picture(&f, &s, max_light, &screen, pass == 0, pass == 1, pass == 0 ? "linear" : "8 bits");
#if defined(LNV_TEST_RENDER2D_INTERNAL)
        LNV_CHECK(lnv_r2d_take_light_(f.r2d) == 0.0f);
#endif
        if (pass == 0) {   /* a part of it is replaced */
            const uint16_t other[4] = {0x3400u, 0x3800u, 0x3A00u, 0x3C00u};
            const double was[4] = {s.texel[5][0], s.texel[5][1], s.texel[5][2], s.texel[5][3]};
            LNV_CHECK_OK(lnv_render2d_image_update(f.r2d, s.plain, 5u, 0u, 1u, 1u, other, 0u));
            LNV_CHECK_OK(lnv_render2d_image_update(f.r2d, s.hdr, 5u, 0u, 1u, 1u, other, 0u));
            s.texel[5][0] = 0.25;
            s.texel[5][1] = 0.5;
            s.texel[5][2] = 0.75;
            s.texel[5][3] = 1.0;
            LNV_CHECK_OK(co_render(&f, LNV_GPU_ENCODING_EXTENDED_SRGB, 0.0f, 2.0f, black, co_draw_picture, &s));
            co_check_picture(&f, &s, max_light, &screens[1], false, false, "updated");
            memcpy(s.texel[5], was, sizeof(was));
        }
        LNV_CHECK(lnv_render2d_image_create_hdr(f.r2d, &id, 0.5f, &none) == LNV_ERR_INVALID_ARGUMENT && none.id == 0u);
        LNV_CHECK(lnv_render2d_image_create_hdr(f.r2d, &id, NAN, &none) == LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(lnv_render2d_image_create_hdr(f.r2d, NULL, 2.0f, &none) == LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(lnv_render2d_image_create_hdr(NULL, &id, 2.0f, &none) == LNV_ERR_INVALID_ARGUMENT);
        id.row_pitch = 63u;
        LNV_CHECK(lnv_render2d_image_create_hdr(f.r2d, &id, 2.0f, &none) == LNV_ERR_INVALID_ARGUMENT);
        id.row_pitch = 0u;
        id.format = LNV_RENDER2D_IMAGE_RGBA8;
        LNV_CHECK(lnv_render2d_image_create_hdr(f.r2d, &id, 2.0f, &none) == LNV_ERR_INVALID_ARGUMENT);
        id.format = 3u;
        LNV_CHECK(lnv_render2d_image_create(f.r2d, &id, &none) == LNV_ERR_INVALID_ARGUMENT);
        lnv_render2d_image_destroy(f.r2d, s.plain);
        lnv_render2d_image_destroy(f.r2d, s.hdr);
        sf_destroy(&f);
    }
}

#define DEFINE_COLOR_SUITE(name, backend_enum)                                                       \
    static void co_##name##_output(void) { run_color_output(backend_enum); }                         \
    static void co_##name##_filters(void) { run_color_filters(backend_enum); }                       \
    static void co_##name##_paint(void) { run_color_paint(backend_enum); }                           \
    static void co_##name##_pictures(void) { run_color_pictures(backend_enum); }                     \
    static void co_##name##_video(void) { run_color_video(backend_enum); }                           \
    static void co_##name##_video_wide(void) { run_color_video_wide(backend_enum); }                 \
    LNV_TEST_SUITE(render2d_color_##name) = {                                                        \
        {"render2d." #name ".color_video", co_##name##_video},                                       \
        {"render2d." #name ".color_video_wide", co_##name##_video_wide},                             \
        {"render2d." #name ".color_paint", co_##name##_paint},                                       \
        {"render2d." #name ".color_pictures", co_##name##_pictures},                                 \
        {"render2d." #name ".color_filters", co_##name##_filters},                                   \
        {"render2d." #name ".color_output", co_##name##_output},                                     \
    };                                                                                               \
    LNV_TEST_SUITE_COUNT(render2d_color_##name);

LNV_TEST_SUITE(render2d_color) = {
    {"render2d.color.reference", test_color_reference},
};
LNV_TEST_SUITE_COUNT(render2d_color);

#if defined(LNV_TEST_D3D11)
DEFINE_COLOR_SUITE(d3d11, LNV_GPU_BACKEND_D3D11)
#endif
#if defined(LNV_TEST_D3D12)
DEFINE_COLOR_SUITE(d3d12, LNV_GPU_BACKEND_D3D12)
#endif
#if defined(LNV_TEST_VULKAN)
DEFINE_COLOR_SUITE(vulkan, LNV_GPU_BACKEND_VULKAN)
#endif
#if defined(LNV_TEST_METAL)
DEFINE_COLOR_SUITE(metal, LNV_GPU_BACKEND_METAL)
#endif
#if defined(LNV_TEST_GLES3)
DEFINE_COLOR_SUITE(gles3, LNV_GPU_BACKEND_GLES3)
#endif
