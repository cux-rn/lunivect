/*
 * Lunivect Ext::Svg - the way through the elements: what they inherit, where they are, what is drawn of them. <use> goes to the
 * element that it means and comes back; the way back is in an array (SvgWalk::frames).
 * SPDX-License-Identifier: MIT
 */
#include "svg_internal.h"

#include <math.h>
#include <string.h>

/* ==== What is written at an element =========================================================== */

/* What of `var(--name, fallback)` is to be used: at = SVG_NONE if there is no fallback. */
static SvgSlice sw_variable_(SvgWalk *w, SvgSlice s)
{
    const SvgDoc *d = w->d;
    const SvgSlice all = s;
    while (s.len > 5u && lnv_svg_same_(d, svg_slice(s.at, 4u), "var(") && d->text[s.at + s.len - 1u] == ')') {
        const char *comma = (const char *)memchr(d->text + s.at, ',', s.len);
        if (comma == NULL) {
            lnv_svg_note_(w->d, w->el, LNV_SVG_LEFT_STYLE, all);
            return svg_slice(SVG_NONE, 0u);
        }
        s.len -= (uint32_t)(comma - (d->text + s.at)) + 2u;
        s.at = (uint32_t)(comma - d->text) + 1u;
        s = lnv_svg_trim_(d, s);
        if (d->own_variables) lnv_svg_note_(w->d, w->el, LNV_SVG_LEFT_STYLE, all); /* the file may say what it is, and nobody has looked */
    }
    return s;
}

static bool sw_inherited_(uint32_t id)
{
    switch (id) {
    case SVG_A_OPACITY: case SVG_A_CLIP_PATH: case SVG_A_MASK: case SVG_A_STOP_COLOR: case SVG_A_STOP_OPACITY: case SVG_A_OVERFLOW:
    case SVG_A_TRANSFORM: case SVG_A_FILTER:
        return false;
    default:
        return true;
    }
}

/* The outline is not counted here: sw_read_path_ does that, when it is read. */
void lnv_svg_values_(SvgWalk *w, uint32_t el)
{
    const SvgDoc *d = w->d;
    const SvgEl *e = svg_el(d, el);
    uint32_t i, letters = 0u;
    w->el = el;
    for (i = 0u; i < SVG_A_COUNT; ++i) w->p[i] = svg_slice(SVG_NONE, 0u);
    for (i = 0u; i < e->attrs; ++i) {
        SvgAttr *a = (SvgAttr *)d->attrs.data + e->attr + i;
        const uint32_t id = a->id_len >> 24;
        SvgSlice s = lnv_svg_trim_(d, svg_slice(a->at, a->id_len & 0xFFFFFFu));
        a->at = s.at;                      /* the next time there are no blanks to go over, of the outline neither */
        a->id_len = id << 24 | s.len;
        if (id != SVG_A_D && id != SVG_A_POINTS) letters += s.len;      /* together at most the file */
        if (s.len == 0u) continue;
        if (d->text[s.at] == 'v') s = sw_variable_(w, s);
        if (s.at != SVG_NONE && d->text[s.at] == 'i' && lnv_svg_same_(d, s, "inherit")) {
            if (!sw_inherited_(id)) lnv_svg_note_(w->d, el, LNV_SVG_LEFT_STYLE, s);
            continue;
        }
        w->p[id] = s;
    }
    (void)lnv_svg_work_(w->d, letters);
}

void lnv_svg_unread_(SvgWalk *w, uint32_t id)
{
    lnv_svg_note_(w->d, w->el, LNV_SVG_LEFT_STYLE, w->p[id]);
}

double lnv_svg_len_(SvgWalk *w, uint32_t id, double whole, double normal)
{
    SvgSlice s = w->p[id];
    double v;
    if (!svg_has(w, id) || lnv_svg_same_(w->d, s, "auto")) return normal;
    if (lnv_svg_length_(w->d, &s, whole, &v) && lnv_svg_trim_(w->d, s).len == 0u) return v;
    lnv_svg_unread_(w, id);
    return normal;
}

bool lnv_svg_url_(const SvgDoc *d, SvgSlice *s, SvgSlice *ref)
{
    const char *close;
    uint32_t end;
    if (s->len < 5u || !lnv_svg_same_(d, svg_slice(s->at, 4u), "url(")) return false;
    close = (const char *)memchr(d->text + s->at, ')', s->len);
    if (close == NULL) return false;
    end = (uint32_t)(close - d->text);
    *ref = lnv_svg_trim_(d, svg_slice(s->at + 4u, end - s->at - 4u));
    if (ref->len >= 2u && (d->text[ref->at] == '"' || d->text[ref->at] == '\'') && d->text[ref->at + ref->len - 1u] == d->text[ref->at]) {
        *ref = lnv_svg_trim_(d, svg_slice(ref->at + 1u, ref->len - 2u));
    }
    *s = lnv_svg_trim_(d, svg_slice(end + 1u, s->at + s->len - end - 1u));
    return true;
}

/* ==== Style =================================================================================== */

static void sw_read_paint_(SvgWalk *w, uint32_t id, SvgPaintStyle *out)
{
    const SvgDoc *d = w->d;
    SvgSlice s = w->p[id];
    SvgPaintStyle paint;
    bool known = true;
    if (!svg_has(w, id)) return;
    memset(&paint, 0, sizeof(paint));
    if (lnv_svg_url_(d, &s, &paint.ref)) {
        paint.kind = SVG_PAINT_SERVER;
        if (s.len != 0u && !lnv_svg_same_(d, s, "none")) {
            known = lnv_svg_color_(d, s, &paint.color);
            paint.fallback = SVG_PAINT_COLOR;
        }
    } else if (!lnv_svg_same_(d, s, "none")) {
        paint.kind = SVG_PAINT_COLOR;
        known = lnv_svg_color_(d, s, &paint.color);
    }
    if (known) *out = paint;
    else lnv_svg_unread_(w, id);
}

