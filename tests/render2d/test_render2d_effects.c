/*
 * Lunivect Render2D tests - filters of the application and the ready-made effects (T6-FX-04b, RFC-0052).
 * SPDX-License-Identifier: MIT
 *
 * The picture without the filter is read back, and every effect is calculated from it here again in double precision, from what
 * lunivect/render2d_effects.h says and pixel by pixel. What an effect knows of a blur comes from LNV_FILTER_GAUSSIAN_BLUR, which has tests of
 * its own.
 */
#include "styles_fixture.h"
#include "lunivect/render2d_effects.h"

#include "shaders/generated/r2d_test_filter.h"
#include "shaders/generated/r2d_test_filter3.h"

#define EF_TURN 6.283185307179586
#define EF_FORMATS 8u

typedef struct EfScene {
    LnvMat3 m;                 /* of the layer */
    float scale;               /* of the content */
    bool clip;                 /* only ef_clip can be seen */
    LnvRect box;
    const LnvFilterOp *ops;
    uint32_t count;
    float opacity;
} EfScene;

static const LnvRect ef_clip = {61.0f, 40.0f, 37.0f, 31.0f};

/* Something of everything: a ramp, hard edges, a disc that lets half of the light through, and empty places. */
static void ef_content(LnvCanvas *c, LnvRect b)
{
    LnvPaint p = lnv_paint_solid(lnv_color8(40u, 90u, 200u, 255u));
    LnvGradientStop stops[2] = {{0.0f, {250u, 220u, 40u, 255u}}, {1.0f, {200u, 20u, 90u, 255u}}};
    LnvPaint g = lnv_paint_solid(stops[0].color);
    int i;
    g.kind = LNV_PAINT_LINEAR_GRADIENT;
    g.p0 = lnv_vec2(b.x, b.y);
    g.p1 = lnv_vec2(b.x + b.w, b.y + b.h);
    g.stops = stops;
    g.stop_count = 2u;
    lnv_canvas_fill_rect(c, lnv_rect(b.x + 6.0f, b.y + 5.0f, b.w - 16.0f, b.h * 0.5f), &g);
    lnv_canvas_fill_rect(c, lnv_rect(b.x + 14.0f, b.y + b.h * 0.4f, b.w * 0.4f, b.h * 0.4f), &p);
    p.color = lnv_color8(20u, 180u, 60u, 128u);
    lnv_canvas_fill_ellipse(c, lnv_rect(b.x + b.w * 0.7f - b.h * 0.3f, b.y + b.h * 0.3f, b.h * 0.6f, b.h * 0.6f), &p);
    p.color = lnv_color8(255u, 255u, 255u, 255u);
    for (i = 0; i < 3; ++i) lnv_canvas_fill_rect(c, lnv_rect(b.x + 18.0f + 6.0f * (float)i, b.y + b.h * 0.45f, 3.0f, 9.0f), &p);
}

static void ef_draw(LnvCanvas *c, void *user)
{
    const EfScene *s = (const EfScene *)user;
    LnvCanvasLayer layer = lnv_canvas_layer_default();
    float k = 1.0f / s->scale;
    if (s->clip) lnv_canvas_push_clip_rect(c, lnv_rect(ef_clip.x * k, ef_clip.y * k, ef_clip.w * k, ef_clip.h * k));
    lnv_canvas_push_transform(c, &s->m);
    layer.bounds = s->box;
    layer.filters = s->ops;
    layer.filter_count = s->count;
    layer.opacity = s->opacity;
    lnv_canvas_push_layer(c, &layer);
    ef_content(c, s->box);
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
    if (s->clip) lnv_canvas_pop(c);
}

/* A picture that was read back, and how to get from places in the layer to its pixels. */
typedef struct EfImage {
    unsigned char *px;
} EfImage;

typedef struct EfRef {
    EfImage src, soft[4];
    double fwd[6], inv[6], unit;
    double box[4];
    const float *p;            /* LnvFilterCustom::params */
    const unsigned char *map;  /* EF_MAP x EF_MAP x 4 */
} EfRef;

#define EF_MAP 8

static bool ef_shoot(SfFx *f, const EfScene *s, EfImage *out)
{
    out->px = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    if (out->px == NULL) return false;
    LNV_CHECK_OK(sf_render(f, s->scale, lnv_color8(0u, 0u, 0u, 0u), ef_draw, (void *)(uintptr_t)s));
    sf_read(f);
    memcpy(out->px, f->px, (size_t)SF_PITCH * SF_H);
    return true;
}

static double ef_texel(const unsigned char *px, int w, int h, size_t pitch, int x, int y, int k)
{
    return x < 0 || y < 0 || x >= w || y >= h ? 0.0 : px[(size_t)y * pitch + (size_t)x * 4u + (size_t)k] / 255.0;
}

/* Bilinear, empty outside. */
static void ef_pick(const EfRef *r, const EfImage *im, double x, double y, double out[4])
{
    double px = r->fwd[0] * x + r->fwd[1] * y + r->fwd[2] - 0.5, py = r->fwd[3] * x + r->fwd[4] * y + r->fwd[5] - 0.5;
    int x0, y0, k;
    double u, v;
    px = px < -2.0 ? -2.0 : (px > SF_W + 2.0 ? SF_W + 2.0 : px);
    py = py < -2.0 ? -2.0 : (py > SF_H + 2.0 ? SF_H + 2.0 : py);
    x0 = (int)floor(px);
    y0 = (int)floor(py);
    u = px - x0;
    v = py - y0;
    for (k = 0; k < 4; ++k) {
        out[k] = (ef_texel(im->px, SF_W, SF_H, SF_PITCH, x0, y0, k) * (1.0 - u) + ef_texel(im->px, SF_W, SF_H, SF_PITCH, x0 + 1, y0, k) * u) * (1.0 - v) +
                 (ef_texel(im->px, SF_W, SF_H, SF_PITCH, x0, y0 + 1, k) * (1.0 - u) + ef_texel(im->px, SF_W, SF_H, SF_PITCH, x0 + 1, y0 + 1, k) * u) * v;
    }
}

static double ef_unit(double v) { return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v); }
static double ef_mix(double a, double b, double t) { return a + (b - a) * t; }

typedef void (*EfFn)(const EfRef *r, double x, double y, double out[4]);

static void ef_add(double sum[4], const double c[4], double w)
{
    int k;
    for (k = 0; k < 4; ++k) sum[k] += c[k] * w;
}

static void ef_directional(const EfRef *r, double x, double y, double out[4])
{
    double c[4];
    int k;
    for (k = 0; k < 256; ++k) {
        double t = ((k + 0.5) / 256.0 - 0.5) * r->p[0];
        ef_pick(r, &r->src, x + t * r->p[1], y + t * r->p[2], c);
        ef_add(out, c, 1.0 / 256.0);
    }
}

static void ef_zoom(const EfRef *r, double x, double y, double out[4])
{
    double c[4];
    int k;
    for (k = 0; k < 256; ++k) {
        double t = pow(1.0 - r->p[0], (k + 0.5) / 256.0);
        ef_pick(r, &r->src, r->p[4] + (x - r->p[4]) * t, r->p[5] + (y - r->p[5]) * t, c);
        ef_add(out, c, 1.0 / 256.0);
    }
}

static void ef_spin(const EfRef *r, double x, double y, double out[4])
{
    double c[4], dx = x - r->p[4], dy = y - r->p[5];
    int k;
    for (k = 0; k < 256; ++k) {
        double t = ((k + 0.5) / 256.0 - 0.5) * r->p[0];
        ef_pick(r, &r->src, r->p[4] + dx * cos(t) - dy * sin(t), r->p[5] + dx * sin(t) + dy * cos(t), c);
        ef_add(out, c, 1.0 / 256.0);
    }
}

static void ef_progressive(const EfRef *r, double x, double y, double out[4])
{
    double wx = r->p[6] - r->p[4], wy = r->p[7] - r->p[5], t = ef_unit(((x - r->p[4]) * wx + (y - r->p[5]) * wy) / (wx * wx + wy * wy));
    double share = ef_mix(r->p[1], r->p[2], t) / r->p[0], c[4], low = 0.0;
    int i, k;
    ef_pick(r, &r->src, x, y, out);
    for (i = 0; i < 4; ++i) {
        double top = 0.125 * (1 << i), w = ef_unit((share - low) / (top - low));
        ef_pick(r, &r->soft[i], x, y, c);
        for (k = 0; k < 4; ++k) out[k] = ef_mix(out[k], c[k], w);
        low = top;
    }
}

static void ef_displace(const EfRef *r, double x, double y, double out[4])
{
    double u = ef_unit((x - r->box[0]) / r->box[2]) * EF_MAP - 0.5, v = ef_unit((y - r->box[1]) / r->box[3]) * EF_MAP - 0.5, by[2];
    int x0 = (int)floor(u), y0 = (int)floor(v), k, xs[2], ys[2];
    u -= x0;
    v -= y0;
    xs[0] = x0 < 0 ? 0 : x0;
    ys[0] = y0 < 0 ? 0 : y0;
    xs[1] = x0 + 1 >= EF_MAP ? EF_MAP - 1 : x0 + 1;
    ys[1] = y0 + 1 >= EF_MAP ? EF_MAP - 1 : y0 + 1;
    for (k = 0; k < 2; ++k) {
        double a = r->map[(ys[0] * EF_MAP + xs[0]) * 4 + k], b = r->map[(ys[0] * EF_MAP + xs[1]) * 4 + k];
        double c = r->map[(ys[1] * EF_MAP + xs[0]) * 4 + k], d = r->map[(ys[1] * EF_MAP + xs[1]) * 4 + k];
        by[k] = (ef_mix(ef_mix(a, b, u), ef_mix(c, d, u), v) - 128.0) / 127.0;
    }
    ef_pick(r, &r->src, x + by[0] * r->p[0], y + by[1] * r->p[1], out);
}

