// Strokes with dashes, trimming and every paint (lnv_canvas_stroke_shape, RFC-0029 section 5.2).
// SPDX-License-Identifier: MIT
//
// Runs behind vs_main. An instance is a rectangle with round corners, an arc or circle, or one straight piece of a polyline or a
// flattened path. The shader finds out where along the line a pixel is, and how much of it the dashes there cover. The CPU does not
// cut the line into dashes, so that their number costs nothing, and an offset that moves changes one number.
//
// Words: s = length along the contour from its beginning; v = distance from the line; "joined" = the line is drawn on both sides of
// a corner, or of the place where a closed contour begins and ends, so that there are no caps but a join.

#include "render2d_fx.hlsli"

// In the record of the style, behind the paint; LnvR2dFxStroke_ in render2d_internal.h.
static const int FX_LINE = 8;        // half the width, cap, number of dashes, all dashes together
static const int FX_DASH = 9;        // length of the pattern, offset (0 <= offset < length), 0, 0
static const int FX_TRIM = 10;       // two ranges of the length of the whole shape; the second is empty if x > y
static const int FX_DASHES = 12;     // (on, off, on, off): where a dash begins and ends in the pattern

static const int CAP_ROUND = 1;
static const int CAP_SQUARE = 2;

static const int SHAPE_PIECE = 0;    // a straight piece
static const int SHAPE_RRECT = 1;
static const int SHAPE_ARC = 2;

static const int END_OPEN = 0;       // the contour ends here
static const int END_SMOOTH = 1;     // the next piece goes on in nearly the same direction
static const int END_CORNER = 2;

static const int FAR_ROUND = 1;      // beyond the piece on the other side of a corner there is a round join or cap
static const int FAR_SQUARE = 2;     // a square cap

static const int JOIN_MITER = 0;
static const int JOIN_ROUND = 1;
static const int JOIN_BEVEL = 2;

static const float FAR = 1e9;

// What happens where a look at the line ends.
static const int STOP_CUT = 0;       // cut straight
static const int STOP_CAP = 1;       // a cap
static const int STOP_ON = 2;        // it goes on to somewhere else: as if there were no end
static const int STOP_JOIN = 3;      // joined corner: hard cut for straddling dash, caps still draw for dashes past it
static const int STOP_SMOOTH = 4;    // joined smooth curve vertex: like STOP_JOIN, keeping BUTT dash/trim ends past the vertex

// The instance and the pixel, for the functions below.
static int g_st;
static int g_shape;
static float2 g_p;                   // the pixel, in the space of the instance
static float2 g_jx, g_jy;            // what one pixel of the pass is there
static float g_hw;
static int g_cap;
static float g_fit;                  // the dashes are this much longer than the style says
static float g_total;                // length of the contour
static float g_before;               // length of the contours before this one
static float2 g_size;                // RRECT: half of the size; ARC: radius, angle; PIECE: length
static float4 g_radii;               // RRECT: of the middle of the line
static float2 g_prev, g_next;        // PIECE: the points before and after it

// The direction of `v`; there is one also if it has no length.
float2 direction(float2 v)
{
    float len = length(v);
    return (len > 1e-6) ? (v / len) : float2(1.0, 0.0);
}

float px_along(float2 g) { return local_px_width(g, g_jx, g_jy); }

// --- Where on the line a length is --------------------------------------------------------------

// Clockwise from the left end of the upper side, behind the corner.
float2 rrect_point(float s)
{
    float2 h = g_size;
    float4 r = g_radii;   // top left, top right, bottom right, bottom left
    float2 at = float2(-h.x + r.x, -h.y);
    float2 dir = float2(1.0, 0.0);
    float radius = r.y;
    float len = 2.0 * h.x - r.x - r.y;
    float2 res = at;
    bool found = false;
    s -= g_total * floor(s / g_total);
    [unroll]
    for (int k = 0; k < 4; ++k)
    {
        if (!found)
        {
            if (s <= len)
            {
                res = at + dir * s;
                found = true;
            }
            else
            {
                s -= len;
                at += dir * len;
                float2 inward = float2(-dir.y, dir.x);   // to the right of the direction, y down
                float a = (radius > 0.0) ? (s / radius) : 2.0;
                if (a <= 0.5 * LNV_PI)
                {
                    res = at + radius * (dir * sin(a) + inward * (1.0 - cos(a)));
                    found = true;
                }
                else
                {
                    s -= 0.5 * LNV_PI * radius;
                    at += radius * (dir + inward);
                    dir = inward;
                    if (k == 0) { len = 2.0 * h.y - r.y - r.z; radius = r.z; }
                    else if (k == 1) { len = 2.0 * h.x - r.z - r.w; radius = r.w; }
                    else { len = 2.0 * h.y - r.w - r.x; radius = r.x; }
                }
            }
        }
    }
    return found ? res : float2(-h.x + r.x, -h.y);
}

// The straight line that a length is measured on: FAR in `length_at` = the instance's own line.
static bool g_side;                  // measure on this straight line instead:
static float2 g_side_at;             // the point of it at length g_side_s
static float2 g_side_dir;
static float g_side_s;

float2 line_point(float s)
{
    float2 res;
    if (g_side)
    {
        res = g_side_at + g_side_dir * (s - g_side_s);
    }
    else if (g_shape == SHAPE_RRECT)
    {
        res = rrect_point(s);
    }
    else if (g_shape == SHAPE_ARC)
    {
        float a = s / g_size.x;
        res = g_size.x * float2(cos(a), sin(a));
    }
    else
    {
        float d = s - g_side_s;      // g_side_s: length at the beginning of the piece
        res = float2(d, 0.0);
        // Past its ends the line goes on to the next points.
        if (d < 0.0 && dot(g_prev, g_prev) > 0.0) res = normalize(g_prev) * -d;
        float2 n = g_next - float2(g_size.x, 0.0);
        if (d > g_size.x && dot(n, n) > 0.0) res = float2(g_size.x, 0.0) + normalize(n) * (d - g_size.x);
    }
    return res;
}

