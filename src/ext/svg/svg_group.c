/*
 * Lunivect Ext::Svg - clip-path, mask, opacity and the edges of a view. A group begins with places for the commands that it may
 * need; when all that is in it is known, each of them is used or stays empty (RFC-0056 §3.3, 5 to 7): an opacity that can be given
 * to the things inside needs no layer, a clip around everything clips nothing.
 * SPDX-License-Identifier: MIT
 */
#include "svg_internal.h"

#include <math.h>
#include <string.h>

#define SVG_MAX_CLIPS 8u               /* a <clipPath> with a clip-path with ... */
#define SVG_MAX_UNITS 32u              /* things in a group that are looked at in pairs */

static bool sg_paints_(uint8_t op)
{
    return op >= LNV_LNVD_FILL_PATH;
}

static bool sg_work_(SvgDoc *d, uint32_t more)
{
    if (d->result != LNV_OK) return false;
    if (more <= SVG_MAX_WORK - d->work) {
        d->work += more;
        return true;
    }
    return lnv_svg_fail_(d, LNV_ERR_LIMIT_EXCEEDED, "too many groups in groups", SVG_NONE);
}

/* The next thing after `at` that is on the same level as it: what is in a mask is no part of the picture. `into`: a layer is not one
 * thing, but what is in it. */
static uint32_t sg_next_(const SvgDoc *d, uint32_t at, bool into)
{
    const SvgOp *op = svg_op(d, at);
    if (op->op == LNV_LNVD_MASK || (op->op == LNV_LNVD_LAYER && !into)) return op->path + 1u;
    return at + 1u;
}

static bool sg_unit_(uint8_t op)
{
    return sg_paints_(op) || op == LNV_LNVD_LAYER;
}

static SvgBox sg_box_(SvgDoc *d, uint32_t from)
{
    SvgBox box = svg_box_none();
    uint32_t i;
    if (!sg_work_(d, (uint32_t)d->ops.count - from)) return box;
    for (i = from; i < d->ops.count; i = sg_next_(d, i, false)) {
        if (sg_unit_(svg_op(d, i)->op)) lnv_svg_box_add_(&box, svg_op(d, i)->box);
    }
    return box;
}

/* They touch, or more. */
static bool sg_meet_(SvgBox a, SvgBox b)
{
    return a.x0 <= b.x1 && b.x0 <= a.x1 && a.y0 <= b.y1 && b.y0 <= a.y1;
}

/* Everything inside is cut to `box`. */
static void sg_cut_(SvgDoc *d, uint32_t from, SvgBox box)
{
    uint32_t i;
    if (!sg_work_(d, (uint32_t)d->ops.count - from)) return;
    for (i = from; i < d->ops.count; i = sg_next_(d, i, true)) {
        SvgOp *op = svg_op(d, i);
        if (sg_unit_(op->op) || op->op == LNV_LNVD_MASKED) op->box = lnv_svg_box_common_(op->box, box);
    }
}

/* ==== Boxes in the units of an element ======================================================== */

