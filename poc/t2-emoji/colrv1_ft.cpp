/* PoC-T2: Scheme A - FreeType COLRv1 paint-tree traversal + CPU rasterizer.
 * Experimental PoC code -- must not be referenced or copied by src/.
 * SPDX-License-Identifier: MIT */

#include "colrv1_ft.h"

#include FT_OUTLINE_H

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

namespace {

static constexpr double kPi = 3.14159265358979323846;
static constexpr uint32_t kMaxDepth = 64u;

struct Mat23 {
    /* x' = xx*x + xy*y + dx; y' = yx*x + yy*y + dy (y-up space). */
    double xx = 1.0, xy = 0.0, dx = 0.0;
    double yx = 0.0, yy = 1.0, dy = 0.0;
};

static Mat23 mat_mul(const Mat23 &a, const Mat23 &b)
{
    Mat23 r;
    r.xx = a.xx * b.xx + a.xy * b.yx;
    r.xy = a.xx * b.xy + a.xy * b.yy;
    r.dx = a.xx * b.dx + a.xy * b.dy + a.dx;
    r.yx = a.yx * b.xx + a.yy * b.yx;
    r.yy = a.yx * b.xy + a.yy * b.yy;
    r.dy = a.yx * b.dx + a.yy * b.dy + a.dy;
    return r;
}

static bool mat_invert(const Mat23 &m, Mat23 &inv)
{
    double det = m.xx * m.yy - m.xy * m.yx;
    if (std::fabs(det) < 1e-12) return false;
    double id = 1.0 / det;
    inv.xx =  m.yy * id;
    inv.xy = -m.xy * id;
    inv.yx = -m.yx * id;
    inv.yy =  m.xx * id;
    inv.dx = -(inv.xx * m.dx + inv.xy * m.dy);
    inv.dy = -(inv.yx * m.dx + inv.yy * m.dy);
    return true;
}

static double f16_16(FT_Fixed v) { return static_cast<double>(v) / 65536.0; }
static double f2_14(FT_F2Dot14 v) { return static_cast<double>(v) / 16384.0; }

struct RgbaF {
    /* Premultiplied sRGB floats in [0, 1]. */
    float r = 0.0f, g = 0.0f, b = 0.0f, a = 0.0f;
};

struct ColorStopF {
    double offset = 0.0;
    RgbaF premul;
};

static float clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

static RgbaF palette_color(const FT_Color *palette, uint16_t palette_count, const FT_ColorIndex &ci)
{
    float r = 0.0f, g = 0.0f, b = 0.0f, a = 1.0f;
    if (ci.palette_index == 0xFFFFu) {
        /* Default foreground color: opaque black. */
        r = g = b = 0.0f;
        a = 1.0f;
    } else if (palette != nullptr && ci.palette_index < palette_count) {
        FT_Color c = palette[ci.palette_index];
        r = static_cast<float>(c.red) / 255.0f;
        g = static_cast<float>(c.green) / 255.0f;
        b = static_cast<float>(c.blue) / 255.0f;
        a = static_cast<float>(c.alpha) / 255.0f;
    } else {
        return {0.0f, 0.0f, 0.0f, 0.0f};
    }
    a = clamp01(a * static_cast<float>(f2_14(ci.alpha)));
    return {r * a, g * a, b * a, a};
}

static double apply_extend(double t, FT_PaintExtend ext)
{
    if (ext == FT_COLR_PAINT_EXTEND_PAD) {
        if (t < 0.0) return 0.0;
        if (t > 1.0) return 1.0;
        return t;
    }
    if (ext == FT_COLR_PAINT_EXTEND_REPEAT) {
        double f = std::fmod(t, 1.0);
        return f < 0.0 ? f + 1.0 : f;
    }
    /* FT_COLR_PAINT_EXTEND_REFLECT */
    double f = std::fmod(t, 2.0);
    if (f < 0.0) f += 2.0;
    return f > 1.0 ? 2.0 - f : f;
}

struct NormalizedColorLine {
    FT_PaintExtend extend = FT_COLR_PAINT_EXTEND_PAD;
    std::vector<ColorStopF> stops;
    double t_min = 0.0;
    double t_max = 1.0;
    bool degenerate = false;
};

static NormalizedColorLine extract_colorline(FT_Face face,
                                             const FT_Color *palette,
                                             uint16_t palette_count,
                                             FT_ColorLine cl)
{
    NormalizedColorLine out;
    out.extend = cl.extend;
    FT_ColorStop st;
    while (FT_Get_Colorline_Stops(face, &st, &cl.color_stop_iterator)) {
        ColorStopF cs;
        cs.offset = f16_16(st.stop_offset);
        cs.premul = palette_color(palette, palette_count, st.color);
        out.stops.push_back(cs);
    }
    if (out.stops.empty()) {
        out.degenerate = true;
        return out;
    }
    std::stable_sort(out.stops.begin(), out.stops.end(),
                     [](const ColorStopF &a, const ColorStopF &b) { return a.offset < b.offset; });
    out.t_min = out.stops.front().offset;
    out.t_max = out.stops.back().offset;
    double span = out.t_max - out.t_min;
    if (span <= 1e-12) {
        out.degenerate = true;
        for (auto &s : out.stops) s.offset = 0.0;
    } else {
        for (auto &s : out.stops) s.offset = (s.offset - out.t_min) / span;
    }
    return out;
}

static RgbaF eval_colorline(const NormalizedColorLine &cl, double t_raw)
{
    if (cl.stops.empty()) return {0.0f, 0.0f, 0.0f, 0.0f};
    if (cl.degenerate) {
        if (cl.extend == FT_COLR_PAINT_EXTEND_PAD) {
            return (t_raw < cl.t_min) ? cl.stops.front().premul : cl.stops.back().premul;
        }
        return {0.0f, 0.0f, 0.0f, 0.0f};
    }
    double t = apply_extend((t_raw - cl.t_min) / (cl.t_max - cl.t_min), cl.extend);
    if (t <= cl.stops.front().offset) return cl.stops.front().premul;
    if (t >= cl.stops.back().offset) return cl.stops.back().premul;
    for (size_t i = 0; i + 1 < cl.stops.size(); ++i) {
        const auto &a = cl.stops[i];
        const auto &b = cl.stops[i + 1];
        if (t <= b.offset) {
            double denom = b.offset - a.offset;
            float u = (denom > 1e-12) ? static_cast<float>((t - a.offset) / denom) : 1.0f;
            return {
                a.premul.r + (b.premul.r - a.premul.r) * u,
                a.premul.g + (b.premul.g - a.premul.g) * u,
                a.premul.b + (b.premul.b - a.premul.b) * u,
                a.premul.a + (b.premul.a - a.premul.a) * u,
            };
        }
    }
    return cl.stops.back().premul;
}

/* ---- W3C Compositing Level 1 blend modes (all 28 FT_Composite_Mode values) ---- */

static float blend_separable(float cb, float cs, FT_Composite_Mode mode)
{
    switch (mode) {
    case FT_COLR_COMPOSITE_MULTIPLY: return cb * cs;
    case FT_COLR_COMPOSITE_SCREEN:   return cb + cs - cb * cs;
    case FT_COLR_COMPOSITE_OVERLAY:
        return cb <= 0.5f ? (2.0f * cb * cs) : (1.0f - 2.0f * (1.0f - cb) * (1.0f - cs));
    case FT_COLR_COMPOSITE_DARKEN:   return std::min(cb, cs);
    case FT_COLR_COMPOSITE_LIGHTEN:  return std::max(cb, cs);
    case FT_COLR_COMPOSITE_COLOR_DODGE:
        if (cb <= 0.0f) return 0.0f;
        if (cs >= 1.0f) return 1.0f;
        return std::min(1.0f, cb / (1.0f - cs));
    case FT_COLR_COMPOSITE_COLOR_BURN:
        if (cb >= 1.0f) return 1.0f;
        if (cs <= 0.0f) return 0.0f;
        return 1.0f - std::min(1.0f, (1.0f - cb) / cs);
    case FT_COLR_COMPOSITE_HARD_LIGHT:
        return cs <= 0.5f ? (2.0f * cb * cs) : (1.0f - 2.0f * (1.0f - cb) * (1.0f - cs));
    case FT_COLR_COMPOSITE_SOFT_LIGHT: {
        if (cs <= 0.5f) {
            return cb - (1.0f - 2.0f * cs) * cb * (1.0f - cb);
        }
        float d = (cb <= 0.25f) ? (((16.0f * cb - 12.0f) * cb + 4.0f) * cb) : std::sqrt(cb);
        return cb + (2.0f * cs - 1.0f) * (d - cb);
    }
    case FT_COLR_COMPOSITE_DIFFERENCE: return std::fabs(cb - cs);
    case FT_COLR_COMPOSITE_EXCLUSION:  return cb + cs - 2.0f * cb * cs;
    default: return cs;
    }
}

static float lum(float r, float g, float b) { return 0.3f * r + 0.59f * g + 0.11f * b; }

static void clip_color(float &r, float &g, float &b)
{
    float l = lum(r, g, b);
    float n = std::min({r, g, b});
    float x = std::max({r, g, b});
    if (n < 0.0f && l > n) {
        r = l + ((r - l) * l) / (l - n);
        g = l + ((g - l) * l) / (l - n);
        b = l + ((b - l) * l) / (l - n);
    }
    if (x > 1.0f && x > l) {
        r = l + ((r - l) * (1.0f - l)) / (x - l);
        g = l + ((g - l) * (1.0f - l)) / (x - l);
        b = l + ((b - l) * (1.0f - l)) / (x - l);
    }
}

static void set_lum(float &r, float &g, float &b, float l)
{
    float d = l - lum(r, g, b);
    r += d; g += d; b += d;
    clip_color(r, g, b);
}

static float sat(float r, float g, float b)
{
    return std::max({r, g, b}) - std::min({r, g, b});
}

static void set_sat(float &r, float &g, float &b, float s)
{
    float *c[3] = {&r, &g, &b};
    if (*c[0] > *c[1]) std::swap(c[0], c[1]);
    if (*c[1] > *c[2]) std::swap(c[1], c[2]);
    if (*c[0] > *c[1]) std::swap(c[0], c[1]);
    if (*c[2] > *c[0]) {
        *c[1] = ((*c[1] - *c[0]) * s) / (*c[2] - *c[0]);
        *c[2] = s;
    } else {
        *c[1] = 0.0f;
        *c[2] = 0.0f;
    }
    *c[0] = 0.0f;
}

static RgbaF composite_pixel(const RgbaF &src, const RgbaF &dst, FT_Composite_Mode mode)
{
    float sa = src.a;
    float da = dst.a;
    switch (mode) {
    case FT_COLR_COMPOSITE_CLEAR:
        return {0.0f, 0.0f, 0.0f, 0.0f};
    case FT_COLR_COMPOSITE_SRC:
        return src;
    case FT_COLR_COMPOSITE_DEST:
        return dst;
    case FT_COLR_COMPOSITE_SRC_OVER:
        return {src.r + dst.r * (1.0f - sa), src.g + dst.g * (1.0f - sa),
                src.b + dst.b * (1.0f - sa), sa + da * (1.0f - sa)};
    case FT_COLR_COMPOSITE_DEST_OVER:
        return {dst.r + src.r * (1.0f - da), dst.g + src.g * (1.0f - da),
                dst.b + src.b * (1.0f - da), da + sa * (1.0f - da)};
    case FT_COLR_COMPOSITE_SRC_IN:
        return {src.r * da, src.g * da, src.b * da, sa * da};
    case FT_COLR_COMPOSITE_DEST_IN:
        return {dst.r * sa, dst.g * sa, dst.b * sa, da * sa};
    case FT_COLR_COMPOSITE_SRC_OUT:
        return {src.r * (1.0f - da), src.g * (1.0f - da), src.b * (1.0f - da), sa * (1.0f - da)};
    case FT_COLR_COMPOSITE_DEST_OUT:
        return {dst.r * (1.0f - sa), dst.g * (1.0f - sa), dst.b * (1.0f - sa), da * (1.0f - sa)};
    case FT_COLR_COMPOSITE_SRC_ATOP:
        return {src.r * da + dst.r * (1.0f - sa), src.g * da + dst.g * (1.0f - sa),
                src.b * da + dst.b * (1.0f - sa), da};
    case FT_COLR_COMPOSITE_DEST_ATOP:
        return {dst.r * sa + src.r * (1.0f - da), dst.g * sa + src.g * (1.0f - da),
                dst.b * sa + src.b * (1.0f - da), sa};
    case FT_COLR_COMPOSITE_XOR:
        return {src.r * (1.0f - da) + dst.r * (1.0f - sa),
                src.g * (1.0f - da) + dst.g * (1.0f - sa),
                src.b * (1.0f - da) + dst.b * (1.0f - sa),
                sa + da - 2.0f * sa * da};
    case FT_COLR_COMPOSITE_PLUS:
        return {clamp01(src.r + dst.r), clamp01(src.g + dst.g),
                clamp01(src.b + dst.b), clamp01(sa + da)};
    default:
        break;
    }

    /* Blend modes (separable + non-separable HSL) using W3C Compositing Level 1 formula:
     * co = (1 - da) * cs_p + (1 - sa) * cb_p + sa * da * B(cb, cs) */
    float sr = sa > 1e-6f ? clamp01(src.r / sa) : 0.0f;
    float sg = sa > 1e-6f ? clamp01(src.g / sa) : 0.0f;
    float sb = sa > 1e-6f ? clamp01(src.b / sa) : 0.0f;
    float dr = da > 1e-6f ? clamp01(dst.r / da) : 0.0f;
    float dg = da > 1e-6f ? clamp01(dst.g / da) : 0.0f;
    float db = da > 1e-6f ? clamp01(dst.b / da) : 0.0f;

    float br = sr, bg = sg, bb = sb;
    if (mode >= FT_COLR_COMPOSITE_HSL_HUE && mode <= FT_COLR_COMPOSITE_HSL_LUMINOSITY) {
        if (mode == FT_COLR_COMPOSITE_HSL_HUE) {
            br = sr; bg = sg; bb = sb;
            set_sat(br, bg, bb, sat(dr, dg, db));
            set_lum(br, bg, bb, lum(dr, dg, db));
        } else if (mode == FT_COLR_COMPOSITE_HSL_SATURATION) {
            br = dr; bg = dg; bb = db;
            set_sat(br, bg, bb, sat(sr, sg, sb));
            set_lum(br, bg, bb, lum(dr, dg, db));
        } else if (mode == FT_COLR_COMPOSITE_HSL_COLOR) {
            br = sr; bg = sg; bb = sb;
            set_lum(br, bg, bb, lum(dr, dg, db));
        } else {
            br = dr; bg = dg; bb = db;
            set_lum(br, bg, bb, lum(sr, sg, sb));
        }
    } else {
        br = blend_separable(dr, sr, mode);
        bg = blend_separable(dg, sg, mode);
        bb = blend_separable(db, sb, mode);
    }

    float oa = sa + da - sa * da;
    float or_p = (1.0f - da) * src.r + (1.0f - sa) * dst.r + sa * da * br;
    float og_p = (1.0f - da) * src.g + (1.0f - sa) * dst.g + sa * da * bg;
    float ob_p = (1.0f - da) * src.b + (1.0f - sa) * dst.b + sa * da * bb;
    return {clamp01(or_p), clamp01(og_p), clamp01(ob_p), clamp01(oa)};
}

struct Surface {
    int w = 0;
    int h = 0;
    std::vector<RgbaF> px;