// --- Dashes -------------------------------------------------------------------------------------

float2 dash_range(int i)
{
    float4 q = fx_style[g_st + FX_DASHES + (i >> 1)];
    return ((i & 1) != 0) ? q.zw : q.xy;
}

// Is the line drawn directly after (side > 0) or before (side < 0) length `s`?
bool drawn_at(float s, float side)
{
    int count = (int)(fx_style[g_st + FX_LINE].z + 0.5);
    float4 trim = fx_style[g_st + FX_TRIM];
    // Lengths are rounded, and a corner may be exactly where a dash ends: a little to that side decides.
    float t = s + g_before + side * (1e-4 * g_hw + 1e-6 * (g_before + g_total));
    bool in_trim = (t >= trim.x && t <= trim.y) || (t >= trim.z && t <= trim.w);
    bool on = count == 0;
    if (in_trim && count > 0)
    {
        float2 pat = fx_style[g_st + FX_DASH].xy * g_fit;
        float x = s + pat.y;
        x -= pat.x * floor(x / pat.x);
        x += side * (1e-4 * g_hw + 1e-6 * g_total);
        if (x < 0.0) x += pat.x;
        if (x >= pat.x) x -= pat.x;
        [loop]
        for (int i = 0; i < count; ++i)
        {
            float2 d = dash_range(i) * g_fit;
            on = on || (x >= d.x && x < d.y);
        }
    }
    return in_trim && on;
}

// Is it drawn before length `s0` and after `s1`? They are the same place: a corner, or the end and the beginning of the contour.
bool both_sides(float s0, float s1)
{
    bool res = true;
    [loop]
    for (int k = 0; k < 2; ++k)
    {
        res = res && drawn_at((k == 0) ? s0 : s1, (k == 0) ? -1.0 : 1.0);
    }
    return res;
}

// Coverage by the line between lengths a and b, across `cv`. Ends with a cap (ca, cb) or are cut straight. A round cap that the
// pixel lies in or behind is only noted: of those before the pixel only the last one counts, and of those after it the first.
static float g_cap_before;
static float g_cap_after;

float piece_cov(float s, float px, float cv, float a, float b, bool ca, bool cb)
{
    float ext = (g_cap == CAP_SQUARE) ? g_hw : 0.0;
    float lo = ca ? (a - ext) : a;
    float hi = cb ? (b + ext) : b;
    bool here = true;
    if (g_cap == CAP_ROUND)
    {
        if (ca)
        {
            if (s < a) { g_cap_after = min(g_cap_after, a); here = false; }
            lo = s - px;
        }
        if (cb)
        {
            if (s > b) { g_cap_before = max(g_cap_before, b); here = false; }
            hi = s + px;
        }
    }
    return here ? (cv * saturate((min(s + 0.5 * px, hi) - max(s - 0.5 * px, lo)) / px)) : 0.0;
}

// Coverage by a disc around the line at length `at`. Not in the loop over the dashes: there the compiler for Adreno (750, Vulkan and
// OpenGL ES) mixes up what the branches of line_point give, and the gaps between round dashes are filled.
float disc_cov(float at)
{
    float2 d = g_p - line_point(at);
    float len = length(d);
    float2 g = (len > 1e-6) ? (d / len) : float2(1.0, 0.0);
    return saturate(0.5 - (len - g_hw) / px_along(g));
}

