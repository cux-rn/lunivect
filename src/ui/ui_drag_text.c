/*
 * Lunivect UI - dragging the selected text of TextField and TextArea, and dropping text into them (RFC-0040 §8.4).
 * SPDX-License-Identifier: MIT
 */
#include "ui_drag_internal.h"
#include "widgets/widget_text_edit_common.h"

#include <math.h>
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

#define LNV_UIDRAG_NEAR_ 64u     /* bytes; the character below the pointer is not longer */

/* Selected text of `n` is highlighted at this point of it, and can be dragged. */
static bool lnv_uidrag_is_over_text_(LnvUi *ui, const LnvUiNode_ *n, LnvVec2 at)
{
    const LnvUiEditHooks_ *hooks = lnv_uidrag_edit_on_(ui, n);
    LnvWidgetSelf self;
    LnvRect rects[32], box;
    size_t lo, hi, off;
    uint32_t i, count = 0u;
    char c;
    if (hooks == NULL || (hi = hooks->selected(ui, n, &lo)) == 0u) return false;
    hi += lo;
    off = hooks->place(ui, n, at, &box);
    if (off > lo + LNV_UIDRAG_NEAR_) lo = off - LNV_UIDRAG_NEAR_;
    if (hi > off + LNV_UIDRAG_NEAR_) hi = off + LNV_UIDRAG_NEAR_;
    while (lo < hi && hooks->read(ui, n, lo, &c, 1u) == 1u && ((unsigned char)c & 0xC0u) == 0x80u) lo++;
    while (lo < hi && hooks->read(ui, n, hi, &c, 1u) == 1u && ((unsigned char)c & 0xC0u) == 0x80u) hi--;
    if (lo >= hi) return false;
    self.ui = ui;
    self.node = n->self_handle;
    self.state = n->widget_state;
    box = lnv_node_window_bounds(ui, self.node);
    if (hooks->rects(&self, 0u, (uint32_t)lo, (uint32_t)hi, rects, 32u, &count) != LNV_OK) return false;
    for (i = 0u; i < count && i < 32u; ++i) {
        const float x = box.x + at.x - rects[i].x, y = box.y + at.y - rects[i].y;
        /* The highlight of a single line does not reach the top and the bottom of the control; that is all the same there. */
        if (x >= 0.0f && x < rects[i].w && (hooks->single_line || (y >= 0.0f && y < rects[i].h))) return true;
    }
    return false;
}

LnvNode lnv_uidrag_held_text_(LnvUi *ui, const LnvUiPointerTrack_ *tr)
{
    const LnvUiDrag_ *d = lnv_uidrag_get_(ui);
    const LnvUiNode_ *n = tr->held && tr->capture_node.id == d->text_press.id ? lnv_ui_get_node_(ui, tr->capture_node) : NULL;
    LnvNode none = { 0u };
    /* Since the press the selection can have changed, for example with a key. */
    return n != NULL && lnv_uidrag_is_over_text_(ui, n, d->text_down_at) ? n->self_handle : none;
}

bool lnv_uidrag_hook_text_event_(const LnvWidgetSelf *self, LnvUiEventCb_ event, LnvUiEvent *ev)
{
    LnvUi *ui = self->ui;
    LnvUiDrag_ *d = lnv_uidrag_get_(ui);
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    const LnvPointerEventData *p = ev->input != NULL ? &ev->input->u.pointer : NULL;
    if (lnv_uidrag_edit_(ui, n) == NULL) return false;
    if (ev->type == LNV_UI_EVENT_POINTER_DOWN && p != NULL) {
        d->text_press.id = 0u; /* with the other button it is the menu, which is for the selection */
        if (p->button != LNV_BUTTON_LEFT || p->clicks >= 2u || (p->mods & LNV_MOD_SHIFT) != 0u ||
            !lnv_uidrag_is_over_text_(ui, n, ev->position)) {
            return false;
        }
        d->text_down = *ev->input;
        d->text_down_at = ev->position;
        (void)lnv_node_focus(ui, self->node, LNV_FOCUS_POINTER);
        n = lnv_ui_get_node_(ui, self->node);
        if (n == NULL || !lnv_uidrag_is_over_text_(ui, n, ev->position)) return n == NULL;
        (void)lnv_node_capture_pointer(ui, self->node, p->pointer_id);
        d->text_press = self->node;
        return true;
    }
    if (d->text_press.id != self->node.id) return false;
    if (p != NULL && p->pointer_id != d->text_down.u.pointer.pointer_id && ev->type != LNV_UI_EVENT_FOCUS_LOST) return false;
    if (ev->type == LNV_UI_EVENT_DRAG_START || ev->type == LNV_UI_EVENT_LONG_PRESS || ev->type == LNV_UI_EVENT_POINTER_UP) {
        LnvUiEvent was;
        const LnvEvent down = d->text_down;
        d->text_press.id = 0u;
        if (ev->type == LNV_UI_EVENT_POINTER_UP && !lnv_uidrag_is_over_text_(ui, n, d->text_down_at)) return false; /* that is over */
        memset(&was, 0, sizeof(was));
        was.type = LNV_UI_EVENT_POINTER_DOWN;
        was.target = was.current = self->node;
        was.timestamp_ns = down.timestamp_ns;
        was.position = d->text_down_at;
        was.input = &down;
        (void)event(self, &was);
    } else if (ev->type == LNV_UI_EVENT_POINTER_CANCEL || ev->type == LNV_UI_EVENT_FOCUS_LOST) {
        d->text_press.id = 0u;
    }
    return false;
}

