/*
 * Lunivect UI - GlassView: liquid glass, one piece or a group of them that flow together (T6-FX-10, RFC-0054 §3).
 * SPDX-License-Identifier: MIT
 *
 * A group draws the glass of all GlassViews in it when it is its own turn, below everything that is in it: pieces of one call of
 * lnv_canvas_draw_glass do not see each other. A piece that the group cannot draw where it is seen, because it is turned, faded, cut off
 * or on a tilted card, draws itself, and so does one that a MirrorView shows without its group. Both sides ask lnv_wglass_in_place_, so
 * that no piece is drawn twice or not at all.
 *
 * While it is leaving, a view of a derived class is drawn after its state has gone: nothing here may count on having one.
 */
#include "widget_common.h"
#include "../ui_late.h"

#include "lunivect/core/color_ops.h"
#include "lunivect/render2d_effects.h"

#include <math.h>
#include <string.h>

#define LNV_WGLASS_PI 3.14159265f
#define LNV_WGLASS_RATE 12.0f              /* of the way that is left the light goes this many times in a second */

typedef struct LnvUiGlassViewState_ {
    LnvUi *ui;
    LnvNode node;
    LnvUiLate_ late;
    LnvCanvasGlass own;                    /* lnv_glass_view_set_glass */
    bool has_own;
    bool drawn;                            /* in lnv_wglass_group_draw_ */
    float turn, to;                        /* of the light, radians */
    int64_t since_ns;                      /* 0: it stands still */
} LnvUiGlassViewState_;

/* What pieces have in common that can be one. */
typedef struct LnvWglassLook_ {
    const LnvCanvasGlass *own;
    LnvValue filters;                      /* `backdropFilter`; of no type: those of the theme */
    LnvColor8 tint, text;
    bool clear;
} LnvWglassLook_;

typedef struct LnvWglassWalk_ {
    LnvUi *ui;
    LnvWglassLook_ look;
    LnvGlassShape shapes[LNV_CANVAS_MAX_GLASS_SHAPES];
    uint32_t count;
} LnvWglassWalk_;

static bool lnv_wglass_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId id, LnvValue *out)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, id);
    if (pe == NULL || !lnv_uiprop_is_applicable_(ui, n, pe)) return false;
    (void)lnv_uiprop_eval_(ui, n, pe, out);
    return true;
}

static bool lnv_wglass_bool_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId id)
{
    LnvValue v;
    return lnv_wglass_prop_(ui, n, id, &v) && v.type == LNV_VALUE_BOOL && v.u.b;
}

static LnvCornerRadii lnv_wglass_radii_(const LnvUi *ui, const LnvUiNode_ *n)
{
    LnvValue v;
    return lnv_wglass_prop_(ui, n, LNV_PROP_CORNER_RADIUS, &v) && v.type == LNV_VALUE_CORNER_RADII ? v.u.radii : lnv_corner_radii(0.0f);
}

static bool lnv_wglass_token_(const LnvUi *ui, const LnvUiNode_ *n, const char *name, LnvValueType type, LnvValue *out)
{
    const LnvTheme *th = lnv_uistyle_effective_theme_ext_(ui, n);
    if (th == NULL || lnv_theme_token(th, name, out) != LNV_OK) return false;
    if (out->type == LNV_VALUE_COLOR_WIDE) *out = lnv_value_color(out->u.wide.nearest);
    return out->type == type;
}

/* No glass: an opaque ground instead of it. */
static bool lnv_wglass_opaque_(const LnvUi *ui, const LnvUiNode_ *n)
{
    LnvValue v;
    return ui->reduced_transparency || !lnv_r2d_has_filters_() ||
           (lnv_wglass_token_(ui, n, "theme.highContrast", LNV_VALUE_BOOL, &v) && v.u.b);
}

/* ---- Pieces and groups ---------------------------------------------------------------------- */

/* Whether `n`, a piece of glass (`self`) or something between it and its group, leaves the glass where its rectangle is, whole and in
 * full strength. `out` leads from there to the parent, and `box` is the rectangle. */