static void ef_convolve(const EfRef *r, double x, double y, double out[4])
{
    double here[4], c[4], sum;
    int k, i;
    ef_pick(r, &r->src, x, y, here);
    out[3] = here[3];
    for (i = 0; i < 3; ++i) {
        double own = here[3] > 0.0 ? here[i] / here[3] : 0.0;
        sum = own + r->p[9];
        for (k = 0; k < 9; ++k) {
            ef_pick(r, &r->src, x + (k % 3 - 1) / r->unit, y + (k / 3 - 1) / r->unit, c);
            sum += r->p[k] * (c[i] + own * (1.0 - c[3]));
        }
        out[i] = ef_unit(sum) * here[3];
    }
}

static void ef_sharpen(const EfRef *r, double x, double y, double out[4])
{
    double b[4];
    int k;
    ef_pick(r, &r->src, x, y, out);
    ef_pick(r, &r->soft[0], x, y, b);
    for (k = 0; k < 3; ++k) {
        double v = out[k] + (out[k] - (b[3] > 0.0 ? b[k] * out[3] / b[3] : out[k])) * r->p[0];
        out[k] = v < 0.0 ? 0.0 : (v > out[3] ? out[3] : v);
    }
}

static void ef_bevel(const EfRef *r, double x, double y, double out[4])
{
    double a[4], b[4], c[4], d[4], e = 1.0 / r->unit, lit;
    int k;
    ef_pick(r, &r->src, x, y, out);
    ef_pick(r, &r->soft[0], x + e, y, a);
    ef_pick(r, &r->soft[0], x - e, y, b);
    ef_pick(r, &r->soft[0], x, y + e, c);
    ef_pick(r, &r->soft[0], x, y - e, d);
    lit = -((a[3] - b[3]) * r->p[2] + (c[3] - d[3]) * r->p[3]) * 0.5 * r->unit * r->p[4] * sqrt(EF_TURN);
    for (k = 0; k < 3; ++k) out[k] = ef_mix(out[k], out[3], ef_unit(lit) * r->p[0]) * (1.0 - ef_unit(-lit) * r->p[1]);
}

static double ef_corner(const EfRef *r, double x, double y)
{
    x -= r->box[0] + 0.5 * r->box[2];
    y -= r->box[1] + 0.5 * r->box[3];
    return sqrt(x * x + y * y) / (0.5 * sqrt(r->box[2] * r->box[2] + r->box[3] * r->box[3]));
}

static void ef_vignette(const EfRef *r, double x, double y, double out[4])
{
    double t = ef_unit((ef_corner(r, x, y) - r->p[1]) / r->p[2]);
    int k;
    ef_pick(r, &r->src, x, y, out);
    for (k = 0; k < 3; ++k) out[k] = ef_mix(out[k], r->p[4 + k] * out[3], t * t * (3.0 - 2.0 * t) * r->p[0] * r->p[7]);
}

/* Red from one place, green from the next, blue from the third. */
static void ef_apart(const EfRef *r, double rx, double ry, double gx, double gy, double bx, double by, double out[4])
{
    double c[3][4];
    ef_pick(r, &r->src, rx, ry, c[0]);
    ef_pick(r, &r->src, gx, gy, c[1]);
    ef_pick(r, &r->src, bx, by, c[2]);
    out[0] = c[0][0];
    out[1] = c[1][1];
    out[2] = c[2][2];
    out[3] = c[0][3] > c[1][3] ? c[0][3] : c[1][3];
    if (c[2][3] > out[3]) out[3] = c[2][3];
}

static void ef_aberration(const EfRef *r, double x, double y, double out[4])
{
    double half = 0.5 * sqrt(r->box[2] * r->box[2] + r->box[3] * r->box[3]);
    double dx = (x - r->box[0] - 0.5 * r->box[2]) / half * r->p[0], dy = (y - r->box[1] - 0.5 * r->box[3]) / half * r->p[0];
    ef_apart(r, x - dx, y - dy, x, y, x + dx, y + dy, out);
}

static void ef_pixelate(const EfRef *r, double x, double y, double out[4])
{
    double s = r->p[0];
    ef_pick(r, &r->soft[0], r->box[0] + (floor((x - r->box[0]) / s) + 0.5) * s, r->box[1] + (floor((y - r->box[1]) / s) + 0.5) * s, out);
}

static void ef_dots(const EfRef *r, double x, double y, double out[4])
{
    double s = r->p[0], cx = r->box[0] + (floor((x - r->box[0]) / s) + 0.5) * s, cy = r->box[1] + (floor((y - r->box[1]) / s) + 0.5) * s, cov;
    int k;
    ef_pick(r, &r->soft[0], cx, cy, out);
    cov = ef_unit((0.5 * (s - r->p[1]) - sqrt((x - cx) * (x - cx) + (y - cy) * (y - cy))) * r->unit + 0.5);
    for (k = 0; k < 4; ++k) out[k] *= cov;
}

static void ef_scanlines(const EfRef *r, double x, double y, double out[4])
{
    double w = 0.5 - 0.5 * cos(EF_TURN * (y - r->box[1]) / r->p[1]), t = ef_unit(r->p[1] * r->unit - 2.0);
    int k;
    ef_pick(r, &r->src, x, y, out);
    for (k = 0; k < 3; ++k) out[k] *= 1.0 - r->p[0] * ef_mix(0.5, w, t);
}

static double ef_random(const EfRef *r, uint32_t a, uint32_t b)
{
    uint32_t x = a * 0x9E3779B9u + b * 0x85EBCA6Bu + (uint32_t)r->p[1] + (uint32_t)r->p[2] * 65536u;
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    x *= 0x846CA68Bu;
    x ^= x >> 16;
    return (double)(x & 0xFFFFu) / 65535.0;
}

static void ef_glitch(const EfRef *r, double x, double y, double out[4])
{
    uint32_t wide = (uint32_t)((y - r->box[1] + 4096.0) / 24.0), thin = (uint32_t)((y - r->box[1] + 4096.0) / 6.0);
    double slip = 0.0, split = 3.0 * r->p[0];
    if (ef_random(r, wide, 1u) < 0.3) slip += (ef_random(r, wide, 2u) * 2.0 - 1.0) * 24.0;
    if (ef_random(r, thin, 3u) < 0.12) slip += (ef_random(r, thin, 4u) * 2.0 - 1.0) * 12.0;
    slip *= r->p[0];
    ef_apart(r, x + slip - split, y, x + slip, y, x + slip + split, y, out);
}

static void ef_wave(const EfRef *r, double x, double y, double out[4])
{
    double s = sin(EF_TURN * ((x - r->box[0]) * r->p[4] + (y - r->box[1]) * r->p[5]) / r->p[1] - r->p[2]) * r->p[0];
    ef_pick(r, &r->src, x - r->p[5] * s, y + r->p[4] * s, out);
}

static void ef_ripple(const EfRef *r, double x, double y, double out[4])
{
    double dx = x - r->p[4], dy = y - r->p[5], d = sqrt(dx * dx + dy * dy), left = ef_unit(1.0 - d / r->p[3]);
    double by = sin(EF_TURN * d / r->p[1] - r->p[2]) * r->p[0] * left * left;
    if (d < 1e-3) by = 0.0, d = 1.0;
    ef_pick(r, &r->src, x + dx / d * by, y + dy / d * by, out);
}

static void ef_swirl(const EfRef *r, double x, double y, double out[4])
{
    double dx = x - r->p[4], dy = y - r->p[5], left = ef_unit(1.0 - sqrt(dx * dx + dy * dy) / r->p[1]), t = r->p[0] * left * left;
    ef_pick(r, &r->src, r->p[4] + dx * cos(t) + dy * sin(t), r->p[5] + dy * cos(t) - dx * sin(t), out);
}

static void ef_magnify(const EfRef *r, double x, double y, double out[4])
{
    double dx = x - r->p[4], dy = y - r->p[5], d = sqrt(dx * dx + dy * dy), radius = r->p[3], in = ef_unit((radius - d) * r->unit + 0.5);
    double rim = ef_unit((d / radius - 0.75) / 0.25), sum[4] = {0.0, 0.0, 0.0, 0.0}, c[4];
    int k;
    for (k = 0; k < 4; ++k) {
        double t = ef_unit(((d + (k - 1.5) * 0.25 * rim / r->unit) / radius - 0.75) / 0.25), s = 1.0 - r->p[0] * (1.0 - t * t);
        ef_pick(r, &r->src, r->p[4] + r->p[1] + dx * s, r->p[5] + r->p[2] + dy * s, c);
        ef_add(sum, c, 0.25);
    }
    ef_pick(r, &r->src, x, y, c);
    for (k = 0; k < 4; ++k) out[k] = ef_mix(c[k], sum[k], in);
}

static double ef_luminance_of(const double v[3])
{
    double sum = 0.0;
    int k;
    static const double w[3] = {0.2126, 0.7152, 0.0722};
    for (k = 0; k < 3; ++k) sum += w[k] * (v[k] <= 0.04045 ? v[k] / 12.92 : pow((v[k] + 0.055) / 1.055, 2.4));
    return sum;
}

/* The first of many small steps that is enough. */
static void ef_legible(const EfRef *r, double x, double y, double out[4])
{
    double c[4], v[3];
    int k, step;
    ef_pick(r, &r->src, x, y, c);
    memcpy(out, c, sizeof(c));
    if (c[3] <= 0.0) return;
    for (step = 0; step <= 2000; ++step) {
        for (k = 0; k < 3; ++k) v[k] = ef_mix(ef_unit(c[k] / c[3]), r->p[4 + k], step / 2000.0);
        if ((ef_luminance_of(v) - r->p[2]) * r->p[1] <= 0.0) break;
    }
    if (step > 0) {
        for (k = 0; k < 3; ++k) out[k] = v[k] * c[3];
    }
}

