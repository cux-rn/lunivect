/*
 * Lunivect UI - LnvUi lifecycle, frame protocol, posted tasks, and node tree (T2-UI-01, RFC-0011 §1–§3).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"
#include "ui_late.h"
#include "ui_machine_layout.h"

#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

LnvResult lnv_ui_fail_(const LnvUi *ui, LnvResult r, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    return lnv_context_fail(ui->ctx, r, "%s", buf);
}

LnvResult lnv_ui_enter_(const LnvUi *ui, const char *fn)
{
    if (lnv_context_check_thread(ui->ctx) != LNV_OK) {
        return lnv_context_fail(ui->ctx, LNV_ERR_WRONG_THREAD, "%s: called from wrong thread", fn);
    }
    return LNV_OK;
}

LnvResult lnv_ui_check_mutable_(const LnvUi *ui, const char *fn)
{
    LnvResult r = lnv_ui_enter_(ui, fn);
    if (r != LNV_OK) return r;
    if (ui->in_layout_depth > 0u || ui->in_draw) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "%s: cannot mutate UI tree or properties during layout or draw",
                            fn);
    }
    if (ui->read_only_depth > 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION,
                            "%s: cannot mutate UI tree or properties in a function that formats an item or counts them", fn);
    }
    return LNV_OK;
}

uint64_t lnv_ui_encode_handle_(const LnvUi *ui, uint64_t raw_handle)
{
    if (raw_handle == 0u) return 0u;
    return raw_handle ^ ((uint64_t)ui->handle_salt << 8);
}

uint64_t lnv_ui_decode_handle_(const LnvUi *ui, uint64_t pub_handle)
{
    if (pub_handle == 0u) return 0u;
    if (lnv_handle_type_tag(pub_handle) != LNV_HANDLE_TAG_UI_NODE) return 0u;
    return pub_handle ^ ((uint64_t)ui->handle_salt << 8);
}

LnvUiNode_ *lnv_ui_get_node_(const LnvUi *ui, LnvNode handle)
{
    uint64_t raw = lnv_ui_decode_handle_(ui, handle.id);
    LnvUiNode_ *n;
    if (raw == 0u) return NULL;
    n = (LnvUiNode_ *)lnv_handle_table_get(&ui->nodes, raw);
    if (n == NULL) return NULL;
    if ((n->flags & LNV_UI_NODE_FLAG_DESTROYING) != 0u &&
        (ui->motion == NULL || !ui->motion->draw_exiting || (n->layout.motion_flags & LNV_UI_MOT_EXITING) == 0u)) {
        return NULL;
    }
    return n;
}

void lnv_ui_show_child_(LnvUi *ui, LnvUiNode_ *child, bool show)
{
    if (((child->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) == 0u) == show) return;
    child->flags ^= (uint16_t)LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT;
    if (ui->motion != NULL) ui->motion->hooks->on_visibility(ui, child, (uint8_t)(show ? 1 : 0), (uint8_t)(show ? 0 : 1));
}

void lnv_ui_mark_node_dirty_(LnvUi *ui, LnvUiNode_ *n, uint32_t dirty_bits)
{
    LnvUiNode_ *cur = n;
    uint32_t up_bits = dirty_bits & (LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    if ((dirty_bits & (LNV_UI_DIRTY_STYLE | LNV_UI_DIRTY_INHERIT | LNV_UI_DIRTY_SUBTREE_STYLE)) != 0u) {
        up_bits |= LNV_UI_DIRTY_SUBTREE_STYLE;
    }
    if ((n->flags & LNV_UI_NODE_FLAG_SHARED_GRID) != 0u && (dirty_bits & LNV_UI_DIRTY_MEASURE) != 0u) {
        ui->layout_shared_dirty = true;
    }
    n->dirty |= (uint16_t)dirty_bits;
    ui->tree_dirty |= dirty_bits;
    if (ui->viewport_count > 0u) {
        if ((n->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) != 0u) {
            uint32_t vi;
            for (vi = 0u; vi < LNV_UI_MAX_VIEWPORTS; ++vi) {
                if (ui->viewports[vi].active && ui->viewports[vi].root.id == n->self_handle.id) {
                    ui->viewports[vi].dirty |= dirty_bits;
                    break;
                }
            }
        }
    }
    while (up_bits != 0u && cur->parent.id != 0u) {
        LnvUiNode_ *p = lnv_ui_get_node_(ui, cur->parent);
        if (p == NULL) break;
        if ((p->flags & LNV_UI_NODE_FLAG_SHARED_GRID) != 0u && (up_bits & LNV_UI_DIRTY_MEASURE) != 0u) {
            ui->layout_shared_dirty = true;
        }
        if (ui->viewport_count > 0u && (p->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) != 0u) {
            uint32_t vi;
            for (vi = 0u; vi < LNV_UI_MAX_VIEWPORTS; ++vi) {
                if (ui->viewports[vi].active && ui->viewports[vi].root.id == p->self_handle.id) {
                    ui->viewports[vi].dirty |= dirty_bits;
                    break;
                }
            }
        }
        if ((p->dirty & up_bits) == up_bits) break;
        p->dirty |= (uint16_t)up_bits;
        cur = p;
    }
}

void lnv_ui_mark_node_dirty_handle_(LnvUi *ui, LnvNode handle, uint32_t dirty_bits)
{
    LnvUiNode_ *n;
    if (ui == NULL || handle.id == 0u) return;
    n = lnv_ui_get_node_(ui, handle);
    if (n != NULL) lnv_ui_mark_node_dirty_(ui, n, dirty_bits);
}

static void lnv_uitree_unlink_(LnvUi *ui, LnvUiNode_ *n)
{
    LnvUiNode_ *p;
    uint32_t removed_idx = 0u;
    bool notify_tab_view = false;
    if (n->parent.id == 0u) return;
    p = lnv_ui_get_node_(ui, n->parent);
    if (p != NULL) {
        if (lnv_ui_kind_(ui, p) == LNV_WIDGET_TAB_VIEW && (p->flags & LNV_UI_NODE_FLAG_DESTROYING) == 0u) {
            LnvNode cur = p->first_child;
            while (cur.id != 0u && cur.id != n->self_handle.id) {
                const LnvUiNode_ *cn = lnv_ui_get_node_(ui, cur);
                if (cn == NULL) break;
                removed_idx++;
                cur = cn->next_sibling;
            }
            notify_tab_view = true;
        }
        if (n->prev_sibling.id != 0u) {
            LnvUiNode_ *prev = lnv_ui_get_node_(ui, n->prev_sibling);
            if (prev != NULL) prev->next_sibling = n->next_sibling;
        } else {
            p->first_child = n->next_sibling;
        }
        if (n->next_sibling.id != 0u) {
            LnvUiNode_ *next = lnv_ui_get_node_(ui, n->next_sibling);
            if (next != NULL) next->prev_sibling = n->prev_sibling;
        } else {
            p->last_child = n->prev_sibling;
        }
        if (p->child_count > 0u) p->child_count--;
        lnv_ui_mark_node_dirty_(ui, p, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    }
    lnv_uisticky_release_(ui, n);
    n->parent.id = 0u;
    n->prev_sibling.id = 0u;
    n->next_sibling.id = 0u;
    n->flags &= (uint16_t)(0xFFFFu ^ (LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT | LNV_UI_NODE_FLAG_PART));
    if (notify_tab_view && p != NULL) {
        ui->kind.tab_view->child_removed(ui, p, removed_idx, n->self_handle);
    }
}

/* Notify NODE_DESTROYED for a subtree in pre-order while parents and secondary viewports are still
   intact so descendant events capture their pre-destroy parent_id and viewport. */
static void lnv_uitree_notify_destroyed_rec_(LnvUi *ui, LnvNode handle, LnvNode old_parent)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, handle);
    LnvNode child;
    if (n == NULL) return;
    if ((n->flags & LNV_UI_NODE_FLAG_SEM_DESTROYED) == 0u) {
        n->flags |= (uint16_t)LNV_UI_NODE_FLAG_SEM_DESTROYED;
        lnv_uisem_notify_node_destroyed_(ui, n, old_parent);
        n = lnv_ui_get_node_(ui, handle);
        if (n == NULL) return;
    }
    child = n->first_child;
    while (child.id != 0u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, child);
        LnvNode saved_next = {0u};
        if (cn == NULL) break;
        saved_next = cn->next_sibling;
        lnv_uitree_notify_destroyed_rec_(ui, child, handle);
        cn = lnv_ui_get_node_(ui, child);
        child = (cn != NULL && cn->parent.id == handle.id) ? cn->next_sibling : saved_next;
    }
}

static void lnv_uitree_mark_destroying_rec_(LnvUi *ui, LnvUiNode_ *n)
{
    LnvNode child = n->first_child;
    n->flags |= LNV_UI_NODE_FLAG_DESTROYING;
    if ((n->layout_cache.sticky & LNV_UI_STICKY_IN_LIST_) != 0u) lnv_uisticky_forget_(ui, n);
    lnv_uianim_cancel_for_node_(ui, n->self_handle);
    while (child.id != 0u) {
        uint64_t raw = lnv_ui_decode_handle_(ui, child.id);
        LnvUiNode_ *cn = raw != 0u ? (LnvUiNode_ *)lnv_handle_table_get(&ui->nodes, raw) : NULL;
        LnvNode next = {0u};
        if (cn != NULL) {
            next = cn->next_sibling;
            if ((cn->flags & LNV_UI_NODE_FLAG_SEM_DESTROYED) == 0u) {
                cn->flags |= (uint16_t)LNV_UI_NODE_FLAG_SEM_DESTROYED;
                lnv_uisem_notify_node_destroyed_(ui, cn, n->self_handle);
            }
            lnv_uitree_mark_destroying_rec_(ui, cn);
        }
        child = next;
    }
}

static void lnv_uitree_fini_node_(LnvUi *ui, LnvUiNode_ *n, const LnvUiClassEntry_ *cls)
{
    if (cls != NULL && cls->resolved_cb.fini != NULL) {
        const LnvUiClassEntry_ *level = cls;
        uint32_t skip = n->layout.not_begun;
        ui->callback_depth++;
        while (level != NULL) {
            if (skip > 0u) {
                skip--;
            } else if (level->resolved_cb.fini != NULL && (!level->extends || (level->own_cb & LNV_UI_CB_(fini)) != 0u)) {
                LnvWidgetSelf self;
                lnv_ui_self_(ui, n, level, LNV_UI_CB_(fini), &self);
                level->resolved_cb.fini(&self);
            }
            level = level->extends ? lnv_ui_extended_(ui, level) : NULL;
        }
        ui->callback_depth--;
    }
    if (n->widget_state != NULL && cls != NULL && cls->state_size > 0u) {
        lnv_free(ui->alloc, n->widget_state, cls->state_size, cls->state_align);
        n->widget_state = NULL;
    }
}

static void lnv_uitree_strip_node_(LnvUi *ui, LnvUiNode_ *n, bool keep_safe)
{
    const LnvUiClassEntry_ *cls;
    bool keep;
    /* Not marked yet if the whole UI goes: what a model does when it hears of it in fini must not find this node. */
    n->flags |= (uint16_t)LNV_UI_NODE_FLAG_DESTROYING;
    if ((n->layout_cache.sticky & LNV_UI_STICKY_IN_LIST_) != 0u) lnv_uisticky_forget_(ui, n);
    if (keep_safe) n->layout.motion_flags |= (uint8_t)LNV_UI_MOT_EXITING;
    if (ui->motion != NULL) ui->motion->hooks->on_node_reclaim(ui, n);
    cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    keep = keep_safe && cls != NULL && !cls->extends && cls->hooks != NULL && cls->hooks->leave != NULL;
    if (keep) {
        LnvWidgetSelf self;
        lnv_ui_self_(ui, n, cls, LNV_UI_CB_(draw), &self);
        ui->callback_depth++; /* it may destroy popups */
        keep = cls->hooks->leave(&self);
        ui->callback_depth--;
    }
    if (keep) {
        n->layout.motion_flags |= (uint8_t)LNV_UI_MOT_EXIT_KEEP_STATE;
    } else {
        lnv_uitree_fini_node_(ui, n, cls);
    }
    lnv_wm_canvas_on_node_destroy_(ui, n->self_handle);
    lnv_uipop_on_node_destroy_(ui, n);
    lnv_uibind_on_node_destroy_(ui, n);
    lnv_uiev_on_node_destroy_(ui, n);
    lnv_uival_str_release_(&ui->strings, n->name_str_id);
    n->name_str_id = 0u;
}

static void lnv_uitree_release_node_(LnvUi *ui, LnvUiNode_ *n, uint64_t raw)
{
    lnv_uistyle_free_node_(ui, n);
    if (n->first_anim_slot != LNV_UI_ANIM_SLOT_NONE && ui->machines != NULL) ui->machines->hooks->node_release(ui, n);
    lnv_uiprop_node_destroy_(ui, n);
    (void)lnv_handle_table_release(&ui->nodes, raw);
}

static void lnv_uitree_strip_for_exit_rec_(LnvUi *ui, LnvNode handle)
{
    uint64_t raw = lnv_ui_decode_handle_(ui, handle.id);
    LnvUiNode_ *n = raw != 0u ? (LnvUiNode_ *)lnv_handle_table_get(&ui->nodes, raw) : NULL;
    LnvNode child;
    if (n == NULL) return;
    child = n->first_child;
    while (child.id != 0u) {
        uint64_t craw = lnv_ui_decode_handle_(ui, child.id);
        LnvUiNode_ *cn = craw != 0u ? (LnvUiNode_ *)lnv_handle_table_get(&ui->nodes, craw) : NULL;
        LnvNode next = cn != NULL ? cn->next_sibling : handle;
        if (cn == NULL) break;
        lnv_uitree_strip_for_exit_rec_(ui, child);
        child = next;
    }
    lnv_uitree_strip_node_(ui, n, true);
}

void lnv_uitree_finish_exit_rec_(LnvUi *ui, LnvNode handle)
{
    uint64_t raw = lnv_ui_decode_handle_(ui, handle.id);
    LnvUiNode_ *n = raw != 0u ? (LnvUiNode_ *)lnv_handle_table_get(&ui->nodes, raw) : NULL;
    LnvNode child;
    if (n == NULL) return;
    child = n->first_child;
    while (child.id != 0u) {
        uint64_t craw = lnv_ui_decode_handle_(ui, child.id);
        LnvUiNode_ *cn = craw != 0u ? (LnvUiNode_ *)lnv_handle_table_get(&ui->nodes, craw) : NULL;
        LnvNode next = cn != NULL ? cn->next_sibling : handle;
        if (cn == NULL) break;
        lnv_uitree_finish_exit_rec_(ui, child);
        child = next;
    }
    if ((n->layout.motion_flags & LNV_UI_MOT_EXIT_KEEP_STATE) != 0u) {
        lnv_uitree_fini_node_(ui, n, lnv_uireg_class_by_slot_(ui, n->class_slot));
    }
    lnv_uitree_release_node_(ui, n, raw);
}

static void lnv_uitree_reclaim_rec_(LnvUi *ui, LnvNode handle)
{
    uint64_t raw = lnv_ui_decode_handle_(ui, handle.id);
    LnvUiNode_ *n = raw != 0u ? (LnvUiNode_ *)lnv_handle_table_get(&ui->nodes, raw) : NULL;
    LnvNode child;
    if (n == NULL) return;
    if (ui->motion != NULL && (n->layout.motion_flags & LNV_UI_MOT_EXITING) != 0u) {
        /* Subtree held for exit motion (RFC-0046 §4.1): strip app refs now, release style/props/handle when exit ends. */
        if (!ui->motion->hooks->on_exit_strip(ui, n, false)) return;
        ui->callback_depth++; /* `leave` and `fini` can end the exit and destroy others: nothing is reclaimed before this is through */
        lnv_uitree_strip_for_exit_rec_(ui, handle);
        ui->callback_depth--;
        if (!ui->motion->hooks->on_exit_strip(ui, n, true)) lnv_uitree_finish_exit_rec_(ui, handle);
        return;
    }
    /* Reclaim children post-order. */
    child = n->first_child;
    while (child.id != 0u) {
        uint64_t craw = lnv_ui_decode_handle_(ui, child.id);
        LnvUiNode_ *cn = craw != 0u ? (LnvUiNode_ *)lnv_handle_table_get(&ui->nodes, craw) : NULL;
        LnvNode next = cn != NULL ? cn->next_sibling : handle;
        if (cn == NULL) break;
        lnv_uitree_reclaim_rec_(ui, child);
        child = next;
    }
    lnv_uitree_strip_node_(ui, n, false);
    lnv_uitree_release_node_(ui, n, raw);
}

void lnv_ui_flush_deferred_destroys_(LnvUi *ui)
{
    while (ui->callback_depth == 0u) {
        if (ui->deferred_destroys.count > 0u) {
            LnvNode h = *LNV_VEC_AT(&ui->deferred_destroys, LnvNode, ui->deferred_destroys.count - 1u);
            ui->deferred_destroys.count--;
            lnv_uitree_reclaim_rec_(ui, h);
        } else if (ui->old_themes.count > 0u) {
            LnvTheme *old = *LNV_VEC_AT(&ui->old_themes, LnvTheme *, ui->old_themes.count - 1u);
            ui->old_themes.count--;
            lnv_theme_release(old);
        } else if (ui->deferred_overflow) {
            /* A destroyed subtree could not be queued (OOM). Its root is DESTROYING and unlinked (parent 0);
               its descendants keep their parent and are reclaimed with it. */
            uint32_t cursor = 0u;
            uint64_t raw = 0u;
            void *payload = NULL;
            ui->deferred_overflow = false;
            while (lnv_handle_table_next(&ui->nodes, &cursor, &raw, &payload)) {
                const LnvUiNode_ *n = (const LnvUiNode_ *)payload;
                if ((n->flags & LNV_UI_NODE_FLAG_DESTROYING) != 0u && n->parent.id == 0u) {
                    lnv_uitree_reclaim_rec_(ui, n->self_handle);
                }
            }
        } else {
            break;
        }
    }
}

