/*
 * Lunivect UI - dragging the selected text of TextField and TextArea, and dropping text into them (RFC-0040 §8.4).
 * SPDX-License-Identifier: MIT
 */
#include "ui_drag_internal.h"
#include "widgets/widget_text_edit_common.h"

#include <string.h>

static const LnvUiEditHooks_ *lnv_uidrag_edit_(const LnvUi *ui, const LnvUiNode_ *n)
{
    switch (lnv_ui_kind_(ui, n)) {
    case LNV_WIDGET_TEXT_FIELD: return &lnv_uidrag_edit_field_;
    case LNV_WIDGET_TEXT_AREA: return &lnv_uidrag_edit_area_;
    default: return NULL;
    }
}

/* NULL: `n` does nothing of its own when text is dragged. */
static const LnvUiEditHooks_ *lnv_uidrag_edit_on_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiEditHooks_ *hooks = lnv_uidrag_edit_(ui, n);
    if (hooks == NULL || lnv_te_is_disabled_(n) || !lnv_te_prop_bool_(ui, n, LNV_PROP_TEXT_DRAG) ||
        lnv_te_prop_bool_(ui, n, LNV_PROP_PASSWORD)) {
        return NULL;
    }
    return hooks;
}

const LnvUiClassHooks_ *lnv_uidrag_text_scroll_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiEditHooks_ *hooks = lnv_uidrag_edit_(ui, n);
    return hooks != NULL ? hooks->scroll : NULL;
}

/* ==== The source ============================================================================= */

bool lnv_uidrag_hook_holds_text_(LnvUi *ui, const LnvUiNode_ *n, LnvVec2 at)
{
    const LnvUiEditHooks_ *hooks = lnv_uidrag_edit_on_(ui, n);
    size_t lo;
    return hooks != NULL && hooks->selected(ui, n, &lo) > 0u && hooks->over(ui, n, at);
}

LnvNode lnv_uidrag_held_text_(LnvUi *ui, const LnvUiPointerTrack_ *tr)
{
    const LnvUiNode_ *n = tr->held ? lnv_ui_get_node_(ui, tr->capture_node) : NULL;
    const LnvUiEditHooks_ *hooks = lnv_uidrag_edit_(ui, n);
    LnvNode none = { 0u };
    /* Since the press the selection can have changed, for example with a key. */
    if (hooks == NULL || !hooks->held(ui, n) ||
        !lnv_uidrag_hook_holds_text_(ui, n, lnv_uiev_vp_to_local_(ui, n, lnv_uidrag_point_(ui, n, tr->down_pos)))) {
        return none;
    }
    return tr->capture_node;
}

void lnv_uidrag_start_text_(LnvUi *ui, LnvUiDrag_ *d, LnvNode node)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvUiEditHooks_ *hooks = lnv_uidrag_edit_(ui, n);
    LnvUiDragDesc desc = lnv_ui_drag_desc_default();
    size_t lo, len = hooks->selected(ui, n, &lo);
    char *text = (char *)lnv_alloc(ui->alloc, len + 1u, 1u);
    if (text == NULL) return;
    text[hooks->read(ui, n, lo, text, len)] = '\0';
    desc.text = text;
    desc.allowed = lnv_te_prop_bool_(ui, n, LNV_PROP_READ_ONLY) ? LNV_DRAG_ACTION_COPY : LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE;
    d->by_text = true;
    (void)lnv_ui_start_drag(ui, node, &desc);
    lnv_free(ui->alloc, text, len + 1u, 1u);
}

/* The dragged text is still what is selected in its source `n`. */
static bool lnv_uidrag_text_is_there_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiDragPayload_ *p, size_t *out_lo)
{
    const LnvUiEditHooks_ *hooks = lnv_uidrag_edit_(ui, n);
    char *text;
    bool same;
    if (hooks == NULL || p->text_len == 0u || hooks->selected(ui, n, out_lo) != p->text_len) return false;
    text = (char *)lnv_alloc(ui->alloc, p->text_len, 1u);
    if (text == NULL) return false;
    same = hooks->read(ui, n, *out_lo, text, p->text_len) == p->text_len && memcmp(text, p->text, p->text_len) == 0;
    lnv_free(ui->alloc, text, p->text_len, 1u);
    return same;
}

void lnv_uidrag_text_gone_(LnvUi *ui, const LnvUiDragPayload_ *p)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, p->source);
    LnvUiEditPut_ in;
    memset(&in, 0, sizeof(in));
    if (n == NULL || !lnv_uidrag_text_is_there_(ui, n, p, &in.lo)) return;
    in.hi = in.lo + p->text_len;
    in.text = "";
    (void)lnv_uidrag_edit_(ui, n)->put(ui, p->source, &in);
}

/* ==== The target ============================================================================= */

LnvDragAction lnv_uidrag_text_may_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiDragPayload_ *p, LnvDragAction allowed)
{
    /* The text of something else is only a part of it, perhaps the title of a song: the song stays where it is. */
    if (p != NULL && !p->by_text) allowed &= p->others;
    allowed &= LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE;
    if (allowed == 0u || lnv_uidrag_edit_on_(ui, n) == NULL || lnv_te_prop_bool_(ui, n, LNV_PROP_READ_ONLY)) return LNV_DRAG_ACTION_NONE;
    return allowed;
}

static bool lnv_uidrag_is_own_text_(const LnvUi *ui, const LnvUiDragPayload_ *p, LnvNode target)
{
    return p != NULL && p->by_text && p->ui == ui && p->source.id == target.id;
}