/* The field of a ComboBox: the ComboBox keeps a new text for itself until the user leaves it, and that can have been before the drag is
 * over. Then nobody would hear of it, or much later, when nobody looks after the text of the drag any more. Runs handlers. */
static void lnv_uidrag_text_commit_(LnvUi *ui, LnvNode field, bool over)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, field);
    const LnvUiClassEntry_ *cls;
    n = n != NULL ? lnv_ui_get_node_(ui, n->parent) : NULL;
    cls = n != NULL ? lnv_uireg_class_by_id_(ui, n->widget_id) : NULL;
    if (cls != NULL && cls->hooks != NULL && cls->hooks->text_commit != NULL) cls->hooks->text_commit(ui, n->self_handle, over);
}

void lnv_uidrag_start_text_(LnvUi *ui, LnvUiDrag_ *d, LnvNode node)
{
    const LnvUiNode_ *n;
    const LnvUiEditHooks_ *hooks;
    LnvUiDragDesc desc = lnv_ui_drag_desc_default();
    size_t lo, len;
    char *text;
    lnv_uidrag_text_commit_(ui, node, false); /* whoever shows the same has to have what has been typed when the text is dropped there */
    n = lnv_ui_get_node_(ui, node);
    hooks = lnv_uidrag_edit_(ui, n);
    if (hooks == NULL || (len = hooks->selected(ui, n, &lo)) == 0u) return; /* a handler has emptied it */
    text = (char *)lnv_alloc(ui->alloc, len + 1u, 1u);
    if (text == NULL) return;
    text[hooks->read(ui, n, lo, text, len)] = '\0';
    desc.text = text;
    desc.allowed = lnv_te_prop_bool_(ui, n, LNV_PROP_READ_ONLY) ? LNV_DRAG_ACTION_COPY : LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE;
    d->by_text = true;
    (void)lnv_ui_start_drag(ui, node, &desc);
    lnv_free(ui->alloc, text, len + 1u, 1u);
}

/* `n` has `text` at `at`. In a control with a single line, line breaks can be missing. */
static bool lnv_uidrag_has_text_(const LnvUi *ui, const LnvUiNode_ *n, size_t at, const char *text, size_t len, size_t *out_len)
{
    const LnvUiEditHooks_ *hooks = lnv_uidrag_edit_(ui, n);
    char *got = (char *)lnv_alloc(ui->alloc, len, 1u);
    size_t have, i, k = 0u;
    if (got == NULL) return false;
    have = hooks->read(ui, n, at, got, len);
    for (i = 0u; i < len; ++i) {
        if (k < have && got[k] == text[i]) k++;
        else if (!hooks->single_line || (text[i] != '\n' && text[i] != '\r')) break;
    }
    lnv_free(ui->alloc, got, len, 1u);
    *out_len = k;
    return i == len;
}

/* The dragged text is still what is selected in its source `n`. */
static bool lnv_uidrag_text_is_there_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiDragPayload_ *p, size_t *out_lo)
{
    const LnvUiEditHooks_ *hooks = lnv_uidrag_edit_(ui, n);
    size_t len;
    return hooks != NULL && p->text_len > 0u && hooks->selected(ui, n, out_lo) == p->text_len &&
           lnv_uidrag_has_text_(ui, n, *out_lo, p->text, p->text_len, &len);
}

/* `at`, or the last place before it that the text of `n` has, and that is not in the middle of a character. */
static size_t lnv_uidrag_text_clamp_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiEditHooks_ *hooks, size_t at)
{
    const size_t size = hooks->read(ui, n, 0u, NULL, SIZE_MAX);
    char c;
    if (at > size) at = size;
    while (at > 0u && hooks->read(ui, n, at, &c, 1u) == 1u && ((unsigned char)c & 0xC0u) == 0x80u) at--;
    return at;
}