LnvResult lnv_ui_begin_call_(const LnvUi *ui)
{
    LnvResult r;
    if (ui == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_ui_enter_(ui, "a function of a widget");
    if (r == LNV_OK) ui->self_mut->callback_depth++;
    return r;
}

LnvResult lnv_ui_end_call_(const LnvUi *ui, LnvResult r)
{
    ui->self_mut->callback_depth--;
    lnv_ui_flush_deferred_destroys_(ui->self_mut);
    return r;
}

LnvResult lnv_ui_end_widget_call_(const LnvUi *ui, LnvNode widget, LnvResult r)
{
    r = lnv_ui_end_call_(ui, r);
    return r == LNV_OK && lnv_ui_get_node_(ui, widget) == NULL ? LNV_ERR_STALE_HANDLE : r;
}

/* `init` of what `cls` extends, from the bottom up, and its own; `above`: how many classes extend it in this node. Stops where one
 * fails or destroys the node, and n->layout.not_begun says how many are left. */
static LnvResult lnv_uitree_init_state_(LnvUi *ui, LnvUiNode_ *n, const LnvUiClassEntry_ *cls, uint32_t above)
{
    LnvResult r = LNV_OK;
    if (cls->extends) {
        r = lnv_uitree_init_state_(ui, n, lnv_ui_extended_(ui, cls), above + 1u);
        if (r != LNV_OK || (n->flags & LNV_UI_NODE_FLAG_DESTROYING) != 0u) return r;
    }
    n->layout.not_begun = (uint8_t)(above + 1u);
    if (cls->resolved_cb.init != NULL && (!cls->extends || (cls->own_cb & LNV_UI_CB_(init)) != 0u)) {
        LnvWidgetSelf self;
        lnv_ui_self_(ui, n, cls, LNV_UI_CB_(init), &self);
        r = cls->resolved_cb.init(&self);
    }
    if (r == LNV_OK) n->layout.not_begun = (uint8_t)above;
    return r;
}

static LnvResult lnv_uitree_create_node_(LnvUi *ui, const LnvUiClassEntry_ *cls, bool is_root, LnvNode *out_node)
{
    uint64_t raw = 0u;
    void *payload = NULL;
    LnvUiNode_ *n;
    LnvNode created = {0u};
    LnvResult r;
    if (lnv_handle_table_count(&ui->nodes) >= LNV_UI_MAX_NODES) {
        return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "lnv_node_create: max nodes (%u) reached",
                            (unsigned)LNV_UI_MAX_NODES);
    }
    r = lnv_handle_table_create(&ui->nodes, &raw, &payload);
    if (r != LNV_OK) return r;
    n = (LnvUiNode_ *)payload;
    memset(n, 0, sizeof(*n));
    created.id = lnv_ui_encode_handle_(ui, raw);
    n->self_handle = created;
    n->widget_id = cls->id;
    n->class_slot = cls->slot;
    n->flags = is_root ? LNV_UI_NODE_FLAG_ROOT : 0u;
    n->dirty = LNV_UI_DIRTY_ALL;
    lnv_uiprop_node_init_(ui, n);

    if (cls->resolved_cb.prepare != NULL && ui->prepare->add(ui, created) != LNV_OK) {
        (void)lnv_handle_table_release(&ui->nodes, raw);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    if (cls->state_size > 0u) {
        n->widget_state = lnv_alloc(ui->alloc, cls->state_size, cls->state_align);
        if (n->widget_state == NULL) {
            (void)lnv_handle_table_release(&ui->nodes, raw);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memset(n->widget_state, 0, cls->state_size);
    }
    if (cls->resolved_cb.init != NULL) {
        ui->callback_depth++;
        r = lnv_uitree_init_state_(ui, n, cls, 0u);
        ui->callback_depth--;
        if (r != LNV_OK) {
            /* The node was never created, but init may have linked it, given it children, a name, handlers or
               bindings. Undo all of that through the normal destroy path; `fini` only of those below the class that
               has failed. Nothing is reclaimed while
               init runs (callback_depth > 0), so `n` is still valid; it is DESTROYING if init destroyed it. */
            n->flags = (uint16_t)((n->flags & (0xFFFFu ^ LNV_UI_NODE_FLAG_ROOT)) | LNV_UI_NODE_FLAG_INIT_FAILED);
            if ((n->flags & LNV_UI_NODE_FLAG_DESTROYING) == 0u) lnv_node_destroy(ui, created);
            lnv_ui_flush_deferred_destroys_(ui);
            return r;
        }
        lnv_ui_flush_deferred_destroys_(ui);
        /* [28#28] If init destroyed itself and returned LNV_OK, do not hand back a stale handle. */
        if (lnv_ui_get_node_(ui, created) == NULL) {
            out_node->id = 0u;
            return lnv_ui_fail_(ui, LNV_ERR_STALE_HANDLE,
                                "lnv_node_create: widget '%s' init destroyed its own node", cls->name);
        }
    }
    ui->tree_dirty |= LNV_UI_DIRTY_ALL;
    *out_node = created;
    return LNV_OK;
}

static uint32_t lnv_uitree_depth_from_root_(const LnvUi *ui, const LnvUiNode_ *n)
{
    uint32_t d = 0u;
    const LnvUiNode_ *cur = n;
    while (cur != NULL && cur->parent.id != 0u) {
        d++;
        if (d > LNV_UI_MAX_DEPTH + 1u) return d;
        cur = lnv_ui_get_node_(ui, cur->parent);
    }
    return d;
}

static uint32_t lnv_uitree_subtree_height_(const LnvUi *ui, const LnvUiNode_ *n)
{
    uint32_t max_h = 0u;
    LnvNode c = n->first_child;
    while (c.id != 0u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, c);
        if (cn == NULL) break;
        {
            uint32_t ch = 1u + lnv_uitree_subtree_height_(ui, cn);
            if (ch > max_h) max_h = ch;
        }
        c = cn->next_sibling;
    }
    return max_h;
}

static bool lnv_uitree_is_ancestor_(const LnvUi *ui, LnvNode maybe_anc, LnvNode node)
{
    LnvNode cur = node;
    uint32_t guard = 0u;
    while (cur.id != 0u && guard <= LNV_UI_MAX_DEPTH + 2u) {
        const LnvUiNode_ *n;
        if (cur.id == maybe_anc.id) return true;
        n = lnv_ui_get_node_(ui, cur);
        if (n == NULL) break;
        cur = n->parent;
        guard++;
    }
    return false;
}

static LnvNode lnv_uitree_find_rec_(const LnvUi *ui, const LnvUiNode_ *n, const char *name, size_t name_len)
{
    LnvNode c;
    if (n->name_str_id != 0u) {
        size_t slen = 0u;
        const char *s = lnv_uival_str_cstr_(&ui->strings, n->name_str_id, &slen);
        if (slen == name_len && memcmp(s, name, name_len) == 0) return n->self_handle;
    }
    c = n->first_child;
    while (c.id != 0u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, c);
        LnvNode hit;
        if (cn == NULL) break;
        hit = lnv_uitree_find_rec_(ui, cn, name, name_len);
        if (hit.id != 0u) return hit;
        c = cn->next_sibling;
    }
    {
        LnvNode none = {0u};
        return none;
    }
}

/* ==== Public UI Lifecycle & Frame Protocol =================================================== */

static LnvResult lnv_ui_validate_fonts_(LnvTextEngine *te, LnvFontCollection *fonts)
{
    LnvTextStyle st;
    LnvTextLayoutDesc ld;
    LnvTextLayout *ly = NULL;
    LnvResult pr;
    if (fonts == NULL) return LNV_OK;
    if (te == NULL) return LNV_ERR_INVALID_ARGUMENT;
    memset(&st, 0, sizeof(st));
    st.size = 12.0f;
    memset(&ld, 0, sizeof(ld));
    ld.size = (uint32_t)sizeof(ld);
    ld.fonts = fonts;
    ld.text = "";
    ld.text_len = 0u;
    ld.styles = &st;
    ld.style_count = 1u;
    pr = lnv_text_layout_create(te, &ld, &ly);
    if (pr == LNV_OK) {
        lnv_text_layout_destroy(ly);
        return LNV_OK;
    }
    return pr == LNV_ERR_OUT_OF_MEMORY ? LNV_ERR_OUT_OF_MEMORY : LNV_ERR_INVALID_ARGUMENT;
}

LnvResult lnv_ui_create(LnvContext *ctx, const LnvUiDesc *desc, LnvUi **out_ui)
{
    static const char fn[] = "lnv_ui_create";
    LnvUiDesc d = lnv_ui_desc_default();
    const LnvAllocator *alloc;
    LnvUi *ui;
    LnvResult r;
    uint32_t seq;
    const LnvUiClassEntry_ *root_cls;

    LNV_VERIFY_ARG(ctx != NULL && out_ui != NULL);
    *out_ui = NULL;
    if (lnv_context_check_thread(ctx) != LNV_OK) {
        return lnv_context_fail(ctx, LNV_ERR_WRONG_THREAD, "%s: called from wrong thread", fn);
    }
    if (desc != NULL) {
        size_t min_sz = offsetof(LnvUiDesc, fonts);
        if (desc->size < min_sz || desc->flags != 0u) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: invalid desc size or flags", fn);
        }
        d.render2d = desc->render2d;
        d.text = desc->text;
        d.theme = desc->theme;
        d.host = desc->host;
        d.flags = desc->flags;
        d.initial_node_capacity = desc->initial_node_capacity;
        if (LNV_DESC_HAS(desc, LnvUiDesc, fonts)) {
            d.fonts = desc->fonts;
        }
    }
    if (d.host != NULL && d.host->size < LNV_SIZE_THROUGH(LnvUiHostServices, request_frame)) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: invalid host services size", fn);
    }
    if (d.theme != NULL && lnv_theme_context_(d.theme) != ctx) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: theme belongs to a different LnvContext", fn);
    }
    if (d.text != NULL && lnv_text_engine_context(d.text) != ctx) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: text engine belongs to a different LnvContext", fn);
    }
    if (d.fonts != NULL && d.text == NULL) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: fonts requires a non-NULL text engine", fn);
    }
    if (d.fonts != NULL) {
        LnvResult fr = lnv_ui_validate_fonts_(d.text, d.fonts);
        if (fr != LNV_OK) {
            return lnv_context_fail(ctx, fr, "%s: fonts must belong to desc->text engine", fn);
        }
    }

    alloc = lnv_context_allocator(ctx);
    ui = (LnvUi *)lnv_alloc(alloc, sizeof(LnvUi), LNV_ALIGNOF(LnvUi));
    if (ui == NULL) return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    memset(ui, 0, sizeof(*ui));
    ui->font_scale = 1.0f;
    ui->self_mut = ui;
    ui->ctx = ctx;
    ui->alloc = alloc;
    ui->render2d = d.render2d;
    ui->text = d.text;
    ui->fonts_version = 1u;
    if (d.host != NULL) {
        bool has_cfw = LNV_DESC_HAS(d.host, LnvUiHostServices, create_floating_window) &&
                       d.host->create_floating_window != NULL;
        bool has_dfw = LNV_DESC_HAS(d.host, LnvUiHostServices, destroy_floating_window) &&
                       d.host->destroy_floating_window != NULL;
        if (has_cfw != has_dfw) {
            lnv_free(alloc, ui, sizeof(LnvUi), LNV_ALIGNOF(LnvUi));
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "%s: create_floating_window and destroy_floating_window must be paired", fn);
        }
        memset(&ui->host, 0, sizeof(ui->host));
        ui->host.size = (uint32_t)sizeof(LnvUiHostServices);
        ui->host.user = d.host->user;
        ui->host.set_clipboard_text = d.host->set_clipboard_text;
        ui->host.get_clipboard_text = d.host->get_clipboard_text;
        ui->host.set_cursor = d.host->set_cursor;
        ui->host.set_text_input = d.host->set_text_input;
        ui->host.open_url = d.host->open_url;
        ui->host.request_frame = d.host->request_frame;
        if (has_cfw) {
            ui->host.create_floating_window = d.host->create_floating_window;
            ui->host.destroy_floating_window = d.host->destroy_floating_window;
        }
        if (LNV_DESC_HAS(d.host, LnvUiHostServices, set_text_input_viewport)) {
            ui->host.set_text_input_viewport = d.host->set_text_input_viewport;
        }
        if (LNV_DESC_HAS(d.host, LnvUiHostServices, set_text_input_ex)) {
            ui->host.set_text_input_ex = d.host->set_text_input_ex;
        }
        if (LNV_DESC_HAS(d.host, LnvUiHostServices, set_floating_window_title)) {
            ui->host.set_floating_window_title = d.host->set_floating_window_title;
        }
        if (LNV_DESC_HAS(d.host, LnvUiHostServices, has_clipboard_text)) ui->host.has_clipboard_text = d.host->has_clipboard_text;
        ui->has_host = true;
    }
    ui->safe_insets = lnv_ui_safe_insets_default();
    ui->safe_area_mode = LNV_SAFE_AREA_AUTO;
    ui->next_viewport_id = 1ull;
    ui->active_viewport = LNV_VIEWPORT_MAIN;
    ui->main_window_focused = true;
    ui->ime_session_gen = 1ull;
    ui->layout_active_scale = 1.0f;
    ui->draw_active_scale = 1.0f;
    seq = lnv_context_next_id(ctx);
    ui->handle_salt = (uint32_t)((seq * 2654435761u) & 0xFFFFFFu);
    if (ui->handle_salt == 0u) ui->handle_salt = 1u;

    r = lnv_mutex_init(&ui->post_mutex);
    if (r != LNV_OK) {
        lnv_free(alloc, ui, sizeof(LnvUi), LNV_ALIGNOF(LnvUi));
        return r;
    }
    if (d.fonts != NULL) {
        lnv_font_collection_retain(d.fonts);
        ui->fonts = d.fonts;
    }
    lnv_vec_init(&ui->post_queue, alloc, sizeof(LnvUiPostedTask_), LNV_ALIGNOF(LnvUiPostedTask_));
    lnv_vec_init(&ui->post_drain, alloc, sizeof(LnvUiPostedTask_), LNV_ALIGNOF(LnvUiPostedTask_));
    lnv_vec_init(&ui->deferred_destroys, alloc, sizeof(LnvNode), LNV_ALIGNOF(LnvNode));
    lnv_vec_init(&ui->old_themes, alloc, sizeof(LnvTheme *), LNV_ALIGNOF(LnvTheme *));
    lnv_vec_init(&ui->widget_node_scratch, alloc, sizeof(LnvNode), LNV_ALIGNOF(LnvNode));
    lnv_vec_init(&ui->canvas_draws, alloc, sizeof(LnvUiCanvasDrawEntry_), LNV_ALIGNOF(LnvUiCanvasDrawEntry_));
    lnv_vec_init(&ui->list_views, alloc, sizeof(LnvNode), LNV_ALIGNOF(LnvNode));
    lnv_vec_init(&ui->sticky_nodes, alloc, sizeof(LnvUiStickyEntry_), LNV_ALIGNOF(LnvUiStickyEntry_));
    lnv_vec_init(&ui->split_scratch, alloc, 1u, 8u);
    lnv_uiscroll_init_(ui);
    lnv_uisb_init_(ui);

    r = lnv_uival_pool_init_(&ui->strings, alloc);
    if (r == LNV_OK) {
        r = lnv_handle_table_init(&ui->nodes, alloc, sizeof(LnvUiNode_), LNV_ALIGNOF(LnvUiNode_),
                                  LNV_HANDLE_TAG_UI_NODE, LNV_UI_MAX_NODES);
    }
    if (r == LNV_OK) r = lnv_uireg_init_(ui);
    if (r == LNV_OK) r = lnv_uianim_init_(ui);
    if (r == LNV_OK) r = lnv_uistyle_init_(ui);
    if (r == LNV_OK) r = lnv_uilay_init_(ui);
    if (r == LNV_OK) r = lnv_uiev_init_(ui);
    if (r == LNV_OK) r = lnv_uibind_init_(ui);
    if (r == LNV_OK) r = lnv_uipop_init_(ui);
    if (r == LNV_OK) r = lnv_uisem_init_(ui);
    if (r == LNV_OK) {
        if (d.theme != NULL) {
            lnv_theme_retain(d.theme);
            ui->theme = d.theme;
        } else {
            r = lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_LIGHT, NULL, &ui->theme);
        }
    }
    if (r == LNV_OK) {
        root_cls = lnv_uireg_class_by_id_(ui, LNV_WIDGET_ROOT);
        r = root_cls != NULL ? lnv_uitree_create_node_(ui, root_cls, true, &ui->root) : LNV_ERR_NOT_FOUND;
    }
    if (r != LNV_OK) {
        lnv_uisem_destroy_(ui);
        lnv_uipop_destroy_(ui);
        lnv_uibind_destroy_(ui);
        lnv_uiev_destroy_(ui);
        lnv_uilay_destroy_(ui);
        lnv_uistyle_destroy_(ui);
        if (ui->theme != NULL) {
            lnv_theme_release(ui->theme);
            ui->theme = NULL;
        }
        if (ui->fonts != NULL) {
            lnv_font_collection_release(ui->fonts);
            ui->fonts = NULL;
        }
        lnv_uisb_destroy_(ui);
        lnv_uiscroll_destroy_(ui);
        lnv_uianim_destroy_(ui);
        lnv_uireg_destroy_(ui);
        lnv_handle_table_destroy(&ui->nodes);
        lnv_uitext_ext_table_destroy_(ui);
        lnv_uival_pool_destroy_(&ui->strings);
        lnv_vec_destroy(&ui->split_scratch);
        lnv_vec_destroy(&ui->sticky_nodes);
        lnv_vec_destroy(&ui->prepared);
        lnv_vec_destroy(&ui->list_views);
        lnv_vec_destroy(&ui->canvas_draws);
        lnv_vec_destroy(&ui->widget_node_scratch);
        lnv_vec_destroy(&ui->deferred_destroys);
        lnv_vec_destroy(&ui->old_themes);
        lnv_vec_destroy(&ui->post_drain);
        lnv_vec_destroy(&ui->post_queue);
        lnv_mutex_destroy(&ui->post_mutex);
        lnv_free(alloc, ui, sizeof(LnvUi), LNV_ALIGNOF(LnvUi));
        return r;
    }

    ui->frame = lnv_ui_frame_info_default();
    ui->tree_dirty = LNV_UI_DIRTY_ALL;
    lnv_context_object_created(ctx);
    *out_ui = ui;
    return LNV_OK;
}

static void lnv_ui_run_late_(LnvUi *ui, bool after_bindings);

void lnv_ui_destroy(LnvUi *ui)
{
    LnvContext *ctx;
    const LnvAllocator *alloc;
    uint32_t cursor = 0u;
    uint64_t raw = 0u;
    void *payload = NULL;
    size_t i;
    if (ui == NULL) return;
    if (lnv_ui_enter_(ui, "lnv_ui_destroy") != LNV_OK) return;
    if (ui->callback_depth > 0u || ui->in_update || ui->in_draw || ui->in_layout_depth > 0u || ui->no_destroy_depth > 0u) {
        LNV_ASSERT(ui->callback_depth == 0u && !ui->in_update && !ui->in_draw && ui->in_layout_depth == 0u && ui->no_destroy_depth == 0u);
        (void)lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "lnv_ui_destroy: called re-entrantly");
        return;
    }
    lnv_ui_run_late_(ui, false); /* an instance of a layout can wait for its end; the nodes go anyway */
    if (ui->drag != NULL) ui->drag->hooks->destroy(ui); /* its source hears of the end while everything is still there */
    ctx = ui->ctx;
    alloc = ui->alloc;

    /* Clear semantic observer first so node teardown never invokes callbacks (RFC-0017 §3.2). */
    ui->ui_destroying = true;
    ui->sem_observer = NULL;
    ui->sem_observer_v2 = NULL;
    ui->sem_observer_user = NULL;

    /* Unregister any remaining secondary viewports, disabling active IME and notifying host windows.
       ui_destroying == true blocks re-entrant viewport creation from destroy_floating_window. */
    if (ui->main_ime_active) {
        lnv_ui_viewport_set_ime_state_(ui, LNV_VIEWPORT_MAIN, false, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
    }
    while (ui->viewport_count > 0u) {
        uint32_t vi;
        bool destroyed_any = false;
        for (vi = 0u; vi < LNV_UI_MAX_VIEWPORTS; ++vi) {
            if (ui->viewports[vi].active) {
                LnvViewportId vid = ui->viewports[vi].id;
                (void)lnv_ui_viewport_destroy_(ui, vid, true);
                destroyed_any = true;
                break;
            }
        }
        if (!destroyed_any) break;
    }

    /* Destroy animation driver first so no callbacks fire during node teardown. */
    lnv_uitsw_cancel_(ui);
    lnv_uisb_destroy_(ui);
    lnv_uiscroll_destroy_(ui);
    lnv_uianim_destroy_(ui);
    if (ui->machines != NULL) ui->machines->hooks->destroy(ui);
    if (ui->motion != NULL) ui->motion->hooks->destroy(ui);

    /* Reclaim root subtree, then any detached live nodes. */
    if (ui->root.id != 0u) {
        lnv_uitree_reclaim_rec_(ui, ui->root);
        ui->root.id = 0u;
    }
    while (lnv_handle_table_next(&ui->nodes, &cursor, &raw, &payload)) {
        LnvUiNode_ *n = (LnvUiNode_ *)payload;
        if (n->parent.id == 0u) {
            lnv_uitree_reclaim_rec_(ui, n->self_handle);
        }
    }
    /* Catch any remaining nodes if a detached subtree existed. */
    cursor = 0u;
    while (lnv_handle_table_next(&ui->nodes, &cursor, &raw, &payload)) {
        LnvUiNode_ *n = (LnvUiNode_ *)payload;
        lnv_uitree_reclaim_rec_(ui, n->self_handle);
    }

    if (ui->zoom != NULL) ui->zoom->hooks->destroy(ui); /* its nodes are gone */
    lnv_uisem_destroy_(ui);
    lnv_uipop_destroy_(ui);
    lnv_uibind_destroy_(ui);
    lnv_uiev_destroy_(ui);
    lnv_uilay_destroy_(ui);
    lnv_uistyle_destroy_(ui);
    for (i = 0u; i < ui->old_themes.count; ++i) lnv_theme_release(*LNV_VEC_AT(&ui->old_themes, LnvTheme *, i));
    if (ui->theme != NULL) {
        lnv_theme_release(ui->theme);
        ui->theme = NULL;
    }
    if (ui->fonts != NULL) {
        lnv_font_collection_release(ui->fonts);
        ui->fonts = NULL;
    }
    lnv_uireg_destroy_(ui);
    for (cursor = 0u; cursor < LNV_UI_BUILTIN_STR_COUNT_; ++cursor) {
        if (ui->string_overrides[cursor] != NULL) {
            lnv_free(alloc, ui->string_overrides[cursor], ui->string_override_caps[cursor], 1u);
            ui->string_overrides[cursor] = NULL;
            ui->string_override_caps[cursor] = 0u;
        }
    }
    if (ui->date_style != NULL) lnv_free(alloc, ui->date_style, ui->date_style->bytes, LNV_ALIGNOF(LnvUiDateStyle_));
    lnv_handle_table_destroy(&ui->nodes);
    lnv_uitext_ext_table_destroy_(ui);
    lnv_uival_pool_destroy_(&ui->strings);
    lnv_vec_destroy(&ui->split_scratch);
    lnv_vec_destroy(&ui->sticky_nodes);
    lnv_vec_destroy(&ui->prepared);
    lnv_vec_destroy(&ui->list_views);
    lnv_vec_destroy(&ui->canvas_draws);
    lnv_vec_destroy(&ui->widget_node_scratch);
    lnv_vec_destroy(&ui->deferred_destroys);
    lnv_vec_destroy(&ui->old_themes);
    lnv_vec_destroy(&ui->post_drain);
    lnv_vec_destroy(&ui->post_queue);
    lnv_mutex_destroy(&ui->post_mutex);
    lnv_free(alloc, ui, sizeof(LnvUi), LNV_ALIGNOF(LnvUi));
    lnv_context_object_destroyed(ctx);
}

