/*
 * Lunivect UI - LnvUi lifecycle, frame protocol, posted tasks, and node tree (T2-UI-01, RFC-0011 §1–§3).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"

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
    if ((n->flags & LNV_UI_NODE_FLAG_DESTROYING) != 0u) return NULL;
    return n;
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
    while (up_bits != 0u && cur->parent.id != 0u) {
        LnvUiNode_ *p = lnv_ui_get_node_(ui, cur->parent);
        if (p == NULL) break;
        if ((p->flags & LNV_UI_NODE_FLAG_SHARED_GRID) != 0u && (up_bits & LNV_UI_DIRTY_MEASURE) != 0u) {
            ui->layout_shared_dirty = true;
        }
        if ((p->dirty & up_bits) == up_bits) break;
        p->dirty |= (uint16_t)up_bits;
        cur = p;
    }
}

static void lnv_uitree_unlink_(LnvUi *ui, LnvUiNode_ *n)
{
    LnvUiNode_ *p;
    uint32_t removed_idx = 0u;
    bool notify_tab_view = false;
    if (n->parent.id == 0u) return;
    p = lnv_ui_get_node_(ui, n->parent);
    if (p != NULL) {
        if (p->widget_id == LNV_WIDGET_TAB_VIEW && (p->flags & LNV_UI_NODE_FLAG_DESTROYING) == 0u) {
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
    n->parent.id = 0u;
    n->prev_sibling.id = 0u;
    n->next_sibling.id = 0u;
    n->flags &= (uint16_t)(0xFFFFu ^ LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT);
    if (notify_tab_view && p != NULL) {
        lnv_w_tab_view_on_child_removed_(ui, p, removed_idx);
    }
}

static void lnv_uitree_mark_destroying_rec_(LnvUi *ui, LnvUiNode_ *n)
{
    LnvNode child = n->first_child;
    n->flags |= LNV_UI_NODE_FLAG_DESTROYING;
    lnv_uianim_cancel_for_node_(ui, n->self_handle);
    while (child.id != 0u) {
        uint64_t raw = lnv_ui_decode_handle_(ui, child.id);
        LnvUiNode_ *cn = raw != 0u ? (LnvUiNode_ *)lnv_handle_table_get(&ui->nodes, raw) : NULL;
        LnvNode next = {0u};
        if (cn != NULL) {
            next = cn->next_sibling;
            lnv_uisem_notify_node_destroyed_(ui, cn, n->self_handle);
            lnv_uitree_mark_destroying_rec_(ui, cn);
        }
        child = next;
    }
}

static void lnv_uitree_reclaim_rec_(LnvUi *ui, LnvNode handle)
{
    uint64_t raw = lnv_ui_decode_handle_(ui, handle.id);
    LnvUiNode_ *n = raw != 0u ? (LnvUiNode_ *)lnv_handle_table_get(&ui->nodes, raw) : NULL;
    LnvNode child;
    const LnvUiClassEntry_ *cls;
    if (n == NULL) return;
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
    cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    if (cls != NULL && cls->resolved_cb.fini != NULL) {
        LnvWidgetSelf self;
        self.ui = ui;
        self.node = handle;
        self.state = n->widget_state;
        ui->callback_depth++;
        cls->resolved_cb.fini(&self);
        ui->callback_depth--;
    }
    if (n->widget_state != NULL && cls != NULL && cls->state_size > 0u) {
        lnv_free(ui->alloc, n->widget_state, cls->state_size, cls->state_align);
        n->widget_state = NULL;
    }
    lnv_wm_canvas_on_node_destroy_(ui, handle);
    lnv_uipop_on_node_destroy_(ui, n);
    lnv_uibind_on_node_destroy_(ui, n);
    lnv_uiev_on_node_destroy_(ui, n);
    lnv_uival_str_release_(&ui->strings, n->name_str_id);
    n->name_str_id = 0u;
    lnv_uistyle_free_node_(ui, n);
    lnv_uiprop_node_destroy_(ui, n);
    (void)lnv_handle_table_release(&ui->nodes, raw);
}

void lnv_ui_flush_deferred_destroys_(LnvUi *ui)
{
    while (ui->callback_depth == 0u && ui->deferred_destroys.count > 0u) {
        LnvNode h = *LNV_VEC_AT(&ui->deferred_destroys, LnvNode, ui->deferred_destroys.count - 1u);
        ui->deferred_destroys.count--;
        lnv_uitree_reclaim_rec_(ui, h);
    }
}

static LnvResult lnv_uitree_create_node_(LnvUi *ui, const LnvUiClassEntry_ *cls, bool is_root, LnvNode *out_node)
{
    uint64_t raw = 0u;
    void *payload = NULL;
    LnvUiNode_ *n;
    LnvResult r;
    if (lnv_handle_table_count(&ui->nodes) >= LNV_UI_MAX_NODES) {
        return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "lnv_node_create: max nodes (%u) reached",
                            (unsigned)LNV_UI_MAX_NODES);
    }
    r = lnv_handle_table_create(&ui->nodes, &raw, &payload);
    if (r != LNV_OK) return r;
    n = (LnvUiNode_ *)payload;
    memset(n, 0, sizeof(*n));
    n->self_handle.id = lnv_ui_encode_handle_(ui, raw);
    n->widget_id = cls->id;
    n->class_slot = cls->slot;
    n->flags = is_root ? LNV_UI_NODE_FLAG_ROOT : 0u;
    n->dirty = LNV_UI_DIRTY_ALL;
    lnv_uiprop_node_init_(ui, n);

    if (cls->state_size > 0u) {
        n->widget_state = lnv_alloc(ui->alloc, cls->state_size, cls->state_align);
        if (n->widget_state == NULL) {
            (void)lnv_handle_table_release(&ui->nodes, raw);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memset(n->widget_state, 0, cls->state_size);
    }
    if (cls->resolved_cb.init != NULL) {
        LnvWidgetSelf self;
        self.ui = ui;
        self.node = n->self_handle;
        self.state = n->widget_state;
        ui->callback_depth++;
        r = cls->resolved_cb.init(&self);
        ui->callback_depth--;
        if (r != LNV_OK) {
            if (n->widget_state != NULL) {
                lnv_free(ui->alloc, n->widget_state, cls->state_size, cls->state_align);
            }
            lnv_uiprop_node_destroy_(ui, n);
            (void)lnv_handle_table_release(&ui->nodes, raw);
            lnv_ui_flush_deferred_destroys_(ui);
            return r;
        }
        lnv_ui_flush_deferred_destroys_(ui);
    }
    ui->tree_dirty |= LNV_UI_DIRTY_ALL;
    *out_node = n->self_handle;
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
    if (d.host != NULL && d.host->size < sizeof(LnvUiHostServices)) {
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
    ui->self_mut = ui;
    ui->ctx = ctx;
    ui->alloc = alloc;
    ui->render2d = d.render2d;
    ui->text = d.text;
    if (d.fonts != NULL) {
        lnv_font_collection_retain(d.fonts);
        ui->fonts = d.fonts;
    }
    ui->fonts_version = 1u;
    if (d.host != NULL) {
        ui->host = *d.host;
        ui->has_host = true;
    }
    seq = lnv_context_next_id(ctx);
    ui->handle_salt = (uint32_t)((seq * 2654435761u) & 0xFFFFFFu);
    if (ui->handle_salt == 0u) ui->handle_salt = 1u;

    r = lnv_mutex_init(&ui->post_mutex);
    if (r != LNV_OK) {
        lnv_free(alloc, ui, sizeof(LnvUi), LNV_ALIGNOF(LnvUi));
        return r;
    }
    lnv_vec_init(&ui->post_queue, alloc, sizeof(LnvUiPostedTask_), LNV_ALIGNOF(LnvUiPostedTask_));
    lnv_vec_init(&ui->post_drain, alloc, sizeof(LnvUiPostedTask_), LNV_ALIGNOF(LnvUiPostedTask_));
    lnv_vec_init(&ui->deferred_destroys, alloc, sizeof(LnvNode), LNV_ALIGNOF(LnvNode));
    lnv_vec_init(&ui->widget_node_scratch, alloc, sizeof(LnvNode), LNV_ALIGNOF(LnvNode));
    lnv_vec_init(&ui->canvas_draws, alloc, sizeof(LnvUiCanvasDrawEntry_), LNV_ALIGNOF(LnvUiCanvasDrawEntry_));
    lnv_vec_init(&ui->list_views, alloc, sizeof(LnvNode), LNV_ALIGNOF(LnvNode));
    lnv_vec_init(&ui->split_scratch, alloc, 1u, 8u);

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
        lnv_uianim_destroy_(ui);
        lnv_uireg_destroy_(ui);
        lnv_handle_table_destroy(&ui->nodes);
        lnv_uival_pool_destroy_(&ui->strings);
        lnv_vec_destroy(&ui->split_scratch);
        lnv_vec_destroy(&ui->list_views);
        lnv_vec_destroy(&ui->canvas_draws);
        lnv_vec_destroy(&ui->widget_node_scratch);
        lnv_vec_destroy(&ui->deferred_destroys);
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

void lnv_ui_destroy(LnvUi *ui)
{
    LnvContext *ctx;
    const LnvAllocator *alloc;
    uint32_t cursor = 0u;
    uint64_t raw = 0u;
    void *payload = NULL;
    if (ui == NULL) return;
    if (lnv_ui_enter_(ui, "lnv_ui_destroy") != LNV_OK) return;
    if (ui->callback_depth > 0u || ui->in_update) {
        LNV_ASSERT(ui->callback_depth == 0u && !ui->in_update);
        (void)lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "lnv_ui_destroy: called re-entrantly");
        return;
    }
    ctx = ui->ctx;
    alloc = ui->alloc;

    /* Clear semantic observer first so node teardown never invokes callbacks (RFC-0017 §3.2). */
    ui->sem_observer = NULL;
    ui->sem_observer_user = NULL;

    /* Destroy animation driver first so no callbacks fire during node teardown. */
    lnv_uianim_destroy_(ui);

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
    lnv_uireg_destroy_(ui);
    lnv_handle_table_destroy(&ui->nodes);
    lnv_uival_pool_destroy_(&ui->strings);
    lnv_vec_destroy(&ui->split_scratch);
    lnv_vec_destroy(&ui->list_views);
    lnv_vec_destroy(&ui->canvas_draws);
    lnv_vec_destroy(&ui->widget_node_scratch);
    lnv_vec_destroy(&ui->deferred_destroys);
    lnv_vec_destroy(&ui->post_drain);
    lnv_vec_destroy(&ui->post_queue);
    lnv_mutex_destroy(&ui->post_mutex);
    lnv_free(alloc, ui, sizeof(LnvUi), LNV_ALIGNOF(LnvUi));
    lnv_context_object_destroyed(ctx);
}