/* The box of what is drawn from `from` on, without its strokes, in the units that `xf` comes from. */
static SvgBox sg_user_box_(SvgDoc *d, uint32_t from, const SvgXf *xf)
{
    const double *m = xf->m;
    const double det = m[0] * m[3] - m[1] * m[2];
    const SvgXf back = lnv_svg_xf_make_(m[3] / det, -m[1] / det, -m[2] / det, m[0] / det, (m[2] * m[5] - m[3] * m[4]) / det, (m[1] * m[4] - m[0] * m[5]) / det);
    SvgBox box = svg_box_none();
    uint32_t i;
    if (!sg_work_(d, (uint32_t)d->ops.count - from)) return box;
    for (i = from; i < d->ops.count; i = sg_next_(d, i, true)) {
        const SvgOp *op = svg_op(d, i);
        SvgXf to;
        SvgBox own;
        if (!sg_paints_(op->op)) continue;
        to = lnv_svg_xf_mul_(&back, LNV_VEC_AT(&d->xfs, SvgXf, op->xf));
        own.x0 = op->v[0];
        own.y0 = op->v[1];
        own.x1 = op->v[0] + op->v[2];
        own.y1 = op->v[1] + op->v[3];
        if (op->op != LNV_LNVD_FILL_RECT && op->op != LNV_LNVD_FILL_ELLIPSE) {
            const SvgPath *path = LNV_VEC_AT(&d->paths, SvgPath, op->path);
            own = path->box;
            if (fabs(to.m[1]) + fabs(to.m[2]) > 1e-6 * (fabs(to.m[0]) + fabs(to.m[3]))) {   /* turned: the box of the box is too large */
                const LnvPathVerb *verb = (const LnvPathVerb *)d->verbs.data + path->verb;
                const LnvVec2 *at = (const LnvVec2 *)d->points.data + path->point;
                const uint32_t steps = 16u;
                LnvVec2 last = {0.0f, 0.0f};
                uint32_t k, s;
                if (!sg_work_(d, path->points * steps)) return box;
                for (k = 0u; k < path->verbs; ++k) {
                    const uint32_t n = verb[k] == LNV_PATH_CLOSE ? 0u : verb[k] == LNV_PATH_CUBIC_TO ? 3u : verb[k] == LNV_PATH_QUAD_TO ? 2u : 1u;
                    for (s = n < 2u ? steps : 1u; s <= steps && n != 0u; ++s) {
                        const double t = (double)s / (double)steps, u = 1.0 - t;
                        double x = (double)at[n - 1u].x, y = (double)at[n - 1u].y;
                        SvgBox one;
                        LnvVec2 p;
                        if (n == 2u) {
                            x = u * u * (double)last.x + 2.0 * u * t * (double)at[0].x + t * t * x;
                            y = u * u * (double)last.y + 2.0 * u * t * (double)at[0].y + t * t * y;
                        } else if (n == 3u) {
                            x = u * u * u * (double)last.x + 3.0 * u * u * t * (double)at[0].x + 3.0 * u * t * t * (double)at[1].x + t * t * t * x;
                            y = u * u * u * (double)last.y + 3.0 * u * u * t * (double)at[0].y + 3.0 * u * t * t * (double)at[1].y + t * t * t * y;
                        }
                        p = lnv_svg_xf_point_(&to, x, y);
                        one.x0 = one.x1 = p.x;
                        one.y0 = one.y1 = p.y;
                        lnv_svg_box_add_(&box, one);
                    }
                    if (n != 0u) last = at[n - 1u];
                    at += n;
                }
                continue;
            }
        }
        if (op->op == LNV_LNVD_FILL_ELLIPSE) {
            const double rx = (double)op->v[2] / 2.0, ry = (double)op->v[3] / 2.0;
            const LnvVec2 c = lnv_svg_xf_point_(&to, (double)op->v[0] + rx, (double)op->v[1] + ry);
            const float hx = (float)hypot(to.m[0] * rx, to.m[2] * ry), hy = (float)hypot(to.m[1] * rx, to.m[3] * ry);
            own.x0 = c.x - hx;
            own.y0 = c.y - hy;
            own.x1 = c.x + hx;
            own.y1 = c.y + hy;
        } else {
            own = lnv_svg_xf_box_(&to, own);
        }
        lnv_svg_box_add_(&box, own);
    }
    return box;
}

/* x' = x0 + w x: what the units of a box are. False: the box has no area. */
static bool sg_box_xf_(SvgXf *xf, SvgBox box)
{
    const double w = (double)box.x1 - (double)box.x0, h = (double)box.y1 - (double)box.y0;
    const SvgXf in = lnv_svg_xf_make_(w, 0.0, 0.0, h, (double)box.x0, (double)box.y0);
    if (!(w > 0.0) || !(h > 0.0)) return false;
    *xf = lnv_svg_xf_mul_(xf, &in);
    return true;
}

/* ==== Clips =================================================================================== */

static bool sg_straight_(const SvgXf *xf)
{
    return (xf->m[1] == 0.0 && xf->m[2] == 0.0) || (xf->m[0] == 0.0 && xf->m[3] == 0.0);
}

