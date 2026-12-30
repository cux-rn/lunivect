/*
 * Lunivect Ext::Svg - gradients (RFC-0056 §3.3, 4): what they take from each other, where they are, and stops that a canvas has room
 * for.
 * SPDX-License-Identifier: MIT
 */
#include "svg_internal.h"

#include <math.h>
#include <string.h>

#define SVG_MAX_STOPS 256u             /* read; LNV_CANVAS_MAX_GRADIENT_STOPS are drawn */

/* ==== Stops =================================================================================== */

static SvgStop sp_between_(const SvgStop *a, const SvgStop *b, float t)
{
    SvgStop s = *a;
    uint32_t i;
    s.offset = a->offset + (b->offset - a->offset) * t;
    s.alpha = a->alpha + (b->alpha - a->alpha) * t;
    for (i = 0u; i < 3u; ++i) s.rgb[i] = (uint8_t)((float)a->rgb[i] + ((float)b->rgb[i] - (float)a->rgb[i]) * t + 0.5f);
    return s;
}

/* SVG mixes the colors and the opacities by themselves, a canvas colors that are multiplied with them. Between two stops that differ
 * in both that is another color; stops in between, as SVG would have them there, make the difference small. */
static uint32_t sp_fill_in_(SvgStop *s, uint32_t n)
{
    uint32_t i, k, pairs = 0u, more;
    for (i = 0u; i + 1u < n; ++i) {
        if (s[i].alpha != s[i + 1u].alpha && memcmp(s[i].rgb, s[i + 1u].rgb, 3u) != 0 && !s[i].current && !s[i + 1u].current) ++pairs;
    }
    if (pairs == 0u || n >= LNV_CANVAS_MAX_GRADIENT_STOPS) return n;
    more = (LNV_CANVAS_MAX_GRADIENT_STOPS - n) / pairs;
    if (more > 3u) more = 3u;
    for (i = 0u; i + 1u < n && more != 0u; ++i) {
        const SvgStop a = s[i], b = s[i + 1u];
        if (a.alpha == b.alpha || memcmp(a.rgb, b.rgb, 3u) == 0 || a.current || b.current) continue;
        memmove(s + i + 1u + more, s + i + 1u, (n - i - 1u) * sizeof(*s));
        for (k = 0u; k < more; ++k) s[i + 1u + k] = sp_between_(&a, &b, (float)(k + 1u) / (float)(more + 1u));
        n += more;
        i += more;
    }
    return n;
}

/* Takes away the stop that is missed least, until there are not too many. */
static uint32_t sp_thin_out_(SvgStop *s, uint32_t n)
{
    while (n > LNV_CANVAS_MAX_GRADIENT_STOPS) {
        uint32_t i, k, best = 1u;
        float least = 1e9f;
        for (i = 1u; i + 1u < n; ++i) {
            const float wide = s[i + 1u].offset - s[i - 1u].offset;
            const SvgStop there = sp_between_(&s[i - 1u], &s[i + 1u], wide > 0.0f ? (s[i].offset - s[i - 1u].offset) / wide : 0.5f);
            float off = fabsf(there.alpha - s[i].alpha) * 255.0f;
            for (k = 0u; k < 3u; ++k) off = lnv_maxf(off, fabsf((float)there.rgb[k] - (float)s[i].rgb[k]));
            if (s[i].current != s[i - 1u].current || s[i].current != s[i + 1u].current) off = 255.0f;
            off *= wide;                   /* how wrong it would be, and how much of the gradient */
            if (off < least) {
                least = off;
                best = i;
            }
        }
        memmove(s + best, s + best + 1u, (n - best - 1u) * sizeof(*s));
        --n;
    }
    return n;
}