static bool lnv_wglass_in_place_(const LnvUi *ui, const LnvUiNode_ *n, bool self, LnvMat3 *out, LnvRect *box)
{
    const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    LnvValue v;
    float shown = 1.0f;
    if ((n->flags & (LNV_UI_NODE_FLAG_ROOT | LNV_UI_NODE_FLAG_POPUP_ROOT | LNV_UI_NODE_FLAG_VIEWPORT_ROOT)) != 0u ||
        (n->layout_cache.flags & LNV_UI_HOT_FLAG_FILTER) != 0u || (n->states & LNV_STATE_DRAGGED) != 0u ||
        (ui->motion != NULL && ui->motion->draw_override_node.id == n->self_handle.id)) {   /* leaving, or flying somewhere */
        return false;
    }
    if (self) {
        if ((n->layout.motion_flags & LNV_UI_MOT_HIDDEN_BY_FLY) != 0u) return false;
    } else if ((n->layout.motion_flags & (LNV_UI_MOT_ACTIVE | LNV_UI_MOT_HIDDEN_BY_FLY)) != 0u ||
               (n->layout_cache.flags & LNV_UI_HOT_FLAG_CLIP) != 0u || cls == NULL || cls->project != NULL ||
               (cls->hooks != NULL && (cls->hooks->clips_children || cls->hooks->child_area != NULL))) {
        return false;
    }
    if (lnv_wglass_prop_(ui, n, LNV_PROP_OPACITY, &v) && v.type == LNV_VALUE_FLOAT && !(v.u.f >= 1.0f)) return false;
    *box = lnv_uimotion_drawn_rect_(ui, n, &shown);
    if (!(shown >= 1.0f)) return false;
    (void)lnv_uidraw_node_xform_at_(ui, n, *box, out);
    return out->m[1] == 0.0f && out->m[3] == 0.0f && out->m[0] > 0.0f && out->m[4] > 0.0f;
}

/* NULL: it draws itself. */
static const LnvUiNode_ *lnv_wglass_group_of_(const LnvUi *ui, const LnvUiNode_ *n)
{
    uint32_t guard = 0u;
    bool self = true;
    if (lnv_ui_builtin_state_(ui, n, LNV_WIDGET_GLASS_VIEW) == NULL) return NULL;   /* lnv_wglass_collect_ needs one */
    while (n != NULL && guard++ <= LNV_UI_MAX_DEPTH) {
        LnvMat3 xf;
        LnvRect box;
        if (!self && lnv_ui_kind_(ui, n) == LNV_WIDGET_GLASS_VIEW) return lnv_wglass_bool_(ui, n, LNV_PROP_GLASS_GROUP) ? n : NULL;
        if (n->self_handle.id == ui->mirror_shows.id || !lnv_wglass_in_place_(ui, n, self, &xf, &box)) return NULL;
        self = false;
        n = n->parent.id != 0u ? lnv_ui_get_node_(ui, n->parent) : NULL;
    }
    return NULL;
}

/* True: `background` is a colour, or there is none, and it is in the glass. */
static bool lnv_wglass_look_(const LnvUi *ui, const LnvUiNode_ *n, LnvWglassLook_ *look)
{
    const LnvUiGlassViewState_ *st = (const LnvUiGlassViewState_ *)lnv_ui_builtin_state_(ui, n, LNV_WIDGET_GLASS_VIEW);
    const LnvColor8 white = lnv_color8(255u, 255u, 255u, 255u), black = lnv_color8(0u, 0u, 0u, 255u);
    LnvPaint paint;
    LnvValue v;
    memset(look, 0, sizeof(*look));
    look->own = st != NULL && st->has_own ? &st->own : NULL;
    look->text = n->inherit_cache.foreground;
    look->clear = lnv_wglass_prop_(ui, n, LNV_PROP_GLASS_STYLE, &v) && v.type == LNV_VALUE_ENUM && v.u.bits == LNV_PROP_GLASS_STYLE_CLEAR;
    if ((n->layout_cache.flags & LNV_UI_HOT_FLAG_BACKDROP) != 0u && lnv_wglass_prop_(ui, n, LNV_PROP_BACKDROP_FILTER, &v) &&
        v.type == LNV_VALUE_FILTERS && v.u.filters.count > 0u) {
        look->filters = v;
    }
    if (lnv_wglass_prop_(ui, n, LNV_PROP_BACKGROUND, &v) && lnv_uidraw_value_to_paint_(&v, &paint)) {
        if ((paint.kind & ~LNV_PAINT_WIDE) != LNV_PAINT_SOLID) return false;
        look->tint = paint.color;
    } else if (lnv_wglass_token_(ui, n, look->clear ? "color.glass.clear" : "color.glass.regular", LNV_VALUE_COLOR, &v)) {
        look->tint = v.u.color;
    } else {
        look->tint = lnv_color_contrast_ratio(look->text, black) > lnv_color_contrast_ratio(look->text, white) ? lnv_color8(20u, 20u, 24u, 0u) : white;
        look->tint.a = look->clear ? 28u : 84u;
    }
    return true;
}