LnvResult lnv_ui_set_fonts(LnvUi *ui, LnvFontCollection *fonts)
{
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
    lnv_uilay_invalidate_all_measure_ext_(ui);
    ui->tree_dirty |= LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER;
    return LNV_OK;
}

LnvResult lnv_ui_begin_frame(LnvUi *ui, const LnvUiFrameInfo *info)
{
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && info != NULL);
    r = lnv_ui_enter_(ui, "lnv_ui_begin_frame");
    if (r != LNV_OK) return r;
    if (info->size < sizeof(LnvUiFrameInfo) || !(info->content_scale > 0.0f) ||
        isnan(info->width) || isnan(info->height) || info->width < 0.0f || info->height < 0.0f) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_begin_frame: invalid frame info");
    }
    if (ui->has_frame && info->clock_generation == ui->frame.clock_generation && info->time_ns < ui->frame.time_ns) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_begin_frame: time_ns must be non-decreasing");
    }
    if (!ui->has_frame || info->width != ui->frame.width || info->height != ui->frame.height ||
        info->content_scale != ui->frame.content_scale) {
        ui->tree_dirty |= LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER;
    }
    ui->frame = *info;
    ui->has_frame = true;
    return LNV_OK;
}

LnvResult lnv_ui_update(LnvUi *ui)
{
    LnvResult r;
    size_t i;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_enter_(ui, "lnv_ui_update");
    if (r != LNV_OK) return r;
    if (ui->in_update || ui->callback_depth > 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "lnv_ui_update: called re-entrantly");
    }
    ui->in_update = true;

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

    /* 1b. Fire due widget timers (RFC-0011 §2, §6.2). */
    lnv_uiev_fire_timers_(ui);

    /* 1c. Flush batched data-binding updates from models before input dispatch (RFC-0011 §2, §9). */
    lnv_uibind_flush_(ui);

    /* 1d. Flush batched ListView model-change notifications before input & style reconcile (RFC-0014 §2). */
    lnv_w_list_view_flush_models_(ui);

    /* 2. Dispatch queued platform/host input events against the previous layout (RFC-0011 §2, §7). */
    lnv_uiev_process_queue_(ui);

    /* 3. Step UI clock on internal LnvAnimDriver. */
    r = lnv_uianim_step_(ui);

    /* 4. Reconcile styles, subtree themes, disabled propagation, and hot layout/inherited caches top-down. */
    if (r == LNV_OK && (ui->tree_dirty & (LNV_UI_DIRTY_STYLE | LNV_UI_DIRTY_INHERIT)) != 0u) {
        r = lnv_uistyle_reconcile_(ui);
    }

    /* 4b. Move focus out if the focused node became hidden/collapsed/disabled during reconcile (RFC-0011 §7.3). */
    if (r == LNV_OK) {
        lnv_uiev_validate_focus_after_reconcile_(ui);
    }

    /* 5. Measure & arrange dirty subtrees against current viewport (RFC-0011 §5). */
    if (r == LNV_OK && ui->has_frame && (ui->tree_dirty & (LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE)) != 0u) {
        r = lnv_uilay_run_(ui);
    }

    /* 5b. Emit deferred LNV_UI_EVENT_PROPERTY_CHANGED after layout so subscribers see new bounds (RFC-0011 §7.1). */
    if (r == LNV_OK && ui->ev_prop_changes.count > 0u) {
        lnv_uiev_flush_prop_changes_(ui);
    }

    /* 6. Reclaim unused stale style sets and compiled themes only when themes or registry changed. */
    if (r == LNV_OK && ui->style_gc_needed) {
        lnv_uistyle_gc_(ui);
    }

    /* 7. Deliver batched incremental semantic change events once layout/style/focus settled (RFC-0017 §3.2). */
    if (r == LNV_OK) {
        lnv_uisem_flush_(ui);
    }

    if (r == LNV_OK) {
        ui->tree_dirty = 0u;
    }
    ui->in_update = false;
    lnv_ui_flush_deferred_destroys_(ui);
    return r;
}