// Coverage by everything that is drawn between lengths lo and hi, seen from a pixel beside length `s`.
float run_cov(float s, float v, float px, float px_v, float lo, float hi, int stop_lo, int stop_hi)
{
    float4 ln = fx_style[g_st + FX_LINE];
    float4 trim = fx_style[g_st + FX_TRIM] - g_before;
    float2 pat = fx_style[g_st + FX_DASH].xy * g_fit;
    int count = (int)(ln.z + 0.5);
    float cv = saturate(0.5 - (abs(v) - g_hw) / px_v);
    float res = 0.0;
    float eps = 2e-4 * g_hw + 2e-6 * (g_before + g_total);
    int ranges = (trim.z <= trim.w) ? 2 : 1;
    [loop]
    for (int t = 0; t < ranges; ++t)
    {
        float2 tr = (t == 0) ? trim.xy : trim.zw;
        float l = max(lo, tr.x);
        float h = min(hi, tr.y);
        int cl = (tr.x > lo + eps) ? STOP_CAP : stop_lo;
        int ch = (tr.y < hi - eps) ? STOP_CAP : stop_hi;
        if (h > l || (h == l && lo == hi))   // a contour without length is a dot
        {
            float sum = 0.0;
            float dense = (count == 0) ? 0.0 : saturate(2.0 - pat.x / px);   // too fine to see: the mean
            g_cap_before = -FAR;
            g_cap_after = FAR;
            bool cl_join = cl == STOP_JOIN || cl == STOP_SMOOTH;
            bool ch_join = ch == STOP_JOIN || ch == STOP_SMOOTH;
            if (count == 0)
            {
                if ((!cl_join || s >= l) && (!ch_join || s <= h))
                {
                    float a_end = (cl == STOP_SMOOTH && g_cap == 0) ? tr.x : ((cl == STOP_ON || cl_join) ? -FAR : l);
                    float b_end = (ch == STOP_SMOOTH && g_cap == 0) ? tr.y : ((ch == STOP_ON || ch_join) ? FAR : h);
                    sum = piece_cov(s, px, cv, a_end, b_end, cl == STOP_CAP, ch == STOP_CAP);
                }
            }
            else
            {
                float at = clamp(s, l, h);
                if (dense < 1.0)
                {
                    [loop]
                    for (int i = 0; i < count; ++i)
                    {
                        float2 d = dash_range(i);
                        // A dash without a length is a dot. Its ends are not compared: a compiler may calculate them in two ways.
                        bool is_dot = d.y <= d.x;
                        d *= g_fit;
                        float n = floor((at + pat.y - 0.5 * (d.x + d.y)) / pat.x + 0.5);
                        [loop]
                        for (int j = -1; j <= 1; ++j)
                        {
                            float a0 = d.x - pat.y + (n + (float)j) * pat.x;
                            float b0 = a0 + (d.y - d.x);
                            float a = max(a0, l);
                            float b = min(b0, h);
                            bool seen = b > a || (b == a && lo == hi);
                            if (is_dot)
                            {
                                seen = a0 >= l - eps && a0 <= h + eps;
                                a = clamp(a0, l, h);
                                b0 = a0;
                                b = a;
                            }
                            if (seen)
                            {
                                bool join_a = cl_join && a0 <= l + eps;
                                bool join_b = ch_join && b0 >= h - eps;
                                if (!(join_a && s < l) && !(join_b && s > h))
                                {
                                    bool on_a = (cl == STOP_ON || cl_join) && a0 <= l + eps;
                                    bool on_b = (ch == STOP_ON || ch_join) && b0 >= h - eps;
                                    // A dash that begins exactly at a corner has no cap there if the corner is joined.
                                    bool ca = !on_a && (cl == STOP_CAP || a0 > l + eps);
                                    bool cb = !on_b && (ch == STOP_CAP || b0 < h - eps);
                                    float a_end = on_a ? ((cl == STOP_SMOOTH && g_cap == 0) ? max(a0, tr.x) : -FAR) : a;
                                    float b_end = on_b ? ((ch == STOP_SMOOTH && g_cap == 0) ? min(b0, tr.y) : FAR) : b;
                                    sum += piece_cov(s, px, cv, a_end, b_end, ca, cb);
                                }
                            }
                        }
                    }
                }
            }
            // On the inner side of a bend the way along the line is longer than the distance.
            float reach = 4.0 * g_hw + 2.0 * px;
            if (s - g_cap_before < reach) sum += disc_cov(g_cap_before);
            if (g_cap_after - s < reach) sum += disc_cov(g_cap_after);
            if (dense > 0.0)
            {
                if ((cl_join && s < l) || (ch_join && s > h))
                {
                    sum = lerp(sum, 0.0, dense);
                }
                else
                {
                    float ext = (g_cap == 0) ? 0.0 : ((g_cap == CAP_SQUARE) ? g_hw : sqrt(max(g_hw * g_hw - v * v, 0.0)));
                    float mean = min((ln.w * g_fit + 2.0 * ext * (float)count) / pat.x, 1.0);
                    float l_end = cl_join ? -FAR : l;
                    float h_end = ch_join ? FAR : h;
                    float ends = saturate((min(s + 0.5 * px, h_end) - max(s - 0.5 * px, l_end)) / px);
                    sum = lerp(sum, mean * cv * ends, dense);
                }
            }
            res = max(res, (count == 0) ? sum : min(sum, cv));   // caps of two dashes may overlap, but not outside of the line
        }
    }
    return res;
}

// --- Looks ---------------------------------------------------------------------------------------

// The coverage of a pixel is the most of up to four looks at the line. The compiler writes run_cov out wherever it is called, so
// the shapes only note down what to look at, and one loop does it.
static float4 look_at[4];            // s, v, size of a pixel along and across the line
static float4 look_run[4];           // lo, hi, STOP_* at lo and at hi
static float4 look_side[4];          // a point of the straight line to measure on, and its direction
static float2 look_side_s[4];        // the length at that point; 1 = use that line
static bool look_used[4];
static float g_join;                 // this is covered anyway: the shape of a join

void look(int n, float s, float v, float px, float px_v, float lo, float hi, int stop_lo, int stop_hi)
{
    look_at[n] = float4(s, v, max(px, 1e-6), px_v);
    look_run[n] = float4(lo, hi, (float)stop_lo, (float)stop_hi);
    look_side[n] = float4(0.0, 0.0, 1.0, 0.0);
    look_side_s[n] = float2(g_side_s, 0.0);
    look_used[n] = true;
}

// Along the straight line through `at`, which has length s_at, in direction `dir`.
void look_beside(int n, float2 at, float2 dir, float s_at, float lo, float hi, int stop_lo, int stop_hi)
{
    float2 d = g_p - at;
    float2 across = float2(-dir.y, dir.x);
    float v = dot(d, across);
    float px_v = px_along(across);
    if (abs(v) < g_hw + px_v)
    {
        look(n, s_at + dot(d, dir), v, px_along(dir), px_v, lo, hi, stop_lo, stop_hi);
        look_side[n] = float4(at, dir);
        look_side_s[n] = float2(s_at, 1.0);
    }
}

float look_all()
{
    float res = g_join;
    [loop]
    for (int n = 0; n < 4; ++n)
    {
        // Not look_at[n]: an array with a variable index is kept in memory on mobile GPUs, and lines took twice as long.
        bool used = (n == 0) ? look_used[0] : ((n == 1) ? look_used[1] : ((n == 2) ? look_used[2] : look_used[3]));
        if (used)
        {
            float4 q = (n == 0) ? look_at[0] : ((n == 1) ? look_at[1] : ((n == 2) ? look_at[2] : look_at[3]));
            float4 e = (n == 0) ? look_run[0] : ((n == 1) ? look_run[1] : ((n == 2) ? look_run[2] : look_run[3]));
            float4 side = (n == 0) ? look_side[0] : ((n == 1) ? look_side[1] : ((n == 2) ? look_side[2] : look_side[3]));
            float2 side_s = (n == 0) ? look_side_s[0] : ((n == 1) ? look_side_s[1] : ((n == 2) ? look_side_s[2] : look_side_s[3]));
            g_side = side_s.y > 0.5;
            g_side_s = side_s.x;
            g_side_at = side.xy;
            g_side_dir = side.zw;
            float c = run_cov(q.x, q.y, q.z, q.w, e.x, e.y, (int)(e.z + 0.5), (int)(e.w + 0.5));
            res = max(res, c);
        }
    }
    return res;
}