static bool lnv_wglass_alike_(const LnvWglassLook_ *a, const LnvWglassLook_ *b)
{
    return memcmp(&a->tint, &b->tint, sizeof(a->tint)) == 0 && memcmp(&a->text, &b->text, sizeof(a->text)) == 0 && a->clear == b->clear &&
           a->filters.type == b->filters.type && (a->filters.type != LNV_VALUE_FILTERS || lnv_uifx_equals_(&a->filters, &b->filters)) &&
           (a->own == b->own || (a->own != NULL && b->own != NULL && memcmp(a->own, b->own, sizeof(*a->own)) == 0));
}

/* The state that counts for what a piece has not said itself: that of the group around it, also if it is drawn alone. */
static const LnvUiGlassViewState_ *lnv_wglass_leader_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiNode_ *at = n;
    uint32_t guard = 0u;
    while (at != NULL && guard++ <= LNV_UI_MAX_DEPTH) {
        if (at != n && lnv_ui_kind_(ui, at) == LNV_WIDGET_GLASS_VIEW) {
            if (lnv_wglass_bool_(ui, at, LNV_PROP_GLASS_GROUP)) n = at;
            break;
        }
        at = at->parent.id != 0u ? lnv_ui_get_node_(ui, at->parent) : NULL;
    }
    return (const LnvUiGlassViewState_ *)lnv_ui_builtin_state_(ui, n, LNV_WIDGET_GLASS_VIEW);
}

/* ---- Drawing -------------------------------------------------------------------------------- */

/* `n`: the piece that is drawn alone, or the group. */
static void lnv_wglass_draw_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *n, const LnvWglassLook_ *look, const LnvGlassShape *shapes,
                             uint32_t count)
{
    const LnvUiGlassViewState_ *st = lnv_wglass_leader_(ui, n);
    LnvFilterOp ops[LNV_CANVAS_MAX_LAYER_FILTERS];
    LnvCanvasGlass g = look->own != NULL ? *look->own : (st != NULL && st->has_own ? st->own : lnv_canvas_glass_default());
    float bevel = g.bevel;
    LnvValue v;
    uint32_t i;

    g.shapes = shapes;
    g.shape_count = count;
    g.merge = lnv_wglass_prop_(ui, n, LNV_PROP_GLASS_MERGE, &v) && v.type == LNV_VALUE_FLOAT && v.u.f > 0.0f ? v.u.f : 0.0f;
    g.tint = look->tint;
    /* A small piece is thinner, or all of it would be rim. */
    for (i = 0u; i < count; ++i) {
        const LnvCornerRadii *r = &shapes[i].radii;
        const float round = fminf(fminf(r->top_left, r->top_right), fminf(r->bottom_right, r->bottom_left));
        bevel = fminf(bevel, 0.25f * fminf(shapes[i].rect.w, shapes[i].rect.h));
        bevel = fminf(bevel, fmaxf(round, 1.0f));
    }
    if (g.bevel > 0.0f) g.depth *= bevel / g.bevel;
    g.bevel = bevel;
    if (st != NULL && st->turn != 0.0f) {
        const float s = sinf(st->turn), c = cosf(st->turn);
        g.light = lnv_vec2(g.light.x * c - g.light.y * s, g.light.x * s + g.light.y * c);
    }
    if (look->filters.type == LNV_VALUE_FILTERS && lnv_uifx_textures_there_(ui, &look->filters)) {
        g.filters = look->filters.u.filters.items;
        g.filter_count = look->filters.u.filters.count;
    } else {
        const float ratio = look->clear ? 3.0f : 4.5f;
        LnvColor8 ground = look->tint;
        ground.a = 255u;
        if (lnv_color_contrast_ratio(look->text, ground) < ratio) {
            const LnvColor8 white = lnv_color8(255u, 255u, 255u, 255u), black = lnv_color8(0u, 0u, 0u, 255u);
            ground = lnv_color_contrast_ratio(look->text, black) > lnv_color_contrast_ratio(look->text, white) ? black : white;
        }
        g.filter_count = 0u;
        if (lnv_wglass_token_(ui, n, "material.glass", LNV_VALUE_FILTERS, &v)) {
            for (i = 0u; i < v.u.filters.count && i + 1u < LNV_CANVAS_MAX_LAYER_FILTERS; ++i) ops[g.filter_count++] = v.u.filters.items[i];
        } else {
            ops[g.filter_count++] = lnv_filter_blur(look->clear ? 2.0f : 6.0f);
            ops[g.filter_count++] = lnv_filter_saturate(1.3f);
        }
        ops[g.filter_count++] = lnv_effect_legible(look->text, ground, ratio);
        g.filters = ops;
    }
    lnv_canvas_draw_glass(canvas, &g);
}