    Surface(int width, int height) : w(width), h(height), px(static_cast<size_t>(width) * static_cast<size_t>(height)) {}
};

struct MaskRect {
    int x0 = 0, y0 = 0, w = 0, h = 0;
    std::vector<uint8_t> cov;
};

struct ClipRect {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
};

struct ColrRenderer {
    FT_Library ft_lib = nullptr;
    FT_Face face = nullptr;
    const FT_Color *palette = nullptr;
    uint16_t palette_count = 0;
    int canvas_w = 0;
    int canvas_h = 0;
    double base_x = 0.0;
    double base_y = 0.0;
    ClipRect clip;

    bool rasterize_outline_mask(uint32_t glyph_id, const Mat23 &ctm, MaskRect &out_mask)
    {
        if (FT_Load_Glyph(face, glyph_id, FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP) != 0) {
            return false;
        }
        if (face->glyph->format != FT_GLYPH_FORMAT_OUTLINE || face->glyph->outline.n_points == 0) {
            return false;
        }
        FT_Outline &ol = face->glyph->outline;
        /* Transform unscaled font-unit outline points by CTM into 26.6 y-up pixel coordinates. */
        double min_x = std::numeric_limits<double>::infinity();
        double max_x = -std::numeric_limits<double>::infinity();
        double min_y = std::numeric_limits<double>::infinity();
        double max_y = -std::numeric_limits<double>::infinity();
        for (int i = 0; i < ol.n_points; ++i) {
            double fx = static_cast<double>(ol.points[i].x);
            double fy = static_cast<double>(ol.points[i].y);
            double tx = ctm.xx * fx + ctm.xy * fy + ctm.dx;
            double ty = ctm.yx * fx + ctm.yy * fy + ctm.dy;
            ol.points[i].x = static_cast<FT_Pos>(std::llround(tx * 64.0));
            ol.points[i].y = static_cast<FT_Pos>(std::llround(ty * 64.0));
            if (tx < min_x) min_x = tx;
            if (tx > max_x) max_x = tx;
            if (ty < min_y) min_y = ty;
            if (ty > max_y) max_y = ty;
        }
        if (!(max_x > min_x && max_y > min_y)) return false;

        int bx0 = static_cast<int>(std::floor(min_x)) - 1;
        int bx1 = static_cast<int>(std::ceil(max_x)) + 1;
        int by0 = static_cast<int>(std::floor(min_y)) - 1;
        int by1 = static_cast<int>(std::ceil(max_y)) + 1;

        /* Intersect with canvas clip bounds (y-down). */
        int cx0 = static_cast<int>(std::floor(base_x)) + bx0;
        int cy0 = static_cast<int>(std::floor(base_y)) - by1;
        int cx1 = static_cast<int>(std::floor(base_x)) + bx1;
        int cy1 = static_cast<int>(std::floor(base_y)) - by0;

        int ix0 = std::max(cx0, clip.x0);
        int iy0 = std::max(cy0, clip.y0);
        int ix1 = std::min(cx1, clip.x1);
        int iy1 = std::min(cy1, clip.y1);
        if (ix0 >= ix1 || iy0 >= iy1) return false;

        /* Shift outline so (ix0..ix1, iy0..iy1) maps to [0, bw] x [0, bh] in y-up FT_Bitmap space.
         * Canvas pixel (px, py) has y-up center (px + 0.5 - base_x, base_y - (py + 0.5)).
         * So bitmap left edge in y-up is (ix0 - base_x), bottom edge is (base_y - iy1). */
        int bw = ix1 - ix0;
        int bh = iy1 - iy0;
        double shift_x = base_x - static_cast<double>(ix0);
        double shift_y = static_cast<double>(iy1) - base_y;
        FT_Outline_Translate(&ol,
                             static_cast<FT_Pos>(std::llround(shift_x * 64.0)),
                             static_cast<FT_Pos>(std::llround(shift_y * 64.0)));

        out_mask.x0 = ix0;
        out_mask.y0 = iy0;
        out_mask.w = bw;
        out_mask.h = bh;
        out_mask.cov.assign(static_cast<size_t>(bw) * static_cast<size_t>(bh), 0u);

        FT_Bitmap bm;
        std::memset(&bm, 0, sizeof(bm));
        bm.width = static_cast<unsigned int>(bw);
        bm.rows = static_cast<unsigned int>(bh);
        bm.pitch = bw;
        bm.buffer = out_mask.cov.data();
        bm.num_grays = 256;
        bm.pixel_mode = FT_PIXEL_MODE_GRAY;

        if (FT_Outline_Get_Bitmap(ft_lib, &ol, &bm) != 0) {
            return false;
        }
        return true;
    }