/* The other way round than the shader: hue to colour by the six sectors. */
static void ef_hsl(const EfRef *r, double x, double y, double out[4])
{
    double c[4], v[3], hi, lo, d, l, h = 0.0, s = 0.0, a, rgb[3];
    int k;
    ef_pick(r, &r->src, x, y, c);
    out[3] = c[3];
    if (c[3] <= 0.0) return;
    for (k = 0; k < 3; ++k) v[k] = ef_unit(c[k] / c[3]);
    hi = fmax(v[0], fmax(v[1], v[2]));
    lo = fmin(v[0], fmin(v[1], v[2]));
    d = hi - lo;
    l = 0.5 * (hi + lo);
    if (d > 0.0) {
        s = d / (1.0 - fabs(2.0 * l - 1.0));
        if (hi == v[0]) h = (v[1] - v[2]) / d;
        else if (hi == v[1]) h = (v[2] - v[0]) / d + 2.0;
        else h = (v[0] - v[1]) / d + 4.0;
    }
    h = fmod(h / 6.0 + r->p[0] + 16.0, 1.0) * 6.0;
    s = ef_unit(s * (1.0 + r->p[1]));
    a = s * (1.0 - fabs(2.0 * l - 1.0));
    {
        double mid = a * (1.0 - fabs(fmod(h, 2.0) - 1.0)), base = l - 0.5 * a;
        static const int most[6] = {0, 1, 1, 2, 2, 0}, second[6] = {1, 0, 2, 1, 0, 2};
        int sector = (int)h % 6;
        rgb[0] = rgb[1] = rgb[2] = base;
        rgb[most[sector]] += a;
        rgb[second[sector]] += mid;
    }
    for (k = 0; k < 3; ++k) {
        double w = r->p[2] < 0.0f ? rgb[k] * (1.0 + r->p[2]) : ef_mix(rgb[k], 1.0, r->p[2]);
        out[k] = ef_unit(w) * c[3];
    }
}

static void ef_chroma(const EfRef *r, double x, double y, double out[4])
{
    double c[4], v[3] = {0.0, 0.0, 0.0}, cb, cr, past, keep, pure, grey;
    int k;
    ef_pick(r, &r->src, x, y, c);
    if (c[3] > 0.0) {
        for (k = 0; k < 3; ++k) v[k] = c[k] / c[3];
    }
    cb = -0.168736 * v[0] - 0.331264 * v[1] + 0.5 * v[2];
    cr = 0.5 * v[0] - 0.418688 * v[1] - 0.081312 * v[2];
    past = sqrt((cb - r->p[4]) * (cb - r->p[4]) + (cr - r->p[5]) * (cr - r->p[5])) - r->p[1];
    keep = ef_unit(past / r->p[2]);
    keep = keep * keep * (3.0 - 2.0 * keep);
    pure = pow(ef_unit(past / r->p[3]), 1.5);
    grey = 0.2126 * v[0] + 0.7152 * v[1] + 0.0722 * v[2];
    out[3] = c[3] * keep;
    for (k = 0; k < 3; ++k) out[k] = ef_mix(grey, v[k], pure) * out[3];
}

static void ef_luminance(const EfRef *r, double x, double y, double out[4])
{
    double c[4];
    ef_pick(r, &r->src, x, y, c);
    out[0] = out[1] = out[2] = out[3] = 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2];
}

typedef struct EfCase {
    const char *name;
    EfFn fn;
    LnvFilterOp op;
    int blurs;                 /* 1: of `blur`; 4: of its 1/8, 1/4, 1/2 and all */
    int outliers;              /* pixels on a jump that may belong to either side */
    int tolerance;
} EfCase;

#define EF_CASES 23
#define EF_CASE_MAP 4          /* the one that needs a texture */

static uint32_t ef_cases(EfCase *k, LnvRect b)
{
    LnvVec2 mid = lnv_vec2(b.x + 0.45f * b.w, b.y + 0.4f * b.h);
    LnvGpuTexture none = {0u};
    static const float emboss[9] = {-2.0f, -1.0f, 0.0f, -1.0f, 1.0f, 1.0f, 0.0f, 1.0f, 2.0f};
    uint32_t n = 0u;
#define EF_ADD(name_, fn_, op_, blurs_, outliers_, tolerance_)                                                                        \
    do {                                                                                                                              \
        k[n].name = name_;                                                                                                            \
        k[n].fn = fn_;                                                                                                                \
        k[n].op = op_;                                                                                                                \
        k[n].blurs = blurs_;                                                                                                          \
        k[n].outliers = outliers_;                                                                                                    \
        k[n].tolerance = tolerance_;                                                                                                  \
        n++;                                                                                                                          \
    } while (0)
    EF_ADD("directional_blur", ef_directional, lnv_effect_directional_blur(0.6f, 21.0f), 0, 0, 5);   /* two passes: twice interpolated */
    EF_ADD("zoom_blur", ef_zoom, lnv_effect_zoom_blur(mid, 0.3f), 0, 0, 9);
    EF_ADD("spin_blur", ef_spin, lnv_effect_spin_blur(mid, 0.5f), 0, 0, 9);
    EF_ADD("progressive_blur", ef_progressive, lnv_effect_progressive_blur(lnv_vec2(b.x, b.y), lnv_vec2(b.x + 10.0f, b.y + b.h), 0.0f, 8.0f), 4, 0, 4);
    EF_ADD("displace", ef_displace, lnv_effect_displace(none, 9.0f, -6.0f), 0, 80, 7);   /* weights of 8 bits, times 9 DIP */
    EF_ADD("convolve", ef_convolve, lnv_effect_convolve(emboss, 0.0f, 0.05f), 0, 0, 5);
    EF_ADD("sharpen", ef_sharpen, lnv_effect_sharpen(1.5f, 1.5f), 1, 0, 5);
    EF_ADD("bevel", ef_bevel, lnv_effect_bevel(6.0f, -2.2f, 0.7f, 0.6f), 1, 0, 6);
    EF_ADD("vignette", ef_vignette, lnv_effect_vignette(0.8f, 0.3f, 0.6f, lnv_color8(60u, 0u, 20u, 230u)), 0, 0, 2);
    EF_ADD("chromatic_aberration", ef_aberration, lnv_effect_chromatic_aberration(5.0f), 0, 0, 3);
    EF_ADD("pixelate", ef_pixelate, lnv_effect_pixelate(7.0f), 1, 40, 3);
    EF_ADD("dots", ef_dots, lnv_effect_dots(8.0f, 1.0f), 1, 40, 4);
    EF_ADD("scanlines", ef_scanlines, lnv_effect_scanlines(5.0f, 0.6f), 0, 0, 2);
    EF_ADD("glitch", ef_glitch, lnv_effect_glitch(0.9f, 0x7001234u), 0, 200, 3);
    EF_ADD("wave", ef_wave, lnv_effect_wave(0.4f, 5.0f, 23.0f, 1.3f), 0, 0, 4);
    EF_ADD("ripple", ef_ripple, lnv_effect_ripple(mid, 6.0f, 15.0f, 0.7f, 45.0f), 0, 0, 4);
    EF_ADD("swirl", ef_swirl, lnv_effect_swirl(mid, 30.0f, 2.5f), 0, 0, 5);
    EF_ADD("hsl", ef_hsl, lnv_effect_hsl(1.9f, 0.4f, -0.2f), 0, 0, 3);
    EF_ADD("chroma_key", ef_chroma, lnv_effect_chroma_key(lnv_color8(20u, 180u, 60u, 255u), 0.12f, 0.2f, 0.25f), 0, 0, 6);
    EF_ADD("luminance_to_alpha", ef_luminance, lnv_effect_luminance_to_alpha(), 0, 0, 2);
    EF_ADD("magnify", ef_magnify, lnv_effect_magnify(lnv_vec2(mid.x + 9.0f, mid.y - 4.0f), mid, 21.0f, 2.2f), 0, 0, 5);
    EF_ADD("legible, light text", ef_legible, lnv_effect_legible(lnv_color8(250u, 240u, 255u, 255u), lnv_color8(10u, 0u, 30u, 255u), 4.5f), 0, 0, 3);
    EF_ADD("legible, dark text", ef_legible, lnv_effect_legible(lnv_color8(60u, 30u, 0u, 255u), lnv_color8(230u, 255u, 240u, 255u), 7.0f), 0, 0, 3);
#undef EF_ADD
    return n;
}

static LnvGpuTexture ef_texture(SfFx *f, unsigned char *texels)
{
    LnvGpuTexture t = {0u};
    LnvGpuTextureDesc td;
    LnvGpuTextureData init;
    int i;
    for (i = 0; i < EF_MAP * EF_MAP; ++i) {
        int x = i % EF_MAP, y = i / EF_MAP;
        texels[i * 4] = (unsigned char)(x * 255 / (EF_MAP - 1));
        texels[i * 4 + 1] = (unsigned char)((x + y) % 3 == 0 ? 128 : 40 + y * 25);
        texels[i * 4 + 2] = (unsigned char)(y * 30);
        texels[i * 4 + 3] = 255u;
    }
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = td.height = EF_MAP;
    td.mip_levels = td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_SAMPLED;
    memset(&init, 0, sizeof(init));
    init.data = texels;
    init.row_pitch = EF_MAP * 4u;
    LNV_CHECK_OK(lnv_gpu_texture_create(f->dev, &td, &init, &t));
    return t;
}

/* Compare the picture with the filter with what `k` says, within `area` of the target. */
static void ef_compare(const SfFx *f, const EfCase *k, const EfRef *r, LnvRect area, const char *scene)
{
    int x, y, i, wrong = 0, most = 0, at_x = 0, at_y = 0;
    for (y = (int)area.y; y < (int)(area.y + area.h); ++y) {
        for (x = (int)area.x; x < (int)(area.x + area.w); ++x) {
            double out[4] = {0.0, 0.0, 0.0, 0.0}, px = x + 0.5, py = y + 0.5;
            const unsigned char *got = sf_at(f, x, y);
            int far_ = 0;
            k->fn(r, r->inv[0] * px + r->inv[1] * py + r->inv[2], r->inv[3] * px + r->inv[4] * py + r->inv[5], out);
            for (i = 0; i < 4; ++i) {
                int d = abs((int)floor(ef_unit(out[i]) * 255.0 + 0.5) - (int)got[i]);
                if (d > far_) far_ = d;
            }
            if (far_ > k->tolerance) wrong++;
            if (far_ > most) {
                most = far_;
                at_x = x;
                at_y = y;
            }
        }
    }
    if (wrong > k->outliers) {
        lnv_test_failf(__FILE__, __LINE__, "%s, %s: %d pixels are wrong, up to %d at (%d, %d)", k->name, scene, wrong, most, at_x, at_y);
    }
}