LnvResult lnv_ui_set_fonts(LnvUi *ui, LnvFontCollection *fonts)
{
    uint32_t cursor = 0u;
    uint64_t raw = 0u;
    void *payload = NULL;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_set_fonts");
    if (r != LNV_OK) return r;
    if (fonts != NULL && ui->text == NULL) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_set_fonts: UI has no text engine");
    }
    if (fonts != NULL) {
        r = lnv_ui_validate_fonts_(ui->text, fonts);
        if (r != LNV_OK) {
            return lnv_ui_fail_(ui, r, "lnv_ui_set_fonts: fonts must belong to ui->text engine");
        }
    }
    if (ui->fonts == fonts) return LNV_OK;
    if (fonts != NULL) lnv_font_collection_retain(fonts);
    if (ui->fonts != NULL) lnv_font_collection_release(ui->fonts);
    ui->fonts = fonts;
    ui->fonts_version++;
    while (lnv_handle_table_next(&ui->nodes, &cursor, &raw, &payload)) {
        const LnvUiNode_ *n = (const LnvUiNode_ *)payload;
        const LnvUiClassEntry_ *cls = (n->flags & (LNV_UI_NODE_FLAG_DESTROYING | LNV_UI_NODE_FLAG_INIT_FAILED)) == 0u ? lnv_uireg_class_by_slot_(ui, n->class_slot) : NULL;
        if (cls != NULL && cls->fonts_changed != NULL) cls->fonts_changed(ui, n);
    }
    lnv_uilay_invalidate_all_measure_ext_(ui);
    ui->tree_dirty |= LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER;
    return LNV_OK;
}

LnvResult lnv_ui_begin_frame(LnvUi *ui, const LnvUiFrameInfo *info)
{
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && info != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_begin_frame");
    if (r != LNV_OK) return r;
    if (info->size < sizeof(LnvUiFrameInfo) || !(info->content_scale > 0.0f) ||
        isnan(info->width) || isnan(info->height) || info->width < 0.0f || info->height < 0.0f) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_begin_frame: invalid frame info");
    }
    if (ui->has_frame && info->clock_generation == ui->frame.clock_generation && info->time_ns < ui->frame.time_ns) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_begin_frame: time_ns must be non-decreasing");
    }
    {
        const bool scale_changed = (!ui->has_frame && info->content_scale != 1.0f) ||
                                   (ui->has_frame && info->content_scale != ui->frame.content_scale);
        if (!ui->has_frame || info->width != ui->frame.width || info->height != ui->frame.height ||
            info->content_scale != ui->frame.content_scale) {
            ui->tree_dirty |= LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER;
        }
        if (ui->has_frame && info->clock_generation != ui->frame.clock_generation) {   /* times of the other clock mean nothing any more */
            LnvUiLate_ *l;
            for (l = ui->late; l != NULL; l = l->next) l->at_ns = 0;
        }
        ui->frame = *info;
        ui->has_frame = true;
        if (scale_changed) lnv_uiprop_refresh_borders_for_scale_(ui);
    }
    return LNV_OK;
}

/* What has stopped because of it asks for the time when it is drawn, so a change means one more frame. */
static bool lnv_ui_less_motion_(const LnvUi *ui)
{
    return ui->anim_driver != NULL && lnv_anim_driver_reduced_motion(ui->anim_driver);
}


/* What property_changed asks for while the styles are worked out, for this node or for one that has had its turn, is done
 * in another round, so that the first frame is right. A theme and a widget may never agree: the rest is for the next
 * frame then, as with bindings. */
static LnvResult lnv_ui_update_styles_(LnvUi *ui)
{
    const uint32_t mask = LNV_UI_DIRTY_STYLE | LNV_UI_DIRTY_INHERIT | LNV_UI_DIRTY_SUBTREE_STYLE;
    uint32_t round;
    for (round = 0u;; ++round) {
        const uint32_t dirty = ui->tree_dirty & mask; /* a viewport is never dirty alone */
        uint32_t vi;
        LnvResult r;
        if (dirty == 0u) return LNV_OK;
        if (round == LNV_UI_STYLE_ROUNDS_) break;
        ui->tree_dirty &= ~mask; /* before: what is asked for in here stays */
        ui->style_refused = LNV_OK;
        for (vi = 0u; vi < LNV_UI_MAX_VIEWPORTS; ++vi) {
            if (ui->viewports[vi].active) ui->viewports[vi].dirty &= ~mask;
        }
        r = lnv_uistyle_reconcile_(ui);
        if (r != LNV_OK) {
            ui->tree_dirty |= dirty; /* the nodes know which of them are left */
            return r;
        }
        if (ui->style_refused != LNV_OK) return ui->style_refused; /* the rest is done, and this is asked for */
    }
    if (!ui->style_cycle_logged) {
        ui->style_cycle_logged = true;
        LNV_LOG_WARNF(ui->ctx, "ui", "the styles have not settled after %u rounds: a property_changed changes what the theme "
                      "sets, and the theme changes it back; going on in the next frame", (unsigned)LNV_UI_STYLE_ROUNDS_);
    }
    return LNV_OK;
}

void lnv_ui_late_at_(LnvUi *ui, LnvUiLate_ *late, int64_t at_ns)
{
    if (late->waits) {
        if (at_ns <= 0 || (late->at_ns > 0 && at_ns < late->at_ns)) late->at_ns = at_ns;
        return;
    }
    late->waits = true;
    late->at_ns = at_ns;
    late->next = ui->late;
    ui->late = late;
}

void lnv_ui_late_(LnvUi *ui, LnvUiLate_ *late)
{
    lnv_ui_late_at_(ui, late, 0);
}

const LnvUiMachineBridge_ *lnv_ui_machine_bridge_(const LnvUi *ui) { return ui->machines != NULL ? ui->machines->bridge : NULL; }

bool lnv_ui_late_if_read_only_(LnvUi *ui, LnvUiLate_ *late)
{
    if (!lnv_ui_is_read_only_(ui)) return false;
    lnv_ui_late_(ui, late);
    return true;
}

void lnv_ui_late_forget_(LnvUi *ui, LnvUiLate_ *late)
{
    LnvUiLate_ **at = &ui->late;
    if (!late->waits) return;
    while (*at != NULL && *at != late) at = &(*at)->next;
    if (*at == NULL) {
        at = &ui->late_now;
        while (*at != NULL && *at != late) at = &(*at)->next;
    }
    if (*at == late) *at = late->next;
    late->waits = false;
    late->at_ns = 0;
}

/* What comes while this runs is for the next time: a model can tell of a change whenever it is asked for a text. */
static void lnv_ui_run_late_(LnvUi *ui, bool after_bindings)
{
    LnvUiLate_ **at = &ui->late;
    const int64_t now = ui->has_frame ? ui->frame.time_ns : 0;
    while (*at != NULL) {
        LnvUiLate_ *l = *at;
        if (l->after_bindings != after_bindings || (l->at_ns > 0 && (!ui->has_frame || l->at_ns > now))) {
            at = &l->next;
            continue;
        }
        *at = l->next;
        l->at_ns = 0;
        l->next = ui->late_now;
        ui->late_now = l;
    }
    if (ui->late_now == NULL) return;
    ui->callback_depth++;
    while (ui->late_now != NULL) {
        LnvUiLate_ *l = ui->late_now;
        ui->late_now = l->next;
        l->waits = false;
        l->run(l->user);
    }
    ui->callback_depth--;
    lnv_ui_flush_deferred_destroys_(ui);
}

/* What was changed while the layout ran, by a function that makes rows for example, and had been laid out by then: the marks
 * reach the root of what it is in after that one has cleared its own (KI-2047). */
static uint32_t lnv_ui_marks_after_layout_(LnvUi *ui)
{
    uint32_t marks = 0u, vi;
    size_t i;
    const LnvUiNode_ *n = ui->has_frame ? lnv_ui_get_node_(ui, ui->root) : NULL;
    if (n != NULL) marks |= n->dirty;
    for (vi = 0u; ui->viewport_count > 0u && vi < LNV_UI_MAX_VIEWPORTS; ++vi) {
        n = ui->viewports[vi].active ? lnv_ui_get_node_(ui, ui->viewports[vi].root) : NULL;
        if (n != NULL) marks |= n->dirty;
    }
    for (i = 0u; i < ui->popups.count; ++i) {
        const LnvUiPopupEntry_ *pe = LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i);
        const bool shown = pe->viewport == LNV_VIEWPORT_MAIN ? ui->has_frame : lnv_ui_viewport_find_(ui, pe->viewport) != NULL;
        n = shown ? lnv_ui_get_node_(ui, pe->content) : NULL; /* another one is never laid out */
        if (n != NULL) marks |= n->dirty;
    }
    return marks & (LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE);
}

LnvResult lnv_ui_update(LnvUi *ui)
{
    LnvResult r;
    LnvResult bound; /* what is there is shown all the same */
    size_t i;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_update");
    if (r != LNV_OK) return r;
    if (ui->in_update || ui->callback_depth > 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "lnv_ui_update: called re-entrantly");
    }
    ui->in_update = true;
    ui->less_motion = lnv_ui_less_motion_(ui);

    /* 1. Drain and run tasks posted via lnv_ui_post (reuse post_drain for zero steady-state allocs). */
    lnv_mutex_lock(&ui->post_mutex);
    ui->post_drain.count = 0u;
    if (ui->post_queue.count > 0u) {
        if (lnv_vec_reserve(&ui->post_drain, ui->post_queue.count) == LNV_OK) {
            memcpy(ui->post_drain.data, ui->post_queue.data, ui->post_queue.count * sizeof(LnvUiPostedTask_));
            ui->post_drain.count = ui->post_queue.count;
            ui->post_queue.count = 0u;
            lnv_atomic_store_u32(&ui->post_count, 0u, LNV_ORDER_RELEASE);
        }
    }
    lnv_mutex_unlock(&ui->post_mutex);

    for (i = 0u; i < ui->post_drain.count; ++i) {
        LnvUiPostedTask_ t = *LNV_VEC_AT(&ui->post_drain, LnvUiPostedTask_, i);
        if (t.fn != NULL) {
            ui->callback_depth++;
            t.fn(ui, t.user);
            ui->callback_depth--;
            lnv_ui_flush_deferred_destroys_(ui);
        }
    }
    ui->post_drain.count = 0u;

    /* 1a. What was asked for while nothing in the UI could change (ui_late.h): first the nodes that a layout has now. */
    lnv_ui_run_late_(ui, false);

    /* 1b. Fire due widget timers (RFC-0011 §2, §6.2). */
    lnv_uiev_fire_timers_(ui);

    /* 1c. Flush batched data-binding updates from models before input dispatch (RFC-0011 §2, §9). */
    ui->bind_flushing = true;
    bound = lnv_uibind_flush_(ui);
    ui->bind_flushing = false;

    /* The boxes whose rows have changed. They write their selection to the model, so what the application has set there
       since then comes first, or it would be lost. */
    lnv_ui_run_late_(ui, true);

    /* 1d. Flush batched ListView model-change notifications before input & style reconcile (RFC-0014 §2). */
    if (ui->kind.list_view != NULL) ui->kind.list_view->flush_models(ui);

    /* 2. Dispatch queued platform/host input events against the previous layout (RFC-0011 §2, §7). */
    lnv_uiev_process_queue_(ui);

    /* 2b. Expire any pending two-chord sequence ONLY after processing queued events so event
       timestamps win over late frame pump timestamps (RFC-0028 §4.1). */
    if (ui->has_frame) {
        lnv_ui_keymap_flush_timeout_(ui, ui->frame.time_ns);
    }

    /* 3. Step UI clock on internal LnvAnimDriver. */
    r = lnv_uianim_step_(ui);
    if (r == LNV_OK) {
        lnv_uisb_step_(ui); /* may start a motion */
        lnv_uiscroll_step_(ui);
        if (ui->zoom != NULL) ui->zoom->hooks->step(ui);
    }
    if (r == LNV_OK && ui->machines != NULL) { /* after everything that can tell them something, before the styles */
        const LnvResult told = ui->machines->hooks->step(ui);
        if (told != LNV_OK) bound = told;
    }

    if ((ui->tree_dirty & ~(LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS)) != 0u) ui->cursor_stale = true;

    /* 4. Reconcile styles, subtree themes, disabled propagation, and hot layout/inherited caches top-down. */
    if (r == LNV_OK && ui->motion != NULL) ui->motion->hooks->begin_update(ui);
    if (r == LNV_OK) r = lnv_ui_update_styles_(ui);
    if (ui->motion == NULL && ui->motion_props_used && !ui->motion_logged) {
        ui->motion_logged = true;
        lnv_log_write(lnv_context_log_sink(ui->ctx), LNV_LOG_WARN, "ui", NULL, 0,
                      "motion properties set without calling lnv_ui_enable_motion");
    }

    /* 4b. Move focus out if the focused node became hidden/collapsed/disabled during reconcile (RFC-0011 §7.3). */
    if (r == LNV_OK) {
        lnv_uiev_validate_focus_after_reconcile_(ui);
        lnv_uipop_close_hidden_anchors_(ui);
    }

    /* 5. Measure & arrange dirty subtrees against current viewports (RFC-0011 §5, RFC-0023 §2.7.1). */
    if (r == LNV_OK && (ui->has_frame || ui->viewport_count > 0u)) {
        bool need_layout = ((ui->tree_dirty & (LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE)) != 0u);
        if (!need_layout && ui->viewport_count > 0u) {
            uint32_t vi;
            for (vi = 0u; vi < LNV_UI_MAX_VIEWPORTS; ++vi) {
                if (ui->viewports[vi].active &&
                    (ui->viewports[vi].dirty & (LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE)) != 0u) {
                    need_layout = true;
                    break;
                }
            }
        }
        if (need_layout) {
            ui->cursor_stale = true;
            r = lnv_uilay_run_(ui);
            if (r == LNV_OK) {
                if (ui->mirrors_check != NULL) ui->mirrors_check(ui);
                lnv_ui_apply_ime_avoidance_(ui);
                lnv_uiev_resync_active_ime_rect_(ui, false);
            }
        } else {
            float prev_pan_y = ui->ime_pan_y;
            lnv_ui_apply_ime_avoidance_(ui);
            if (ui->ime_pan_y != prev_pan_y) {
                ui->cursor_stale = true;
                lnv_uiev_resync_active_ime_rect_(ui, false);
            } else {
                /* A transform or a card that turns moves what is seen without a layout. */
                if (ui->popups.count > 0u && lnv_uipop_anchors_moved_(ui)) {
                    ui->cursor_stale = true;
                    lnv_uipop_layout_alone_(ui);
                }
                lnv_uiev_resync_active_ime_rect_(ui, true);
            }
        }
    }
    if (r == LNV_OK && ui->motion != NULL) ui->motion->hooks->end_layout(ui);
    if (r == LNV_OK && ui->sticky_nodes.count > 0u) lnv_uisticky_check_(ui); /* now it is known what goes with a motion */
    /* Clear layout/render/semantic dirty bits handled by steps 1..5 BEFORE Step 5b/7 callbacks so
       mutations made by PROPERTY_CHANGED handlers or semantic observers stay dirty (KI-098 / 10#11).
       Clear the same bits on active secondary viewports too so idle floating aux windows stop
       spinning lnv_ui_needs_frame (KI-1116). */
    if (r == LNV_OK) {
        const uint32_t step5_mask = LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER |
                                    LNV_UI_DIRTY_SEMANTICS;
        uint32_t vi;
        ui->tree_dirty &= ~step5_mask;
        ui->tree_dirty |= lnv_ui_marks_after_layout_(ui);
        if (ui->viewport_count > 0u) {
            for (vi = 0u; vi < LNV_UI_MAX_VIEWPORTS; ++vi) {
                if (ui->viewports[vi].active) {
                    ui->viewports[vi].dirty &= ~step5_mask;
                }
            }
        }
    }

    /* 5b. Emit deferred LNV_UI_EVENT_PROPERTY_CHANGED after layout so subscribers see new bounds (RFC-0011 §7.1). */
    if (r == LNV_OK && ui->ev_prop_changes.count > 0u) {
        lnv_uiev_flush_prop_changes_(ui);
    }
    if (ui->ev_prop_lost && (r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY)) { /* said once, together with the rest */
        ui->ev_prop_lost = false;
        ui->tree_dirty |= LNV_UI_DIRTY_RENDER; /* who hears of an error does not draw, so there has to be another frame */
        bound = LNV_ERR_OUT_OF_MEMORY;
    }
    if (r == LNV_OK && ui->has_split_resized) ui->kind.split_flush_resize(ui);

    /* 6. Reclaim unused stale style sets and compiled themes only when themes or registry changed. */
    if (r == LNV_OK && ui->style_gc_needed) {
        lnv_uistyle_gc_(ui);
    }

    /* 7. Deliver batched incremental semantic change events once layout/style/focus settled (RFC-0017 §3.2).
       lnv_uisem_flush_ clears LNV_UI_DIRTY_SEMANTICS before invoking the observer so observer mutations persist. */
    if (r == LNV_OK) {
        lnv_uisem_flush_(ui);
    }

    /* 8. Pre-create/re-upload bitmap icons before render2d_begin so first frame draws pixels (RFC-0028 §1.4). */
    if (r == LNV_OK) {
        lnv_ui_icons_prepare_render_(ui);
    }

    /* 9. The cursor, once everything is where and what it is now: events come only from step 2. */
    lnv_uiev_refresh_cursor_(ui);

    ui->in_update = false;
    lnv_ui_flush_deferred_destroys_(ui);
    if (ui->drag != NULL) ui->drag->hooks->updated(ui);
    return r != LNV_OK ? r : bound;
}