/* The place `at` becomes a clip to the rectangle v (x y w h) in the units of `xf`. */
static void sg_clip_rect_(SvgDoc *d, uint32_t at, const SvgXf *xf, const double *v)
{
    SvgBox box;
    SvgOp *op;
    box.x0 = (float)v[0];
    box.y0 = (float)v[1];
    box.x1 = (float)(v[0] + v[2]);
    box.y1 = (float)(v[1] + v[3]);
    if (sg_straight_(xf)) {
        op = svg_op(d, at);
        box = lnv_svg_box_common_(lnv_svg_xf_box_(xf, box), d->world); /* numbers that are not too large, and nothing is seen behind that */
        if (box.x0 > box.x1) box.x0 = box.x1 = box.y0 = box.y1 = -LNV_LNVD_MAX_COORD;
        op->op = LNV_LNVD_CLIP_RECT;
        op->v[0] = box.x0;
        op->v[1] = box.y0;
        op->v[2] = box.x1 - box.x0;
        op->v[3] = box.y1 - box.y0;
    } else {
        SvgPen p;
        uint32_t i, path;
        lnv_svg_pen_begin_(d, &p);
        for (i = 0u; i < 4u; ++i) {
            const LnvVec2 q = lnv_svg_xf_point_(xf, i == 1u || i == 2u ? v[0] + v[2] : v[0], i >= 2u ? v[1] + v[3] : v[1]);
            if (i == 0u) lnv_svg_pen_move_(&p, (double)q.x, (double)q.y);
            else lnv_svg_pen_line_(d, &p, (double)q.x, (double)q.y);
        }
        lnv_svg_pen_close_(d, &p);
        path = lnv_svg_pen_end_(d, &p);
        if (path == 0u) return;
        box = LNV_VEC_AT(&d->paths, SvgPath, path - 1u)->box;
        op = svg_op(d, at);
        op->op = LNV_LNVD_CLIP_PATH;
        op->path = path - 1u;
    }
    op->box = box;
}

/* Puts the points of the path from `first` on where `xf` says. False: one of them is too far away. */
static bool sg_move_points_(SvgDoc *d, uint32_t first, const SvgXf *xf)
{
    LnvVec2 *p = (LnvVec2 *)d->points.data;
    bool fits = true;
    size_t i;
    for (i = first; i < d->points.count; ++i) {
        p[i] = lnv_svg_xf_point_(xf, (double)p[i].x, (double)p[i].y);
        if (!(fabsf(p[i].x) <= LNV_LNVD_MAX_COORD) || !(fabsf(p[i].y) <= LNV_LNVD_MAX_COORD)) fits = false;
    }
    return fits;
}

typedef struct SvgClip_ {
    uint32_t shapes;
    uint32_t path;                     /* index + 1 of all of them in one */
    uint32_t rule;
    bool mixed;                        /* they overlap, or have different rules, or clips of their own: no path is like them */
    bool rect;                         /* the only one is a rectangle that is not turned: `box` */
    SvgBox box;
} SvgClip_;