void lnv_uidrag_text_place_(LnvUi *ui, const LnvUiNode_ *n, const LnvUiDragPayload_ *p, LnvUiDropAsk_ *e)
{
    const LnvUiEditHooks_ *hooks = lnv_uidrag_edit_(ui, n);
    size_t lo, len;
    e->text_at = hooks->place(ui, n, e->at, &e->mark);
    if (!lnv_uidrag_is_own_text_(ui, p, n->self_handle)) return;
    len = hooks->selected(ui, n, &lo);
    if (e->text_at > lo && e->text_at < lo + len) e->mark.h = 0.0f; /* nothing would happen */
}

bool lnv_uidrag_text_stays_(const LnvUi *ui, const LnvUiDragPayload_ *p, const LnvUiDropAsk_ *e)
{
    size_t lo;
    if (!e->text || !lnv_uidrag_is_own_text_(ui, p, e->node) ||
        !lnv_uidrag_text_is_there_(ui, lnv_ui_get_node_(ui, e->node), p, &lo)) {
        return false;
    }
    if (e->action == LNV_DRAG_ACTION_COPY) return e->text_at > lo && e->text_at < lo + p->text_len; /* a second one beside it */
    return e->text_at >= lo && e->text_at <= lo + p->text_len;
}

/* Moves [lo, lo + len) of the control to `at`, which is outside of it: what is between them changes places with it, all at once. */
static bool lnv_uidrag_move_text_(LnvUi *ui, LnvNode node, size_t lo, size_t len, size_t at)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvUiEditHooks_ *hooks = lnv_uidrag_edit_(ui, n);
    const size_t between = at < lo ? lo - at : at - lo - len;
    LnvUiEditPut_ in;
    char *text = (char *)lnv_alloc(ui->alloc, between + len, 1u);
    bool done;
    if (text == NULL) return false;
    memset(&in, 0, sizeof(in));
    in.lo = at < lo ? at : lo;
    in.len = between + len;
    in.hi = in.lo + in.len;
    in.sel = at < lo ? 0u : between;
    in.sel_len = len;
    in.as_is = true;
    (void)hooks->read(ui, n, lo, text + in.sel, len);
    (void)hooks->read(ui, n, at < lo ? at : lo + len, text + (at < lo ? len : 0u), between);
    in.text = text;
    done = hooks->put(ui, node, &in);
    lnv_free(ui->alloc, text, between + len, 1u);
    return done;
}

/* All of `text` is at `at` in the control `node`, which had `before` bytes without it: maxLength has cut nothing off, and no handler has
 * changed it. The length counts as well: what comes next in the control can be the same as what is missing. */
static bool lnv_uidrag_all_there_(const LnvUi *ui, LnvNode node, size_t at, const char *text, size_t len, size_t before)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvUiEditHooks_ *hooks = lnv_uidrag_edit_(ui, n);
    char *got;
    size_t have, i, k = 0u;
    if (hooks == NULL) return false; /* it is gone, and nobody knows where the text is */
    got = (char *)lnv_alloc(ui->alloc, len, 1u);
    if (got == NULL) return false;
    have = hooks->read(ui, n, at, got, len);
    for (i = 0u; i < len; ++i) {
        if (hooks->single_line && (text[i] == '\n' || text[i] == '\r')) continue;
        if (k == have || got[k] != text[i]) break;
        k++;
    }
    lnv_free(ui->alloc, got, len, 1u);
    return i == len && hooks->read(ui, n, 0u, NULL, SIZE_MAX) >= before + k;
}

LnvDragAction lnv_uidrag_text_drop_(LnvUi *ui, const LnvUiDragPayload_ *p, const LnvUiDropAsk_ *e, const LnvDropEventArgs *a,
                                    LnvDragAction action)
{
    const LnvUiNode_ *n;
    LnvUiEditPut_ in;
    size_t lo, before;
    (void)lnv_node_focus(ui, e->node, LNV_FOCUS_POINTER);
    n = lnv_ui_get_node_(ui, e->node); /* handlers have run: also those of the drop */
    action = n != NULL ? lnv_uidrag_text_may_(ui, n, p, action) : LNV_DRAG_ACTION_NONE;
    if (action == LNV_DRAG_ACTION_NONE || a->data_size == 0u) return LNV_DRAG_ACTION_NONE;
    if (action == LNV_DRAG_ACTION_MOVE && lnv_uidrag_is_own_text_(ui, p, e->node) && lnv_uidrag_text_is_there_(ui, n, p, &lo)) {
        if (e->text_at >= lo && e->text_at <= lo + p->text_len) return LNV_DRAG_ACTION_NONE;
        return lnv_uidrag_move_text_(ui, e->node, lo, p->text_len, e->text_at) ? action : LNV_DRAG_ACTION_NONE;
    }
    memset(&in, 0, sizeof(in));
    in.lo = in.hi = e->text_at;
    in.text = (const char *)a->data;
    in.len = a->data_size;
    in.sel_len = SIZE_MAX;
    before = lnv_uidrag_edit_(ui, n)->read(ui, n, 0u, NULL, SIZE_MAX);
    if (!lnv_uidrag_edit_(ui, n)->put(ui, e->node, &in)) return LNV_DRAG_ACTION_NONE;
    /* The source deletes nothing that is not here. */
    if (action == LNV_DRAG_ACTION_MOVE && !lnv_uidrag_all_there_(ui, e->node, e->text_at, in.text, in.len, before)) {
        action = LNV_DRAG_ACTION_COPY;
    }
    return action;
}