bool lnv_ui_needs_frame(const LnvUi *ui, int64_t *out_deadline_ns)
{
    int64_t deadline = INT64_MAX;
    bool has_posted = false;
    if (out_deadline_ns != NULL) *out_deadline_ns = INT64_MAX;
    if (ui == NULL) return false;
    if (lnv_context_check_thread(ui->ctx) != LNV_OK) return false;

    has_posted = lnv_atomic_load_u32(&ui->post_count, LNV_ORDER_ACQUIRE) != 0u;

    if (ui->tree_dirty != 0u || has_posted || ui->less_motion != lnv_ui_less_motion_(ui) || lnv_uibind_needs_frame_(ui) ||
        (ui->kind.list_view != NULL && ui->kind.list_view->needs_frame(ui)) || lnv_uisem_needs_frame_(ui) || lnv_uiscroll_needs_frame_(ui)) {
        return true;
    }
    {
        const LnvUiLate_ *l;
        for (l = ui->late; l != NULL; l = l->next) {
            if (l->at_ns <= 0 || (ui->has_frame && l->at_ns <= ui->frame.time_ns)) return true;
            if (l->at_ns < deadline) deadline = l->at_ns;
        }
    }
    if (ui->viewport_count > 0u) {
        uint32_t vi;
        for (vi = 0u; vi < LNV_UI_MAX_VIEWPORTS; ++vi) {
            if (ui->viewports[vi].active && ui->viewports[vi].dirty != 0u) return true;
        }
    }
    if (ui->drag != NULL && ui->drag->hooks->needs_frame(ui, &deadline)) return true;
    if (ui->tab_switch != NULL && lnv_uitsw_needs_frame_(ui, &deadline)) return true;
    if (ui->zoom != NULL && ui->zoom->hooks->needs_frame(ui)) return true;
    if (ui->motion != NULL && ui->motion->hooks->needs_frame(ui, &deadline)) return true;
    if (ui->machines != NULL && ui->machines->hooks->needs_frame(ui, &deadline)) return true;
    if (lnv_uiev_needs_frame_(ui, &deadline) || lnv_uisb_needs_frame_(ui, &deadline)) return true;
    {
        int64_t anim_deadline = INT64_MAX;
        if (lnv_uianim_needs_frame_(ui, &anim_deadline)) return true;
        if (anim_deadline < deadline) deadline = anim_deadline;
    }
    if (out_deadline_ns != NULL) *out_deadline_ns = deadline;
    return false;
}

void lnv_ui_finish_motion(LnvUi *ui)
{
    if (ui == NULL || lnv_ui_check_mutable_(ui, "lnv_ui_finish_motion") != LNV_OK) return;
    if (ui->motion != NULL) ui->motion->hooks->finish(ui);
    if (ui->machines != NULL) ui->machines->hooks->finish(ui);
}

void lnv_ui_invalidate(LnvUi *ui)
{
    LnvUiNode_ *root;
    uint32_t vi;
    if (ui == NULL) return;
    if (lnv_ui_enter_(ui, "lnv_ui_invalidate") != LNV_OK) return;
    root = lnv_ui_get_node_(ui, ui->root);
    if (root != NULL) root->dirty |= LNV_UI_DIRTY_ALL;
    for (vi = 0u; vi < LNV_UI_MAX_VIEWPORTS; ++vi) {
        if (ui->viewports[vi].active) {
            LnvUiNode_ *vr = lnv_ui_get_node_(ui, ui->viewports[vi].root);
            if (vr != NULL) vr->dirty |= LNV_UI_DIRTY_ALL;
            ui->viewports[vi].dirty |= LNV_UI_DIRTY_ALL;
        }
    }
    ui->tree_dirty |= LNV_UI_DIRTY_ALL;
}

void lnv_node_invalidate_render(LnvUi *ui, LnvNode node)
{
    const LnvUiClassEntry_ *cls;
    LnvUiNode_ *n;
    if (ui == NULL || node.id == 0u) return;
    if (lnv_ui_enter_(ui, "lnv_node_invalidate_render") != LNV_OK) return;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return;
    cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    if (cls != NULL && cls->resolved_cb.hit_test != NULL) ui->cursor_stale = true; /* it can have another shape now */
    n->dirty |= (uint16_t)LNV_UI_DIRTY_RENDER;
    ui->tree_dirty |= LNV_UI_DIRTY_RENDER;
}

LnvResult lnv_ui_post(LnvUi *ui, LnvUiTaskFn fn, void *user)
{
    LnvUiPostedTask_ task;
    LnvResult r;
    void (*wake_fn)(void *) = NULL;
    void *wake_user = NULL;
    LNV_VERIFY_ARG(ui != NULL && fn != NULL);
    task.fn = fn;
    task.user = user;
    lnv_mutex_lock(&ui->post_mutex);
    if (ui->post_queue.count >= LNV_UI_MAX_POSTED_TASKS) {
        lnv_mutex_unlock(&ui->post_mutex);
        return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "lnv_ui_post: max posted tasks (%u) exceeded",
                            (unsigned)LNV_UI_MAX_POSTED_TASKS);
    }
    r = lnv_vec_push(&ui->post_queue, &task);
    if (r == LNV_OK) {
        lnv_atomic_store_u32(&ui->post_count, (uint32_t)ui->post_queue.count, LNV_ORDER_RELEASE);
        if (ui->has_host && ui->host.request_frame != NULL) {
            wake_fn = ui->host.request_frame;
            wake_user = ui->host.user;
        }
    }
    lnv_mutex_unlock(&ui->post_mutex);
    if (wake_fn != NULL) wake_fn(wake_user);
    return r;
}

LnvAnimDriver *lnv_ui_anim_driver(LnvUi *ui)
{
    if (ui == NULL) return NULL;
    if (lnv_ui_enter_(ui, "lnv_ui_anim_driver") != LNV_OK) return NULL;
    return ui->anim_driver;
}

LnvContext *lnv_ui_context(const LnvUi *ui)
{
    return ui != NULL ? ui->ctx : NULL;
}

/* ==== Public Node Tree APIs (RFC-0011 §3) ==================================================== */

LnvResult lnv_node_create(LnvUi *ui, LnvWidgetClassId widget, LnvNode *out_node)
{
    const LnvUiClassEntry_ *cls;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && out_node != NULL);
    out_node->id = 0u;
    r = lnv_ui_check_mutable_(ui, "lnv_node_create");
    if (r != LNV_OK) return r;
    cls = lnv_uireg_class_by_id_(ui, widget);
    if (cls == NULL) {
        return lnv_ui_fail_(ui, LNV_ERR_NOT_FOUND, "lnv_node_create: widget class %u is not registered; call its lnv_ui_register_widget_* function first", (unsigned)widget);
    }
    if (cls->abstract_class || cls->id == LNV_WIDGET_ROOT) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_create: class '%s' cannot be instantiated", cls->name);
    }
    return lnv_uitree_create_node_(ui, cls, false, out_node);
}

LnvResult lnv_node_create_by_name(LnvUi *ui, const char *widget_name, LnvNode *out_node)
{
    LnvWidgetClassId cid = 0u;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && widget_name != NULL && out_node != NULL);
    out_node->id = 0u;
    r = lnv_ui_find_widget(ui, widget_name, &cid);
    if (r != LNV_OK) return r;
    return lnv_node_create(ui, cid, out_node);
}

static void lnv_uitree_mark_teardown_rec_(LnvUi *ui, LnvNode node)
{
    LnvNode stack_nodes[LNV_UI_MAX_DEPTH + 4u];
    uint32_t sp = 0u;
    LnvUiNode_ *cur = lnv_ui_get_node_(ui, node);
    if (cur != NULL) {
        cur->flags |= (uint16_t)LNV_UI_NODE_FLAG_TEARDOWN;
        if (cur->first_child.id != 0u) {
            stack_nodes[sp++] = cur->first_child;
        }
    }
    while (sp > 0u) {
        cur = lnv_ui_get_node_(ui, stack_nodes[sp - 1u]);
        if (cur == NULL) {
            sp--;
            continue;
        }
        cur->flags |= (uint16_t)LNV_UI_NODE_FLAG_TEARDOWN;
        stack_nodes[sp - 1u] = cur->next_sibling;
        if (stack_nodes[sp - 1u].id == 0u) {
            sp--;
        }
        if (cur->first_child.id != 0u && sp < LNV_UI_MAX_DEPTH + 4u) {
            stack_nodes[sp++] = cur->first_child;
        }
    }
}

void lnv_node_destroy(LnvUi *ui, LnvNode node)
{
    LnvUiNode_ *n;
    if (ui == NULL || node.id == 0u) return;
    if (lnv_ui_check_mutable_(ui, "lnv_node_destroy") != LNV_OK) return;
    if (ui->drag != NULL) ui->drag->hooks->node_leaving(ui, node);
    if (ui->tab_switch != NULL) lnv_uitsw_node_leaving_(ui, node);
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) {
        lnv_ui_flush_deferred_destroys_(ui); /* a handler in there has destroyed it: it is gone when this returns */
        return;
    }
    if ((n->flags & LNV_UI_NODE_FLAG_ROOT) != 0u) {
        (void)lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_destroy: root node cannot be destroyed");
        return;
    }
    if ((n->flags & LNV_UI_NODE_FLAG_POPUP_ROOT) != 0u) {
        /* Mark teardown BEFORE closing the popup so FOCUS_LOST on editors inside it does not commit
         * partial edits or emit change/commit events (KI-2125 #3). */
        lnv_uitree_mark_teardown_rec_(ui, node);
        /* Close open popup first so POPUP_CLOSED fires and focus restores to prev_focus. */
        lnv_ui_close_popup(ui, node);
        if (ui->tab_switch != NULL) lnv_uitsw_node_leaving_(ui, node);
        n = lnv_ui_get_node_(ui, node);
        if (n == NULL) {
            lnv_ui_flush_deferred_destroys_(ui);
            return;
        }
    }
    /* Unlinking notifies a TabView parent, unregistering secondary viewports notifies host
       destroy_floating_window, and moving focus out dispatches FOCUS_LOST/GAINED: user code that may
       destroy this node again, or others. Hold callback_depth so nothing is reclaimed while `n` is in
       use, notify semantics BEFORE unregistering viewports so NODE_DESTROYED captures the pre-destroy
       viewport ID, then look the node up again (ui_internal.h, re-entrancy rules). */
    ui->callback_depth++;
    {
        LnvNode old_parent = n->parent;
        LnvViewportId mot_vp = LNV_VIEWPORT_MAIN;
        LnvRect mot_local = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
        LnvRect mot_win = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
        bool mot_was_vis = false;
        /* Mark the entire subtree as tearing down BEFORE unregistering viewports so re-entrant
           destroy_floating_window callbacks cannot register a new viewport inside it (KI-175). */
        lnv_uitree_mark_teardown_rec_(ui, node);
        if (ui->sem_observer != NULL || ui->sem_observer_v2 != NULL) {
            lnv_uitree_notify_destroyed_rec_(ui, node, old_parent);
        }
        if (ui->viewport_count > 0u) {
            bool removed_any;
            do {
                uint32_t vi;
                removed_any = false;
                for (vi = 0u; vi < LNV_UI_MAX_VIEWPORTS; ++vi) {
                    if (!ui->viewports[vi].active) continue;
                    if (ui->viewports[vi].root.id == node.id ||
                        lnv_uitree_is_ancestor_(ui, node, ui->viewports[vi].root)) {
                        LnvViewportId vid = ui->viewports[vi].id;
                        (void)lnv_ui_viewport_destroy_(ui, vid, true);
                        removed_any = true;
                        break;
                    }
                }
            } while (removed_any);
        }
        n = lnv_ui_get_node_(ui, node);
        if (n != NULL) {
            old_parent = n->parent;
            if (ui->motion != NULL && !ui->ui_destroying) {
                mot_vp = lnv_ui_node_viewport_(ui, node);
                mot_local = n->layout.bounds;
                mot_win = lnv_node_window_bounds(ui, node);
                mot_was_vis = (n->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) != 0u;
            }
            lnv_uitree_unlink_(ui, n);
            lnv_uiev_on_node_detach_(ui, n, old_parent);
        }
        n = lnv_ui_get_node_(ui, node);
        if (n != NULL) {
            lnv_uitree_mark_destroying_rec_(ui, n);
            if (ui->motion != NULL && !ui->ui_destroying) {
                (void)ui->motion->hooks->on_node_destroy(ui, node, old_parent, mot_vp, mot_local, mot_win, mot_was_vis);
            }
        }
    }
    ui->callback_depth--;
    if (ui->callback_depth > 0u) {
        if (n != NULL && lnv_vec_push(&ui->deferred_destroys, &node) != LNV_OK) ui->deferred_overflow = true;
    } else {
        lnv_uitree_reclaim_rec_(ui, node);
        lnv_ui_flush_deferred_destroys_(ui);
    }
}

LnvNode lnv_ui_root(const LnvUi *ui)
{
    LnvNode none = {0u};
    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK) return none;
    return ui->root;
}

static bool lnv_uitree_subtree_has_viewport_root_(const LnvUi *ui, LnvNode root_h)
{
    uint32_t i;
    if (ui == NULL || root_h.id == 0u) return false;
    for (i = 0u; i < LNV_UI_MAX_VIEWPORTS; ++i) {
        if (!ui->viewports[i].active) continue;
        if (ui->viewports[i].root.id == root_h.id || lnv_uitree_is_ancestor_(ui, root_h, ui->viewports[i].root)) {
            return true;
        }
    }
    for (i = 0u; i < ui->pending_vp_count; ++i) {
        LnvNode pr = ui->pending_vp_roots[i];
        if (pr.id != 0u && (pr.id == root_h.id || lnv_uitree_is_ancestor_(ui, root_h, pr))) {
            return true;
        }
    }
    return false;
}

static bool lnv_uitree_node_in_secondary_viewport_(const LnvUi *ui, LnvNode node)
{
    uint32_t i;
    if (ui == NULL || node.id == 0u) return false;
    if (lnv_ui_node_viewport_(ui, node) != LNV_VIEWPORT_MAIN) return true;
    for (i = 0u; i < ui->pending_vp_count; ++i) {
        LnvNode pr = ui->pending_vp_roots[i];
        if (pr.id != 0u && (pr.id == node.id || lnv_uitree_is_ancestor_(ui, pr, node))) {
            return true;
        }
    }
    return false;
}

/* A node that can still go somewhere. One that is being destroyed, or is in such a one, still answers while the handlers hear of
 * that; but it is gone after them, so nobody may keep it, and it stays where it is (KI-2204). */
static LnvUiNode_ *lnv_uitree_movable_(const LnvUi *ui, LnvNode node)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    return n != NULL && (n->flags & LNV_UI_NODE_FLAG_TEARDOWN) == 0u ? n : NULL;
}

/* Validates moving `child` under `parent` before `before` (RFC-0011 §3). Sets `*out_noop` when `before` is
   `child` itself. Used before the move and again after the callbacks that unlinking `child` can run. */
static LnvResult lnv_uitree_check_insert_(LnvUi *ui, LnvNode parent, LnvNode child, LnvNode before, bool part, const char *fn,
                                          LnvUiNode_ **out_pn, LnvUiNode_ **out_cn, LnvUiNode_ **out_bn, bool *out_noop)
{
    LnvUiNode_ *pn, *cn, *bn = NULL;
    const LnvUiClassEntry_ *pcls;
    bool same_parent;
    uint32_t pdepth, cheight;

    *out_noop = false;
    pn = lnv_ui_get_node_(ui, parent);
    cn = lnv_uitree_movable_(ui, child);
    if (pn == NULL || cn == NULL) return LNV_ERR_STALE_HANDLE;
    if ((cn->flags & LNV_UI_NODE_FLAG_ROOT) != 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: root node cannot be moved", fn);
    }
    if ((cn->flags & LNV_UI_NODE_FLAG_POPUP_ROOT) != 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "%s: node is currently open as a popup", fn);
    }
    if ((cn->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) != 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION,
                            "%s: node is the root of an active secondary viewport", fn);
    }
    if ((ui->viewport_count > 0u || ui->pending_vp_count > 0u) &&
        lnv_uitree_node_in_secondary_viewport_(ui, parent) && lnv_uitree_subtree_has_viewport_root_(ui, child)) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION,
                            "%s: moving subtree would nest secondary viewports", fn);
    }
    if (before.id != 0u) {
        bn = lnv_ui_get_node_(ui, before);
        if (bn == NULL) return LNV_ERR_STALE_HANDLE;
        if (bn->parent.id != parent.id) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: 'before' is not a child of 'parent'", fn);
        }
        if (before.id == child.id) {
            *out_noop = true;
            return LNV_OK;
        }
    }
    if (lnv_uitree_is_ancestor_(ui, child, parent)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: cycle detected", fn);
    }

    pcls = lnv_uireg_class_by_slot_(ui, pn->class_slot);
    if (pcls == NULL) return LNV_ERR_PRECONDITION;
    same_parent = (cn->parent.id == parent.id);
    if (part) {
        /* no content, so what the class says about that does not matter */
    } else if (pcls->content == LNV_CONTENT_NONE) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: '%s' does not accept children", fn, pcls->name);
    } else if (pcls->content == LNV_CONTENT_SINGLE && !same_parent) {
        LnvNode ch = pn->first_child;
        while (ch.id != 0u) {
            const LnvUiNode_ *in = lnv_ui_get_node_(ui, ch);
            if (in == NULL || (in->flags & LNV_UI_NODE_FLAG_PART) == 0u) {
                return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: '%s' accepts at most one child", fn, pcls->name);
            }
            ch = in->next_sibling;
        }
    }

    pdepth = lnv_uitree_depth_from_root_(ui, pn);
    cheight = lnv_uitree_subtree_height_(ui, cn);
    if (pdepth + 1u + cheight > LNV_UI_MAX_DEPTH) {
        return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "%s: tree depth exceeds %u", fn,
                            (unsigned)LNV_UI_MAX_DEPTH);
    }
    *out_pn = pn;
    *out_cn = cn;
    *out_bn = bn;
    return LNV_OK;
}

LnvResult lnv_uitree_insert_(LnvUi *ui, LnvNode parent, LnvNode child, LnvNode before, bool part, const char *fn)
{
    LnvUiNode_ *pn = NULL, *cn = NULL, *bn = NULL;
    LnvResult r;
    bool noop = false;

    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, fn);
    if (r != LNV_OK) return r;
    cn = lnv_ui_get_node_(ui, child);
    if (cn != NULL && cn->parent.id == parent.id && (cn->flags & LNV_UI_NODE_FLAG_PART) != 0u) part = true; /* and stays one */
    r = lnv_uitree_check_insert_(ui, parent, child, before, part, fn, &pn, &cn, &bn, &noop);
    if (r != LNV_OK || noop) return r;

    if (cn->parent.id == parent.id && lnv_ui_kind_(ui, pn) == LNV_WIDGET_TAB_VIEW) return ui->kind.tab_view->move_page(ui, parent, child, before);
    if (cn->parent.id != 0u) {
        /* Unlinking may notify a TabView and move focus out of `child`: user code that may destroy or move any
           of the three nodes. Hold callback_depth so nothing is reclaimed, then validate again from the handles
           (ui_internal.h, re-entrancy rules). */
        LnvNode old_parent = cn->parent;
        bool had_hidden_focus = (old_parent.id != parent.id) && lnv_uisem_child_had_hidden_focus_(ui, old_parent, child);
        ui->callback_depth++;
        lnv_uitree_unlink_(ui, cn);
        if (old_parent.id != parent.id) {
            lnv_uiev_on_node_detach_(ui, cn, old_parent);
            if (had_hidden_focus) lnv_uisem_notify_structure_forced_(ui, old_parent);
            else lnv_uisem_notify_structure_(ui, old_parent);
        }
        ui->callback_depth--;
        r = lnv_uitree_check_insert_(ui, parent, child, before, part, fn, &pn, &cn, &bn, &noop);
        if (r == LNV_OK && !noop && cn->parent.id != 0u) {
            r = lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "%s: a callback re-attached the node", fn);
        }
        if (r != LNV_OK || noop) {
            lnv_ui_flush_deferred_destroys_(ui);
            return r;
        }
    }
    cn->parent = parent;
    if (part) cn->flags |= (uint16_t)LNV_UI_NODE_FLAG_PART;
    if (bn != NULL) {
        cn->next_sibling = before;
        cn->prev_sibling = bn->prev_sibling;
        if (bn->prev_sibling.id != 0u) {
            LnvUiNode_ *prev = lnv_ui_get_node_(ui, bn->prev_sibling);
            if (prev != NULL) prev->next_sibling = child;
        } else {
            pn->first_child = child;
        }
        bn->prev_sibling = child;
    } else {
        cn->prev_sibling = pn->last_child;
        cn->next_sibling.id = 0u;
        if (pn->last_child.id != 0u) {
            LnvUiNode_ *last = lnv_ui_get_node_(ui, pn->last_child);
            if (last != NULL) last->next_sibling = child;
        } else {
            pn->first_child = child;
        }
        pn->last_child = child;
    }
    pn->child_count++;
    if (ui->machines != NULL) ui->machines->find = true;
    if (cn->layout_cache.z_index != 0) pn->flags |= (uint16_t)LNV_UI_NODE_FLAG_NONZERO_Z_CHILD;
    if (ui->drag != NULL) ui->drag->hooks->nodes_changed(ui, parent);
    lnv_ui_mark_node_dirty_(ui, cn, LNV_UI_DIRTY_ALL);
    lnv_ui_mark_node_dirty_(ui, pn, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    if (lnv_ui_kind_(ui, pn) == LNV_WIDGET_TAB_VIEW && (pn->flags & LNV_UI_NODE_FLAG_DESTROYING) == 0u) {
        ui->callback_depth++;
        ui->kind.tab_view->child_inserted(ui, parent, child);
        ui->callback_depth--;
    }
    if (lnv_uisem_child_had_hidden_focus_(ui, parent, child)) lnv_uisem_notify_structure_forced_(ui, parent);
    else lnv_uisem_notify_structure_(ui, parent);
    lnv_ui_flush_deferred_destroys_(ui);
    return LNV_OK;
}