/* What is in `clip`, in the units of the drawing. */
static void sg_read_clip_(SvgWalk *w, uint32_t clip, const SvgXf *xf, SvgStyle style, SvgClip_ *out)
{
    SvgDoc *d = w->d;
    SvgBox boxes[SVG_MAX_UNITS];
    SvgPath all;
    uint32_t child, i;
    memset(out, 0, sizeof(*out));
    memset(&all, 0, sizeof(all));
    all.verb = (uint32_t)d->verbs.count;
    all.point = (uint32_t)d->points.count;
    all.box = svg_box_none();
    for (child = svg_el(d, clip)->child; child != 0u; child = svg_el(d, child)->next) {
        SvgStyle own = style;
        SvgXf to = *xf;
        uint32_t el = child, hops;
        SvgShape s;
        const uint32_t points = (uint32_t)d->points.count, verbs = (uint32_t)d->verbs.count, paths = (uint32_t)d->paths.count;
        bool seen = true;
        if (!lnv_svg_step_(d, child)) return;
        for (hops = 0u; hops < 2u && seen; ++hops) {    /* the shape, or a <use> of it */
            const uint32_t tag = svg_el(d, el)->tag;
            lnv_svg_values_(w, el);
            lnv_svg_style_read_(w, &own);
            to = lnv_svg_element_xf_(w, SVG_A_TRANSFORM, &to);
            if (svg_has(w, SVG_A_DISPLAY) && lnv_svg_same_(d, w->p[SVG_A_DISPLAY], "none")) seen = false;
            if (svg_has(w, SVG_A_CLIP_PATH) && !lnv_svg_same_(d, w->p[SVG_A_CLIP_PATH], "none")) out->mixed = true;
            if (tag == SVG_E_TEXT) lnv_svg_note_(d, el, LNV_SVG_LEFT_TEXT, lnv_svg_begin_(d, el));
            if (tag != SVG_E_USE) break;
            if (hops == 0u && seen) {
                const uint32_t id = svg_has(w, SVG_A_HREF) ? SVG_A_HREF : SVG_A_XLINK_HREF;
                const SvgXf by = lnv_svg_xf_make_(1.0, 0.0, 0.0, 1.0, lnv_svg_len_(w, SVG_A_X, (double)own.view_w, 0.0), lnv_svg_len_(w, SVG_A_Y, (double)own.view_h, 0.0));
                to = lnv_svg_xf_mul_(&to, &by);
                el = svg_has(w, id) ? lnv_svg_target_(d, el, w->p[id]) : 0u;
                if (el == 0u) seen = false;
            }
        }
        if (d->result != LNV_OK) return;
        {
            const uint32_t tag = seen ? svg_el(d, el)->tag : SVG_E_OTHER;
            const bool shape = tag == SVG_E_PATH || tag == SVG_E_RECT || tag == SVG_E_CIRCLE || tag == SVG_E_ELLIPSE || tag == SVG_E_POLYGON || tag == SVG_E_POLYLINE;
            if (!shape || own.hidden || !lnv_svg_xf_fits_(&to) || !lnv_svg_shape_(w, &own, tag, false, &s)) continue;
        }
        if (lnv_svg_outline_(d, &s) == 0u) continue;
        d->paths.count = paths;        /* the points stay: all of them become one path */
        if (!sg_move_points_(d, points, &to)) {
            lnv_svg_note_(d, el, LNV_SVG_LEFT_BROKEN, lnv_svg_begin_(d, el));
            d->points.count = points;
            d->verbs.count = verbs;
            continue;
        }
        out->rect = out->shapes == 0u && s.op == LNV_LNVD_FILL_RECT && !(s.v[4] > 0.0f) && sg_straight_(&to);
        s.box = lnv_svg_xf_box_(&to, s.box);
        if (out->shapes != 0u && out->rule != own.clip_rule) out->mixed = true;
        out->rule = own.clip_rule;
        for (i = 0u; i < out->shapes && !out->mixed; ++i) {
            if (sg_meet_(boxes[i], s.box)) out->mixed = true;
        }
        if (out->shapes >= SVG_MAX_UNITS) out->mixed = true;
        else boxes[out->shapes] = s.box;
        out->shapes++;
        lnv_svg_box_add_(&all.box, s.box);
    }
    all.verbs = (uint32_t)d->verbs.count - all.verb;
    all.points = (uint32_t)d->points.count - all.point;
    out->box = all.box;
    if (all.points > SVG_MAX_PATH_POINTS) out->mixed = true;
    if (out->shapes != 0u && !out->mixed && !out->rect) {
        SvgPath *path = (SvgPath *)lnv_svg_add_(d, &d->paths, 1u);
        if (path == NULL) return;
        *path = all;
        out->path = (uint32_t)d->paths.count;
    } else {
        d->verbs.count = all.verb;
        d->points.count = all.point;
    }
}

/* ==== The end of a group ====================================================================== */

/* Nothing of what the frame has drawn is seen. */
static void sg_nothing_(SvgDoc *d, SvgFrame *f)
{
    d->ops.count = f->first;
    f->groups = 0u;
}