/* The next pieces that are alike, as many as one call takes. A piece that has another `background` than a colour still draws that itself. */
static void lnv_wglass_collect_(LnvWglassWalk_ *w, const LnvUiNode_ *parent, LnvMat3 to_group, uint32_t depth)
{
    LnvUi *ui = w->ui;
    LnvNode ch = parent->first_child;
    if (depth > LNV_UI_MAX_DEPTH) return;
    while (ch.id != 0u && w->count < LNV_CANVAS_MAX_GLASS_SHAPES) {
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, ch);
        const bool piece = lnv_ui_kind_(ui, n) == LNV_WIDGET_GLASS_VIEW;
        LnvMat3 xf;
        LnvRect box;
        if (n == NULL) return;
        ch = n->next_sibling;
        if (!n->layout.has_arranged || n->layout_cache.visibility != 0u || (n->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u ||
            (piece && lnv_wglass_bool_(ui, n, LNV_PROP_GLASS_GROUP)) || !lnv_wglass_in_place_(ui, n, piece, &xf, &box)) {
            continue;
        }
        xf = lnv_mat3_mul(to_group, xf);
        if (!piece) {
            lnv_wglass_collect_(w, n, xf, depth + 1u);
        } else {
            LnvUiGlassViewState_ *st = (LnvUiGlassViewState_ *)lnv_ui_builtin_state_(ui, n, LNV_WIDGET_GLASS_VIEW);
            LnvWglassLook_ look;
            if (st == NULL) continue;
            if (st->drawn || !(box.w > 0.0f && box.h > 0.0f)) continue;
            (void)lnv_wglass_look_(ui, n, &look);
            if (w->count == 0u) w->look = look;
            else if (!lnv_wglass_alike_(&look, &w->look)) continue;
            {
                LnvGlassShape *s = &w->shapes[w->count++];
                const float k = fminf(xf.m[0], xf.m[4]);
                s->rect = lnv_rect(xf.m[6], xf.m[7], box.w * xf.m[0], box.h * xf.m[4]);
                s->radii = lnv_wglass_radii_(ui, n);
                s->radii.top_left *= k;
                s->radii.top_right *= k;
                s->radii.bottom_right *= k;
                s->radii.bottom_left *= k;
                st->drawn = true;
            }
        }
    }
}

static void lnv_wglass_forget_(LnvUi *ui, const LnvUiNode_ *parent, uint32_t depth)
{
    LnvNode ch = parent->first_child;
    if (depth > LNV_UI_MAX_DEPTH) return;
    while (ch.id != 0u) {
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, ch);
        LnvUiGlassViewState_ *st = (LnvUiGlassViewState_ *)lnv_ui_builtin_state_(ui, n, LNV_WIDGET_GLASS_VIEW);
        if (n == NULL) return;
        if (st != NULL) st->drawn = false;
        else lnv_wglass_forget_(ui, n, depth + 1u);
        ch = n->next_sibling;
    }
}