    static Mat23 apply_transform_paint(const FT_COLR_Paint &p, const Mat23 &ctm)
    {
        Mat23 t;
        switch (p.format) {
        case FT_COLR_PAINTFORMAT_TRANSFORM:
            t.xx = f16_16(p.u.transform.affine.xx);
            t.xy = f16_16(p.u.transform.affine.xy);
            t.dx = f16_16(p.u.transform.affine.dx);
            t.yx = f16_16(p.u.transform.affine.yx);
            t.yy = f16_16(p.u.transform.affine.yy);
            t.dy = f16_16(p.u.transform.affine.dy);
            return mat_mul(ctm, t);
        case FT_COLR_PAINTFORMAT_TRANSLATE:
            t.dx = f16_16(p.u.translate.dx);
            t.dy = f16_16(p.u.translate.dy);
            return mat_mul(ctm, t);
        case FT_COLR_PAINTFORMAT_SCALE: {
            double sx = f16_16(p.u.scale.scale_x);
            double sy = f16_16(p.u.scale.scale_y);
            double cx = f16_16(p.u.scale.center_x);
            double cy = f16_16(p.u.scale.center_y);
            t.xx = sx;
            t.yy = sy;
            t.dx = cx - sx * cx;
            t.dy = cy - sy * cy;
            return mat_mul(ctm, t);
        }
        case FT_COLR_PAINTFORMAT_ROTATE: {
            double ang = f16_16(p.u.rotate.angle) * kPi;
            double c = std::cos(ang);
            double s = std::sin(ang);
            double cx = f16_16(p.u.rotate.center_x);
            double cy = f16_16(p.u.rotate.center_y);
            t.xx = c;  t.xy = -s; t.dx = cx - c * cx + s * cy;
            t.yx = s;  t.yy =  c; t.dy = cy - s * cx - c * cy;
            return mat_mul(ctm, t);
        }
        case FT_COLR_PAINTFORMAT_SKEW: {
            double xa = f16_16(p.u.skew.x_skew_angle) * kPi;
            double ya = f16_16(p.u.skew.y_skew_angle) * kPi;
            double tx = -std::tan(xa);
            double ty =  std::tan(ya);
            double cx = f16_16(p.u.skew.center_x);
            double cy = f16_16(p.u.skew.center_y);
            t.xx = 1.0; t.xy = tx;  t.dx = -tx * cy;
            t.yx = ty;  t.yy = 1.0; t.dy = -ty * cx;
            return mat_mul(ctm, t);
        }
        default:
            return ctm;
        }
    }