// --- Joins --------------------------------------------------------------------------------------

// Coverage of the outer side of a corner where the line turns from direction d0 to d1; `p` is relative to the corner.
float join_cov(float2 p, float2 d0, float2 d1, int join)
{
    float2 n0 = float2(-d0.y, d0.x);
    float2 n1 = float2(-d1.y, d1.x);
    float v0 = dot(p, n0);
    float v1 = dot(p, n1);
    float res;
    if (join == JOIN_ROUND)
    {
        float len = length(p);
        float2 g = (len > 1e-6) ? (p / len) : n0;
        res = saturate(0.5 - (len - g_hw) / px_along(g));
    }
    else
    {
        res = min(saturate(0.5 - (abs(v0) - g_hw) / px_along(n0)), saturate(0.5 - (abs(v1) - g_hw) / px_along(n1)));
        if (join == JOIN_BEVEL)
        {
            float side = (d0.x * d1.y - d0.y * d1.x > 0.0) ? -1.0 : 1.0;   // where the outside is
            float2 b = side * (n0 + n1);
            float len = length(b);
            if (len > 1e-6)
            {
                b /= len;
                res = min(res, saturate(0.5 - (dot(p, b) - g_hw * dot(b, side * n0)) / px_along(b)));
            }
            else
            {
                res = min(res, saturate(0.5 - dot(p, d0) / px_along(d0)));   // straight back: nothing is left over the end
            }
        }
    }
    return res;
}

// --- A rectangle --------------------------------------------------------------------------------

// The corner at `sg` (signs of its place) of a line without a radius there. The outer radius is that of the shape.
float rect_corner_cov(float2 sg, float outer)
{
    float2 q = g_p * sg - g_size;    // from the corner of the middle of the line, outwards
    float2 g;
    float2 c = q - (g_hw - outer);
    float2 m = max(c, 0.0);
    float len = length(m);
    float d = len + min(max(c.x, c.y), 0.0) - outer;
    g = (len > 1e-6) ? (m * sg / len) : ((c.x > c.y) ? float2(sg.x, 0.0) : float2(0.0, sg.y));
    return saturate(0.5 - d / px_along(g));
}

void look_at_rrect(float4 outer)
{
    float2 h = g_size;
    float4 r = g_radii;
    float2 p = g_p;
    // Lengths at the beginning of the sides, clockwise from the upper one, and the ends of the sides.
    float w0 = 2.0 * h.x - r.x - r.y;
    float h0 = 2.0 * h.y - r.y - r.z;
    float w1 = 2.0 * h.x - r.z - r.w;
    float s1 = w0 + 0.5 * LNV_PI * r.y;
    float s2 = s1 + h0 + 0.5 * LNV_PI * r.z;
    float s3 = s2 + w1 + 0.5 * LNV_PI * r.w;
    float s3e = s3 + 2.0 * h.y - r.w - r.x;

    // The nearest point of the line: on a corner, or else on the side that is nearest.
    float s = 0.0;
    float v = -FAR;
    float px = 1.0;
    float2 g = float2(1.0, 0.0);
    int corner = -1;                 // the pixel is outside of this square corner
    float2 corner_at = float2(1.0, 1.0);
    bool round_corner = false;
    int side = -1;                   // the pixel is beside this side: upper, right, lower, left
    [loop]
    for (int k = 0; k < 4; ++k)
    {
        float2 sg = float2((k == 1 || k == 2) ? 1.0 : -1.0, (k >= 2) ? 1.0 : -1.0);
        float rk = (k == 0) ? r.x : ((k == 1) ? r.y : ((k == 2) ? r.z : r.w));
        float2 q = p * sg - (h - rk);
        if (q.x > 0.0 && q.y > 0.0)
        {
            float rho = length(q);
            if (rho - rk > v)
            {
                float s_at = (k == 0) ? s3e : ((k == 1) ? w0 : ((k == 2) ? (s1 + h0) : (s2 + w1)));
                // The angle from the side that comes before the corner.
                float2 e = (k == 1 || k == 3) ? q.xy : q.yx;
                v = rho - rk;
                s = s_at + rk * atan2(e.x, e.y);
                g = q * sg / max(rho, 1e-6);
                px = px_along(float2(-g.y, g.x)) * rk / max(rho, 1e-6);
                corner = (rk > 0.0) ? -1 : k;
                corner_at = sg;
                round_corner = rk > 0.0;
            }
        }
    }
    bool wedge = corner >= 0;
    if (!wedge && !round_corner)
    {
        float2 d = abs(p) - h;
        if (d.x > d.y)
        {
            v = d.x;
            side = (p.x > 0.0) ? 1 : 3;
            s = (p.x > 0.0) ? (s1 + p.y + h.y - r.y) : (s3 + h.y - r.w - p.y);
            g = float2(1.0, 0.0);
            px = px_along(float2(0.0, 1.0));
        }
        else
        {
            v = d.y;
            side = (p.y > 0.0) ? 2 : 0;
            s = (p.y > 0.0) ? (s2 + h.x - r.z - p.x) : (p.x + h.x - r.x);
            g = float2(0.0, 1.0);
            px = px_along(float2(1.0, 0.0));
        }
    }
    float px_v = px_along(g);
    // The tip of a square corner is further away than half the width.
    if (v < (wedge ? 1.4143 : 1.0) * g_hw + px_v && v > -2.0 * g_hw - px_v)
    {
        // Where the line goes on around a corner; a round one is no end.
        float4 before = float4(g_total, w0, s1 + h0, s2 + w1);
        bool on[4];
        [loop]
        for (int c = 0; c < 4; ++c)
        {
            on[c] = both_sides(before[c], (c == 0) ? 0.0 : before[c]);
        }
        bool seam = on[0];
        if (wedge && on[corner])
        {
            float o = (corner == 0) ? outer.x : ((corner == 1) ? outer.y : ((corner == 2) ? outer.z : outer.w));
            g_join = rect_corner_cov(corner_at, min(o, g_hw));
        }
        else
        {
            if (!wedge)
            {
                // Along a round corner to the next side, but not around a square one: there caps go straight on.
                float lo = 0.0;
                float hi = g_total;
                int stop_lo = seam ? STOP_ON : STOP_CAP;
                int stop_hi = stop_lo;
                if (side >= 0)
                {
                    int e = (side + 1) & 3;
                    float2 ends_s = (side == 0) ? float2(0.0, w0) : ((side == 1) ? float2(s1, s1 + h0) : ((side == 2) ? float2(s2, s2 + w1) : float2(s3, s3e)));
                    if (r[side] <= 0.0) { lo = ends_s.x; stop_lo = on[side] ? STOP_ON : STOP_CAP; }
                    if (r[e] <= 0.0) { hi = ends_s.y; stop_hi = on[e] ? STOP_ON : STOP_CAP; }
                }
                look(0, s, v, px, px_v, lo, hi, stop_lo, stop_hi);
                // Caps reach over the beginning.
                if (!seam && g_cap != 0 && r.x > 0.0) look(1, (s < 0.5 * g_total) ? (s + g_total) : (s - g_total), v, px, px_v, 0.0, g_total, STOP_CAP, STOP_CAP);
            }
            // Beside a corner the other side is near as well.
            int4 ends = int4((!on[0] && r.x <= 0.0) ? STOP_CAP : STOP_CUT, (!on[1] && r.y <= 0.0) ? STOP_CAP : STOP_CUT,
                             (!on[2] && r.z <= 0.0) ? STOP_CAP : STOP_CUT, (!on[3] && r.w <= 0.0) ? STOP_CAP : STOP_CUT);
            if (p.y < 0.0) look_beside(2, float2(-h.x + r.x, -h.y), float2(1.0, 0.0), 0.0, 0.0, w0, ends.x, ends.y);
            else look_beside(2, float2(h.x - r.z, h.y), float2(-1.0, 0.0), s2, s2, s2 + w1, ends.z, ends.w);
            if (p.x < 0.0) look_beside(3, float2(-h.x, h.y - r.w), float2(0.0, -1.0), s3, s3, s3e, ends.w, ends.x);
            else look_beside(3, float2(h.x, -h.y + r.y), float2(0.0, 1.0), s1, s1, s1 + h0, ends.y, ends.z);
        }
    }
}

