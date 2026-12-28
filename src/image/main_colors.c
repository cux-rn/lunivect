/*
 * Lunivect Image - the main colours of a picture, and an accent colour from them (RFC-0049 §5).
 * SPDX-License-Identifier: MIT
 *
 * No decoder and no heap; about 80 KB of stack. At most 128 x 128 pixels are looked at. They are counted in cells of Oklab, the fullest
 * cells that are 0.12 apart are where 8 rounds of k-means begin, and results closer than 0.08 are one.
 *
 * Every machine has to give the same colours, and compilers may round a * b + c once or twice. So only the way from sRGB to Oklab and
 * back is floating point; between them everything is counted in whole 1/65536, where that last bit does not show.
 */
#include "lunivect/image.h"

#include <math.h>
#include <string.h>

#define LNV_MC_SAMPLES_ 128u            /* in each direction */
#define LNV_MC_SLOTS_ 8192u             /* a power of two, more than twice as many as there are cells inside of sRGB (3,715) */
#define LNV_MC_MAX_CELLS_ 4096u
#define LNV_MC_MAX_COLORS_ 16u
#define LNV_MC_ONE_ 65536.0
#define LNV_MC_SEED_APART_ 7864         /* 0.12 */
#define LNV_MC_SAME_ 5243               /* 0.08 */

typedef struct LnvMcOklab_ {
    double l, a, b;
} LnvMcOklab_;

typedef struct LnvMcPoint_ {
    int32_t l, a, b;                    /* 1/65536 */
} LnvMcPoint_;

typedef struct LnvMcCell_ {
    LnvMcPoint_ at;                     /* the sum of its pixels, then their mean */
    uint16_t key, count;
} LnvMcCell_;

typedef struct LnvMcCluster_ {
    LnvMcPoint_ at;
    uint32_t count;
} LnvMcCluster_;

static double lnv_mc_srgb_to_lin_(uint8_t v)
{
    double u = (double)v / 255.0;
    return u <= 0.04045 ? (u / 12.92) : pow((u + 0.055) / 1.055, 2.4);
}

static uint8_t lnv_mc_lin_to_srgb_(double c)
{
    if (c <= 0.0) return 0u;
    if (c >= 1.0) return 255u;
    c = c <= 0.0031308 ? (12.92 * c) : (1.055 * pow(c, 1.0 / 2.4) - 0.055);
    return (uint8_t)(c * 255.0 + 0.5);
}

/* Not cbrt(): its last bits are different from one C library to the next, and it is slower. Good to 1e-9. */
static double lnv_mc_cbrt_(double x)
{
    double scale = 1.0, y;
    if (x <= 0.0) return 0.0;
    for (; x < 0.125; x *= 8.0) scale *= 0.5;
    y = ((0.59212515 * x - 1.3856879) * x + 1.45793371) * x + 0.34087261;   /* 0.5 % off between 1/8 and 1 */
    y = (2.0 * y + x / (y * y)) / 3.0;
    y = (2.0 * y + x / (y * y)) / 3.0;
    return y * scale;
}

static LnvMcOklab_ lnv_mc_lin_to_oklab_(double r, double g, double b)
{
    double l_ = lnv_mc_cbrt_(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b);
    double m_ = lnv_mc_cbrt_(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b);
    double s_ = lnv_mc_cbrt_(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b);
    LnvMcOklab_ out;
    out.l = 0.2104542553 * l_ + 0.7936177850 * m_ - 0.0040720468 * s_;
    out.a = 1.9779984951 * l_ - 2.4285922050 * m_ + 0.4505937099 * s_;
    out.b = 0.0259040371 * l_ + 0.7827717662 * m_ - 0.8086757660 * s_;
    return out;
}

static LnvColor8 lnv_mc_oklab_to_srgb_(LnvMcOklab_ c)
{
    double l_ = c.l + 0.3963377774 * c.a + 0.2158037573 * c.b;
    double m_ = c.l - 0.1055613458 * c.a - 0.0638541728 * c.b;
    double s_ = c.l - 0.0894841775 * c.a - 1.2914855480 * c.b;
    double l = l_ * l_ * l_;
    double m = m_ * m_ * m_;
    double s = s_ * s_ * s_;
    double r = +4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s;
    double g = -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s;
    double b = -0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s;
    return lnv_color8(lnv_mc_lin_to_srgb_(r), lnv_mc_lin_to_srgb_(g), lnv_mc_lin_to_srgb_(b), 255u);
}

static int32_t lnv_mc_fixed_(double v)
{
    return (int32_t)floor(v * LNV_MC_ONE_ + 0.5);
}