    static bool is_transform_format(FT_PaintFormat fmt)
    {
        return fmt == FT_COLR_PAINTFORMAT_TRANSFORM ||
               fmt == FT_COLR_PAINTFORMAT_TRANSLATE ||
               fmt == FT_COLR_PAINTFORMAT_SCALE ||
               fmt == FT_COLR_PAINTFORMAT_ROTATE ||
               fmt == FT_COLR_PAINTFORMAT_SKEW;
    }

    static FT_OpaquePaint transform_child(const FT_COLR_Paint &p)
    {
        switch (p.format) {
        case FT_COLR_PAINTFORMAT_TRANSFORM: return p.u.transform.paint;
        case FT_COLR_PAINTFORMAT_TRANSLATE: return p.u.translate.paint;
        case FT_COLR_PAINTFORMAT_SCALE:     return p.u.scale.paint;
        case FT_COLR_PAINTFORMAT_ROTATE:    return p.u.rotate.paint;
        case FT_COLR_PAINTFORMAT_SKEW:      return p.u.skew.paint;
        default:                            return {nullptr, 0};
        }
    }

    /* Shade a masked rect using a leaf paint (SOLID / LINEAR / RADIAL / SWEEP) directly with SRC_OVER. */
    void fill_masked_leaf(Surface &dst, const MaskRect *mask, const FT_COLR_Paint &leaf, const Mat23 &ctm)
    {
        int x0 = mask ? mask->x0 : clip.x0;
        int y0 = mask ? mask->y0 : clip.y0;
        int x1 = mask ? (mask->x0 + mask->w) : clip.x1;
        int y1 = mask ? (mask->y0 + mask->h) : clip.y1;

        if (leaf.format == FT_COLR_PAINTFORMAT_SOLID) {
            RgbaF col = palette_color(palette, palette_count, leaf.u.solid.color);
            if (col.a <= 0.0f) return;
            for (int y = y0; y < y1; ++y) {
                RgbaF *row = dst.px.data() + static_cast<size_t>(y) * static_cast<size_t>(dst.w);
                const uint8_t *mrow = mask ? (mask->cov.data() + static_cast<size_t>(y - mask->y0) * static_cast<size_t>(mask->w)) : nullptr;
                for (int x = x0; x < x1; ++x) {
                    float m = mrow ? (static_cast<float>(mrow[x - mask->x0]) / 255.0f) : 1.0f;
                    if (m <= 0.0f) continue;
                    RgbaF s = {col.r * m, col.g * m, col.b * m, col.a * m};
                    row[x] = composite_pixel(s, row[x], FT_COLR_COMPOSITE_SRC_OVER);
                }
            }
            return;
        }

        Mat23 inv;
        if (!mat_invert(ctm, inv)) return;

        if (leaf.format == FT_COLR_PAINTFORMAT_LINEAR_GRADIENT) {
            NormalizedColorLine cl = extract_colorline(face, palette, palette_count, leaf.u.linear_gradient.colorline);
            if (cl.stops.empty()) return;
            double p0x = f16_16(leaf.u.linear_gradient.p0.x);
            double p0y = f16_16(leaf.u.linear_gradient.p0.y);
            double p1x = f16_16(leaf.u.linear_gradient.p1.x);
            double p1y = f16_16(leaf.u.linear_gradient.p1.y);
            double p2x = f16_16(leaf.u.linear_gradient.p2.x);
            double p2y = f16_16(leaf.u.linear_gradient.p2.y);

            /* OpenType COLRv1 3-point linear gradient projection onto normal of (p2 - p0). */
            double v1x = p1x - p0x, v1y = p1y - p0y;
            double v2x = p2x - p0x, v2y = p2y - p0y;
            double dx = v1x, dy = v1y;
            double v2_len2 = v2x * v2x + v2y * v2y;
            if (v2_len2 > 1e-12) {
                double nx = -v2y, ny = v2x;
                double proj = (v1x * nx + v1y * ny) / v2_len2;
                dx = proj * nx;
                dy = proj * ny;
            }
            double denom = dx * dx + dy * dy;
            if (denom <= 1e-12) return;
            double inv_denom = 1.0 / denom;

            for (int y = y0; y < y1; ++y) {
                double py_yup = base_y - (static_cast<double>(y) + 0.5);
                RgbaF *row = dst.px.data() + static_cast<size_t>(y) * static_cast<size_t>(dst.w);
                const uint8_t *mrow = mask ? (mask->cov.data() + static_cast<size_t>(y - mask->y0) * static_cast<size_t>(mask->w)) : nullptr;
                for (int x = x0; x < x1; ++x) {
                    float m = mrow ? (static_cast<float>(mrow[x - mask->x0]) / 255.0f) : 1.0f;
                    if (m <= 0.0f) continue;
                    double px_yup = (static_cast<double>(x) + 0.5) - base_x;
                    double lx = inv.xx * px_yup + inv.xy * py_yup + inv.dx;
                    double ly = inv.yx * px_yup + inv.yy * py_yup + inv.dy;
                    double t = ((lx - p0x) * dx + (ly - p0y) * dy) * inv_denom;
                    RgbaF col = eval_colorline(cl, t);
                    RgbaF s = {col.r * m, col.g * m, col.b * m, col.a * m};
                    row[x] = composite_pixel(s, row[x], FT_COLR_COMPOSITE_SRC_OVER);
                }
            }
            return;
        }

        if (leaf.format == FT_COLR_PAINTFORMAT_RADIAL_GRADIENT) {
            NormalizedColorLine cl = extract_colorline(face, palette, palette_count, leaf.u.radial_gradient.colorline);
            if (cl.stops.empty()) return;
            double c0x = f16_16(leaf.u.radial_gradient.c0.x);
            double c0y = f16_16(leaf.u.radial_gradient.c0.y);
            double r0  = f16_16(leaf.u.radial_gradient.r0);
            double c1x = f16_16(leaf.u.radial_gradient.c1.x);
            double c1y = f16_16(leaf.u.radial_gradient.c1.y);
            double r1  = f16_16(leaf.u.radial_gradient.r1);

            double cdx = c1x - c0x;
            double cdy = c1y - c0y;
            double rd  = r1 - r0;
            double A   = cdx * cdx + cdy * cdy - rd * rd;

            for (int y = y0; y < y1; ++y) {
                double py_yup = base_y - (static_cast<double>(y) + 0.5);
                RgbaF *row = dst.px.data() + static_cast<size_t>(y) * static_cast<size_t>(dst.w);
                const uint8_t *mrow = mask ? (mask->cov.data() + static_cast<size_t>(y - mask->y0) * static_cast<size_t>(mask->w)) : nullptr;
                for (int x = x0; x < x1; ++x) {
                    float m = mrow ? (static_cast<float>(mrow[x - mask->x0]) / 255.0f) : 1.0f;
                    if (m <= 0.0f) continue;
                    double px_yup = (static_cast<double>(x) + 0.5) - base_x;
                    double lx = inv.xx * px_yup + inv.xy * py_yup + inv.dx;
                    double ly = inv.yx * px_yup + inv.yy * py_yup + inv.dy;
                    double pdx = lx - c0x;
                    double pdy = ly - c0y;
                    double b_half = pdx * cdx + pdy * cdy + r0 * rd;
                    double C = pdx * pdx + pdy * pdy - r0 * r0;
                    double t = 0.0;
                    bool valid = false;
                    if (std::fabs(A) < 1e-9) {
                        if (std::fabs(b_half) > 1e-12) {
                            t = C / (2.0 * b_half);
                            if (r0 + t * rd >= 0.0) valid = true;
                        }
                    } else {
                        double disc = b_half * b_half - A * C;
                        if (disc >= 0.0) {
                            double sq = std::sqrt(disc);
                            double t1 = (b_half + sq) / A;
                            double t2 = (b_half - sq) / A;
                            if (t1 < t2) std::swap(t1, t2);
                            if (r0 + t1 * rd >= 0.0) {
                                t = t1;
                                valid = true;
                            } else if (r0 + t2 * rd >= 0.0) {
                                t = t2;
                                valid = true;
                            }
                        }
                    }
                    if (!valid) continue;
                    RgbaF col = eval_colorline(cl, t);
                    RgbaF s = {col.r * m, col.g * m, col.b * m, col.a * m};
                    row[x] = composite_pixel(s, row[x], FT_COLR_COMPOSITE_SRC_OVER);
                }
            }
            return;
        }

        if (leaf.format == FT_COLR_PAINTFORMAT_SWEEP_GRADIENT) {
            NormalizedColorLine cl = extract_colorline(face, palette, palette_count, leaf.u.sweep_gradient.colorline);
            if (cl.stops.empty()) return;
            double cx = f16_16(leaf.u.sweep_gradient.center.x);
            double cy = f16_16(leaf.u.sweep_gradient.center.y);
            double a0 = f16_16(leaf.u.sweep_gradient.start_angle) * kPi;
            double a1 = f16_16(leaf.u.sweep_gradient.end_angle) * kPi;
            double span = a1 - a0;
            if (std::fabs(span) < 1e-12) return;

            for (int y = y0; y < y1; ++y) {
                double py_yup = base_y - (static_cast<double>(y) + 0.5);
                RgbaF *row = dst.px.data() + static_cast<size_t>(y) * static_cast<size_t>(dst.w);
                const uint8_t *mrow = mask ? (mask->cov.data() + static_cast<size_t>(y - mask->y0) * static_cast<size_t>(mask->w)) : nullptr;
                for (int x = x0; x < x1; ++x) {
                    float m = mrow ? (static_cast<float>(mrow[x - mask->x0]) / 255.0f) : 1.0f;
                    if (m <= 0.0f) continue;
                    double px_yup = (static_cast<double>(x) + 0.5) - base_x;
                    double lx = inv.xx * px_yup + inv.xy * py_yup + inv.dx;
                    double ly = inv.yx * px_yup + inv.yy * py_yup + inv.dy;
                    double ang = std::atan2(ly - cy, lx - cx);
                    if (ang < 0.0) ang += 2.0 * kPi;
                    double t = (ang - a0) / span;
                    RgbaF col = eval_colorline(cl, t);
                    RgbaF s = {col.r * m, col.g * m, col.b * m, col.a * m};
                    row[x] = composite_pixel(s, row[x], FT_COLR_COMPOSITE_SRC_OVER);
                }
            }
        }
    }