/* The stops of the gradient `el`: index of a SvgGradient that has nothing but them. Read once. */
static const SvgGradient *sp_stops_(SvgWalk *w, uint32_t el)
{
    SvgDoc *d = w->d;
    SvgStop s[SVG_MAX_STOPS];
    const uint32_t back = w->el;
    SvgGradient *out;
    SvgStop *kept;
    SvgStyle style;
    uint32_t child, n = 0u;
    float at = 0.0f;
    if (svg_el(d, el)->cache != 0u) return LNV_VEC_AT(&d->gradients, SvgGradient, svg_el(d, el)->cache - 1u);
    memset(&style, 0, sizeof(style));
    lnv_svg_style_of_(w, el, &style);
    for (child = svg_el(d, el)->child; child != 0u; child = svg_el(d, child)->next) {
        SvgStyle own = style;
        SvgColor c;
        float offset = 0.0f, alpha = 1.0f;
        if (svg_el(d, child)->tag != SVG_E_STOP) continue;
        if (n == SVG_MAX_STOPS) {
            lnv_svg_note_(d, el, LNV_SVG_LEFT_GRADIENT, lnv_svg_begin_(d, child));
            break;
        }
        if (!lnv_svg_step_(d, child)) break;
        lnv_svg_values_(w, child);
        lnv_svg_style_read_(w, &own);
        memset(&c, 0, sizeof(c));
        c.alpha = 1.0f;
        if (svg_has(w, SVG_A_OFFSET) && !lnv_svg_share_(d, w->p[SVG_A_OFFSET], &offset)) lnv_svg_unread_(w, SVG_A_OFFSET);
        if (svg_has(w, SVG_A_STOP_OPACITY) && !lnv_svg_share_(d, w->p[SVG_A_STOP_OPACITY], &alpha)) lnv_svg_unread_(w, SVG_A_STOP_OPACITY);
        if (svg_has(w, SVG_A_STOP_COLOR) && !lnv_svg_color_(d, w->p[SVG_A_STOP_COLOR], &c)) lnv_svg_unread_(w, SVG_A_STOP_COLOR);
        if (c.current) c = own.color;
        at = lnv_maxf(at, offset);         /* never before the one before it */
        s[n].offset = at;
        s[n].alpha = c.alpha * alpha;
        s[n].current = c.current;
        memcpy(s[n++].rgb, c.rgb, 3u);
    }
    if (n > LNV_CANVAS_MAX_GRADIENT_STOPS) lnv_svg_note_(d, el, LNV_SVG_LEFT_GRADIENT, lnv_svg_begin_(d, el));
    n = sp_fill_in_(s, sp_thin_out_(s, n));
    lnv_svg_values_(w, back);
    out = (SvgGradient *)lnv_svg_add_(d, &d->gradients, 1u);
    kept = (SvgStop *)lnv_svg_add_(d, &d->stops, n);
    if (out == NULL || (kept == NULL && n != 0u) || d->result != LNV_OK) return NULL;
    if (n != 0u) memcpy(kept, s, n * sizeof(*s));
    out->stop = (uint32_t)d->stops.count - n;
    out->stops = n;
    svg_el(d, el)->cache = (uint32_t)d->gradients.count;
    return out;
}

/* ==== Where it is ============================================================================= */

/* The attribute `id` of the first of the gradients that has it. */
static bool sp_find_(SvgDoc *d, const uint32_t *chain, uint32_t n, uint32_t id, SvgSlice *out)
{
    uint32_t i;
    for (i = 0u; i < n; ++i) {             /* and whoever asked reads it: for every shape that is painted with it */
        if (lnv_svg_find_(d, chain[i], id, out) && lnv_svg_work_(d, out->len) && lnv_svg_trim_(d, *out).len != 0u) return true;
    }
    return false;
}

static double sp_length_(SvgWalk *w, const uint32_t *chain, uint32_t n, uint32_t id, double whole, double normal)
{
    SvgSlice s, all;
    double v;
    if (!sp_find_(w->d, chain, n, id, &s)) return normal;
    all = s;
    if (lnv_svg_length_(w->d, &s, whole, &v) && lnv_svg_trim_(w->d, s).len == 0u) return v;
    lnv_svg_note_(w->d, chain[0], LNV_SVG_LEFT_STYLE, all);
    return normal;
}

static bool sp_solid_(SvgOp *op, const SvgStop *s)
{
    op->paint = s->current ? LNV_LNVD_PAINT_CURRENT : LNV_LNVD_PAINT_COLOR;
    memcpy(op->rgb, s->rgb, 3u);
    op->alpha *= s->alpha;
    return op->alpha > 0.0f;
}

static bool sp_fits_(const float *v, uint32_t n)
{
    uint32_t i;
    for (i = 0u; i < n; ++i) {
        if (!(fabsf(v[i]) <= LNV_LNVD_MAX_COORD)) return false;
    }
    return true;
}