static void sw_read_share_(SvgWalk *w, uint32_t id, float *out)
{
    if (svg_has(w, id) && !lnv_svg_share_(w->d, w->p[id], out)) lnv_svg_unread_(w, id);
}

static void sw_read_word_(SvgWalk *w, uint32_t id, const char *words, uint8_t *out)
{
    uint32_t i;
    if (!svg_has(w, id)) return;
    i = lnv_svg_word_(w->d, w->p[id], words, SVG_NONE);
    if (i != SVG_NONE) *out = (uint8_t)i;
    else lnv_svg_unread_(w, id);
}

static double sw_across_(const SvgStyle *st)
{
    return sqrt(((double)st->view_w * (double)st->view_w + (double)st->view_h * (double)st->view_h) / 2.0);
}

void lnv_svg_style_read_(SvgWalk *w, SvgStyle *st)
{
    static const uint8_t markers[] = {SVG_A_MARKER, SVG_A_MARKER_START, SVG_A_MARKER_MID, SVG_A_MARKER_END};
    const SvgDoc *d = w->d;
    const double across = sw_across_(st);
    double wide;
    uint8_t word;
    uint32_t i;
    if (svg_has(w, SVG_A_COLOR)) {
        SvgColor c;
        if (!lnv_svg_color_(d, w->p[SVG_A_COLOR], &c)) lnv_svg_unread_(w, SVG_A_COLOR);
        else if (!c.current) st->color = c;
    }
    sw_read_paint_(w, SVG_A_FILL, &st->fill);
    sw_read_paint_(w, SVG_A_STROKE, &st->stroke);
    sw_read_share_(w, SVG_A_FILL_OPACITY, &st->fill_opacity);
    sw_read_share_(w, SVG_A_STROKE_OPACITY, &st->stroke_opacity);
    sw_read_word_(w, SVG_A_FILL_RULE, "nonzero evenodd ", &st->fill_rule);
    sw_read_word_(w, SVG_A_CLIP_RULE, "nonzero evenodd ", &st->clip_rule);
    sw_read_word_(w, SVG_A_CAP, "butt round square ", &st->cap);
    sw_read_word_(w, SVG_A_JOIN, "round miter bevel ", &st->join);
    wide = lnv_svg_len_(w, SVG_A_STROKE_WIDTH, across, (double)st->width);
    if (wide >= 0.0) st->width = (float)wide;
    else lnv_svg_unread_(w, SVG_A_STROKE_WIDTH);
    st->dash_offset = lnv_svg_len_(w, SVG_A_DASH_OFFSET, across, st->dash_offset);
    if (svg_has(w, SVG_A_MITER)) {
        SvgSlice s = w->p[SVG_A_MITER];
        double v;
        if (!lnv_svg_number_(d, &s, &v) || s.len != 0u) lnv_svg_unread_(w, SVG_A_MITER);
        else if (v >= 1.0) st->miter = v < 1000.0 ? (float)v : 1000.0f;    /* less is an error: SVG says that it is as if it were not there */
    }
    if (svg_has(w, SVG_A_DASHES)) st->dashes = lnv_svg_same_(d, w->p[SVG_A_DASHES], "none") ? svg_slice(0u, 0u) : w->p[SVG_A_DASHES];
    word = st->hidden ? 1u : 0u;
    sw_read_word_(w, SVG_A_VISIBILITY, "visible hidden collapse ", &word);
    st->hidden = word != 0u;
    for (i = 0u; i < LNV_ARRAY_COUNT(markers); ++i) {
        if (svg_has(w, markers[i])) st->marker = lnv_svg_same_(d, w->p[markers[i]], "none") ? svg_slice(0u, 0u) : w->p[markers[i]];
    }
    if (svg_has(w, SVG_A_PAINT_ORDER)) {      /* what is not written comes behind, in the usual order */
        const SvgSlice s = w->p[SVG_A_PAINT_ORDER];
        const char *stroke = NULL, *fill = NULL;
        for (i = 0u; i + 3u < s.len; ++i) {
            if (fill == NULL && memcmp(d->text + s.at + i, "fill", 4u) == 0) fill = d->text + s.at + i;
            if (stroke == NULL && i + 5u < s.len && memcmp(d->text + s.at + i, "stroke", 6u) == 0) stroke = d->text + s.at + i;
        }
        st->stroke_first = stroke != NULL && (fill == NULL || stroke < fill);
    }
}

static void sw_first_style_(SvgStyle *st)
{
    memset(st, 0, sizeof(*st));
    st->fill.kind = SVG_PAINT_COLOR;
    st->fill.color.alpha = 1.0f;
    st->color.current = true;
    st->color.alpha = 1.0f;
    st->fill_opacity = st->stroke_opacity = 1.0f;
    st->width = 1.0f;
    st->miter = 4.0f;
    st->join = LNV_STROKE_JOIN_MITER;
}

void lnv_svg_style_of_(SvgWalk *w, uint32_t el, SvgStyle *st)
{
    uint32_t chain[SVG_XML_MAX_DEPTH], n = 0u;
    const float view_w = st->view_w, view_h = st->view_h;
    sw_first_style_(st);
    st->view_w = view_w;
    st->view_h = view_h;
    for (; el != 0u && n < SVG_XML_MAX_DEPTH; el = svg_el(w->d, el)->parent) chain[n++] = el;
    while (n-- > 0u) {
        lnv_svg_values_(w, chain[n]);
        lnv_svg_style_read_(w, st);
    }
}