// --- An arc from angle 0 to g_size.y ------------------------------------------------------------

void look_at_arc(bool closed)
{
    float r = g_size.x;
    float rho = length(g_p);
    float2 g = (rho > 1e-6) ? (g_p / rho) : float2(1.0, 0.0);
    float a = (rho > 1e-6) ? atan2(g_p.y, g_p.x) : 0.0;
    float mid = 0.5 * g_size.y;
    if (a < mid - LNV_PI) a += 2.0 * LNV_PI;
    float s = a * r;
    float v = rho - r;
    float px_v = px_along(g);
    float px = px_along(float2(-g.y, g.x)) * r / max(rho, 1e-6);
    if (abs(v) < 2.0 * g_hw + px_v)
    {
        bool seam = closed && both_sides(g_total, 0.0);
        look(0, s, v, px, px_v, 0.0, g_total, seam ? STOP_ON : STOP_CAP, seam ? STOP_ON : STOP_CAP);
        // Caps reach over the beginning, and over the middle of a gap that is smaller than they are.
        float turn = 2.0 * LNV_PI * r;
        if (!seam && g_cap != 0 && turn - g_total < 2.0 * g_hw + 2.0 * px) look(1, (s < 0.5 * g_total) ? (s + turn) : (s - turn), v, px, px_v, 0.0, g_total, STOP_CAP, STOP_CAP);
    }
}

// --- A straight piece of a polyline -------------------------------------------------------------

float dist2_to_line(float2 p, float2 e)   // squared distance to the line from 0 to e
{
    float t = saturate(dot(p, e) / max(dot(e, e), 1e-12));
    float2 d = p - e * t;
    return dot(d, d);
}

// Coverage by a piece from 0 to `e`, for a pixel that is beyond one of the two pieces of a corner. What is drawn beyond `e` is known
// only if it is round or a square cap.
float beyond_cov(float2 p, float2 e, int far_end)
{
    float len = length(e);
    float2 d = direction(e);
    float2 n = float2(-d.y, d.x);
    float px = px_along(d);
    float at = dot(p, d);
    float res = saturate(0.5 - (abs(dot(p, n)) - g_hw) / px_along(n)) * saturate(0.5 + at / px)
              * saturate(0.5 + (len + ((far_end == FAR_SQUARE) ? g_hw : 0.0) - at) / px);
    if (far_end == FAR_ROUND && at > len)
    {
        float2 q = p - e;
        float dist = length(q);
        res = saturate(0.5 - (dist - g_hw) / px_along((dist > 1e-6) ? (q / dist) : d));
    }
    return res;
}