static EfScene ef_scene(int which, const char **name)
{
    EfScene s;
    memset(&s, 0, sizeof(s));
    s.box = lnv_rect(35.0f, 27.0f, 88.0f, 64.0f);
    s.m = lnv_mat3_identity();
    s.scale = 1.0f;
    s.opacity = 1.0f;
    *name = "as it is";
    if (which == 1) {
        *name = "at 1.5 times its size";
        s.scale = 1.5f;
        s.box = lnv_rect(25.0f, 18.0f, 58.0f, 44.0f);
    } else if (which == 2) {
        *name = "turned";
        s.box = lnv_rect(-36.0f, -26.0f, 72.0f, 52.0f);
        s.m = lnv_mat3_mul(lnv_mat3_translate(80.0f, 60.0f), lnv_mat3_rotate(0.5236f));
    } else if (which == 3) {
        *name = "with a clip";
        s.clip = true;
    }
    return s;
}

static void ef_places(const EfScene *s, EfRef *r)
{
    const double k = (double)s->scale;
    double a = k * s->m.m[0], b = k * s->m.m[3], c = k * s->m.m[6], d = k * s->m.m[1], e = k * s->m.m[4], g = k * s->m.m[7];
    double det = a * e - b * d;
    r->fwd[0] = a;
    r->fwd[1] = b;
    r->fwd[2] = c;
    r->fwd[3] = d;
    r->fwd[4] = e;
    r->fwd[5] = g;
    r->inv[0] = e / det;
    r->inv[1] = -b / det;
    r->inv[2] = (b * g - e * c) / det;
    r->inv[3] = -d / det;
    r->inv[4] = a / det;
    r->inv[5] = (d * c - a * g) / det;
    r->unit = sqrt(fabs(det));
    r->box[0] = s->box.x;
    r->box[1] = s->box.y;
    r->box[2] = s->box.w;
    r->box[3] = s->box.h;
}

/* Every effect as it is described, at one and a half times its size, turned, and where only a part of it can be seen. */
static void run_effects_match(LnvGpuBackend backend, int which)
{
    if (!sf_has_filters()) return;
    SfFx f;
    EfCase cases[EF_CASES];
    unsigned char map[EF_MAP * EF_MAP * 4];
    LnvGpuTexture tex;
    const char *name;
    EfScene s = ef_scene(which, &name), plain = s;
    LnvRect area = s.clip ? ef_clip : lnv_rect(0.0f, 0.0f, SF_W, SF_H);
    EfRef r;
    uint32_t i, n, j;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    memset(&r, 0, sizeof(r));
    ef_places(&s, &r);
    tex = ef_texture(&f, map);
    r.map = map;
    plain.clip = false;
    n = ef_cases(cases, s.box);
    LNV_CHECK_EQ_U64(n, EF_CASES);
    cases[EF_CASE_MAP].op.u.custom.texture = tex;
    if (!ef_shoot(&f, &plain, &r.src)) goto done;
    for (i = 0u; i < n; ++i) {
        for (j = 0u; j < (uint32_t)cases[i].blurs; ++j) {
            LnvFilterOp blur = lnv_filter_blur(cases[i].op.u.custom.blur * (cases[i].blurs == 4 ? 0.125f * (float)(1u << j) : 1.0f));
            EfScene soft = plain;
            soft.ops = &blur;
            soft.count = 1u;
            if (!ef_shoot(&f, &soft, &r.soft[j])) goto done;
        }
        r.p = cases[i].op.u.custom.params;
        s.ops = &cases[i].op;
        s.count = 1u;
        LNV_CHECK_OK(sf_render(&f, s.scale, lnv_color8(0u, 0u, 0u, 0u), ef_draw, &s));
        sf_read(&f);
        ef_compare(&f, &cases[i], &r, area, name);
        for (j = 0u; j < 4u; ++j) {
            free(r.soft[j].px);
            r.soft[j].px = NULL;
        }
    }
done:
    for (j = 0u; j < 4u; ++j) free(r.soft[j].px);
    free(r.src.px);
    lnv_gpu_texture_destroy(f.dev, tex);
    sf_destroy(&f);
}

/* Down to 0 nothing jumps: with all numbers 0 every shader returns what it gets, and the renderer leaves out what does nothing. */
static void run_effects_nothing(LnvGpuBackend backend)
{
    if (!sf_has_filters()) return;
    SfFx f;
    EfCase cases[EF_CASES];
    LnvFilterEffect bare[EF_CASES];
    unsigned char map[EF_MAP * EF_MAP * 4];
    const char *name;
    EfScene s = ef_scene(0, &name);
    EfImage plain;
    LnvGpuTexture tex;
    uint32_t i, n;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    tex = ef_texture(&f, map);
    n = ef_cases(cases, s.box);
    cases[EF_CASE_MAP].op.u.custom.texture = tex;
    if (ef_shoot(&f, &s, &plain)) {
        LnvRender2DStats st = lnv_render2d_stats_init();
        for (i = 0u; i < n; ++i) {
            LnvFilterOp op = cases[i].op;
            memset(op.u.custom.params, 0, sizeof(op.u.custom.params));
            s.ops = &op;
            s.count = 1u;
            LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), ef_draw, &s));
            lnv_render2d_stats(f.r2d, &st);
            LNV_CHECK_EQ_U64(st.filter_passes, 0u);
            sf_read(&f);
            sf_expect_near(&f, plain.px, cases[i].name, 0);
            bare[i] = *op.u.custom.effect;   /* now it is drawn */
            bare[i].internal = NULL;
            op.u.custom.effect = &bare[i];
            LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), ef_draw, &s));
            lnv_render2d_stats(f.r2d, &st);
            LNV_CHECK(st.filter_passes > 0u);
            sf_read(&f);
            sf_expect_near(&f, plain.px, cases[i].name, 1);
        }
        free(plain.px);
    }
    lnv_gpu_texture_destroy(f.dev, tex);
    sf_destroy(&f);
}

/* What the header says of single numbers: a width of 0 is no edge; turns may grow for ever. */
static void run_effects_single(LnvGpuBackend backend)
{
    if (!sf_has_filters()) return;
    SfFx f;
    const char *name;
    EfScene s = ef_scene(0, &name);
    EfImage plain;
    LnvFilterOp op;
    int i;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    if (ef_shoot(&f, &s, &plain)) {
        s.ops = &op;
        s.count = 1u;
        op = lnv_effect_bevel(0.0f, -2.2f, 1.0f, 1.0f);
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), ef_draw, &s));
        sf_read(&f);
        sf_expect_near(&f, plain.px, "an edge without a width", 1);
        for (i = 0; i < 3; ++i) {
            static const LnvGpuTexture none = {0};
            op = i == 0 ? lnv_effect_displace(none, 9.0f, 5.0f) : (i == 1 ? lnv_effect_pixelate(1.02f) : lnv_effect_dots(1.02f, 0.3f));
            LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), ef_draw, &s));
            sf_read(&f);
            sf_expect_near(&f, plain.px, i == 0 ? "no map" : (i == 1 ? "cells that begin" : "dots that begin"), i == 0 ? 0 : 8);
        }
        free(plain.px);
    }
    for (i = 0; i < 6; ++i) {
        const float far_ = i < 3 ? 628319.5f : -40.0f, near_ = (float)remainder((double)far_, EF_TURN);   /* the same angle */
        EfImage once = {NULL};
        int k;
        for (k = 0; k < 2; ++k) {
            float at = k == 0 ? near_ : far_;
            op = i % 3 == 0 ? lnv_effect_hsl(at, 0.2f, 0.0f)
                            : (i % 3 == 1 ? lnv_effect_wave(0.4f, 5.0f, 23.0f, at) : lnv_effect_ripple(lnv_vec2(70.0f, 60.0f), 6.0f, 15.0f, at, 45.0f));
            if (k == 0 && !ef_shoot(&f, &s, &once)) break;
            if (k == 0) continue;
            LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), ef_draw, &s));
            sf_read(&f);
            if (!sf_expect_near(&f, once.px, "many turns", 2)) printf("  round %d\n", i);
            free(once.px);
        }
    }
    sf_destroy(&f);
}

typedef struct EfPair {
    int which;
    bool second;
} EfPair;

static void ef_draw_pair(LnvCanvas *c, void *user)
{
    const EfPair *k = (const EfPair *)user;
    const LnvRect all = lnv_rect(8.0f, 6.0f, 144.0f, 104.0f);
    LnvCanvasLayer layer = lnv_canvas_layer_default();
    LnvFilterOp op = k->which == 0 ? lnv_effect_swirl(lnv_vec2(80.0f, 56.0f), 34.0f, 2.5f)
                                   : lnv_effect_vignette(1.0f, 0.3f, 0.6f, lnv_color8(0u, 0u, 0u, 255u));
    layer.filters = &op;
    layer.filter_count = 1u;
    if (k->which == 0) {
        layer.bounds = k->second ? ef_clip : lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
        lnv_canvas_push_clip_rect(c, ef_clip);
    } else {
        LnvCanvasBackdrop b = lnv_canvas_backdrop_default();
        ef_content(c, all);
        b.rect = lnv_rect(20.0f, 20.0f, 30.0f, 24.0f);
        if (k->second) lnv_canvas_draw_backdrop(c, &b);
        layer.bounds = lnv_rect(40.0f, 20.0f, 100.0f, 80.0f);
    }
    lnv_canvas_push_layer(c, &layer);
    ef_content(c, all);
    lnv_canvas_pop(c);
    if (k->which == 0) lnv_canvas_pop(c);
}

