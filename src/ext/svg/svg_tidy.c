/*
 * Lunivect Ext::Svg - paths that a canvas can fill (RFC-0056 §3.3, 8). A canvas cuts a path into triangles, and that goes wrong where
 * outlines cross each other or themselves (RFC-0007 §7). So every path that is filled is looked at. Outlines whose boxes overlap are a
 * group, and groups have nothing to do with each other: one in which two lines meet is replaced by outlines that cover the same and do
 * not cross; the others keep their curves.
 * SPDX-License-Identifier: MIT
 */
#include "svg_internal.h"

#include "lunivect/core/path_ops.h"

#include <math.h>
#include <string.h>

#define SVG_MAX_LINES 131072u          /* of one path; more are not looked at */
#define SVG_MAX_PAIRS 16000000u        /* lines of one path that are compared; more: it is left as it is */
#define SVG_MAX_ALL_PAIRS 256000000u   /* SvgDoc::pairs, of all paths */
#define SVG_FEW_PAIRS 1024u            /* a path may always have so many: after a few that took everything the simple ones are still right */
#define SVG_MAX_TANGLE 65536u          /* SvgDoc::tangle; a file of a few kilobytes can have lines that cross millions of times */
#define SVG_MAX_GROUPED 512u           /* outlines; more are one group */
#define SVG_TIDY_SIZE 16384.0          /* lnv_path_boolean knows places 1/1024 apart: a path gets this large for it */

typedef struct SvgLine_ {
    LnvVec2 a, b;
    uint32_t outline;
} SvgLine_;

typedef struct SvgOutline_ {
    uint32_t verb, point;              /* where it begins, counted from the beginning of the path */
    uint32_t first, last;              /* lines */
    uint32_t group;                    /* an outline of the group; the first one has its own number and says `crosses` */
    bool crosses;
    SvgBox box;
} SvgOutline_;

typedef struct SvgLines_ {
    SvgDoc *d;
    LnvVec all, outlines;              /* SvgLine_, SvgOutline_ */
    LnvVec2 begin, at;
    bool many;
} SvgLines_;

static SvgOutline_ *st_outline_(const LnvVec *outlines, uint32_t i) { return LNV_VEC_AT(outlines, SvgOutline_, i); }

static void st_line_(SvgLines_ *k, LnvVec2 to)
{
    SvgOutline_ *o;
    SvgLine_ *line;
    SvgBox box;
    if ((to.x == k->at.x && to.y == k->at.y) || k->many || k->outlines.count == 0u) return;
    if (k->all.count == SVG_MAX_LINES) {
        k->many = true;
        return;
    }
    line = (SvgLine_ *)lnv_svg_add_(k->d, &k->all, 1u);
    if (line == NULL) return;
    line->a = k->at;
    line->b = to;
    line->outline = (uint32_t)k->outlines.count - 1u;
    box.x0 = lnv_minf(k->at.x, to.x);
    box.y0 = lnv_minf(k->at.y, to.y);
    box.x1 = lnv_maxf(k->at.x, to.x);
    box.y1 = lnv_maxf(k->at.y, to.y);
    o = st_outline_(&k->outlines, line->outline);
    lnv_svg_box_add_(&o->box, box);
    o->last = (uint32_t)k->all.count - 1u;
    k->at = to;
}

static void st_begin_(SvgLines_ *k, uint32_t verb, uint32_t point, LnvVec2 at)
{
    SvgOutline_ *o = (SvgOutline_ *)lnv_svg_add_(k->d, &k->outlines, 1u);
    if (o == NULL) return;
    o->verb = verb;
    o->point = point;
    o->first = (uint32_t)k->all.count;
    o->group = (uint32_t)k->outlines.count - 1u;
    o->box = svg_box_none();
    k->begin = k->at = at;
}

