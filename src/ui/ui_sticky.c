/*
 * Lunivect UI - what stays at the edge of a ScrollView while the rest scrolls (T6-FX-10, RFC-0050 §2).
 * SPDX-License-Identifier: MIT
 *
 * `ui->sticky_nodes` holds the nodes whose `sticky` is not none, so that nobody has to look for them. Layout puts them where they
 * would be without it; what they are moved by afterwards is in their bounds, and the entry keeps where layout had put them.
 */
#include "ui_internal.h"

#include <math.h>

static LnvUiStickyEntry_ *sticky_entry_(const LnvUi *ui, LnvNode node)
{
    LnvUiStickyEntry_ *e = (LnvUiStickyEntry_ *)ui->sticky_nodes.data;
    size_t left;
    for (left = ui->sticky_nodes.count; left > 0u; --left, ++e) {
        if (e->node.id == node.id) return e;
    }
    return NULL;
}

/* The entry of a node that is moved now, or NULL. The header of a ListView is marked in the same way and has none. */
static LnvUiStickyEntry_ *sticky_moved_(const LnvUi *ui, const LnvUiNode_ *n)
{
    LnvUiStickyEntry_ *e = (n->layout_cache.sticky & LNV_UI_STICKY_STUCK_) != 0u ? sticky_entry_(ui, n->self_handle) : NULL;
    return e != NULL && e->scroll_view.id != 0u ? e : NULL;
}

float lnv_uisticky_shift_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiStickyEntry_ *e = sticky_moved_(ui, n);
    return e != NULL ? n->layout.bounds.y - e->base_y : 0.0f;
}

LnvRect lnv_uisticky_base_bounds_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiStickyEntry_ *e = sticky_moved_(ui, n);
    LnvRect b = n->layout.bounds;
    if (e != NULL) b.y = e->base_y;
    return b;
}

void lnv_uisticky_release_(LnvUi *ui, LnvUiNode_ *n)
{
    LnvUiStickyEntry_ *e = sticky_moved_(ui, n);
    if (e != NULL) {
        n->layout.bounds.y = e->base_y;
        e->scroll_view.id = 0u;
    }
    n->layout_cache.sticky &= (uint8_t)(0xFFu ^ LNV_UI_STICKY_STUCK_);
}

void lnv_uisticky_forget_(LnvUi *ui, LnvUiNode_ *n)
{
    LnvUiStickyEntry_ *e = sticky_entry_(ui, n->self_handle);
    if (e != NULL) {
        *e = *LNV_VEC_AT(&ui->sticky_nodes, LnvUiStickyEntry_, ui->sticky_nodes.count - 1u);
        ui->sticky_nodes.count--;
    }
    n->layout_cache.sticky &= (uint8_t)(0xFFu ^ LNV_UI_STICKY_IN_LIST_);
}

void lnv_uisticky_set_mode_(LnvUi *ui, LnvUiNode_ *n, uint32_t mode)
{
    const uint8_t was = n->layout_cache.sticky;
    n->layout_cache.sticky = (uint8_t)((was & (0xFFu ^ LNV_UI_STICKY_MODE_MASK_)) | mode);
    if (mode == 0u) {
        if ((was & LNV_UI_STICKY_IN_LIST_) == 0u) return;
        lnv_uisticky_release_(ui, n);
        lnv_uisticky_forget_(ui, n);
    } else if ((was & LNV_UI_STICKY_IN_LIST_) == 0u) {
        LnvUiStickyEntry_ e;
        memset(&e, 0, sizeof(e));
        e.node = n->self_handle;
        /* Without memory it scrolls away like everything else, until its properties are looked at again. */
        if (lnv_vec_push(&ui->sticky_nodes, &e) == LNV_OK) n->layout_cache.sticky |= (uint8_t)LNV_UI_STICKY_IN_LIST_;
    }
}

