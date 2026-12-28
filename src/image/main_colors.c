/*
 * Lunivect Image - deterministic dominant colour extraction & accent colour selection (RFC-0049 §5).
 * SPDX-License-Identifier: MIT
 *
 * Self-contained and links no image decoders: subsamples at most 128x128 opaque pixels, builds a
 * 5-bit Oklab histogram in a fixed stack table (the entire sRGB gamut spans <= 3,715 5-bit Oklab
 * cells), selects seeds >= 0.12 apart from highest-count cells, runs 8 weighted k-means rounds,
 * and merges clusters closer than 0.08. Uses double precision with deterministic range-reduced
 * cube root and tie-breakers so 8-bit outputs match across all five platforms.
 */
#include "lunivect/image.h"

#include <math.h>
#include <string.h>

#define LNV_MC_HT_SIZE_ 8192u
#define LNV_MC_HT_MASK_ (LNV_MC_HT_SIZE_ - 1u)
#define LNV_MC_MAX_CELLS_ 4096u
#define LNV_MC_MAX_CLUSTERS_ 16u

typedef struct LnvMcCell_ {
    uint16_t key;
    uint16_t count;
    float sl;
    float sa;
    float sb;
} LnvMcCell_;

typedef struct LnvMcLab_ {
    double l;
    double a;
    double b;
} LnvMcLab_;

static double lnv_mc_srgb_to_lin_(uint8_t v)
{
    double u = (double)v / 255.0;
    return u <= 0.04045 ? (u / 12.92) : pow((u + 0.055) / 1.055, 2.4);
}

static uint8_t lnv_mc_lin_to_srgb_(double c)
{
    double s;
    int q;
    if (c <= 0.0) return 0u;
    if (c >= 1.0) return 255u;
    s = c <= 0.0031308 ? (12.92 * c) : (1.055 * pow(c, 1.0 / 2.4) - 0.055);
    q = (int)(s * 255.0 + 0.5);
    if (q < 0) q = 0;
    if (q > 255) q = 255;
    return (uint8_t)q;
}

/* Portable, deterministic cube root for x >= 0 via power-of-8 range reduction + Newton steps. */
static double lnv_mc_cbrt_(double x)
{
    double scale = 1.0, y;
    int i;
    if (x <= 0.0) return 0.0;
    while (x < 0.125) {
        x *= 8.0;
        scale *= 0.5;
    }
    while (x > 1.0) {
        x *= 0.125;
        scale *= 2.0;
    }
    /* Initial polynomial approximation on [0.125, 1.0] followed by 6 Newton iterations -> full double precision. */
    y = 0.5 + 0.5 * x;
    for (i = 0; i < 6; ++i) {
        y = (2.0 * y + x / (y * y)) * (1.0 / 3.0);
    }
    return y * scale;
}

static LnvMcLab_ lnv_mc_lin_to_oklab_(double r, double g, double b)
{
    double l_ = lnv_mc_cbrt_(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b);
    double m_ = lnv_mc_cbrt_(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b);
    double s_ = lnv_mc_cbrt_(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b);
    LnvMcLab_ out;
    out.l = 0.2104542553 * l_ + 0.7936177850 * m_ - 0.0040720468 * s_;
    out.a = 1.9779984951 * l_ - 2.4285922050 * m_ + 0.4505937099 * s_;
    out.b = 0.0259040371 * l_ + 0.7827717662 * m_ - 0.8086757660 * s_;
    return out;
}

static LnvColor8 lnv_mc_oklab_to_srgb_(LnvMcLab_ c)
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

static double lnv_mc_dist2_(LnvMcLab_ x, LnvMcLab_ y)
{
    double dl = x.l - y.l, da = x.a - y.a, db = x.b - y.b;
    return dl * dl + da * da + db * db;
}

static uint16_t lnv_mc_cell_key_(LnvMcLab_ lab)
{
    int ql = (int)(lab.l * 32.0);
    int qa = (int)((lab.a + 0.4) * 40.0); /* / 0.8 * 32.0 */
    int qb = (int)((lab.b + 0.4) * 40.0);
    if (ql < 0) ql = 0; else if (ql > 31) ql = 31;
    if (qa < 0) qa = 0; else if (qa > 31) qa = 31;
    if (qb < 0) qb = 0; else if (qb > 31) qb = 31;
    return (uint16_t)((ql << 10) | (qa << 5) | qb);
}