/* Where a layer ends, for its filters: without bounds at the clip, and never at the glass that was drawn before it. */
static void run_effects_ends(LnvGpuBackend backend)
{
    if (!sf_has_filters()) return;
    SfFx f;
    EfPair k;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (k.which = 0; k.which < 2; ++k.which) {
        unsigned char *want;
        k.second = true;
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), ef_draw_pair, &k));
        sf_read(&f);
        want = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
        if (want == NULL) break;
        memcpy(want, f.px, (size_t)SF_PITCH * SF_H);
        k.second = false;
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), ef_draw_pair, &k));
        sf_read(&f);
        sf_expect_near(&f, want, k.which == 0 ? "a layer without bounds" : "after glass", 1);
        free(want);
    }
    sf_destroy(&f);
}

static void ef_draw_wide(LnvCanvas *c, void *user)
{
    LnvCanvasLayer l = lnv_canvas_layer_default();
    LnvPaint p = lnv_paint_solid(lnv_color8(255u, 255u, 255u, 255u));
    LnvMat3 up = lnv_mat3_translate(-400.0f, 30.0f);   /* the right end of a bar that is 1000 wide; its middle lies at (0, 0) */
    l.bounds = lnv_rect(-500.0f, -20.0f, 1000.0f, 40.0f);
    l.filters = (const LnvFilterOp *)user;
    l.filter_count = 1u;
    lnv_canvas_push_transform(c, &up);
    lnv_canvas_push_layer(c, &l);
    lnv_canvas_fill_rect(c, l.bounds, &p);
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
}

static int ef_larger(int a, int b) { return a > b ? a : b; }

/* Trails run out beside the layer, they are not cut off. */
static void run_effects_trails(LnvGpuBackend backend)
{
    if (!sf_has_filters()) return;
    SfFx f;
    int i, x, y;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (i = 0; i < 2; ++i) {
        LnvFilterOp op = i == 0 ? lnv_effect_zoom_blur(lnv_vec2(0.0f, 0.0f), 0.2f) : lnv_effect_spin_blur(lnv_vec2(0.0f, 0.0f), 0.3f);
        int most = 0;
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), ef_draw_wide, &op));
        sf_read(&f);
        for (x = 104; i == 0 && x < SF_W; ++x) most = ef_larger(most, abs((int)sf_at(&f, x, 30)[3] - (int)sf_at(&f, x - 1, 30)[3]));
        for (y = 54; i == 1 && y < SF_H; ++y) most = ef_larger(most, abs((int)sf_at(&f, 80, y)[3] - (int)sf_at(&f, 80, y - 1)[3]));
        if (most > 25) lnv_test_failf(__FILE__, __LINE__, "%s blur: a step of %d", i == 0 ? "zoom" : "spin", most);
    }
    sf_destroy(&f);
}

/* Any number may come in: what comes out can be drawn. */
static void run_effects_any_number(LnvGpuBackend backend)
{
    if (!sf_has_filters()) return;
    static const float odd[] = {0.0f, -1.0f, 1.0f, 1e-30f, 0.4f, 300.0f, -5e8f, 3e38f, -3e38f};
    SfFx f;
    LnvGpuTexture tex;
    unsigned char map[EF_MAP * EF_MAP * 4];
    uint32_t i, k, seed = 12345u, rounds = (uint32_t)SF_ROUNDS(40, 8);
    const char *name;
    EfScene s = ef_scene(2, &name);
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    tex = ef_texture(&f, map);
    for (i = 0u; i < rounds; ++i) {
        float v[10];
        LnvFilterOp ops[EF_CASES];
        for (k = 0u; k < 10u; ++k) {
            seed = seed * 1664525u + 1013904223u;
            v[k] = (seed >> 16) % 11u < 9u ? odd[(seed >> 16) % 11u] : ((seed >> 16) % 11u == 9u ? (float)NAN : (float)INFINITY);
        }
        ops[0] = lnv_effect_directional_blur(v[0], v[1]);
        ops[1] = lnv_effect_zoom_blur(lnv_vec2(v[0], v[1]), v[2]);
        ops[2] = lnv_effect_spin_blur(lnv_vec2(v[0], v[1]), v[2]);
        ops[3] = lnv_effect_progressive_blur(lnv_vec2(v[0], v[1]), lnv_vec2(v[2], v[3]), v[4], v[5]);
        ops[4] = lnv_effect_displace(tex, v[0], v[1]);
        ops[5] = lnv_effect_convolve(i % 8u == 7u ? NULL : v, v[9], v[1]);
        ops[6] = lnv_effect_sharpen(v[0], v[1]);
        ops[7] = lnv_effect_bevel(v[0], v[1], v[2], v[3]);
        ops[8] = lnv_effect_vignette(v[0], v[1], v[2], lnv_color8(1u, 2u, 3u, 4u));
        ops[9] = lnv_effect_chromatic_aberration(v[0]);
        ops[10] = lnv_effect_pixelate(v[0]);
        ops[11] = lnv_effect_dots(v[0], v[1]);
        ops[12] = lnv_effect_scanlines(v[0], v[1]);
        ops[13] = lnv_effect_glitch(v[0], seed);
        ops[14] = lnv_effect_wave(v[0], v[1], v[2], v[3]);
        ops[15] = lnv_effect_ripple(lnv_vec2(v[0], v[1]), v[2], v[3], v[4], v[5]);
        ops[16] = lnv_effect_swirl(lnv_vec2(v[0], v[1]), v[2], v[3]);
        ops[17] = lnv_effect_hsl(v[0], v[1], v[2]);
        ops[18] = lnv_effect_chroma_key(lnv_color8(1u, 200u, 3u, 4u), v[0], v[1], v[2]);
        ops[19] = lnv_effect_luminance_to_alpha();
        ops[20] = lnv_effect_magnify(lnv_vec2(v[0], v[1]), lnv_vec2(v[2], v[3]), v[4], v[5]);
        ops[21] = lnv_effect_legible(lnv_color8(1u, 200u, 3u, 4u), lnv_color8((uint8_t)(i * 40u), 90u, 200u, 0u), v[0]);
        ops[22] = lnv_effect_magnify(lnv_vec2(v[0], v[1]), lnv_vec2(v[0], v[1]), v[2], v[3]);
        for (k = 0u; k < EF_CASES; ++k) {
            s.ops = &ops[k];
            s.count = 1u;
            if (sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), ef_draw, &s) != LNV_OK) {
                lnv_test_failf(__FILE__, __LINE__, "round %u, effect %u: %s", (unsigned)i, (unsigned)k, lnv_context_last_error(f.ctx));
            }
        }
    }
    lnv_gpu_texture_destroy(f.dev, tex);
    sf_destroy(&f);
}

/* ---- Filters of the application -------------------------------------------------------------------- */

static LnvFilterOp ef_own(const LnvFilterEffect *e, float mode, float outset, float a, float b)
{
    float p[6] = {0.0f};
    p[0] = mode;
    p[4] = a;
    p[5] = b;
    return lnv_filter_custom(e, outset, p, 6u);
}

/* The same with an edge that repeats, `box` in whole pixels. */
static void ef_moved_clamp(const EfImage *from, int dx, int dy, LnvRect box, unsigned char *out)
{
    int x, y, x0 = (int)box.x, y0 = (int)box.y, x1 = (int)(box.x + box.w) - 1, y1 = (int)(box.y + box.h) - 1;
    memset(out, 0, (size_t)SF_PITCH * SF_H);
    for (y = y0; y <= y1; ++y) {
        for (x = x0; x <= x1; ++x) {
            int fx = x + dx < x0 ? x0 : (x + dx > x1 ? x1 : x + dx), fy = y + dy < y0 ? y0 : (y + dy > y1 ? y1 : y + dy);
            memcpy(out + (size_t)y * SF_PITCH + (size_t)x * 4u, from->px + (size_t)fy * SF_PITCH + (size_t)fx * 4u, 4u);
        }
    }
}

/* The picture moved by whole pixels, from what was read back. */
static void ef_moved(const EfImage *from, int dx, int dy, unsigned char *out)
{
    int x, y;
    memset(out, 0, (size_t)SF_PITCH * SF_H);
    for (y = 0; y < SF_H; ++y) {
        for (x = 0; x < SF_W; ++x) {
            if (x + dx < 0 || y + dy < 0 || x + dx >= SF_W || y + dy >= SF_H) continue;
            memcpy(out + (size_t)y * SF_PITCH + (size_t)x * 4u, from->px + (size_t)(y + dy) * SF_PITCH + (size_t)(x + dx) * 4u, 4u);
        }
    }
}

static void ef_crop(unsigned char *px, LnvRect keep)
{
    int x, y;
    for (y = 0; y < SF_H; ++y) {
        for (x = 0; x < SF_W; ++x) {
            if (x < (int)keep.x || y < (int)keep.y || x >= (int)(keep.x + keep.w) || y >= (int)(keep.y + keep.h)) {
                memset(px + (size_t)y * SF_PITCH + (size_t)x * 4u, 0, 4u);
            }
        }
    }
}

/* A shader gets everything it may ask for: as far as the outset reaches, also beside the clip, beside the canvas and in every direction. */
static void run_custom_outset(LnvGpuBackend backend)
{
    if (!sf_has_filters()) return;
    static const int way[8][2] = {{12, 0}, {-12, 0}, {0, 12}, {0, -12}, {8, 8}, {-8, 8}, {30, -30}, {-41, 3}};
    SfFx f;
    const char *name;
    EfScene s = ef_scene(0, &name);
    EfImage plain;
    unsigned char *want = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    int i, clip;
    if (want == NULL) return;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        free(want);
        return;
    }
    if (ef_shoot(&f, &s, &plain)) {
        for (clip = 0; clip < 2; ++clip) {
            for (i = 0; i < 8; ++i) {
                int reach = abs(way[i][0]) > abs(way[i][1]) ? abs(way[i][0]) : abs(way[i][1]);
                LnvFilterOp op = ef_own(lnv_filter_effect_r2d_test_filter(), 1.0f, (float)reach, (float)way[i][0], (float)way[i][1]);
                if (i == 7) {   /* it does not say how far, but that it looks everywhere */
                    op.u.custom.outset = 41.0f;
                    op.u.custom.flags = LNV_FILTER_CUSTOM_WHOLE;
                }
                s.clip = clip != 0;
                s.ops = &op;
                s.count = 1u;
                LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), ef_draw, &s));
                sf_read(&f);
                ef_moved(&plain, way[i][0], way[i][1], want);
                if (clip != 0) ef_crop(want, ef_clip);
                if (!sf_expect_near(&f, want, "moved", 1)) printf("  by (%d, %d)%s\n", way[i][0], way[i][1], clip != 0 ? " with a clip" : "");
                op.u.custom.blur = 0.0f;
                op.u.custom.params[0] = 5.0f;   /* without a blur lnv_blurred() is lnv_source() */
                LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), ef_draw, &s));
                sf_read(&f);
                sf_expect_near(&f, want, "moved, from the other image", 1);
            }
        }
        free(plain.px);
    }
    free(want);
    sf_destroy(&f);
}