static int32_t lnv_mc_mean_(int64_t sum, uint32_t count)
{
    int64_t half = (int64_t)(count / 2u);
    return (int32_t)((sum >= 0 ? sum + half : sum - half) / (int64_t)count);
}

static int64_t lnv_mc_dist2_(LnvMcPoint_ x, LnvMcPoint_ y)
{
    int64_t dl = x.l - y.l, da = x.a - y.a, db = x.b - y.b;
    return dl * dl + da * da + db * db;
}

static uint32_t lnv_mc_clamp31_(int32_t v)
{
    return v < 0 ? 0u : v > 31 ? 31u : (uint32_t)v;
}

/* 32 steps of L from 0 to 1, and of a and b from -0.4 to 0.4. Grey is in the middle of a step of a and b, not between two. */
static uint16_t lnv_mc_key_(LnvMcPoint_ p)
{
    uint32_t l = lnv_mc_clamp31_(p.l / 2048);
    uint32_t a = lnv_mc_clamp31_(((p.a + 26214) * 40 + 32768) / 65536);
    uint32_t b = lnv_mc_clamp31_(((p.b + 26214) * 40 + 32768) / 65536);
    return (uint16_t)(l << 10 | a << 5 | b);
}

/* Counts the pixels in `cells`; returns how many of these there are. */
static uint32_t lnv_mc_count_(const uint8_t *rgba, uint32_t width, uint32_t height, size_t stride, LnvMcCell_ *cells, uint32_t *out_total)
{
    double lin[256];
    uint16_t slots[LNV_MC_SLOTS_];      /* 1 + the cell */
    const uint32_t step_x = (width - 1u) / LNV_MC_SAMPLES_ + 1u, step_y = (height - 1u) / LNV_MC_SAMPLES_ + 1u;
    const uint32_t nx = (width - 1u) / step_x + 1u, ny = (height - 1u) / step_y + 1u;
    uint32_t used = 0u, total = 0u, i, ix, iy;
    LnvMcPoint_ at = {0, 0, 0};
    const uint8_t *last = NULL;         /* neighbours are often the same */

    for (i = 0u; i < 256u; ++i) lin[i] = lnv_mc_srgb_to_lin_((uint8_t)i);
    memset(slots, 0, sizeof(slots));
    for (iy = 0u; iy < ny; ++iy) {
        const uint8_t *row = rgba + (size_t)(iy * step_y) * stride;
        for (ix = 0u; ix < nx; ++ix) {
            const uint8_t *p = row + (size_t)(ix * step_x) * 4u;
            uint32_t slot;
            uint16_t key;
            LnvMcCell_ *c;
            if (p[3] < 128u) continue;
            if (last == NULL || memcmp(last, p, 3u) != 0) {
                LnvMcOklab_ lab = lnv_mc_lin_to_oklab_(lin[p[0]], lin[p[1]], lin[p[2]]);
                at.l = lnv_mc_fixed_(lab.l);
                at.a = lnv_mc_fixed_(lab.a);
                at.b = lnv_mc_fixed_(lab.b);
                last = p;
            }
            key = lnv_mc_key_(at);
            slot = (key * 2654435761u) >> 19;
            while (slots[slot] != 0u && cells[slots[slot] - 1u].key != key) slot = (slot + 1u) & (LNV_MC_SLOTS_ - 1u);
            if (slots[slot] == 0u) {
                if (used == LNV_MC_MAX_CELLS_) continue;
                memset(&cells[used], 0, sizeof(cells[used]));
                cells[used].key = key;
                slots[slot] = (uint16_t)++used;
            }
            c = &cells[slots[slot] - 1u];   /* at most 16,384 pixels, each at most 65,536: the sums fit */
            c->at.l += at.l;
            c->at.a += at.a;
            c->at.b += at.b;
            c->count++;
            total++;
        }
    }
    for (i = 0u; i < used; ++i) {
        cells[i].at.l = lnv_mc_mean_(cells[i].at.l, cells[i].count);
        cells[i].at.a = lnv_mc_mean_(cells[i].at.a, cells[i].count);
        cells[i].at.b = lnv_mc_mean_(cells[i].at.b, cells[i].count);
    }
    *out_total = total;
    return used;
}

/* The fullest cell that is far enough from the clusters there are, of two equal ones that with the lower key; -1: none. */
static int lnv_mc_next_seed_(const LnvMcCell_ *cells, uint32_t used, const LnvMcCluster_ *clusters, uint32_t k)
{
    int best = -1;
    uint32_t i, j;
    for (i = 0u; i < used; ++i) {
        if (best >= 0 && (cells[i].count < cells[best].count || (cells[i].count == cells[best].count && cells[i].key > cells[best].key))) continue;
        for (j = 0u; j < k; ++j) {
            if (lnv_mc_dist2_(cells[i].at, clusters[j].at) < (int64_t)LNV_MC_SEED_APART_ * LNV_MC_SEED_APART_) break;
        }
        if (j == k) best = (int)i;
    }
    return best;
}