SvgXf lnv_svg_element_xf_(SvgWalk *w, uint32_t id, const SvgXf *outer)
{
    SvgXf own, all;
    if (!svg_has(w, id)) return *outer;
    if (!lnv_svg_transform_(w->d, w->p[id], &own)) {
        lnv_svg_unread_(w, id);
        return *outer;
    }
    if (id == SVG_A_TRANSFORM && (w->el == 1u || svg_has(w, SVG_A_TRANSFORM_ORIGIN))) {
        double x = 0.0, y = 0.0;
        if (svg_has(w, SVG_A_TRANSFORM_ORIGIN)) {
            SvgSlice s = w->p[SVG_A_TRANSFORM_ORIGIN];
            const bool two = memchr(w->d->text + s.at, '%', s.len) == NULL && lnv_svg_length_(w->d, &s, 0.0, &x) && lnv_svg_length_(w->d, &s, 0.0, &y);
            if (!two || lnv_svg_trim_(w->d, s).len != 0u) {
                lnv_svg_unread_(w, SVG_A_TRANSFORM_ORIGIN);
                x = y = 0.0;
            }
        } else {            /* the whole picture is a box of CSS, and turns about its middle */
            x = 0.5 * (double)w->d->width;
            y = 0.5 * (double)w->d->height;
        }
        if (x != 0.0 || y != 0.0) {
            const SvgXf there = lnv_svg_xf_make_(1.0, 0.0, 0.0, 1.0, x, y), back = lnv_svg_xf_make_(1.0, 0.0, 0.0, 1.0, -x, -y);
            own = lnv_svg_xf_mul_(&there, &own);
            own = lnv_svg_xf_mul_(&own, &back);
        }
    }
    all = lnv_svg_xf_mul_(outer, &own);
    return all;
}

/* ==== Shapes ================================================================================== */

static void sw_ellipse_(SvgDoc *d, SvgPen *p, double cx, double cy, double rx, double ry)
{
    lnv_svg_pen_move_(p, cx + rx, cy);
    lnv_svg_pen_arc_(d, p, rx, ry, 0.0, false, true, cx, cy + ry);
    lnv_svg_pen_arc_(d, p, rx, ry, 0.0, false, true, cx - rx, cy);
    lnv_svg_pen_arc_(d, p, rx, ry, 0.0, false, true, cx, cy - ry);
    lnv_svg_pen_arc_(d, p, rx, ry, 0.0, false, true, cx + rx, cy);
    lnv_svg_pen_close_(d, p);
}

/* SVG 2 §10.2 says where it begins: dashes begin there. */
static void sw_rect_(SvgDoc *d, SvgPen *p, double x, double y, double w, double h, double rx, double ry)
{
    const bool round = rx > 0.0 && ry > 0.0;
    if (!round) rx = ry = 0.0;
    lnv_svg_pen_move_(p, x + rx, y);
    if (x + w - rx > x + rx) lnv_svg_pen_line_(d, p, x + w - rx, y);
    if (round) lnv_svg_pen_arc_(d, p, rx, ry, 0.0, false, true, x + w, y + ry);
    if (y + h - ry > y + ry) lnv_svg_pen_line_(d, p, x + w, y + h - ry);
    if (round) lnv_svg_pen_arc_(d, p, rx, ry, 0.0, false, true, x + w - rx, y + h);
    if (x + w - rx > x + rx) lnv_svg_pen_line_(d, p, x + rx, y + h);
    if (round) lnv_svg_pen_arc_(d, p, rx, ry, 0.0, false, true, x, y + h - ry);
    if (round && y + h - ry > y + ry) lnv_svg_pen_line_(d, p, x, y + ry);
    if (round) lnv_svg_pen_arc_(d, p, rx, ry, 0.0, false, true, x + rx, y);
    lnv_svg_pen_close_(d, p);
}

uint32_t lnv_svg_outline_(SvgDoc *d, SvgShape *s)
{
    SvgPen p;
    const double x = (double)s->v[0], y = (double)s->v[1], w = (double)s->v[2], h = (double)s->v[3];
    if (s->path != 0u || s->op == LNV_LNVD_FILL_PATH) return s->path;
    lnv_svg_pen_begin_(d, &p);
    if (s->op == LNV_LNVD_FILL_ELLIPSE) sw_ellipse_(d, &p, x + w / 2.0, y + h / 2.0, w / 2.0, h / 2.0);
    else sw_rect_(d, &p, x, y, w, h, (double)s->v[4], (double)s->v[4]);
    s->path = lnv_svg_pen_end_(d, &p);
    return s->path;
}

static bool sw_fits_(double v)
{
    return fabs(v) <= (double)LNV_LNVD_MAX_COORD;
}

static bool sw_box_shape_(SvgWalk *w, SvgShape *out, uint8_t op, double x, double y, double wide, double high, double radius)
{
    if (!sw_fits_(x) || !sw_fits_(y) || !sw_fits_(wide) || !sw_fits_(high) || !sw_fits_(x + wide) || !sw_fits_(y + high)) {
        lnv_svg_note_(w->d, w->el, LNV_SVG_LEFT_BROKEN, lnv_svg_begin_(w->d, w->el));
        return false;
    }
    out->op = op;
    out->corners = true;
    out->v[0] = (float)x;
    out->v[1] = (float)y;
    out->v[2] = (float)wide;
    out->v[3] = (float)high;
    out->v[4] = (float)radius;
    out->box.x0 = (float)x;
    out->box.y0 = (float)y;
    out->box.x1 = (float)(x + wide);
    out->box.y1 = (float)(y + high);
    return out->v[2] > 0.0f && out->v[3] > 0.0f;
}

/* `points` of a polygon, `d` of a path. */
static void sw_read_path_(SvgWalk *w, SvgPen *p, uint32_t tag)
{
    const uint32_t id = tag == SVG_E_PATH ? SVG_A_D : SVG_A_POINTS;
    SvgDoc *d = w->d;
    SvgSlice s = w->p[id];
    bool right = true;
    if (!svg_has(w, id) || !lnv_svg_work_(d, s.len * 4u)) return;      /* numbers, and points of them: slower than words */
    if (tag == SVG_E_PATH) {
        if (!lnv_svg_same_(d, s, "none")) right = lnv_svg_path_data_(d, p, s);
    } else {
        bool first = true;
        for (;;) {
            double x = 0.0, y = 0.0;
            lnv_svg_commas_(d, &s);
            if (s.len == 0u) break;
            right = lnv_svg_number_(d, &s, &x);
            lnv_svg_commas_(d, &s);
            right = right && lnv_svg_number_(d, &s, &y);
            if (!right || p->bad || d->result != LNV_OK) break;
            if (first) lnv_svg_pen_move_(p, x, y);
            else lnv_svg_pen_line_(d, p, x, y);
            first = false;
        }
        if (tag == SVG_E_POLYGON) lnv_svg_pen_close_(d, p);
    }
    if (!right || p->bad) lnv_svg_note_(d, w->el, LNV_SVG_LEFT_BROKEN, w->p[id]);
}

