/*
 * Lunivect UI - the source of a drag, from the pressed pointer to onDragFinish, and the host (RFC-0040 §3, §6.5).
 * SPDX-License-Identifier: MIT
 */
#include "ui_drag_internal.h"
#include "lunivect/ui_pro.h"
#include "../core/transfer_internal.h"

#include <math.h>
#include <string.h>

static const char lnv_uidrag_files_type_[] = "text/uri-list";
static const char lnv_uidrag_text_type_[] = "text/plain";
/* What other programs see of a drag that has nothing for them; the windows of this program know it by its session. */
static const char *const lnv_uidrag_private_types_[] = { "application/x-lunivect-drag" };

int64_t lnv_uidrag_now_(const LnvUi *ui) { return ui->has_frame ? ui->frame.time_ns : 0; }

/* ==== The content ============================================================================ */

static bool lnv_uidrag_type_ok_(const char *type)
{
    uint32_t i;
    for (i = 0u; type[i] != '\0'; ++i) {
        if (i >= LNV_TRANSFER_MAX_TYPE_LEN || type[i] < 0x20 || type[i] > 0x7E || type[i] == ',') return false;
    }
    return i > 0u && type[0] != ' ' && type[i - 1u] != ' ';
}

static bool lnv_uidrag_add_(size_t *total, size_t count, size_t size)
{
    size_t bytes;
    return !lnv_mul_overflow_size(count, size, &bytes) && !lnv_add_overflow_size(*total, bytes, total);
}

static const char *lnv_uidrag_copy_(char **at, const char *s, size_t len)
{
    char *to = *at;
    memcpy(to, s, len);
    to[len] = '\0';
    *at = to + len + 1u;
    return to;
}