/* LnvUiClassEntry_::ground */
static bool lnv_wglass_ground_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *n, LnvRect box)
{
    LnvUiGlassViewState_ *st = (LnvUiGlassViewState_ *)lnv_ui_builtin_state_(ui, n, LNV_WIDGET_GLASS_VIEW);
    LnvWglassLook_ look;
    LnvGlassShape shape;
    bool tinted;
    if (st != NULL && st->turn != 0.0f && ui->less_motion) lnv_ui_late_(ui, &st->late);   /* since now */
    if (lnv_wglass_bool_(ui, n, LNV_PROP_GLASS_GROUP)) {
        LnvWglassWalk_ w;
        if (lnv_wglass_opaque_(ui, n)) return false;
        lnv_wglass_forget_(ui, n, 0u);
        w.ui = ui;
        do {
            w.count = 0u;
            lnv_wglass_collect_(&w, n, lnv_mat3_identity(), 0u);
            if (w.count > 0u) lnv_wglass_draw_(ui, canvas, n, &w.look, w.shapes, w.count);
        } while (w.count > 0u);
        return false;
    }
    tinted = lnv_wglass_look_(ui, n, &look);
    shape.rect = box;
    shape.radii = lnv_wglass_radii_(ui, n);
    if (!(box.w > 0.0f && box.h > 0.0f)) return true;
    if (lnv_wglass_opaque_(ui, n)) {
        LnvStroke line;
        LnvValue v;
        lnv_uifx_opaque_ground_(ui, canvas, n, box, shape.radii);
        memset(&line, 0, sizeof(line));
        line.width = 1.0f;
        line.align = LNV_STROKE_INSIDE;
        if (tinted) {
            const LnvPaint p = lnv_paint_solid(look.tint);
            lnv_canvas_fill_rounded_rect(canvas, box, shape.radii, &p);
        }
        if (lnv_wglass_token_(ui, n, "color.border", LNV_VALUE_COLOR, &v)) {
            const LnvPaint p = lnv_paint_solid(v.u.color);
            lnv_canvas_stroke_rounded_rect(canvas, box, shape.radii, &line, &p);
        }
    } else if (lnv_wglass_group_of_(ui, n) == NULL) {
        lnv_wglass_draw_(ui, canvas, n, &look, &shape, 1u);
    }
    return tinted;
}

/* ---- The light ------------------------------------------------------------------------------ */

static void lnv_wglass_late_(void *user)
{
    LnvUiGlassViewState_ *st = (LnvUiGlassViewState_ *)user;
    LnvUi *ui = st->ui;
    const int64_t now = ui->frame.time_ns;
    float left;
    if (st->since_ns == 0 || now <= st->since_ns) st->since_ns = now - 8LL * LNV_NS_PER_MS;
    left = remainderf(st->to - st->turn, 2.0f * LNV_WGLASS_PI);
    if (ui->less_motion || fabsf(left) < 0.01f) {
        st->turn = ui->less_motion ? 0.0f : st->to;
        st->since_ns = 0;
    } else {
        st->turn = remainderf(st->turn + left * (1.0f - expf(-LNV_WGLASS_RATE * (float)((double)(now - st->since_ns) * 1e-9))), 2.0f * LNV_WGLASS_PI);
        st->since_ns = now;
        lnv_ui_late_(ui, &st->late);
    }
    lnv_ui_mark_node_dirty_handle_(ui, st->node, LNV_UI_DIRTY_RENDER);
}

static void lnv_wglass_turn_(LnvUiGlassViewState_ *st, float to)
{
    if (st->to == to) return;
    st->to = to;
    lnv_ui_late_(st->ui, &st->late);
}

static bool lnv_wglass_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUiGlassViewState_ *st = (LnvUiGlassViewState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (n == NULL) return false;
    if (event->type == LNV_UI_EVENT_POINTER_LEAVE) {
        lnv_wglass_turn_(st, 0.0f);
    } else if ((event->type == LNV_UI_EVENT_POINTER_MOVE || event->type == LNV_UI_EVENT_POINTER_ENTER) && event->input != NULL &&
               event->input->u.pointer.pointer_type != LNV_POINTER_TOUCH && !self->ui->less_motion &&
               lnv_wglass_bool_(self->ui, n, LNV_PROP_GLASS_POINTER_LIGHT)) {
        const LnvVec2 at = lnv_uiev_vp_to_local_(self->ui, n, lnv_vec2(event->input->u.pointer.x, event->input->u.pointer.y));
        const LnvVec2 light = st->has_own ? st->own.light : lnv_canvas_glass_default().light;
        const float x = at.x - 0.5f * n->layout.bounds.w, y = at.y - 0.5f * n->layout.bounds.h;
        if ((light.x != 0.0f || light.y != 0.0f) && isfinite(x) && isfinite(y) && x * x + y * y > 4.0f) {
            lnv_wglass_turn_(st, remainderf(atan2f(y, x) - atan2f(light.y, light.x), 2.0f * LNV_WGLASS_PI));
        }
    }
    return false;
}

/* ---- Widget callbacks ----------------------------------------------------------------------- */

static LnvResult lnv_wglass_init_(const LnvWidgetSelf *self)
{
    LnvUiGlassViewState_ *st = (LnvUiGlassViewState_ *)self->state;
    st->ui = self->ui;
    st->node = self->node;
    st->late.run = lnv_wglass_late_;
    st->late.user = st;
    return LNV_OK;
}