bool lnv_svg_shape_(SvgWalk *w, const SvgStyle *st, uint32_t tag, bool shared, SvgShape *out)
{
    SvgDoc *d = w->d;
    const double vw = (double)st->view_w, vh = (double)st->view_h;
    SvgPen p;
    memset(out, 0, sizeof(*out));
    if (tag == SVG_E_RECT) {
        const double x = lnv_svg_len_(w, SVG_A_X, vw, 0.0), y = lnv_svg_len_(w, SVG_A_Y, vh, 0.0);
        const double wide = lnv_svg_len_(w, SVG_A_WIDTH, vw, 0.0), high = lnv_svg_len_(w, SVG_A_HEIGHT, vh, 0.0);
        double rx = lnv_svg_len_(w, SVG_A_RX, vw, -1.0), ry = lnv_svg_len_(w, SVG_A_RY, vh, -1.0);
        if (!(rx >= 0.0)) rx = ry;
        if (!(ry >= 0.0)) ry = rx;
        rx = rx > 0.0 ? (rx < wide / 2.0 ? rx : wide / 2.0) : 0.0;
        ry = ry > 0.0 ? (ry < high / 2.0 ? ry : high / 2.0) : 0.0;
        if (!sw_box_shape_(w, out, LNV_LNVD_FILL_RECT, x, y, wide, high, rx > 0.0 && ry > 0.0 ? rx : 0.0)) return false;
        if (fabs(rx - ry) <= 1e-6 * wide || !(rx > 0.0) || !(ry > 0.0)) return true;
        lnv_svg_pen_begin_(d, &p);
        sw_rect_(d, &p, x, y, wide, high, rx, ry);
    } else if (tag == SVG_E_CIRCLE || tag == SVG_E_ELLIPSE) {
        const double cx = lnv_svg_len_(w, SVG_A_CX, vw, 0.0), cy = lnv_svg_len_(w, SVG_A_CY, vh, 0.0);
        double rx, ry;
        if (tag == SVG_E_CIRCLE) {
            rx = ry = lnv_svg_len_(w, SVG_A_R, sw_across_(st), 0.0);
        } else {
            rx = lnv_svg_len_(w, SVG_A_RX, vw, -1.0);
            ry = lnv_svg_len_(w, SVG_A_RY, vh, -1.0);
            if (!(rx >= 0.0)) rx = ry;
            if (!(ry >= 0.0)) ry = rx;
        }
        if (!(rx > 0.0) || !(ry > 0.0)) return false;
        if (!sw_box_shape_(w, out, LNV_LNVD_FILL_ELLIPSE, cx - rx, cy - ry, 2.0 * rx, 2.0 * ry, 0.0)) return false;
        out->corners = false;
        return true;
    } else if (tag == SVG_E_LINE) {
        lnv_svg_pen_begin_(d, &p);
        lnv_svg_pen_move_(&p, lnv_svg_len_(w, SVG_A_X1, vw, 0.0), lnv_svg_len_(w, SVG_A_Y1, vh, 0.0));
        lnv_svg_pen_line_(d, &p, lnv_svg_len_(w, SVG_A_X2, vw, 0.0), lnv_svg_len_(w, SVG_A_Y2, vh, 0.0));
        if (p.bad) lnv_svg_note_(d, w->el, LNV_SVG_LEFT_BROKEN, lnv_svg_begin_(d, w->el));
    } else {
        const uint32_t cache = svg_el(d, w->el)->cache;
        lnv_svg_pen_begin_(d, &p);
        if (shared && cache != 0u) p.path.verbs = 0u;
        else sw_read_path_(w, &p, tag);
        if (shared) {
            if (cache == 0u) {
                const uint32_t made = lnv_svg_pen_end_(d, &p);
                svg_el(d, w->el)->cache = made != 0u ? made : SVG_NONE;
            }
            out->path = svg_el(d, w->el)->cache;
            if (out->path == SVG_NONE || d->result != LNV_OK) return false;
        }
    }
    out->op = LNV_LNVD_FILL_PATH;
    if (out->path == 0u) out->path = lnv_svg_pen_end_(d, &p);
    if (out->path == 0u) return false;
    {
        const SvgPath *path = LNV_VEC_AT(&d->paths, SvgPath, out->path - 1u);
        const LnvPathVerb *verbs = (const LnvPathVerb *)d->verbs.data + path->verb;
        out->box = path->box;
        out->line = path->verbs == 2u && verbs[1] == LNV_PATH_LINE_TO;
        out->corners = path->verbs > 2u;
    }
    return true;
}

/* ==== What is drawn of a shape ================================================================ */

uint32_t lnv_svg_xf_keep_(SvgDoc *d, const SvgXf *xf)
{
    SvgXf *out;
    size_t i;
    for (i = 0u; i < 2u && i < d->xfs.count; ++i) {    /* the first is that of nothing; the last is that of the shape before */
        const size_t index = i == 0u ? 0u : d->xfs.count - 1u;
        if (memcmp(LNV_VEC_AT(&d->xfs, SvgXf, index), xf, sizeof(*xf)) == 0) return (uint32_t)index;
    }
    out = (SvgXf *)lnv_svg_add_(d, &d->xfs, 1u);
    if (out == NULL) return 0u;
    *out = *xf;
    return (uint32_t)d->xfs.count - 1u;
}

/* The lengths of the dashes at the end of SvgDoc::dashes; 0: a line without gaps. `offset`: where in them the line begins, in the range
 * that the data can have. */