LnvResult lnv_uidrag_payload_create_(LnvUi *ui, LnvNode source, const LnvDragItems *items, const LnvUiDragDesc *desc,
                                     LnvUiDragPayload_ **out)
{
    const char *fn = "lnv_ui_start_drag";
    const LnvDataOffer *offer = desc->offer;
    const LnvTreeModel *tree = lnv_uidrag_tree_of_(ui, items->list);
    const char *raw_types[LNV_TRANSFER_MAX_TYPES + 2u];
    const char *canon_ptrs[LNV_TRANSFER_MAX_TYPES + 2u];
    char canons[LNV_TRANSFER_MAX_TYPES + 2u][LNV_TRANSFER_MAX_TYPE_LEN + 1u];
    uint32_t type_count = 0u, i, k;
    size_t bytes = sizeof(LnvUiDragPayload_), text_len = 0u, local_len = 0u, list_len = 0u;
    bool has_text = false, need_offer_types = false;
    LnvUiDragPayload_ *p;
    LnvUiDragRanges_ *ranges = NULL;
    char *at;
    LnvResult r;

    if (desc->local_type != NULL && desc->local_type[0] != '\0') {
        if (!lnv_uidrag_type_ok_(desc->local_type)) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: local_type is not a name of up to %u ASCII characters", fn,
                                (unsigned)LNV_TRANSFER_MAX_TYPE_LEN);
        }
        local_len = strlen(desc->local_type) + 1u;
    }
    if (desc->file_count > 0u) {
        if (desc->file_count > LNV_TRANSFER_MAX_FILES) {
            return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "%s: more than %u files", fn, (unsigned)LNV_TRANSFER_MAX_FILES);
        }
        r = lnv_transfer_encode_uri_list_(desc->files, desc->file_count, LNV_TRANSFER_MAX_BYTES, NULL, 0u, &list_len);
        if (r != LNV_OK) return lnv_ui_fail_(ui, r, "%s: files have to be absolute UTF-8 paths", fn);
        memcpy(canons[type_count], lnv_uidrag_files_type_, sizeof(lnv_uidrag_files_type_));
        canon_ptrs[type_count] = canons[type_count];
        raw_types[type_count++] = lnv_uidrag_files_type_;
    }
    if (offer != NULL) {
        if (!LNV_DESC_HAS(offer, LnvDataOffer, user) || offer->provide == NULL || offer->types == NULL || offer->type_count == 0u) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: an offer needs types and provide", fn);
        }
        if (offer->type_count > LNV_TRANSFER_MAX_TYPES) {
            return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "%s: more than %u types", fn, (unsigned)LNV_TRANSFER_MAX_TYPES);
        }
        for (i = 0u; i < offer->type_count; ++i) {
            /* Share platform's canonical MIME rules so types accepted here cannot later be rejected on drag-out. */
            if (!lnv_transfer_mime_canonicalize_(offer->types[i], canons[type_count], NULL)) {
                return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: types[%u] of the offer is not a MIME type", fn, (unsigned)i);
            }
            for (k = 0u; k < type_count; ++k) {
                if (strcmp(canons[k], canons[type_count]) == 0) {
                    return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: types[%u] of the offer is a duplicate MIME type", fn,
                                        (unsigned)i);
                }
            }
            if (strcmp(offer->types[i], canons[type_count]) != 0) need_offer_types = true;
            canon_ptrs[type_count] = canons[type_count];
            raw_types[type_count++] = offer->types[i];
        }
    }
    if (desc->text != NULL) {
        uint32_t found = 0u;
        text_len = strlen(desc->text);
        if (text_len > LNV_TRANSFER_MAX_BYTES) return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "%s: the text is too long", fn);
        if (!lnv_utf8_validate(desc->text, text_len, NULL)) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: the text is not valid UTF-8", fn);
        }
        if (lnv_uidrag_match_(lnv_uidrag_text_type_, sizeof(lnv_uidrag_text_type_) - 1u, canon_ptrs, type_count, UINT32_MAX, NULL,
                              &found)) {
            text_len = 0u; /* the offer has a text of its own */
        } else {
            memcpy(canons[type_count], lnv_uidrag_text_type_, sizeof(lnv_uidrag_text_type_));
            canon_ptrs[type_count] = canons[type_count];
            raw_types[type_count++] = lnv_uidrag_text_type_;
            has_text = true;
        }
    }
    if (type_count > LNV_TRANSFER_MAX_TYPES) {
        return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "%s: more than %u types", fn, (unsigned)LNV_TRANSFER_MAX_TYPES);
    }

    /* One block: the structure, then what needs the largest alignment first, and the characters at the end. */
    if (!lnv_uidrag_add_(&bytes, items->ids != NULL && tree == NULL ? items->count : 0u, sizeof(uint64_t)) ||
        !lnv_uidrag_add_(&bytes, (size_t)type_count * (need_offer_types ? 2u : 1u) + desc->file_count, sizeof(char *)) ||
        !lnv_uidrag_add_(&bytes, text_len, 1u) || !lnv_uidrag_add_(&bytes, local_len + 1u, 1u)) {
        return lnv_ui_fail_(ui, LNV_ERR_OVERFLOW, "%s: too much content", fn);
    }
    for (i = 0u; i < type_count; ++i) {
        bytes += strlen(canon_ptrs[i]) + 1u; /* no more than 64 * 129 */
        if (strcmp(raw_types[i], canon_ptrs[i]) != 0) bytes += strlen(raw_types[i]) + 1u;
    }
    for (i = 0u; i < desc->file_count; ++i) {
        if (!lnv_uidrag_add_(&bytes, strlen(desc->files[i]) + 1u, 1u)) return LNV_ERR_OVERFLOW;
    }
    r = lnv_uidrag_make_ranges_(ui, lnv_ui_get_node_(ui, items->list), items, &ranges);
    if (r != LNV_OK) return lnv_ui_fail_(ui, r, "%s: out of memory", fn);
    p = (LnvUiDragPayload_ *)lnv_alloc(ui->alloc, bytes, LNV_ALIGNOF(LnvUiDragPayload_));
    if (p == NULL) {
        lnv_uidrag_release_ranges_(ranges);
        return lnv_ui_fail_(ui, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    }
    memset(p, 0, sizeof(*p));
    p->alloc = ui->alloc;
    p->bytes = bytes;
    p->refs = 1u;
    p->thread_id = lnv_thread_current_id();
    p->ui = ui;
    p->source = source;
    p->type_count = type_count;
    p->has_files = desc->file_count > 0u;
    p->has_text = has_text;
    p->file_count = desc->file_count;
    p->local = desc->local;
    p->allowed = desc->allowed;
    p->others = (desc->flags & LNV_UI_DRAG_MOVE_OUT) != 0u ? desc->allowed : desc->allowed & ~LNV_DRAG_ACTION_MOVE;
    p->items = *items;
    p->shown = desc->count > 0u ? desc->count : items->count;
    lnv_vec_init(&p->keys, ui->alloc, sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    at = (char *)(p + 1);
    p->tree = tree;
    if (items->ids != NULL && tree == NULL) {
        p->items.ids = (const uint64_t *)(void *)at;
        memcpy(at, items->ids, (size_t)items->count * sizeof(uint64_t));
        at += (size_t)items->count * sizeof(uint64_t);
    }
    lnv_uidrag_set_ranges_(p, ranges);
    {
        const char **names = (const char **)(void *)at;
        const char **offer_names = need_offer_types ? names + type_count : NULL;
        const char **paths = (offer_names != NULL ? offer_names : names) + type_count;
        at += ((size_t)type_count * (need_offer_types ? 2u : 1u) + desc->file_count) * sizeof(char *);
        for (i = 0u; i < type_count; ++i) {
            names[i] = lnv_uidrag_copy_(&at, canon_ptrs[i], strlen(canon_ptrs[i]));
            if (offer_names != NULL) {
                offer_names[i] = strcmp(raw_types[i], canon_ptrs[i]) == 0
                                     ? names[i]
                                     : lnv_uidrag_copy_(&at, raw_types[i], strlen(raw_types[i]));
            }
        }
        for (i = 0u; i < desc->file_count; ++i) paths[i] = lnv_uidrag_copy_(&at, desc->files[i], strlen(desc->files[i]));
        p->types = names;
        p->offer_types = offer_names;
        p->files = p->has_files ? paths : NULL;
    }
    if (p->has_text) p->text = lnv_uidrag_copy_(&at, desc->text, text_len);
    p->text_len = text_len;
    if (local_len > 0u) p->local_type = lnv_uidrag_copy_(&at, desc->local_type, local_len - 1u);
    LNV_ASSERT((size_t)(at - (char *)p) <= bytes);
    if (offer != NULL) {
        p->offer.provide = offer->provide;
        p->offer.release = offer->release;
        p->offer.user = offer->user;
        if (LNV_DESC_HAS(offer, LnvDataOffer, make_files)) p->offer.make_files = offer->make_files;
    }
    *out = p;
    return LNV_OK;
}

void lnv_uidrag_payload_release_(LnvUiDragPayload_ *p)
{
    if (--p->refs > 0u) return;
    if (p->offer.release != NULL) p->offer.release(p->offer.user);
    lnv_uidrag_set_ranges_(p, NULL);
    lnv_vec_destroy(&p->keys);
    lnv_free(p->alloc, p, p->bytes, LNV_ALIGNOF(LnvUiDragPayload_));
}

LnvResult lnv_uidrag_payload_get_(const LnvUiDragPayload_ *p, uint32_t type, LnvStrBuf *out)
{
    LnvResult r;
    if (type == 0u && p->has_files) {
        size_t base = out->len, len = 0u;
        r = lnv_transfer_encode_uri_list_(p->files, p->file_count, LNV_TRANSFER_MAX_BYTES, NULL, 0u, &len);
        if (r == LNV_OK && len > SIZE_MAX - base - 1u) r = LNV_ERR_OVERFLOW;
        if (r == LNV_OK) r = lnv_strbuf_reserve(out, base + len);
        if (r != LNV_OK) return r;
        r = lnv_transfer_encode_uri_list_(p->files, p->file_count, LNV_TRANSFER_MAX_BYTES, out->data + base, len + 1u, &len);
        if (r == LNV_OK) out->len = base + len;
        return r;
    }
    if (type + 1u == p->type_count && p->has_text) return lnv_strbuf_append(out, lnv_str_make(p->text, p->text_len));
    LNV_ASSERT(p->offer.provide != NULL); /* every other type comes from the offer */
    if (p->ui != NULL) lnv_ui_begin_read_only_(p->ui);
    r = p->offer.provide(p->offer.user, p->offer_types != NULL ? p->offer_types[type] : p->types[type], out);
    if (p->ui != NULL) lnv_ui_end_read_only_(p->ui);
    return r;
}

LnvResult lnv_uidrag_make_files_(LnvUiDragPayload_ *p)
{
    if (p->offer.make_files == NULL || p->files_made) return p->files_result;
    p->files_made = true;
    if (p->ui != NULL) lnv_ui_begin_read_only_(p->ui);
    p->files_result = p->offer.make_files(p->offer.user);
    if (p->ui != NULL) lnv_ui_end_read_only_(p->ui);
    return p->files_result;
}

/* The offer that the host gives to the system. */
static LnvResult lnv_uidrag_offer_provide_(void *user, const char *type, LnvStrBuf *out)
{
    const LnvUiDragPayload_ *p = (const LnvUiDragPayload_ *)user;
    uint32_t i;
    for (i = 0u; i < p->type_count; ++i) {
        if (strcmp(p->types[i], type) == 0) return lnv_uidrag_payload_get_(p, i, out);
    }
    return p->type_count == 0u && strcmp(type, lnv_uidrag_private_types_[0]) == 0 ? LNV_OK : LNV_ERR_NOT_FOUND;
}

/* Over a window of this program the UI there sees to it, if it wants files at all. */
static LnvResult lnv_uidrag_offer_make_files_(void *user)
{
    LnvUiDragPayload_ *p = (LnvUiDragPayload_ *)user;
    return p->over != NULL ? LNV_OK : lnv_uidrag_make_files_(p);
}

static void lnv_uidrag_offer_release_(void *user) { lnv_uidrag_payload_release_((LnvUiDragPayload_ *)user); }

/* ==== The end of a drag ====================================================================== */

/* The drag that is over `ui` was one of another UI, and is over now. That UI may go next, with its context, so this one lets
 * go of the content at once; in a handler or an update it does when that returns. */
static void lnv_uidrag_source_ended_(LnvUi *ui)
{
    if (!lnv_uidrag_is_quiet_(ui)) return;
    lnv_uidrag_leave_(ui, lnv_uidrag_get_(ui));
    lnv_ui_flush_deferred_destroys_(ui);
}

/* onDragFinish. Afterwards this UI has no drag any more. */
void lnv_uidrag_tell_source_(LnvUi *ui, LnvUiDrag_ *d)
{
    LnvUiDragPayload_ *p;
    LnvDragFinishEventArgs a = d->end;
    LnvDragItems items;
    const LnvUiNode_ *n;
    uint32_t serial = d->serial;
    bool known;
    lnv_ui_flush_deferred_destroys_(ui); /* calls the application, too: not between here and the handler */
    if (d->serial != serial) return;
    p = d->own;
    n = lnv_ui_get_node_(ui, p->source);
    known = !isnan(a.position.x) && n != NULL;
    /* The application deletes these from its model, which would be others. Nodes of a tree keep their ids. */
    if (p->follows && p->tree == NULL && lnv_uidrag_is_behind_(ui, p->items.list)) lnv_uidrag_set_ranges_(p, NULL);
    items = lnv_uidrag_lend_(p);
    a.items = &items;
    d->own = NULL;
    d->stage = LNV_UIDRAG_NONE_;
    d->head.has_pointer = false;
    d->out_again_ns = 0;
    d->serial++;
    d->long_press.id = 0u;
    p->ui = NULL; /* before the source hears of it: that can free what `local` points to, and then let more input in */
    p->local = NULL;
    d->head.rows_of.id = 0u;
    if (!p->by_key) d->pressed_list.id = 0u;
    if (p->follows) lnv_ui_mark_node_dirty_handle_(ui, p->source, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    d->head.lift_row = LNV_LIST_NO_INDEX;
    if (p->by_text && a.remove_source) {
        a.remove_source = false; /* nothing is left to do for the application */
        if (!lnv_uidrag_text_gone_(ui, p)) a.action = LNV_DRAG_ACTION_COPY;
        n = lnv_ui_get_node_(ui, p->source);
    }
    if (n != NULL && !p->by_key) {
        lnv_uiev_set_managed_state_(ui, lnv_ui_get_node_(ui, p->source), LNV_STATE_DRAGGED, false);
        (void)lnv_uiev_dispatch_internal_(ui, p->source, LNV_UI_EVENT_DRAG_FINISH, LNV_ROUTING_DIRECT, lnv_uidrag_now_(ui),
                                          known, a.position, NULL, &a);
    }
    lnv_uidrag_unmake_parts_(ui, d);
    if (p->over != NULL) {
        ui->callback_depth++; /* the handlers of that UI must not destroy this one, which goes on afterwards */
        lnv_uidrag_source_ended_(p->over);
        ui->callback_depth--;
    }
    if (p->put_ui != NULL) lnv_uidrag_untake_(lnv_uidrag_get_(p->put_ui));
    lnv_uidrag_give_back_(p, &items);
    lnv_uidrag_payload_release_(p);
}

static LnvDragFinishEventArgs lnv_uidrag_end_args_(const LnvUiDrag_ *d)
{
    LnvDragFinishEventArgs a;
    memset(&a, 0, sizeof(a));
    a.size = (uint32_t)sizeof(a);
    a.position = d->at;
    a.local_type = d->own->local_type;
    a.local = d->own->local;
    return a;
}

static void lnv_uidrag_finish_(LnvUi *ui, LnvUiDrag_ *d, const LnvDragFinishEventArgs *end)
{
    uint32_t serial = d->serial;
    d->end = *end;
    d->stage = LNV_UIDRAG_ENDING_; /* from here on it cannot be cancelled */
    if (d->over && d->content == d->own) lnv_uidrag_leave_(ui, d);
    if (d->serial == serial) lnv_uidrag_tell_source_(ui, d); /* else a handler has destroyed the source */
}

/* A UI of this program has taken it from the drag of the system: too late to cancel, whatever the system thinks of it. */
static void lnv_uidrag_end_dropped_(const LnvUiDragPayload_ *p, LnvDragFinishEventArgs *a)
{
    a->action = p->dropped;
    a->remove_source = p->dropped == LNV_DRAG_ACTION_MOVE && !p->dropped_on_source;
}

/* `button_down`: the rest of the press goes to nobody. */
static void lnv_uidrag_cancel_(LnvUi *ui, LnvUiDrag_ *d, bool button_down)
{
    LnvDragFinishEventArgs a;
    LnvNode source;
    uint64_t out_id;
    uint32_t serial = d->serial;
    bool outside, held;
    if (d->own == NULL || d->stage >= LNV_UIDRAG_DROPPING_) return;
    if (d->head.has_pointer && !d->closing) lnv_uiev_set_cursor_(ui, LNV_CURSOR_DEFAULT);
    if (d->serial != serial) return; /* the host has ended it in there */
    source = d->own->source;
    out_id = d->own->out_id;
    outside = d->stage == LNV_UIDRAG_OUTSIDE_;
    held = d->stage == LNV_UIDRAG_HELD_;
    a = lnv_uidrag_end_args_(d);
    if (outside) a.position = lnv_vec2(NAN, NAN);
    if (outside && d->own->dropped != LNV_DRAG_ACTION_NONE) { /* its source goes before the host has said that it is over */
        lnv_uidrag_end_dropped_(d->own, &a);
        lnv_uidrag_finish_(ui, d, &a);
        return;
    }
    a.cancelled = true;
    d->own->out_cancelled = out_id != 0u;
    if (button_down && d->head.has_pointer) {
        d->dead = true;
        d->dead_viewport = d->viewport;
        d->dead_pointer = d->pointer_id;
        d->dead_button = d->button;
    }
    lnv_uidrag_finish_(ui, d, &a);
    if (!outside && !held) lnv_uidrag_say_(ui, source, LNV_UI_STR_DRAG_CANCELLED, 0u, 0u);
    if (outside && out_id != 0u && d->host.cancel != NULL) d->host.cancel(d->host.user, out_id);
}

/* `p` has been dropped at `target`, or `things` of another program have been (`p` NULL): users of a screen reader hear of it. */
static void lnv_uidrag_dropped_(LnvUi *ui, LnvNode target, const LnvUiDragPayload_ *p, const LnvUiDropped_ *done, uint32_t things)
{
    if (ui->motion != NULL && done->row != LNV_LIST_NO_INDEX) lnv_uidrag_mot_dropped_(ui, target, p, done->row, things);
    if (p != NULL && done->row != LNV_LIST_NO_INDEX) lnv_uidrag_moved_rows_(ui, target, p, done->row, false);
    else lnv_uidrag_say_(ui, target, LNV_UI_STR_DRAG_DROPPED, things > 0u ? things : 1u, 0u);
}

/* The pointer has been let go inside. */
static void lnv_uidrag_let_go_(LnvUi *ui, LnvUiDrag_ *d)
{
    LnvDragFinishEventArgs a;
    LnvUiDragPayload_ *p = d->own;
    LnvNode source = p->source, target;
    const LnvUiDropAsk_ *e;
    LnvUiDropped_ done;
    uint32_t serial = d->serial;
    bool stays = false;
    p->refs++;
    if (!d->rows_lost) (void)lnv_uidrag_look_(ui, d, true); /* what is there now, not what was there in the last frame */
    if (d->serial != serial || d->rows_lost) { /* also in a handler just now; this update cancels it at its end */
        lnv_uidrag_payload_release_(p);
        return;
    }
    a = lnv_uidrag_end_args_(d);
    target = d->target;
    memset(&done, 0, sizeof(done));
    e = lnv_uidrag_ask_of_(d, target);
    stays = lnv_uidrag_drop_stays_(ui, lnv_ui_get_node_(ui, target), p, e);
    if (stays) {
        /* Nothing changes: the control gets onDragLeave. */
    } else if (target.id != 0u) {
        d->stage = LNV_UIDRAG_DROPPING_;
        d->end = a; /* if a handler destroys the source, it hears that nothing was done: then it deletes nothing */
        done = lnv_uidrag_deliver_(ui, d, NULL);
        if (d->serial != serial) {
            lnv_uidrag_payload_release_(p);
            return;
        }
        a.action = done.action;
        a.remove_source = done.action == LNV_DRAG_ACTION_MOVE && !done.on_source;
    } else {
        a.outside = d->outside;
    }
    d->end = a;
    if (done.action != LNV_DRAG_ACTION_NONE) lnv_uidrag_dropped_(ui, target, p, &done, p->shown);
    else if (!stays) lnv_uidrag_say_(ui, source, LNV_UI_STR_DRAG_REFUSED, 0u, 0u);
    if (d->serial == serial) lnv_uidrag_finish_(ui, d, &a);
    lnv_uidrag_payload_release_(p);
}

/* ==== The pointer and the keys =============================================================== */

static void lnv_uidrag_hover_(LnvUi *ui, LnvViewportId viewport, const LnvEvent *ev)
{
    LnvVec2 pt = lnv_vec2(ev->u.pointer.x, ev->u.pointer.y);
    if (!lnv_ui_viewport_exists_(ui, viewport)) return;
    lnv_uiev_pointer_at_(ui, viewport, &ev->u.pointer);
    lnv_uiev_update_hover_(ui, lnv_uiev_hit_test_viewport_(ui, viewport, pt), ev->timestamp_ns, pt, ev);
}

/* The drag that this UI has started comes over it. One of the system may be there: that leaves first, and then a handler
 * may have ended the one that comes: false. */
static bool lnv_uidrag_come_in_(LnvUi *ui, LnvUiDrag_ *d)
{
    uint32_t serial = d->serial;
    d->stage = LNV_UIDRAG_INSIDE_;
    lnv_uidrag_leave_(ui, d);
    if (d->serial != serial) return false;
    d->pos = d->at;
    d->mods = d->keys;
    lnv_uidrag_enter_(ui, d, d->own, d->viewport, d->own->allowed);
    return true;
}

/* Whether the user sees at the pointer what is there in this viewport. If another window lies over it, no control gets the drag, also if
 * the drag cannot leave: nobody would know where it went. */
static void lnv_uidrag_look_above_(const LnvUi *ui, LnvUiDrag_ *d)
{
    bool ours = false;
    const bool other = d->covered != NULL && d->covered(d->host.user, d->viewport, d->at, &ours);
    d->inside = lnv_uidrag_in_viewport_(ui, d->viewport, d->at);
    d->under = d->inside && other;
    d->outside = other ? !ours : (!d->inside && !ours);
}

/* false: the drag has ended. */
static bool lnv_uidrag_moved_(LnvUi *ui, LnvUiDrag_ *d)
{
    lnv_uidrag_look_above_(ui, d);
    if (d->stage == LNV_UIDRAG_HELD_) {
        float dx = d->at.x - d->down.x, dy = d->at.y - d->down.y;
        if (sqrtf(dx * dx + dy * dy) <= lnv_uiev_drag_threshold_(ui, d->pointer_type)) return true;
        d->long_press.id = 0u;
        if (!lnv_uidrag_come_in_(ui, d)) return false;
    }
    d->pos = d->at;
    d->mods = d->keys;
    if (d->head.has_pointer && d->has_host && !d->no_out && (d->flags & LNV_UI_DRAG_STAY_INSIDE) == 0u &&
        lnv_uidrag_now_(ui) >= d->out_again_ns) {
        d->stage = d->inside && !d->under ? LNV_UIDRAG_INSIDE_ : LNV_UIDRAG_WANT_OUT_;
    }
    return true;
}

static bool lnv_uidrag_is_other_button_(LnvPointerButton want, LnvPointerButton got)
{
    LnvPointerButton target = (want != LNV_BUTTON_NONE) ? want : LNV_BUTTON_LEFT;
    return got != target && got != LNV_BUTTON_NONE;
}

static bool lnv_uidrag_event_(LnvUi *ui, LnvViewportId viewport, const LnvEvent *ev)
{
    LnvUiDrag_ *d = lnv_uidrag_get_(ui);
    bool press = ev->type == LNV_EVENT_POINTER_DOWN || ev->type == LNV_EVENT_POINTER_UP;
    bool pointer = press || ev->type == LNV_EVENT_POINTER_MOVE || ev->type == LNV_EVENT_POINTER_CANCEL;

    if (pointer) {
        d->keys = lnv_uiev_normalize_mods_(ev->u.pointer.mods);
        if (ev->u.pointer.buttons != 0u) d->tells_buttons = true;
    }
    if (ev->type == LNV_EVENT_KEY_DOWN || ev->type == LNV_EVENT_KEY_UP) d->keys = lnv_uiev_normalize_mods_(ev->u.key.mods);
    if (pointer && d->dead && viewport == d->dead_viewport && ev->u.pointer.pointer_id == d->dead_pointer) {
        LnvPointerButton db = (d->dead_button != LNV_BUTTON_NONE) ? d->dead_button : LNV_BUTTON_LEFT;
        bool dead_other = press && lnv_uidrag_is_other_button_(d->dead_button, ev->u.pointer.button);
        if (ev->type == LNV_EVENT_POINTER_MOVE && d->tells_buttons &&
            (ev->u.pointer.buttons == 0u || (ev->u.pointer.buttons & LNV_BUTTON_MASK(db)) == 0u) &&
            ev->u.pointer.pointer_type == LNV_POINTER_MOUSE) {
            d->dead = false; /* it was let go where nobody told us, over another window perhaps */
            return false;
        }
        if (ev->type == LNV_EVENT_POINTER_MOVE || dead_other) return true;
        d->dead = false;
        if (ev->type == LNV_EVENT_POINTER_DOWN) return false; /* the same */
        if (ev->type == LNV_EVENT_POINTER_UP) lnv_uidrag_hover_(ui, viewport, ev);
        return true;
    }
    if (d->own == NULL || !d->head.has_pointer) return false;

    if (pointer) {
        if (viewport != d->viewport || ev->u.pointer.pointer_id != d->pointer_id) return false; /* another finger */
        if (press && lnv_uidrag_is_other_button_(d->button, ev->u.pointer.button)) return true;
        if (ev->type == LNV_EVENT_POINTER_CANCEL || ev->type == LNV_EVENT_POINTER_DOWN) {
            lnv_uidrag_cancel_(ui, d, false);
            return ev->type == LNV_EVENT_POINTER_CANCEL;
        }
        d->at = lnv_vec2(ev->u.pointer.x, ev->u.pointer.y);
        lnv_uiev_pointer_at_(ui, viewport, &ev->u.pointer);
        ui->pointer_inside = false; /* until the button is up, below */
        if (ev->type == LNV_EVENT_POINTER_UP) d->head.has_pointer = false; /* whoever cancels it now: no button is down */
        if (lnv_uidrag_moved_(ui, d) && ev->type == LNV_EVENT_POINTER_UP) {
            if (d->stage == LNV_UIDRAG_HELD_) { /* lifted and put back: that was a long press after all */
                LnvNode node = d->long_press;
                LnvClickEventArgs press_args = d->press;
                lnv_uidrag_cancel_(ui, d, false);
                if (node.id != 0u && lnv_ui_get_node_(ui, node) != NULL) {
                    (void)lnv_uiev_dispatch_internal_(ui, node, LNV_UI_EVENT_LONG_PRESS, LNV_ROUTING_BUBBLE, ev->timestamp_ns,
                                                      true, lnv_vec2(ev->u.pointer.x, ev->u.pointer.y), NULL, &press_args);
                }
            } else {
                lnv_uidrag_let_go_(ui, d);
            }
        }
        if (ev->type == LNV_EVENT_POINTER_UP) lnv_uidrag_hover_(ui, viewport, ev);
        return true;
    }

    switch (ev->type) {
    case LNV_EVENT_KEY_DOWN:
    case LNV_EVENT_KEY_UP:
        if (d->over && !d->system) d->mods = d->keys;
        if (ev->type == LNV_EVENT_KEY_DOWN && ev->u.key.key == LNV_KEY_ESCAPE) {
            ui->suppress_repeat_key_active = true; /* or the dialog behind it goes as well while the key is held */
            ui->suppress_repeat_key = LNV_KEY_ESCAPE;
            lnv_uidrag_cancel_(ui, d, true);
            return true;
        }
        return false;
    case LNV_EVENT_WINDOW_FOCUS_LOST:
        if (viewport == d->viewport) lnv_uidrag_cancel_(ui, d, true);
        return false;
    default:
        return false;
    }
}

/* Built-in widgets that do something of their own with the movement when they hold the pointer, and classes that extend one. (One
 * that is derived from it and does not extend it has none of its behaviour; it is asked like any other.) */
static bool lnv_uidrag_is_busy_(const LnvUi *ui, const LnvUiPointerTrack_ *tr)
{
    const LnvUiNode_ *n = tr->held ? lnv_ui_get_node_(ui, tr->capture_node) : NULL;
    switch (lnv_ui_kind_(ui, n)) {
    case LNV_WIDGET_SLIDER:
    case LNV_WIDGET_SPLIT_VIEW:
    case LNV_WIDGET_TABLE_VIEW: /* its header; the rows do not hold the pointer */
    case LNV_WIDGET_DOCK_SPACE:
    case LNV_WIDGET_TEXT_FIELD:
    case LNV_WIDGET_TEXT_AREA:
    case LNV_WIDGET_RICH_TEXT:
    case LNV_WIDGET_PROPERTY_GRID:
    case LNV_WIDGET_COMMAND_PALETTE:
    case LNV_WIDGET_COLOR_PICKER:
        return true;
    default:
        return false;
    }
}

/* Code of the application has run: `tr` is still the press that it `was`. */
static bool lnv_uidrag_is_pressed_(const LnvUi *ui, const LnvUiPointerTrack_ *tr, const LnvUiPointerTrack_ *was)
{
    return tr->active && tr->pressed && tr->pointer_id == was->pointer_id && tr->viewport == was->viewport &&
           lnv_ui_get_node_(ui, tr->capture_node) != NULL;
}

static bool lnv_uidrag_prepare_(LnvUi *ui, LnvUiPointerTrack_ *tr, int64_t now_ns)
{
    LnvUiDrag_ *d = lnv_uidrag_get_(ui);
    LnvUiPointerTrack_ was = *tr;
    LnvNode node = tr->pressed_node.id != 0u ? tr->pressed_node : tr->capture_node;
    const LnvNode text = lnv_uidrag_held_text_(ui, tr);
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvDragPrepareEventArgs a;
    LnvDragItems items;
    LnvVec buf;
    LnvNode list;
    uint32_t serial = d->serial;
    bool handled, pressed;
    if (d->own != NULL || n == NULL || tr->long_handled || (text.id == 0u && lnv_uidrag_is_busy_(ui, tr))) return false;
    if (tr->button != LNV_BUTTON_LEFT && tr->button != LNV_BUTTON_NONE) return false;
    lnv_uidrag_take_in_(ui, NULL);
    lnv_ui_flush_deferred_destroys_(ui); /* calls the application, too: not between looking up the rows and the handler */
    n = lnv_ui_get_node_(ui, node);
    if (d->own != NULL || d->serial != serial || !lnv_uidrag_is_pressed_(ui, tr, &was)) return true;
    if (n == NULL) return false;
    lnv_vec_init(&buf, ui->alloc, sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    (void)lnv_uidrag_find_items_(ui, node, node, tr->down_pos, text.id == 0u, &buf, &items, NULL);
    /* It takes the drag if nobody inside of it does; so does selected text, whatever is around it. */
    list = text.id != 0u ? text : lnv_uidrag_reorder_list_(ui, node, tr->down_pos);
    if (ui->zoom != NULL && text.id == 0u) { /* a map in a card, or in a row: that is moved, and not what is around it */
        const LnvNode map = ui->zoom->hooks->waits(ui, tr);
        if (map.id != 0u) list = map; /* (a list in the map has taken the press, and nothing waits) */
    }
    memset(&a, 0, sizeof(a));
    a.size = (uint32_t)sizeof(a);
    a.pointer = tr->pointer_type;
    a.items = &items;
    d->preparing = tr;
    handled = lnv_uiev_dispatch_up_to_(ui, node, list, LNV_UI_EVENT_DRAG_PREPARE, LNV_ROUTING_BUBBLE, now_ns, true,
                                       tr->down_pos, NULL, &a);
    lnv_vec_destroy(&buf);
    pressed = lnv_uidrag_is_pressed_(ui, tr, &was); /* a handler may have destroyed it */
    if (text.id != 0u) {
        if (!handled && pressed && lnv_uidrag_held_text_(ui, tr).id == text.id) lnv_uidrag_start_text_(ui, d, text);
    } else if (list.id != 0u && !handled && pressed && lnv_uidrag_reorder_list_(ui, node, tr->down_pos).id == list.id) {
        LnvUiDragDesc desc = lnv_ui_drag_desc_default();
        desc.allowed = LNV_DRAG_ACTION_MOVE;
        desc.flags = LNV_UI_DRAG_STAY_INSIDE;
        if (lnv_uidrag_rows_(ui, lnv_ui_get_node_(ui, list))->bar != NULL) desc.flags |= LNV_UI_DRAG_NO_PREVIEW; /* a tab moves itself */
        d->by_list = true;
        (void)lnv_ui_start_drag(ui, list, &desc);
    }
    d->preparing = NULL;
    return d->own != NULL || d->serial != serial || !pressed;
}

/* ==== Every update =========================================================================== */

static void lnv_uidrag_step_(LnvUi *ui)
{
    LnvUiDrag_ *d = lnv_uidrag_get_(ui);
    if (d->head.has_pointer && !lnv_ui_viewport_exists_(ui, d->viewport)) lnv_uidrag_cancel_(ui, d, false);
    /* They may be there again, or a tree, which looks only when it is asked, does not know yet that they have gone. */
    if (d->rows_lost || (d->own != NULL && d->own->tree != NULL)) lnv_uidrag_take_in_(ui, NULL);
    if (d->rows_lost || (d->own != NULL && !d->head.has_pointer && d->stage != LNV_UIDRAG_OUTSIDE_ &&
                         d->stage != LNV_UIDRAG_WANT_OUT_ && d->stage != LNV_UIDRAG_DROPPING_)) {
        lnv_uidrag_cancel_(ui, d, true);
    }
    if (d->out_again_ns != 0 && lnv_uidrag_now_(ui) >= d->out_again_ns) {
        d->out_again_ns = 0;
        (void)lnv_uidrag_moved_(ui, d); /* if the pointer is still outside */
    }
    if (d->over) {
        uint32_t serial = d->over_serial;
        lnv_uidrag_scroll_(ui, d);
        if (d->over_serial == serial) lnv_uidrag_spring_(ui, d);
        if (d->over_serial == serial) (void)lnv_uidrag_look_(ui, d, true);
    }
    if (d->own != NULL) lnv_uidrag_lift_(ui, d);
    if (d->own != NULL && d->head.has_pointer) {
        bool nowhere = d->target.id == 0u && ((d->flags & LNV_UI_DRAG_NO_PREVIEW) != 0u || d->under ||
                                              !lnv_uidrag_in_viewport_(ui, d->viewport, d->at));
        /* Nothing has been lifted yet, or the system shows it from now on. */
        if (d->stage == LNV_UIDRAG_HELD_ || d->stage == LNV_UIDRAG_WANT_OUT_) nowhere = false;
        lnv_uiev_set_cursor_(ui, nowhere ? LNV_CURSOR_NOT_ALLOWED : LNV_CURSOR_DEFAULT);
    }
}

static void lnv_uidrag_hand_over_(LnvUi *ui, LnvUiDrag_ *d)
{
    LnvUiDragPayload_ *p = d->own;
    uint32_t serial = d->serial;
    LnvDataOffer offer = lnv_data_offer_default();
    /* If moving is all there is and other programs must not, they get nothing, but the drag still has to be able to go to our other windows:
     * they ask the content itself what is allowed. */
    const LnvDragAction others = p->others;
    const bool shows = others != LNV_DRAG_ACTION_NONE && p->type_count > 0u;
    LnvResult r;
    d->stage = LNV_UIDRAG_OUTSIDE_;
    lnv_uidrag_leave_(ui, d);
    if (d->serial != serial) return;
    d->head.has_pointer = false;
    d->out_again_ns = 0;
    offer.types = shows ? p->types : lnv_uidrag_private_types_;
    offer.type_count = shows ? p->type_count : 1u;
    offer.provide = lnv_uidrag_offer_provide_;
    offer.release = lnv_uidrag_offer_release_;
    if (shows && p->offer.make_files != NULL) offer.make_files = lnv_uidrag_offer_make_files_;
    offer.user = p;
    p->refs += 2u; /* one for the host, one for this function */
    /* host.start may update, draw and call lnv_ui_drop_input before returning (Windows modal drag loop), but must not destroy ui. */
    (void)lnv_ui_end_call_(ui, LNV_OK);
    if (d->serial != serial) {
        /* Reclaiming deferred destroys inside end_call_ ended this drag (e.g. a fini destroyed the source); do not start a host drag. */
        (void)lnv_ui_begin_call_(ui);
        p->refs--;
        lnv_uidrag_payload_release_(p);
        return;
    }
    ui->no_destroy_depth++;
    r = d->host.start(d->host.user, d->viewport, &offer, others != LNV_DRAG_ACTION_NONE ? others : LNV_DRAG_ACTION_COPY, p, &p->out_id);
    ui->no_destroy_depth--;
    (void)lnv_ui_begin_call_(ui);
    if (r != LNV_OK) p->refs--;
    if (d->serial != serial) { /* over already: the source is gone, or the program has cancelled it */
        if (r == LNV_OK && !p->out_cancelled && p->dropped == LNV_DRAG_ACTION_NONE && d->host.cancel != NULL) {
            d->host.cancel(d->host.user, p->out_id);
        }
    } else if (r != LNV_OK) {
        p->out_id = 0u;
        if (r == LNV_ERR_BUSY) d->out_again_ns = lnv_ui_deadline_add_(lnv_uidrag_now_(ui), LNV_UIDRAG_OUT_AGAIN_NS_);
        else d->no_out = true;
        d->head.has_pointer = true;
        (void)lnv_uidrag_come_in_(ui, d);
    }
    lnv_uidrag_payload_release_(p);
}

static void lnv_uidrag_after_update_(LnvUi *ui, LnvUiDrag_ *d)
{
    uint32_t serial = d->serial;
    if (d->own != NULL && d->head.has_pointer && (d->flags & LNV_UI_DRAG_NO_PREVIEW) == 0u) {
        lnv_uidrag_layout_preview_(ui, d);
        if (d->want_prepare && d->stage != LNV_UIDRAG_HELD_) {
            d->want_prepare = false;
            d->host.prepare(d->host.user, d->viewport);
            if (d->serial != serial) return;
        }
    }
    if (d->stage == LNV_UIDRAG_WANT_OUT_) {
        lnv_uidrag_hand_over_(ui, d);
        return;
    }
    d->look_again = d->over && lnv_uidrag_look_(ui, d, false);
}

static void lnv_uidrag_updated_(LnvUi *ui)
{
    LnvUiDrag_ *d = lnv_uidrag_get_(ui);
    if (d->own == NULL && !d->over && d->owed == NULL) return;
    if (lnv_ui_begin_call_(ui) != LNV_OK) return;
    if (d->owed != NULL) lnv_uidrag_text_back_(ui, d);
    lnv_uidrag_after_update_(ui, d);
    (void)lnv_ui_end_call_(ui, LNV_OK); /* flushes what delegates and handlers have destroyed in there */
}

static bool lnv_uidrag_needs_frame_(const LnvUi *ui, int64_t *io_deadline_ns)
{
    const LnvUiDrag_ *d = lnv_uidrag_get_(ui);
    size_t i;
    if ((d->own != NULL && (d->rows_lost || (!d->head.has_pointer && d->stage != LNV_UIDRAG_OUTSIDE_ &&
                                             d->stage != LNV_UIDRAG_WANT_OUT_ && d->stage != LNV_UIDRAG_DROPPING_))) ||
        d->owed != NULL) {
        return true;
    }
    if (d->out_again_ns != 0 && d->out_again_ns < *io_deadline_ns) *io_deadline_ns = d->out_again_ns;
    if (!d->over) return false;
    if (d->look_again || d->scrolling || lnv_uidrag_is_gone_(ui, d)) return true;
    for (i = 0u; i < d->asks.count; ++i) {
        const LnvUiDropAsk_ *e = LNV_VEC_AT(&d->asks, LnvUiDropAsk_, i);
        int64_t due = lnv_ui_deadline_add_(e->since_ns, LNV_UIDRAG_DWELL_NS_);
        if (!e->dwelt && due < *io_deadline_ns) *io_deadline_ns = due;
    }
    if (d->spring_what != 0u && d->spring_ns != INT64_MAX) {
        int64_t due = lnv_ui_deadline_add_(d->spring_ns, LNV_UIDRAG_DWELL_NS_);
        if (due < *io_deadline_ns) *io_deadline_ns = due;
    }
    return false;
}

static void lnv_uidrag_node_leaving_(LnvUi *ui, LnvNode node)
{
    LnvUiDrag_ *d = lnv_uidrag_get_(ui);
    if (node.id == ui->root.id || d->own == NULL) return; /* the root cannot be destroyed */
    if (lnv_ui_begin_call_(ui) != LNV_OK) return;
    /* Its onDragFinish can begin again, with another pointer that is down. */
    while (d->own != NULL && lnv_uiev_is_ancestor_ext_(ui, node, d->own->source)) {
        if (d->stage >= LNV_UIDRAG_DROPPING_) {
            lnv_uidrag_tell_source_(ui, d);
        } else {
            lnv_uidrag_cancel_(ui, d, true);
        }
    }
    (void)lnv_ui_end_call_(ui, LNV_OK);
}

static void lnv_uidrag_destroy_(LnvUi *ui)
{
    LnvUiDrag_ *d = lnv_uidrag_get_(ui);
    d->closing = true;
    (void)lnv_ui_begin_call_(ui);
    lnv_uidrag_cancel_(ui, d, false);
    lnv_uidrag_leave_(ui, d);
    lnv_uidrag_untake_(d);
    if (d->owed != NULL) lnv_uidrag_payload_release_(d->owed);
    (void)lnv_ui_end_call_(ui, LNV_OK);
    lnv_vec_destroy(&d->parts);
    lnv_w_text_cache_fini_(ui, &d->count_text);
    lnv_vec_destroy(&d->asks);
    lnv_vec_destroy(&d->foreign_text);
    lnv_strbuf_destroy(&d->buf);
    ui->drag = NULL;
    lnv_free(ui->alloc, d, sizeof(*d), LNV_ALIGNOF(LnvUiDrag_));
}

static const LnvUiDragHooks_ lnv_uidrag_hooks_ = {
    lnv_uidrag_event_,       lnv_uidrag_hook_pressed_, lnv_uidrag_prepare_, lnv_uidrag_step_, lnv_uidrag_updated_,
    lnv_uidrag_needs_frame_, lnv_uidrag_node_leaving_, lnv_uidrag_draw_,    lnv_uidrag_destroy_, lnv_uidrag_hook_has_row_,
    lnv_uidrag_hook_changed_, lnv_uidrag_hook_nodes_, lnv_uidrag_hook_unmake_, lnv_uidrag_hook_move_, lnv_uidrag_hook_key_,
    lnv_uidrag_hook_shift_, lnv_uidrag_hook_text_event_
};

/* ==== Public functions ======================================================================= */

LnvResult lnv_ui_enable_drag_drop(LnvUi *ui, const LnvUiDragHost *host)
{
    LnvUiDrag_ *d;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_enable_drag_drop");
    if (r != LNV_OK) return r;
    if (ui->drag != NULL) return lnv_ui_fail_(ui, LNV_ERR_ALREADY_EXISTS, "lnv_ui_enable_drag_drop: it is on already");
    if (host != NULL && (host->size < sizeof(LnvUiDragHost) || host->start == NULL)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_enable_drag_drop: the host has no `start`");
    }
    d = (LnvUiDrag_ *)lnv_alloc(ui->alloc, sizeof(*d), LNV_ALIGNOF(LnvUiDrag_));
    if (d == NULL) return lnv_ui_fail_(ui, LNV_ERR_OUT_OF_MEMORY, "lnv_ui_enable_drag_drop: out of memory");
    memset(d, 0, sizeof(*d));
    d->head.hooks = &lnv_uidrag_hooks_;
    d->head.source_opacity = 1.0f;
    d->head.lift_row = LNV_LIST_NO_INDEX;
    d->only = UINT32_MAX;
    if (host != NULL) {
        d->host = *host;
        d->has_host = true;
    }
    lnv_vec_init(&d->asks, ui->alloc, sizeof(LnvUiDropAsk_), LNV_ALIGNOF(LnvUiDropAsk_));
    lnv_vec_init(&d->foreign_text, ui->alloc, 1u, 1u);
    lnv_vec_init(&d->parts, ui->alloc, sizeof(LnvUiRowPart_), LNV_ALIGNOF(LnvUiRowPart_));
    lnv_strbuf_init(&d->buf, ui->alloc);
    r = lnv_vec_reserve(&d->asks, 8u);
    if (r != LNV_OK) {
        lnv_vec_destroy(&d->asks);
        lnv_free(ui->alloc, d, sizeof(*d), LNV_ALIGNOF(LnvUiDrag_));
        return lnv_ui_fail_(ui, r, "lnv_ui_enable_drag_drop: out of memory");
    }
    ui->drag = &d->head;
    return LNV_OK;
}

void lnv_uidrag_set_covered_for_app_(LnvUi *ui, bool (*fn)(void *user, LnvViewportId viewport, LnvVec2 at, bool *out_ours))
{
    lnv_uidrag_get_(ui)->covered = fn;
}

/* The pointer that has pressed `source`: the latest one if there are several, and any other one if there is none. */
LnvUiPointerTrack_ *lnv_uidrag_pressed_(LnvUi *ui, LnvNode source)
{
    LnvUiPointerTrack_ *best = NULL;
    bool best_on = false;
    uint32_t i;
    for (i = 0u; i < LNV_UI_MAX_ACTIVE_POINTERS; ++i) {
        LnvUiPointerTrack_ *tr = &ui->pointers[i];
        bool on;
        if (!tr->active || !tr->pressed) continue;
        on = lnv_uiev_is_ancestor_ext_(ui, source, tr->pressed_node);
        if (best == NULL || (on && !best_on) || (on == best_on && tr->down_time_ns > best->down_time_ns)) {
            best = tr;
            best_on = on;
        }
    }
    return best;
}

/* Whether a drag of `source` can begin now, and with which pointer. */
static LnvResult lnv_uidrag_can_start_(LnvUi *ui, const LnvUiDrag_ *d, LnvNode source, const LnvUiDragDesc *desc,
                                       LnvUiPointerTrack_ **out)
{
    const char *fn = "lnv_ui_start_drag";
    if (lnv_ui_get_node_(ui, source) == NULL || lnv_ui_node_in_teardown_(ui, source) || (desc->preview.id != 0u && lnv_ui_get_node_(ui, desc->preview) == NULL)) {
        return lnv_ui_fail_(ui, LNV_ERR_STALE_HANDLE, "%s: the source or the preview does not exist", fn);
    }
    if (d->own != NULL) return lnv_ui_fail_(ui, LNV_ERR_BUSY, "%s: another drag is running", fn);
    if (d->closing) return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "%s: the UI is being destroyed", fn);
    *out = d->preparing != NULL && d->preparing->pressed ? d->preparing : lnv_uidrag_pressed_(ui, source);
    if (*out == NULL) return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "%s: no pointer is down", fn);
    return LNV_OK;
}

static LnvResult lnv_uidrag_start_(LnvUi *ui, LnvNode source, const LnvUiDragDesc *desc)
{
    const char *fn = "lnv_ui_start_drag";
    LnvUiDrag_ *d;
    LnvUiPointerTrack_ *tr = NULL;
    LnvUiPointerTrack_ was;
    LnvUiDragPayload_ *p = NULL;
    LnvUiNode_ *n;
    LnvDragItems items;
    LnvVec buf;
    uint32_t row;
    bool by_list, by_text, told = true;
    LnvResult r;
    if (desc->size < sizeof(LnvUiDragDesc) || desc->allowed == 0u ||
        (desc->allowed & ~(LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE | LNV_DRAG_ACTION_LINK)) != 0u ||
        (desc->flags & ~(LNV_UI_DRAG_STAY_INSIDE | LNV_UI_DRAG_NO_PREVIEW | LNV_UI_DRAG_MOVE_OUT)) != 0u ||
        (desc->file_count > 0u && desc->files == NULL) || isinf(desc->hotspot.x) || isinf(desc->hotspot.y)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: invalid descriptor", fn);
    }
    d = lnv_uidrag_get_(ui);
    if (d == NULL) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "%s: call lnv_app_enable_drag_drop or lnv_ui_enable_drag_drop first", fn);
    }
    by_list = d->by_list;
    by_text = d->by_text;
    d->by_list = d->by_text = false; /* a handler that runs in here can begin a drag of its own */
    r = lnv_uidrag_can_start_(ui, d, source, desc, &tr);
    if (r == LNV_OK) {
        lnv_uidrag_leave_(ui, d); /* one of the system that has not said good-bye: its handlers can do anything */
        lnv_uidrag_take_in_(ui, NULL);
        told = lnv_uidrag_is_told_(ui, source);
        r = lnv_uidrag_can_start_(ui, d, source, desc, &tr);
    }
    if (r != LNV_OK) return r;
    if (!told || lnv_uidrag_is_behind_(ui, source)) {
        return by_list ? LNV_ERR_BUSY : lnv_ui_fail_(ui, LNV_ERR_BUSY, "%s: the list has not taken in a change of its model yet", fn);
    }
    was = *tr;
    lnv_vec_init(&buf, ui->alloc, sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    r = lnv_uidrag_find_items_(ui, source, was.pressed_node, was.down_pos, false, &buf, &items, &row);
    if (by_list && items.count == 0u) { /* the row has gone while the model was asked */
        lnv_vec_destroy(&buf);
        return r;
    }
    if (r == LNV_OK) r = lnv_uidrag_payload_create_(ui, source, &items, desc, &p);
    else (void)lnv_ui_fail_(ui, r, "%s: out of memory", fn);
    lnv_vec_destroy(&buf);
    if (r != LNV_OK) return r;

    /* From here on it cannot fail, and no handler has run since the last check. */
    n = lnv_ui_get_node_(ui, source);
    d->own = p;
    p->by_text = by_text;
    d->flags = desc->flags;
    d->viewport = was.viewport;
    d->pointer_id = was.pointer_id;
    d->pointer_type = was.pointer_type;
    d->button = was.button;
    d->down = was.down_pos;
    d->at = was.last_pos;
    d->preview = desc->preview;
    d->hotspot = desc->hotspot;
    if (isnan(d->hotspot.x) || isnan(d->hotspot.y)) {
        d->hotspot = lnv_uiev_vp_to_local_(ui, n, was.down_pos);
    }
    d->parts_made = false;
    lnv_uidrag_begin_rows_(ui, d, row);
    if (row != LNV_LIST_NO_INDEX) {
        const LnvUiRowsHooks_ *hooks = lnv_uidrag_rows_(ui, n);
        d->head.rows_of = source;
        lnv_ui_mark_node_dirty_handle_(ui, source, LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
        if (hooks != NULL && desc->preview.id == 0u && (isnan(desc->hotspot.x) || isnan(desc->hotspot.y)) &&
            d->pressed_row != LNV_LIST_NO_INDEX) { /* in the row, not in the list */
            LnvVec2 at = lnv_uidrag_origin_(ui, n, hooks, d->pressed_row);
            d->hotspot = lnv_vec2(d->hotspot.x - at.x, d->hotspot.y - at.y);
        }
    }
    d->no_out = false;
    d->want_prepare = d->has_host && d->host.prepare != NULL && (desc->flags & LNV_UI_DRAG_STAY_INSIDE) == 0u;
    d->dead = false;
    d->long_press.id = 0u;
    d->head.has_pointer = true;
    d->head.taken++;
    if (was.pointer_type == LNV_POINTER_TOUCH && !was.dragging) {
        d->stage = LNV_UIDRAG_HELD_;
        if (d->preparing != NULL) { /* else the application has started it in onLongPress itself */
            d->long_press = was.capture_node;
            d->press.button = was.button;
            d->press.clicks = was.clicks;
            d->press.mods = was.mods;
        }
    } else {
        (void)lnv_uidrag_come_in_(ui, d);
        (void)lnv_uidrag_moved_(ui, d); /* it can be outside already */
    }
    d->head.source_opacity = lnv_w_theme_float_(ui, n, "drag.sourceOpacity", 0.5f);
    if (p->items.count == 0u && !by_text) lnv_uiev_set_managed_state_(ui, n, LNV_STATE_DRAGGED, true);

    /* The controls let go of the pointer. */
    lnv_uiev_clear_pointer_(ui, tr);
    {
        LnvEvent ev;
        LnvDragEventArgs da;
        LnvNode none = { 0u };
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_CANCEL;
        ev.timestamp_ns = lnv_uidrag_now_(ui);
        ev.u.pointer.pointer_type = was.pointer_type;
        ev.u.pointer.pointer_id = was.pointer_id;
        ev.u.pointer.x = was.last_pos.x;
        ev.u.pointer.y = was.last_pos.y;
        ev.u.pointer.mods = was.mods;
        da.start = was.down_pos;
        da.current = was.last_pos;
        da.delta = lnv_vec2(da.current.x - da.start.x, da.current.y - da.start.y);
        da.pointer_type = was.pointer_type;
        da.pointer_id = was.pointer_id;
        lnv_uiev_update_hover_(ui, none, ev.timestamp_ns, was.last_pos, &ev);
        ui->pointer_inside = false;
        if (lnv_ui_get_node_(ui, was.capture_node) != NULL && was.touch.mode == LNV_UITOUCH_TOLD_) {
            (void)lnv_uiev_dispatch_internal_(ui, was.capture_node, LNV_UI_EVENT_POINTER_CANCEL, LNV_ROUTING_TUNNEL_BUBBLE,
                                              ev.timestamp_ns, true, was.last_pos, &ev, NULL);
        }
        if (was.dragging && lnv_ui_get_node_(ui, was.capture_node) != NULL) {
            (void)lnv_uiev_dispatch_internal_(ui, was.capture_node, LNV_UI_EVENT_DRAG_END, LNV_ROUTING_BUBBLE,
                                              ev.timestamp_ns, true, was.last_pos, &ev, &da);
        }
    }
    return LNV_OK;
}

LnvResult lnv_ui_start_drag(LnvUi *ui, LnvNode source, const LnvUiDragDesc *desc)
{
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && desc != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_start_drag");
    if (r != LNV_OK) return r;
    r = lnv_ui_begin_call_(ui);
    if (r != LNV_OK) return r;
    return lnv_ui_end_call_(ui, lnv_uidrag_start_(ui, source, desc));
}

LnvResult lnv_ui_cancel_drag(LnvUi *ui)
{
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_cancel_drag");
    if (r != LNV_OK) return r;
    r = lnv_ui_begin_call_(ui);
    if (r != LNV_OK) return r;
    if (ui->drag != NULL) {
        LnvUiDrag_ *d = lnv_uidrag_get_(ui);
        if (d->own == NULL || d->own->dropped == LNV_DRAG_ACTION_NONE) lnv_uidrag_cancel_(ui, d, true);
    }
    return lnv_ui_end_call_(ui, LNV_OK);
}

LnvResult lnv_ui_drag_out_finished(LnvUi *ui, const LnvDragOutEventData *end)
{
    LnvUiDrag_ *d;
    LnvDragFinishEventArgs a;
    uint32_t serial;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && end != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_drag_out_finished");
    if (r != LNV_OK) return r;
    d = lnv_uidrag_get_(ui);
    if (d == NULL || d->own == NULL || d->stage != LNV_UIDRAG_OUTSIDE_ || d->own->out_id != end->drag_id) return LNV_ERR_NOT_FOUND;
    serial = d->serial;
    lnv_uidrag_take_in_(ui, NULL); /* the source is told which rows to delete */
    if (d->serial != serial) {
        lnv_ui_flush_deferred_destroys_(ui);
        return LNV_ERR_NOT_FOUND;
    }
    /* Reclaim lists destroyed during take_in_ (their unsubscribe callbacks run with callback_depth > 0 inside reclaim)
     * before reading final row numbers and dispatching onDragFinish. */
    lnv_ui_flush_deferred_destroys_(ui);
    if (d->serial != serial) return LNV_OK;
    r = lnv_ui_begin_call_(ui);
    if (r != LNV_OK) return r;
    a = lnv_uidrag_end_args_(d);
    a.position = end->dropped ? lnv_vec2(end->x, end->y) : lnv_vec2(NAN, NAN);
    a.result = end->result;
    if (d->own->dropped != LNV_DRAG_ACTION_NONE) {
        lnv_uidrag_end_dropped_(d->own, &a);
    } else if (end->accepted) {
        a.action = end->action;
        a.remove_source = end->remove_source && a.action == LNV_DRAG_ACTION_MOVE && a.result == LNV_OK &&
                          (d->flags & LNV_UI_DRAG_MOVE_OUT) != 0u;
        a.external = true;
    } else {
        a.outside = end->dropped && end->outside;
        a.cancelled = !end->dropped && end->result == LNV_OK; /* or the system does not tell that nobody wanted it */
    }
    lnv_uidrag_finish_(ui, d, &a);
    return lnv_ui_end_call_(ui, LNV_OK);
}

/* Which of `in->types` can be types, in `d->foreign_index`. false: a drag of another program is over the UI, and it had
 * others. */
static bool lnv_uidrag_index_types_(LnvUiDrag_ *d, const LnvDropInput *in, uint32_t *out_count)
{
    bool known = d->over && d->content == NULL, same = true;
    uint32_t i, count = 0u;
    for (i = 0u; i < in->type_count && i < LNV_TRANSFER_MAX_TYPES; ++i) {
        if (!lnv_uidrag_type_ok_(in->types[i])) continue;
        if (known) same = same && count < d->type_count && strcmp(d->foreign[count], in->types[i]) == 0;
        d->foreign_index[count++] = (uint8_t)i;
    }
    *out_count = count;
    return !known || (same && count == d->type_count);
}

static LnvResult lnv_uidrag_copy_types_(LnvUiDrag_ *d, const LnvDropInput *in, uint32_t count)
{
    uint32_t i;
    size_t at = 0u, bytes = 0u;
    for (i = 0u; i < count; ++i) bytes += strlen(in->types[d->foreign_index[i]]) + 1u;
    d->foreign_text.count = 0u;
    if (lnv_vec_reserve(&d->foreign_text, bytes) != LNV_OK) return LNV_ERR_OUT_OF_MEMORY;
    for (i = 0u; i < count; ++i) {
        const char *type = in->types[d->foreign_index[i]];
        size_t len = strlen(type) + 1u;
        char *to = (char *)d->foreign_text.data + at;
        memcpy(to, type, len);
        d->foreign[i] = to;
        at += len;
    }
    d->type_count = count;
    return LNV_OK;
}

/* `p` NULL: from another program. */
static LnvResult lnv_uidrag_check_input_(LnvUi *ui, const LnvUiDragPayload_ *p, const LnvDropInput *in)
{
    uint32_t i;
    if (!isfinite(in->position.x) || !isfinite(in->position.y) || (in->type_count > 0u && in->types == NULL) ||
        (in->data_size > 0u && in->data == NULL) || (in->file_count > 0u && in->files == NULL)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_drop_input: invalid input");
    }
    for (i = 0u; i < in->type_count && i < LNV_TRANSFER_MAX_TYPES; ++i) {
        if (in->types[i] == NULL) return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_drop_input: types[%u] is NULL", (unsigned)i);
    }
    if (in->data_size > LNV_TRANSFER_MAX_BYTES || in->file_count > LNV_TRANSFER_MAX_FILES) {
        return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "lnv_ui_drop_input: too much content");
    }
    for (i = 0u; i < in->file_count; ++i) {
        if (in->files[i] == NULL) return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_drop_input: files[%u] is NULL", (unsigned)i);
    }
    if (p == NULL && in->phase == LNV_DROP_PHASE_DROP && in->result == LNV_OK && in->type == NULL) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_drop_input: the content has no `type`");
    }
    return LNV_OK;
}