    void draw_paint(Surface &dst, FT_OpaquePaint opaque, const Mat23 &ctm, uint32_t depth)
    {
        if (depth >= kMaxDepth) return;
        FT_COLR_Paint p;
        if (!FT_Get_Paint(face, opaque, &p)) return;

        if (is_transform_format(p.format)) {
            Mat23 child_ctm = apply_transform_paint(p, ctm);
            draw_paint(dst, transform_child(p), child_ctm, depth + 1u);
            return;
        }

        switch (p.format) {
        case FT_COLR_PAINTFORMAT_COLR_LAYERS: {
            FT_LayerIterator it = p.u.colr_layers.layer_iterator;
            FT_OpaquePaint layer;
            while (FT_Get_Paint_Layers(face, &it, &layer)) {
                draw_paint(dst, layer, ctm, depth + 1u);
            }
            break;
        }
        case FT_COLR_PAINTFORMAT_GLYPH: {
            MaskRect mask;
            if (!rasterize_outline_mask(p.u.glyph.glyphID, ctm, mask)) return;
            /* Unwrap any transform chain on the fill paint to see if it is a direct leaf. */
            FT_OpaquePaint cur = p.u.glyph.paint;
            Mat23 fill_ctm = ctm;
            FT_COLR_Paint fp;
            uint32_t unwrap = 0;
            bool ok = false;
            while (unwrap < kMaxDepth && FT_Get_Paint(face, cur, &fp)) {
                if (is_transform_format(fp.format)) {
                    fill_ctm = apply_transform_paint(fp, fill_ctm);
                    cur = transform_child(fp);
                    unwrap++;
                } else {
                    ok = true;
                    break;
                }
            }
            if (!ok) return;
            if (fp.format == FT_COLR_PAINTFORMAT_SOLID ||
                fp.format == FT_COLR_PAINTFORMAT_LINEAR_GRADIENT ||
                fp.format == FT_COLR_PAINTFORMAT_RADIAL_GRADIENT ||
                fp.format == FT_COLR_PAINTFORMAT_SWEEP_GRADIENT) {
                fill_masked_leaf(dst, &mask, fp, fill_ctm);
            } else {
                Surface tmp(dst.w, dst.h);
                draw_paint(tmp, p.u.glyph.paint, ctm, depth + 1u);
                for (int y = mask.y0; y < mask.y0 + mask.h; ++y) {
                    RgbaF *drow = dst.px.data() + static_cast<size_t>(y) * static_cast<size_t>(dst.w);
                    const RgbaF *srow = tmp.px.data() + static_cast<size_t>(y) * static_cast<size_t>(tmp.w);
                    const uint8_t *mrow = mask.cov.data() + static_cast<size_t>(y - mask.y0) * static_cast<size_t>(mask.w);
                    for (int x = mask.x0; x < mask.x0 + mask.w; ++x) {
                        float m = static_cast<float>(mrow[x - mask.x0]) / 255.0f;
                        if (m <= 0.0f) continue;
                        RgbaF s = {srow[x].r * m, srow[x].g * m, srow[x].b * m, srow[x].a * m};
                        drow[x] = composite_pixel(s, drow[x], FT_COLR_COMPOSITE_SRC_OVER);
                    }
                }
            }
            break;
        }
        case FT_COLR_PAINTFORMAT_COLR_GLYPH: {
            FT_OpaquePaint sub = {nullptr, 0};
            if (FT_Get_Color_Glyph_Paint(face, p.u.colr_glyph.glyphID, FT_COLOR_NO_ROOT_TRANSFORM, &sub)) {
                draw_paint(dst, sub, ctm, depth + 1u);
            }
            break;
        }
        case FT_COLR_PAINTFORMAT_COMPOSITE: {
            Surface backdrop(dst.w, dst.h);
            Surface source(dst.w, dst.h);
            draw_paint(backdrop, p.u.composite.backdrop_paint, ctm, depth + 1u);
            draw_paint(source, p.u.composite.source_paint, ctm, depth + 1u);
            for (int y = clip.y0; y < clip.y1; ++y) {
                RgbaF *drow = dst.px.data() + static_cast<size_t>(y) * static_cast<size_t>(dst.w);
                const RgbaF *brow = backdrop.px.data() + static_cast<size_t>(y) * static_cast<size_t>(backdrop.w);
                const RgbaF *srow = source.px.data() + static_cast<size_t>(y) * static_cast<size_t>(source.w);
                for (int x = clip.x0; x < clip.x1; ++x) {
                    if (srow[x].a <= 0.0f && brow[x].a <= 0.0f) continue;
                    RgbaF c = composite_pixel(srow[x], brow[x], p.u.composite.composite_mode);
                    drow[x] = composite_pixel(c, drow[x], FT_COLR_COMPOSITE_SRC_OVER);
                }
            }
            break;
        }
        case FT_COLR_PAINTFORMAT_SOLID:
        case FT_COLR_PAINTFORMAT_LINEAR_GRADIENT:
        case FT_COLR_PAINTFORMAT_RADIAL_GRADIENT:
        case FT_COLR_PAINTFORMAT_SWEEP_GRADIENT:
            fill_masked_leaf(dst, nullptr, p, ctm);
            break;
        default:
            break;
        }
    }
};

struct AuditWalkState {
    FT_Face face = nullptr;
    PocColrAuditStats *stats = nullptr;
    uint32_t cur_layers = 0;
    bool has_non_src_over = false;
    bool has_sweep = false;
    bool has_skew = false;
};

static void audit_colorline(FT_Face face, FT_ColorLine cl, PocColrAuditStats &stats)
{
    if (static_cast<uint32_t>(cl.extend) < 3u) stats.extend_counts[cl.extend]++;
    uint32_t stops = 0;
    FT_ColorStop st;
    while (FT_Get_Colorline_Stops(face, &st, &cl.color_stop_iterator)) stops++;
    if (stops > stats.max_stops) stats.max_stops = stops;
}

static void audit_walk(AuditWalkState &st, FT_OpaquePaint opaque, uint32_t depth)
{
    if (depth >= kMaxDepth) return;
    if (depth > st.stats->max_depth) st.stats->max_depth = depth;
    FT_COLR_Paint p;
    if (!FT_Get_Paint(st.face, opaque, &p)) return;
    if (p.format < FT_COLR_PAINT_FORMAT_MAX) {
        st.stats->format_counts[p.format]++;
    } else {
        st.stats->unsupported_format_count++;
    }
    switch (p.format) {
    case FT_COLR_PAINTFORMAT_COLR_LAYERS: {
        FT_LayerIterator it = p.u.colr_layers.layer_iterator;
        FT_OpaquePaint layer;
        while (FT_Get_Paint_Layers(st.face, &it, &layer)) {
            st.cur_layers++;
            audit_walk(st, layer, depth + 1u);
        }
        break;
    }
    case FT_COLR_PAINTFORMAT_GLYPH:
        audit_walk(st, p.u.glyph.paint, depth + 1u);
        break;
    case FT_COLR_PAINTFORMAT_COLR_GLYPH: {
        FT_OpaquePaint sub = {nullptr, 0};
        if (FT_Get_Color_Glyph_Paint(st.face, p.u.colr_glyph.glyphID, FT_COLOR_NO_ROOT_TRANSFORM, &sub)) {
            audit_walk(st, sub, depth + 1u);
        }
        break;
    }
    case FT_COLR_PAINTFORMAT_TRANSFORM:
        audit_walk(st, p.u.transform.paint, depth + 1u);
        break;
    case FT_COLR_PAINTFORMAT_TRANSLATE:
        audit_walk(st, p.u.translate.paint, depth + 1u);
        break;
    case FT_COLR_PAINTFORMAT_SCALE:
        audit_walk(st, p.u.scale.paint, depth + 1u);
        break;
    case FT_COLR_PAINTFORMAT_ROTATE:
        audit_walk(st, p.u.rotate.paint, depth + 1u);
        break;
    case FT_COLR_PAINTFORMAT_SKEW:
        st.has_skew = true;
        audit_walk(st, p.u.skew.paint, depth + 1u);
        break;
    case FT_COLR_PAINTFORMAT_LINEAR_GRADIENT:
        audit_colorline(st.face, p.u.linear_gradient.colorline, *st.stats);
        break;
    case FT_COLR_PAINTFORMAT_RADIAL_GRADIENT:
        audit_colorline(st.face, p.u.radial_gradient.colorline, *st.stats);
        break;
    case FT_COLR_PAINTFORMAT_SWEEP_GRADIENT:
        st.has_sweep = true;
        audit_colorline(st.face, p.u.sweep_gradient.colorline, *st.stats);
        break;
    case FT_COLR_PAINTFORMAT_COMPOSITE:
        if (p.u.composite.composite_mode < FT_COLR_COMPOSITE_MAX) {
            st.stats->composite_mode_counts[p.u.composite.composite_mode]++;
        }
        if (p.u.composite.composite_mode != FT_COLR_COMPOSITE_SRC_OVER) {
            st.has_non_src_over = true;
        }
        audit_walk(st, p.u.composite.backdrop_paint, depth + 1u);
        audit_walk(st, p.u.composite.source_paint, depth + 1u);
        break;
    default:
        break;
    }
}

} /* namespace */