static uint32_t sw_dashes_(SvgWalk *w, const SvgStyle *st, float *offset)
{
    SvgDoc *d = w->d;
    const size_t first = d->dashes.count;
    SvgSlice s = st->dashes;
    double sum = 0.0;
    double at = st->dash_offset;
    uint32_t n = 0u, i;
    if (s.len == 0u || !lnv_svg_work_(d, s.len)) return 0u;      /* it may be that of a <g> around many lines */
    for (;;) {
        double v;
        float *out;
        lnv_svg_commas_(d, &s);
        if (s.len == 0u) break;
        if (!lnv_svg_length_(d, &s, sw_across_(st), &v) || !(v >= 0.0) || !sw_fits_(v) || n == 64u) {
            lnv_svg_note_(d, w->el, LNV_SVG_LEFT_STYLE, st->dashes);
            sum = 0.0;
            break;
        }
        out = (float *)lnv_svg_add_(d, &d->dashes, 1u);
        if (out == NULL) return 0u;
        *out = (float)v;
        sum += (double)*out;
        ++n;
    }
    if ((n & 1u) != 0u && n > 32u && sum > 0.0) {
        lnv_svg_note_(d, w->el, LNV_SVG_LEFT_STYLE, st->dashes);
        sum = 0.0;
    }
    if (!(sum > 0.0)) {
        d->dashes.count = first;
        return 0u;
    }
    if ((n & 1u) != 0u) {
        float *out = (float *)lnv_svg_add_(d, &d->dashes, n);
        if (out == NULL) return 0u;
        for (i = 0u; i < n; ++i) out[i] = LNV_VEC_AT(&d->dashes, float, first)[i];
        n *= 2u;
        sum *= 2.0;
    }
    if (!sw_fits_(at)) {               /* the dashes come again and again: from the middle, half of them in either direction */
        at = fmod(at, sum);
        if (fabs(at) > sum / 2.0) at += at > 0.0 ? -sum : sum;
        if (!sw_fits_(at)) {           /* not a number, or dashes that are longer than any picture */
            lnv_svg_note_(d, w->el, LNV_SVG_LEFT_STYLE, st->dashes);
            at = 0.0;
        }
    }
    *offset = (float)at;
    return n;
}

static uint32_t sw_stroke_(SvgWalk *w, const SvgStyle *st)
{
    SvgDoc *d = w->d;
    SvgStroke s;
    SvgStroke *out;
    memset(&s, 0, sizeof(s));
    s.width = st->width;
    s.miter = st->miter;
    s.cap = st->cap;
    s.join = st->join;
    s.dash = (uint32_t)d->dashes.count;
    s.dashes = sw_dashes_(w, st, &s.offset);
    if (d->strokes.count != 0u) {
        const SvgStroke *last = LNV_VEC_AT(&d->strokes, SvgStroke, d->strokes.count - 1u);
        if (last->width == s.width && last->miter == s.miter && last->cap == s.cap && last->join == s.join && last->dashes == s.dashes && last->offset == s.offset) {
            const float *all = (const float *)d->dashes.data;
            if (s.dashes == 0u || memcmp(all + last->dash, all + s.dash, s.dashes * sizeof(float)) == 0) {
                d->dashes.count = s.dash;
                return (uint32_t)d->strokes.count - 1u;
            }
        }
    }
    out = (SvgStroke *)lnv_svg_add_(d, &d->strokes, 1u);
    if (out == NULL) return 0u;
    *out = s;
    return (uint32_t)d->strokes.count - 1u;
}

/* The paint of `op`, times `opacity`. False: there is nothing to see. */
static bool sw_paint_(SvgWalk *w, const SvgStyle *st, const SvgPaintStyle *paint, float opacity, const SvgShape *shape, SvgOp *op)
{
    SvgColor c = paint->color;
    if (paint->kind == SVG_PAINT_NONE || opacity <= 0.0f) return false;
    op->alpha = opacity;
    if (paint->kind == SVG_PAINT_SERVER) return lnv_svg_paint_server_(w, st, paint, shape, op);
    if (c.current) c = st->color;
    op->paint = c.current ? LNV_LNVD_PAINT_CURRENT : LNV_LNVD_PAINT_COLOR;
    memcpy(op->rgb, c.rgb, 3u);
    op->alpha *= c.alpha;
    return op->alpha > 0.0f;
}

static void sw_put_op_(SvgDoc *d, const SvgOp *op)
{
    SvgOp *out = (SvgOp *)lnv_svg_add_(d, &d->ops, 1u);
    if (out != NULL) *out = *op;
}

static SvgBox sw_wider_(SvgBox b, float by)
{
    b.x0 -= by;
    b.y0 -= by;
    b.x1 += by;
    b.y1 += by;
    return b;
}

static void sw_fill_(SvgWalk *w, const SvgStyle *st, SvgShape *s, const SvgOp *base)
{
    SvgDoc *d = w->d;
    SvgOp op = *base;
    if (s->line || !sw_paint_(w, st, &st->fill, st->fill_opacity, s, &op)) return;
    op.op = s->op;
    op.rule = st->fill_rule;
    memcpy(op.v, s->v, sizeof(op.v));
    op.box = lnv_svg_box_common_(lnv_svg_xf_box_(LNV_VEC_AT(&d->xfs, SvgXf, op.xf), s->box), d->world);
    if (s->op == LNV_LNVD_FILL_PATH) {
        op.path = lnv_svg_tidy_(d, w->el, s->path, op.rule, LNV_VEC_AT(&d->xfs, SvgXf, op.xf));
        if (op.path == 0u) return;
        --op.path;
    }
    sw_put_op_(d, &op);
}