/* A drag of the system is over `viewport`, or is dropped there. `p`: its content, held by the caller; NULL: it comes from
 * another program. */
static LnvResult lnv_uidrag_input_(LnvUi *ui, LnvUiDrag_ *d, LnvUiDragPayload_ *p, LnvViewportId viewport,
                                   const LnvDropInput *in, LnvDropReply *out)
{
    uint32_t serial, type_count = 0u;
    bool same = p != NULL || lnv_uidrag_index_types_(d, in, &type_count);
    const LnvDragAction allowed = p != NULL ? p->allowed : in->allowed;     /* the system only knows what other programs may do */
    LnvResult r;
    if (d->over && (d->content != p || d->over_viewport != viewport || !same)) lnv_uidrag_leave_(ui, d);
    if (!d->over) {
        lnv_uidrag_enter_(ui, d, p, viewport, allowed);
        d->system = true;
    } else if (!d->system) {
        return LNV_OK; /* one of those handlers has begun a drag */
    }
    d->pos = in->position;
    d->mods = lnv_uiev_normalize_mods_(in->mods);
    d->allowed = allowed;
    d->asked = (allowed & ~in->allowed) == 0u ? in->proposed : LNV_DRAG_ACTION_NONE;     /* else it has chosen from too few */
    if (p == NULL) {
        /* Most of the time there is nothing to copy; a drag that has just come has none yet. */
        r = d->type_count != type_count ? lnv_uidrag_copy_types_(d, in, type_count) : LNV_OK;
        if (r != LNV_OK) {
            lnv_uidrag_leave_(ui, d);
            return lnv_ui_fail_(ui, r, "lnv_ui_drop_input: out of memory");
        }
        if (in->phase == LNV_DROP_PHASE_DROP && in->type != NULL) {
            uint32_t i;
            for (i = 0u; i < d->type_count && strcmp(d->types[i], in->type) != 0; ++i) {}
            if (i == d->type_count) {
                lnv_uidrag_leave_(ui, d);
                return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_drop_input: the content is of no type on offer");
            }
            d->only = i;
        }
    }

    serial = d->over_serial;
    (void)lnv_uidrag_look_(ui, d, true);
    if (d->over_serial != serial) return LNV_OK;
    if (d->target.id != 0u) {
        const LnvUiDropAsk_ *e = lnv_uidrag_ask_of_(d, d->target);
        if (in->phase == LNV_DROP_PHASE_DROP) {
            LnvNode target = d->target;
            LnvUiDropped_ done = lnv_uidrag_deliver_(ui, d, in);
            out->action = done.action;
            if (done.action != LNV_DRAG_ACTION_NONE) lnv_uidrag_dropped_(ui, target, p, &done, p != NULL ? p->shown : in->file_count);
            if (p != NULL) {
                p->dropped = done.action;
                p->dropped_on_source = done.on_source;
            }
        } else if (e != NULL) {
            out->action = e->action;
            if (p == NULL) {
                out->type = d->foreign_index[e->type];
            } else if (e->type < p->type_count) {
                uint32_t i;
                for (i = 0u; i < in->type_count && i < LNV_TRANSFER_MAX_TYPES; ++i) {
                    if (strcmp(in->types[i], p->types[e->type]) == 0) out->type = i;
                }
            }
        }
    } else if (in->phase == LNV_DROP_PHASE_DROP) {
        lnv_uidrag_leave_(ui, d);
    }
    return LNV_OK;
}