/* Gives each cell to the nearest cluster, and puts the clusters into the middle of their cells. */
static void lnv_mc_round_(const LnvMcCell_ *cells, uint32_t used, LnvMcCluster_ *clusters, uint32_t k)
{
    int64_t sums[LNV_MC_MAX_COLORS_][3];
    uint32_t i, j;
    memset(sums, 0, sizeof(sums));
    for (j = 0u; j < k; ++j) clusters[j].count = 0u;
    for (i = 0u; i < used; ++i) {
        uint32_t near = 0u;
        int64_t d = lnv_mc_dist2_(cells[i].at, clusters[0].at);
        for (j = 1u; j < k; ++j) {
            const int64_t e = lnv_mc_dist2_(cells[i].at, clusters[j].at);
            if (e < d) {
                d = e;
                near = j;
            }
        }
        clusters[near].count += cells[i].count;
        sums[near][0] += (int64_t)cells[i].at.l * cells[i].count;
        sums[near][1] += (int64_t)cells[i].at.a * cells[i].count;
        sums[near][2] += (int64_t)cells[i].at.b * cells[i].count;
    }
    for (j = 0u; j < k; ++j) {
        if (clusters[j].count == 0u) continue;
        clusters[j].at.l = lnv_mc_mean_(sums[j][0], clusters[j].count);
        clusters[j].at.a = lnv_mc_mean_(sums[j][1], clusters[j].count);
        clusters[j].at.b = lnv_mc_mean_(sums[j][2], clusters[j].count);
    }
}

/* Makes one of the two nearest clusters if they are too near, or takes one without pixels out. False: there was nothing to do. */
static bool lnv_mc_merge_(LnvMcCluster_ *clusters, uint32_t k)
{
    int64_t nearest = (int64_t)LNV_MC_SAME_ * LNV_MC_SAME_;
    uint32_t i, j, into = 0u, gone = k;
    for (j = 0u; j < k && gone == k; ++j) {
        if (clusters[j].count == 0u) into = gone = j;
    }
    for (i = 0u; i < k && into != gone; ++i) {
        for (j = i + 1u; j < k; ++j) {
            const int64_t d = lnv_mc_dist2_(clusters[i].at, clusters[j].at);
            if (d < nearest) {
                nearest = d;
                into = i;
                gone = j;
            }
        }
    }
    if (gone == k) return false;
    if (into != gone) {
        LnvMcCluster_ *a = &clusters[into];
        const LnvMcCluster_ *b = &clusters[gone];
        const uint32_t count = a->count + b->count;
        a->at.l = lnv_mc_mean_((int64_t)a->at.l * a->count + (int64_t)b->at.l * b->count, count);
        a->at.a = lnv_mc_mean_((int64_t)a->at.a * a->count + (int64_t)b->at.a * b->count, count);
        a->at.b = lnv_mc_mean_((int64_t)a->at.b * a->count + (int64_t)b->at.b * b->count, count);
        a->count = count;
    }
    memmove(&clusters[gone], &clusters[gone + 1u], (k - gone - 1u) * sizeof(*clusters));
    return true;
}

/* Whether `x` comes before `y`: the larger one, and of two equal ones the darker. */
static bool lnv_mc_before_(const LnvMcCluster_ *x, const LnvMcCluster_ *y)
{
    if (x->count != y->count) return x->count > y->count;
    if (x->at.l != y->at.l) return x->at.l < y->at.l;
    if (x->at.a != y->at.a) return x->at.a < y->at.a;
    return x->at.b < y->at.b;
}