static void ef_draw_full(LnvCanvas *c, void *user)
{
    const EfScene *s = (const EfScene *)user;
    LnvCanvasLayer layer = lnv_canvas_layer_default();
    if (s->clip) lnv_canvas_push_clip_rect(c, ef_clip);
    layer.bounds = s->box;
    layer.filters = s->ops;
    layer.filter_count = s->count;
    lnv_canvas_push_layer(c, &layer);
    ef_content(c, lnv_rect(s->box.x - 20.0f, s->box.y - 15.0f, s->box.w + 40.0f, s->box.h + 30.0f));
    lnv_canvas_pop(c);
    if (s->clip) lnv_canvas_pop(c);
}

/* A picture that fills its box keeps the box, and its last pixels are found beside it: near, far away and in a blur. */
static void run_custom_clamp(LnvGpuBackend backend)
{
    if (!sf_has_filters()) return;
    static const int way[6][2] = {{9, 0}, {-9, 4}, {0, 17}, {3, -17}, {150, 90}, {-150, -90}};
    SfFx f;
    const char *name;
    EfScene s = ef_scene(0, &name);
    EfImage plain, soft;
    LnvFilterOp blur = lnv_filter_blur(3.0f);
    unsigned char *want = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    int i, k;
    plain.px = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    soft.px = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    if (want == NULL || plain.px == NULL || soft.px == NULL || !sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        free(want);
        free(plain.px);
        free(soft.px);
        return;
    }
    blur.u.blur.tile_mode = LNV_FILTER_TILE_CLAMP;
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), ef_draw_full, &s));
    sf_read(&f);
    memcpy(plain.px, f.px, (size_t)SF_PITCH * SF_H);
    s.ops = &blur;
    s.count = 1u;
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), ef_draw_full, &s));
    sf_read(&f);
    memcpy(soft.px, f.px, (size_t)SF_PITCH * SF_H);
    for (i = 0; i < 6; ++i) {
        for (k = 0; k < 4; ++k) {
            LnvFilterOp op = ef_own(lnv_filter_effect_r2d_test_filter(), 1.0f, 20.0f, (float)way[i][0], (float)way[i][1]);
            op.u.custom.flags = LNV_FILTER_CUSTOM_CLAMP | (i >= 4 ? LNV_FILTER_CUSTOM_WHOLE : 0u);
            if (k >= 2) {
                if (i >= 4) continue;   /* a blur has no pixels so far out: outset says how far */
                op.u.custom.params[0] = 5.0f;
                op.u.custom.blur = 3.0f;
            }
            s.clip = (k & 1) != 0;
            s.ops = &op;
            LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), ef_draw_full, &s));
            sf_read(&f);
            ef_moved_clamp(&plain, way[i][0], way[i][1], s.box, want);
            if (s.clip) ef_crop(want, ef_clip);
            if (k < 2) {
                if (!sf_expect_near(&f, want, "moved over a repeated edge", 1)) printf("  by (%d, %d)%s\n", way[i][0], way[i][1], s.clip ? " with a clip" : "");
            } else {   /* only where the place is inside: beside it a blur goes on */
                int x, y, c, wrong = 0;
                for (y = 27; y < 91; ++y) {
                    for (x = 35; x < 123; ++x) {
                        int fx = x + way[i][0], fy = y + way[i][1];
                        if (fx < 35 || fx >= 123 || fy < 27 || fy >= 91) continue;
                        if (s.clip && (x < 61 || x >= 98 || y < 40 || y >= 71)) continue;
                        for (c = 0; c < 4; ++c) wrong += abs((int)sf_at(&f, x, y)[c] - (int)soft.px[(size_t)fy * SF_PITCH + (size_t)fx * 4u + (size_t)c]) > 1;
                    }
                }
                if (wrong != 0) lnv_test_failf(__FILE__, __LINE__, "blurred, by (%d, %d): %d components", way[i][0], way[i][1], wrong);
            }
        }
    }
    free(want);
    free(plain.px);
    free(soft.px);
    sf_destroy(&f);
}

/* All passes, each on what the one before has made; in a chain at every place; with the opacity of the layer. */
static void run_custom_chain(LnvGpuBackend backend)
{
    if (!sf_has_filters()) return;
    SfFx f;
    const char *name;
    EfScene s = ef_scene(0, &name);
    EfImage a, b;
    int x, y;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    {
        LnvFilterOp op = ef_own(lnv_filter_effect_r2d_test_filter3(), 2.0f, 0.0f, 0.04f, 0.0f);   /* 0.04 + 0.08 + 0.12 */
        int k, wrong = 0;
        LNV_REQUIRE(ef_shoot(&f, &s, &a));
        s.ops = &op;
        s.count = 1u;
        LNV_REQUIRE(ef_shoot(&f, &s, &b));
        for (y = 0; y < SF_H; ++y) {
            for (x = 0; x < SF_W; ++x) {
                const unsigned char *p = a.px + (size_t)y * SF_PITCH + (size_t)x * 4u, *q = b.px + (size_t)y * SF_PITCH + (size_t)x * 4u;
                for (k = 0; k < 3; ++k) {
                    double v = p[k] + 0.24 * p[3];
                    if (v > p[3]) v = p[3];
                    if (fabs(v - q[k]) > 2.0) wrong++;
                }
                if (p[3] != q[3]) wrong++;
            }
        }
        LNV_CHECK(wrong == 0);
        free(a.px);
        free(b.px);
    }
    {
        /* Moving there and back around a blur is the blur. */
        LnvFilterOp ops[3], blur = lnv_filter_blur(2.5f);
        s.opacity = 0.6f;
        s.ops = &blur;
        s.count = 1u;
        LNV_REQUIRE(ef_shoot(&f, &s, &a));
        ops[0] = ef_own(lnv_filter_effect_r2d_test_filter(), 1.0f, 9.0f, 9.0f, -4.0f);
        ops[1] = blur;
        ops[2] = ef_own(lnv_filter_effect_r2d_test_filter(), 1.0f, 9.0f, -9.0f, 4.0f);
        s.ops = ops;
        s.count = 3u;
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), ef_draw, &s));
        sf_read(&f);
        sf_expect_near(&f, a.px, "a blur between two moves", 1);
        ops[0] = ef_own(lnv_filter_effect_r2d_test_filter(), 5.0f, 0.0f, 0.0f, 0.0f);   /* its own blur */
        ops[0].u.custom.outset = 8.0f;
        ops[0].u.custom.blur = 2.5f;
        s.count = 1u;
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), ef_draw, &s));
        sf_read(&f);
        sf_expect_near(&f, a.px, "lnv_blurred()", 1);
        free(a.px);
    }
    sf_destroy(&f);
}

typedef struct EfBox {
    EfScene s;
    bool backdrop;
    LnvRect glass;
} EfBox;

static void ef_draw_backdrop(LnvCanvas *c, void *user)
{
    const EfBox *b = (const EfBox *)user;
    LnvPaint p = lnv_paint_solid(lnv_color8(200u, 30u, 60u, 255u));
    LnvCanvasBackdrop d = lnv_canvas_backdrop_default();
    int i;
    ef_content(c, lnv_rect(0.0f, 0.0f, SF_W, SF_H));
    for (i = 0; i < 8; ++i) lnv_canvas_fill_rect(c, lnv_rect(0.0f, 4.0f + 15.0f * (float)i, 160.0f, 5.0f), &p);
    if (!b->backdrop) return;
    d.rect = b->glass;
    d.filters = b->s.ops;
    d.filter_count = b->s.count;
    lnv_canvas_draw_backdrop(c, &d);
}

/* Behind a pane of glass: only there, with the box of the glass, and the last pixels repeat where the canvas ends. */
static void run_custom_backdrop(LnvGpuBackend backend)
{
    if (!sf_has_filters()) return;
    SfFx f;
    EfBox b;
    LnvFilterOp op = ef_own(lnv_filter_effect_r2d_test_filter(), 1.0f, 12.0f, 12.0f, -7.0f);
    unsigned char *plain = (unsigned char *)malloc((size_t)SF_PITCH * SF_H), *want = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    int x, y;
    memset(&b, 0, sizeof(b));
    b.glass = lnv_rect(90.0f, 0.0f, 70.0f, 50.0f);
    b.s.ops = &op;
    b.s.count = 1u;
    if (plain == NULL || want == NULL || !sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        free(plain);
        free(want);
        return;
    }
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(90u, 120u, 200u, 255u), ef_draw_backdrop, &b));
    sf_read(&f);
    memcpy(plain, f.px, (size_t)SF_PITCH * SF_H);
    b.backdrop = true;
    memcpy(want, plain, (size_t)SF_PITCH * SF_H);
    for (y = 0; y < 50; ++y) {
        for (x = 90; x < 160; ++x) {
            int fx = x + 12 > 159 ? 159 : x + 12, fy = y - 7 < 0 ? 0 : y - 7;
            memcpy(want + (size_t)y * SF_PITCH + (size_t)x * 4u, plain + (size_t)fy * SF_PITCH + (size_t)fx * 4u, 4u);
        }
    }
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(90u, 120u, 200u, 255u), ef_draw_backdrop, &b));
    sf_read(&f);
    sf_expect_near(&f, want, "moved behind glass", 1);
    op.u.custom.params[0] = 4.0f;   /* shows the box */
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(90u, 120u, 200u, 255u), ef_draw_backdrop, &b));
    sf_read(&f);
    LNV_CHECK(abs((int)sf_at(&f, 91, 1)[0] - 5) <= 2 && abs((int)sf_at(&f, 91, 1)[1] - 8) <= 2);
    LNV_CHECK(abs((int)sf_at(&f, 124, 24)[0] - 126) <= 2 && abs((int)sf_at(&f, 124, 24)[1] - 125) <= 2);
    LNV_CHECK(abs((int)sf_at(&f, 124, 24)[2] - 64) <= 1);   /* one pixel per DIP, a quarter of it */
    LNV_CHECK(memcmp(sf_at(&f, 89, 24), plain + 24u * SF_PITCH + 89u * 4u, 4u) == 0);
    free(plain);
    free(want);
    sf_destroy(&f);
}