static void sw_line_(SvgWalk *w, const SvgStyle *st, SvgShape *s, const SvgOp *base)
{
    SvgDoc *d = w->d;
    SvgOp op = *base;
    const float half = st->width / 2.0f;
    float reach = half;
    float alpha;
    if (!(st->width > 0.0f) || !(st->width <= LNV_LNVD_MAX_COORD) || !sw_paint_(w, st, &st->stroke, st->stroke_opacity, s, &op)) return;
    if (lnv_svg_outline_(d, s) == 0u) return;
    if (svg_has(w, SVG_A_VECTOR_EFFECT) && !lnv_svg_same_(d, w->p[SVG_A_VECTOR_EFFECT], "none")) lnv_svg_note_(d, w->el, LNV_SVG_LEFT_BLEND, w->p[SVG_A_VECTOR_EFFECT]);
    if (st->join == LNV_STROKE_JOIN_MITER && s->corners) reach = half * (s->op == LNV_LNVD_FILL_RECT ? lnv_minf(st->miter, 1.4143f) : st->miter);
    if (st->cap == LNV_STROKE_CAP_SQUARE) reach = lnv_maxf(reach, half * 1.4143f);
    op.path = s->path - 1u;
    op.stroke = sw_stroke_(w, st);
    op.op = d->result == LNV_OK && LNV_VEC_AT(&d->strokes, SvgStroke, op.stroke)->dashes != 0u ? LNV_LNVD_STROKE_DASHED : LNV_LNVD_STROKE_PATH;
    op.box = lnv_svg_box_common_(lnv_svg_xf_box_(LNV_VEC_AT(&d->xfs, SvgXf, op.xf), sw_wider_(s->box, reach)), d->world);
    alpha = op.alpha;
    /* A line that crosses itself, or is made of pieces, would show that where it is translucent: then it is drawn as a whole first. */
    if (alpha < 1.0f && !(s->line && op.op == LNV_LNVD_STROKE_PATH) && op.box.x0 <= op.box.x1 && svg_top(w)->max_layers != 0u) {
        SvgFrame *f = svg_top(w);
        SvgOp layer;
        memset(&layer, 0, sizeof(layer));
        layer.op = LNV_LNVD_LAYER;
        layer.alpha = alpha;
        layer.box = op.box;
        layer.path = (uint32_t)d->ops.count + 2u;
        sw_put_op_(d, &layer);
        op.alpha = 1.0f;
        sw_put_op_(d, &op);
        memset(&layer, 0, sizeof(layer));
        layer.op = LNV_LNVD_POP;
        sw_put_op_(d, &layer);
        f->layers = f->places = 1u;
        return;
    }
    sw_put_op_(d, &op);
}

static void sw_draw_shape_(SvgWalk *w, uint32_t tag, const SvgStyle *st, const SvgXf *xf)
{
    SvgDoc *d = w->d;
    SvgShape s;
    SvgOp base;
    if (st->hidden || !lnv_svg_shape_(w, st, tag, true, &s)) return;
    if (!lnv_svg_xf_fits_(xf)) {
        lnv_svg_note_(d, w->el, LNV_SVG_LEFT_BROKEN, lnv_svg_begin_(d, w->el));
        return;
    }
    if (st->marker.len != 0u && s.op == LNV_LNVD_FILL_PATH && tag != SVG_E_RECT) lnv_svg_note_(d, w->el, LNV_SVG_LEFT_MARKER, st->marker);
    memset(&base, 0, sizeof(base));
    base.xf = lnv_svg_xf_keep_(d, xf);
    if (d->result != LNV_OK) return;
    if (st->stroke_first) sw_line_(w, st, &s, &base);
    sw_fill_(w, st, &s, &base);
    if (!st->stroke_first) sw_line_(w, st, &s, &base);
}

/* ==== Views: <svg> and <symbol> =============================================================== */

/* `viewBox` and `preserveAspectRatio`: into a view of the size w, h. False: it says that there is nothing to see. */
static bool sw_view_(SvgWalk *w, SvgFrame *f, double wide, double high)
{
    const SvgDoc *d = w->d;
    double v[4], sx, sy, x = 0.0, y = 0.0;
    uint32_t align = 5u, i;
    bool slice = false;
    SvgSlice s = w->p[SVG_A_VIEW_BOX];
    SvgXf fit;
    f->style.view_w = (float)wide;
    f->style.view_h = (float)high;
    if (!svg_has(w, SVG_A_VIEW_BOX)) return true;
    for (i = 0u; i < 4u; ++i) {
        if (!lnv_svg_number_(d, &s, &v[i]) || !sw_fits_(v[i])) break;
        lnv_svg_commas_(d, &s);
    }
    if (i < 4u || s.len != 0u || v[2] < 0.0 || v[3] < 0.0) {
        lnv_svg_unread_(w, SVG_A_VIEW_BOX);
        return true;
    }
    if (!(v[2] > 0.0) || !(v[3] > 0.0)) return false;
    if (svg_has(w, SVG_A_PRESERVE_ASPECT)) {
        SvgSlice word = w->p[SVG_A_PRESERVE_ASPECT], rest = word;
        uint32_t n = 0u;
        while (n < word.len && d->text[word.at + n] != ' ') ++n;
        rest = lnv_svg_trim_(d, svg_slice(word.at + n, word.len - n));
        word.len = n;
        align = lnv_svg_word_(d, word, "none xminymin xmidymin xmaxymin xminymid xmidymid xmaxymid xminymax xmidymax xmaxymax ", SVG_NONE);
        slice = lnv_svg_same_(d, rest, "slice");
        if (align == SVG_NONE || (rest.len != 0u && !slice && !lnv_svg_same_(d, rest, "meet"))) {
            lnv_svg_unread_(w, SVG_A_PRESERVE_ASPECT);
            align = 5u;
            slice = false;
        }
    }
    sx = wide / v[2];
    sy = high / v[3];
    if (align != 0u) {
        --align;
        sx = sy = (sx < sy) != slice ? sx : sy;
        x = (wide - v[2] * sx) * 0.5 * (double)(align % 3u);
        y = (high - v[3] * sy) * 0.5 * (double)(align / 3u);
    }
    fit = lnv_svg_xf_make_(sx, 0.0, 0.0, sy, x - v[0] * sx, y - v[1] * sy);
    f->xf = lnv_svg_xf_mul_(&f->xf, &fit);
    f->style.view_w = (float)v[2];
    f->style.view_h = (float)v[3];
    return true;
}