LnvResult lnv_ui_drop_input(LnvUi *ui, LnvViewportId viewport, const LnvDropInput *in, LnvDropReply *out)
{
    LnvUiDrag_ *d;
    LnvUiDragPayload_ *p;
    LnvResult r;
    if (out != NULL) {
        out->action = LNV_DRAG_ACTION_NONE;
        out->type = 0u;
    }
    LNV_VERIFY_ARG(ui != NULL && in != NULL && out != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_drop_input");
    if (r != LNV_OK) return r;
    d = lnv_uidrag_get_(ui);
    if (d == NULL || ui->in_update || ui->callback_depth > 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, d == NULL ? "lnv_ui_drop_input: drag and drop is not on"
                                                                : "lnv_ui_drop_input: called inside an update or a handler");
    }
    if (in->size < sizeof(LnvDropInput) || in->phase > LNV_DROP_PHASE_DROP) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_drop_input: invalid input");
    }
    if (d->over && !d->system) return LNV_OK; /* the pointer drags something of our own: there cannot be two */
    r = lnv_ui_begin_call_(ui);
    if (r != LNV_OK) return r;
    p = (LnvUiDragPayload_ *)in->session;
    if (p != NULL && p->thread_id != lnv_thread_current_id()) p = NULL; /* only its types can be used here */
    r = in->phase == LNV_DROP_PHASE_LEAVE ? LNV_OK : lnv_uidrag_check_input_(ui, p, in);
    if (r == LNV_OK && in->phase != LNV_DROP_PHASE_LEAVE && !lnv_ui_viewport_exists_(ui, viewport)) r = LNV_ERR_NOT_FOUND;
    if (in->phase == LNV_DROP_PHASE_LEAVE || (r != LNV_OK && in->phase == LNV_DROP_PHASE_DROP)) {
        lnv_uidrag_leave_(ui, d); /* the drag is over in any case, also when the window is closed already */
    } else if (r == LNV_OK) {
        if (p != NULL) p->refs++; /* a handler can end the drag, and the host can let go of it then */
        r = lnv_uidrag_input_(ui, d, p, viewport, in, out);
        if (p != NULL) lnv_uidrag_payload_release_(p);
    }
    return lnv_ui_end_call_(ui, r);
}