bool lnv_ui_needs_frame(const LnvUi *ui, int64_t *out_deadline_ns)
{
    int64_t deadline = INT64_MAX;
    bool has_posted = false;
    if (out_deadline_ns != NULL) *out_deadline_ns = INT64_MAX;
    if (ui == NULL) return false;
    if (lnv_context_check_thread(ui->ctx) != LNV_OK) return false;

    has_posted = lnv_atomic_load_u32(&ui->post_count, LNV_ORDER_ACQUIRE) != 0u;

    if (ui->tree_dirty != 0u || has_posted || lnv_uibind_needs_frame_(ui) || lnv_w_list_view_needs_frame_(ui) ||
        lnv_uisem_needs_frame_(ui)) {
        return true;
    }
    if (lnv_uiev_needs_frame_(ui, &deadline)) return true;
    {
        int64_t anim_deadline = INT64_MAX;
        if (lnv_uianim_needs_frame_(ui, &anim_deadline)) return true;
        if (anim_deadline < deadline) deadline = anim_deadline;
    }
    if (out_deadline_ns != NULL) *out_deadline_ns = deadline;
    return false;
}

void lnv_ui_invalidate(LnvUi *ui)
{
    LnvUiNode_ *root;
    if (ui == NULL) return;
    if (lnv_ui_enter_(ui, "lnv_ui_invalidate") != LNV_OK) return;
    root = lnv_ui_get_node_(ui, ui->root);
    if (root != NULL) root->dirty |= LNV_UI_DIRTY_ALL;
    ui->tree_dirty |= LNV_UI_DIRTY_ALL;
}