// Whether the pixel belongs to this piece and not to the one behind a corner at 0. The line in the pass that divides the two has the
// same numbers in both instances, so that no pixel is drawn twice or never. Beyond the end of one of them the line says nothing: there
// a piece leaves the pixel to the other only if that covers all of it (the nearer one may end before the pixel).
bool owns(float2 p, float len, float2 other, float3 divide, float2 pixel, bool at_start, int far_mine, int far_other)
{
    float len_other = length(other);
    // On a 180-degree foldback both pieces share the same line, so a 1-ULP split at the shorter piece's end can put one
    // piece in `if` and the other in `else` (KI-2236). Step the gate back by 0.6 px there so both enter `else` at the end
    // and any 1-ULP split at the shifted boundary lies inside full coverage where the tiebreaker agrees with `divide`.
    bool foldback = other.x > 0.999 * len_other;
    float inset = foldback ? (0.6 * px_along(float2(1.0, 0.0))) : 0.0;
    bool res;
    if (p.x < len - inset && dot(p, other) < len_other * (len_other - inset))
    {
        // Rounded, because the compiler may calculate the two calls of this differently, and pixels lie exactly on the line often.
        float d = floor((dot(divide.xy, pixel) - divide.z) * 1024.0 + 0.5);
        res = at_start ? (d > 0.0) : (d <= 0.0);
    }
    else if (p.x < 0.0)
    {
        res = false;                 // beyond the other one, and this one goes the other way
    }
    else
    {
        float mine = beyond_cov(p, float2(len, 0.0), far_mine);
        float its = beyond_cov(p, other, far_other);
        // At the edge of the other one both draw: that is right for an opaque line, and nearly for others.
        res = its < 0.998;
        if (!res && mine >= 0.998)
        {
            // Both cover it: the nearer one. On a foldback both distances tie; use `divide` so one piece owns it.
            float d_mine = dist2_to_line(p, float2(len, 0.0));
            float d_its = dist2_to_line(p, other);
            float tol = 1e-4 * (d_its + 1e-3 * g_hw * g_hw);
            if (foldback && abs(d_mine - d_its) <= tol)
            {
                float d = floor((dot(divide.xy, pixel) - divide.z) * 1024.0 + 0.5);
                res = at_start ? (d > 0.0) : (d <= 0.0);
            }
            else
            {
                res = d_mine <= d_its + tol;
            }
        }
    }
    return res;
}

bool look_at_piece(float s0, int flags, float3 div0, float3 div1, float2 pixel)
{
    int start = flags & 3;
    int end = (flags >> 2) & 3;
    int join0 = (flags >> 4) & 3;
    int join1 = (flags >> 6) & 3;
    bool seam0 = (flags & 0x100) != 0;
    bool seam1 = (flags & 0x200) != 0;
    bool closed = (flags & 0x400) != 0;
    float len = g_size.x;
    float2 p = g_p;
    float2 far_p = float2(len - p.x, -p.y);              // seen from the other end, turned by 180 degrees
    float2 next = float2(len, 0.0) - g_next;
    bool mine = true;
    int cap_far = (g_cap == CAP_ROUND) ? FAR_ROUND : ((g_cap == CAP_SQUARE) ? FAR_SQUARE : 0);
    int far0 = (start == END_OPEN) ? cap_far : ((start == END_CORNER && join0 == JOIN_ROUND) ? FAR_ROUND : 0);
    int far1 = (end == END_OPEN) ? cap_far : ((end == END_CORNER && join1 == JOIN_ROUND) ? FAR_ROUND : 0);
    if (start != END_OPEN) mine = owns(p, len, g_prev, div0, pixel, true, far1, (flags >> 11) & 3);
    if (mine && end != END_OPEN) mine = owns(far_p, len, next, div1, pixel, false, far0, (flags >> 13) & 3);
    if (mine)
    {
        float2 d0 = -direction(g_prev);
        float2 d2 = direction(g_next - float2(len, 0.0));
        // On a curve: lengths are the same along the line that divides two pieces, so that a dash ends in one straight line.
        float t0 = (start == END_SMOOTH) ? (-d0.y / (1.0 + d0.x)) : 0.0;
        float t1 = (end == END_SMOOTH) ? (d2.y / (1.0 + d2.x)) : 0.0;
        float k = max(1.0 - p.y * (t0 + t1) / max(len, 1e-6), 0.05);
        float u = (p.x - p.y * t0) / k;
        float s = s0 + u;
        float px = px_along(float2(1.0, 0.0)) / k;
        float px_v = px_along(float2(0.0, 1.0));
        float s_prev = seam0 ? g_total : s0;
        float s_next = seam1 ? 0.0 : (s0 + len);
        bool check0 = start == END_CORNER || seam0;
        bool check1 = end == END_CORNER || seam1;
        bool on0 = start != END_OPEN && (!check0 || both_sides(s_prev, s0));
        bool on1 = end != END_OPEN && (!check1 || both_sides(s0 + len, s_next));
        g_side_s = s0;
        // Beyond a corner the shape of the join covers the straddling dash, while dashes starting past the corner still cap.
        bool join0_here = on0 && start == END_CORNER && p.x < 0.0;
        bool join1_here = on1 && end == END_CORNER && p.x > len;
        if (join0_here) g_join = max(g_join, join_cov(p, d0, float2(1.0, 0.0), join0));
        if (join1_here) g_join = max(g_join, join_cov(p - float2(len, 0.0), float2(1.0, 0.0), d2, join1));
        {
            // Along a curve to its neighbours, but not over the ends of the contour: there the pattern says nothing any more.
            bool runs0 = on0 && !check0;
            bool runs1 = on1 && !check1;
            float reach = 2.0 * g_hw + 2.0 * px;
            bool near_seam = closed && ((start == END_SMOOTH && s < reach) || (end == END_SMOOTH && s > g_total - reach));
            bool seam = near_seam && both_sides(g_total, 0.0);
            int stop0 = join0_here ? STOP_JOIN : ((runs0 ? seam : on0) ? STOP_ON : STOP_CAP);
            int stop1 = join1_here ? STOP_JOIN : ((runs1 ? seam : on1) ? STOP_ON : STOP_CAP);
            look(0, s, p.y, px, px_v, runs0 ? 0.0 : s0, runs1 ? g_total : (s0 + len), stop0, stop1);
            if (near_seam && !seam && g_cap != 0)
            {
                // Caps reach over the beginning.
                float over = (s < 0.5 * g_total) ? g_total : -g_total;
                look(3, s + over, p.y, px, px_v, 0.0, g_total, STOP_CAP, STOP_CAP);
                look_side_s[3] = float2(s0 + over, 0.0);
            }
        }
        // What is drawn on the pieces beside this one reaches over here: caps, and the inner side of a corner.
        if (check0) look_beside(1, float2(0.0, 0.0), d0, s_prev, s_prev - length(g_prev), s_prev, STOP_CUT, on0 ? STOP_CUT : STOP_CAP);
        if (check1) look_beside(2, float2(len, 0.0), d2, s_next, s_next, s_next + length(next), on1 ? STOP_CUT : STOP_CAP, STOP_CUT);
    }
    return mine;
}