/* A hash of all of the text of `n` (skipping [skip_lo, skip_hi) when skip_hi > skip_lo), by eight bytes. */
static uint64_t lnv_uidrag_text_sum_skip_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiEditHooks_ *hooks,
                                          size_t skip_lo, size_t skip_hi)
{
    uint64_t h = 14695981039346656037ull, some;
    size_t at = 0u;
    for (;;) {
        char *dst = (char *)&some;
        size_t need = sizeof(some), got = 0u;
        some = 0u;
        while (need > 0u) {
            size_t chunk, r;
            if (at >= skip_lo && at < skip_hi) at = skip_hi;
            chunk = at < skip_lo && skip_lo - at < need ? skip_lo - at : need;
            r = hooks->read(ui, n, at, dst + got, chunk);
            if (r == 0u) break;
            at += r;
            got += r;
            need -= r;
        }
        if (got == 0u) break;
        h = (h ^ some) * 1099511628211ull;
        h ^= h >> 32;
    }
    return h;
}

static uint64_t lnv_uidrag_text_sum_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiEditHooks_ *hooks)
{
    return lnv_uidrag_text_sum_skip_(ui, n, hooks, 0u, 0u);
}

/* `text` in place of [lo, hi) of `node`; `back`: LnvUiEditPut_.back. See LnvUiEditHooks_.put. */
static LnvResult lnv_uidrag_put_(LnvUi *ui, LnvNode node, size_t lo, size_t hi, const char *text, size_t len, bool back)
{
    const LnvUiEditHooks_ *hooks = lnv_uidrag_edit_(ui, lnv_ui_get_node_(ui, node));
    LnvUiEditPut_ in;
    memset(&in, 0, sizeof(in));
    in.lo = lo;
    in.hi = hi;
    in.text = text;
    in.len = len;
    in.back = back;
    return hooks != NULL ? hooks->put(ui, node, &in) : LNV_ERR_STALE_HANDLE;
}

/* `ui` gets what its models have told it by now, and not with the next update: what its controls show then is what they are going to show.
 * false: it could not. Runs handlers. */
static bool lnv_uidrag_catch_up_(LnvUi *ui)
{
    bool ok;
    if (ui->bind_flushing) return false; /* this is a converter or a model in there */
    ui->callback_depth++;                /* nobody destroys it meanwhile */
    ui->bind_flushing = true;
    ok = lnv_uibind_flush_(ui) == LNV_OK;
    ui->bind_flushing = false;
    lnv_w_list_view_flush_models_(ui);
    ui->callback_depth--;
    lnv_ui_flush_deferred_destroys_(ui);
    return ok;
}

/* The target still has the text, also after its models have been heard: either it is as long as right after the drop, or shorter by the
 * text, which the source has given away, because both show the same document. false as well if nobody can tell. Runs handlers.
 * A model can also have changed and say so later. So that of the target is asked as well, see lnv_uibind_follow_text_. */
static bool lnv_uidrag_text_stayed_(LnvUi *ui, const LnvUiDragPayload_ *p, size_t *io_len)
{
    LnvUi *to = p->put_ui;
    const LnvUiNode_ *n;
    const LnvUiEditHooks_ *hooks;
    size_t size, len, at = p->put_at;
    bool ok;
    if (to == NULL) return false;
    ui->callback_depth++; /* the handlers of that UI must not destroy this one */
    ok = lnv_uidrag_catch_up_(to);
    n = lnv_ui_get_node_(to, p->put_node);
    ok = ok && n != NULL && lnv_uibind_follow_text_(to, n, io_len);
    ui->callback_depth--;
    n = lnv_ui_get_node_(to, p->put_node);
    hooks = lnv_uidrag_edit_(to, n);
    if (!ok || hooks == NULL || lnv_ui_node_in_teardown_(to, p->put_node)) return false;
    size = hooks->read(to, n, 0u, NULL, SIZE_MAX);
    if (size != p->put_all && size + p->text_len != p->put_all) return false;
    while (!lnv_uidrag_has_text_(to, n, at, p->text, p->text_len, &len)) {
        if (size == p->put_all || at != p->put_at || at < p->text_len) return false;
        at -= p->text_len; /* what the source has given away was before it */
    }
    return true;
}

