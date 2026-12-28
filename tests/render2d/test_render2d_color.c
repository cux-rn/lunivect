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

#define CO_COUNT(a) (sizeof(a) / sizeof((a)[0]))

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

#define DEFINE_COLOR_SUITE(name, backend_enum)                                                       \
    static void co_##name##_video(void) { run_color_video(backend_enum); }                           \
    static void co_##name##_video_wide(void) { run_color_video_wide(backend_enum); }                 \
    LNV_TEST_SUITE(render2d_color_##name) = {                                                        \
        {"render2d." #name ".color_video", co_##name##_video},                                       \
        {"render2d." #name ".color_video_wide", co_##name##_video_wide},                             \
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
