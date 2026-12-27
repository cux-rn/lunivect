/*
 * Lunivect Render2D - lnv_canvas_stroke_curves: thousands of cubic Bezier curves in a few draw calls (RFC-0029 §5.6.4).
 * SPDX-License-Identifier: MIT
 *
 * The CPU puts the points into pixels, leaves out what nobody sees and decides how many straight pieces a curve needs;
 * shaders/render2d_curves.hlsl does the rest.
 */
#include "render2d_internal.h"
#include "shaders/generated/render2d_curves.h"

/* Rows of the record behind the paint; the same numbers are in the shader. */
#define R2D_CURVES_M LNV_R2D_FX_PAINT_ROWS
#define R2D_CURVES_INV (R2D_CURVES_M + 1u)
#define R2D_CURVES_ROWS (R2D_CURVES_M + 2u)

#define R2D_CURVES_TOL_PX 2.0f         /* how far the pieces of a ribbon may be from the curve; the shader knows the distance */
#define R2D_CURVES_TURN 0.75f           /* and how far a piece may turn, in radians */
#define R2D_CURVES_LONG 64u            /* pieces of the longest ribbon; what needs more is cut into parts */
#define R2D_CURVES_PARTS 64u           /* of one curve */
#define R2D_CURVES_CHUNK 4096u         /* instances in one allocation, at most */
#define R2D_CURVES_WASTE 4096u         /* vertices that another draw call may cost */

static const char r2d_curves_fn[] = "lnv_canvas_stroke_curves";

/* Lengths of ribbons, in pieces. Those of one draw call are equal. */
static const uint8_t r2d_curves_steps[10] = {3u, 4u, 6u, 8u, 12u, 16u, 24u, 32u, 48u, 64u};

typedef struct R2dCurveInst_ {
    LnvVec2 p[4];
    float ink[4];                      /* the colours, both alphas, width in DIP */
    float range[4];                    /* parameters at both ends */
} R2dCurveInst_;

typedef struct R2dCurves_ {
    LnvCanvas *c;
    LnvR2dFxStyle_ style;
    LnvR2dShaderRec_ *shader;
    LnvGpuTransient mem;
    uint32_t used, room;               /* of `mem`, in instances */
    uint32_t left;                     /* curves that are still to come */
    /* The draw call that is being put together: the last `count` of `used`. */
    uint32_t count, steps, waste;
    float box[4];
} R2dCurves_;

static void r2d_curves_flush(R2dCurves_ *k)
{
    LnvR2dDrawItem_ item;
    uint32_t count = k->count;
    k->count = k->waste = 0u;
    if (count == 0u) return;
    memset(&item, 0, sizeof(item));
    memcpy(item.inst.quad, k->box, sizeof(k->box));
    item.inst.xform_m[0] = 1.0f;       /* `quad` is the box already (r2d_replay_sees) */
    k->style.row[R2D_CURVES_ROWS][0] = (float)k->steps;
    if (!lnv_r2d_fx_style_(k->c, &k->style, r2d_curves_fn, &item, NULL)) return;
    item.custom_shader = k->shader;
    item.draw_kind = LNV_R2D_DRAW_RUN;
    item.fx.inst_buf = k->mem.buffer.id;
    item.fx.inst_off = k->mem.offset + (uint64_t)(k->used - count) * sizeof(R2dCurveInst_);
    item.fx.inst_count = count;
    item.fx.vert_count = 2u * k->steps + 2u;
    lnv_r2d_fx_push_(k->c, &item, r2d_curves_fn);
}