void lnv_uidrag_text_back_(LnvUi *ui, LnvUiDrag_ *d)
{
    LnvUiDragPayload_ *p = d->owed;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, p->source);
    const LnvUiEditHooks_ *hooks = lnv_uidrag_edit_(ui, n);
    if (hooks != NULL) { /* else there is no source any more */
        const size_t at = lnv_uidrag_text_clamp_(ui, n, hooks, p->put_from);
        const LnvResult r = lnv_uidrag_put_(ui, p->source, at, at, p->text, p->text_len, true);
        if (r == LNV_ERR_OUT_OF_MEMORY) return; /* the next update tries it again */
        if (r == LNV_OK) lnv_uidrag_text_commit_(ui, p->source, true); /* else a handler has made it too long, and there is no room */
    }
    d->owed = NULL;
    lnv_uidrag_payload_release_(p);
}

void lnv_uidrag_untake_(LnvUiDrag_ *d)
{
    LnvUiDragPayload_ *p = d->took;
    d->took = NULL;
    if (p == NULL) return;
    p->put_ui = NULL;
    lnv_uidrag_payload_release_(p);
}

bool lnv_uidrag_text_gone_(LnvUi *ui, LnvUiDragPayload_ *p)
{
    LnvUiDrag_ *d = lnv_uidrag_get_(ui);
    const LnvUiNode_ *n;
    const LnvUiEditHooks_ *hooks;
    const bool ours = p->put_all > 0u; /* else onDrop of the application has taken it, and says that it has */
    size_t lo, size, len, has = SIZE_MAX; /* `has`: what the model of the target has, see lnv_uibind_follow_text_ */
    bool grown, inside = false;
    /* The target can show the same document. Its model has the text in the new place by now, and what the source still has is an old one:
     * the source would write that back, and the text would be gone. So it takes what is new first. */
    if (d->owed != NULL || (ours && !lnv_uidrag_text_stayed_(ui, p, &has)) || !lnv_uidrag_catch_up_(ui)) return false;
    n = lnv_ui_get_node_(ui, p->source);
    hooks = lnv_uidrag_edit_(ui, n);
    /* It can have become read-only on the way: nothing is taken out of it then, just as nothing can be put into it. */
    if (hooks == NULL || lnv_uidrag_text_may_(ui, n, NULL, LNV_DRAG_ACTION_MOVE) == 0u) return false;
    size = hooks->read(ui, n, 0u, NULL, SIZE_MAX);
    grown = size == p->put_size + p->put_len;
    if (ours && grown && lnv_uidrag_has_text_(ui, n, p->put_at, p->text, p->text_len, &len)) {
        /* The same document. What has been put in before the text has pushed it away, and the selection has not gone along. If it has been
         * put into the text itself, that is what goes again, and nothing has happened. */
        inside = p->put_at > p->put_from && p->put_at < p->put_from + p->text_len;
        lo = inside ? p->put_at : p->put_at <= p->put_from ? p->put_from + p->put_len : p->put_from;
        if (!lnv_uidrag_has_text_(ui, n, lo, p->text, p->text_len, &len)) return false;
        /* Only remove the inserted copy if doing so actually restores the original document text. */
        if (inside && lnv_uidrag_text_sum_skip_(ui, n, hooks, lo, lo + p->put_len) != p->put_sum) return false;
    } else if ((ours && !grown && lnv_uidrag_text_sum_(ui, n, hooks) != p->put_sum) ||
               !lnv_uidrag_text_is_there_(ui, n, p, &lo)) {
        return false; /* somebody has changed it, or it does not show all of the document */
    }
    if (lnv_uidrag_put_(ui, p->source, lo, lo + (inside ? p->put_len : p->text_len), "", 0u, false) != LNV_OK) return false;
    lnv_uidrag_text_commit_(ui, p->source, true);
    /* Whatever the target shows, and however that is bound: only now is it known whether the text is still there. */
    if (!ours) return true;
    if (inside) {
        /* When a single-line control stripped line breaks, removing put_len must restore the exact original text. */
        n = lnv_ui_get_node_(ui, p->source);
        hooks = lnv_uidrag_edit_(ui, n);
        return hooks != NULL && hooks->read(ui, n, 0u, NULL, SIZE_MAX) == p->put_size &&
               lnv_uidrag_text_sum_(ui, n, hooks) == p->put_sum;
    }
    if (lnv_uidrag_text_stayed_(ui, p, &has)) return true;
    p->put_from = lo;
    p->refs++;
    d->owed = p;
    lnv_uidrag_text_back_(ui, d);
    return false;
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
    const LnvRect cr = lnv_w_content_rect_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
    size_t lo, len;
    float bottom;
    if (hooks == NULL) return;
    e->text_at = hooks->place(ui, n, e->at, &e->mark);
    bottom = fminf(e->mark.y + e->mark.h, cr.y + cr.h);
    e->mark = lnv_rect(fmaxf(cr.x, fminf(e->mark.x, cr.x + cr.w)), fmaxf(cr.y, e->mark.y), 0.0f, 0.0f); /* what of it is in view */
    e->mark.h = fmaxf(0.0f, bottom - e->mark.y);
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
    in.moves = true;
    (void)hooks->read(ui, n, lo, text + in.sel, len);
    (void)hooks->read(ui, n, at < lo ? at : lo + len, text + (at < lo ? len : 0u), between);
    in.text = text;
    done = hooks->put(ui, node, &in) == LNV_OK;
    lnv_free(ui->alloc, text, between + len, 1u);
    return done;
}