/* The curves as lines, `off` away from them at most. */
static void st_flatten_(SvgLines_ *k, const SvgPath *path, double off)
{
    const SvgDoc *d = k->d;
    const LnvPathVerb *verb = (const LnvPathVerb *)d->verbs.data + path->verb;
    const LnvVec2 *const points = (const LnvVec2 *)d->points.data + path->point;
    const LnvVec2 *p = points;
    uint32_t i, s;
    for (i = 0u; i < path->verbs && d->result == LNV_OK; ++i) {
        const LnvVec2 q = k->at;
        const double x = (double)q.x, y = (double)q.y;
        if (verb[i] == LNV_PATH_MOVE_TO) {
            st_line_(k, k->begin);         /* an open outline is filled as if it were closed */
            st_begin_(k, i, (uint32_t)(p - points), *p);
            ++p;
        } else if (verb[i] == LNV_PATH_LINE_TO) {
            st_line_(k, *p++);
        } else if (verb[i] == LNV_PATH_CLOSE) {
            st_line_(k, k->begin);
        } else {
            const bool cubic = verb[i] == LNV_PATH_CUBIC_TO;
            const LnvVec2 a = p[0], b = p[1], c = cubic ? p[2] : p[1];
            double bend = hypot(x - 2.0 * (double)a.x + (double)b.x, y - 2.0 * (double)a.y + (double)b.y);
            uint32_t n;
            if (cubic) bend = 3.0 * fmax(bend, hypot((double)a.x - 2.0 * (double)b.x + (double)c.x, (double)a.y - 2.0 * (double)b.y + (double)c.y));
            bend = ceil(sqrt(bend / (4.0 * off)));
            n = bend > 1.0 ? (bend < 64.0 ? (uint32_t)bend : 64u) : 1u;
            for (s = 1u; s < n; ++s) {
                const double t = (double)s / (double)n, u = 1.0 - t;
                LnvVec2 to;
                if (cubic) {
                    to.x = (float)(u * u * u * x + 3.0 * u * u * t * (double)a.x + 3.0 * u * t * t * (double)b.x + t * t * t * (double)c.x);
                    to.y = (float)(u * u * u * y + 3.0 * u * u * t * (double)a.y + 3.0 * u * t * t * (double)b.y + t * t * t * (double)c.y);
                } else {
                    to.x = (float)(u * u * x + 2.0 * u * t * (double)a.x + t * t * (double)b.x);
                    to.y = (float)(u * u * y + 2.0 * u * t * (double)a.y + t * t * (double)b.y);
                }
                st_line_(k, to);
            }
            st_line_(k, c);
            p += cubic ? 3u : 2u;
        }
    }
    st_line_(k, k->begin);
}

static double st_side_(LnvVec2 a, LnvVec2 b, LnvVec2 p)
{
    return ((double)b.x - (double)a.x) * ((double)p.y - (double)a.y) - ((double)b.y - (double)a.y) * ((double)p.x - (double)a.x);
}

static bool st_apart_(double p, double q)
{
    return (p > 0.0 && q > 0.0) || (p < 0.0 && q < 0.0);
}

/* The two lines have a point in common. */
static bool st_meet_(const SvgLine_ *p, const SvgLine_ *q)
{
    if (lnv_maxf(p->a.x, p->b.x) < lnv_minf(q->a.x, q->b.x) || lnv_maxf(q->a.x, q->b.x) < lnv_minf(p->a.x, p->b.x) ||
        lnv_maxf(p->a.y, p->b.y) < lnv_minf(q->a.y, q->b.y) || lnv_maxf(q->a.y, q->b.y) < lnv_minf(p->a.y, p->b.y)) {
        return false;
    }
    return !st_apart_(st_side_(p->a, p->b, q->a), st_side_(p->a, p->b, q->b)) && !st_apart_(st_side_(q->a, q->b, p->a), st_side_(q->a, q->b, p->b));
}

typedef struct SvgSweep_ {
    const SvgLine_ *lines;
    bool down;                         /* sorted by y, not by x */
} SvgSweep_;

static float st_low_(const SvgSweep_ *s, uint32_t i)
{
    const SvgLine_ *l = &s->lines[i];
    return s->down ? lnv_minf(l->a.y, l->b.y) : lnv_minf(l->a.x, l->b.x);
}

static float st_high_(const SvgSweep_ *s, uint32_t i)
{
    const SvgLine_ *l = &s->lines[i];
    return s->down ? lnv_maxf(l->a.y, l->b.y) : lnv_maxf(l->a.x, l->b.x);
}