/* `child` has no parent, and it has been looked at whether it can have this one. */
static void lnv_uitree_link_last_(LnvUi *ui, LnvUiNode_ *pn, LnvUiNode_ *cn)
{
    cn->parent = pn->self_handle;
    cn->prev_sibling = pn->last_child;
    cn->next_sibling.id = 0u;
    if (pn->last_child.id != 0u) {
        LnvUiNode_ *last = lnv_ui_get_node_(ui, pn->last_child);
        if (last != NULL) last->next_sibling = cn->self_handle;
    } else {
        pn->first_child = cn->self_handle;
    }
    pn->last_child = cn->self_handle;
    pn->child_count++;
    if (ui->machines != NULL) ui->machines->find = true;
    if (cn->layout_cache.z_index != 0) pn->flags |= (uint16_t)LNV_UI_NODE_FLAG_NONZERO_Z_CHILD;
    cn->dirty |= (uint16_t)(LNV_UI_DIRTY_STYLE | LNV_UI_DIRTY_INHERIT | LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE |
                            LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    if (lnv_uisem_child_had_hidden_focus_(ui, pn->self_handle, cn->self_handle)) lnv_uisem_notify_structure_forced_(ui, pn->self_handle);
    else lnv_uisem_notify_structure_(ui, pn->self_handle);
}

LnvResult lnv_uitree_attach_internal_(LnvUi *ui, LnvNode parent, LnvNode child)
{
    LnvUiNode_ *pn = lnv_ui_get_node_(ui, parent);
    LnvUiNode_ *cn = lnv_uitree_movable_(ui, child);
    uint32_t pdepth, cheight;
    if (pn == NULL || cn == NULL) return LNV_ERR_STALE_HANDLE;
    if (cn->parent.id == parent.id) return LNV_OK;
    if ((cn->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) != 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION,
                            "lnv_uitree_attach_internal_: node is the root of an active secondary viewport");
    }
    if ((ui->viewport_count > 0u || ui->pending_vp_count > 0u) &&
        lnv_uitree_node_in_secondary_viewport_(ui, parent) && lnv_uitree_subtree_has_viewport_root_(ui, child)) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION,
                            "lnv_uitree_attach_internal_: moving subtree would nest secondary viewports");
    }
    if (lnv_uitree_is_ancestor_(ui, child, parent)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_uitree_attach_internal_: cycle detected");
    }
    pdepth = lnv_uitree_depth_from_root_(ui, pn);
    cheight = lnv_uitree_subtree_height_(ui, cn);
    if (pdepth + 1u + cheight > LNV_UI_MAX_DEPTH) {
        return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "lnv_uitree_attach_internal_: tree depth exceeds %u",
                            (unsigned)LNV_UI_MAX_DEPTH);
    }
    if (cn->parent.id != 0u) {
        /* Same as lnv_node_insert_before: callbacks run while unlinking; re-check both nodes afterwards. */
        LnvNode old_parent = cn->parent;
        bool had_hidden_focus = lnv_uisem_child_had_hidden_focus_(ui, old_parent, child);
        ui->callback_depth++;
        lnv_uitree_unlink_(ui, cn);
        lnv_uiev_on_node_detach_(ui, cn, old_parent);
        if (had_hidden_focus) lnv_uisem_notify_structure_forced_(ui, old_parent);
        else lnv_uisem_notify_structure_(ui, old_parent);
        ui->callback_depth--;
        pn = lnv_ui_get_node_(ui, parent);
        cn = lnv_uitree_movable_(ui, child);
        if (pn == NULL || cn == NULL) return LNV_ERR_STALE_HANDLE;
        if (cn->parent.id != 0u) return LNV_ERR_PRECONDITION;
        if ((cn->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) != 0u) return LNV_ERR_PRECONDITION;
        if ((ui->viewport_count > 0u || ui->pending_vp_count > 0u) &&
            lnv_uitree_node_in_secondary_viewport_(ui, parent) && lnv_uitree_subtree_has_viewport_root_(ui, child)) {
            return LNV_ERR_PRECONDITION;
        }
        if (lnv_uitree_is_ancestor_(ui, child, parent)) return LNV_ERR_INVALID_ARGUMENT;
        pdepth = lnv_uitree_depth_from_root_(ui, pn);
        cheight = lnv_uitree_subtree_height_(ui, cn);
        if (pdepth + 1u + cheight > LNV_UI_MAX_DEPTH) {
            return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "lnv_uitree_attach_internal_: tree depth exceeds %u",
                                (unsigned)LNV_UI_MAX_DEPTH);
        }
    }
    lnv_uitree_link_last_(ui, pn, cn);
    return LNV_OK;
}

LnvResult lnv_uitree_may_rehang_(const LnvUi *ui, LnvNode child, LnvNode parent, bool secondary)
{
    const LnvUiNode_ *cn = lnv_ui_get_node_(ui, child), *pn = lnv_ui_get_node_(ui, parent);
    if (cn == NULL || pn == NULL) return LNV_ERR_STALE_HANDLE;
    if (secondary && ui->viewport_count > 0u && lnv_uitree_subtree_has_viewport_root_(ui, child)) return LNV_ERR_PRECONDITION;
    return lnv_uitree_depth_from_root_(ui, pn) + 1u + lnv_uitree_subtree_height_(ui, cn) <= LNV_UI_MAX_DEPTH ? LNV_OK : LNV_ERR_LIMIT_EXCEEDED;
}

void lnv_uitree_rehang_(LnvUi *ui, LnvNode child, LnvNode parent)
{
    LnvUiNode_ *pn = lnv_ui_get_node_(ui, parent), *cn = lnv_ui_get_node_(ui, child);
    LnvNode old_parent;
    uint16_t hidden;
    bool had_hidden_focus;
    if (pn == NULL || cn == NULL || cn->parent.id == 0u || cn->parent.id == parent.id) return;
    old_parent = cn->parent;
    had_hidden_focus = lnv_uisem_child_had_hidden_focus_(ui, old_parent, child);
    hidden = (uint16_t)(cn->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT);
    lnv_uitree_unlink_(ui, cn);
    cn->flags |= hidden;
    lnv_uilay_root_left_(ui);
    if (had_hidden_focus) lnv_uisem_notify_structure_forced_(ui, old_parent);
    else lnv_uisem_notify_structure_(ui, old_parent);
    lnv_uitree_link_last_(ui, pn, cn);
    lnv_uilay_invalidate_subtree_measure_ext_(ui, child);   /* the other window can have another scale */
    lnv_ui_mark_node_dirty_(ui, cn, LNV_UI_DIRTY_ALL);
}

void lnv_uitree_detach_internal_(LnvUi *ui, LnvNode child)
{
    LnvUiNode_ *cn = lnv_ui_get_node_(ui, child);
    LnvNode old_parent;
    if (cn == NULL || cn->parent.id == 0u) return;
    old_parent = cn->parent;
    ui->callback_depth++; /* callers hold raw pointers: nothing may be reclaimed here */
    lnv_uisem_notify_node_destroyed_(ui, cn, old_parent);
    if (ui->motion != NULL) ui->motion->hooks->forget(ui, child); /* kept for something else, a row of a list for another row */
    lnv_uitree_unlink_(ui, cn);
    lnv_uiev_on_node_detach_(ui, cn, old_parent);
    ui->callback_depth--;
}

void lnv_uitree_move_child_before_(LnvUi *ui, LnvNode parent, LnvNode child, LnvNode before)
{
    LnvUiNode_ *pn = lnv_ui_get_node_(ui, parent);
    LnvUiNode_ *cn = lnv_ui_get_node_(ui, child);
    LnvUiNode_ *bn = (before.id != 0u) ? lnv_ui_get_node_(ui, before) : NULL;
    if (pn == NULL || cn == NULL || cn->parent.id != parent.id) return;
    if (before.id != 0u && (bn == NULL || bn->parent.id != parent.id || before.id == child.id)) return;
    /* Already in position? */
    if (before.id == 0u && pn->last_child.id == child.id) return;
    if (before.id != 0u && cn->next_sibling.id == before.id) return;

    /* Unlink child from parent's sibling list without clearing parent or firing detach events. */
    if (cn->prev_sibling.id != 0u) {
        LnvUiNode_ *prev = lnv_ui_get_node_(ui, cn->prev_sibling);
        if (prev != NULL) prev->next_sibling = cn->next_sibling;
    } else if (pn->first_child.id == child.id) {
        pn->first_child = cn->next_sibling;
    }
    if (cn->next_sibling.id != 0u) {
        LnvUiNode_ *next = lnv_ui_get_node_(ui, cn->next_sibling);
        if (next != NULL) next->prev_sibling = cn->prev_sibling;
    } else if (pn->last_child.id == child.id) {
        pn->last_child = cn->prev_sibling;
    }
    cn->prev_sibling.id = 0u;
    cn->next_sibling.id = 0u;

    /* Re-insert before `before` (or at tail if before == {0}). */
    if (bn != NULL) {
        cn->prev_sibling = bn->prev_sibling;
        cn->next_sibling = before;
        if (bn->prev_sibling.id != 0u) {
            LnvUiNode_ *prev = lnv_ui_get_node_(ui, bn->prev_sibling);
            if (prev != NULL) prev->next_sibling = child;
        } else {
            pn->first_child = child;
        }
        bn->prev_sibling = child;
    } else {
        cn->prev_sibling = pn->last_child;
        cn->next_sibling.id = 0u;
        if (pn->last_child.id != 0u) {
            LnvUiNode_ *last = lnv_ui_get_node_(ui, pn->last_child);
            if (last != NULL) last->next_sibling = child;
        } else {
            pn->first_child = child;
        }
        pn->last_child = child;
    }
}

LnvResult lnv_node_insert_before(LnvUi *ui, LnvNode parent, LnvNode child, LnvNode before)
{
    return lnv_uitree_insert_(ui, parent, child, before, false, "lnv_node_insert_before");
}

LnvResult lnv_node_append(LnvUi *ui, LnvNode parent, LnvNode child)
{
    LnvNode none = {0u};
    return lnv_node_insert_before(ui, parent, child, none);
}

LnvResult lnv_node_detach(LnvUi *ui, LnvNode node)
{
    LnvUiNode_ *n;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_node_detach");
    if (r != LNV_OK) return r;
    n = lnv_uitree_movable_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    if ((n->flags & LNV_UI_NODE_FLAG_ROOT) != 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_detach: root node cannot be detached");
    }
    if ((n->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) != 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION,
                            "lnv_node_detach: node is the root of an active secondary viewport");
    }
    /* Callbacks run while unlinking (see lnv_node_destroy): hold callback_depth, then look `n` up again. */
    ui->callback_depth++;
    {
        LnvNode old_parent = n->parent;
        if (ui->motion != NULL && old_parent.id != 0u) {
            ui->motion->hooks->on_node_detach(ui, n, old_parent, lnv_ui_node_viewport_(ui, node),
                                              lnv_node_window_bounds(ui, node));
        }
        if (old_parent.id != 0u) {
            lnv_uisem_notify_node_destroyed_(ui, n, old_parent);
        }
        lnv_uitree_unlink_(ui, n);
        lnv_uiev_on_node_detach_(ui, n, old_parent);
    }
    ui->callback_depth--;
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_INHERIT | LNV_UI_DIRTY_STYLE);
    lnv_ui_flush_deferred_destroys_(ui);
    return LNV_OK;
}

LnvNode lnv_node_parent(const LnvUi *ui, LnvNode node)
{
    LnvNode none = {0u};
    const LnvUiNode_ *n = (ui != NULL && lnv_context_check_thread(ui->ctx) == LNV_OK) ? lnv_ui_get_node_(ui, node) : NULL;
    return n != NULL ? n->parent : none;
}

LnvNode lnv_node_first_child(const LnvUi *ui, LnvNode node)
{
    LnvNode none = {0u};
    const LnvUiNode_ *n = (ui != NULL && lnv_context_check_thread(ui->ctx) == LNV_OK) ? lnv_ui_get_node_(ui, node) : NULL;
    return n != NULL ? n->first_child : none;
}

LnvNode lnv_node_last_child(const LnvUi *ui, LnvNode node)
{
    LnvNode none = {0u};
    const LnvUiNode_ *n = (ui != NULL && lnv_context_check_thread(ui->ctx) == LNV_OK) ? lnv_ui_get_node_(ui, node) : NULL;
    return n != NULL ? n->last_child : none;
}

LnvNode lnv_node_next_sibling(const LnvUi *ui, LnvNode node)
{
    LnvNode none = {0u};
    const LnvUiNode_ *n = (ui != NULL && lnv_context_check_thread(ui->ctx) == LNV_OK) ? lnv_ui_get_node_(ui, node) : NULL;
    return n != NULL ? n->next_sibling : none;
}

LnvNode lnv_node_prev_sibling(const LnvUi *ui, LnvNode node)
{
    LnvNode none = {0u};
    const LnvUiNode_ *n = (ui != NULL && lnv_context_check_thread(ui->ctx) == LNV_OK) ? lnv_ui_get_node_(ui, node) : NULL;
    return n != NULL ? n->prev_sibling : none;
}

uint32_t lnv_node_child_count(const LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n = (ui != NULL && lnv_context_check_thread(ui->ctx) == LNV_OK) ? lnv_ui_get_node_(ui, node) : NULL;
    return n != NULL ? n->child_count : 0u;
}

bool lnv_node_is_valid(const LnvUi *ui, LnvNode node)
{
    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK) return false;
    return lnv_ui_get_node_(ui, node) != NULL;
}

LnvWidgetClassId lnv_node_widget(const LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n = (ui != NULL && lnv_context_check_thread(ui->ctx) == LNV_OK) ? lnv_ui_get_node_(ui, node) : NULL;
    return n != NULL ? n->widget_id : 0u;
}

LnvResult lnv_node_widget_state(LnvUi *ui, LnvNode node, LnvWidgetClassId expected_class, void **out_state)
{
    const LnvUiNode_ *n;
    const LnvUiClassEntry_ *cls;
    LnvResult r;
    if (out_state != NULL) *out_state = NULL;
    if (ui == NULL || expected_class == 0u || out_state == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    r = lnv_ui_enter_(ui, "lnv_node_widget_state");
    if (r != LNV_OK) return r;
    /* Built-in widget state layouts are private to src/ui and not part of the public ABI
     * (RFC-0023 §12.6 errata); only dynamically registered classes (>= LNV_UI_CUSTOM_ID_FIRST)
     * are exposed. */
    if (expected_class < LNV_UI_CUSTOM_ID_FIRST) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                            "lnv_node_widget_state: built-in widget class %u is not exposed",
                            expected_class);
    }
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) {
        return LNV_ERR_STALE_HANDLE;
    }
    if (n->widget_id < LNV_UI_CUSTOM_ID_FIRST) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                            "lnv_node_widget_state: node class %u is built-in (expected %u)",
                            n->widget_id, expected_class);
    }
    /* Only a class that the one of the node extends has a state in it (RFC-0043 §5.3). */
    for (cls = lnv_uireg_class_by_slot_(ui, n->class_slot); cls != NULL && cls->id != expected_class;) {
        cls = cls->extends ? lnv_ui_extended_(ui, cls) : NULL;
    }
    if (cls == NULL) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                            "lnv_node_widget_state: class mismatch (expected %u, actual %u)",
                            expected_class, n->widget_id);
    }
    *out_state = lnv_ui_state_(n, cls);
    return LNV_OK;
}

LnvResult lnv_node_set_name(LnvUi *ui, LnvNode node, const char *name)
{
    LnvUiNode_ *n;
    LnvResult r;
    uint32_t new_id = 0u;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_node_set_name");
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    if (name != NULL && name[0] != '\0') {
        size_t len = strlen(name);
        if (memchr(name, '/', len) != NULL) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_node_set_name: node name must not contain '/' (RFC-0015 §5.1)");
        }
        r = lnv_uival_intern_(&ui->strings, name, len, &new_id);
        if (r != LNV_OK) return r;
    }
    lnv_uival_str_release_(&ui->strings, n->name_str_id);
    n->name_str_id = new_id;
    if (ui->machines != NULL) ui->machines->find = true;
    return LNV_OK;
}

const char *lnv_node_name(const LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n;
    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK) return NULL;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL || n->name_str_id == 0u) return NULL;
    return lnv_uival_str_cstr_(&ui->strings, n->name_str_id, NULL);
}

static LnvNode lnv_uitree_find_strict_desc_(const LnvUi *ui, const LnvUiNode_ *parent,
                                            const char *name, size_t name_len)
{
    LnvNode c = parent->first_child;
    while (c.id != 0u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, c);
        LnvNode hit;
        if (cn == NULL) break;
        hit = lnv_uitree_find_rec_(ui, cn, name, name_len);
        if (hit.id != 0u) return hit;
        c = cn->next_sibling;
    }
    {
        LnvNode none = {0u};
        return none;
    }
}

LnvNode lnv_ui_find(const LnvUi *ui, LnvNode scope, const char *path)
{
    LnvNode none = {0u};
    const LnvUiNode_ *cur;
    const char *p;
    uint32_t seg_idx = 0u;
    if (ui == NULL || path == NULL || path[0] == '\0' || lnv_context_check_thread(ui->ctx) != LNV_OK) return none;
    cur = lnv_ui_get_node_(ui, scope.id != 0u ? scope : ui->root);
    if (cur == NULL) return none;

    p = path;
    while (true) {
        const char *slash = strchr(p, '/');
        size_t seg_len = (slash != NULL) ? (size_t)(slash - p) : strlen(p);
        LnvNode found;
        if (seg_len == 0u || seg_idx >= 64u) return none; /* empty segment or > 64 segments */
        if (seg_idx == 0u) {
            found = lnv_uitree_find_rec_(ui, cur, p, seg_len);
        } else {
            found = lnv_uitree_find_strict_desc_(ui, cur, p, seg_len);
        }
        if (found.id == 0u) return none;
        if (slash == NULL) return found;
        cur = lnv_ui_get_node_(ui, found);
        if (cur == NULL) return none;
        p = slash + 1;
        seg_idx++;
    }
}

void lnv_node_set_user(LnvUi *ui, LnvNode node, void *user)
{
    LnvUiNode_ *n;
    if (ui == NULL || lnv_ui_enter_(ui, "lnv_node_set_user") != LNV_OK) return;
    n = lnv_ui_get_node_(ui, node);
    if (n != NULL) n->user = user;
}

void *lnv_node_user(const LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n = (ui != NULL && lnv_context_check_thread(ui->ctx) == LNV_OK) ? lnv_ui_get_node_(ui, node) : NULL;
    return n != NULL ? n->user : NULL;
}

/* ==== Built-in UI String Override Table (RFC-0023 §8.3) ====================================== */