void poc_ft_audit_colr(FT_Face face, PocColrAuditStats &out_stats)
{
    out_stats = PocColrAuditStats{};
    if (face == nullptr) return;
    FT_Set_Pixel_Sizes(face, 0, 64);
    out_stats.total_glyphs = static_cast<uint32_t>(face->num_glyphs);
    for (uint32_t gid = 0; gid < out_stats.total_glyphs; ++gid) {
        FT_OpaquePaint root = {nullptr, 0};
        if (FT_Get_Color_Glyph_Paint(face, gid, FT_COLOR_NO_ROOT_TRANSFORM, &root)) {
            out_stats.colr_v1_glyphs++;
            FT_ClipBox cb;
            if (FT_Get_Color_Glyph_ClipBox(face, gid, &cb)) {
                out_stats.clipbox_glyphs++;
            }
            AuditWalkState st;
            st.face = face;
            st.stats = &out_stats;
            audit_walk(st, root, 0);
            if (st.cur_layers > out_stats.max_layers_in_glyph) {
                out_stats.max_layers_in_glyph = st.cur_layers;
                out_stats.max_layers_gid = gid;
            }
            if (st.has_non_src_over) {
                out_stats.non_src_over_glyphs++;
                if (out_stats.sample_composite_gids.size() < 8u) out_stats.sample_composite_gids.push_back(gid);
            }
            if (st.has_sweep) {
                out_stats.sweep_glyphs++;
                if (out_stats.sample_sweep_gids.size() < 8u) out_stats.sample_sweep_gids.push_back(gid);
            }
            if (st.has_skew) {
                out_stats.skew_glyphs++;
                if (out_stats.sample_skew_gids.size() < 8u) out_stats.sample_skew_gids.push_back(gid);
            }
        } else {
            FT_LayerIterator it;
            it.p = nullptr;
            FT_UInt lg = 0, lc = 0;
            if (FT_Get_Color_Glyph_Layer(face, gid, &lg, &lc, &it)) {
                out_stats.colr_v0_only_glyphs++;
            }
        }
    }
}