static bool st_before_(const void *user, uint32_t a, uint32_t b)
{
    return st_low_((const SvgSweep_ *)user, a) < st_low_((const SvgSweep_ *)user, b);
}

/* Not over each other; or only at a corner, and there by less than 1/256: squares of a chessboard, a little into each other because the
 * file has rounded numbers. In one outline there would be a neck of that width between them, and Render2D draws what is thinner than a pixel
 * too bold (KI-2248). */
static bool st_beside_(const LnvVec *outlines, uint32_t i, uint32_t k)
{
    const SvgBox a = st_outline_(outlines, i)->box, b = st_outline_(outlines, k)->box;
    const float w = lnv_minf(a.x1, b.x1) - lnv_maxf(a.x0, b.x0), h = lnv_minf(a.y1, b.y1) - lnv_maxf(a.y0, b.y0);
    const float little = lnv_minf(lnv_maxf(a.x1 - a.x0, a.y1 - a.y0), lnv_maxf(b.x1 - b.x0, b.y1 - b.y0)) / 256.0f;
    return w < 0.0f || h < 0.0f || (w <= little && h <= little);
}

/* Outlines that are not apart get the same `group`. */
static void st_group_(LnvVec *outlines)
{
    const uint32_t n = (uint32_t)outlines->count;
    uint32_t i, k, a, b;
    for (i = 1u; i < n; ++i) {
        for (k = 0u; k < i; ++k) {
            if (n <= SVG_MAX_GROUPED && st_beside_(outlines, i, k)) continue;
            for (a = i; st_outline_(outlines, a)->group != a; a = st_outline_(outlines, a)->group) {}
            for (b = k; st_outline_(outlines, b)->group != b; b = st_outline_(outlines, b)->group) {}
            st_outline_(outlines, a > b ? a : b)->group = a > b ? b : a;
            if (n > SVG_MAX_GROUPED) break;
        }
    }
    for (i = 0u; i < n; ++i) {             /* what an outline points to is before it, and points to the first one already */
        SvgOutline_ *o = st_outline_(outlines, i);
        o->group = st_outline_(outlines, o->group)->group;
    }
}

/* Finds the groups in which two lines meet that are not neighbours. False: there are none. `too_much`: to replace them would take
 * too long. */