/* False if there is no memory. `box`: around the part, with the width. */
static bool r2d_curves_emit(R2dCurves_ *k, const R2dCurveInst_ *in, uint32_t steps, const float box[4])
{
    uint32_t waste = k->steps > steps ? 2u * (k->steps - steps) : 2u * (steps - k->steps) * k->count;
    if (k->count > 0u && k->waste + waste > R2D_CURVES_WASTE) r2d_curves_flush(k);
    if (k->used == k->room) {
        LnvRender2D *r = k->c->r2d;
        uint32_t room = k->left < 16u && steps == R2D_CURVES_LONG ? 16u : k->left > R2D_CURVES_CHUNK ? R2D_CURVES_CHUNK : k->left;
        LnvResult res;
        r2d_curves_flush(k);
        k->used = k->room = 0u;
        res = lnv_gpu_frame_alloc(r->device, (uint64_t)room * sizeof(R2dCurveInst_), 16u, &k->mem);
        if (res != LNV_OK) {
            lnv_r2d_canvas_fail_(k->c, res, "%s: no memory for the curves", r2d_curves_fn);
            return false;
        }
        k->room = room;
        r->pending_upload_bytes_for_pass += (uint64_t)room * sizeof(R2dCurveInst_);
    }
    memcpy((R2dCurveInst_ *)k->mem.data + k->used, in, sizeof(*in));
    k->used++;
    if (k->count++ == 0u) {
        k->steps = steps;
        memcpy(k->box, box, sizeof(k->box));
        return true;
    }
    k->waste += waste;
    if (steps > k->steps) k->steps = steps;
    k->box[0] = fminf(k->box[0], box[0]);
    k->box[1] = fminf(k->box[1], box[1]);
    k->box[2] = fmaxf(k->box[2], box[2]);
    k->box[3] = fmaxf(k->box[3], box[3]);
    return true;
}

/* A box around the curve with these control points, `pad` larger. False if it is outside of what can be seen. */
static bool r2d_curves_box(const LnvCanvas *c, const LnvVec2 p[4], float pad, float out[4])
{
    out[0] = fminf(fminf(p[0].x, p[1].x), fminf(p[2].x, p[3].x)) - pad;
    out[1] = fminf(fminf(p[0].y, p[1].y), fminf(p[2].y, p[3].y)) - pad;
    out[2] = fmaxf(fmaxf(p[0].x, p[1].x), fmaxf(p[2].x, p[3].x)) + pad;
    out[3] = fmaxf(fmaxf(p[0].y, p[1].y), fmaxf(p[2].y, p[3].y)) + pad;
    return out[0] < (float)(c->scissor[0] + c->scissor[2]) && out[1] < (float)(c->scissor[1] + c->scissor[3]) &&
           out[2] > (float)c->scissor[0] && out[3] > (float)c->scissor[1];
}

static LnvVec2 r2d_curves_mix(LnvVec2 a, LnvVec2 b, float t)
{
    return lnv_vec2(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t);
}

/* The blossom of the curve: with each of t0, t1, t2 at one end of a part, it gives the control points of that part. */
static LnvVec2 r2d_curves_blossom(const LnvVec2 p[4], float t0, float t1, float t2)
{
    LnvVec2 a = r2d_curves_mix(p[0], p[1], t0), b = r2d_curves_mix(p[1], p[2], t0), d = r2d_curves_mix(p[2], p[3], t0);
    a = r2d_curves_mix(a, b, t1);
    b = r2d_curves_mix(b, d, t1);
    return r2d_curves_mix(a, b, t2);
}

static uint32_t r2d_curves_class(float steps)
{
    uint32_t i = 0u;
    while (i + 1u < sizeof(r2d_curves_steps) && (float)r2d_curves_steps[i] < steps) ++i;
    return r2d_curves_steps[i];
}

static float r2d_curves_dot(LnvVec2 a, LnvVec2 b)
{
    return a.x * b.x + a.y * b.y;
}

/* About the angle between two sides of the control polygon: 2 sin(x / 2), which is a little less. */
static float r2d_curves_angle(LnvVec2 a, LnvVec2 b)
{
    float len = sqrtf(r2d_curves_dot(a, a) * r2d_curves_dot(b, b)), cosine = len > 0.0f ? r2d_curves_dot(a, b) / len : 1.0f;
    return cosine < 1.0f ? sqrtf(2.0f - 2.0f * cosine) : 0.0f;
}

/* How fast the curve turns at `t`, in radians for the whole of it; `a`, `b`, `d`: the sides of its control polygon. */
static float r2d_curves_rate(LnvVec2 a, LnvVec2 b, LnvVec2 d, float t)
{
    float u = 1.0f - t;
    LnvVec2 v = lnv_vec2(u * u * a.x + 2.0f * u * t * b.x + t * t * d.x, u * u * a.y + 2.0f * u * t * b.y + t * t * d.y);
    LnvVec2 e = lnv_vec2(2.0f * (u * (b.x - a.x) + t * (d.x - b.x)), 2.0f * (u * (b.y - a.y) + t * (d.y - b.y)));
    return fabsf(v.x * e.y - v.y * e.x) / fmaxf(r2d_curves_dot(v, v), 1e-9f);
}