bool poc_ft_render_color_glyph(FT_Library ft_lib,
                               FT_Face face,
                               uint32_t glyph_id,
                               float size_px,
                               int canvas_w,
                               int canvas_h,
                               float base_x,
                               float base_y,
                               PocRgbaImage &out_img,
                               bool *out_used_v1)
{
    if (out_used_v1) *out_used_v1 = false;
    out_img.width = canvas_w;
    out_img.height = canvas_h;
    out_img.pixels.assign(static_cast<size_t>(canvas_w) * static_cast<size_t>(canvas_h) * 4u, 0u);
    if (ft_lib == nullptr || face == nullptr || canvas_w <= 0 || canvas_h <= 0) return false;

    /* Set exact 26.6 fractional pixel size so root transform matches DirectWrite fontEmSize. */
    FT_Size_RequestRec req;
    std::memset(&req, 0, sizeof(req));
    req.type = FT_SIZE_REQUEST_TYPE_NOMINAL;
    req.width = static_cast<FT_Long>(std::llround(static_cast<double>(size_px) * 64.0));
    req.height = req.width;
    req.horiResolution = 0;
    req.vertResolution = 0;
    if (FT_Request_Size(face, &req) != 0) return false;

    FT_Palette_Data pd;
    FT_Color *palette = nullptr;
    uint16_t palette_count = 0;
    if (FT_Palette_Data_Get(face, &pd) == 0 && pd.num_palettes > 0) {
        if (FT_Palette_Select(face, 0, &palette) == 0) {
            palette_count = pd.num_palette_entries;
        }
    }

    Surface surf(canvas_w, canvas_h);
    ColrRenderer r;
    r.ft_lib = ft_lib;
    r.face = face;
    r.palette = palette;
    r.palette_count = palette_count;
    r.canvas_w = canvas_w;
    r.canvas_h = canvas_h;
    r.base_x = static_cast<double>(base_x);
    r.base_y = static_cast<double>(base_y);
    r.clip = {0, 0, canvas_w, canvas_h};

    FT_OpaquePaint root = {nullptr, 0};
    if (FT_Get_Color_Glyph_Paint(face, glyph_id, FT_COLOR_INCLUDE_ROOT_TRANSFORM, &root)) {
        if (out_used_v1) *out_used_v1 = true;
        FT_ClipBox cb;
        if (FT_Get_Color_Glyph_ClipBox(face, glyph_id, &cb)) {
            double xs[4] = {cb.bottom_left.x / 64.0, cb.top_left.x / 64.0, cb.top_right.x / 64.0, cb.bottom_right.x / 64.0};
            double ys[4] = {cb.bottom_left.y / 64.0, cb.top_left.y / 64.0, cb.top_right.y / 64.0, cb.bottom_right.y / 64.0};
            double min_x = *std::min_element(xs, xs + 4);
            double max_x = *std::max_element(xs, xs + 4);
            double min_y = *std::min_element(ys, ys + 4);
            double max_y = *std::max_element(ys, ys + 4);
            r.clip.x0 = std::max(0, static_cast<int>(std::floor(r.base_x + min_x)));
            r.clip.x1 = std::min(canvas_w, static_cast<int>(std::ceil(r.base_x + max_x)));
            r.clip.y0 = std::max(0, static_cast<int>(std::floor(r.base_y - max_y)));
            r.clip.y1 = std::min(canvas_h, static_cast<int>(std::ceil(r.base_y - min_y)));
        }
        Mat23 ident;
        r.draw_paint(surf, root, ident, 0u);
    } else {
        /* Fallback to COLRv0 layers if present. */
        FT_LayerIterator it;
        it.p = nullptr;
        FT_UInt lg = 0, lc = 0;
        double scale = static_cast<double>(size_px) / static_cast<double>(face->units_per_EM);
        Mat23 root_m;
        root_m.xx = scale;
        root_m.yy = scale;
        bool any = false;
        while (FT_Get_Color_Glyph_Layer(face, glyph_id, &lg, &lc, &it)) {
            any = true;
            MaskRect mask;
            if (!r.rasterize_outline_mask(lg, root_m, mask)) continue;
            FT_ColorIndex ci;
            ci.palette_index = static_cast<FT_UInt16>(lc);
            ci.alpha = 16384;
            FT_COLR_Paint solid;
            solid.format = FT_COLR_PAINTFORMAT_SOLID;
            solid.u.solid.color = ci;
            r.fill_masked_leaf(surf, &mask, solid, root_m);
        }
        if (!any) {
            /* Monochrome outline fallback. */
            MaskRect mask;
            if (r.rasterize_outline_mask(glyph_id, root_m, mask)) {
                FT_ColorIndex ci;
                ci.palette_index = 0xFFFFu;
                ci.alpha = 16384;
                FT_COLR_Paint solid;
                solid.format = FT_COLR_PAINTFORMAT_SOLID;
                solid.u.solid.color = ci;
                r.fill_masked_leaf(surf, &mask, solid, root_m);
            }
        }
    }

    for (size_t i = 0; i < surf.px.size(); ++i) {
        out_img.pixels[i * 4u + 0u] = static_cast<uint8_t>(std::lround(clamp01(surf.px[i].r) * 255.0f));
        out_img.pixels[i * 4u + 1u] = static_cast<uint8_t>(std::lround(clamp01(surf.px[i].g) * 255.0f));
        out_img.pixels[i * 4u + 2u] = static_cast<uint8_t>(std::lround(clamp01(surf.px[i].b) * 255.0f));
        out_img.pixels[i * 4u + 3u] = static_cast<uint8_t>(std::lround(clamp01(surf.px[i].a) * 255.0f));
    }
    return true;
}
