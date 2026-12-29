/*
 * Lunivect UI - MirrorView: shows another control once more, as it looks now: reflections, thumbnails (T6-FX-04b, RFC-0053 §4).
 * SPDX-License-Identifier: MIT
 *
 * There is no picture of the other control: it is drawn a second time, so it is as sharp as the first one at any size.
 */
#include "widget_common.h"
#include "../ui_late.h"

#include <math.h>
#include <string.h>

typedef struct LnvUiMirrorViewState_ {
    LnvUi *ui;
    LnvNode node;
    LnvUiLate_ late;
    LnvNode source;
    LnvVec2 seen;                       /* the size of the source in the last measure */
    bool drawing;                       /* it is in its own source */
    bool met;                           /* in lnv_wmir_loop_ */
    struct LnvUiMirrorViewState_ *todo; /* there as well */
    struct LnvUiMirrorViewState_ *next; /* LnvUi::mirrors */
} LnvUiMirrorViewState_;

/* Pictures in pictures: of a view that is in what another one shows, and no further. Every level multiplies what has to be drawn. */
#define LNV_WMIR_MAX_DEPTH 2u

/* NULL: there is nothing to see. */
static const LnvUiNode_ *lnv_wmir_source_(const LnvUi *ui, const LnvUiMirrorViewState_ *st)
{
    const LnvUiNode_ *src = st->source.id != 0u ? lnv_ui_get_node_(ui, st->source) : NULL, *cur = src;
    uint32_t guard = 0u;
    if (src == NULL || !src->layout.has_arranged || lnv_ui_node_viewport_(ui, st->source) != lnv_ui_node_viewport_(ui, st->node)) return NULL;
    while (cur != NULL && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        if (cur->layout_cache.visibility != 0u || (cur->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u) return NULL;
        if ((cur->flags & (LNV_UI_NODE_FLAG_ROOT | LNV_UI_NODE_FLAG_POPUP_ROOT | LNV_UI_NODE_FLAG_VIEWPORT_ROOT)) != 0u) return src;
        if (cur->parent.id == 0u) return NULL;   /* taken out of the UI */
        cur = lnv_ui_get_node_(ui, cur->parent);
    }
    return NULL;
}

static bool lnv_wmir_asks_(const LnvUiNode_ *n)
{
    return n != NULL && (n->layout_cache.width.unit == LNV_UNIT_AUTO || n->layout_cache.height.unit == LNV_UNIT_AUTO);
}

/* Whether the size of what it shows depends on its own: it is in there, or a view is that shows something that it is in, and so on.
 * Then there is no size that fits, and it would grow with every frame. */
static bool lnv_wmir_loop_(LnvUi *ui, LnvUiMirrorViewState_ *me)
{
    LnvUiMirrorViewState_ *todo = me, *k;
    for (k = ui->mirrors; k != NULL; k = k->next) k->met = false;
    me->todo = NULL;
    while (todo != NULL) {
        const LnvNode shown = todo->source;
        todo = todo->todo;
        for (k = ui->mirrors; k != NULL; k = k->next) {
            if (k->met || !lnv_wmir_asks_(lnv_ui_get_node_(ui, k->node)) || !lnv_uiev_is_ancestor_ext_(ui, shown, k->node)) continue;
            if (k == me) return true;
            k->met = true;
            k->todo = todo;
            todo = k;
        }
    }
    return false;
}

/* The source has another size than the view was measured with. */
static void lnv_wmir_late_(void *user)
{
    LnvUiMirrorViewState_ *st = (LnvUiMirrorViewState_ *)user;
    lnv_ui_mark_node_dirty_handle_(st->ui, st->node, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
}

/* LnvUi::mirrors_check: a layout has been done. The views may have been measured before what they show. */
static void lnv_wmir_check_(LnvUi *ui)
{
    LnvUiMirrorViewState_ *k;
    for (k = ui->mirrors; k != NULL; k = k->next) {
        const LnvUiNode_ *src = lnv_wmir_source_(ui, k);
        if ((src != NULL ? src->layout.bounds.w : 0.0f) != k->seen.x || (src != NULL ? src->layout.bounds.h : 0.0f) != k->seen.y) lnv_ui_late_(ui, &k->late);
    }
}

static LnvResult lnv_wmir_init_(const LnvWidgetSelf *self)
{
    LnvUiMirrorViewState_ *st = (LnvUiMirrorViewState_ *)self->state;
    st->ui = self->ui;
    st->node = self->node;
    st->late.run = lnv_wmir_late_;
    st->late.user = st;
    st->next = self->ui->mirrors;
    self->ui->mirrors = st;
    self->ui->mirrors_check = lnv_wmir_check_;
    return LNV_OK;
}

static void lnv_wmir_fini_(const LnvWidgetSelf *self)
{
    LnvUiMirrorViewState_ *st = (LnvUiMirrorViewState_ *)self->state, **at = &self->ui->mirrors;
    lnv_ui_late_forget_(self->ui, &st->late);
    while (*at != NULL && *at != st) at = &(*at)->next;
    if (*at != NULL) *at = st->next;
}

static LnvMeasureResult lnv_wmir_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvUiMirrorViewState_ *st = (LnvUiMirrorViewState_ *)self->state;
    const LnvUiNode_ *src = lnv_wmir_source_(self->ui, st);
    LnvMeasureResult r;
    LNV_UNUSED(c);
    st->seen = src != NULL ? lnv_vec2(src->layout.bounds.w, src->layout.bounds.h) : lnv_vec2(0.0f, 0.0f);
    r.size = src != NULL && lnv_wmir_asks_(lnv_ui_get_node_(self->ui, self->node)) && lnv_wmir_loop_(self->ui, st) ? lnv_vec2(0.0f, 0.0f) : st->seen;
    r.baseline = NAN;
    return r;
}

static void lnv_wmir_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvUi *ui = self->ui;
    LnvUiMirrorViewState_ *st = (LnvUiMirrorViewState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node), *src = lnv_wmir_source_(ui, st);
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_FIT);
    LnvMat3 xf;
    LnvValue v;
    LnvRect box;
    float w, h, sx, sy;
    uint32_t fit = LNV_PROP_FIT_CONTAIN;
    const LnvNode outer = ui->mirror_shows;

    if (n == NULL || st->drawing || ui->mirror_depth >= LNV_WMIR_MAX_DEPTH) return;
    w = src != NULL ? src->layout.bounds.w : 0.0f;
    h = src != NULL ? src->layout.bounds.h : 0.0f;
    if (w != st->seen.x || h != st->seen.y) lnv_ui_late_(ui, &st->late);
    box = lnv_w_content_rect_(n, bounds);
    if (!(w > 0.0f && h > 0.0f && box.w > 0.0f && box.h > 0.0f)) return;
    if (pe != NULL) {
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_ENUM) fit = v.u.bits;
    }
    sx = box.w / w;
    sy = box.h / h;
    if (fit == LNV_PROP_FIT_COVER) sx = sy = fmaxf(sx, sy);
    else if (fit == LNV_PROP_FIT_NONE) sx = sy = 1.0f;
    else if (fit == LNV_PROP_FIT_SCALE_DOWN) sx = sy = fminf(fminf(sx, sy), 1.0f);
    else if (fit != LNV_PROP_FIT_FILL) sx = sy = fminf(sx, sy);

    xf = lnv_mat3_mul(lnv_mat3_translate(box.x + 0.5f * (box.w - w * sx), box.y + 0.5f * (box.h - h * sy)), lnv_mat3_scale(sx, sy));
    lnv_canvas_push_clip_rect(canvas, box);
    lnv_canvas_push_transform(canvas, &xf);
    st->drawing = true;
    ui->mirror_depth++;
    ui->draw_plain = ui->mirror_shows = src->self_handle;
    lnv_uidraw_node_rec_(ui, canvas, src);
    ui->draw_plain.id = 0u;
    ui->mirror_shows = outer;
    ui->mirror_depth--;
    st->drawing = false;
    lnv_canvas_pop(canvas);
    lnv_canvas_pop(canvas);
}