static void sg_end_(SvgDoc *d, uint32_t begin)
{
    SvgOp *op = (SvgOp *)lnv_svg_add_(d, &d->ops, 1u);
    if (op == NULL) return;
    op->op = LNV_LNVD_POP;
    op = svg_op(d, begin);
    if (op->op == LNV_LNVD_LAYER || op->op == LNV_LNVD_MASK) op->path = (uint32_t)d->ops.count - 1u;
}

/* There is no room for one more command around all this: what is inside has it already. */
static bool sg_full_(SvgWalk *w, const SvgFrame *f, uint32_t places, uint32_t layers, uint32_t el)
{
    if (f->places + places <= f->max_places && f->layers + layers <= f->max_layers) return false;
    lnv_svg_note_(w->d, el, LNV_SVG_LEFT_BLEND, lnv_svg_begin_(w->d, el));
    return true;
}

static void sg_takes_(SvgFrame *f, uint32_t places, uint32_t layers)
{
    f->places += places;
    f->layers += layers;
}

/* A line that is not one straight piece: it may cross itself, and that would show if it were translucent. */
static bool sg_crosses_(const SvgDoc *d, const SvgOp *op)
{
    const SvgPath *path;
    if (op->op != LNV_LNVD_STROKE_PATH) return op->op == LNV_LNVD_STROKE_DASHED;
    path = LNV_VEC_AT(&d->paths, SvgPath, op->path);
    return path->verbs != 2u || *LNV_VEC_AT(&d->verbs, LnvPathVerb, path->verb + 1u) != LNV_PATH_LINE_TO;
}

/* An opacity for all from `at` + 1 on: into the things themselves if no two of them can overlap, else with a layer. */
static void sg_fade_(SvgWalk *w, SvgFrame *f, uint32_t at, float alpha, uint32_t el)
{
    SvgDoc *d = w->d;
    SvgBox boxes[SVG_MAX_UNITS];
    uint32_t n = 0u, i, k;
    bool apart = true;
    if (!sg_work_(d, (uint32_t)d->ops.count - at)) return;
    for (i = at + 1u; i < d->ops.count && apart; i = sg_next_(d, i, false)) {
        if (!sg_unit_(svg_op(d, i)->op)) continue;
        if (n == SVG_MAX_UNITS || sg_crosses_(d, svg_op(d, i))) {
            apart = false;
            break;
        }
        boxes[n] = svg_op(d, i)->box;
        for (k = 0u; k < n && apart; ++k) {
            if (sg_meet_(boxes[k], boxes[n])) apart = false;
        }
        ++n;
    }
    if (!apart && !sg_full_(w, f, 1u, 1u, el)) {
        SvgOp *op = svg_op(d, at);
        op->op = LNV_LNVD_LAYER;
        op->alpha = alpha;
        op->box = sg_box_(d, at + 1u);
        sg_end_(d, at);
        sg_takes_(f, 1u, 1u);
        return;
    }
    for (i = at + 1u; i < d->ops.count; i = sg_next_(d, i, false)) {
        if (sg_unit_(svg_op(d, i)->op)) svg_op(d, i)->alpha *= alpha;
    }
}

/* What is around the content does nothing if the content is inside of it. */
static void sg_close_rect_(SvgWalk *w, SvgFrame *f, uint32_t at, uint32_t el)
{
    SvgDoc *d = w->d;
    const SvgBox box = sg_box_(d, at + 1u), edge = svg_op(d, at)->box;
    const float slack = 1e-4f * (edge.x1 - edge.x0 + edge.y1 - edge.y0);
    const uint32_t layers = svg_op(d, at)->op == LNV_LNVD_CLIP_PATH ? 1u : 0u;
    if (box.x0 >= edge.x0 - slack && box.y0 >= edge.y0 - slack && box.x1 <= edge.x1 + slack && box.y1 <= edge.y1 + slack) {
        svg_op(d, at)->op = 0u;
        return;
    }
    if (!sg_meet_(box, edge)) {
        sg_nothing_(d, f);
        return;
    }
    if (sg_full_(w, f, 1u, layers, el)) {
        svg_op(d, at)->op = 0u;
        return;
    }
    sg_cut_(d, at + 1u, edge);
    sg_end_(d, at);
    sg_takes_(f, 1u, layers);
}