static const char *const k_lnv_builtin_strs_[LNV_UI_BUILTIN_STR_COUNT_] = {
    "Cut",        /* LNV_UI_STR_CUT */
    "Copy",       /* LNV_UI_STR_COPY */
    "Paste",      /* LNV_UI_STR_PASTE */
    "Select All", /* LNV_UI_STR_SELECT_ALL */
    "No items",   /* LNV_UI_STR_COMBO_EMPTY */
    "Dismiss",    /* LNV_UI_STR_TOAST_DISMISS */
    "Increment",  /* LNV_UI_STR_SPIN_INCREMENT */
    "Decrement",  /* LNV_UI_STR_SPIN_DECREMENT */
    "Moved to {0} of {1}", /* LNV_UI_STR_DRAG_MOVED */
    "Dropped {0} items",   /* LNV_UI_STR_DRAG_DROPPED */
    "Cannot drop here",    /* LNV_UI_STR_DRAG_REFUSED */
    "Drag cancelled",      /* LNV_UI_STR_DRAG_CANCELLED */
    "Today",               /* LNV_UI_STR_TODAY */
    "Previous",            /* LNV_UI_STR_PREVIOUS */
    "Next",                /* LNV_UI_STR_NEXT */
    "Saturation",          /* LNV_UI_STR_SATURATION */
    "Brightness",          /* LNV_UI_STR_BRIGHTNESS */
    "Hue",                 /* LNV_UI_STR_HUE */
    "Opacity",             /* LNV_UI_STR_OPACITY */
    "Hex color",           /* LNV_UI_STR_HEX_COLOR */
    "Time",                /* LNV_UI_STR_TIME */
    "modified",            /* LNV_UI_STR_TAB_MODIFIED */
    "pinned",              /* LNV_UI_STR_TAB_PINNED */
    "{0} of {1}",          /* LNV_UI_STR_TAB_POSITION */
    "The arrow keys turn it", /* LNV_UI_STR_VIEW_TURNS */
    "The arrow keys move it", /* LNV_UI_STR_VIEW_MOVES */
    "Move up",             /* LNV_UI_STR_MOVE_UP */
    "Move down",           /* LNV_UI_STR_MOVE_DOWN */
    "Expand",              /* LNV_UI_STR_EXPAND */
    "Collapse",            /* LNV_UI_STR_COLLAPSE */
    "More toolbar items",  /* LNV_UI_STR_TOOLBAR_MORE */
    "Type a command...",   /* LNV_UI_STR_PALETTE_PROMPT */
    "No matching commands",/* LNV_UI_STR_PALETTE_EMPTY */
    "Results: {0}",        /* LNV_UI_STR_PALETTE_COUNT */
    "Searching\xE2\x80\xA6",/* LNV_UI_STR_PALETTE_SEARCH */
    "Link",                /* LNV_UI_STR_LINK */
    "Tab",                 /* LNV_UI_STR_TAB */
    "Sorted ascending",    /* LNV_UI_STR_SORTED_UP */
    "Sorted descending",   /* LNV_UI_STR_SORTED_DOWN */
    "Partly checked",      /* LNV_UI_STR_PARTLY_CHECKED */
};

typedef char lnv_builtin_str_count_check_[
    (sizeof(k_lnv_builtin_strs_) / sizeof(k_lnv_builtin_strs_[0]) == LNV_UI_BUILTIN_STR_COUNT_) ? 1 : -1];

const char *lnv_ui_get_builtin_str_(const LnvUi *ui, LnvUiStringId id)
{
    if (id < LNV_UI_BUILTIN_STR_COUNT_) {
        if (ui != NULL && ui->string_overrides[id] != NULL) return ui->string_overrides[id];
        return k_lnv_builtin_strs_[id];
    }
    return "";
}

LnvResult lnv_ui_append_builtin_str_(const LnvUi *ui, LnvUiStringId id, uint32_t a, uint32_t b, LnvStrBuf *out)
{
    const char *from = lnv_ui_get_builtin_str_(ui, id);
    LnvResult r = LNV_OK;
    while (r == LNV_OK && *from != '\0') {
        if (from[0] == '{' && (from[1] == '0' || from[1] == '1') && from[2] == '}') {
            r = lnv_strbuf_appendf(out, "%u", (unsigned)(from[1] == '0' ? a : b));
            from += 3;
        } else {
            r = lnv_strbuf_append_char(out, *from++);
        }
    }
    return r;
}

LnvResult lnv_ui_set_string_overrides(LnvUi *ui, const LnvUiStringEntry *entries, uint32_t count)
{
    char *next_strs[LNV_UI_BUILTIN_STR_COUNT_];
    size_t next_caps[LNV_UI_BUILTIN_STR_COUNT_];
    bool seen[LNV_UI_BUILTIN_STR_COUNT_];
    size_t total_bytes = 0u;
    uint32_t i, cursor = 0u;
    uint64_t raw = 0u;
    void *payload = NULL;
    LnvResult r;

    if (ui == NULL || (entries == NULL && count > 0u)) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_ui_check_mutable_(ui, "lnv_ui_set_string_overrides");
    if (r != LNV_OK) return r;
    if (count > LNV_UI_STR_MAX_ENTRIES) return LNV_ERR_LIMIT_EXCEEDED;

    memset(next_strs, 0, sizeof(next_strs));
    memset(next_caps, 0, sizeof(next_caps));
    memset(seen, 0, sizeof(seen));

    for (i = 0u; i < count; ++i) {
        LnvUiStringId id = entries[i].id;
        const char *s = entries[i].utf8;
        size_t len;
        if (s == NULL) {
            r = LNV_ERR_INVALID_ARGUMENT;
            goto fail;
        }
        len = strlen(s);
        if (len > LNV_UI_STR_MAX_ENTRY_BYTES || total_bytes > LNV_UI_STR_MAX_TOTAL_BYTES - len) {
            r = LNV_ERR_LIMIT_EXCEEDED;
            goto fail;
        }
        total_bytes += len;
        if (!lnv_utf8_validate(s, len, NULL)) {
            r = LNV_ERR_INVALID_DATA;
            goto fail;
        }
        if (id < LNV_UI_BUILTIN_STR_COUNT_) {
            if (seen[id]) {
                r = LNV_ERR_INVALID_ARGUMENT;
                goto fail;
            }
            seen[id] = true;
            next_caps[id] = len + 1u;
            next_strs[id] = (char *)lnv_alloc(ui->alloc, next_caps[id], 1u);
            if (next_strs[id] == NULL) {
                r = LNV_ERR_OUT_OF_MEMORY;
                goto fail;
            }
            memcpy(next_strs[id], s, len + 1u);
        }
        /* Unknown future IDs (>= LNV_UI_BUILTIN_STR_COUNT_) are validated above and ignored per RFC-0023 §8.4 Rev2-OQ-3. */
    }

    for (i = 0u; i < LNV_UI_BUILTIN_STR_COUNT_; ++i) {
        if (ui->string_overrides[i] != NULL) {
            lnv_free(ui->alloc, ui->string_overrides[i], ui->string_override_caps[i], 1u);
        }
        ui->string_overrides[i] = next_strs[i];
        ui->string_override_caps[i] = next_caps[i];
    }

    while (lnv_handle_table_next(&ui->nodes, &cursor, &raw, &payload)) {
        LnvUiNode_ *n = (LnvUiNode_ *)payload;
        if (n != NULL) {
            const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
            if (cls != NULL && cls->uses_builtin_strs) {
                lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_RENDER);
                lnv_uisem_notify_name_(ui, lnv_semantic_id_node(n->self_handle));
            }
        }
    }
    return LNV_OK;

fail:
    for (i = 0u; i < LNV_UI_BUILTIN_STR_COUNT_; ++i) {
        if (next_strs[i] != NULL) lnv_free(ui->alloc, next_strs[i], next_caps[i], 1u);
    }
    return r;
}

/* ==== Multi-Viewport Lifecycle, Metrics, Focus & IME Routing (RFC-0023 §2.7.1) =============== */

LnvUiViewport_ *lnv_ui_viewport_find_(LnvUi *ui, LnvViewportId viewport)
{
    uint32_t i;
    if (ui == NULL || viewport == LNV_VIEWPORT_MAIN || ui->viewport_count == 0u) return NULL;
    for (i = 0u; i < LNV_UI_MAX_VIEWPORTS; ++i) {
        if (ui->viewports[i].active && ui->viewports[i].id == viewport) {
            return &ui->viewports[i];
        }
    }
    return NULL;
}

const LnvUiViewport_ *lnv_ui_viewport_find_const_(const LnvUi *ui, LnvViewportId viewport)
{
    uint32_t i;
    if (ui == NULL || viewport == LNV_VIEWPORT_MAIN || ui->viewport_count == 0u) return NULL;
    for (i = 0u; i < LNV_UI_MAX_VIEWPORTS; ++i) {
        if (ui->viewports[i].active && ui->viewports[i].id == viewport) {
            return &ui->viewports[i];
        }
    }
    return NULL;
}

bool lnv_ui_viewport_exists_(const LnvUi *ui, LnvViewportId viewport)
{
    if (ui == NULL) return false;
    if (viewport == LNV_VIEWPORT_MAIN) return true;
    return lnv_ui_viewport_find_const_(ui, viewport) != NULL;
}

LnvNode lnv_ui_viewport_root_(const LnvUi *ui, LnvViewportId viewport)
{
    LnvNode none = {0u};
    const LnvUiViewport_ *vp;
    if (ui == NULL) return none;
    if (viewport == LNV_VIEWPORT_MAIN) return ui->root;
    vp = lnv_ui_viewport_find_const_(ui, viewport);
    return vp != NULL ? vp->root : none;
}

LnvViewportId lnv_ui_node_viewport_(const LnvUi *ui, LnvNode node)
{
    LnvNode cur = node;
    uint32_t guard = 0u;
    if (ui == NULL || node.id == 0u || ui->viewport_count == 0u) return LNV_VIEWPORT_MAIN;
    while (cur.id != 0u && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, cur);
        if (n == NULL) break;
        if ((n->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) != 0u) {
            uint32_t i;
            for (i = 0u; i < LNV_UI_MAX_VIEWPORTS; ++i) {
                if (ui->viewports[i].active && ui->viewports[i].root.id == cur.id) {
                    return ui->viewports[i].id;
                }
            }
            break;
        }
        if ((n->flags & LNV_UI_NODE_FLAG_POPUP_ROOT) != 0u) {
            size_t i;
            for (i = 0u; i < ui->popups.count; ++i) {
                const LnvUiPopupEntry_ *pe = LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i);
                if (pe->content.id == cur.id) {
                    return pe->viewport;
                }
            }
            break;
        }
        cur = n->parent;
    }
    return LNV_VIEWPORT_MAIN;
}

float lnv_ui_effective_content_scale_(const LnvUi *ui, LnvNode node)
{
    if (ui == NULL) return 1.0f;
    if (ui->in_layout_depth > 0u && ui->layout_active_scale > 0.0f) {
        return ui->layout_active_scale;
    }
    if (ui->in_draw && ui->draw_active_scale > 0.0f) {
        return ui->draw_active_scale;
    }
    if (ui->viewport_count > 0u && node.id != 0u) {
        LnvViewportId vp = lnv_ui_node_viewport_(ui, node);
        if (vp != LNV_VIEWPORT_MAIN) {
            const LnvUiViewport_ *slot = lnv_ui_viewport_find_const_(ui, vp);
            if (slot != NULL && slot->metrics.content_scale > 0.0f) {
                return slot->metrics.content_scale;
            }
        }
    }
    return (ui->has_frame && ui->frame.content_scale > 0.0f) ? ui->frame.content_scale : 1.0f;
}

void lnv_ui_viewport_set_ime_state_ex_(LnvUi *ui, LnvViewportId viewport, const LnvTextInputConfig *cfg)
{
    LnvResult r = LNV_OK;
    bool called_host = false;
    bool enabled;
    if (ui == NULL || cfg == NULL) return;
    enabled = cfg->enabled;
    if (ui->ui_destroying && enabled) return;
    if (!enabled) ui->ime_session_gen++;
    else ui->ime_caret_told = cfg->caret_dip;
    if (viewport == LNV_VIEWPORT_MAIN) {
        ui->main_ime_active = enabled;
    } else {
        LnvUiViewport_ *slot = lnv_ui_viewport_find_(ui, viewport);
        if (slot != NULL) slot->ime_active = enabled;
    }
    if (!ui->has_host) return;
    if (ui->host.set_text_input_ex != NULL) {
        called_host = true;
        ui->callback_depth++;
        r = ui->host.set_text_input_ex(ui->host.user, viewport, cfg);
        ui->callback_depth--;
        if (ui->callback_depth == 0u && !ui->in_update) {
            lnv_ui_flush_deferred_destroys_(ui);
        }
    } else if (ui->host.set_text_input_viewport != NULL) {
        called_host = true;
        ui->callback_depth++;
        r = ui->host.set_text_input_viewport(ui->host.user, viewport, enabled, cfg->caret_dip);
        ui->callback_depth--;
        if (ui->callback_depth == 0u && !ui->in_update) {
            lnv_ui_flush_deferred_destroys_(ui);
        }
    } else if (viewport == LNV_VIEWPORT_MAIN && ui->host.set_text_input != NULL) {
        called_host = true;
        ui->callback_depth++;
        r = ui->host.set_text_input(ui->host.user, enabled, cfg->caret_dip);
        ui->callback_depth--;
        if (ui->callback_depth == 0u && !ui->in_update) {
            lnv_ui_flush_deferred_destroys_(ui);
        }
    }
    if (called_host && enabled && r != LNV_OK) {
        if (viewport == LNV_VIEWPORT_MAIN) {
            ui->main_ime_active = false;
        } else {
            LnvUiViewport_ *slot = lnv_ui_viewport_find_(ui, viewport);
            if (slot != NULL) slot->ime_active = false;
        }
    }
}

void lnv_ui_viewport_set_ime_state_(LnvUi *ui, LnvViewportId viewport, bool enabled, LnvRect caret_dip)
{
    LnvTextInputConfig cfg = lnv_text_input_config_default();
    cfg.enabled = enabled;
    cfg.caret_dip = caret_dip;
    lnv_ui_viewport_set_ime_state_ex_(ui, viewport, &cfg);
}

static bool lnv_ui_inset_thickness_valid_(LnvThickness t)
{
    return isfinite(t.left) && t.left >= 0.0f &&
           isfinite(t.top) && t.top >= 0.0f &&
           isfinite(t.right) && t.right >= 0.0f &&
           isfinite(t.bottom) && t.bottom >= 0.0f;
}

/* Those who asked are laid out again. Nobody else can tell: they get the same room as before. */
static void lnv_ui_insets_moved_(LnvUi *ui)
{
    const uint32_t n = ui->insets_asker_count;
    uint32_t i;
    ui->insets_asker_count = 0u;      /* whoever is laid out asks again */
    if (n > LNV_UI_INSETS_ASKERS_) {
        lnv_uilay_invalidate_all_measure_ext_(ui);
        ui->tree_dirty |= LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER;
        return;
    }
    for (i = 0u; i < n; ++i) {
        lnv_ui_mark_node_dirty_handle_(ui, ui->insets_askers[i], LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    }
}

static void lnv_ui_insets_asked_(LnvUi *ui)
{
    const LnvNode node = ui->layout_active_node;
    uint32_t i;
    if (ui->layout_phase == 0u || node.id == 0u || ui->insets_asker_count > LNV_UI_INSETS_ASKERS_) return;
    for (i = 0u; i < ui->insets_asker_count; ++i) {
        if (ui->insets_askers[i].id == node.id) return;
    }
    if (i < LNV_UI_INSETS_ASKERS_) ui->insets_askers[i] = node;
    ui->insets_asker_count = i + 1u;
}

LnvResult lnv_ui_set_safe_insets(LnvUi *ui, const LnvUiSafeInsets *insets)
{
    LnvUiSafeInsets next;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && insets != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_set_safe_insets");
    if (r != LNV_OK) return r;
    if (insets->size < sizeof(uint32_t)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_set_safe_insets: size %u too small",
                            (unsigned)insets->size);
    }
    next = lnv_ui_safe_insets_default();
    {
        size_t copy_sz = (size_t)insets->size < sizeof(next) ? (size_t)insets->size : sizeof(next);
        memcpy(&next, insets, copy_sz);
        next.size = (uint32_t)sizeof(next);
    }
    if (!lnv_ui_inset_thickness_valid_(next.safe) ||
        !lnv_ui_inset_thickness_valid_(next.ime) ||
        !lnv_ui_inset_thickness_valid_(next.gesture)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                            "lnv_ui_set_safe_insets: insets must be finite and >= 0");
    }
    next.gesture.top = 0.0f;
    if (memcmp(&ui->safe_insets, &next, sizeof(next)) != 0) {
        /* A keyboard on its way says its height in every frame. Only popups are laid out by it, and who asks for it; the rest is
         * moved, below. */
        const bool only_keyboard = memcmp(&ui->safe_insets.safe, &next.safe, sizeof(next.safe)) == 0 &&
                                   memcmp(&ui->safe_insets.gesture, &next.gesture, sizeof(next.gesture)) == 0 && ui->popups.count == 0u;
        ui->safe_insets = next;
        if (ui->root.id != 0u) {
            lnv_ui_mark_node_dirty_handle_(ui, ui->root,
                                           only_keyboard ? LNV_UI_DIRTY_RENDER
                                                         : LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
        }
        lnv_ui_insets_moved_(ui);
        lnv_ui_apply_ime_avoidance_(ui);
    }
    return LNV_OK;
}

LnvResult lnv_ui_get_safe_insets(const LnvUi *ui, LnvUiSafeInsets *out_insets)
{
    uint32_t caller_sz;
    size_t copy_sz;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && out_insets != NULL);
    r = lnv_ui_enter_(ui, "lnv_ui_get_safe_insets");
    if (r != LNV_OK) return r;
    caller_sz = out_insets->size;
    if (caller_sz < sizeof(uint32_t)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_get_safe_insets: size %u too small",
                            (unsigned)caller_sz);
    }
    lnv_ui_insets_asked_((LnvUi *)(uintptr_t)ui);
    copy_sz = (size_t)caller_sz < sizeof(ui->safe_insets) ? (size_t)caller_sz : sizeof(ui->safe_insets);
    memcpy(out_insets, &ui->safe_insets, copy_sz);
    out_insets->size = caller_sz;
    return LNV_OK;
}

LnvResult lnv_ui_set_safe_area_mode(LnvUi *ui, LnvSafeAreaMode mode)
{
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_set_safe_area_mode");
    if (r != LNV_OK) return r;
    if (mode != LNV_SAFE_AREA_AUTO && mode != LNV_SAFE_AREA_MANUAL) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_set_safe_area_mode: invalid mode %u",
                            (unsigned)mode);
    }
    if (ui->safe_area_mode != mode) {
        ui->safe_area_mode = mode;
        if (ui->root.id != 0u) {
            lnv_ui_mark_node_dirty_handle_(ui, ui->root,
                                           LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
        }
    }
    return LNV_OK;
}

bool lnv_ui_has_open_popup_for_app_(const LnvUi *ui)
{
    size_t i;
    if (ui == NULL) return false;
    for (i = 0u; i < ui->popups.count; ++i) {
        const LnvUiPopupEntry_ *pe = LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i);
        if (pe->viewport == LNV_VIEWPORT_MAIN && lnv_ui_get_node_(ui, pe->content) != NULL) {
            return true;
        }
    }
    return false;
}

bool lnv_ui_close_top_popup_for_app_(LnvUi *ui)
{
    if (ui == NULL) return false;
    return lnv_uipop_close_top_for_back_(ui, LNV_VIEWPORT_MAIN);
}

void lnv_ui_viewport_record_focus_(LnvUi *ui, LnvNode focused_node)
{
    LnvViewportId vp;
    if (ui == NULL || focused_node.id == 0u) return;
    vp = lnv_ui_node_viewport_(ui, focused_node);
    if (vp == LNV_VIEWPORT_MAIN) {
        ui->main_last_focused = focused_node;
    } else {
        LnvUiViewport_ *slot = lnv_ui_viewport_find_(ui, vp);
        if (slot != NULL) slot->last_focused = focused_node;
    }
    ui->active_viewport = vp;
}

static bool lnv_ui_validate_viewport_metrics_(const LnvUiViewportMetrics *m)
{
    if (m == NULL) return false;
    if (m->size < sizeof(LnvUiViewportMetrics)) return false;
    if (!isfinite(m->width) || !isfinite(m->height) || !isfinite(m->content_scale)) return false;
    if (m->width < 0.0f || m->height < 0.0f || !(m->content_scale > 0.0f)) return false;
    return true;
}