static void ef_draw_mask(LnvCanvas *c, void *user)
{
    const LnvFilterOp *op = (const LnvFilterOp *)user;
    LnvCanvasLayer content = lnv_canvas_layer_default(), mask = lnv_canvas_layer_default();
    LnvPaint sky = lnv_paint_solid(lnv_color8(60u, 120u, 240u, 255u)), p = lnv_paint_solid(lnv_color8(0u, 0u, 0u, 255u));
    content.bounds = mask.bounds = lnv_rect(20.0f, 20.0f, 120.0f, 80.0f);
    mask.blend = LNV_CANVAS_BLEND_DST_IN;
    mask.filters = op;
    mask.filter_count = 1u;
    lnv_canvas_push_layer(c, &content);
    lnv_canvas_fill_rect(c, content.bounds, &sky);
    lnv_canvas_push_blend_layer(c, &mask);
    if (op->kind == LNV_FILTER_CUSTOM) lnv_canvas_fill_rect(c, mask.bounds, &p);   /* black hides */
    p.color = lnv_color8(255u, 255u, 255u, 255u);
    lnv_canvas_fill_rect(c, lnv_rect(40.0f, 40.0f, 40.0f, 40.0f), &p);
    p.color = lnv_color8(128u, 128u, 128u, 255u);
    if (op->kind == LNV_FILTER_CUSTOM) lnv_canvas_fill_rect(c, lnv_rect(100.0f, 40.0f, 30.0f, 40.0f), &p);
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
}

/* The masks of the guide: by brightness, and with a soft edge. */
static void run_effects_masks(LnvGpuBackend backend)
{
    if (!sf_has_filters()) return;
    SfFx f;
    LnvFilterOp op = lnv_effect_luminance_to_alpha();
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), ef_draw_mask, &op));
    sf_read(&f);
    LNV_CHECK(sf_at(&f, 60, 60)[2] == 240u && sf_at(&f, 60, 60)[3] == 255u);
    LNV_CHECK(abs((int)sf_at(&f, 115, 60)[3] - 128) <= 1 && abs((int)sf_at(&f, 115, 60)[2] - 120) <= 2);
    LNV_CHECK_EQ_U64(sf_at(&f, 30, 30)[3], 0u);
    op = lnv_filter_blur(3.0f);
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), ef_draw_mask, &op));
    sf_read(&f);
    LNV_CHECK_EQ_U64(sf_at(&f, 60, 60)[3], 255u);
    LNV_CHECK(sf_at(&f, 40, 60)[3] > 120u && sf_at(&f, 40, 60)[3] < 165u && sf_at(&f, 36, 60)[3] > 5u);
    LNV_CHECK_EQ_U64(sf_at(&f, 25, 25)[3], 0u);
    sf_destroy(&f);
}

/* In a target that stores linear light the shader works on the same numbers, and what it returns looks the same. */
static void run_custom_linear(LnvGpuBackend backend)
{
    if (!sf_has_filters()) return;
    SfFx f[2];
    const char *name;
    EfScene s = ef_scene(0, &name);
    EfCase cases[EF_CASES];
    static const char *const names[] = {"hsl", "vignette", "scanlines", "chroma_key", "convolve"};
    uint32_t i, k, n = ef_cases(cases, s.box);
    EfImage a, b, src, lin;
    if (!sf_init(&f[0], backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    if (!sf_init(&f[1], backend, LNV_GPU_FORMAT_RGBA8_UNORM_SRGB)) {
        sf_destroy(&f[0]);
        return;
    }
    LNV_REQUIRE(ef_shoot(&f[0], &s, &src) && ef_shoot(&f[1], &s, &lin));
    s.count = 1u;
    for (i = 0u; i < n; ++i) {
        int x, y, wrong = 0;
        for (k = 0u; k < 5u && strcmp(names[k], cases[i].name) != 0; ++k) {}
        if (k == 5u) continue;
        s.ops = &cases[i].op;
        LNV_REQUIRE(ef_shoot(&f[0], &s, &a) && ef_shoot(&f[1], &s, &b));
        for (y = 2; y < SF_H - 2; ++y) {
            for (x = 2; x < SF_W - 2; ++x) {
                bool solid = true;
                int dx, dy, c;
                for (dy = -1; dy <= 1; ++dy) {
                    for (dx = -1; dx <= 1; ++dx) {   /* where something is translucent, the two targets already differ in the content */
                        size_t at = (size_t)(y + dy) * SF_PITCH + (size_t)(x + dx) * 4u;
                        for (c = 0; c < 3; ++c) solid = solid && abs((int)src.px[at + (size_t)c] - (int)lin.px[at + (size_t)c]) <= 1;
                        solid = solid && src.px[at + 3u] == 255u;
                    }
                }
                if (!solid || a.px[(size_t)y * SF_PITCH + (size_t)x * 4u + 3u] != 255u) continue;   /* mixed with empty: premultiplied in another space */
                for (c = 0; c < 4; ++c) {
                    if (abs((int)a.px[(size_t)y * SF_PITCH + (size_t)x * 4u + (size_t)c] - (int)b.px[(size_t)y * SF_PITCH + (size_t)x * 4u + (size_t)c]) > 3) wrong++;
                }
            }
        }
        if (wrong > 30) lnv_test_failf(__FILE__, __LINE__, "%s: %d components differ in a linear target", cases[i].name, wrong);
        free(a.px);
        free(b.px);
    }
    free(src.px);
    free(lin.px);
    sf_destroy(&f[0]);
    sf_destroy(&f[1]);
}

static void ef_draw_after(LnvCanvas *c, void *user)
{
    LnvPaint p = lnv_paint_solid(lnv_color8(200u, 100u, 50u, 255u));
    ef_draw(c, user);
    lnv_canvas_fill_rect(c, lnv_rect(0.0f, 0.0f, 10.0f, 10.0f), &p);
}

/* What cannot be drawn is said, and costs that layer and nothing else. */
static void run_custom_validation(LnvGpuBackend backend)
{
    SfFx f;
    const char *name;
    EfScene s = ef_scene(0, &name);
    LnvGpuTexture tex;
    unsigned char map[EF_MAP * EF_MAP * 4];
    int i;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    tex = ef_texture(&f, map);
    for (i = 0; i < 18; ++i) {
        LnvFilterEffect e = *lnv_filter_effect_r2d_test_filter();
        LnvGpuShaderDesc other = e.fragment[0];
        LnvFilterOp op = ef_own(&e, 1.0f, 4.0f, 3.0f, 0.0f);
        LnvResult want = LNV_ERR_INVALID_ARGUMENT, got;
        switch (i) {
        case 0: op.u.custom.effect = NULL; break;
        case 1: e.size = 4u; break;
        case 2: e.fragment = NULL; break;
        case 3: e.fragment_count = 0u; break;
        case 4: e.passes = 0u; break;
        case 5: e.passes = 5u; break;
        case 6: op.u.custom.outset = -1.0f; break;
        case 7: op.u.custom.outset = 257.0f; break;
        case 8: op.u.custom.outset = (float)NAN; break;
        case 9: op.u.custom.blur = -0.5f; break;
        case 10: op.u.custom.blur = (float)INFINITY; break;
        case 11: op.u.custom.params[15] = (float)NAN; break;
        case 12: op.u.custom.flags = 4u; break;
        case 13:
            op.u.custom.texture = tex;
            op.u.custom.blur = 1.0f;
            break;
        case 14:
            other.format = 77u;
            e.fragment = &other;
            e.fragment_count = 1u;
            want = LNV_ERR_UNSUPPORTED;
            break;
        case 15:
            op.u.custom.texture = f.rt;   /* cannot be sampled */
            break;
        case 16: op.u.custom.internal = NULL; break;   /* filled in by hand */
        default: op.flags = 1u; break;
        }
        s.ops = &op;
        s.count = 1u;
        got = sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), ef_draw_after, &s);
        if (got != want) lnv_test_failf(__FILE__, __LINE__, "case %d: %s", i, lnv_result_name(got));
        sf_read(&f);
        LNV_CHECK_EQ_U64(sf_at(&f, 50, 40)[3], 0u);     /* as with every layer that cannot be opened */
        LNV_CHECK_EQ_U64(sf_at(&f, 5, 5)[0], 200u);
    }
    f.warnings = 0;
    lnv_gpu_texture_destroy(f.dev, tex);
    sf_destroy(&f);
}

static uint32_t ef_refused;

static void ef_log_refused(void *user, const LnvLogRecord *rec)
{
    LNV_UNUSED(user);
    if (rec->message != NULL && strstr(rec->message, "was refused") != NULL) ef_refused++;
}