LnvResult lnv_image_main_colors(const uint8_t *rgba, uint32_t width, uint32_t height, uint32_t stride,
                                LnvImageColor *out_colors, uint32_t max_colors, uint32_t *out_count)
{
    double lin_lut[256];
    int16_t ht[LNV_MC_HT_SIZE_];
    LnvMcCell_ cells[LNV_MC_MAX_CELLS_];
    LnvMcLab_ cent[LNV_MC_MAX_CLUSTERS_];
    uint32_t c_weight[LNV_MC_MAX_CLUSTERS_];
    uint32_t ncells = 0u, total = 0u, k = 0u;
    uint32_t step_x, step_y, y, x, i, j, round;
    size_t min_stride = 0u;

    if (out_count == NULL) return LNV_ERR_INVALID_ARGUMENT;
    *out_count = 0u;
    if (out_colors == NULL || max_colors < 1u || max_colors > LNV_MC_MAX_CLUSTERS_) return LNV_ERR_INVALID_ARGUMENT;
    if (width == 0u || height == 0u) return LNV_OK;
    if (rgba == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (lnv_mul_overflow_size((size_t)width, 4u, &min_stride) || (size_t)stride < min_stride) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    for (i = 0u; i < 256u; ++i) lin_lut[i] = lnv_mc_srgb_to_lin_((uint8_t)i);
    memset(ht, 0xFF, sizeof(ht)); /* -1 = empty */

    step_x = (width + 127u) / 128u;
    step_y = (height + 127u) / 128u;

    for (y = 0u; y < height; y += step_y) {
        const uint8_t *row = rgba + (size_t)y * (size_t)stride;
        for (x = 0u; x < width; x += step_x) {
            const uint8_t *p = row + (size_t)x * 4u;
            LnvMcLab_ lab;
            uint16_t key;
            uint32_t slot;
            if (p[3] < 128u) continue;
            lab = lnv_mc_lin_to_oklab_(lin_lut[p[0]], lin_lut[p[1]], lin_lut[p[2]]);
            key = lnv_mc_cell_key_(lab);
            slot = ((uint32_t)key * 2654435761u) & LNV_MC_HT_MASK_;
            for (;;) {
                int16_t idx = ht[slot];
                if (idx < 0) {
                    if (ncells < LNV_MC_MAX_CELLS_) {
                        ht[slot] = (int16_t)ncells;
                        cells[ncells].key = key;
                        cells[ncells].count = 1u;
                        cells[ncells].sl = (float)lab.l;
                        cells[ncells].sa = (float)lab.a;
                        cells[ncells].sb = (float)lab.b;
                        ncells++;
                        total++;
                    }
                    break;
                }
                if (cells[(uint32_t)idx].key == key) {
                    cells[(uint32_t)idx].count++;
                    cells[(uint32_t)idx].sl += (float)lab.l;
                    cells[(uint32_t)idx].sa += (float)lab.a;
                    cells[(uint32_t)idx].sb += (float)lab.b;
                    total++;
                    break;
                }
                slot = (slot + 1u) & LNV_MC_HT_MASK_;
            }
        }
    }

    if (total == 0u || ncells == 0u) return LNV_OK;

    /* Convert cell sums to exact cell means in place. */
    for (i = 0u; i < ncells; ++i) {
        double inv = 1.0 / (double)cells[i].count;
        cells[i].sl = (float)((double)cells[i].sl * inv);
        cells[i].sa = (float)((double)cells[i].sa * inv);
        cells[i].sb = (float)((double)cells[i].sb * inv);
    }

    /* Seed selection: pick highest-count cells at least 0.12 apart in Oklab (ties -> lower key). */
    while (k < max_colors) {
        int best = -1;
        uint32_t best_cnt = 0u;
        uint16_t best_key = 0xFFFFu;
        for (i = 0u; i < ncells; ++i) {
            LnvMcLab_ cand = {cells[i].sl, cells[i].sa, cells[i].sb};
            bool far_enough = true;
            if (cells[i].count < best_cnt) continue;
            if (cells[i].count == best_cnt && cells[i].key >= best_key) continue;
            for (j = 0u; j < k; ++j) {
                if (lnv_mc_dist2_(cand, cent[j]) < 0.12 * 0.12) {
                    far_enough = false;
                    break;
                }
            }
            if (far_enough) {
                best = (int)i;
                best_cnt = cells[i].count;
                best_key = cells[i].key;
            }
        }
        if (best < 0) break;
        cent[k].l = cells[(uint32_t)best].sl;
        cent[k].a = cells[(uint32_t)best].sa;
        cent[k].b = cells[(uint32_t)best].sb;
        c_weight[k] = 0u;
        k++;
    }

    if (k == 0u) return LNV_OK;

    /* 8 rounds of weighted k-means over the quantized cells. */
    for (round = 0u; round < 8u; ++round) {
        double sum_l[LNV_MC_MAX_CLUSTERS_], sum_a[LNV_MC_MAX_CLUSTERS_], sum_b[LNV_MC_MAX_CLUSTERS_];
        memset(sum_l, 0, sizeof(sum_l));
        memset(sum_a, 0, sizeof(sum_a));
        memset(sum_b, 0, sizeof(sum_b));
        memset(c_weight, 0, sizeof(c_weight));

        for (i = 0u; i < ncells; ++i) {
            LnvMcLab_ p = {cells[i].sl, cells[i].sa, cells[i].sb};
            uint32_t best_c = 0u;
            double best_d2 = lnv_mc_dist2_(p, cent[0]);
            for (j = 1u; j < k; ++j) {
                double d2 = lnv_mc_dist2_(p, cent[j]);
                if (d2 < best_d2) {
                    best_d2 = d2;
                    best_c = j;
                }
            }
            c_weight[best_c] += cells[i].count;
            sum_l[best_c] += p.l * (double)cells[i].count;
            sum_a[best_c] += p.a * (double)cells[i].count;
            sum_b[best_c] += p.b * (double)cells[i].count;
        }
        for (j = 0u; j < k; ++j) {
            if (c_weight[j] > 0u) {
                double inv = 1.0 / (double)c_weight[j];
                cent[j].l = sum_l[j] * inv;
                cent[j].a = sum_a[j] * inv;
                cent[j].b = sum_b[j] * inv;
            }
        }
    }

    /* Drop any empty clusters. */
    {
        uint32_t dst_k = 0u;
        for (j = 0u; j < k; ++j) {
            if (c_weight[j] > 0u) {
                cent[dst_k] = cent[j];
                c_weight[dst_k] = c_weight[j];
                dst_k++;
            }
        }
        k = dst_k;
    }

    /* Merge clusters closer than 0.08 in Oklab (closest pair first). */
    for (;;) {
        int mi = -1, mj = -1;
        double best_d2 = 0.08 * 0.08;
        for (i = 0u; i < k; ++i) {
            for (j = i + 1u; j < k; ++j) {
                double d2 = lnv_mc_dist2_(cent[i], cent[j]);
                if (d2 < best_d2) {
                    best_d2 = d2;
                    mi = (int)i;
                    mj = (int)j;
                }
            }
        }
        if (mi < 0) break;
        {
            uint32_t a_idx = (uint32_t)mi, b_idx = (uint32_t)mj;
            uint32_t nw = c_weight[a_idx] + c_weight[b_idx];
            double wa = (double)c_weight[a_idx] / (double)nw;
            double wb = (double)c_weight[b_idx] / (double)nw;
            cent[a_idx].l = cent[a_idx].l * wa + cent[b_idx].l * wb;
            cent[a_idx].a = cent[a_idx].a * wa + cent[b_idx].a * wb;
            cent[a_idx].b = cent[a_idx].b * wa + cent[b_idx].b * wb;
            c_weight[a_idx] = nw;
            for (j = b_idx + 1u; j < k; ++j) {
                cent[j - 1u] = cent[j];
                c_weight[j - 1u] = c_weight[j];
            }
            k--;
        }
    }

    /* Sort descending by weight (deterministic tie-break on Oklab coordinates). */
    for (i = 0u; i < k; ++i) {
        for (j = i + 1u; j < k; ++j) {
            bool swap = c_weight[j] > c_weight[i];
            if (!swap && c_weight[j] == c_weight[i]) {
                if (cent[j].l != cent[i].l) swap = cent[j].l < cent[i].l;
                else if (cent[j].a != cent[i].a) swap = cent[j].a < cent[i].a;
                else swap = cent[j].b < cent[i].b;
            }
            if (swap) {
                LnvMcLab_ tl = cent[i];
                uint32_t tw = c_weight[i];
                cent[i] = cent[j]; c_weight[i] = c_weight[j];
                cent[j] = tl; c_weight[j] = tw;
            }
        }
    }

    for (i = 0u; i < k; ++i) {
        out_colors[i].color = lnv_mc_oklab_to_srgb_(cent[i]);
        out_colors[i].share = (float)((double)c_weight[i] / (double)total);
    }
    *out_count = k;
    return LNV_OK;
}

static double lnv_mc_rel_lum_(LnvColor8 c)
{
    return 0.2126 * lnv_mc_srgb_to_lin_(c.r) +
           0.7152 * lnv_mc_srgb_to_lin_(c.g) +
           0.0722 * lnv_mc_srgb_to_lin_(c.b);
}

static double lnv_mc_contrast_(LnvColor8 a, LnvColor8 b)
{
    double ya = lnv_mc_rel_lum_(a);
    double yb = lnv_mc_rel_lum_(b);
    double hi = ya > yb ? ya : yb;
    double lo = ya < yb ? ya : yb;
    return (hi + 0.05) / (lo + 0.05);
}

bool lnv_image_accent_color(const LnvImageColor *colors, uint32_t count, LnvColor8 background, LnvColor8 *out_accent)
{
    int best_idx = -1;
    double best_score = 0.0;
    LnvMcLab_ best_lab = {0.0, 0.0, 0.0};
    LnvColor8 orig;
    uint32_t i;

    if (colors == NULL || count == 0u || out_accent == NULL) return false;

    for (i = 0u; i < count; ++i) {
        LnvColor8 c = colors[i].color;
        LnvMcLab_ lab = lnv_mc_lin_to_oklab_(lnv_mc_srgb_to_lin_(c.r), lnv_mc_srgb_to_lin_(c.g), lnv_mc_srgb_to_lin_(c.b));
        double chroma = sqrt(lab.a * lab.a + lab.b * lab.b);
        double sh = colors[i].share > 0.0f ? (double)colors[i].share : 0.0;
        double score;
        if (chroma < 0.04) continue; /* achromatic / grey */
        score = chroma * sqrt(sh);
        if (best_idx < 0 || score > best_score) {
            best_idx = (int)i;
            best_score = score;
            best_lab = lab;
        }
    }
    if (best_idx < 0) return false;

    orig = colors[(uint32_t)best_idx].color;
    orig.a = 255u;
    if (lnv_mc_contrast_(orig, background) >= 3.0) {
        *out_accent = orig;
        return true;
    }

    /* Binary-search Oklab lightness upward and downward keeping chroma and hue (a, b) fixed,
     * picking the closest reachable lightness that achieves WCAG >= 3:1 against `background`. */
    {
        bool ok_up = false, ok_dn = false;
        double l_up = 1.0, l_dn = 0.0;
        LnvColor8 col_up = orig, col_dn = orig;
        LnvMcLab_ test = best_lab;
        int it;

        test.l = 1.0;
        col_up = lnv_mc_oklab_to_srgb_(test);
        if (lnv_mc_contrast_(col_up, background) >= 3.0) {
            double lo = best_lab.l, hi = 1.0;
            ok_up = true;
            for (it = 0; it < 24; ++it) {
                double mid = 0.5 * (lo + hi);
                LnvColor8 cand;
                test.l = mid;
                cand = lnv_mc_oklab_to_srgb_(test);
                if (lnv_mc_contrast_(cand, background) >= 3.0) {
                    hi = mid;
                    col_up = cand;
                } else {
                    lo = mid;
                }
            }
            l_up = hi;
        }

        test.l = 0.0;
        col_dn = lnv_mc_oklab_to_srgb_(test);
        if (lnv_mc_contrast_(col_dn, background) >= 3.0) {
            double lo = 0.0, hi = best_lab.l;
            ok_dn = true;
            for (it = 0; it < 24; ++it) {
                double mid = 0.5 * (lo + hi);
                LnvColor8 cand;
                test.l = mid;
                cand = lnv_mc_oklab_to_srgb_(test);
                if (lnv_mc_contrast_(cand, background) >= 3.0) {
                    lo = mid;
                    col_dn = cand;
                } else {
                    hi = mid;
                }
            }
            l_dn = lo;
        }

        if (ok_up && ok_dn) {
            *out_accent = (l_up - best_lab.l) <= (best_lab.l - l_dn) ? col_up : col_dn;
            return true;
        }
        if (ok_up) {
            *out_accent = col_up;
            return true;
        }
        if (ok_dn) {
            *out_accent = col_dn;
            return true;
        }
    }

    /* Fallback if background luminance prevents 3:1 at full chroma: return highest-contrast endpoint. */
    {
        LnvColor8 w = lnv_color8(255u, 255u, 255u, 255u);
        LnvColor8 b = lnv_color8(0u, 0u, 0u, 255u);
        *out_accent = lnv_mc_contrast_(w, background) >= lnv_mc_contrast_(b, background) ? w : b;
        return true;
    }
}