void lnv_node_invalidate_render(LnvUi *ui, LnvNode node)
{
    LnvUiNode_ *n;
    if (ui == NULL || node.id == 0u) return;
    if (lnv_ui_enter_(ui, "lnv_node_invalidate_render") != LNV_OK) return;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return;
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
        return lnv_ui_fail_(ui, LNV_ERR_NOT_FOUND, "lnv_node_create: widget class %u not registered", (unsigned)widget);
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

void lnv_node_destroy(LnvUi *ui, LnvNode node)
{
    LnvUiNode_ *n;
    if (ui == NULL || node.id == 0u) return;
    if (lnv_ui_check_mutable_(ui, "lnv_node_destroy") != LNV_OK) return;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return;
    if ((n->flags & LNV_UI_NODE_FLAG_ROOT) != 0u) {
        (void)lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_destroy: root node cannot be destroyed");
        return;
    }
    if ((n->flags & LNV_UI_NODE_FLAG_POPUP_ROOT) != 0u) {
        /* Close open popup first so POPUP_CLOSED fires and focus restores to prev_focus. */
        lnv_ui_close_popup(ui, node);
        n = lnv_ui_get_node_(ui, node);
        if (n == NULL) return;
    }
    {
        LnvNode old_parent = n->parent;
        lnv_uisem_notify_node_destroyed_(ui, n, old_parent);
        lnv_uitree_unlink_(ui, n);
        lnv_uiev_on_node_detach_(ui, n, old_parent);
    }
    lnv_uitree_mark_destroying_rec_(ui, n);
    if (ui->callback_depth > 0u) {
        (void)lnv_vec_push(&ui->deferred_destroys, &node);
    } else {
        lnv_uitree_reclaim_rec_(ui, node);
    }
}

LnvNode lnv_ui_root(const LnvUi *ui)
{
    LnvNode none = {0u};
    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK) return none;
    return ui->root;
}