// KI-2220: evaluate one piece from the StyleTable segment array in shared DIP space so every overlapping piece sees the
// exact same coverage and squared distance. Joined ends use STOP_JOIN when the adjacent piece or outer join covers the
// other side of the vertex (zero crease), and smooth STOP_CUT when a BUTT dash ended on the adjacent piece.
float eval_table_piece(int seg_base, int idx, float2 p_dip, out float out_d2)
{
    int row = g_st + seg_base + 2 + idx * 3;
    float4 ab = fx_style[row];
    float4 meta = fx_style[row + 1];
    float4 ext = fx_style[row + 2];
    float2 a = ab.xy;
    float2 e = ab.zw - a;
    float len = length(e);
    float2 dir = (len > 1e-6) ? (e / len) : float2(1.0, 0.0);
    float2 n = float2(-dir.y, dir.x);
    float2 rel = p_dip - a;
    float u = dot(rel, dir);
    float v = dot(rel, n);
    float px = max(px_along(dir), 1e-6);
    float px_v = max(px_along(n), 1e-6);
    out_d2 = FAR;
    // Bound strictly inside the piece's 1.5-px AA quad margin so a pixel is never yielded to a piece that does not cover it.
    if (abs(v) > g_hw + px_v || u < -ext.z - px || u > len + ext.w + px) return 0.0;

    float t_clamped = clamp(u, 0.0, len);
    float2 qd = rel - dir * t_clamped;
    out_d2 = dot(qd, qd);

    float s0 = meta.x;
    g_total = meta.y;
    g_before = meta.z;
    g_fit = meta.w;
    g_side = true;
    g_side_at = a;
    g_side_dir = dir;
    g_side_s = s0;

    int flags = (int)(ext.x + 0.5);
    int pn = (int)(ext.y + 0.5);
    int prev_idx = pn & 255;
    int next_idx = (pn >> 8) & 255;
    int start = flags & 3;
    int end = (flags >> 2) & 3;
    int join0 = (flags >> 4) & 3;
    int join1 = (flags >> 6) & 3;
    bool seam0 = (flags & 0x100) != 0;
    bool seam1 = (flags & 0x200) != 0;
    float s_prev = seam0 ? g_total : s0;
    float s_next = seam1 ? 0.0 : (s0 + len);
    bool on0 = start != END_OPEN && both_sides(s_prev, s0);
    bool on1 = end != END_OPEN && both_sides(s0 + len, s_next);

    int stop0 = STOP_CAP;
    int stop1 = STOP_CAP;
    float2 d0 = dir;
    float2 d2 = dir;
    float plen = 0.0;
    float nlen = 0.0;
    bool has_d0 = false;
    bool has_d2 = false;
    if (prev_idx < 255 && (start == END_SMOOTH || (on0 && u < 0.5 * px)))
    {
        float4 pab = fx_style[g_st + seg_base + 2 + prev_idx * 3];
        float2 pe = pab.zw - pab.xy;
        plen = length(pe);
        d0 = (plen > 1e-6) ? (pe / plen) : float2(1.0, 0.0);
        has_d0 = true;
    }
    if (next_idx < 255 && (end == END_SMOOTH || (on1 && u > len - 0.5 * px)))
    {
        float4 nab = fx_style[g_st + seg_base + 2 + next_idx * 3];
        float2 ne = nab.zw - nab.xy;
        nlen = length(ne);
        d2 = (nlen > 1e-6) ? (ne / nlen) : float2(1.0, 0.0);
        has_d2 = true;
    }
    // On a smooth curve where the pixel is outside the center of curvature (k_warp > 0.5), warp arc length along the
    // vertex bisectors so BUTT dashes stay perpendicular to the curve without blowing up on wide INSIDE ellipses.
    float u_s = u;
    float px_s = px;
    bool warped = false;
    if ((start == END_SMOOTH && has_d0) || (end == END_SMOOTH && has_d2))
    {
        float t0 = (start == END_SMOOTH && has_d0) ? (-dot(d0, n) / max(1.0 + dot(d0, dir), 1e-4)) : 0.0;
        float t1 = (end == END_SMOOTH && has_d2) ? (dot(d2, n) / max(1.0 + dot(d2, dir), 1e-4)) : 0.0;
        float k_warp = 1.0 - v * (t0 + t1) / max(len, 1e-6);
        if (k_warp > 0.5)
        {
            u_s = (u - v * t0) / k_warp;
            px_s = px / k_warp;
            warped = true;
        }
    }
    if (on0)
    {
        stop0 = (start == END_SMOOTH && warped && !seam0) ? STOP_SMOOTH : STOP_JOIN;
        if (start == END_CORNER && has_d0 && u_s < 0.5 * px_s)
        {
            float up = dot(rel, d0);
            if (up < 0.0)
            {
                float2 pn0 = float2(-d0.y, d0.x);
                if (up < -plen || !drawn_at(s_prev + up, -1.0) || abs(dot(rel, pn0)) > g_hw + 0.5 * px_along(pn0))
                {
                    stop0 = STOP_CUT;
                }
            }
        }
    }
    if (on1)
    {
        stop1 = (end == END_SMOOTH && warped && !seam1) ? STOP_SMOOTH : STOP_JOIN;
        if (end == END_CORNER && has_d2 && u_s > len - 0.5 * px_s)
        {
            float2 rel1 = p_dip - ab.zw;
            float un = dot(rel1, d2);
            if (un > 0.0)
            {
                float2 pn2 = float2(-d2.y, d2.x);
                if (un > nlen || !drawn_at(s_next + un, 1.0) || abs(dot(rel1, pn2)) > g_hw + 0.5 * px_along(pn2))
                {
                    stop1 = STOP_CUT;
                }
            }
        }
    }

    float cov = run_cov(s0 + u_s, v, px_s, px_v, s0, s0 + len, stop0, stop1);
    if (on0 && start == END_CORNER && u <= 0.0 && has_d0 && dot(rel, d0) >= 0.0)
    {
        cov = max(cov, join_cov(rel, d0, dir, join0));
    }
    if (on1 && end == END_CORNER && u >= len && has_d2)
    {
        float2 rel1 = p_dip - ab.zw;
        if (dot(rel1, d2) <= 0.0) cov = max(cov, join_cov(rel1, dir, d2, join1));
    }
    return cov;
}