/* Goes on with what is in `mask`: a <mask>, or a <clipPath> that is drawn in white. */
static void sg_enter_mask_(SvgWalk *w, SvgFrame *f, uint32_t at, uint32_t mask, const SvgXf *xf, const SvgStyle *style, bool white, bool bright)
{
    SvgDoc *d = w->d;
    SvgOp *op = svg_op(d, at);
    op->op = LNV_LNVD_MASKED;
    op->box = sg_box_(d, at + 1u);
    f->group[f->groups - 1u].inside = true;
    f->group[f->groups - 1u].alpha = (float)f->layers;     /* what the masked things take: see sg_leave_mask_ */
    f->layers = 0u;
    op = (SvgOp *)lnv_svg_add_(d, &d->ops, 1u);
    if (op == NULL) return;
    op->op = LNV_LNVD_MASK;
    op->rule = bright ? 1u : 0u;
    svg_op(d, at)->xf = (uint32_t)d->ops.count - 1u;       /* where the mask begins */
    f = lnv_svg_push_(w);
    if (f == NULL) return;
    f->style = *style;
    f->xf = f->own = *xf;
    f->white = white;
    f->max_places -= 2u;                                    /* the two commands that it is in */
    f->max_layers -= 2u;
    f->next = svg_el(d, mask)->child;
    f->target = mask;
    svg_el(d, mask)->flags |= SVG_EL_ACTIVE;
}

static void sg_leave_mask_(SvgWalk *w, SvgFrame *f, uint32_t at)
{
    SvgDoc *d = w->d;
    const uint32_t mask = svg_op(d, at)->xf;
    const uint32_t content = (uint32_t)f->group[f->groups - 1u].alpha;
    uint32_t i = mask + 1u;
    while (i < d->ops.count && !sg_paints_(svg_op(d, i)->op)) ++i;
    if (i >= d->ops.count) {           /* nothing in the mask: nothing is seen */
        sg_nothing_(d, f);
        return;
    }
    sg_end_(d, mask);
    f->layers = content + 1u > f->layers + 2u ? content + 1u : f->layers + 2u;
    f->places += 2u;
    f->groups--;
}

static void sg_close_clip_(SvgWalk *w, SvgFrame *f, uint32_t at, uint32_t clip)
{
    SvgDoc *d = w->d;
    SvgStyle style = f->style;
    SvgClip_ c;
    SvgXf xf = f->own;
    lnv_svg_style_of_(w, clip, &style);
    if (svg_has(w, SVG_A_CLIP_UNITS) && lnv_svg_same_(d, w->p[SVG_A_CLIP_UNITS], "objectboundingbox") && !sg_box_xf_(&xf, sg_user_box_(d, at + 1u, &f->own))) {
        sg_nothing_(d, f);
        return;
    }
    xf = lnv_svg_element_xf_(w, SVG_A_TRANSFORM, &xf);
    sg_read_clip_(w, clip, &xf, style, &c);
    if (d->result != LNV_OK) return;
    if (c.shapes == 0u || !sg_meet_(c.box, sg_box_(d, at + 1u))) {
        sg_nothing_(d, f);
        return;
    }
    if (c.mixed && !sg_full_(w, f, 2u, 2u, clip)) {
        sg_enter_mask_(w, f, at, clip, &xf, &style, true, false);
        return;
    }
    if (!c.mixed && !c.rect) {
        const uint32_t path = lnv_svg_tidy_(d, clip, c.path, c.rule, LNV_VEC_AT(&d->xfs, SvgXf, 0u));
        if (path == 0u) {
            if (d->result == LNV_OK) sg_nothing_(d, f);
            return;
        }
        if (!sg_full_(w, f, 1u, 1u, clip)) {
            SvgOp *op = svg_op(d, at);
            op->op = LNV_LNVD_CLIP_PATH;
            op->path = path - 1u;
            op->rule = (uint8_t)c.rule;
            sg_cut_(d, at + 1u, c.box);
            sg_end_(d, at);
            sg_takes_(f, 1u, 1u);
            f->groups--;
            return;
        }
    }
    {   /* a rectangle, or the one around something that there is no room for */
        const SvgXf none = lnv_svg_xf_make_(1.0, 0.0, 0.0, 1.0, 0.0, 0.0);
        double v[4];
        v[0] = (double)c.box.x0;
        v[1] = (double)c.box.y0;
        v[2] = (double)c.box.x1 - v[0];
        v[3] = (double)c.box.y1 - v[1];
        sg_clip_rect_(d, at, &none, v);
        f->groups--;
        sg_close_rect_(w, f, at, clip);
    }
}