bool lnv_ui_node_in_teardown_(const LnvUi *ui, LnvNode node)
{
    LnvNode cur = node;
    uint32_t guard = 0u;
    while (cur.id != 0u && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, cur);
        if (n == NULL) return true;
        if ((n->flags & (LNV_UI_NODE_FLAG_TEARDOWN | LNV_UI_NODE_FLAG_DESTROYING)) != 0u) return true;
        cur = n->parent;
    }
    return false;
}

static LnvViewportId lnv_ui_alloc_viewport_id_(LnvUi *ui)
{
    uint32_t tries;
    for (tries = 0u; tries < LNV_UI_MAX_VIEWPORTS + 2u; ++tries) {
        LnvViewportId id = ui->next_viewport_id;
        if (id == LNV_VIEWPORT_MAIN) id = 1ull;
        ui->next_viewport_id = id + 1ull;
        if (ui->next_viewport_id == LNV_VIEWPORT_MAIN) ui->next_viewport_id = 1ull;
        if (lnv_ui_viewport_find_(ui, id) == NULL) {
            return id;
        }
    }
    return LNV_VIEWPORT_MAIN;
}

LnvResult lnv_ui_viewport_create_(LnvUi *ui, LnvNode root_node, const char *title_utf8, LnvRect placement_hint,
                                  const LnvUiViewportMetrics *initial_metrics, LnvViewportId *out_viewport)
{
    LnvUiNode_ *rn;
    LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
    uint32_t free_idx = LNV_UI_MAX_VIEWPORTS;
    uint32_t i;
    LnvViewportId candidate_id;
    uint64_t host_win_id = 0ull;
    bool has_host_win = false;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL && out_viewport != NULL);
    *out_viewport = LNV_VIEWPORT_MAIN;
    r = lnv_ui_check_mutable_(ui, "lnv_ui_viewport_create_");
    if (r != LNV_OK) return r;
    if (ui->ui_destroying) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION,
                            "lnv_ui_viewport_create_: cannot create viewport while UI is destroying");
    }
    if (!isfinite(placement_hint.x) || !isfinite(placement_hint.y) ||
        !isfinite(placement_hint.w) || !isfinite(placement_hint.h) ||
        placement_hint.w < 0.0f || placement_hint.h < 0.0f) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_viewport_create_: invalid placement_hint");
    }
    if (ui->has_host && ui->host.create_floating_window != NULL && ui->host.destroy_floating_window == NULL) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION,
                            "lnv_ui_viewport_create_: host create_floating_window requires destroy_floating_window");
    }
    if (title_utf8 != NULL) {
        size_t tlen = strlen(title_utf8);
        if (tlen > 1024u || !lnv_uival_utf8_valid_(title_utf8, tlen)) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_viewport_create_: invalid UTF-8 title");
        }
    }
    if (initial_metrics != NULL) {
        if (!lnv_ui_validate_viewport_metrics_(initial_metrics)) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_viewport_create_: invalid initial_metrics");
        }
        m = *initial_metrics;
        m.size = (uint32_t)sizeof(LnvUiViewportMetrics);
    } else {
        m.width = placement_hint.w;
        m.height = placement_hint.h;
        m.content_scale = (ui->has_frame && ui->frame.content_scale > 0.0f) ? ui->frame.content_scale : 1.0f;
    }

    rn = lnv_ui_get_node_(ui, root_node);
    if (rn == NULL) return LNV_ERR_STALE_HANDLE;
    if (lnv_ui_node_in_teardown_(ui, root_node)) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION,
                            "lnv_ui_viewport_create_: cannot create viewport inside tearing-down subtree");
    }
    if ((rn->flags & (LNV_UI_NODE_FLAG_ROOT | LNV_UI_NODE_FLAG_POPUP_ROOT | LNV_UI_NODE_FLAG_VIEWPORT_ROOT)) != 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION,
                            "lnv_ui_viewport_create_: node cannot become a secondary viewport root");
    }
    if (ui->viewport_count + ui->pending_vp_count >= LNV_UI_MAX_VIEWPORTS) {
        return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED,
                            "lnv_ui_viewport_create_: viewport limit (%u) exceeded",
                            (unsigned)LNV_UI_MAX_VIEWPORTS);
    }
    for (i = 0u; i < LNV_UI_MAX_VIEWPORTS; ++i) {
        if (!ui->viewports[i].active) {
            if (free_idx == LNV_UI_MAX_VIEWPORTS) free_idx = i;
            continue;
        }
        /* Reject nesting secondary viewport roots inside each other. */
        if (lnv_uitree_is_ancestor_(ui, root_node, ui->viewports[i].root) ||
            lnv_uitree_is_ancestor_(ui, ui->viewports[i].root, root_node)) {
            return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION,
                                "lnv_ui_viewport_create_: nested secondary viewports are not allowed");
        }
    }
    for (i = 0u; i < ui->pending_vp_count; ++i) {
        LnvNode pr = ui->pending_vp_roots[i];
        if (pr.id == root_node.id || lnv_uitree_is_ancestor_(ui, root_node, pr) ||
            lnv_uitree_is_ancestor_(ui, pr, root_node)) {
            return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION,
                                "lnv_ui_viewport_create_: node or ancestor/descendant is already creating a viewport");
        }
    }
    if (free_idx == LNV_UI_MAX_VIEWPORTS) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }

    /* Reserve a strictly unique ID BEFORE any host callback so recursive creations never collide
       and failed/rolled-back IDs are permanently burned (never reused by later viewports; KI-175). */
    candidate_id = lnv_ui_alloc_viewport_id_(ui);
    if (candidate_id == LNV_VIEWPORT_MAIN) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }

    /* Invoke optional host create_floating_window before committing slot; roll back atomically on error
       or if a re-entrant host callback destroyed `root_node` or violated invariants. */
    if (ui->has_host && ui->host.create_floating_window != NULL) {
        uint32_t pi;
        ui->pending_vp_roots[ui->pending_vp_count] = root_node;
        ui->pending_vp_ids[ui->pending_vp_count] = candidate_id;
        ui->pending_vp_count++;
        ui->callback_depth++;
        r = ui->host.create_floating_window(ui->host.user, title_utf8 != NULL ? title_utf8 : "",
                                            placement_hint, candidate_id, &host_win_id);
        ui->callback_depth--;
        for (pi = ui->pending_vp_count; pi > 0u; --pi) {
            if (ui->pending_vp_ids[pi - 1u] == candidate_id) {
                if (pi < ui->pending_vp_count) {
                    memmove(&ui->pending_vp_roots[pi - 1u], &ui->pending_vp_roots[pi],
                            (size_t)(ui->pending_vp_count - pi) * sizeof(LnvNode));
                    memmove(&ui->pending_vp_ids[pi - 1u], &ui->pending_vp_ids[pi],
                            (size_t)(ui->pending_vp_count - pi) * sizeof(LnvViewportId));
                }
                ui->pending_vp_count--;
                break;
            }
        }
        if (ui->callback_depth == 0u && !ui->in_update) {
            lnv_ui_flush_deferred_destroys_(ui);
        }
        if (r != LNV_OK) {
            return r;
        }
        has_host_win = true;

        /* Re-validate after re-entrant host callback. */
        rn = lnv_ui_get_node_(ui, root_node);
        free_idx = LNV_UI_MAX_VIEWPORTS;
        if (ui->ui_destroying) {
            r = LNV_ERR_PRECONDITION;
        } else if (rn == NULL) {
            r = LNV_ERR_STALE_HANDLE;
        } else if (lnv_ui_node_in_teardown_(ui, root_node)) {
            r = LNV_ERR_PRECONDITION;
        } else if ((rn->flags & (LNV_UI_NODE_FLAG_ROOT | LNV_UI_NODE_FLAG_POPUP_ROOT |
                                 LNV_UI_NODE_FLAG_VIEWPORT_ROOT)) != 0u) {
            r = LNV_ERR_PRECONDITION;
        } else if (ui->viewport_count >= LNV_UI_MAX_VIEWPORTS) {
            r = LNV_ERR_LIMIT_EXCEEDED;
        } else {
            for (i = 0u; i < LNV_UI_MAX_VIEWPORTS; ++i) {
                if (!ui->viewports[i].active) {
                    if (free_idx == LNV_UI_MAX_VIEWPORTS) free_idx = i;
                } else if (lnv_uitree_is_ancestor_(ui, root_node, ui->viewports[i].root) ||
                           lnv_uitree_is_ancestor_(ui, ui->viewports[i].root, root_node)) {
                    r = LNV_ERR_PRECONDITION;
                    break;
                }
            }
            if (r == LNV_OK && free_idx == LNV_UI_MAX_VIEWPORTS) r = LNV_ERR_LIMIT_EXCEEDED;
        }
        if (r != LNV_OK) {
            if (ui->host.destroy_floating_window != NULL) {
                ui->callback_depth++;
                ui->host.destroy_floating_window(ui->host.user, host_win_id);
                ui->callback_depth--;
                if (ui->callback_depth == 0u && !ui->in_update) {
                    lnv_ui_flush_deferred_destroys_(ui);
                }
            }
            return r;
        }
    }

    /* Commit slot atomically. */
    memset(&ui->viewports[free_idx], 0, sizeof(LnvUiViewport_));
    ui->viewports[free_idx].active = true;
    ui->viewports[free_idx].id = candidate_id;
    ui->viewports[free_idx].root = root_node;
    ui->viewports[free_idx].metrics = m;
    if (m.width > 0.0f && m.height > 0.0f) {
        ui->viewports[free_idx].last_nonzero_w = m.width;
        ui->viewports[free_idx].last_nonzero_h = m.height;
    }
    ui->viewports[free_idx].last_layout_scale = 0.0f; /* force fresh measure on first update */
    ui->viewports[free_idx].dirty = LNV_UI_DIRTY_ALL;
    ui->viewports[free_idx].host_win_id = host_win_id;
    ui->viewports[free_idx].has_host_win = has_host_win;
    ui->viewports[free_idx].window_focused = true;
    ui->viewport_count++;

    {
        bool had_hidden_focus = (rn->parent.id != 0u) && lnv_uisem_child_had_hidden_focus_(ui, rn->parent, rn->self_handle);
        rn->flags |= (uint16_t)LNV_UI_NODE_FLAG_VIEWPORT_ROOT;
        lnv_ui_mark_node_dirty_(ui, rn, LNV_UI_DIRTY_ALL);
        if (rn->parent.id != 0u) {
            LnvUiNode_ *pn = lnv_ui_get_node_(ui, rn->parent);
            if (pn != NULL) {
                lnv_ui_mark_node_dirty_(ui, pn, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
                if (had_hidden_focus) lnv_uisem_notify_structure_forced_(ui, rn->parent);
                else lnv_uisem_notify_structure_(ui, rn->parent);
            }
        }
    }
    *out_viewport = candidate_id;
    return LNV_OK;
}

void lnv_ui_viewport_set_title_(LnvUi *ui, LnvViewportId viewport, const char *title_utf8)
{
    const LnvUiViewport_ *slot;
    uint64_t host_win_id;
    if (ui == NULL || viewport == LNV_VIEWPORT_MAIN || !ui->has_host ||
        ui->host.set_floating_window_title == NULL) {
        return;
    }
    slot = lnv_ui_viewport_find_(ui, viewport);
    if (slot == NULL || !slot->has_host_win) return;
    host_win_id = slot->host_win_id;
    ui->callback_depth++;
    ui->host.set_floating_window_title(ui->host.user, host_win_id, title_utf8 != NULL ? title_utf8 : "");
    ui->callback_depth--;
    if (ui->callback_depth == 0u && !ui->in_update) {
        lnv_ui_flush_deferred_destroys_(ui);
    }
}