LnvResult lnv_node_insert_before(LnvUi *ui, LnvNode parent, LnvNode child, LnvNode before)
{
    LnvUiNode_ *pn, *cn, *bn = NULL;
    const LnvUiClassEntry_ *pcls;
    LnvResult r;
    bool same_parent;
    uint32_t pdepth, cheight;

    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_node_insert_before");
    if (r != LNV_OK) return r;
    pn = lnv_ui_get_node_(ui, parent);
    cn = lnv_ui_get_node_(ui, child);
    if (pn == NULL || cn == NULL) return LNV_ERR_STALE_HANDLE;
    if ((cn->flags & LNV_UI_NODE_FLAG_ROOT) != 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_insert_before: root node cannot be moved");
    }
    if ((cn->flags & LNV_UI_NODE_FLAG_POPUP_ROOT) != 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "lnv_node_insert_before: node is currently open as a popup");
    }
    if (before.id != 0u) {
        bn = lnv_ui_get_node_(ui, before);
        if (bn == NULL) return LNV_ERR_STALE_HANDLE;
        if (bn->parent.id != parent.id) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_insert_before: 'before' is not a child of 'parent'");
        }
        if (before.id == child.id) return LNV_OK;
    }
    if (lnv_uitree_is_ancestor_(ui, child, parent)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_insert_before: cycle detected");
    }

    pcls = lnv_uireg_class_by_slot_(ui, pn->class_slot);
    if (pcls == NULL) return LNV_ERR_PRECONDITION;
    same_parent = (cn->parent.id == parent.id);
    if (pcls->content == LNV_CONTENT_NONE) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_insert_before: '%s' does not accept children", pcls->name);
    }
    if (pcls->content == LNV_CONTENT_SINGLE && !same_parent && pn->child_count >= 1u) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_insert_before: '%s' accepts at most one child", pcls->name);
    }

    pdepth = lnv_uitree_depth_from_root_(ui, pn);
    cheight = lnv_uitree_subtree_height_(ui, cn);
    if (pdepth + 1u + cheight > LNV_UI_MAX_DEPTH) {
        return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "lnv_node_insert_before: tree depth exceeds %u",
                            (unsigned)LNV_UI_MAX_DEPTH);
    }

    {
        LnvNode old_parent = cn->parent;
        lnv_uitree_unlink_(ui, cn);
        if (old_parent.id != 0u && old_parent.id != parent.id) {
            lnv_uiev_on_node_detach_(ui, cn, old_parent);
            lnv_uisem_notify_structure_(ui, lnv_semantic_id_node(old_parent));
        }
    }
    cn->parent = parent;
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
    if (cn->layout_cache.z_index != 0) pn->flags |= (uint16_t)LNV_UI_NODE_FLAG_NONZERO_Z_CHILD;
    lnv_ui_mark_node_dirty_(ui, cn, LNV_UI_DIRTY_ALL);
    lnv_ui_mark_node_dirty_(ui, pn, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    lnv_uisem_notify_structure_(ui, lnv_semantic_id_node(parent));
    return LNV_OK;
}