static bool st_look_(SvgDoc *d, const LnvVec *lines, LnvVec *outlines, bool down, bool *too_much)
{
    SvgSweep_ sweep;
    LnvVec order;
    uint32_t *o;
    const uint32_t n = (uint32_t)lines->count;
    const uint32_t room = SVG_MAX_TANGLE - d->tangle;
    const uint32_t left = SVG_MAX_ALL_PAIRS - d->pairs, most = left < SVG_FEW_PAIRS ? SVG_FEW_PAIRS : left < SVG_MAX_PAIRS ? left : SVG_MAX_PAIRS;
    uint32_t i, k, pairs = 0u, tangle = 0u;
    bool found = false;
    st_group_(outlines);
    sweep.lines = (const SvgLine_ *)lines->data;
    sweep.down = down;
    lnv_vec_init(&order, d->alloc, sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    o = (uint32_t *)lnv_svg_add_(d, &order, n);
    for (i = 0u; i < n && o != NULL; ++i) o[i] = i;
    if (o != NULL) lnv_svg_sort_(o, n, st_before_, &sweep);
    for (i = 0u; i < n && o != NULL && pairs <= most && tangle <= room; ++i) {
        const SvgLine_ *p = &sweep.lines[o[i]];
        const SvgOutline_ *own = st_outline_(outlines, p->outline);
        SvgOutline_ *group = st_outline_(outlines, own->group);
        const float end = st_high_(&sweep, o[i]);
        for (k = i + 1u; k < n && tangle <= room; ++k) {
            const uint32_t a = o[i] < o[k] ? o[i] : o[k], b = o[i] < o[k] ? o[k] : o[i];
            const SvgLine_ *q = &sweep.lines[o[k]];
            if (st_low_(&sweep, o[k]) > end) break;
            if (++pairs > most) break;
            if (p->outline == q->outline && (b == a + 1u || (a == own->first && b == own->last))) continue;
            if (!st_meet_(p, q) || (p->outline != q->outline && st_beside_(outlines, p->outline, q->outline))) continue;
            group->crosses = found = true;
            ++tangle;
        }
    }
    for (i = 0u; i < outlines->count && found; ++i) {
        const SvgOutline_ *own = st_outline_(outlines, i);
        if (st_outline_(outlines, own->group)->crosses && own->last >= own->first) tangle += own->last - own->first + 1u;
    }
    *too_much = pairs > most || tangle > room;
    if (found && !*too_much) d->tangle += tangle;
    lnv_vec_destroy(&order);
    d->pairs = pairs < left ? d->pairs + pairs : SVG_MAX_ALL_PAIRS;
    return found;
}

static uint32_t st_points_(LnvPathVerb verb)
{
    return verb == LNV_PATH_CLOSE ? 0u : verb == LNV_PATH_CUBIC_TO ? 3u : verb == LNV_PATH_QUAD_TO ? 2u : 1u;
}

/* The outlines of a path to where `pen` writes: p' = p * scale + (dx, dy). */
static void st_copy_(SvgDoc *d, SvgPen *pen, const LnvPathVerb *verbs, uint32_t count, const LnvVec2 *q, double scale, double dx, double dy)
{
    uint32_t i, k;
    for (i = 0u; i < count; ++i) {
        const uint32_t n = st_points_(verbs[i]);
        double v[6] = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
        for (k = 0u; k < n; ++k, ++q) {
            v[k * 2u] = (double)q->x * scale + dx;
            v[k * 2u + 1u] = (double)q->y * scale + dy;
        }
        if (verbs[i] == LNV_PATH_MOVE_TO) lnv_svg_pen_move_(pen, v[0], v[1]);
        else if (verbs[i] == LNV_PATH_LINE_TO) lnv_svg_pen_line_(d, pen, v[0], v[1]);
        else if (verbs[i] == LNV_PATH_QUAD_TO) lnv_svg_pen_quad_(d, pen, v[0], v[1], v[2], v[3]);
        else if (verbs[i] == LNV_PATH_CUBIC_TO) lnv_svg_pen_cubic_(d, pen, v[0], v[1], v[2], v[3], v[4], v[5]);
        else lnv_svg_pen_close_(d, pen);
    }
}

/* The outlines that cross (`crossing`), or the others. */
static void st_copy_some_(SvgDoc *d, SvgPen *pen, const SvgPath *path, const LnvVec *outlines, bool crossing, double scale, double dx, double dy)
{
    uint32_t i;
    for (i = 0u; i < outlines->count && d->result == LNV_OK; ++i) {
        const SvgOutline_ *o = st_outline_(outlines, i);
        const uint32_t end = i + 1u < outlines->count ? o[1].verb : path->verbs, end_point = i + 1u < outlines->count ? o[1].point : path->points;
        const LnvPathVerb *verbs = (const LnvPathVerb *)d->verbs.data + path->verb + o->verb;
        LnvVec2 q[64];
        uint32_t at = 0u, point = o->point;
        if (st_outline_(outlines, o->group)->crosses != crossing) continue;
        while (at < end - o->verb) {       /* piece by piece: the pen writes into the same arrays, which may move */
            LnvPathVerb v[16];
            uint32_t n = 0u, used = 0u;
            verbs = (const LnvPathVerb *)d->verbs.data + path->verb + o->verb;
            while (n < 16u && at + n < end - o->verb) used += st_points_(v[n] = verbs[at + n]), ++n;
            if (d->result != LNV_OK || point + used > end_point) return;
            if (used != 0u) memcpy(q, (const LnvVec2 *)d->points.data + path->point + point, used * sizeof(LnvVec2));
            st_copy_(d, pen, v, n, q, scale, dx, dy);
            at += n;
            point += used;
        }
    }
}

/* The same area without crossings. 0 and no error: there is no area. */
static uint32_t st_replace_(SvgDoc *d, uint32_t el, uint32_t index, uint32_t rule, const LnvVec *outlines, double off)
{
    const SvgPath path = *LNV_VEC_AT(&d->paths, SvgPath, index - 1u);
    const double mx = ((double)path.box.x0 + (double)path.box.x1) / 2.0, my = ((double)path.box.y0 + (double)path.box.y1) / 2.0;
    const double scale = SVG_TIDY_SIZE / fmax((double)path.box.x1 - (double)path.box.x0, (double)path.box.y1 - (double)path.box.y0);
    LnvPathOwned out = lnv_path_owned_default();
    LnvPathData data, none;
    SvgPen pen;
    uint32_t made = 0u;
    LnvResult r;
    lnv_svg_pen_begin_(d, &pen);
    st_copy_some_(d, &pen, &path, outlines, true, scale, -mx * scale, -my * scale);
    if (d->result != LNV_OK) return 0u;
    data.verbs = (const LnvPathVerb *)d->verbs.data + pen.path.verb;
    data.verb_count = pen.path.verbs;
    data.points = (const LnvVec2 *)d->points.data + pen.path.point;
    data.point_count = pen.path.points;
    memset(&none, 0, sizeof(none));
    r = pen.bad ? LNV_ERR_LIMIT_EXCEEDED : lnv_path_boolean(d->alloc, &data, rule, &none, LNV_FILL_NONZERO, LNV_PATH_BOOL_UNION, (float)fmin(fmax(off * scale, 1.0), 128.0), &out);
    d->verbs.count = pen.path.verb;        /* that was only for this */
    d->points.count = pen.path.point;
    if (r == LNV_ERR_OUT_OF_MEMORY) {
        (void)lnv_svg_fail_(d, r, "there is no memory left", SVG_NONE);
    } else {
        if (r == LNV_OK) {
            lnv_svg_pen_begin_(d, &pen);
            st_copy_(d, &pen, out.verbs, out.verb_count, out.points, 1.0 / scale, mx, my);
            st_copy_some_(d, &pen, &path, outlines, false, 1.0, 0.0, 0.0);
            made = lnv_svg_pen_end_(d, &pen);
        }
        if (r != LNV_OK || pen.bad) {
            lnv_svg_note_(d, el, LNV_SVG_LEFT_BROKEN, lnv_svg_begin_(d, el));
            made = index;                  /* as it is: some of it is right */
        }
    }
    lnv_path_owned_free(&out);
    return made;
}

uint32_t lnv_svg_tidy_(SvgDoc *d, uint32_t el, uint32_t index, uint32_t rule, const SvgXf *xf)
{
    const SvgPath path = *LNV_VEC_AT(&d->paths, SvgPath, index - 1u);
    const double wide = (double)path.box.x1 - (double)path.box.x0, high = (double)path.box.y1 - (double)path.box.y0, large = fmax(wide, high);
    const double *m = xf->m;
    /* 1/8192 of the drawing, in the units of the path */
    const double off = fmax((double)d->width, (double)d->height) / 8192.0 / sqrt(fmax(m[0] * m[0] + m[1] * m[1], m[2] * m[2] + m[3] * m[3]));
    uint32_t made = index;
    SvgLines_ k;
    if (path.tidy[rule] != 0u) return path.tidy[rule] == SVG_NONE ? 0u : path.tidy[rule];
    if (!(wide > 0.0) || !(high > 0.0)) return 0u;       /* no area */
    memset(&k, 0, sizeof(k));
    k.d = d;
    lnv_vec_init(&k.all, d->alloc, sizeof(SvgLine_), LNV_ALIGNOF(SvgLine_));
    lnv_vec_init(&k.outlines, d->alloc, sizeof(SvgOutline_), LNV_ALIGNOF(SvgOutline_));
    st_flatten_(&k, &path, fmin(fmax(off / 2.0, large / 4096.0), large / 128.0));
    if (d->result == LNV_OK && !k.many && st_look_(d, &k.all, &k.outlines, high > wide, &k.many) && !k.many) made = st_replace_(d, el, index, rule, &k.outlines, off);
    if (k.many) lnv_svg_note_(d, el, LNV_SVG_LEFT_BROKEN, lnv_svg_begin_(d, el));
    lnv_vec_destroy(&k.all);
    lnv_vec_destroy(&k.outlines);
    if (d->result != LNV_OK) return 0u;
    LNV_VEC_AT(&d->paths, SvgPath, index - 1u)->tidy[rule] = made != 0u ? made : SVG_NONE;
    return made;
}