float draw_table_piece(int seg_base, int my_idx, float4 nb0, float4 nb1, float2 pixel)
{
    float4 inv_m = fx_style[g_st + seg_base];
    float2 inv_t = fx_style[g_st + seg_base + 1].xy;
    float2 p_dip = inv_m.xy * pixel.x + inv_m.zw * pixel.y + inv_t;
    g_p = p_dip;
    g_jx = inv_m.xy;
    g_jy = inv_m.zw;
    float d2_mine;
    float cov = eval_table_piece(seg_base, my_idx, p_dip, d2_mine);
    if (cov <= 0.0) return 0.0;
    // Yield only to a neighbor that actually draws here and ranks higher under the strict total order (cov, -dist2, -idx).
    bool done = false;
    [loop]
    for (int w = 0; w < 8 && !done; ++w)
    {
        float f = (w < 4)
            ? ((w == 0) ? nb0.x : ((w == 1) ? nb0.y : ((w == 2) ? nb0.z : nb0.w)))
            : ((w == 4) ? nb1.x : ((w == 5) ? nb1.y : ((w == 6) ? nb1.z : nb1.w)));
        int v = (int)(f + 0.5);
        [loop]
        for (int b = 0; b < 2; ++b)
        {
            int j = v & 255;
            v = v >> 8;
            if (j >= 255) { done = true; break; }
            float d2_j;
            float cov_j = eval_table_piece(seg_base, j, p_dip, d2_j);
            if (cov_j > cov || (cov_j == cov && (d2_j < d2_mine || (d2_j == d2_mine && j < my_idx))))
            {
                return 0.0;
            }
        }
    }
    return cov;
}

float4 ps_stroke(VSOut i) : SV_Target
{
    g_jx = ddx(i.local_pos);
    g_jy = ddy(i.local_pos);
    g_p = i.local_pos;
    g_st = (int)(i.shape_size.w + 0.5);
    g_shape = (int)(i.meta_tex.x + 0.5);
    int flags = (int)(i.meta_tex.z + 0.5);
    float4 ln = fx_style[g_st + FX_LINE];
    g_hw = ln.x;
    g_cap = (int)(ln.y + 0.5);
    g_fit = i.meta_tex.y;
    g_total = i.extra_zw.x;
    g_before = i.extra_zw.y;
    g_size = i.shape_size.xy;
    g_radii = i.params;
    g_prev = i.params.xy;
    g_next = i.params.zw;
    g_side = false;
    g_side_at = float2(0.0, 0.0);
    g_side_dir = float2(1.0, 0.0);
    g_side_s = i.shape_size.z;

    g_join = 0.0;
    [unroll]
    for (int n = 0; n < 4; ++n)
    {
        look_used[n] = false;
        look_at[n] = float4(0.0, 0.0, 1.0, 1.0);
        look_run[n] = float4(0.0, 0.0, 0.0, 0.0);
        look_side[n] = float4(0.0, 0.0, 1.0, 0.0);
        look_side_s[n] = float2(0.0, 0.0);
    }

    int seg_base = (int)(fx_style[g_st + FX_DASH].z + 0.5);
    float cov = 0.0;
    if (g_shape == SHAPE_PIECE && seg_base > 0)
    {
        cov = draw_table_piece(seg_base, (int)(g_size.y + 0.5), i.paint0, float4(i.paint1_meta.xy, i.extra_zw.zw), floor(i.phys_pos) + 0.5);
    }
    else
    {
        bool mine = true;
        if (g_shape == SHAPE_RRECT) look_at_rrect(i.paint0);
        else if (g_shape == SHAPE_ARC) look_at_arc((flags & 1) != 0);
        else mine = look_at_piece(i.shape_size.z, flags, i.paint0.xyz, float3(i.extra_zw.zw, i.paint1_meta.x), floor(i.phys_pos) + 0.5);
        cov = mine ? look_all() : 0.0;
    }
    if (cov <= 0.0)
    {
        discard;
    }
    // The clip comes from the style, because geometry is kept from frame to frame.
    return fx_output(fx_paint(g_st, i.phys_pos), cov, i.phys_pos, (int)(fx_style[g_st + FX_ORIGIN].w + 0.5));
}