static bool sp_gradient_(SvgWalk *w, uint32_t target, const SvgShape *shape, SvgOp *op)
{
    SvgDoc *d = w->d;
    const bool linear = svg_el(d, target)->tag == SVG_E_LINEAR;
    const double vw = (double)w->view_w, vh = (double)w->view_h;
    uint32_t chain[SVG_MAX_HREFS + 1u], n = 0u, i, source = target;
    const SvgGradient *stops;
    SvgGradient g;
    SvgGradient *out;
    SvgXf m = lnv_svg_xf_make_(1.0, 0.0, 0.0, 1.0, 0.0, 0.0);
    SvgSlice s;
    double x_whole = vw, y_whole = vh, r_whole = sqrt((vw * vw + vh * vh) / 2.0);
    bool boxed = true;
    SvgStop last;
    for (;;) {
        uint32_t next;
        chain[n++] = target;
        if (!lnv_svg_find_(d, target, SVG_A_HREF, &s) && !lnv_svg_find_(d, target, SVG_A_XLINK_HREF, &s)) break;
        next = lnv_svg_target_(d, target, s);
        if (next == 0u || (svg_el(d, next)->tag != SVG_E_LINEAR && svg_el(d, next)->tag != SVG_E_RADIAL)) break;
        for (i = 0u; i < n && chain[i] != next; ++i) {}
        if (i < n || n > SVG_MAX_HREFS) {
            lnv_svg_note_(d, target, LNV_SVG_LEFT_BROKEN, s);
            break;
        }
        target = next;
    }
    for (i = 0u; i < n; ++i) {
        uint32_t child = svg_el(d, chain[i])->child;
        while (child != 0u && svg_el(d, child)->tag != SVG_E_STOP) child = svg_el(d, child)->next;
        if (child == 0u) continue;
        source = chain[i];
        break;
    }
    stops = sp_stops_(w, source);
    if (stops == NULL || stops->stops == 0u) return false;
    memset(&g, 0, sizeof(g));
    g.stop = stops->stop;
    g.stops = stops->stops;
    last = *LNV_VEC_AT(&d->stops, SvgStop, g.stop + g.stops - 1u);
    if (g.stops == 1u) return sp_solid_(op, &last);

    if (sp_find_(d, chain, n, SVG_A_GRADIENT_UNITS, &s)) boxed = !lnv_svg_same_(d, s, "userspaceonuse");
    if (boxed) {
        const double wide = (double)shape->box.x1 - (double)shape->box.x0, high = (double)shape->box.y1 - (double)shape->box.y0;
        if (!(wide > 0.0) || !(high > 0.0)) return false;            /* SVG 2 §8.11: then it is not applied */
        m = lnv_svg_xf_make_(wide, 0.0, 0.0, high, (double)shape->box.x0, (double)shape->box.y0);
        x_whole = y_whole = r_whole = 1.0;
    }
    if (sp_find_(d, chain, n, SVG_A_GRADIENT_TRANSFORM, &s)) {
        SvgXf own;
        if (lnv_svg_transform_(d, s, &own)) m = lnv_svg_xf_mul_(&m, &own);
        else lnv_svg_note_(d, chain[0], LNV_SVG_LEFT_STYLE, s);
    }
    if (sp_find_(d, chain, n, SVG_A_SPREAD, &s)) {
        g.spread = lnv_svg_word_(d, s, "pad repeat reflect ", SVG_NONE);
        if (g.spread == SVG_NONE) {
            g.spread = LNV_GRADIENT_PAD;
            lnv_svg_note_(d, chain[0], LNV_SVG_LEFT_STYLE, s);
        }
    }
    if (!(fabs(m.m[0] * m.m[3] - m.m[1] * m.m[2]) > 0.0)) return sp_solid_(op, &last);
    if (linear) {
        const double x1 = sp_length_(w, chain, n, SVG_A_X1, x_whole, 0.0), y1 = sp_length_(w, chain, n, SVG_A_Y1, y_whole, 0.0);
        const double x2 = sp_length_(w, chain, n, SVG_A_X2, x_whole, x_whole), y2 = sp_length_(w, chain, n, SVG_A_Y2, y_whole, 0.0);
        const double dx = x2 - x1, dy = y2 - y1;
        double ux, uy, vx, vy, along, px, py;
        if (dx == 0.0 && dy == 0.0) return sp_solid_(op, &last);
        /* Lines of one color stay lines, but do not stay at a right angle: the new end is where the new right angle is. */
        ux = m.m[0] * -dy + m.m[2] * dx;
        uy = m.m[1] * -dy + m.m[3] * dx;
        vx = m.m[0] * dx + m.m[2] * dy;
        vy = m.m[1] * dx + m.m[3] * dy;
        along = (vx * ux + vy * uy) / (ux * ux + uy * uy);
        px = m.m[0] * x1 + m.m[2] * y1 + m.m[4];
        py = m.m[1] * x1 + m.m[3] * y1 + m.m[5];
        g.v[0] = (float)px;
        g.v[1] = (float)py;
        g.v[2] = (float)(px + vx - along * ux);
        g.v[3] = (float)(py + vy - along * uy);
        op->paint = LNV_LNVD_PAINT_LINEAR;
    } else {
        const double cx = sp_length_(w, chain, n, SVG_A_CX, x_whole, 0.5 * x_whole), cy = sp_length_(w, chain, n, SVG_A_CY, y_whole, 0.5 * y_whole);
        const double r = sp_length_(w, chain, n, SVG_A_R, r_whole, 0.5 * r_whole);
        const double fx = sp_length_(w, chain, n, SVG_A_FX, x_whole, cx), fy = sp_length_(w, chain, n, SVG_A_FY, y_whole, cy);
        const SvgXf in = lnv_svg_xf_make_(r, 0.0, 0.0, r, cx, cy);
        const double *q = m.m;
        double size, off;
        if (!(r > 0.0)) return sp_solid_(op, &last);
        if (fabs(fx - cx) + fabs(fy - cy) > 1e-3 * r) lnv_svg_note_(d, chain[0], LNV_SVG_LEFT_GRADIENT, lnv_svg_begin_(d, chain[0]));
        m = lnv_svg_xf_mul_(&m, &in);      /* from a circle around (0, 0) with the radius 1 */
        size = q[0] * q[0] + q[1] * q[1];
        off = fabs(size - q[2] * q[2] - q[3] * q[3]) + fabs(q[0] * q[2] + q[1] * q[3]);
        op->paint = LNV_LNVD_PAINT_RADIAL;
        if (off <= 1e-5 * size) {          /* it stays a circle */
            g.v[0] = (float)q[4];
            g.v[1] = (float)q[5];
            g.v[2] = (float)sqrt(size);
            g.v[3] = g.v[6] = 1.0f;
            if (!(g.v[2] > 0.0f)) return sp_solid_(op, &last);       /* it was something before it was a float */
        } else {
            g.v[2] = 1.0f;
            for (i = 0u; i < 6u; ++i) g.v[3u + i] = (float)q[i];
        }
    }
    if (!sp_fits_(g.v, 9u)) {
        lnv_svg_note_(d, w->el, LNV_SVG_LEFT_BROKEN, lnv_svg_begin_(d, chain[0]));
        return false;
    }
    out = (SvgGradient *)lnv_svg_add_(d, &d->gradients, 1u);
    if (out == NULL) return false;
    *out = g;
    op->gradient = (uint32_t)d->gradients.count - 1u;
    return true;
}

bool lnv_svg_paint_server_(SvgWalk *w, const SvgStyle *st, const SvgPaintStyle *paint, const SvgShape *shape, SvgOp *op)
{
    SvgDoc *d = w->d;
    const uint32_t target = lnv_svg_target_(d, w->el, paint->ref);
    const uint32_t tag = target != 0u ? svg_el(d, target)->tag : SVG_E_OTHER;
    SvgColor c = paint->color;
    if (tag == SVG_E_LINEAR || tag == SVG_E_RADIAL) {
        w->view_w = st->view_w;
        w->view_h = st->view_h;
        return sp_gradient_(w, target, shape, op);
    }
    if (target != 0u) lnv_svg_note_(d, w->el, tag == SVG_E_PATTERN ? LNV_SVG_LEFT_PATTERN : LNV_SVG_LEFT_BROKEN, paint->ref);
    if (paint->fallback == SVG_PAINT_NONE) return false;
    if (c.current) c = st->color;
    op->paint = c.current ? LNV_LNVD_PAINT_CURRENT : LNV_LNVD_PAINT_COLOR;
    memcpy(op->rgb, c.rgb, 3u);
    op->alpha *= c.alpha;
    return op->alpha > 0.0f;
}