static void sg_close_mask_(SvgWalk *w, SvgFrame *f, uint32_t at, uint32_t mask)
{
    SvgDoc *d = w->d;
    SvgStyle style = f->style;
    SvgXf xf = f->own, units = f->own;
    double v[4], whole_w = (double)f->style.view_w, whole_h = (double)f->style.view_h;
    bool bright;
    const SvgBox box = sg_user_box_(d, at + 1u, &f->own);
    lnv_svg_style_of_(w, mask, &style);
    if (!svg_has(w, SVG_A_MASK_UNITS) || !lnv_svg_same_(d, w->p[SVG_A_MASK_UNITS], "userspaceonuse")) {
        whole_w = whole_h = 1.0;
        if (!sg_box_xf_(&units, box)) {
            sg_nothing_(d, f);
            return;
        }
    }
    v[0] = lnv_svg_len_(w, SVG_A_X, whole_w, -0.1 * whole_w);
    v[1] = lnv_svg_len_(w, SVG_A_Y, whole_h, -0.1 * whole_h);
    v[2] = lnv_svg_len_(w, SVG_A_WIDTH, whole_w, 1.2 * whole_w);
    v[3] = lnv_svg_len_(w, SVG_A_HEIGHT, whole_h, 1.2 * whole_h);
    if (svg_has(w, SVG_A_MASK_CONTENT_UNITS) && lnv_svg_same_(d, w->p[SVG_A_MASK_CONTENT_UNITS], "objectboundingbox") && !sg_box_xf_(&xf, box)) {
        sg_nothing_(d, f);
        return;
    }
    if (svg_has(w, SVG_A_MASK)) lnv_svg_unread_(w, SVG_A_MASK);    /* a mask of a mask */
    bright = !(svg_has(w, SVG_A_MASK_TYPE) && lnv_svg_same_(d, w->p[SVG_A_MASK_TYPE], "alpha"));
    if (!(v[2] > 0.0) || !(v[3] > 0.0) || sg_full_(w, f, 2u, 2u, mask)) {
        sg_nothing_(d, f);
        return;
    }
    sg_clip_rect_(d, at - 1u, &units, v);                           /* the group before this one */
    if (d->result == LNV_OK) sg_enter_mask_(w, f, at, mask, &xf, &style, false, bright);
}

void lnv_svg_leave_(SvgWalk *w)
{
    SvgDoc *d = w->d;
    SvgFrame *f = svg_top(w);
    if (f->target != 0u) {                 /* before the masks: <use href="#a" mask="url(#m)"/> with another <use href="#a"/> in the mask */
        svg_el(d, f->target)->flags = (uint8_t)(svg_el(d, f->target)->flags & ~SVG_EL_ACTIVE);
        f->target = 0u;
    }
    while (f->groups != 0u && d->result == LNV_OK) {
        const SvgGroup g = f->group[f->groups - 1u];
        const uint32_t at = f->first + f->groups - 1u;
        uint32_t last = (uint32_t)d->ops.count;
        if (g.inside) {
            sg_leave_mask_(w, f, at);
            continue;
        }
        while (last > at + 1u && !sg_paints_(svg_op(d, last - 1u)->op)) --last;
        if (last == at + 1u) {
            sg_nothing_(d, f);
        } else if (g.kind == SVG_GROUP_CLIP) {
            const size_t frames = w->frames.count;
            sg_close_clip_(w, f, at, g.el);
            if (w->frames.count != frames) return;                  /* into it, as a mask */
        } else if (g.kind == SVG_GROUP_MASK) {
            const size_t frames = w->frames.count;
            sg_close_mask_(w, f, at, g.el);
            if (w->frames.count != frames) return;
        } else {
            f->groups--;
            if (g.kind == SVG_GROUP_OPACITY) sg_fade_(w, f, at, g.alpha, g.el);
            else if (svg_op(d, at)->op != 0u) sg_close_rect_(w, f, at, g.el);
        }
    }
    if (d->result != LNV_OK) return;
    if (w->frames.count > 1u) {
        SvgFrame *outer = f - 1;
        if (f->places > outer->places) outer->places = f->places;
        if (f->layers > outer->layers) outer->layers = f->layers;
    }
    w->frames.count--;
}