/* How large the drawing is: RFC-0056 §3.3 (2). */
static bool sw_natural_size_(SvgWalk *w)
{
    SvgDoc *d = w->d;
    double size[2] = {0.0, 0.0}, v[4] = {0.0, 0.0, 0.0, 0.0};
    SvgSlice s = w->p[SVG_A_VIEW_BOX];
    uint32_t i;
    bool viewed = svg_has(w, SVG_A_VIEW_BOX);
    for (i = 0u; i < 4u && viewed; ++i) {
        viewed = lnv_svg_number_(d, &s, &v[i]);
        lnv_svg_commas_(d, &s);
    }
    viewed = viewed && v[2] > 0.0 && v[3] > 0.0;
    for (i = 0u; i < 2u; ++i) {
        const uint32_t id = i == 0u ? SVG_A_WIDTH : SVG_A_HEIGHT;
        if (svg_has(w, id) && memchr(d->text + w->p[id].at, '%', w->p[id].len) == NULL) size[i] = lnv_svg_len_(w, id, 0.0, -1.0);
        else size[i] = -1.0;
        if (size[i] == 0.0) goto wrong;
    }
    if (size[0] <= 0.0 && size[1] <= 0.0) {
        size[0] = viewed ? v[2] : 300.0;
        size[1] = viewed ? v[3] : 150.0;
    } else if (size[0] <= 0.0) {
        size[0] = viewed ? size[1] * v[2] / v[3] : 300.0;
    } else if (size[1] <= 0.0) {
        size[1] = viewed ? size[0] * v[3] / v[2] : 150.0;
    }
    d->width = (float)size[0];
    d->height = (float)size[1];
    d->world.x0 = d->width <= 500000.0f ? -0.25f * d->width : 0.0f;
    d->world.y0 = d->height <= 500000.0f ? -0.25f * d->height : 0.0f;
    d->world.x1 = d->width - d->world.x0;
    d->world.y1 = d->height - d->world.y0;
    if (d->width >= LNV_LNVD_MIN_SIZE && d->height >= LNV_LNVD_MIN_SIZE && d->width <= LNV_LNVD_MAX_COORD && d->height <= LNV_LNVD_MAX_COORD) return true;
wrong:
    return lnv_svg_fail_(d, LNV_ERR_LIMIT_EXCEEDED, "a picture is 0.001 to 1048576 wide and high", svg_el(d, 1u)->at);
}

/* ==== The walk ================================================================================ */

SvgFrame *lnv_svg_push_(SvgWalk *w)
{
    SvgFrame *f = (SvgFrame *)lnv_svg_add_(w->d, &w->frames, 1u);
    if (f == NULL) return NULL;
    if (w->frames.count > 1u) *f = f[-1];
    f->next = f->target = f->places = f->layers = 0u;
    f->groups = 0u;
    f->single = f->used = false;
    f->first = (uint32_t)w->d->ops.count;
    return f;
}

/* The element that a <use> means, and marks it. 0: it cannot be drawn. */
static uint32_t sw_used_(SvgWalk *w, uint32_t uses)
{
    SvgDoc *d = w->d;
    const uint32_t id = svg_has(w, SVG_A_HREF) ? SVG_A_HREF : SVG_A_XLINK_HREF;
    uint32_t target, up;
    if (!svg_has(w, id)) return 0u;
    target = lnv_svg_target_(d, w->el, w->p[id]);
    if (target == 0u) return 0u;
    for (up = w->el; up != 0u && up != target; up = svg_el(d, up)->parent) {}
    if (up != 0u || (svg_el(d, target)->flags & SVG_EL_ACTIVE) != 0u || uses == SVG_MAX_USE_DEPTH) {
        lnv_svg_note_(d, w->el, LNV_SVG_LEFT_BROKEN, w->p[id]);
        return 0u;
    }
    return target;
}