LnvResult lnv_image_main_colors(const uint8_t *rgba, uint32_t width, uint32_t height, uint32_t stride,
                                LnvImageColor *out_colors, uint32_t max_colors, uint32_t *out_count)
{
    LnvMcCell_ cells[LNV_MC_MAX_CELLS_];
    LnvMcCluster_ clusters[LNV_MC_MAX_COLORS_];
    uint32_t used, total = 0u, k = 0u, i, j;

    if (out_count == NULL) return LNV_ERR_INVALID_ARGUMENT;
    *out_count = 0u;
    if (out_colors == NULL || max_colors < 1u || max_colors > LNV_MC_MAX_COLORS_) return LNV_ERR_INVALID_ARGUMENT;
    if (width == 0u || height == 0u) return LNV_OK;
    if (rgba == NULL || (uint64_t)stride < (uint64_t)width * 4u) return LNV_ERR_INVALID_ARGUMENT;

    used = lnv_mc_count_(rgba, width, height, stride, cells, &total);
    if (used == 0u) return LNV_OK;
    while (k < max_colors) {
        const int seed = lnv_mc_next_seed_(cells, used, clusters, k);
        if (seed < 0) break;
        clusters[k].at = cells[seed].at;
        clusters[k++].count = 0u;
    }
    for (i = 0u; i < 8u; ++i) lnv_mc_round_(cells, used, clusters, k);
    while (lnv_mc_merge_(clusters, k)) k--;

    for (i = 1u; i < k; ++i) {
        const LnvMcCluster_ c = clusters[i];
        for (j = i; j > 0u && lnv_mc_before_(&c, &clusters[j - 1u]); --j) clusters[j] = clusters[j - 1u];
        clusters[j] = c;
    }
    for (i = 0u; i < k; ++i) {
        LnvMcOklab_ lab;
        lab.l = clusters[i].at.l / LNV_MC_ONE_;
        lab.a = clusters[i].at.a / LNV_MC_ONE_;
        lab.b = clusters[i].at.b / LNV_MC_ONE_;
        out_colors[i].color = lnv_mc_oklab_to_srgb_(lab);
        out_colors[i].share = (float)((double)clusters[i].count / (double)total);
    }
    *out_count = k;
    return LNV_OK;
}

/* As WCAG 2 has it, 1 to 21. */
static double lnv_mc_contrast_(LnvColor8 x, LnvColor8 y)
{
    double a = 0.2126 * lnv_mc_srgb_to_lin_(x.r) + 0.7152 * lnv_mc_srgb_to_lin_(x.g) + 0.0722 * lnv_mc_srgb_to_lin_(x.b);
    double b = 0.2126 * lnv_mc_srgb_to_lin_(y.r) + 0.7152 * lnv_mc_srgb_to_lin_(y.g) + 0.0722 * lnv_mc_srgb_to_lin_(y.b);
    return a > b ? (a + 0.05) / (b + 0.05) : (b + 0.05) / (a + 0.05);
}

/* Goes from `c` to the lightness `end` (0 or 1) as far as it takes for 3:1. Returns how far that was; 2: it takes more. */
static double lnv_mc_reach_(LnvMcOklab_ c, double end, LnvColor8 background, LnvColor8 *out)
{
    const double start = c.l;
    double too_near = start, enough = end;
    int i;
    c.l = end;
    *out = lnv_mc_oklab_to_srgb_(c);
    if (lnv_mc_contrast_(*out, background) < 3.0) return 2.0;
    for (i = 0; i < 16; ++i) {
        LnvColor8 at;
        c.l = 0.5 * (too_near + enough);
        at = lnv_mc_oklab_to_srgb_(c);
        if (lnv_mc_contrast_(at, background) >= 3.0) {
            enough = c.l;
            *out = at;
        } else {
            too_near = c.l;
        }
    }
    return fabs(enough - start);
}

bool lnv_image_accent_color(const LnvImageColor *colors, uint32_t count, LnvColor8 background, LnvColor8 *out_accent)
{
    double best = 0.0;
    LnvMcOklab_ lab = {0.0, 0.0, 0.0};
    LnvColor8 lighter, darker;
    uint32_t i;

    if (colors == NULL || out_accent == NULL) return false;
    for (i = 0u; i < count; ++i) {
        const LnvColor8 c = colors[i].color;
        const LnvMcOklab_ o = lnv_mc_lin_to_oklab_(lnv_mc_srgb_to_lin_(c.r), lnv_mc_srgb_to_lin_(c.g), lnv_mc_srgb_to_lin_(c.b));
        const double chroma = sqrt(o.a * o.a + o.b * o.b);
        const double score = chroma * sqrt(colors[i].share > 0.0f ? (double)colors[i].share : 0.0);
        if (chroma < 0.04 || score <= best) continue;   /* the former: nobody would call it anything but grey */
        best = score;
        lab = o;
        *out_accent = lnv_color8(c.r, c.g, c.b, 255u);
    }
    if (best <= 0.0) return false;
    if (lnv_mc_contrast_(*out_accent, background) < 3.0) {
        const double up = lnv_mc_reach_(lab, 1.0, background, &lighter), down = lnv_mc_reach_(lab, 0.0, background, &darker);
        *out_accent = up <= down ? lighter : darker;
    }
    return true;
}