LnvResult lnv_uitree_attach_internal_(LnvUi *ui, LnvNode parent, LnvNode child)
{
    LnvUiNode_ *pn = lnv_ui_get_node_(ui, parent);
    LnvUiNode_ *cn = lnv_ui_get_node_(ui, child);
    if (pn == NULL || cn == NULL) return LNV_ERR_STALE_HANDLE;
    if (cn->parent.id == parent.id) return LNV_OK;
    if (cn->parent.id != 0u) {
        LnvNode old_parent = cn->parent;
        lnv_uitree_unlink_(ui, cn);
        lnv_uiev_on_node_detach_(ui, cn, old_parent);
        lnv_uisem_notify_structure_(ui, lnv_semantic_id_node(old_parent));
    }
    cn->parent = parent;
    cn->prev_sibling = pn->last_child;
    cn->next_sibling.id = 0u;
    if (pn->last_child.id != 0u) {
        LnvUiNode_ *last = lnv_ui_get_node_(ui, pn->last_child);
        if (last != NULL) last->next_sibling = child;
    } else {
        pn->first_child = child;
    }
    pn->last_child = child;
    pn->child_count++;
    if (cn->layout_cache.z_index != 0) pn->flags |= (uint16_t)LNV_UI_NODE_FLAG_NONZERO_Z_CHILD;
    cn->dirty |= (uint16_t)(LNV_UI_DIRTY_STYLE | LNV_UI_DIRTY_INHERIT | LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE |
                            LNV_UI_DIRTY_RENDER | LNV_UI_DIRTY_SEMANTICS);
    lnv_uisem_notify_structure_(ui, lnv_semantic_id_node(parent));
    return LNV_OK;
}

void lnv_uitree_detach_internal_(LnvUi *ui, LnvNode child)
{
    LnvUiNode_ *cn = lnv_ui_get_node_(ui, child);
    LnvNode old_parent;
    if (cn == NULL || cn->parent.id == 0u) return;
    old_parent = cn->parent;
    lnv_uisem_notify_node_destroyed_(ui, cn, old_parent);
    lnv_uitree_unlink_(ui, cn);
    lnv_uiev_on_node_detach_(ui, cn, old_parent);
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
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    if ((n->flags & LNV_UI_NODE_FLAG_ROOT) != 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_detach: root node cannot be detached");
    }
    {
        LnvNode old_parent = n->parent;
        if (old_parent.id != 0u) {
            lnv_uisem_notify_node_destroyed_(ui, n, old_parent);
        }
        lnv_uitree_unlink_(ui, n);
        lnv_uiev_on_node_detach_(ui, n, old_parent);
    }
    lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_INHERIT | LNV_UI_DIRTY_STYLE);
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

LnvResult lnv_node_set_name(LnvUi *ui, LnvNode node, const char *name)
{
    LnvUiNode_ *n;
    LnvResult r;
    uint32_t new_id = 0u;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_enter_(ui, "lnv_node_set_name");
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