/* What `n` is scrolled by. NULL: nothing, or it cannot be seen because of something on the way there. */
static const LnvUiNode_ *sticky_owner_(const LnvUi *ui, const LnvUiNode_ *n)
{
    uint32_t left;
    for (left = LNV_UI_MAX_DEPTH; n != NULL && left > 0u; --left) {
        const LnvUiClassEntry_ *cls;
        if ((n->flags & (LNV_UI_NODE_FLAG_VIEWPORT_ROOT | LNV_UI_NODE_FLAG_POPUP_ROOT | LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT)) != 0u ||
            n->layout_cache.visibility != 0u || n->layout.has_arranged == 0u) {
            return NULL;
        }
        n = lnv_ui_get_node_(ui, n->parent);
        if (n == NULL) return NULL;
        cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
        if (cls != NULL && cls->hooks != NULL && (cls->hooks->scroll_range != NULL || cls->hooks->area != NULL)) return n;
    }
    return NULL;
}

typedef struct StickyView_ {
    const LnvUiNode_ *sv;
    float top, bottom;    /* of what can be seen, in `sv` */
    float by;             /* what is in `sv` is this much higher than now */
    float scale;
} StickyView_;

/* The top of `n` in `v->sv`, with what it is moved by because of `sticky`, which also goes to `out_by`. */
static float sticky_top_(const LnvUi *ui, const StickyView_ *v, const LnvUiNode_ *n, float *out_by)
{
    const LnvUiNode_ *pn = lnv_ui_get_node_(ui, n->parent);
    const LnvRect b = lnv_uisticky_base_bounds_(ui, n);
    const uint32_t mode = n->layout_cache.sticky & LNV_UI_STICKY_MODE_MASK_;
    float above, top, by = 0.0f;
    if (pn == NULL || pn == v->sv) {
        if (out_by != NULL) *out_by = 0.0f;   /* the whole content: there is nothing that it could stay in */
        return b.y - v->by;
    }
    above = sticky_top_(ui, v, pn, NULL);
    top = above + b.y;
    if (mode != 0u) {
        const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_STICKY_OFFSET);
        LnvThickness in;
        LnvValue off;
        lnv_lay_node_insets_(ui, pn, &in);
        lnv_uiprop_eval_(ui, n, pe, &off);
        off.u.f = fminf(fmaxf(off.u.f, 0.0f), 10000.0f);
        if (mode == LNV_PROP_STICKY_TOP) {
            by = fmaxf(0.0f, fminf(v->top + off.u.f - top, above + pn->layout.bounds.h - in.bottom - (top + b.h)));
        } else {
            by = -fmaxf(0.0f, fminf(top + b.h - (v->bottom - off.u.f), top - (above + in.top)));
        }
        by = lnv_lay_snap_edge_(by, v->scale);   /* layout has put `top` on a whole pixel */
    }
    if (out_by != NULL) *out_by = by;
    return top + by;
}

static StickyView_ sticky_view_(const LnvUi *ui, const LnvUiNode_ *sv, float top, float bottom)
{
    StickyView_ v;
    v.sv = sv;
    v.top = top;
    v.bottom = bottom;
    v.by = 0.0f;
    v.scale = ui->layout_active_scale > 0.0f ? ui->layout_active_scale : ui->frame.content_scale;
    return v;
}

void lnv_uisticky_place_(LnvUi *ui, const LnvUiNode_ *sv, float top, float bottom, bool scrolls)
{
    const StickyView_ v = sticky_view_(ui, sv, top, bottom);
    LnvUiStickyEntry_ *const all = (LnvUiStickyEntry_ *)ui->sticky_nodes.data, *e;
    const LnvUiStickyEntry_ *const end = all + ui->sticky_nodes.count;

    /* First all of them back to where layout has put them: one can be in another. */
    for (e = all; e != end; ++e) {
        LnvUiNode_ *n = lnv_ui_get_node_(ui, e->node);
        const bool here = n != NULL && sticky_owner_(ui, n) == sv;
        if (here) lnv_uisticky_release_(ui, n);
        e->here = here && scrolls;
    }
    for (e = all; e != end; ++e) {
        e->by = 0.0f;
        if (e->here) (void)sticky_top_(ui, &v, lnv_ui_get_node_(ui, e->node), &e->by);
    }
    for (e = all; e != end; ++e) {
        LnvUiNode_ *n = e->by != 0.0f ? lnv_ui_get_node_(ui, e->node) : NULL;
        LnvUiNode_ *pn = n != NULL ? lnv_ui_get_node_(ui, n->parent) : NULL;
        if (pn == NULL) continue;
        e->scroll_view = sv->self_handle;
        e->base_y = n->layout.bounds.y;
        n->layout.bounds.y += e->by;
        n->layout_cache.sticky |= (uint8_t)LNV_UI_STICKY_STUCK_;
        pn->flags |= (uint16_t)LNV_UI_NODE_FLAG_NONZERO_Z_CHILD;
    }
}