/* How far the curve turns, in radians: if all of it turned as fast as its sharpest bend does. */
static float r2d_curves_turn(const LnvVec2 p[4])
{
    LnvVec2 a = lnv_vec2(p[1].x - p[0].x, p[1].y - p[0].y), b = lnv_vec2(p[2].x - p[1].x, p[2].y - p[1].y), d = lnv_vec2(p[3].x - p[2].x, p[3].y - p[2].y);
    float corners = r2d_curves_angle(a, b) + r2d_curves_angle(b, d), most = 0.0f, at = 0.0f, step;
    uint32_t i;
    if (r2d_curves_dot(a, b) >= 0.0f && r2d_curves_dot(b, d) >= 0.0f && r2d_curves_dot(a, d) >= 0.0f) return corners;
    for (i = 0u; i <= 32u; ++i) {   /* it goes back at some place, and there is a bend */
        float t = (float)i / 32.0f, rate = r2d_curves_rate(a, b, d, t);
        if (rate > most) { most = rate; at = t; }
    }
    for (step = 1.0f / 64.0f; step > 1e-3f; step *= 0.5f) {   /* a sharp one can lie between two of these places */
        float before = r2d_curves_rate(a, b, d, fmaxf(at - step, 0.0f)), after = r2d_curves_rate(a, b, d, fminf(at + step, 1.0f));
        if (fmaxf(before, after) <= most) continue;
        most = fmaxf(before, after);
        at = before > after ? fmaxf(at - step, 0.0f) : fminf(at + step, 1.0f);
    }
    return fmaxf(corners, most);
}

static float r2d_curves_rgb(LnvColor8 c)
{
    return (float)((uint32_t)c.r | (uint32_t)c.g << 8 | (uint32_t)c.b << 16);
}