static void lnv_wglass_fini_(const LnvWidgetSelf *self)
{
    lnv_ui_late_forget_(self->ui, &((LnvUiGlassViewState_ *)self->state)->late);
}

static void lnv_wglass_arrange_(const LnvWidgetSelf *self, LnvRect content_rect)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    lnv_stack_arrange_(self, content_rect);
    /* It has been somewhere else, and the pointer did not leave it there. */
    if (n != NULL && (n->states & LNV_STATE_HOVER) == 0u) lnv_wglass_turn_((LnvUiGlassViewState_ *)self->state, 0.0f);
}

static void lnv_wglass_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (prop == LNV_PROP_GLASS_POINTER_LIGHT && n != NULL && !lnv_wglass_bool_(self->ui, n, prop)) {
        lnv_wglass_turn_((LnvUiGlassViewState_ *)self->state, 0.0f);
    }
}

/* Between the pieces of a group there is nothing. */
static bool lnv_wglass_hit_test_(const LnvWidgetSelf *self, LnvVec2 at)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    return n != NULL && at.x >= 0.0f && at.y >= 0.0f && at.x < n->layout.bounds.w && at.y < n->layout.bounds.h &&
           !lnv_wglass_bool_(self->ui, n, LNV_PROP_GLASS_GROUP);
}

static const LnvWidgetCallbacks lnv_cb_glass_view_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks),
    lnv_wglass_init_, lnv_wglass_fini_, lnv_stack_measure_, lnv_wglass_arrange_, NULL,
    lnv_wglass_event_, NULL, lnv_wglass_prop_changed_, lnv_wglass_hit_test_,
    NULL, NULL, NULL, NULL, NULL,
    NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
    NULL,
};

LnvResult lnv_ui_register_widget_glass_view(LnvUi *ui)
{
    LnvResult r;
    if (ui == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_glass_view_, &lnv_cb_glass_view_,
                                          sizeof(LnvUiGlassViewState_), LNV_ALIGNOF(LnvUiGlassViewState_));
    if (r == LNV_OK) {
        lnv_uireg_set_hooks_(ui, LNV_WIDGET_GLASS_VIEW, &lnv_hooks_leave_);
        lnv_uireg_set_ground_(ui, LNV_WIDGET_GLASS_VIEW, lnv_wglass_ground_);
        lnv_uireg_set_touch_part_(ui, LNV_WIDGET_GLASS_VIEW, lnv_uitouch_no_part_);   /* `event` is for the mouse over it */
    }
    return r;
}

LnvResult lnv_glass_view_set_glass(LnvUi *ui, LnvNode node, const LnvCanvasGlass *glass)
{
    static const char fn[] = "lnv_glass_view_set_glass";
    LnvUiGlassViewState_ *st;
    LnvUiNode_ *n;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, fn);
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    st = (LnvUiGlassViewState_ *)lnv_ui_builtin_state_(ui, n, LNV_WIDGET_GLASS_VIEW);
    if (st == NULL) return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: the node is not a GlassView", fn);
    if (glass == NULL) {
        st->has_own = false;
    } else {
        LnvCanvasGlass g;
        if (!LNV_DESC_HAS(glass, LnvCanvasGlass, opacity)) return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: size %u too small", fn, (unsigned)glass->size);
        memset(&g, 0, sizeof(g));
        g = *glass;
        g.size = (uint32_t)sizeof(g);
        g.shapes = NULL;
        g.shape_count = 0u;
        g.filters = NULL;
        g.filter_count = 0u;
        if (!isfinite(g.bevel) || g.bevel < 0.0f || !isfinite(g.depth) || g.depth < 0.0f || !(g.refraction >= 1.0f && g.refraction <= 3.0f) ||
            !(g.dispersion >= 0.0f && g.dispersion <= 1.0f) || !(g.opacity >= 0.0f && g.opacity <= 1.0f) || !isfinite(g.light.x) ||
            !isfinite(g.light.y) || !isfinite(g.shadow_sigma) || g.shadow_sigma < 0.0f || !isfinite(g.shadow_offset.x) || !isfinite(g.shadow_offset.y)) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: numbers out of range", fn);
        }
        st->own = g;
        st->has_own = true;
    }
    lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_RENDER);
    return LNV_OK;
}