/* An effect that the driver does not take: the picture is there without it, and the next frame as well. */
static void run_custom_broken_shader(LnvGpuBackend backend)
{
    if (!sf_has_filters()) return;
    static const uint32_t junk[16] = {0x43425844u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u, 11u, 12u, 13u, 14u, 15u};
    SfFx f;
    const char *name;
    EfScene s = ef_scene(0, &name);
    EfImage plain;
    LnvGpuShaderDesc code[EF_FORMATS];
    LnvFilterEffect e = *lnv_filter_effect_r2d_test_filter();
    LnvFilterOp op;
    uint32_t i;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    LNV_REQUIRE(e.fragment_count <= EF_FORMATS);
    LNV_REQUIRE(ef_shoot(&f, &s, &plain));
    for (i = 0u; i < e.fragment_count; ++i) {
        code[i] = e.fragment[i];
        code[i].code = junk;
        code[i].code_size = sizeof(junk);
    }
    e.fragment = code;
    op = ef_own(&e, 1.0f, 4.0f, 3.0f, 0.0f);
    s.ops = &op;
    s.count = 1u;
    f.sink.write = ef_log_refused;
    ef_refused = 0u;
    for (i = 0u; i < 2u; ++i) {
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), ef_draw, &s));
        sf_read(&f);
        sf_expect_near(&f, plain.px, "a shader that is refused", 0);
    }
    LNV_CHECK_EQ_U64(ef_refused, 1u);      /* said once, and not tried again */
    f.warnings = 0;
    free(plain.px);
    sf_destroy(&f);
}

typedef struct EfMany {
    LnvFilterEffect e[70];
    uint32_t count;
} EfMany;

static void ef_draw_many(LnvCanvas *c, void *user)
{
    const EfMany *m = (const EfMany *)user;
    LnvPaint p = lnv_paint_solid(lnv_color8(80u, 80u, 80u, 255u));
    uint32_t i;
    for (i = 0u; i < m->count; ++i) {
        LnvCanvasLayer layer = lnv_canvas_layer_default();
        LnvFilterOp op = ef_own(&m->e[i], 2.0f, 0.0f, (float)(i % 5u) * 0.1f, 0.0f);
        LnvRect at = lnv_rect((float)(i % 10u) * 16.0f, (float)(i / 10u) * 16.0f, 12.0f, 12.0f);
        layer.bounds = at;
        layer.filters = &op;
        layer.filter_count = 1u;
        lnv_canvas_push_layer(c, &layer);
        lnv_canvas_fill_rect(c, at, &p);
        lnv_canvas_pop(c);
    }
}

/* Many effects in one frame: the list of them grows while the first ones wait to be drawn. */
static void run_custom_many(LnvGpuBackend backend)
{
    if (!sf_has_filters()) return;
    SfFx f;
    static EfMany m;
    uint32_t i, round;
    m.count = 70u;
    for (i = 0u; i < m.count; ++i) m.e[i] = *lnv_filter_effect_r2d_test_filter();
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (round = 0u; round < 2u; ++round) {
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), ef_draw_many, &m));
        sf_read(&f);
        for (i = 0u; i < m.count; ++i) {
            int want = 80 + (int)((float)(i % 5u) * 25.5f + 0.5f), got = sf_at(&f, (int)(i % 10u) * 16 + 6, (int)(i / 10u) * 16 + 6)[0];
            if (abs(want - got) > 1) lnv_test_failf(__FILE__, __LINE__, "effect %u: %d instead of %d", (unsigned)i, got, want);
        }
    }
    sf_destroy(&f);
}

/* Without memory in every place, and after the device was lost: the next picture is right again. */
static void run_effects_oom(LnvGpuBackend backend)
{
    if (!sf_has_filters()) return;
    unsigned char *want = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    unsigned char map[EF_MAP * EF_MAP * 4];
    SfFx f;
    const char *name;
    EfScene s = ef_scene(0, &name);
    LnvFilterOp ops[4];
    LnvGpuTexture tex;
    int i;
    if (want == NULL || !sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        free(want);
        return;
    }
    tex = ef_texture(&f, map);
    ops[0] = lnv_effect_progressive_blur(lnv_vec2(35.0f, 27.0f), lnv_vec2(123.0f, 91.0f), 0.0f, 6.0f);
    ops[1] = lnv_effect_zoom_blur(lnv_vec2(70.0f, 60.0f), 0.1f);
    ops[2] = lnv_effect_displace(tex, 6.0f, 5.0f);
    ops[3] = ef_own(lnv_filter_effect_r2d_test_filter(), 1.0f, 8.0f, 3.0f, 0.0f);
    s.ops = ops;
    s.count = 4u;
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255u, 255u, 255u, 255u), ef_draw, &s));
    sf_read(&f);
    memcpy(want, f.px, (size_t)SF_PITCH * SF_H);
    for (i = 0; i < 400; i += sf_failure_step(backend, 23)) {
        LnvResult r;
        bool whole;
        lnv_render2d_destroy(f.r2d);
        f.r2d = NULL;
        LNV_REQUIRE(lnv_render2d_create(f.dev, NULL, &f.r2d) == LNV_OK);
        lnv_tracking_allocator_fail_after(&f.tracker, i);
        r = sf_render(&f, 1.0f, lnv_color8(255u, 255u, 255u, 255u), ef_draw, &s);
        lnv_tracking_allocator_fail_after(&f.tracker, -1);
        whole = sf_whole(&f, r);
        if (r != LNV_OK && r != LNV_ERR_OUT_OF_MEMORY) lnv_test_failf(__FILE__, __LINE__, "allocation %d: %d", i, (int)r);
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255u, 255u, 255u, 255u), ef_draw, &s));
        sf_read(&f);
        sf_expect_same(&f, want, "after allocation");
        if (whole) break;
    }
    LNV_CHECK(i > 10 && i < 400);
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
    LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
    s.count = 2u;   /* what was in the texture is the application's */
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255u, 255u, 255u, 255u), ef_draw, &s));
    sf_read(&f);
    memcpy(want, f.px, (size_t)SF_PITCH * SF_H);
    lnv_render2d_destroy(f.r2d);
    f.r2d = NULL;
    LNV_REQUIRE(lnv_render2d_create(f.dev, NULL, &f.r2d) == LNV_OK);
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255u, 255u, 255u, 255u), ef_draw, &s));
    sf_read(&f);
    sf_expect_same(&f, want, "after the loss of the device");
    lnv_gpu_texture_destroy(f.dev, tex);
    sf_destroy(&f);
    free(want);
}

#define DEFINE_EFFECT_SUITE(name, backend_enum)                                                      \
    static void ef_##name##_match(void) { run_effects_match(backend_enum, 0); }                      \
    static void ef_##name##_match_scaled(void) { run_effects_match(backend_enum, 1); }               \
    static void ef_##name##_match_turned(void) { run_effects_match(backend_enum, 2); }               \
    static void ef_##name##_match_clipped(void) { run_effects_match(backend_enum, 3); }              \
    static void ef_##name##_nothing(void) { run_effects_nothing(backend_enum); }                     \
    static void ef_##name##_any_number(void) { run_effects_any_number(backend_enum); }               \
    static void ef_##name##_masks(void) { run_effects_masks(backend_enum); }                         \
    static void ef_##name##_single(void) { run_effects_single(backend_enum); }                       \
    static void ef_##name##_trails(void) { run_effects_trails(backend_enum); }                       \
    static void ef_##name##_ends(void) { run_effects_ends(backend_enum); }                           \
    static void ef_##name##_outset(void) { run_custom_outset(backend_enum); }                        \
    static void ef_##name##_clamp(void) { run_custom_clamp(backend_enum); }                          \
    static void ef_##name##_chain(void) { run_custom_chain(backend_enum); }                          \
    static void ef_##name##_backdrop(void) { run_custom_backdrop(backend_enum); }                    \
    static void ef_##name##_linear(void) { run_custom_linear(backend_enum); }                        \
    static void ef_##name##_validation(void) { run_custom_validation(backend_enum); }                \
    static void ef_##name##_broken(void) { run_custom_broken_shader(backend_enum); }                 \
    static void ef_##name##_many(void) { run_custom_many(backend_enum); }                            \
    static void ef_##name##_oom(void) { run_effects_oom(backend_enum); }                             \
    LNV_TEST_SUITE(render2d_effects_##name) = {                                                      \
        {"render2d." #name ".effects_match", ef_##name##_match},                                     \
        {"render2d." #name ".effects_match_scaled", ef_##name##_match_scaled},                       \
        {"render2d." #name ".effects_match_turned", ef_##name##_match_turned},                       \
        {"render2d." #name ".effects_match_clipped", ef_##name##_match_clipped},                     \
        {"render2d." #name ".effects_nothing", ef_##name##_nothing},                                 \
        {"render2d." #name ".effects_any_number", ef_##name##_any_number},                           \
        {"render2d." #name ".effects_masks", ef_##name##_masks},                                     \
        {"render2d." #name ".effects_single_numbers", ef_##name##_single},                           \
        {"render2d." #name ".effects_trails", ef_##name##_trails},                                   \
        {"render2d." #name ".effects_ends", ef_##name##_ends},                                       \
        {"render2d." #name ".effects_own_outset", ef_##name##_outset},                               \
        {"render2d." #name ".effects_own_clamp", ef_##name##_clamp},                                 \
        {"render2d." #name ".effects_own_chain", ef_##name##_chain},                                 \
        {"render2d." #name ".effects_own_backdrop", ef_##name##_backdrop},                           \
        {"render2d." #name ".effects_own_linear", ef_##name##_linear},                               \
        {"render2d." #name ".effects_own_validation", ef_##name##_validation},                       \
        {"render2d." #name ".effects_own_broken_shader", ef_##name##_broken},                        \
        {"render2d." #name ".effects_own_many", ef_##name##_many},                                   \
        {"render2d." #name ".effects_without_memory", ef_##name##_oom},                              \
    };                                                                                               \
    LNV_TEST_SUITE_COUNT(render2d_effects_##name);

#if defined(LNV_TEST_D3D11)
DEFINE_EFFECT_SUITE(d3d11, LNV_GPU_BACKEND_D3D11)
#endif
#if defined(LNV_TEST_D3D12)
DEFINE_EFFECT_SUITE(d3d12, LNV_GPU_BACKEND_D3D12)
#endif
#if defined(LNV_TEST_VULKAN)
DEFINE_EFFECT_SUITE(vulkan, LNV_GPU_BACKEND_VULKAN)
#endif
#if defined(LNV_TEST_METAL)
DEFINE_EFFECT_SUITE(metal, LNV_GPU_BACKEND_METAL)
#endif
#if defined(LNV_TEST_GLES3)
DEFINE_EFFECT_SUITE(gles3, LNV_GPU_BACKEND_GLES3)
#endif