LnvDragAction lnv_uidrag_text_drop_(LnvUi *ui, LnvUiDragPayload_ *p, const LnvUiDropAsk_ *e, const LnvDropEventArgs *a,
                                    LnvDragAction action)
{
    const LnvUiNode_ *n;
    const LnvUiEditHooks_ *hooks;
    size_t lo = 0u, len = 0u, before, at;
    bool known = false;
    (void)lnv_node_focus(ui, e->node, LNV_FOCUS_POINTER);
    /* The control that has lost the focus can have stored just now what the user has typed there. If this one shows the same document, it
     * writes back all of it with the text in it: that has to be the new one. */
    (void)lnv_uidrag_catch_up_(ui);
    n = lnv_ui_get_node_(ui, e->node); /* handlers have run: also those of the drop */
    hooks = lnv_uidrag_edit_(ui, n);
    action = hooks != NULL ? lnv_uidrag_text_may_(ui, n, p, action) : LNV_DRAG_ACTION_NONE;
    if (action == LNV_DRAG_ACTION_NONE || a->data_size == 0u) return LNV_DRAG_ACTION_NONE;
    /* They can also have given it another text since the place was found: not behind its end, and not in the middle of a character. */
    before = hooks->read(ui, n, 0u, NULL, SIZE_MAX);
    at = lnv_uidrag_text_clamp_(ui, n, hooks, e->text_at);
    if (action == LNV_DRAG_ACTION_MOVE && lnv_uidrag_is_own_text_(ui, p, e->node) && lnv_uidrag_text_is_there_(ui, n, p, &lo)) {
        if (at >= lo && at <= lo + p->text_len) return LNV_DRAG_ACTION_NONE;
        return lnv_uidrag_move_text_(ui, e->node, lo, p->text_len, at) ? action : LNV_DRAG_ACTION_NONE;
    }
    if (p != NULL && p->by_text && p->ui != NULL) {
        const LnvUiNode_ *from = lnv_ui_get_node_(p->ui, p->source);
        const LnvUiEditHooks_ *its = lnv_uidrag_edit_(p->ui, from);
        known = lnv_uidrag_text_is_there_(p->ui, from, p, &p->put_from);
        if (known) {
            p->put_size = its->read(p->ui, from, 0u, NULL, SIZE_MAX);
            p->put_sum = lnv_uidrag_text_sum_(p->ui, from, its);
        }
    }
    if (lnv_uidrag_put_(ui, e->node, at, at, (const char *)a->data, a->data_size, false) != LNV_OK) return LNV_DRAG_ACTION_NONE;
    n = lnv_ui_get_node_(ui, e->node);
    /* The source deletes nothing that is not here: maxLength can have cut something off, or a handler has changed it. The length counts
     * as well: what comes next in the control can be the same as what is missing. And nothing if nobody knows how it was before. */
    if (n == NULL || !lnv_uidrag_has_text_(ui, n, at, (const char *)a->data, a->data_size, &len) ||
        hooks->read(ui, n, 0u, NULL, SIZE_MAX) < before + len || (p != NULL && p->by_text && !known)) {
        return e->allowed & LNV_DRAG_ACTION_COPY; /* not one that the source has never allowed */
    }
    if (known && action == LNV_DRAG_ACTION_MOVE && p->ui != NULL) { /* else a handler has ended the drag, and nobody will ask */
        LnvUiDrag_ *d = lnv_uidrag_get_(ui);
        lnv_uidrag_untake_(d);
        if (p->put_ui != NULL) lnv_uidrag_untake_(lnv_uidrag_get_(p->put_ui)); /* the host drops it for the second time */
        p->refs++;
        d->took = p;
        p->put_ui = ui;
        p->put_node = e->node;
        p->put_at = at;
        p->put_len = len;
        p->put_all = hooks->read(ui, n, 0u, NULL, SIZE_MAX);
    }
    return action;
}