static const LnvWidgetCallbacks lnv_cb_mirror_view_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks),
    lnv_wmir_init_, lnv_wmir_fini_, lnv_wmir_measure_, NULL, lnv_wmir_draw_,
    NULL, NULL, NULL, NULL,
    NULL, NULL, NULL, NULL, NULL,
    NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
    NULL,
};

LnvResult lnv_ui_register_widget_mirror_view(LnvUi *ui)
{
    LnvResult r;
    if (ui == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_mirror_view_, &lnv_cb_mirror_view_,
                                          sizeof(LnvUiMirrorViewState_), LNV_ALIGNOF(LnvUiMirrorViewState_));
    if (r == LNV_OK) lnv_uireg_set_hooks_(ui, LNV_WIDGET_MIRROR_VIEW, &lnv_hooks_leave_);
    return r;
}

LnvResult lnv_mirror_view_set_source(LnvUi *ui, LnvNode node, LnvNode source)
{
    static const char fn[] = "lnv_mirror_view_set_source";
    LnvUiMirrorViewState_ *st;
    LnvUiNode_ *n;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, fn);
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL || (source.id != 0u && lnv_ui_get_node_(ui, source) == NULL)) return LNV_ERR_STALE_HANDLE;
    st = (LnvUiMirrorViewState_ *)lnv_ui_builtin_state_(ui, n, LNV_WIDGET_MIRROR_VIEW);
    if (st == NULL) return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: the node is not a MirrorView", fn);
    if (st->source.id == source.id) return LNV_OK;
    st->source = source;
    lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    return LNV_OK;
}