LnvResult lnv_ui_viewport_destroy_(LnvUi *ui, LnvViewportId viewport, bool notify_host)
{
    LnvUiViewport_ *slot;
    LnvNode root_h;
    LnvNode old_parent = {0u};
    uint64_t host_win_id;
    bool has_host_win;
    bool was_active;
    bool was_ime;
    bool focus_was_in_vp;
    LnvUiNode_ *rn;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_viewport_destroy_");
    if (r != LNV_OK) return r;
    if (viewport == LNV_VIEWPORT_MAIN) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                            "lnv_ui_viewport_destroy_: cannot destroy LNV_VIEWPORT_MAIN");
    }
    slot = lnv_ui_viewport_find_(ui, viewport);
    if (slot == NULL) {
        return LNV_ERR_NOT_FOUND;
    }

    root_h = slot->root;
    if (ui->motion != NULL) ui->motion->hooks->on_viewport_destroy(ui, viewport);
    host_win_id = slot->host_win_id;
    has_host_win = slot->has_host_win;

    /* Clear viewport-scoped pointers/hover and close open popups belonging to this viewport (KI-175). */
    lnv_uiev_on_viewport_destroy_(ui, viewport);
    lnv_uipop_close_for_viewport_(ui, viewport);
    slot = lnv_ui_viewport_find_(ui, viewport);
    if (slot == NULL) return LNV_OK; /* destroyed re-entrantly */

    /* Disable IME for this viewport before unregistering it (re-check live state after callbacks). */
    was_ime = slot->ime_active;
    if (was_ime) {
        lnv_ui_viewport_set_ime_state_(ui, viewport, false, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
        slot = lnv_ui_viewport_find_(ui, viewport);
        if (slot == NULL) return LNV_OK; /* destroyed re-entrantly */
    }

    /* Re-query active viewport & focus AFTER teardown callbacks so a re-entrant focus transfer to
     * another viewport (e.g. C) is preserved instead of cleared (KI-177). */
    was_active = (ui->active_viewport == viewport);
    focus_was_in_vp = (ui->focused_node.id != 0u && lnv_ui_node_viewport_(ui, ui->focused_node) == viewport);

    rn = lnv_ui_get_node_(ui, root_h);
    if (rn != NULL) {
        old_parent = rn->parent;
        rn->flags = (uint16_t)(rn->flags & ~LNV_UI_NODE_FLAG_VIEWPORT_ROOT);
        lnv_ui_mark_node_dirty_(ui, rn, LNV_UI_DIRTY_ALL);
    }

    memset(slot, 0, sizeof(*slot));
    if (ui->viewport_count > 0u) ui->viewport_count--;
    ui->ime_session_gen++;
    lnv_uilay_root_left_(ui);

    if (old_parent.id != 0u) {
        LnvUiNode_ *pn = lnv_ui_get_node_(ui, old_parent);
        if (pn != NULL) {
            lnv_ui_mark_node_dirty_(ui, pn, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
            lnv_uisem_notify_structure_(ui, old_parent);
        }
    }

    if (was_active) {
        ui->active_viewport = LNV_VIEWPORT_MAIN;
        if (focus_was_in_vp) {
            LnvNode none = {0u};
            (void)lnv_node_focus(ui, none, LNV_FOCUS_PROGRAM);
        }
    } else if (focus_was_in_vp) {
        LnvNode none = {0u};
        (void)lnv_node_focus(ui, none, LNV_FOCUS_PROGRAM);
    }

    if (notify_host && has_host_win && ui->has_host && ui->host.destroy_floating_window != NULL) {
        ui->callback_depth++;
        ui->host.destroy_floating_window(ui->host.user, host_win_id);
        ui->callback_depth--;
        if (ui->callback_depth == 0u && !ui->in_update) {
            lnv_ui_flush_deferred_destroys_(ui);
        }
    }
    return LNV_OK;
}

bool lnv_ui_is_in_callback_for_app_(const LnvUi *ui)
{
    if (ui == NULL) return false;
    return ui->callback_depth > 0u || ui->in_update || ui->in_draw || ui->in_layout_depth > 0u;
}

/* lnv_ui_begin_read_only_ and lnv_ui_end_read_only_ around what App calls for a control. */
void lnv_ui_hold_for_app_(LnvUi *ui, bool on)
{
    if (on) lnv_ui_begin_read_only_(ui);
    else lnv_ui_end_read_only_(ui);
}

static void lnv_ui_viewport_release_pending_(LnvUi *ui, LnvViewportId candidate_id)
{
    uint32_t pi;
    if (ui == NULL || candidate_id == LNV_VIEWPORT_MAIN) return;
    for (pi = ui->pending_vp_count; pi > 0u; --pi) {
        if (ui->pending_vp_ids[pi - 1u] == candidate_id) {
            if (pi < ui->pending_vp_count) {
                memmove(&ui->pending_vp_roots[pi - 1u], &ui->pending_vp_roots[pi],
                        (size_t)(ui->pending_vp_count - pi) * sizeof(LnvNode));
                memmove(&ui->pending_vp_ids[pi - 1u], &ui->pending_vp_ids[pi],
                        (size_t)(ui->pending_vp_count - pi) * sizeof(LnvViewportId));
            }
            ui->pending_vp_count--;
            break;
        }
    }
}

void lnv_ui_viewport_set_position_(LnvUi *ui, LnvViewportId viewport, float desktop_x, float desktop_y, float units)
{
    LnvUiViewport_ *slot;
    if (ui == NULL || !isfinite(desktop_x) || !isfinite(desktop_y)) return;
    desktop_x = fmaxf(-32768.0f, fminf(desktop_x, 32768.0f));
    desktop_y = fmaxf(-32768.0f, fminf(desktop_y, 32768.0f));
    if (viewport == LNV_VIEWPORT_MAIN) {
        ui->main_pos = lnv_vec2(desktop_x, desktop_y);
        ui->main_units = units;
        return;
    }
    slot = lnv_ui_viewport_find_(ui, viewport);
    if (slot == NULL) return;
    slot->units = units;
    if (!(units > 0.0f)) return; /* it stays where it was, for when it comes back */
    slot->has_effective_pos = true;
    slot->last_pos_x = desktop_x;
    slot->last_pos_y = desktop_y;
}

LnvResult lnv_ui_viewport_stage_create_(LnvUi *ui, LnvNode root_node, bool allow_existing_vp_root,
                                        uint32_t retiring_slots, const char *title_utf8, LnvRect placement_hint,
                                        LnvUiViewportStaged_ *out_staged)
{
    LnvUiNode_ *rn;
    LnvUiViewportMetrics m = lnv_ui_viewport_metrics_default();
    LnvViewportId candidate_id;
    uint64_t host_win_id = 0ull;
    bool has_host_win = false;
    uint32_t i;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL && out_staged != NULL);
    memset(out_staged, 0, sizeof(*out_staged));
    out_staged->commit_slot = LNV_UI_MAX_VIEWPORTS;
    r = lnv_ui_check_mutable_(ui, "lnv_ui_viewport_stage_create_");
    if (r != LNV_OK) return r;
    if (ui->ui_destroying) return LNV_ERR_PRECONDITION;
    if (!isfinite(placement_hint.x) || !isfinite(placement_hint.y) ||
        !isfinite(placement_hint.w) || !isfinite(placement_hint.h) ||
        placement_hint.w < 0.0f || placement_hint.h < 0.0f) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (!ui->has_host || ui->host.create_floating_window == NULL) {
        return LNV_ERR_UNSUPPORTED;
    }
    if (ui->host.destroy_floating_window == NULL) {
        return LNV_ERR_PRECONDITION;
    }
    if (title_utf8 != NULL) {
        size_t tlen = strlen(title_utf8);
        if (tlen > 1024u || !lnv_uival_utf8_valid_(title_utf8, tlen)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
    }

    m.width = placement_hint.w;
    m.height = placement_hint.h;
    m.content_scale = (ui->has_frame && ui->frame.content_scale > 0.0f) ? ui->frame.content_scale : 1.0f;

    rn = lnv_ui_get_node_(ui, root_node);
    if (rn == NULL) return LNV_ERR_STALE_HANDLE;
    if (lnv_ui_node_in_teardown_(ui, root_node)) return LNV_ERR_PRECONDITION;
    if ((rn->flags & (LNV_UI_NODE_FLAG_ROOT | LNV_UI_NODE_FLAG_POPUP_ROOT)) != 0u) return LNV_ERR_PRECONDITION;
    if (!allow_existing_vp_root && (rn->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) != 0u) return LNV_ERR_PRECONDITION;
    if (ui->pending_vp_count >= LNV_UI_MAX_VIEWPORTS * 2u ||
        ui->viewport_count + ui->pending_vp_count >= LNV_UI_MAX_VIEWPORTS + retiring_slots) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    for (i = 0u; i < LNV_UI_MAX_VIEWPORTS; ++i) {
        if (!ui->viewports[i].active) continue;
        if (allow_existing_vp_root && ui->viewports[i].root.id == root_node.id) continue;
        if (lnv_uitree_is_ancestor_(ui, root_node, ui->viewports[i].root) ||
            lnv_uitree_is_ancestor_(ui, ui->viewports[i].root, root_node)) {
            return LNV_ERR_PRECONDITION;
        }
    }
    for (i = 0u; i < ui->pending_vp_count; ++i) {
        LnvNode pr = ui->pending_vp_roots[i];
        if (pr.id == root_node.id || lnv_uitree_is_ancestor_(ui, root_node, pr) ||
            lnv_uitree_is_ancestor_(ui, pr, root_node)) {
            return LNV_ERR_PRECONDITION;
        }
    }

    candidate_id = lnv_ui_alloc_viewport_id_(ui);
    if (candidate_id == LNV_VIEWPORT_MAIN) return LNV_ERR_LIMIT_EXCEEDED;

    /* Reserve capacity & candidate root across the ENTIRE staging batch (released ONLY by
     * lnv_ui_viewport_stage_abort_ or lnv_ui_viewport_stage_commit_; KI-184 / KI-403). */
    ui->pending_vp_roots[ui->pending_vp_count] = root_node;
    ui->pending_vp_ids[ui->pending_vp_count] = candidate_id;
    ui->pending_vp_count++;

    ui->callback_depth++;
    r = ui->host.create_floating_window(ui->host.user, title_utf8 != NULL ? title_utf8 : "",
                                        placement_hint, candidate_id, &host_win_id);
    ui->callback_depth--;
    if (ui->callback_depth == 0u && !ui->in_update) {
        lnv_ui_flush_deferred_destroys_(ui);
    }
    if (r != LNV_OK) {
        lnv_ui_viewport_release_pending_(ui, candidate_id);
        return r;
    }
    has_host_win = true;

    /* Post-callback validation: roll back this staged host window immediately if UI/root was invalidated. */
    rn = lnv_ui_get_node_(ui, root_node);
    if (ui->ui_destroying || rn == NULL || lnv_ui_node_in_teardown_(ui, root_node) ||
        (rn->flags & (LNV_UI_NODE_FLAG_ROOT | LNV_UI_NODE_FLAG_POPUP_ROOT)) != 0u ||
        (!allow_existing_vp_root && (rn->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) != 0u)) {
        lnv_ui_viewport_release_pending_(ui, candidate_id);
        if (has_host_win && ui->has_host && ui->host.destroy_floating_window != NULL) {
            ui->callback_depth++;
            ui->host.destroy_floating_window(ui->host.user, host_win_id);
            ui->callback_depth--;
            if (ui->callback_depth == 0u && !ui->in_update) {
                lnv_ui_flush_deferred_destroys_(ui);
            }
        }
        return (rn == NULL) ? LNV_ERR_STALE_HANDLE : LNV_ERR_PRECONDITION;
    }

    out_staged->active = true;
    out_staged->id = candidate_id;
    out_staged->root = root_node;
    out_staged->metrics = m;
    out_staged->hint_rect = placement_hint;
    out_staged->host_win_id = host_win_id;
    out_staged->has_host_win = has_host_win;
    out_staged->commit_slot = LNV_UI_MAX_VIEWPORTS;
    return LNV_OK;
}

bool lnv_ui_viewport_stage_can_commit_(const LnvUi *ui, const LnvUiViewportStaged_ *staged,
                                       bool allow_existing_vp_root,
                                       const LnvViewportId *retiring_vps, uint32_t retiring_count)
{
    const LnvUiNode_ *rn;
    uint32_t i, ri;
    if (ui == NULL || staged == NULL || !staged->active || ui->ui_destroying) return false;
    rn = lnv_ui_get_node_(ui, staged->root);
    if (rn == NULL || lnv_ui_node_in_teardown_(ui, staged->root)) return false;
    if ((rn->flags & (LNV_UI_NODE_FLAG_ROOT | LNV_UI_NODE_FLAG_POPUP_ROOT)) != 0u) return false;
    if (!allow_existing_vp_root && (rn->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) != 0u) return false;
    for (i = 0u; i < LNV_UI_MAX_VIEWPORTS; ++i) {
        bool is_retiring = false;
        if (!ui->viewports[i].active) continue;
        for (ri = 0u; ri < retiring_count; ++ri) {
            if (retiring_vps != NULL && retiring_vps[ri] == ui->viewports[i].id) {
                is_retiring = true;
                break;
            }
        }
        if (is_retiring) continue;
        if (ui->viewports[i].root.id == staged->root.id ||
            lnv_uitree_is_ancestor_(ui, staged->root, ui->viewports[i].root) ||
            lnv_uitree_is_ancestor_(ui, ui->viewports[i].root, staged->root)) {
            return false;
        }
    }
    return true;
}

void lnv_ui_viewport_stage_abort_(LnvUi *ui, LnvUiViewportStaged_ *staged)
{
    LnvViewportId candidate_id;
    uint64_t host_win_id;
    bool has_host_win;
    if (ui == NULL || staged == NULL || !staged->active) return;
    candidate_id = staged->id;
    host_win_id = staged->host_win_id;
    has_host_win = staged->has_host_win;
    memset(staged, 0, sizeof(*staged));
    lnv_ui_viewport_release_pending_(ui, candidate_id);
    if (has_host_win && ui->has_host && ui->host.destroy_floating_window != NULL) {
        ui->callback_depth++;
        ui->host.destroy_floating_window(ui->host.user, host_win_id);
        ui->callback_depth--;
        if (ui->callback_depth == 0u && !ui->in_update) {
            lnv_ui_flush_deferred_destroys_(ui);
        }
    }
}

bool lnv_ui_viewport_detach_no_callbacks_(LnvUi *ui, LnvViewportId viewport, LnvUiViewportDetached_ *out_detached)
{
    LnvUiViewport_ *slot;
    LnvUiNode_ *rn;
    LnvNode old_parent = {0u};
    if (ui == NULL || out_detached == NULL || viewport == LNV_VIEWPORT_MAIN) return false;
    memset(out_detached, 0, sizeof(*out_detached));
    slot = lnv_ui_viewport_find_(ui, viewport);
    if (slot == NULL) return false;

    out_detached->id = viewport;
    out_detached->root = slot->root;
    out_detached->host_win_id = slot->host_win_id;
    out_detached->has_host_win = slot->has_host_win;
    out_detached->was_active = (ui->active_viewport == viewport);
    out_detached->was_ime = slot->ime_active;
    out_detached->focus_was_in_vp =
        (ui->focused_node.id != 0u && lnv_ui_node_viewport_(ui, ui->focused_node) == viewport);
    out_detached->hovered_was_in_vp =
        (ui->hovered_node.id != 0u && lnv_ui_node_viewport_(ui, ui->hovered_node) == viewport);

    lnv_uiev_clear_pointers_for_viewport_(ui, viewport);

    rn = lnv_ui_get_node_(ui, slot->root);
    if (rn != NULL) {
        old_parent = rn->parent;
        rn->flags = (uint16_t)(rn->flags & ~LNV_UI_NODE_FLAG_VIEWPORT_ROOT);
        lnv_ui_mark_node_dirty_(ui, rn, LNV_UI_DIRTY_ALL);
    }

    memset(slot, 0, sizeof(*slot));
    if (ui->viewport_count > 0u) ui->viewport_count--;
    ui->ime_session_gen++;
    if (out_detached->was_active) ui->active_viewport = LNV_VIEWPORT_MAIN;

    if (old_parent.id != 0u) {
        LnvUiNode_ *pn = lnv_ui_get_node_(ui, old_parent);
        if (pn != NULL) {
            lnv_ui_mark_node_dirty_(ui, pn, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
            lnv_uisem_notify_structure_(ui, old_parent);
        }
    }
    return true;
}

void lnv_ui_viewport_stage_commit_(LnvUi *ui, LnvUiViewportStaged_ *staged)
{
    uint32_t slot_idx;
    LnvUiNode_ *rn;
    LNV_ASSERT(ui != NULL && staged != NULL && staged->active);
    slot_idx = staged->commit_slot;
    LNV_ASSERT(slot_idx < LNV_UI_MAX_VIEWPORTS && !ui->viewports[slot_idx].active);
    LNV_ASSERT(ui->viewport_count < LNV_UI_MAX_VIEWPORTS);
    rn = lnv_ui_get_node_(ui, staged->root);
    LNV_ASSERT(rn != NULL);

    lnv_ui_viewport_release_pending_(ui, staged->id);
    memset(&ui->viewports[slot_idx], 0, sizeof(LnvUiViewport_));
    ui->viewports[slot_idx].active = true;
    ui->viewports[slot_idx].id = staged->id;
    ui->viewports[slot_idx].root = staged->root;
    ui->viewports[slot_idx].metrics = staged->metrics;
    if (staged->metrics.width > 0.0f && staged->metrics.height > 0.0f) {
        ui->viewports[slot_idx].last_nonzero_w = staged->metrics.width;
        ui->viewports[slot_idx].last_nonzero_h = staged->metrics.height;
    }
    ui->viewports[slot_idx].last_layout_scale = 0.0f;
    ui->viewports[slot_idx].dirty = LNV_UI_DIRTY_ALL;
    ui->viewports[slot_idx].host_win_id = staged->host_win_id;
    ui->viewports[slot_idx].has_host_win = staged->has_host_win;
    ui->viewports[slot_idx].window_focused = true;
    ui->viewport_count++;

    {
        bool had_hidden_focus = (rn->parent.id != 0u) && lnv_uisem_child_had_hidden_focus_(ui, rn->parent, rn->self_handle);
        rn->flags |= (uint16_t)LNV_UI_NODE_FLAG_VIEWPORT_ROOT;
        lnv_ui_mark_node_dirty_(ui, rn, LNV_UI_DIRTY_ALL);
        if (rn->parent.id != 0u) {
            LnvUiNode_ *pn = lnv_ui_get_node_(ui, rn->parent);
            if (pn != NULL) {
                lnv_ui_mark_node_dirty_(ui, pn, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
                if (had_hidden_focus) lnv_uisem_notify_structure_forced_(ui, rn->parent);
                else lnv_uisem_notify_structure_(ui, rn->parent);
            }
        }
    }
    memset(staged, 0, sizeof(*staged));
}

void lnv_ui_viewport_finalize_detached_(LnvUi *ui, const LnvUiViewportDetached_ *detached, bool notify_host)
{
    if (ui == NULL || detached == NULL || detached->id == LNV_VIEWPORT_MAIN) return;
    if (detached->hovered_was_in_vp && ui->hovered_node.id != 0u &&
        (ui->hovered_node.id == detached->root.id ||
         lnv_uitree_is_ancestor_(ui, detached->root, ui->hovered_node))) {
        lnv_uiev_clear_hover_after_viewport_detach_(ui);
    }
    lnv_uipop_close_for_viewport_(ui, detached->id);
    if (detached->was_ime && ui->has_host && ui->host.set_text_input_viewport != NULL) {
        ui->callback_depth++;
        (void)ui->host.set_text_input_viewport(ui->host.user, detached->id, false,
                                               lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
        ui->callback_depth--;
        if (ui->callback_depth == 0u && !ui->in_update) {
            lnv_ui_flush_deferred_destroys_(ui);
        }
    }
    if (detached->focus_was_in_vp && ui->focused_node.id != 0u &&
        (ui->focused_node.id == detached->root.id || lnv_uitree_is_ancestor_(ui, detached->root, ui->focused_node))) {
        LnvNode none = {0u};
        (void)lnv_node_focus(ui, none, LNV_FOCUS_PROGRAM);
    }
    if (notify_host && detached->has_host_win && ui->has_host && ui->host.destroy_floating_window != NULL) {
        ui->callback_depth++;
        ui->host.destroy_floating_window(ui->host.user, detached->host_win_id);
        ui->callback_depth--;
        if (ui->callback_depth == 0u && !ui->in_update) {
            lnv_ui_flush_deferred_destroys_(ui);
        }
    }
}

LnvResult lnv_ui_set_viewport_metrics(LnvUi *ui, LnvViewportId viewport, const LnvUiViewportMetrics *metrics)
{
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && metrics != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_set_viewport_metrics");
    if (r != LNV_OK) return r;
    if (!lnv_ui_validate_viewport_metrics_(metrics)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_set_viewport_metrics: invalid metrics");
    }
    if (viewport == LNV_VIEWPORT_MAIN) {
        const bool scale_changed = (!ui->has_frame && metrics->content_scale != 1.0f) ||
                                   (ui->has_frame && ui->frame.content_scale != metrics->content_scale);
        if (!ui->has_frame || ui->frame.width != metrics->width || ui->frame.height != metrics->height ||
            ui->frame.content_scale != metrics->content_scale) {
            ui->tree_dirty |= LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER;
        }
        if (!ui->has_frame) {
            ui->frame = lnv_ui_frame_info_default();
        }
        ui->frame.width = metrics->width;
        ui->frame.height = metrics->height;
        ui->frame.content_scale = metrics->content_scale;
        ui->has_frame = true;
        if (scale_changed) lnv_uiprop_refresh_borders_for_scale_(ui);
        return LNV_OK;
    }
    {
        LnvUiViewport_ *slot = lnv_ui_viewport_find_(ui, viewport);
        if (slot == NULL) {
            return LNV_ERR_NOT_FOUND;
        }
        if (slot->metrics.width != metrics->width || slot->metrics.height != metrics->height ||
            slot->metrics.content_scale != metrics->content_scale) {
            const bool scale_changed = slot->metrics.content_scale != metrics->content_scale;
            LnvUiNode_ *rn = lnv_ui_get_node_(ui, slot->root);
            slot->metrics = *metrics;
            slot->metrics.size = (uint32_t)sizeof(LnvUiViewportMetrics);
            if (metrics->width > 0.0f && metrics->height > 0.0f) {
                slot->last_nonzero_w = metrics->width;
                slot->last_nonzero_h = metrics->height;
            }
            slot->dirty |= LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER;
            if (rn != NULL) {
                rn->dirty |= (uint16_t)(LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
            }
            ui->tree_dirty |= LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER;
            if (scale_changed) lnv_uiprop_refresh_borders_for_scale_(ui);
        }
    }
    return LNV_OK;
}

LnvResult lnv_ui_set_active_viewport(LnvUi *ui, LnvViewportId viewport)
{
    LnvViewportId old_vp;
    LnvNode cached_focus = {0u};
    bool old_ime_active = false;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_set_active_viewport");
    if (r != LNV_OK) return r;
    if (!lnv_ui_viewport_exists_(ui, viewport)) {
        return LNV_ERR_NOT_FOUND;
    }

    old_vp = ui->active_viewport;
    if (ui->focused_node.id != 0u) {
        LnvViewportId fvp = lnv_ui_node_viewport_(ui, ui->focused_node);
        if (fvp == old_vp) {
            if (old_vp == LNV_VIEWPORT_MAIN) {
                ui->main_last_focused = ui->focused_node;
            } else {
                LnvUiViewport_ *os = lnv_ui_viewport_find_(ui, old_vp);
                if (os != NULL) os->last_focused = ui->focused_node;
            }
        }
    }

    if (old_vp == LNV_VIEWPORT_MAIN) {
        old_ime_active = ui->main_ime_active;
    } else {
        const LnvUiViewport_ *os = lnv_ui_viewport_find_const_(ui, old_vp);
        old_ime_active = (os != NULL && os->ime_active);
    }

    ui->active_viewport = viewport;
    if (old_vp != viewport) ui->ime_session_gen++;

    /* If this viewport was ALREADY active (e.g. initial OS WINDOW_FOCUS_GAINED on a single-window
     * app with no focused node yet), do not spontaneously invent focus (KI-178). Likewise if
     * focused_node already belongs to `viewport`, keep it and avoid spurious FOCUS_LOST. */
    if (old_vp == viewport &&
        (ui->focused_node.id == 0u || lnv_ui_node_viewport_(ui, ui->focused_node) == viewport)) {
        return LNV_OK;
    }
    if (ui->focused_node.id != 0u && lnv_ui_node_viewport_(ui, ui->focused_node) == viewport) {
        return LNV_OK;
    }

    /* Turn off IME on the previous viewport before transferring focus (RFC-0023 §2.7.1 #5). */
    if (old_vp != viewport && old_ime_active) {
        lnv_ui_viewport_set_ime_state_(ui, old_vp, false, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
        if (!lnv_ui_viewport_exists_(ui, viewport) || ui->active_viewport != viewport) {
            return LNV_OK;
        }
    }

    /* Dispatch FOCUS_LOST on the old focused node belonging to another viewport. */
    if (ui->focused_node.id != 0u) {
        LnvNode none = {0u};
        (void)lnv_node_focus(ui, none, LNV_FOCUS_PROGRAM);
        /* Re-entrancy guard: a FOCUS_LOST handler may have destroyed `viewport`, changed active_viewport,
           or explicitly moved focus itself. Respect its state rather than clobbering it. */
        if (!lnv_ui_viewport_exists_(ui, viewport) || ui->active_viewport != viewport) {
            return LNV_OK;
        }
        if (ui->focused_node.id != 0u) {
            return LNV_OK;
        }
    }

    /* Restore cached focus for `viewport` if still valid & focusable in `viewport`, else first focusable. */
    if (viewport == LNV_VIEWPORT_MAIN) {
        cached_focus = ui->main_last_focused;
    } else {
        const LnvUiViewport_ *ns = lnv_ui_viewport_find_const_(ui, viewport);
        if (ns != NULL) cached_focus = ns->last_focused;
    }

    if (cached_focus.id != 0u && lnv_ui_node_viewport_(ui, cached_focus) == viewport &&
        lnv_uiev_node_is_focusable_ext_(ui, cached_focus)) {
        (void)lnv_node_focus(ui, cached_focus, LNV_FOCUS_PROGRAM);
    } else {
        LnvNode first_f = lnv_uiev_find_first_focusable_in_viewport_(ui, viewport);
        if (first_f.id != 0u) {
            (void)lnv_node_focus(ui, first_f, LNV_FOCUS_PROGRAM);
        }
    }
    return LNV_OK;
}

LnvViewportId lnv_ui_active_viewport(const LnvUi *ui)
{
    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK) return LNV_VIEWPORT_MAIN;
    return ui->active_viewport;
}

/* ==== Read-only bridge for Lunivect::Inspect (ui_inspect_bridge.h, RFC-0026 §8.0) ============ */

#include "ui_inspect_bridge.h"

uint8_t lnv_ui_inspect_node_flags_(const LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvUiClassEntry_ *cls;
    uint8_t fl = LNV_UI_INSP_VALID_;
    if (n == NULL) return 0u;
    cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    if (n->layout.has_arranged != 0u) fl |= LNV_UI_INSP_ARRANGED_;
    if ((n->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u || n->layout_cache.visibility != 0u) {
        fl |= LNV_UI_INSP_HIDDEN_;
    }
    if (cls != NULL && n->layout.not_begun == 0u &&
        (cls->resolved_cb.semantic_virtual_children != NULL || cls->resolved_cb.semantic_row != NULL)) {
        fl |= LNV_UI_INSP_HAS_VCHILDREN_;
    }
    return fl;
}

bool lnv_ui_inspect_machine_(const LnvUi *ui, LnvNode node, uint32_t index, LnvUiInspectMachine_ *out)
{
    memset(out, 0, sizeof(*out));
    return ui->machines != NULL && ui->machines->hooks->inspect(ui, node, index, out);
}

LnvNode lnv_ui_inspect_popup_at_(const LnvUi *ui, LnvViewportId viewport, uint32_t index)
{
    LnvNode none;
    size_t i;
    none.id = 0u;
    for (i = 0u; i < ui->popups.count; ++i) {
        const LnvUiPopupEntry_ *pe = LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i);
        if (pe->viewport == viewport && index-- == 0u) return pe->content;
    }
    return none;
}