void lnv_uisticky_check_(LnvUi *ui)
{
    LnvUiStickyEntry_ *e = (LnvUiStickyEntry_ *)ui->sticky_nodes.data;
    size_t left;
    for (left = ui->sticky_nodes.count; left > 0u; --left, ++e) {
        LnvUiNode_ *n = e->scroll_view.id != 0u ? lnv_ui_get_node_(ui, e->node) : NULL;
        const LnvUiNode_ *owner = n != NULL ? sticky_owner_(ui, n) : NULL;
        if (n == NULL || (owner != NULL && owner->self_handle.id == e->scroll_view.id)) continue;
        lnv_uisticky_release_(ui, n);
        lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    }
}

static float sticky_reach_(float from, float y, float h, float top, float bottom, float most)
{
    const float to = from + (float)lnv_uiscroll_nearest_(0.0, y - top, y + h - top, bottom - top);
    return fminf(fmaxf(to, 0.0f), most);
}

float lnv_uisticky_reveal_(const LnvUi *ui, const LnvUiNode_ *sv, const LnvUiNode_ *target, LnvRect view, LnvRect *io_box, float now, float most)
{
    const float h = io_box->h, left = io_box->x, right = io_box->x + io_box->w;
    StickyView_ v = sticky_view_(ui, sv, view.y, view.y + view.h);
    const LnvUiNode_ *n;
    float y, first, plain = 0.0f, top = v.top, bottom = v.bottom;
    bool stuck = false;
    int round;

    /* Where it would be if nothing were stuck: a header that has gone with its group is not where it is seen. */
    for (n = target; n != NULL && n != sv; n = lnv_ui_get_node_(ui, n->parent)) {
        stuck = stuck || sticky_moved_(ui, n) != NULL;
        plain += lnv_uisticky_base_bounds_(ui, n).y;
    }
    if (stuck && io_box->y >= v.top && io_box->y + h <= v.bottom) return now;
    first = y = sticky_reach_(now, plain, h, top, bottom, most);

    /* What is stuck there, once it has been scrolled there? Then a little less of the view is left, and other things may be stuck. */
    for (round = 0; round < 4; ++round) {
        const LnvUiStickyEntry_ *e = (const LnvUiStickyEntry_ *)ui->sticky_nodes.data;
        size_t i;
        float at_target;
        bool covered = false;
        v.by = y - now;
        at_target = sticky_top_(ui, &v, target, NULL);
        for (i = ui->sticky_nodes.count; i > 0u; --i, ++e) {
            const LnvUiNode_ *sn = lnv_ui_get_node_(ui, e->node), *up;
            float at, x = 0.0f, by;
            if (sn == NULL || sticky_owner_(ui, sn) != sv) continue;
            for (up = target; up != NULL && up != sn && up != sv; up = lnv_ui_get_node_(ui, up->parent)) {}
            if (up == sn) continue;   /* the target is in it */
            for (up = sn; up != NULL && up != sv; up = lnv_ui_get_node_(ui, up->parent)) x += up->layout.bounds.x;
            at = sticky_top_(ui, &v, sn, &by);
            if (by == 0.0f || x >= right || x + sn->layout.bounds.w <= left || at >= at_target + h || at + sn->layout.bounds.h <= at_target) continue;
            covered = true;
            if (by > 0.0f) top = fmaxf(top, at + sn->layout.bounds.h);
            else bottom = fminf(bottom, at);
        }
        if (!covered) break;
        y = bottom > top ? sticky_reach_(now, plain, h, top, bottom, most) : first;   /* no room is left between them: as if they were not there */
        if (y == first && bottom <= top) break;
    }
    v.by = y - now;
    io_box->y = sticky_top_(ui, &v, target, NULL);
    return y;
}