/* ==== The beginning of a group ================================================================ */

static void sg_group_(SvgWalk *w, SvgFrame *f, uint8_t kind, uint32_t el, float alpha)
{
    SvgGroup *g = &f->group[f->groups];
    if (lnv_svg_add_(w->d, &w->d->ops, 1u) == NULL) return;
    g->kind = kind;
    g->inside = false;
    g->el = el;
    g->alpha = alpha;
    f->groups++;
}

/* The element that `url(#a)` means. 0: none, and `wrong` if there should be one. */
static uint32_t sg_reference_(SvgWalk *w, uint32_t tag, SvgSlice s, bool *wrong)
{
    SvgDoc *d = w->d;
    SvgSlice ref;
    uint32_t target;
    *wrong = false;
    if (lnv_svg_same_(d, s, "none")) return 0u;
    if (!lnv_svg_url_(d, &s, &ref) || s.len != 0u) {
        lnv_svg_note_(d, w->el, LNV_SVG_LEFT_STYLE, s);
        return 0u;
    }
    *wrong = true;
    target = lnv_svg_target_(d, w->el, ref);
    if (target == 0u) return 0u;
    if (svg_el(d, target)->tag == tag && (svg_el(d, target)->flags & SVG_EL_ACTIVE) == 0u) return target;
    lnv_svg_note_(d, w->el, LNV_SVG_LEFT_BROKEN, ref);
    return 0u;
}

bool lnv_svg_open_groups_(SvgWalk *w, SvgFrame *f, const double *view, float opacity)
{
    SvgDoc *d = w->d;
    bool wrong;
    if (view != NULL) {
        sg_group_(w, f, SVG_GROUP_VIEW, w->el, 1.0f);
        if (d->result == LNV_OK) sg_clip_rect_(d, f->first, &f->own, view);
    }
    if (svg_has(w, SVG_A_CLIP_PATH)) {
        SvgSlice s = w->p[SVG_A_CLIP_PATH];
        uint32_t clip = sg_reference_(w, SVG_E_CLIP_PATH, s, &wrong), n;
        for (n = 0u; clip != 0u && n < SVG_MAX_CLIPS; ++n) {        /* what the <clipPath> is clipped to clips this, too */
            uint32_t i;
            for (i = 0u; i < f->groups; ++i) {
                if (f->group[i].kind == SVG_GROUP_CLIP && f->group[i].el == clip) break;
            }
            if (i < f->groups) {
                lnv_svg_note_(d, w->el, LNV_SVG_LEFT_BROKEN, s);
                break;
            }
            sg_group_(w, f, SVG_GROUP_CLIP, clip, 1.0f);
            if (!lnv_svg_find_(d, clip, SVG_A_CLIP_PATH, &s)) break;
            clip = sg_reference_(w, SVG_E_CLIP_PATH, s, &wrong);
        }
    }
    if (svg_has(w, SVG_A_MASK)) {
        const uint32_t mask = sg_reference_(w, SVG_E_MASK, w->p[SVG_A_MASK], &wrong);
        if (mask == 0u && wrong) return false;      /* CSS Masking 1 §7.1: as if it were empty */
        if (mask != 0u) {
            sg_group_(w, f, SVG_GROUP_REGION, w->el, 1.0f);
            sg_group_(w, f, SVG_GROUP_MASK, mask, 1.0f);
        }
    }
    if (opacity < 1.0f) sg_group_(w, f, SVG_GROUP_OPACITY, w->el, opacity);
    return d->result == LNV_OK;
}