static void sw_enter_(SvgWalk *w, uint32_t el)
{
    SvgDoc *d = w->d;
    const uint32_t tag = svg_el(d, el)->tag;
    const SvgFrame *outer = svg_top(w);
    const bool used = outer->used, white = outer->white;
    const float use_w = outer->use_w, use_h = outer->use_h;
    const bool shape = tag == SVG_E_PATH || tag == SVG_E_RECT || tag == SVG_E_CIRCLE || tag == SVG_E_ELLIPSE || tag == SVG_E_LINE || tag == SVG_E_POLYGON || tag == SVG_E_POLYLINE;
    double view[4] = {0.0, 0.0, 0.0, 0.0};
    bool viewed = false;
    float opacity = 1.0f;
    uint32_t next = 0u;
    SvgFrame *f;
    if (!lnv_svg_step_(d, el)) return;
    if (!shape && tag != SVG_E_GROUP && tag != SVG_E_USE && tag != SVG_E_SVG && tag != SVG_E_SWITCH && tag != SVG_E_TEXT && tag != SVG_E_IMAGE &&
        !(tag == SVG_E_SYMBOL && used)) {
        return;
    }
    if (white && !shape && tag != SVG_E_USE && tag != SVG_E_TEXT) return;     /* CSS Masking 1 §5: what may be in a <clipPath> */
    lnv_svg_values_(w, el);
    if (svg_has(w, SVG_A_DISPLAY) && lnv_svg_same_(d, w->p[SVG_A_DISPLAY], "none")) return;
    if (el == 1u && !sw_natural_size_(w)) return;
    f = lnv_svg_push_(w);
    if (f == NULL) return;
    lnv_svg_style_read_(w, &f->style);
    sw_read_share_(w, SVG_A_OPACITY, &opacity);
    if (white) opacity = 1.0f;
    f->own = lnv_svg_element_xf_(w, SVG_A_TRANSFORM, &f->xf);
    f->xf = f->own;
    if (!lnv_svg_xf_fits_(&f->xf)) lnv_svg_note_(d, el, LNV_SVG_LEFT_BROKEN, lnv_svg_begin_(d, el));
    if (opacity <= 0.0f || !lnv_svg_xf_fits_(&f->xf) || f->xf.m[0] * f->xf.m[3] == f->xf.m[1] * f->xf.m[2]) goto unseen;
    if (tag == SVG_E_TEXT || tag == SVG_E_IMAGE) {
        const bool full = tag == SVG_E_TEXT ? (svg_el(d, el)->flags & SVG_EL_FULL) != 0u : true;
        if (full && !f->style.hidden) lnv_svg_note_(d, el, tag == SVG_E_TEXT ? LNV_SVG_LEFT_TEXT : LNV_SVG_LEFT_IMAGE, lnv_svg_begin_(d, el));
        goto unseen;
    }
    if (svg_has(w, SVG_A_FILTER) && !lnv_svg_same_(d, w->p[SVG_A_FILTER], "none")) lnv_svg_note_(d, el, LNV_SVG_LEFT_FILTER, w->p[SVG_A_FILTER]);
    if (svg_has(w, SVG_A_MIX_BLEND_MODE) && !lnv_svg_same_(d, w->p[SVG_A_MIX_BLEND_MODE], "normal")) lnv_svg_note_(d, el, LNV_SVG_LEFT_BLEND, w->p[SVG_A_MIX_BLEND_MODE]);

    if (tag == SVG_E_USE) {
        const SvgXf by = lnv_svg_xf_make_(1.0, 0.0, 0.0, 1.0, lnv_svg_len_(w, SVG_A_X, (double)f->style.view_w, 0.0), lnv_svg_len_(w, SVG_A_Y, (double)f->style.view_h, 0.0));
        next = sw_used_(w, f->uses);
        if (next == 0u) goto unseen;
        f->xf = lnv_svg_xf_mul_(&f->xf, &by);
        f->single = f->used = true;
        f->uses++;
        f->use_w = (float)lnv_svg_len_(w, SVG_A_WIDTH, (double)f->style.view_w, -1.0);
        f->use_h = (float)lnv_svg_len_(w, SVG_A_HEIGHT, (double)f->style.view_h, -1.0);
    } else if (tag == SVG_E_SVG || tag == SVG_E_SYMBOL) {
        const double vw = (double)f->style.view_w, vh = (double)f->style.view_h;
        uint8_t open = 1u;
        viewed = true;
        if (el == 1u) {
            view[2] = (double)d->width;
            view[3] = (double)d->height;
        } else {
            SvgXf by;
            view[0] = lnv_svg_len_(w, SVG_A_X, vw, 0.0);
            view[1] = lnv_svg_len_(w, SVG_A_Y, vh, 0.0);
            view[2] = used && use_w >= 0.0f ? (double)use_w : lnv_svg_len_(w, SVG_A_WIDTH, vw, vw);
            view[3] = used && use_h >= 0.0f ? (double)use_h : lnv_svg_len_(w, SVG_A_HEIGHT, vh, vh);
            if (!(view[2] > 0.0) || !(view[3] > 0.0) || !sw_fits_(view[0]) || !sw_fits_(view[1]) || !sw_fits_(view[2]) || !sw_fits_(view[3])) goto unseen;
            by = lnv_svg_xf_make_(1.0, 0.0, 0.0, 1.0, view[0], view[1]);
            f->xf = lnv_svg_xf_mul_(&f->xf, &by);
            sw_read_word_(w, SVG_A_OVERFLOW, "visible hidden scroll auto clip ", &open);
            viewed = open != 0u && open != 3u;
        }
        if (!sw_view_(w, f, view[2], view[3])) goto unseen;
        next = svg_el(d, el)->child;
    } else if (!shape) {
        next = svg_el(d, el)->child;
        if (tag == SVG_E_SWITCH) {
            while (next != 0u && (svg_el(d, next)->flags & SVG_EL_CONDITION) != 0u) next = svg_el(d, next)->next;
            f->single = true;
        }
    }
    if (white) {
        f->style.fill.kind = SVG_PAINT_COLOR;
        memset(&f->style.fill.color, 0xFF, 3u);
        f->style.fill.color.current = false;
        f->style.fill.color.alpha = f->style.fill_opacity = 1.0f;
        f->style.fill_rule = f->style.clip_rule;
        f->style.stroke.kind = SVG_PAINT_NONE;
    }
    if (!lnv_svg_open_groups_(w, f, viewed ? view : NULL, opacity)) goto unseen;
    f = svg_top(w);
    if (shape) {
        const SvgStyle style = f->style;
        const SvgXf xf = f->xf;
        sw_draw_shape_(w, tag, &style, &xf);
        return;
    }
    if (tag == SVG_E_USE) {
        f->target = next;
        svg_el(d, next)->flags |= SVG_EL_ACTIVE;
    }
    f->next = next;
    return;
unseen:
    d->ops.count = f->first;
    w->frames.count--;
}

void lnv_svg_draw_(SvgDoc *d)
{
    const SvgXf none = lnv_svg_xf_make_(1.0, 0.0, 0.0, 1.0, 0.0, 0.0);
    SvgXf *first = (SvgXf *)lnv_svg_add_(d, &d->xfs, 1u);
    SvgWalk w;
    SvgFrame *f;
    if (first == NULL) return;
    *first = none;
    w.d = d;
    w.el = 0u;
    lnv_vec_init(&w.frames, d->alloc, sizeof(SvgFrame), LNV_ALIGNOF(SvgFrame));
    f = lnv_svg_push_(&w);
    if (f != NULL) {
        sw_first_style_(&f->style);
        f->xf = f->own = none;
        f->use_w = f->use_h = -1.0f;
        f->next = 1u;
        f->single = true;
        f->max_places = LNV_LNVD_MAX_DEPTH - 1u;       /* one for the transform of a shape */
        f->max_layers = LNV_LNVD_MAX_LAYERS;
    }
    while (d->result == LNV_OK && w.frames.count != 0u) {
        f = svg_top(&w);
        if (f->next == 0u) {
            lnv_svg_leave_(&w);
        } else {
            const uint32_t el = f->next;
            f->next = f->single ? 0u : svg_el(d, el)->next;
            sw_enter_(&w, el);
        }
    }
    lnv_vec_destroy(&w.frames);
}