void lnv_canvas_stroke_curves(LnvCanvas *c, const LnvCanvasCurve *curves, uint32_t count)
{
    LnvRender2D *r;
    LnvCanvasPaint paint;
    LnvGpuShaderDesc sd;
    LnvMat3 m;
    R2dCurves_ k;
    float det, scale;
    uint32_t i, n, spare = LNV_CANVAS_MAX_CURVES;
    bool ok, bad = false;

    if (!lnv_r2d_canvas_usable_(c) || count == 0u) return;
    if (curves == NULL) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: curves is NULL", r2d_curves_fn);
        return;
    }
    if (count > LNV_CANVAS_MAX_CURVES) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_LIMIT_EXCEEDED, "%s: %u curves, at most %u in a call", r2d_curves_fn, (unsigned)count,
                             (unsigned)LNV_CANVAS_MAX_CURVES);
        return;
    }
    paint = lnv_canvas_paint_solid(lnv_color8(255u, 255u, 255u, 255u));
    if (!lnv_r2d_fx_paint_(c, &paint, r2d_curves_fn, &k.style) || lnv_r2d_fx_(c, r2d_curves_fn) == NULL) return;
    r = c->r2d;
    ok = lnv_shader_render2d_curves_ps_curve(r->caps.shader_format, &sd);
    k.shader = lnv_r2d_fx_shader_(c, LNV_R2D_FX_CURVES, ok, &sd, "render2d.curves", r2d_curves_fn);
    if (k.shader == NULL) return;
    ok = lnv_shader_render2d_curves_vs_curve(r->caps.shader_format, &sd);
    if (!lnv_r2d_fx_vertex_shader_(c, k.shader, ok, &sd, r2d_curves_fn)) return;
    k.shader->attr_count = (uint32_t)(sizeof(R2dCurveInst_) / 16u);

    m = lnv_r2d_canvas_phys_transform_(c);
    det = m.m[0] * m.m[4] - m.m[1] * m.m[3];
    scale = hypotf(hypotf(m.m[0], m.m[1]), hypotf(m.m[3], m.m[4]));
    if (!isfinite(det) || !isfinite(1.0f / det)) return;   /* flat: nothing to see */
    k.c = c;
    k.used = k.room = k.count = k.waste = k.steps = 0u;
    k.style.rows = R2D_CURVES_ROWS + 1u;
    k.style.row[R2D_CURVES_M][0] = m.m[0];
    k.style.row[R2D_CURVES_M][1] = m.m[1];
    k.style.row[R2D_CURVES_M][2] = m.m[3];
    k.style.row[R2D_CURVES_M][3] = m.m[4];
    k.style.row[R2D_CURVES_INV][0] = m.m[4] / det;
    k.style.row[R2D_CURVES_INV][1] = -m.m[1] / det;
    k.style.row[R2D_CURVES_INV][2] = -m.m[3] / det;
    k.style.row[R2D_CURVES_INV][3] = m.m[0] / det;

    for (i = 0u; i < count; ++i) {
        const LnvCanvasCurve *in = &curves[i];
        R2dCurveInst_ out;
        float box[4], pad, reach, bend, steps;
        uint32_t parts;
        k.left = count - i;
        for (n = 0u; n < 4u; ++n) out.p[n] = lnv_mat3_transform_point(m, in->p[n]);
        pad = in->width * scale + 2.0f;
        for (reach = pad, n = 0u; n < 4u; ++n) reach += fabsf(out.p[n].x) + fabsf(out.p[n].y);
        if (!(reach < LNV_R2D_FAR_PX)) {   /* true for NaN, too */
            bad = true;
            continue;
        }
        if (in->width <= 0.0f || !r2d_curves_box(c, out.p, pad, box)) continue;
        if (((uint32_t)in->from.a | in->to.a) == 0u) continue;
        if (box[2] - box[0] <= 2.0f * pad && box[3] - box[1] <= 2.0f * pad) continue;   /* a point */
        out.ink[0] = r2d_curves_rgb(in->from);
        out.ink[1] = r2d_curves_rgb(in->to);
        out.ink[2] = (float)((uint32_t)in->from.a | (uint32_t)in->to.a << 8);
        out.ink[3] = in->width;
        out.range[0] = out.range[2] = out.range[3] = 0.0f;
        out.range[1] = 1.0f;
        bend = fmaxf(hypotf(out.p[0].x - 2.0f * out.p[1].x + out.p[2].x, out.p[0].y - 2.0f * out.p[1].y + out.p[2].y),
                     hypotf(out.p[1].x - 2.0f * out.p[2].x + out.p[3].x, out.p[1].y - 2.0f * out.p[2].y + out.p[3].y));
        steps = fmaxf(sqrtf(0.75f * bend / R2D_CURVES_TOL_PX), fminf(r2d_curves_turn(out.p) / R2D_CURVES_TURN, 4.0f * (float)R2D_CURVES_LONG));
        parts = 1u;
        if (steps > (float)R2D_CURVES_LONG) {
            steps = fminf(ceilf(steps / (float)R2D_CURVES_LONG), (float)R2D_CURVES_PARTS);
            parts = (uint32_t)steps <= spare ? (uint32_t)steps : 1u;
            steps = (float)R2D_CURVES_LONG;
            spare -= parts > 1u ? parts : 0u;
        }
        steps = (float)r2d_curves_class(steps);
        for (n = 0u; n < parts; ++n) {
            if (parts > 1u) {
                LnvVec2 q[4];
                float a = (float)n / (float)parts, b = (float)(n + 1u) / (float)parts;
                q[0] = r2d_curves_blossom(out.p, a, a, a);
                q[1] = r2d_curves_blossom(out.p, a, a, b);
                q[2] = r2d_curves_blossom(out.p, a, b, b);
                q[3] = r2d_curves_blossom(out.p, b, b, b);
                if (!r2d_curves_box(c, q, pad, box)) continue;
                out.range[0] = a;
                out.range[1] = b;
            }
            if (!r2d_curves_emit(&k, &out, (uint32_t)steps, box)) return;
        }
    }
    r2d_curves_flush(&k);
    if (bad) lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: a curve with a number that is not finite, or more than %g pixels away", r2d_curves_fn, (double)LNV_R2D_FAR_PX);
}
