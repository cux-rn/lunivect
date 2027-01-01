/*
 * Lunivect UI - event queue, tunnel/target/bubble dispatch, hit-testing, pointer capture,
 * hover & cursor sync, gestures (click/double-click/long-press/drag/wheel-scroll),
 * keyboard focus (Tab order, focus scopes, arrow navigation), commands & shortcuts,
 * IME caret forwarding, and widget timers (T2-UI-01 PR 4/5, RFC-0011 §2, §6.2, §7, §14).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"
#include "lunivect/ui_custom.h"
#include "lunivect/ui_workbench.h"

#include <limits.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LNV_UI_LONG_PRESS_NS 500000000LL /* 500 ms (RFC-0011 §7.5) */

typedef struct LnvUiSubEntry_ {
    LnvSubscription self_handle;
    LnvNode node;
    LnvUiEventType type;
    uint32_t flags;
    LnvUiHandlerFn fn;
    void *user;
    LnvSubscription next_on_node;
} LnvUiSubEntry_;

#define LNV_UIEV_MAY_WAIT_ 0x80000000u /* LnvUiSubEntry_.flags: see lnv_uiev_may_wait_ */

typedef struct LnvUiCmdEntry_ {
    LnvCommand self_handle;
    uint64_t reg_seq;
    uint64_t name_hash;
    uint64_t next_in_bucket;     /* intrusive hash chain raw handle (0 = end) (KI-352) */
    char *name;
    char *label;
    char *icon_name;
    char *radio_group;
    char *category;
    LnvShortcut shortcut;
    LnvShortcut shortcut_second;
    LnvNode scope;
    LnvCommandFn execute;
    void *user;
    bool enabled;
    bool checkable;
    bool checked;
    bool destroying;
} LnvUiCmdEntry_;

typedef struct LnvUiCmdListenerEntry_ {
    LnvCommandListenerId id;
    LnvCommandListenerFn fn;
    void *user;
    bool removed;
} LnvUiCmdListenerEntry_;

typedef struct LnvUiNamedHandlerSlot_ {
    char *name;
    size_t len;
    uint64_t hash;
    LnvUiHandlerFn fn;
    void *user;
    uint8_t state; /* 0 = empty, 1 = live, 2 = tombstone */
} LnvUiNamedHandlerSlot_;

typedef struct LnvUiFocusCand_ {
    LnvNode node;
    int32_t tab_index;
    uint32_t doc_order;
    LnvRect wb;
} LnvUiFocusCand_;

static LnvNode lnv_uiev_null_node_(void)
{
    LnvNode n;
    n.id = 0u;
    return n;
}

static LnvSubscription lnv_uiev_null_sub_(void)
{
    LnvSubscription s;
    s.id = 0u;
    return s;
}

static bool lnv_uiev_is_ancestor_(const LnvUi *ui, LnvNode ancestor, LnvNode node)
{
    uint32_t guard = 0u;
    LnvNode cur = node;
    while (cur.id != 0u && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        const LnvUiNode_ *cn;
        if (cur.id == ancestor.id) return true;
        cn = lnv_ui_get_node_(ui, cur);
        if (cn == NULL) break;
        cur = cn->parent;
    }
    return false;
}

/* ==== Handle Salt Encoding for Subscriptions & Commands ====================================== */

static uint64_t lnv_uiev_encode_sub_(const LnvUi *ui, uint64_t raw)
{
    return raw == 0u ? 0u : (raw ^ ((uint64_t)ui->handle_salt << 8));
}

static uint64_t lnv_uiev_decode_sub_(const LnvUi *ui, uint64_t pub)
{
    if (pub == 0u || lnv_handle_type_tag(pub) != LNV_HANDLE_TAG_UI_SUBSCRIPTION) return 0u;
    return pub ^ ((uint64_t)ui->handle_salt << 8);
}

static uint64_t lnv_uiev_encode_cmd_(const LnvUi *ui, uint64_t raw)
{
    return raw == 0u ? 0u : (raw ^ ((uint64_t)ui->handle_salt << 8));
}

static uint64_t lnv_uiev_decode_cmd_(const LnvUi *ui, uint64_t pub)
{
    if (pub == 0u || lnv_handle_type_tag(pub) != LNV_HANDLE_TAG_UI_COMMAND) return 0u;
    return pub ^ ((uint64_t)ui->handle_salt << 8);
}

static LnvUiSubEntry_ *lnv_uiev_get_sub_(const LnvUi *ui, LnvSubscription h)
{
    uint64_t raw = lnv_uiev_decode_sub_(ui, h.id);
    if (raw == 0u) return NULL;
    return (LnvUiSubEntry_ *)lnv_handle_table_get(&ui->subs, raw);
}

static LnvUiCmdEntry_ *lnv_uiev_get_cmd_(const LnvUi *ui, LnvCommand h)
{
    uint64_t raw = lnv_uiev_decode_cmd_(ui, h.id);
    if (raw == 0u) return NULL;
    return (LnvUiCmdEntry_ *)lnv_handle_table_get(&ui->commands, raw);
}

/* ==== Transform & Geometry Helpers =========================================================== */

/* Invert what lnv_uiprop_own_xform_ gives around transformOrigin * bounds.size. */
bool lnv_uiev_inv_transform_pt_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 parent_pt, LnvVec2 *out_local)
{
    LnvVec2 rel = lnv_vec2(parent_pt.x - n->layout.bounds.x, parent_pt.y - n->layout.bounds.y);
    LnvMat3 m;
    LnvVec2 orig;
    if (!lnv_uiprop_own_xform_(ui, n, &m, &orig)) {
        *out_local = rel;
        return true;
    }
    {
        float ox = orig.x * n->layout.bounds.w;
        float oy = orig.y * n->layout.bounds.h;
        /* Forward: p' = M * (p - o) + o, with column-major LnvMat3 (a=m0, b=m1, c=m3, d=m4, tx=m6, ty=m7). */
        float a = m.m[0], b = m.m[1], c = m.m[3], d = m.m[4], tx = m.m[6], ty = m.m[7];
        float det = a * d - b * c;
        float rx = rel.x - ox - tx;
        float ry = rel.y - oy - ty;
        if (fabsf(det) < 1e-6f) return false;
        out_local->x = (d * rx - c * ry) / det + ox;
        out_local->y = (-b * rx + a * ry) / det + oy;
        return true;
    }
}

bool lnv_uiev_to_children_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiClassEntry_ *cls, LnvVec2 local, LnvVec2 *out)
{
    LnvMat3 h;
    double a, b, c, d, r, s, det, x, y;
    *out = local;
    if (cls == NULL || cls->project == NULL || !cls->project->matrix(ui, n, &h)) return true;
    a = (double)h.m[0] - (double)local.x * h.m[2];
    b = (double)h.m[3] - (double)local.x * h.m[5];
    c = (double)h.m[1] - (double)local.y * h.m[2];
    d = (double)h.m[4] - (double)local.y * h.m[5];
    r = (double)local.x * h.m[8] - h.m[6];
    s = (double)local.y * h.m[8] - h.m[7];
    det = a * d - b * c;
    if (!(fabs(det) > 1e-6)) return false;   /* seen from the side */
    x = (d * r - b * s) / det;
    y = (a * s - c * r) / det;
    if (!(h.m[2] * x + h.m[5] * y + h.m[8] > 0.0)) return false;   /* beyond the horizon */
    *out = lnv_vec2((float)x, (float)y);
    return true;
}

LnvRect lnv_uiev_seen_box_(const LnvUi *ui, const LnvUiNode_ *n, LnvRect r)
{
    const LnvRect at = lnv_node_window_bounds(ui, n->self_handle);
    LnvVec2 p[4];
    bool moved = false;
    uint32_t i, guard = 0u;
    float x1, y1;
    for (i = 0u; i < 4u; ++i) p[i] = lnv_vec2(r.x - at.x + ((i & 1u) != 0u ? r.w : 0.0f), r.y - at.y + ((i & 2u) != 0u ? r.h : 0.0f));
    while (n != NULL && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        const LnvUiNode_ *pn = NULL;
        LnvMat3 m;
        LnvVec2 o;
        if (lnv_uiprop_own_xform_(ui, n, &m, &o)) {
            o = lnv_vec2(o.x * n->layout.bounds.w, o.y * n->layout.bounds.h);
            for (i = 0u; i < 4u; ++i) p[i] = lnv_vec2_add(lnv_mat3_transform_point(m, lnv_vec2_sub(p[i], o)), o);
            moved = true;
        }
        for (i = 0u; i < 4u; ++i) p[i] = lnv_vec2(p[i].x + n->layout.bounds.x, p[i].y + n->layout.bounds.y);
        if ((n->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) == 0u && n->parent.id != 0u) pn = lnv_ui_get_node_(ui, n->parent);
        if (pn != NULL) {
            const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, pn->class_slot);
            if (cls != NULL && cls->project != NULL && cls->project->matrix(ui, pn, &m)) {
                for (i = 0u; i < 4u; ++i) {
                    const float w = m.m[2] * p[i].x + m.m[5] * p[i].y + m.m[8];
                    if (!(w > 0.01f)) return r;   /* some of it is behind the eye */
                    p[i] = lnv_vec2((m.m[0] * p[i].x + m.m[3] * p[i].y + m.m[6]) / w, (m.m[1] * p[i].x + m.m[4] * p[i].y + m.m[7]) / w);
                }
                moved = true;
            }
        }
        n = pn;
    }
    if (!moved) return r;
    r.x = fminf(fminf(p[0].x, p[1].x), fminf(p[2].x, p[3].x));
    r.y = fminf(fminf(p[0].y, p[1].y), fminf(p[2].y, p[3].y));
    x1 = fmaxf(fmaxf(p[0].x, p[1].x), fmaxf(p[2].x, p[3].x));
    y1 = fmaxf(fmaxf(p[0].y, p[1].y), fmaxf(p[2].y, p[3].y));
    r.w = x1 - r.x;
    r.h = y1 - r.y;
    return r;
}

/* From the widget to where the caret is seen in the window. */
static LnvRect lnv_uiev_seen_caret_(const LnvUi *ui, LnvNode node, LnvViewportId viewport, LnvRect caret)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvRect at = lnv_node_window_bounds(ui, node);
    caret.x += at.x;
    caret.y += at.y;
    if (n != NULL) caret = lnv_uiev_seen_box_(ui, n, caret);
    if (viewport == LNV_VIEWPORT_MAIN) caret.y += ui->ime_pan_y;
    return caret;
}

/* Map viewport DIP point into `node`'s local DIP coordinates (respecting ancestor bounds, transforms,
 * and root IME pan offset, KI-2140). */
static LnvVec2 lnv_uiev_down_to_(const LnvUi *ui, const LnvUiNode_ *node, LnvVec2 vp_pt, bool panned)
{
    const LnvUiNode_ *chain[LNV_UI_MAX_DEPTH + 2u];
    uint32_t len = 0u;
    const LnvUiNode_ *cur = node;
    LnvVec2 pt = vp_pt;
    while (cur != NULL && len < LNV_UI_MAX_DEPTH + 2u) {
        chain[len++] = cur;
        if ((cur->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) != 0u) break;
        cur = cur->parent.id != 0u ? lnv_ui_get_node_(ui, cur->parent) : NULL;
    }
    if (panned && len > 0u && chain[len - 1u]->self_handle.id == ui->root.id) {
        pt.y -= ui->ime_pan_y;
    }
    while (len > 0u) {
        LnvVec2 next;
        len--;
        if (lnv_uiev_inv_transform_pt_(ui, chain[len], pt, &next)) {
            pt = next;
        } else {
            pt = lnv_vec2(pt.x - chain[len]->layout.bounds.x, pt.y - chain[len]->layout.bounds.y);
        }
        if (len > 0u) (void)lnv_uiev_to_children_(ui, chain[len], lnv_uireg_class_by_slot_(ui, chain[len]->class_slot), pt, &pt);
    }
    return pt;
}

LnvVec2 lnv_uiev_vp_to_local_(const LnvUi *ui, const LnvUiNode_ *node, LnvVec2 vp_pt)
{
    return lnv_uiev_down_to_(ui, node, vp_pt, true);
}

LnvVec2 lnv_uiev_window_to_local_(const LnvUi *ui, const LnvUiNode_ *node, LnvVec2 pt)
{
    return lnv_uiev_down_to_(ui, node, pt, false);
}

static bool lnv_uiev_node_attached_to_root_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiNode_ *cur = n;
    uint32_t guard = 0u;
    while (cur != NULL && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        if (cur->self_handle.id == ui->root.id ||
            (cur->flags & (LNV_UI_NODE_FLAG_POPUP_ROOT | LNV_UI_NODE_FLAG_VIEWPORT_ROOT)) != 0u) return true;
        if (cur->parent.id == 0u) return false;
        cur = lnv_ui_get_node_(ui, cur->parent);
    }
    return false;
}

bool lnv_uiev_node_is_interactable_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiNode_ *cur = n;
    uint32_t guard = 0u;
    while (cur != NULL && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        if (cur->layout_cache.visibility != 0u || (cur->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u) return false;
        if ((cur->layout_cache.flags & LNV_UI_HOT_FLAG_ENABLED) == 0u || (cur->states & LNV_STATE_DISABLED) != 0u) {
            return false;
        }
        if (cur->self_handle.id == ui->root.id ||
            (cur->flags & (LNV_UI_NODE_FLAG_POPUP_ROOT | LNV_UI_NODE_FLAG_VIEWPORT_ROOT)) != 0u) return true;
        if (cur->parent.id == 0u) return false;
        cur = lnv_ui_get_node_(ui, cur->parent);
    }
    return false;
}

static bool lnv_uiev_node_is_focusable_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pf;
    LnvValue v;
    if (n == NULL || !lnv_uiev_node_is_interactable_(ui, n)) return false;
    if (n->widget_id == LNV_WIDGET_TOOL_BAR && !ui->kind.tool_bar->has_focus_stop(ui, n)) return false;
    pf = lnv_uireg_prop_by_id_(ui, LNV_PROP_FOCUSABLE);
    if (pf == NULL) return false;
    (void)lnv_uiprop_eval_(ui, n, pf, &v);
    return v.type == LNV_VALUE_BOOL && v.u.b;
}

void lnv_uiev_set_managed_state_(LnvUi *ui, LnvUiNode_ *n, LnvStates bits, bool on)
{
    LnvNode node_h = n->self_handle;
    LnvStates prev = n->states;
    LnvStates next = on ? (prev | bits) : (prev & ~bits);
    if (next != prev) {
        bool sem_relevant =
            ((prev ^ next) & (LNV_STATE_DISABLED | LNV_STATE_CHECKED | LNV_STATE_SELECTED | LNV_STATE_INVALID)) != 0u;
        uint32_t old_sem = 0u;
        bool had_old = sem_relevant && lnv_uisem_capture_states_(ui, node_h, &old_sem);
        if (sem_relevant) {
            /* Semantics callback may destroy the node or reallocate ui->nodes: re-lookup by handle. */
            n = lnv_ui_get_node_(ui, node_h);
            if (n == NULL) return;
            prev = n->states;
            next = on ? (prev | bits) : (prev & ~bits);
        }
        n->states = next;
        if (ui->machines != NULL) ui->machines->hooks->states(ui, n);
        lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_STYLE | LNV_UI_DIRTY_SEMANTICS);
        if (had_old) {
            lnv_uisem_notify_state_from_old_(ui, node_h, true, old_sem);
        }
    }
}

/* ==== Hit Testing (zIndex + Reverse Document Order + Transform Inverse + Clip, RFC §7.2) ===== */

static int lnv_uiev_zchild_desc_cmp_(const void *a, const void *b)
{
    const LnvUiZChild_ *za = (const LnvUiZChild_ *)a;
    const LnvUiZChild_ *zb = (const LnvUiZChild_ *)b;
    if (za->z_key != zb->z_key) return (za->z_key > zb->z_key) ? -1 : 1;
    if (za->doc_order != zb->doc_order) return (za->doc_order > zb->doc_order) ? -1 : 1;
    return 0;
}

const LnvUiNode_ *lnv_uiev_next_zchild_(const LnvUi *ui, const LnvUiNode_ *parent, bool descending,
                                        bool has_prev, int64_t prev_z, uint32_t prev_doc,
                                        int64_t *out_z, uint32_t *out_doc)
{
    const LnvUiNode_ *best = NULL;
    int64_t best_z = 0;
    uint32_t best_doc = 0u, doc = 0u;
    LnvNode ch = parent->first_child;
    while (ch.id != 0u && doc < parent->child_count) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        int64_t cz;
        bool after_prev, better;
        if (cn == NULL) break;
        cz = lnv_ui_child_z_key_(cn);
        if (!has_prev) {
            after_prev = true;
        } else if (descending) {
            after_prev = (cz < prev_z) || (cz == prev_z && doc < prev_doc);
        } else {
            after_prev = (cz > prev_z) || (cz == prev_z && doc > prev_doc);
        }
        if (after_prev) {
            if (best == NULL) {
                better = true;
            } else if (descending) {
                better = (cz > best_z) || (cz == best_z && doc > best_doc);
            } else {
                better = (cz < best_z) || (cz == best_z && doc < best_doc);
            }
            if (better) {
                best = cn;
                best_z = cz;
                best_doc = doc;
            }
        }
        doc++;
        ch = cn->next_sibling;
    }
    if (best != NULL) {
        *out_z = best_z;
        *out_doc = best_doc;
    }
    return best;
}

/* `on_bar`: the point is on a scroll bar of the node that is returned. */
static LnvNode lnv_uiev_hit_test_rec_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 parent_pt, bool *on_bar)
{
    LnvNode none = {0u};
    LnvVec2 local_pt, child_pt;
    LnvRect area = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
    bool in_box, own_bar;
    const LnvUiClassEntry_ *cls;
    const LnvUiClassHooks_ *hooks;

    if (n == NULL || !n->layout.has_arranged) return none;
    if (n->layout_cache.visibility != 0u || (n->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u) return none;
    if ((n->layout_cache.flags & LNV_UI_HOT_FLAG_ENABLED) == 0u || (n->states & LNV_STATE_DISABLED) != 0u) return none;

    if (!lnv_uiev_inv_transform_pt_(ui, n, parent_pt, &local_pt)) return none;
    in_box = (local_pt.x >= 0.0f && local_pt.y >= 0.0f && local_pt.x < n->layout.bounds.w &&
              local_pt.y < n->layout.bounds.h);

    /* If clipped and outside border box, prune entire subtree (RFC-0011 §7.2). */
    if ((n->layout_cache.flags & LNV_UI_HOT_FLAG_CLIP) != 0u && !in_box) return none;

    /* So do the containers that clip by themselves. */
    cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
    hooks = cls != NULL ? cls->hooks : NULL;
    if (hooks != NULL && hooks->clips_children && !in_box) return none;
    /* Its scroll bars are above its children, but not above a bar of something further inside: a list that is as wide
     * as the page would else have a bar that nobody can reach. */
    own_bar = hooks != NULL && hooks->scroll_bars != NULL && in_box && lnv_uisb_hit_(ui, n, local_pt);

    /* Test children in descending zIndex, then reverse document order (O(1) hot z_index, #86 review #4). */
    if (n->child_count > 0u &&
        (hooks == NULL || hooks->child_area == NULL || !hooks->child_area(ui, n, &area) ||
         (local_pt.x >= area.x && local_pt.y >= area.y && local_pt.x < area.x + area.w &&
          local_pt.y < area.y + area.h)) &&
        lnv_uiev_to_children_(ui, n, cls, local_pt, &child_pt)) {
        LnvNode ch;
        if ((n->flags & LNV_UI_NODE_FLAG_NONZERO_Z_CHILD) == 0u) {
            /* Fast path (zero scratch, zero zIndex eval): reverse document order via prev_sibling! */
            ch = n->last_child;
            while (ch.id != 0u) {
                const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
                LnvNode hit;
                if (cn == NULL) break;
                if ((cn->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) == 0u) {
                    hit = lnv_uiev_hit_test_rec_(ui, cn, child_pt, on_bar);
                    if (hit.id != 0u) {
                        if (!own_bar || *on_bar) return hit;
                        break;
                    }
                }
                ch = cn->prev_sibling;
            }
        } else {
            /* Sort children into UI-owned monotonic scratch stack in O(k log k) (no const-cast via self_mut). */
            LnvVec *zvec = &ui->self_mut->ev_zorder_scratch;
            size_t mark = zvec->count;
            size_t next_cnt = 0u;
            if (!lnv_add_overflow_size(mark, (size_t)n->child_count, &next_cnt) &&
                lnv_vec_reserve(zvec, next_cnt) == LNV_OK) {
                uint32_t cnt = 0u, i;
                zvec->count = next_cnt;
                ch = n->first_child;
                while (ch.id != 0u && cnt < n->child_count) {
                    const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
                    LnvUiZChild_ *item;
                    if (cn == NULL) break;
                    item = LNV_VEC_AT(zvec, LnvUiZChild_, mark + cnt);
                    item->node = ch;
                    item->z_key = lnv_ui_child_z_key_(cn);
                    item->doc_order = cnt;
                    cnt++;
                    ch = cn->next_sibling;
                }
                zvec->count = mark + cnt;
                if (cnt > 1u) {
                    qsort(LNV_VEC_AT(zvec, LnvUiZChild_, mark), cnt, sizeof(LnvUiZChild_), lnv_uiev_zchild_desc_cmp_);
                }
                for (i = 0u; i < cnt; ++i) {
                    LnvNode c_h = LNV_VEC_AT(zvec, LnvUiZChild_, mark + i)->node;
                    const LnvUiNode_ *cn = lnv_ui_get_node_(ui, c_h);
                    LnvNode hit;
                    if (cn == NULL || (cn->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) != 0u) continue;
                    hit = lnv_uiev_hit_test_rec_(ui, cn, child_pt, on_bar);
                    if (hit.id != 0u) {
                        if (own_bar && !*on_bar) break;
                        zvec->count = mark;
                        return hit;
                    }
                }
                zvec->count = mark;
            } else {
                /* OOM fallback: zero-allocation scan in descending (z_index, doc_order) (finding 19). */
                bool has_prev = false;
                int64_t prev_z = 0, cur_z = 0;
                uint32_t prev_doc = 0u, cur_doc = 0u;
                const LnvUiNode_ *cn;
                while ((cn = lnv_uiev_next_zchild_(ui, n, true, has_prev, prev_z, prev_doc, &cur_z, &cur_doc)) != NULL) {
                    has_prev = true;
                    prev_z = cur_z;
                    prev_doc = cur_doc;
                    if ((cn->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) == 0u) {
                        LnvNode hit = lnv_uiev_hit_test_rec_(ui, cn, child_pt, on_bar);
                        if (hit.id != 0u) {
                            if (!own_bar || *on_bar) return hit;
                            break;
                        }
                    }
                }
            }
        }
    }

    if (own_bar) {
        *on_bar = true;
        return n->self_handle;
    }
    if ((n->layout_cache.flags & LNV_UI_HOT_FLAG_HIT_TEST) == 0u) return none;
    if (cls != NULL && cls->resolved_cb.hit_test != NULL) {
        LnvWidgetSelf self;
        lnv_ui_self_(ui, n, cls, LNV_UI_CB_(hit_test), &self);
        return cls->resolved_cb.hit_test(&self, local_pt) ? n->self_handle : none;
    }
    return in_box ? n->self_handle : none;
}

/* ==== Core Event Routing (Tunnel -> Target -> Bubble, RFC-0011 §7.1) ========================= */

bool lnv_uiev_ask_class_(LnvUi *ui, LnvNode node, LnvUiEvent *ev)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvUiClassEntry_ *cls = n != NULL ? lnv_uireg_class_by_slot_(ui, n->class_slot) : NULL;
    bool handled = false;
    uint32_t above = 0u; /* how many classes extend `cls` in this node */
    ui->callback_depth++;
    for (; cls != NULL; ++above) {
        if (above + 1u >= n->layout.not_begun && /* else `init` of a class below has raised it */
            cls->resolved_cb.event != NULL && (!cls->extends || (cls->own_cb & LNV_UI_CB_(event)) != 0u)) {
            LnvWidgetSelf self;
            lnv_ui_self_(ui, n, cls, LNV_UI_CB_(event), &self);
            handled = (ui->drag != NULL && ui->drag->hooks->text_event(&self, cls->resolved_cb.event, ev)) ||
                      cls->resolved_cb.event(&self, ev) || ev->handled;
            n = lnv_ui_get_node_(ui, node);
        }
        cls = cls->extends && !handled && n != NULL ? lnv_ui_extended_(ui, cls) : NULL;
    }
    ui->callback_depth--;
    lnv_ui_flush_deferred_destroys_(ui);
    return handled;
}

static void lnv_uiev_invoke_node_handlers_(LnvUi *ui, LnvNode cur_h, LnvUiEvent *ev, bool preview_only,
                                           bool call_class_cb)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, cur_h);
    size_t mark;
    uint32_t snap_cnt = 0u, i;
    LnvSubscription sh;

    if (n == NULL) return;
    ev->current = cur_h;

    /* 1. Widget class handler runs BEFORE instance handlers in target & bubble phases (RFC §7.1). */
    if (call_class_cb && !ev->handled) {
        const LnvUiClassEntry_ *cls = lnv_uireg_class_by_slot_(ui, n->class_slot);
        if (cls != NULL && cls->hooks != NULL && cls->hooks->scroll_bars != NULL) {
            ui->callback_depth++;
            ev->handled = lnv_uisb_event_(ui, n, ev);
            ui->callback_depth--;
            lnv_ui_flush_deferred_destroys_(ui);
            n = lnv_ui_get_node_(ui, cur_h);
            if (n == NULL) return;
        }
        if (cls != NULL && cls->resolved_cb.event != NULL && !ev->handled) {
            ev->handled = lnv_uiev_ask_class_(ui, cur_h, ev);
            n = lnv_ui_get_node_(ui, cur_h);
            if (n == NULL) return;
        }
    }

    /* 2. Snapshot matching subscriptions on `n` into monotonic scratch (with 64-slot stack fallback, #86 review #6). */
    if (n->first_sub.id == 0u) return;
    mark = ui->ev_dispatch_scratch.count;
    {
        LnvSubscription stack_snap[64];
        bool using_stack = false;
        sh = n->first_sub;
        while (sh.id != 0u) {
            const LnvUiSubEntry_ *se = lnv_uiev_get_sub_(ui, sh);
            if (se == NULL) break;
            if (se->type == ev->type) {
                bool is_prev = (se->flags & LNV_HANDLER_PREVIEW) != 0u;
                if (is_prev == preview_only) {
                    if (!using_stack && lnv_vec_push(&ui->ev_dispatch_scratch, &sh) == LNV_OK) {
                        snap_cnt++;
                    } else {
                        if (!using_stack && snap_cnt <= 64u) {
                            if (snap_cnt > 0u) {
                                memcpy(stack_snap, LNV_VEC_AT(&ui->ev_dispatch_scratch, LnvSubscription, mark),
                                       (size_t)snap_cnt * sizeof(LnvSubscription));
                            }
                            ui->ev_dispatch_scratch.count = mark;
                            using_stack = true;
                        }
                        if (using_stack && snap_cnt < 64u) {
                            stack_snap[snap_cnt++] = sh;
                        } else {
                            ui->ev_dispatch_error = LNV_ERR_OUT_OF_MEMORY;
                            LNV_LOG_WARNF(ui->ctx, "ui", "event dispatch snapshot OOM; handler skipped");
                        }
                    }
                }
            }
            sh = se->next_on_node;
        }

        for (i = 0u; i < snap_cnt; ++i) {
            LnvSubscription sub_h =
                using_stack ? stack_snap[i] : *LNV_VEC_AT(&ui->ev_dispatch_scratch, LnvSubscription, mark + i);
            const LnvUiSubEntry_ *se = lnv_uiev_get_sub_(ui, sub_h);
            LnvUiHandlerFn fn;
            void *user;
            uint32_t flags;
            if (se == NULL) continue; /* unsubscribed during an earlier handler! */
            flags = se->flags;
            if (ev->handled && (flags & LNV_HANDLER_HANDLED_TOO) == 0u) continue;
            fn = se->fn;
            user = se->user;
            ui->callback_depth++;
            fn(ui, ev, user);
            ui->callback_depth--;
            lnv_ui_flush_deferred_destroys_(ui);
            /* The handler destroyed this node: its remaining handlers do not run. At depth 0 the flush above has
               already removed them; in a nested dispatch the node is only DESTROYING, so check the handle. */
            if (lnv_ui_get_node_(ui, cur_h) == NULL) break;
        }
        if (!using_stack) ui->ev_dispatch_scratch.count = mark;
    }
}

/* Where the pointer is in `n`; for a gesture its arguments say the same. */
static void lnv_uiev_locate_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiEvent *ev, bool has_vp_pt, LnvVec2 vp_pt)
{
    ev->position = has_vp_pt ? lnv_uiev_vp_to_local_(ui, n, vp_pt) : lnv_vec2(0.0f, 0.0f);
    if (has_vp_pt && ev->type >= LNV_UI_EVENT_PINCH && ev->type <= LNV_UI_EVENT_SWIPE) {
        memcpy((char *)(uintptr_t)ev->args + offsetof(LnvPinchEventArgs, center), &ev->position, sizeof(ev->position));
    }
}

bool lnv_uiev_dispatch_internal_(LnvUi *ui, LnvNode target, LnvUiEventType type, uint32_t routing,
                                 int64_t timestamp_ns, bool has_vp_pt, LnvVec2 vp_pt,
                                 const LnvEvent *input_ev, const void *args)
{
    return lnv_uiev_dispatch_up_to_(ui, target, lnv_uiev_null_node_(), type, routing, timestamp_ns, has_vp_pt, vp_pt,
                                    input_ev, args);
}

bool lnv_uiev_dispatch_up_to_(LnvUi *ui, LnvNode target, LnvNode last, LnvUiEventType type, uint32_t routing,
                              int64_t timestamp_ns, bool has_vp_pt, LnvVec2 vp_pt, const LnvEvent *input_ev, const void *args)
{
    LnvNode chain[LNV_UI_MAX_DEPTH + 2u];
    uint32_t len = 0u, i;
    LnvNode cur_h = target;
    LnvUiEvent ev;

#if defined(LNV_DEBUG)
    { /* it goes the way that ui.h and the registry say */
        const LnvUiEventEntry_ *said = lnv_uireg_event_by_id_(ui, type);
        LNV_ASSERT(said != NULL && said->routing == routing);
    }
#endif
    if (lnv_ui_get_node_(ui, target) == NULL) return false;
    /* Collect target -> ... -> root, then reverse so chain[0] = root, chain[len-1] = target. */
    while (cur_h.id != 0u && len < LNV_UI_MAX_DEPTH + 2u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, cur_h);
        if (cn == NULL) break;
        chain[len++] = cur_h;
        if (cur_h.id == last.id) break;
        cur_h = cn->parent;
    }
    if (len == 0u) return false;
    for (i = 0u; i < len / 2u; ++i) {
        LnvNode tmp = chain[i];
        chain[i] = chain[len - 1u - i];
        chain[len - 1u - i] = tmp;
    }

    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.target = target;
    ev.timestamp_ns = timestamp_ns;
    ev.input = input_ev;
    ev.args = args;

    /* 1. Tunnel phase (root -> target) for TUNNEL_BUBBLE events. */
    if (routing == LNV_ROUTING_TUNNEL_BUBBLE) {
        ev.phase = LNV_PHASE_TUNNEL;
        for (i = 0u; i < len; ++i) {
            const LnvUiNode_ *cn = lnv_ui_get_node_(ui, chain[i]);
            if (cn == NULL) continue;
            lnv_uiev_locate_(ui, cn, &ev, has_vp_pt, vp_pt);
            lnv_uiev_invoke_node_handlers_(ui, chain[i], &ev, true, false);
        }
    }

    /* 2. Target phase. */
    {
        const LnvUiNode_ *tn = lnv_ui_get_node_(ui, target);
        if (tn != NULL) {
            ev.phase = LNV_PHASE_TARGET;
            lnv_uiev_locate_(ui, tn, &ev, has_vp_pt, vp_pt);
            lnv_uiev_invoke_node_handlers_(ui, target, &ev, false, true);
        }
    }

    /* 3. Bubble phase (parent -> root) for BUBBLE and TUNNEL_BUBBLE events. */
    if ((routing == LNV_ROUTING_BUBBLE || routing == LNV_ROUTING_TUNNEL_BUBBLE) && len > 1u) {
        ev.phase = LNV_PHASE_BUBBLE;
        for (i = len - 1u; i > 0u; --i) {
            LnvNode anc_h = chain[i - 1u];
            const LnvUiNode_ *an = lnv_ui_get_node_(ui, anc_h);
            if (an == NULL) continue;
            lnv_uiev_locate_(ui, an, &ev, has_vp_pt, vp_pt);
            lnv_uiev_invoke_node_handlers_(ui, anc_h, &ev, false, true);
        }
    }

    /* 4. Unhandled CLICK executes the first bound LNV_PROP_COMMAND along the bubble chain (shared by pointer & semantic clicks). */
    if (type == LNV_UI_EVENT_CLICK && !ev.handled) {
        const LnvUiPropEntry_ *p_cmd = lnv_uireg_prop_by_id_(ui, LNV_PROP_COMMAND);
        if (p_cmd != NULL) {
            for (i = len; i > 0u; --i) {
                const LnvUiNode_ *cn = lnv_ui_get_node_(ui, chain[i - 1u]);
                if (cn != NULL && lnv_uiprop_is_applicable_(ui, cn, p_cmd)) {
                    LnvValue cv;
                    (void)lnv_uiprop_eval_(ui, cn, p_cmd, &cv);
                    if (cv.type == LNV_VALUE_COMMAND && cv.u.command.id != 0u &&
                        lnv_ui_command_is_enabled(ui, cv.u.command)) {
                        (void)lnv_ui_command_execute(ui, cv.u.command);
                        ev.handled = true;
                        break;
                    }
                }
            }
        }
    }

    return ev.handled;
}

/* ==== Hover, Cursor & Pointer Capture Helpers ================================================ */

void lnv_uiev_set_cursor_(LnvUi *ui, LnvSystemCursor cursor)
{
    if (!ui->has_host || ui->host.set_cursor == NULL) return;
    if (!ui->has_active_cursor || ui->active_cursor != cursor) {
        ui->active_cursor = cursor;
        ui->has_active_cursor = true;
        ui->callback_depth++;
        (void)ui->host.set_cursor(ui->host.user, cursor);
        ui->callback_depth--;
    }
}

/* `held`: a button went down in it, so the parts of what is around it have no say. */
static void lnv_uiev_sync_cursor_(LnvUi *ui, LnvNode hit_h, bool held)
{
    LnvSystemCursor desired = LNV_CURSOR_DEFAULT;
    const LnvUiPropEntry_ *pc = lnv_uireg_prop_by_id_(ui, LNV_PROP_CURSOR);
    LnvNode cur_h = hit_h;
    const LnvUiNode_ *hit = lnv_ui_get_node_(ui, hit_h);
    uint32_t guard = 0u;
    if (ui->zoom != NULL) {
        desired = ui->zoom->hooks->cursor(ui, hit_h, held);
        if (desired != LNV_CURSOR_DEFAULT) pc = NULL;
    }
    if (held ? lnv_uisb_hovers_(ui, hit_h) : (hit != NULL && lnv_uisb_hit_(ui, hit, lnv_uiev_vp_to_local_(ui, hit, ui->last_pointer_pos)))) {
        cur_h.id = 0u; /* the bar may have come to the pointer, and not the pointer to the bar */
    }
    if (hit_h.id != 0u && ui->bar_drag.node.id == hit_h.id) {
        cur_h.id = 0u; /* not the cursor for the text below the bar */
    }
    while (pc != NULL && cur_h.id != 0u && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, cur_h);
        const LnvUiClassEntry_ *cls;
        LnvValue v;
        if (cn == NULL) break;
        cls = lnv_uireg_class_by_slot_(ui, cn->class_slot);
        if (cls != NULL && cls->hooks != NULL && cls->hooks->cursor != NULL && (!held || cur_h.id == hit_h.id)) {
            desired = cls->hooks->cursor(ui, cn);
            if (desired != LNV_CURSOR_DEFAULT) break;
        }
        (void)lnv_uiprop_eval_(ui, cn, pc, &v);
        if (v.type == LNV_VALUE_ENUM && v.u.bits < LNV_CURSOR_COUNT && v.u.bits != LNV_CURSOR_DEFAULT) {
            desired = (LnvSystemCursor)v.u.bits;
            break;
        }
        cur_h = cn->parent;
    }
    lnv_uiev_set_cursor_(ui, desired);
}

static uint32_t lnv_uiev_collect_chain_(const LnvUi *ui, LnvNode leaf, LnvNode out_chain[LNV_UI_MAX_DEPTH + 2u])
{
    uint32_t len = 0u;
    uint32_t i;
    LnvNode cur = leaf;
    while (cur.id != 0u && len < LNV_UI_MAX_DEPTH + 2u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, cur);
        if (cn == NULL) break;
        out_chain[len++] = cur;
        cur = cn->parent;
    }
    /* Reverse in-place so out_chain[0] is shallowest (root) and out_chain[len-1] is leaf. */
    for (i = 0u; i < len / 2u; ++i) {
        LnvNode tmp = out_chain[i];
        out_chain[i] = out_chain[len - 1u - i];
        out_chain[len - 1u - i] = tmp;
    }
    return len;
}

static void lnv_uiev_set_chain_state_(LnvUi *ui, LnvNode leaf, LnvStates bit, bool on)
{
    uint32_t guard = 0u;
    LnvNode cur = leaf;
    while (cur.id != 0u && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, cur);
        if (cn == NULL) break;
        lnv_uiev_set_managed_state_(ui, cn, bit, on);
        cur = cn->parent;
    }
}

static void lnv_uiev_clear_chain_until_(LnvUi *ui, LnvNode leaf, LnvNode stop_inclusive, LnvStates bit)
{
    uint32_t guard = 0u;
    LnvNode cur = leaf;
    while (cur.id != 0u && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, cur);
        LnvNode next;
        if (cn == NULL) break;
        next = cn->parent;
        lnv_uiev_set_managed_state_(ui, cn, bit, false);
        if (cur.id == stop_inclusive.id) break;
        cur = next;
    }
}

void lnv_uiev_clear_pressed_from_(LnvUi *ui, LnvNode start_leaf)
{
    uint32_t guard = 0u;
    LnvNode cur = start_leaf;
    while (cur.id != 0u && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, cur);
        uint32_t j;
        bool held_by_other = false;
        if (cn == NULL) break;
        for (j = 0u; j < LNV_UI_MAX_ACTIVE_POINTERS; ++j) {
            const LnvUiPointerTrack_ *op = &ui->pointers[j];
            if (op->active && op->pressed && op->pressed_node.id != 0u &&
                lnv_uiev_is_ancestor_(ui, cur, op->pressed_node)) {
                held_by_other = true;
                break;
            }
        }
        /* Since tree parents are unique, if cur is held by another pointer then all ancestors above cur are too. */
        if (held_by_other) break;
        lnv_uiev_set_managed_state_(ui, cn, LNV_STATE_PRESSED, false);
        cur = cn->parent;
    }
}

void lnv_uiev_clear_pressed_until_(LnvUi *ui, LnvNode leaf, LnvNode stop_inclusive)
{
    lnv_uiev_clear_chain_until_(ui, leaf, stop_inclusive, LNV_STATE_PRESSED);
}

#define LNV_UI_TOOLTIP_DELAY_NS (500LL * LNV_NS_PER_MS)

static LnvNode lnv_uiev_find_tooltip_target_(const LnvUi *ui, LnvNode start_h, LnvVec2 win_pt,
                                             uint64_t *out_sub_key, const char **out_text,
                                             LnvRect *out_anchor_rect, bool *out_has_sub_rect)
{
    const LnvUiPropEntry_ *pt = lnv_uireg_prop_by_id_(ui, LNV_PROP_TOOL_TIP);
    LnvNode cur = start_h;
    uint32_t guard = 0u;
    if (out_text != NULL) *out_text = NULL;
    if (out_sub_key != NULL) *out_sub_key = 0u;
    if (out_has_sub_rect != NULL) *out_has_sub_rect = false;
    while (cur.id != 0u && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, cur);
        if (cn == NULL) break;
        const LnvUiBarHooks_ *bar = cn->widget_id == LNV_WIDGET_TOOL_BAR ? ui->kind.tool_bar
                                  : cn->widget_id == LNV_WIDGET_STATUS_BAR ? ui->kind.status_bar : NULL;
        if (bar != NULL) {
            uint64_t sk = 0u;
            const char *stxt = NULL;
            LnvRect sr;
            bool ok;
            memset(&sr, 0, sizeof(sr));
            ok = bar->tooltip(ui, cn, win_pt, &sk, &stxt, &sr);
            if (ok && stxt != NULL && stxt[0] != '\0') {
                if (out_text != NULL) *out_text = stxt;
                if (out_sub_key != NULL) *out_sub_key = sk;
                if (out_anchor_rect != NULL) *out_anchor_rect = sr;
                if (out_has_sub_rect != NULL) *out_has_sub_rect = true;
                return cur;
            }
        }
        if (pt != NULL && (cn->own_prop_count > 0u || cn->style_set != NULL)) {
            LnvValue v;
            (void)lnv_uiprop_eval_(ui, cn, pt, &v);
            if (v.type == LNV_VALUE_STRING && v.u.str.ptr != NULL && v.u.str.len > 0u) {
                if (out_text != NULL) *out_text = v.u.str.ptr;
                return cur;
            }
        }
        cur = cn->parent;
    }
    return lnv_uiev_null_node_();
}

static void lnv_uiev_hide_tooltip_(LnvUi *ui)
{
    ui->tooltip_deadline_ns = INT64_MAX;
    ui->tooltip_target.id = 0u;
    ui->tooltip_sub_key = 0u;
    ui->tooltip_has_sub_rect = false;
    if (ui->tooltip_open) {
        ui->tooltip_open = false;
        if (ui->tooltip_node.id != 0u && lnv_ui_get_node_(ui, ui->tooltip_node) != NULL) {
            lnv_ui_close_popup(ui, ui->tooltip_node);
        }
    }
}

static void lnv_uiev_update_tooltip_for_hover_(LnvUi *ui, LnvNode new_hit, int64_t ts_ns, LnvVec2 win_pt)
{
    const char *txt = NULL;
    uint64_t sub_key = 0u;
    LnvRect sub_rect;
    bool has_sub = false;
    LnvNode tt_target;
    memset(&sub_rect, 0, sizeof(sub_rect));
    tt_target = lnv_uiev_find_tooltip_target_(ui, new_hit, win_pt, &sub_key, &txt, &sub_rect, &has_sub);
    if (ui->tooltip_suppressed_node.id != 0u) {
        if (tt_target.id == ui->tooltip_suppressed_node.id && sub_key == ui->tooltip_suppressed_sub) {
            lnv_uiev_hide_tooltip_(ui);
            return;
        }
        ui->tooltip_suppressed_node.id = 0u;
        ui->tooltip_suppressed_sub = 0u;
    }
    if (tt_target.id == ui->tooltip_target.id && sub_key == ui->tooltip_sub_key) return;
    lnv_uiev_hide_tooltip_(ui);
    if (tt_target.id != 0u && txt != NULL && lnv_uireg_class_by_id_(ui, LNV_WIDGET_TOOLTIP) != NULL) {
        int64_t base = ui->has_frame ? ui->frame.time_ns : ts_ns;
        ui->tooltip_target = tt_target;
        ui->tooltip_sub_key = sub_key;
        ui->tooltip_anchor_rect = sub_rect;
        ui->tooltip_has_sub_rect = has_sub;
        ui->tooltip_deadline_ns = lnv_ui_deadline_add_(base, LNV_UI_TOOLTIP_DELAY_NS);
    }
}

LNV_UI_NOINLINE_ void lnv_uiev_pointer_at_(LnvUi *ui, LnvViewportId viewport, const LnvPointerEventData *pe)
{
    ui->last_pointer_pos = lnv_vec2(pe->x, pe->y);
    ui->last_pointer_viewport = viewport;
    ui->pointer_inside = pe->pointer_type != LNV_POINTER_TOUCH;
    ui->has_last_pointer_pos = ui->cursor_stale = true;
}

static LNV_UI_NOINLINE_ void lnv_uiev_pointer_left_(LnvUi *ui, LnvViewportId viewport)
{
    if (ui->last_pointer_viewport == viewport) ui->pointer_inside = false;
}

void lnv_uiev_refresh_cursor_(LnvUi *ui)
{
    LnvNode at = ui->hovered_node;
    uint32_t i;
    if (!ui->has_host || ui->host.set_cursor == NULL || (ui->drag != NULL && ui->drag->has_pointer)) return;
    for (i = 0u; i < LNV_UI_MAX_ACTIVE_POINTERS; ++i) {
        const LnvUiPointerTrack_ *tr = &ui->pointers[i];
        if (tr->active && tr->capture_node.id != 0u && tr->pointer_type != LNV_POINTER_TOUCH) {
            lnv_uiev_sync_cursor_(ui, tr->capture_node, true);
            return;
        }
    }
    /* The content may have moved below a pointer that rests. To look for what is there takes 0.3 ms with ten thousand nodes, so not
     * in each frame of an animation somewhere else. */
    if ((at.id != 0u || ui->pointer_inside) && ui->has_last_pointer_pos) {
        if (ui->cursor_stale) ui->cursor_at = lnv_uiev_hit_test_viewport_(ui, ui->last_pointer_viewport, ui->last_pointer_pos);
        ui->cursor_stale = false;
        at = ui->cursor_at;
    }
    if (at.id != 0u || ui->has_active_cursor) lnv_uiev_sync_cursor_(ui, at, false);
}

void lnv_uiev_update_hover_(LnvUi *ui, LnvNode new_hit, int64_t ts_ns, LnvVec2 vp_pt, const LnvEvent *in_ev)
{
    LnvNode old_h = ui->hovered_node;
    LnvNode old_chain[LNV_UI_MAX_DEPTH + 2u];
    LnvNode new_chain[LNV_UI_MAX_DEPTH + 2u];
    uint32_t old_len, new_len, common = 0u, i;

    lnv_uisb_pointer_over_(ui, new_hit);
    if (old_h.id == new_hit.id) {
        const LnvUiNode_ *nh = lnv_ui_get_node_(ui, new_hit);
        if (nh != NULL && (nh->widget_id == LNV_WIDGET_TOOL_BAR || nh->widget_id == LNV_WIDGET_STATUS_BAR)) {
            lnv_uiev_update_tooltip_for_hover_(ui, new_hit, ts_ns, vp_pt);
        }
        return;
    }
    old_len = lnv_uiev_collect_chain_(ui, old_h, old_chain);
    new_len = lnv_uiev_collect_chain_(ui, new_hit, new_chain);
    while (common < old_len && common < new_len && old_chain[common].id == new_chain[common].id) {
        common++;
    }

    ui->hovered_node = new_hit;
    ui->cursor_stale = true;

    /* 1. Leave old non-overlapping suffix from deep to shallow (RFC-0011 §7.2). */
    for (i = old_len; i > common; --i) {
        LnvNode h = old_chain[i - 1u];
        LnvUiNode_ *on = lnv_ui_get_node_(ui, h);
        /* Each of them hears that the pointer has left, whatever a callback does to the new target (KI-1263), unless the target
         * has been moved into it. */
        if (on != NULL && !lnv_uiev_is_ancestor_(ui, h, ui->hovered_node)) {
            lnv_uiev_set_managed_state_(ui, on, LNV_STATE_HOVER, false);
            (void)lnv_uiev_dispatch_internal_(ui, h, LNV_UI_EVENT_POINTER_LEAVE, LNV_ROUTING_DIRECT, ts_ns, true,
                                              vp_pt, in_ev, NULL);
        }
    }

    /* 2. Enter new non-overlapping suffix from shallow to deep (RFC-0011 §7.2). */
    for (i = common; i < new_len && ui->hovered_node.id == new_hit.id; ++i) {
        LnvNode h = new_chain[i];
        LnvUiNode_ *nn = lnv_ui_get_node_(ui, h);
        if (nn != NULL && lnv_uiev_is_ancestor_(ui, h, ui->hovered_node)) {
            lnv_uiev_set_managed_state_(ui, nn, LNV_STATE_HOVER, true);
            (void)lnv_uiev_dispatch_internal_(ui, h, LNV_UI_EVENT_POINTER_ENTER, LNV_ROUTING_DIRECT, ts_ns, true,
                                              vp_pt, in_ev, NULL);
        }
    }
    if (ui->hovered_node.id != new_hit.id) {
        ui->cursor_stale = true;
        lnv_uisb_pointer_over_(ui, ui->hovered_node);
    }
    lnv_uiev_update_tooltip_for_hover_(ui, ui->hovered_node, ts_ns, vp_pt);
}

LnvUiPointerTrack_ *lnv_uiev_find_pointer_(LnvUi *ui, LnvViewportId viewport, uint64_t pointer_id, bool create)
{
    uint32_t i, free_slot = LNV_UI_MAX_ACTIVE_POINTERS;
    for (i = 0u; i < LNV_UI_MAX_ACTIVE_POINTERS; ++i) {
        if (ui->pointers[i].active && ui->pointers[i].viewport == viewport &&
            ui->pointers[i].pointer_id == pointer_id) {
            return &ui->pointers[i];
        }
        if (!ui->pointers[i].active && free_slot == LNV_UI_MAX_ACTIVE_POINTERS) free_slot = i;
    }
    if (!create || free_slot >= LNV_UI_MAX_ACTIVE_POINTERS) return NULL;
    memset(&ui->pointers[free_slot], 0, sizeof(LnvUiPointerTrack_));
    ui->pointers[free_slot].active = true;
    ui->pointers[free_slot].viewport = viewport;
    ui->pointers[free_slot].pointer_id = pointer_id;
    ui->pointers[free_slot].long_press_deadline_ns = INT64_MAX;
    return &ui->pointers[free_slot];
}

void lnv_uiev_clear_pointer_(LnvUi *ui, LnvUiPointerTrack_ *pt)
{
    LnvNode old_pressed = pt->pressed ? pt->pressed_node : lnv_uiev_null_node_();
    if (pt->touch.pan.id != 0u) lnv_uitouch_drop_(ui, &pt->touch);
    memset(pt, 0, sizeof(*pt));
    pt->long_press_deadline_ns = INT64_MAX;
    if (old_pressed.id != 0u) {
        lnv_uiev_clear_pressed_from_(ui, old_pressed);
    }
}

void lnv_uiev_clear_pointers_for_viewport_(LnvUi *ui, LnvViewportId viewport)
{
    uint32_t i;
    if (ui == NULL || viewport == LNV_VIEWPORT_MAIN) return;
    for (i = 0u; i < LNV_UI_MAX_ACTIVE_POINTERS; ++i) {
        if (ui->pointers[i].active && ui->pointers[i].viewport == viewport) {
            lnv_uiev_clear_pointer_(ui, &ui->pointers[i]);
        }
    }
}

void lnv_uiev_clear_hover_after_viewport_detach_(LnvUi *ui)
{
    if (ui == NULL || ui->hovered_node.id == 0u) return;
    lnv_uiev_update_hover_(ui, lnv_uiev_null_node_(), ui->has_frame ? ui->frame.time_ns : 0,
                           lnv_vec2(0.0f, 0.0f), NULL);
}

void lnv_uiev_on_viewport_destroy_(LnvUi *ui, LnvViewportId viewport)
{
    if (ui == NULL || viewport == LNV_VIEWPORT_MAIN) return;
    if (ui->tab_switch != NULL) lnv_uitsw_check_(ui);
    lnv_uiev_clear_pointers_for_viewport_(ui, viewport);
    if (ui->hovered_node.id != 0u && lnv_ui_node_viewport_(ui, ui->hovered_node) == viewport) {
        lnv_uiev_clear_hover_after_viewport_detach_(ui);
    }
}

float lnv_uiev_drag_threshold_(const LnvUi *ui, LnvPointerType ptype)
{
    float def_val = (ptype == LNV_POINTER_MOUSE) ? 4.0f : 8.0f;
    const char *tok = (ptype == LNV_POINTER_MOUSE) ? "gesture.dragThresholdMouse" : "gesture.dragThresholdTouch";
    LnvValue v;
    if (ui->theme != NULL && lnv_theme_token(ui->theme, tok, &v) == LNV_OK && v.type == LNV_VALUE_FLOAT &&
        v.u.f >= 0.0f) {
        return v.u.f;
    }
    return def_val;
}

/* ==== Focus & Scope Helpers (RFC-0011 §7.3) ================================================== */

static LnvNode lnv_uiev_find_focus_scope_(const LnvUi *ui, LnvNode start)
{
    const LnvUiPropEntry_ *ps = lnv_uireg_prop_by_id_(ui, LNV_PROP_FOCUS_SCOPE);
    LnvNode modal = lnv_uipop_top_modal_(ui, ui->active_viewport);
    LnvNode cur_h = start;
    uint32_t guard = 0u;
    if (modal.id != 0u) {
        if (!lnv_uiev_is_ancestor_(ui, modal, start)) return modal;
    }
    while (ps != NULL && cur_h.id != 0u && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, cur_h);
        LnvValue v;
        if (cn == NULL) break;
        if (modal.id != 0u && cur_h.id == modal.id) return modal;
        (void)lnv_uiprop_eval_(ui, cn, ps, &v);
        if (v.type == LNV_VALUE_BOOL && v.u.b) return cur_h;
        if ((cn->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) != 0u) return cur_h;
        cur_h = cn->parent;
    }
    if (modal.id != 0u) return modal;
    return lnv_ui_viewport_root_(ui, ui->active_viewport);
}

static void lnv_uiev_collect_focusables_rec_(LnvUi *ui, LnvNode cur_h, bool include_neg_tab, uint32_t *doc_counter)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, cur_h);
    LnvNode ch;
    if (n == NULL) return;
    if (n->layout_cache.visibility != 0u || (n->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u) return;
    if ((n->layout_cache.flags & LNV_UI_HOT_FLAG_ENABLED) == 0u || (n->states & LNV_STATE_DISABLED) != 0u) return;

    if (n->widget_id == LNV_WIDGET_DIALOG && !include_neg_tab) {
        size_t before_cnt = ui->ev_focus_scratch.count;
        ch = n->first_child;
        while (ch.id != 0u) {
            const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
            if (cn == NULL) break;
            if ((cn->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) == 0u) {
                lnv_uiev_collect_focusables_rec_(ui, ch, include_neg_tab, doc_counter);
            }
            ch = cn->next_sibling;
        }
        /* RFC-0014 §6.2: Dialog is a fallback Tab stop only when it has no focusable descendants. */
        if (ui->ev_focus_scratch.count == before_cnt && lnv_uiev_node_is_focusable_(ui, n)) {
            LnvUiFocusCand_ c;
            c.node = cur_h;
            c.tab_index = 0;
            c.doc_order = (*doc_counter)++;
            c.wb = lnv_node_window_bounds(ui, cur_h);
            (void)lnv_vec_push(&ui->ev_focus_scratch, &c);
        }
        return;
    }

    if ((n->flags & (LNV_UI_NODE_FLAG_FRAME | LNV_UI_NODE_FLAG_NO_TAB)) == 0u && lnv_uiev_node_is_focusable_(ui, n)) {
        const LnvUiPropEntry_ *pt = lnv_uireg_prop_by_id_(ui, LNV_PROP_TAB_INDEX);
        int32_t tab_idx = 0;
        if (pt != NULL) {
            LnvValue v;
            (void)lnv_uiprop_eval_(ui, n, pt, &v);
            if (v.type == LNV_VALUE_INT32) tab_idx = v.u.i;
        }
        if (include_neg_tab || tab_idx >= 0) {
            LnvUiFocusCand_ c;
            c.node = cur_h;
            c.tab_index = tab_idx;
            c.doc_order = (*doc_counter)++;
            c.wb = lnv_node_window_bounds(ui, cur_h);
            (void)lnv_vec_push(&ui->ev_focus_scratch, &c);
        }
    }

    ch = n->first_child;
    while (ch.id != 0u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        if ((cn->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) == 0u) {
            lnv_uiev_collect_focusables_rec_(ui, ch, include_neg_tab, doc_counter);
        }
        ch = cn->next_sibling;
    }
}

static bool lnv_uiev_focus_cand_less_(const LnvUiFocusCand_ *a, const LnvUiFocusCand_ *b)
{
    bool a_pos = a->tab_index > 0;
    bool b_pos = b->tab_index > 0;
    if (a_pos != b_pos) return a_pos; /* positive tabIndex comes BEFORE 0 (RFC-0011 §7.3) */
    if (a_pos && a->tab_index != b->tab_index) return a->tab_index < b->tab_index;
    return a->doc_order < b->doc_order;
}

LnvNode lnv_uiev_find_first_focusable_in_viewport_(LnvUi *ui, LnvViewportId viewport)
{
    LnvNode none = {0u};
    return ui != NULL ? lnv_uiev_first_focusable_in_(ui, lnv_ui_viewport_root_(ui, viewport)) : none;
}

LnvNode lnv_uiev_first_focusable_in_(LnvUi *ui, LnvNode root_h)
{
    LnvNode none = {0u};
    uint32_t doc_counter = 0u;
    size_t i, j, cnt;
    if (root_h.id == 0u) return none;
    ui->ev_focus_scratch.count = 0u;
    lnv_uiev_collect_focusables_rec_(ui, root_h, false, &doc_counter);
    cnt = ui->ev_focus_scratch.count;
    if (cnt == 0u) return none;
    for (i = 1u; i < cnt; ++i) {
        LnvUiFocusCand_ key = *LNV_VEC_AT(&ui->ev_focus_scratch, LnvUiFocusCand_, i);
        j = i;
        while (j > 0u && lnv_uiev_focus_cand_less_(&key, LNV_VEC_AT(&ui->ev_focus_scratch, LnvUiFocusCand_, j - 1u))) {
            *LNV_VEC_AT(&ui->ev_focus_scratch, LnvUiFocusCand_, j) =
                *LNV_VEC_AT(&ui->ev_focus_scratch, LnvUiFocusCand_, j - 1u);
            j--;
        }
        *LNV_VEC_AT(&ui->ev_focus_scratch, LnvUiFocusCand_, j) = key;
    }
    return LNV_VEC_AT(&ui->ev_focus_scratch, LnvUiFocusCand_, 0u)->node;
}

static void lnv_uiev_fallback_focus_at_(LnvUi *ui, LnvNode start_anc)
{
    LnvNode anc_h = start_anc;
    uint32_t guard = 0u;
    while (anc_h.id != 0u && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        const LnvUiNode_ *an = lnv_ui_get_node_(ui, anc_h);
        if (an == NULL) break;
        if (lnv_uiev_node_is_focusable_(ui, an)) {
            (void)lnv_node_focus(ui, anc_h, LNV_FOCUS_PROGRAM);
            return;
        }
        if ((an->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) != 0u) break;
        anc_h = an->parent;
    }
    (void)lnv_node_focus(ui, lnv_uiev_null_node_(), LNV_FOCUS_PROGRAM);
}

static void lnv_uiev_fallback_focus_from_(LnvUi *ui, LnvNode lost_node)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, lost_node);
    lnv_uiev_fallback_focus_at_(ui, n != NULL ? n->parent : lnv_uiev_null_node_());
}

/* ==== Command & Shortcut Matching (RFC-0011 §7.4, RFC-0028 §1/§4) =========================== */

LnvKeyMods lnv_uiev_normalize_mods_(LnvKeyMods mods)
{
    LnvKeyMods out = mods & (LNV_MOD_SHIFT | LNV_MOD_CTRL | LNV_MOD_ALT | LNV_MOD_SUPER);
    if ((mods & LNV_MOD_PRIMARY) != 0u) {
#if defined(__APPLE__)
        out |= LNV_MOD_SUPER;
#else
        out |= LNV_MOD_CTRL;
#endif
    }
    return out;
}

static LnvResult lnv_uiev_validate_cmd_str_(const LnvUi *ui, const char *s, size_t min_len, size_t max_len,
                                            const char *field)
{
    size_t len = 0u;
    if (s == NULL) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "command: %s is NULL", field);
    }
    while (s[len] != '\0') {
        unsigned char c = (unsigned char)s[len];
        if (c < 0x20u || c == 0x7Fu) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "command: %s contains control char", field);
        }
        len++;
        if (len > max_len) {
            return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "command: %s exceeds %u bytes", field, (unsigned)max_len);
        }
    }
    if (len < min_len) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "command: %s is too short", field);
    }
    if (!lnv_uival_utf8_valid_(s, len)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "command: %s contains invalid UTF-8", field);
    }
    return LNV_OK;
}

bool lnv_uiev_clean_str_ok_(const char *s, size_t min_len, size_t max_len)
{
    size_t len = 0u;
    if (s == NULL) return false;
    while (s[len] != '\0') {
        unsigned char c = (unsigned char)s[len];
        if (c < 0x20u || c == 0x7Fu) return false;
        len++;
        if (len > max_len) return false;
    }
    if (len < min_len) return false;
    return lnv_uival_utf8_valid_(s, len);
}

static void lnv_uiev_free_cmd_strings_(LnvUi *ui, LnvUiCmdEntry_ *ce)
{
    lnv_uival_strfree_(ui->alloc, ce->name);
    lnv_uival_strfree_(ui->alloc, ce->label);
    lnv_uival_strfree_(ui->alloc, ce->icon_name);
    lnv_uival_strfree_(ui->alloc, ce->radio_group);
    lnv_uival_strfree_(ui->alloc, ce->category);
    ce->name = NULL;
    ce->label = NULL;
    ce->icon_name = NULL;
    ce->radio_group = NULL;
    ce->category = NULL;
}

static void lnv_uiev_compact_cmd_listener_vec_(LnvVec *vec)
{
    size_t rd = 0u, wr = 0u;
    while (rd < vec->count) {
        LnvUiCmdListenerEntry_ *e = LNV_VEC_AT(vec, LnvUiCmdListenerEntry_, rd);
        if (!e->removed) {
            if (wr != rd) {
                *LNV_VEC_AT(vec, LnvUiCmdListenerEntry_, wr) = *e;
            }
            wr++;
        }
        rd++;
    }
    vec->count = wr;
}

static void lnv_uiev_compact_cmd_listeners_(LnvUi *ui)
{
    lnv_uiev_compact_cmd_listener_vec_(&ui->cmd_listeners);
}

static void lnv_uiev_notify_internal_cmd_listeners_(LnvUi *ui, LnvCommand cmd, uint32_t flags)
{
    LnvUiCmdListenerEntry_ stack_snap[64];
    LnvUiCmdListenerEntry_ *snap = stack_snap;
    size_t snap_cnt = 0u, i, cap;
    bool heap_snap = false;
    if (ui == NULL || ui->internal_cmd_listeners.count == 0u) return;

    cap = ui->internal_cmd_listeners.count;
    if (cap > 64u) {
        snap = (LnvUiCmdListenerEntry_ *)lnv_alloc(ui->alloc, cap * sizeof(LnvUiCmdListenerEntry_),
                                                   LNV_ALIGNOF(LnvUiCmdListenerEntry_));
        if (snap == NULL) {
            snap = stack_snap;
            cap = 64u;
        } else {
            heap_snap = true;
        }
    }
    for (i = 0u; i < ui->internal_cmd_listeners.count && snap_cnt < cap; ++i) {
        const LnvUiCmdListenerEntry_ *e = LNV_VEC_AT(&ui->internal_cmd_listeners, LnvUiCmdListenerEntry_, i);
        if (!e->removed && e->fn != NULL) {
            snap[snap_cnt++] = *e;
        }
    }
    if (snap_cnt > 0u) {
        ui->internal_cmd_listener_dispatch_depth++;
        for (i = 0u; i < snap_cnt; ++i) {
            size_t j;
            bool still_live = false;
            for (j = 0u; j < ui->internal_cmd_listeners.count; ++j) {
                const LnvUiCmdListenerEntry_ *cur =
                    LNV_VEC_AT(&ui->internal_cmd_listeners, LnvUiCmdListenerEntry_, j);
                if (cur->id == snap[i].id && !cur->removed) {
                    still_live = true;
                    break;
                }
            }
            if (!still_live) continue;
            ui->callback_depth++;
            snap[i].fn(ui, cmd, flags, snap[i].user);
            ui->callback_depth--;
            lnv_ui_flush_deferred_destroys_(ui);
        }
        ui->internal_cmd_listener_dispatch_depth--;
        if (ui->internal_cmd_listener_dispatch_depth == 0u) {
            lnv_uiev_compact_cmd_listener_vec_(&ui->internal_cmd_listeners);
        }
    }
    if (heap_snap) {
        lnv_free(ui->alloc, snap, cap * sizeof(LnvUiCmdListenerEntry_), LNV_ALIGNOF(LnvUiCmdListenerEntry_));
    }
}

static void lnv_uiev_notify_internal_scope_change_(LnvUi *ui)
{
    LnvCommand zero;
    zero.id = 0u;
    lnv_uiev_notify_internal_cmd_listeners_(ui, zero, 0u);
}

void lnv_uiev_notify_cmd_change_(LnvUi *ui, LnvCommand cmd, uint32_t flags)
{
    LnvUiCmdListenerEntry_ snap[LNV_UI_MAX_COMMAND_LISTENERS];
    uint32_t snap_cnt = 0u, i;
    if (ui == NULL || cmd.id == 0u) return;
    ui->cmd_version++;
    if (ui->internal_cmd_listeners.count > 0u) {
        lnv_uiev_notify_internal_cmd_listeners_(ui, cmd, flags);
    }
    if (ui->cmd_listeners.count == 0u) return;

    for (i = 0u; i < (uint32_t)ui->cmd_listeners.count && snap_cnt < LNV_UI_MAX_COMMAND_LISTENERS; ++i) {
        const LnvUiCmdListenerEntry_ *e = LNV_VEC_AT(&ui->cmd_listeners, LnvUiCmdListenerEntry_, i);
        if (!e->removed && e->fn != NULL) {
            snap[snap_cnt++] = *e;
        }
    }
    if (snap_cnt == 0u) return;

    ui->cmd_listener_dispatch_depth++;
    for (i = 0u; i < snap_cnt; ++i) {
        size_t j;
        bool still_live = false;
        if (flags != LNV_COMMAND_CHANGE_DESTROYED) {
            const LnvUiCmdEntry_ *ce = lnv_uiev_get_cmd_(ui, cmd);
            if (ce == NULL || ce->destroying) break;
        }
        for (j = 0u; j < ui->cmd_listeners.count; ++j) {
            const LnvUiCmdListenerEntry_ *cur = LNV_VEC_AT(&ui->cmd_listeners, LnvUiCmdListenerEntry_, j);
            if (cur->id == snap[i].id && !cur->removed) {
                still_live = true;
                break;
            }
        }
        if (!still_live) continue;
        ui->callback_depth++;
        snap[i].fn(ui, cmd, flags, snap[i].user);
        ui->callback_depth--;
        lnv_ui_flush_deferred_destroys_(ui);
    }
    ui->cmd_listener_dispatch_depth--;
    if (ui->cmd_listener_dispatch_depth == 0u) {
        lnv_uiev_compact_cmd_listeners_(ui);
    }
}

LnvResult lnv_uiev_snapshot_commands_(const LnvUi *ui, LnvVec *out_snaps)
{
    uint32_t cursor = 0u;
    uint64_t raw = 0u;
    void *payload = NULL;
    while (lnv_handle_table_next(&ui->commands, &cursor, &raw, &payload)) {
        const LnvUiCmdEntry_ *ce = (const LnvUiCmdEntry_ *)payload;
        LnvUiCmdSnap_ sn;
        LnvResult r;
        if (ce->destroying || ce->name == NULL) continue;
        sn.handle = ce->self_handle;
        sn.scope = ce->scope;
        sn.name = ce->name;
        sn.default_first = ce->shortcut;
        sn.default_second = ce->shortcut_second;
        sn.enabled = ce->enabled;
        r = lnv_vec_push(out_snaps, &sn);
        if (r != LNV_OK) return r;
    }
    return LNV_OK;
}

/* ==== Wheel Scrolling on Nearest ScrollView ================================================== */

LnvVec2 lnv_uiev_wheel_delta_(const LnvEvent *ev, LnvVec2 viewport)
{
    const LnvPointerEventData *pe = &ev->u.pointer;
    float unit = pe->wheel_unit_dip > 0.0f ? pe->wheel_unit_dip : 48.0f;
    LnvVec2 d = lnv_vec2(pe->wheel_x * unit, -pe->wheel_y * unit);
    if (!isfinite(d.x) || !isfinite(d.y)) return lnv_vec2(0.0f, 0.0f);
    if ((pe->mods & LNV_MOD_SHIFT) != 0u && d.x == 0.0f) d = lnv_vec2(d.y, 0.0f);
    if ((pe->wheel_flags & LNV_WHEEL_PRECISE) == 0u) {
        /* The system may be set to a page for each notch: keep a little of the old page in sight. */
        float mx = viewport.x * 0.9f, my = viewport.y * 0.9f;
        if (mx > 0.0f && fabsf(d.x) > mx) d.x = d.x > 0.0f ? mx : -mx;
        if (my > 0.0f && fabsf(d.y) > my) d.y = d.y > 0.0f ? my : -my;
    }
    return d;
}

bool lnv_uiev_try_wheel_scroll_(LnvUi *ui, LnvNode start, LnvNode end, const LnvEvent *ev)
{
    LnvNode cur_h = start;
    uint32_t guard = 0u;
    while (cur_h.id != end.id && cur_h.id != 0u && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, cur_h);
        if (cn == NULL) break;
        if (lnv_ui_kind_(ui, cn) == LNV_WIDGET_SCROLL_VIEW) {
            LnvVec2 wheel = lnv_uiev_wheel_delta_(ev, lnv_uiscroll_wheel_view_(ui, cn));
            if (lnv_uiscroll_add_(ui, cur_h, wheel, ev)) return true;
        }
        cur_h = cn->parent;
    }
    return false;
}

/* ==== Process Single Queued Platform Event =================================================== */

/* Does the focused widget, or one around it, have something that Escape takes back? Not beyond the popup that it is in: that
 * is what Escape would close. */
static bool lnv_uiev_focused_wants_escape_(const LnvUi *ui)
{
    LnvNode cur = ui->focused_node;
    uint32_t guard = 0u;
    while (cur.id != 0u && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, cur);
        const LnvUiClassEntry_ *cls = n != NULL ? lnv_uireg_class_by_id_(ui, n->widget_id) : NULL;
        if (cls != NULL && cls->hooks != NULL && cls->hooks->wants_escape != NULL && cls->hooks->wants_escape(ui, n)) return true;
        if (n == NULL || (n->flags & (LNV_UI_NODE_FLAG_POPUP_ROOT | LNV_UI_NODE_FLAG_VIEWPORT_ROOT)) != 0u) break;
        cur = n->parent;
    }
    return false;
}

/* Focus nearest focusable ancestor on pointer press (RFC-0011 §7.3, RFC-0023 §2.7.1).
 * RFC-0028 §2.2/§3.1/§3.2/§5: clicks directly on MenuBar/ToolBar/StatusBar/CommandPalette OR on
 * non-focusable CUSTOM children inside them MUST NOT steal or clear keyboard focus;
 * focusable CUSTOM children (e.g. search TextField) still receive focus normally.
 * Nor does a scrollbar take it (`keep_focus`): a text field keeps it while the form around it is scrolled
 * (RFC-0037 §4). */
void lnv_uiev_focus_pressed_(LnvUi *ui, LnvViewportId viewport, LnvNode hit, bool keep_focus)
{
    LnvNode chk_h = hit;
    uint32_t cguard = 0u;
    while (!keep_focus && chk_h.id != 0u && cguard++ <= LNV_UI_MAX_DEPTH + 1u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, chk_h);
        if (cn == NULL) break;
        if (cn->widget_id == LNV_WIDGET_TOOL_BAR || cn->widget_id == LNV_WIDGET_STATUS_BAR ||
            cn->widget_id == LNV_WIDGET_COMMAND_PALETTE || cn->widget_id == LNV_WIDGET_MENU_BAR) {
            keep_focus = true;
            break;
        }
        if (lnv_uiev_node_is_focusable_(ui, cn)) break;
        if ((cn->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) != 0u) break;
        chk_h = cn->parent;
    }
    if (!keep_focus) {
        LnvNode fh = hit;
        uint32_t guard = 0u;
        bool focused_any = false;
        while (fh.id != 0u && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
            const LnvUiNode_ *fn = lnv_ui_get_node_(ui, fh);
            if (fn == NULL) break;
            if (lnv_uiev_node_is_focusable_(ui, fn)) {
                (void)lnv_node_focus(ui, fh, LNV_FOCUS_POINTER);
                focused_any = true;
                break;
            }
            if ((fn->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) != 0u) break;
            fh = fn->parent;
        }
        if (!focused_any) {
            ui->active_viewport = viewport;
            if (ui->focused_node.id != 0u) {
                (void)lnv_node_focus(ui, lnv_uiev_null_node_(), LNV_FOCUS_POINTER);
            }
        }
    } else {
        ui->active_viewport = viewport;
    }
}

static void lnv_uiev_rest_(LnvUi *ui, LnvUiPointerTrack_ *tr, int64_t now_ns);

static void lnv_uiev_handle_platform_event_(LnvUi *ui, const LnvUiQueuedEvent_ *qe)
{
    LnvViewportId viewport = qe->viewport;
    const LnvEvent *ev = &qe->ev;
    LnvEvent aimed;             /* of a finger that is beside the control that it touches */
    LnvViewportId saved_ev_vp;
    bool saved_has_ev_vp, finger;
    if (viewport != LNV_VIEWPORT_MAIN && !lnv_ui_viewport_exists_(ui, viewport)) {
        return;
    }
    saved_ev_vp = ui->in_event_viewport;
    saved_has_ev_vp = ui->has_in_event_viewport;
    ui->in_event_viewport = viewport;
    ui->has_in_event_viewport = true;

    finger = (ev->type == LNV_EVENT_POINTER_DOWN || ev->type == LNV_EVENT_POINTER_MOVE || ev->type == LNV_EVENT_POINTER_UP ||
              ev->type == LNV_EVENT_POINTER_CANCEL) && ev->u.pointer.pointer_type == LNV_POINTER_TOUCH;
    if (finger && !(isfinite(ev->u.pointer.x) && isfinite(ev->u.pointer.y))) { /* that is nowhere */
        const LnvUiPointerTrack_ *tr = lnv_uiev_find_pointer_(ui, viewport, ev->u.pointer.pointer_id, false);
        aimed = *ev;
        if (tr == NULL || ev->type == LNV_EVENT_POINTER_DOWN || ev->type == LNV_EVENT_POINTER_MOVE) aimed.type = LNV_EVENT_NONE;
        aimed.u.pointer.x = tr != NULL ? tr->last_pos.x - tr->touch.shift.x : 0.0f;
        aimed.u.pointer.y = tr != NULL ? tr->last_pos.y - tr->touch.shift.y : 0.0f;
        ev = &aimed;
    }
    if (finger && (ev->type == LNV_EVENT_POINTER_MOVE || ev->type == LNV_EVENT_POINTER_UP)) {
        /* It had rested long enough before this. */
        LnvUiPointerTrack_ *tr = lnv_uiev_find_pointer_(ui, viewport, ev->u.pointer.pointer_id, false);
        if (tr != NULL) lnv_uiev_rest_(ui, tr, ev->timestamp_ns);
    }

    switch ((ui->tab_switch != NULL && lnv_uitsw_event_(ui, viewport, ev)) ||
            (ui->drag != NULL && ui->drag->hooks->event(ui, viewport, ev)) ||
            (ui->zoom != NULL && ui->zoom->hooks->event(ui, viewport, ev))
                ? LNV_EVENT_NONE : ev->type) {
    case LNV_EVENT_WINDOW_FOCUS_GAINED: {
        bool vp_focused = false;
        bool vp_ime_active = false;
        bool vp_ime_wanted = false;
        LnvNode wanted_node = {0u};
        LnvRect wanted_caret = lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
        if (viewport == LNV_VIEWPORT_MAIN) {
            ui->main_window_focused = true;
        } else {
            LnvUiViewport_ *slot = lnv_ui_viewport_find_(ui, viewport);
            if (slot != NULL) slot->window_focused = true;
        }
        (void)lnv_ui_set_active_viewport(ui, viewport);
        /* Restore OS IME when a window regains focus and its already-focused text control still
         * wants IME (RFC-0026 §2.3, KI-182), without emitting spurious LNV_UI_EVENT_FOCUS_GAINED
         * and without stealing focus when unfocused or focused on a non-text widget. */
        if (viewport == LNV_VIEWPORT_MAIN) {
            vp_focused = ui->main_window_focused;
            vp_ime_active = ui->main_ime_active;
            vp_ime_wanted = ui->main_ime_wanted;
            wanted_node = ui->main_ime_node;
            wanted_caret = ui->main_ime_caret_local;
        } else {
            const LnvUiViewport_ *slot = lnv_ui_viewport_find_const_(ui, viewport);
            if (slot != NULL) {
                vp_focused = slot->window_focused;
                vp_ime_active = slot->ime_active;
                vp_ime_wanted = slot->ime_wanted;
                wanted_node = slot->ime_node;
                wanted_caret = slot->ime_caret_local;
            }
        }
        if (vp_focused && !vp_ime_active && vp_ime_wanted &&
            ui->focused_node.id != 0u && wanted_node.id == ui->focused_node.id &&
            lnv_ui_node_viewport_(ui, ui->focused_node) == viewport) {
            const LnvUiNode_ *fn = lnv_ui_get_node_(ui, ui->focused_node);
            if (fn != NULL && lnv_uiev_node_is_focusable_(ui, fn)) {
                if (viewport == LNV_VIEWPORT_MAIN && ui->main_ime_has_mirror &&
                    ui->host.set_text_input_ex != NULL &&
                    (fn->widget_id == LNV_WIDGET_TEXT_FIELD || fn->widget_id == LNV_WIDGET_TEXT_AREA)) {
                    if (fn->widget_id == LNV_WIDGET_TEXT_FIELD) {
                        ui->kind.text_field->resync_ime(ui, ui->focused_node);
                    } else {
                        ui->kind.text_area->resync_ime(ui, ui->focused_node);
                    }
                } else {
                    lnv_ui_viewport_set_ime_state_(ui, viewport, true, lnv_uiev_seen_caret_(ui, ui->focused_node, viewport, wanted_caret));
                }
            }
        }
        break;
    }
    case LNV_EVENT_WINDOW_MOVED:
        /* Secondary viewport positions are virtual desktop coordinates reported solely by LnvApp
         * via lnv_ui_viewport_set_position_; LNV_EVENT_WINDOW_MOVED carries DIP coordinates and
         * must not overwrite the virtual desktop position (RFC-0023 §2.7 erratum, KI-403). */
        break;
    case LNV_EVENT_WINDOW_CLOSE_REQUESTED:
        if (viewport != LNV_VIEWPORT_MAIN && ui->close_window != NULL) ui->close_window(ui, viewport);
        break;
    case LNV_EVENT_WINDOW_FOCUS_LOST: {
        uint32_t i;
        bool vp_ime_active = false;
        lnv_uiev_pointer_left_(ui, viewport);
        if (ui->kind.menu_bar != NULL) ui->kind.menu_bar->window_blurred(ui, viewport);   /* first: the focus may go back to a text control */
        ui->ime_session_gen++;
        ui->focus_edit_version++;
        if (viewport == LNV_VIEWPORT_MAIN) {
            ui->main_window_focused = false;
        } else {
            LnvUiViewport_ *slot = lnv_ui_viewport_find_(ui, viewport);
            if (slot != NULL) slot->window_focused = false;
        }
        ui->ime_composing = false;
        ui->ime_composing_gen = 0u;
        ui->ime_composing_node.id = 0u;
        ui->suppress_text_active = false;
        ui->suppress_repeat_key_active = false;
        lnv_ui_keymap_cancel_pending_(ui, LNV_KEY_CHORD_CANCEL_FOCUS);
        lnv_uitouch_cancel_(ui, viewport, ev->timestamp_ns);
        for (i = 0u; i < LNV_UI_MAX_ACTIVE_POINTERS; ++i) {
            if (ui->pointers[i].active && ui->pointers[i].viewport == viewport) {
                LnvNode cap = ui->pointers[i].capture_node;
                bool was_drag = ui->pointers[i].dragging;
                bool told = ui->pointers[i].touch.mode == LNV_UITOUCH_TOLD_;
                LnvDragEventArgs da;
                da.start = ui->pointers[i].down_pos;
                da.current = ui->pointers[i].last_pos;
                da.delta = lnv_vec2(da.current.x - da.start.x, da.current.y - da.start.y);
                da.pointer_type = ui->pointers[i].pointer_type;
                da.pointer_id = ui->pointers[i].pointer_id;
                lnv_uiev_clear_pointer_(ui, &ui->pointers[i]);
                if (cap.id != 0u) {
                    if (told) {
                        (void)lnv_uiev_dispatch_internal_(ui, cap, LNV_UI_EVENT_POINTER_CANCEL, LNV_ROUTING_TUNNEL_BUBBLE,
                                                          ev->timestamp_ns, true, da.current, ev, NULL);
                    }
                    if (was_drag) {
                        (void)lnv_uiev_dispatch_internal_(ui, cap, LNV_UI_EVENT_DRAG_END, LNV_ROUTING_BUBBLE,
                                                          ev->timestamp_ns, true, da.current, ev, &da);
                    }
                }
            }
        }
        if (ui->hovered_node.id != 0u && lnv_ui_node_viewport_(ui, ui->hovered_node) == viewport) {
            lnv_uiev_update_hover_(ui, lnv_uiev_null_node_(), ev->timestamp_ns, lnv_vec2(0.0f, 0.0f), ev);
        }
        lnv_uipop_close_light_dismiss_for_viewport_(ui, viewport);
        /* Clear any uncommitted IME preedit on the focused node in this viewport while keeping
         * logical focus and ime_wanted so regaining window focus restores IME cleanly (KI-182). */
        if (ui->focused_node.id != 0u && lnv_ui_node_viewport_(ui, ui->focused_node) == viewport) {
            LnvEvent clear_pre;
            memset(&clear_pre, 0, sizeof(clear_pre));
            clear_pre.type = LNV_EVENT_TEXT_EDITING;
            clear_pre.window_id = ev->window_id;
            clear_pre.timestamp_ns = ev->timestamp_ns;
            clear_pre.u.editing.text = "";
            clear_pre.u.editing.cursor = 0;
            clear_pre.u.editing.selection_length = 0;
            (void)lnv_uiev_dispatch_internal_(ui, ui->focused_node, LNV_UI_EVENT_TEXT_EDITING,
                                              LNV_ROUTING_TUNNEL_BUBBLE, ev->timestamp_ns, false,
                                              lnv_vec2(0.0f, 0.0f), &clear_pre, NULL);
        }
        if (viewport == LNV_VIEWPORT_MAIN) {
            vp_ime_active = ui->main_ime_active;
        } else {
            const LnvUiViewport_ *slot = lnv_ui_viewport_find_const_(ui, viewport);
            vp_ime_active = (slot != NULL && slot->ime_active);
        }
        if (vp_ime_active) {
            lnv_ui_viewport_set_ime_state_(ui, viewport, false, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
        }
        break;
    }
    case LNV_EVENT_WINDOW_POINTER_LEAVE:
        lnv_uiev_pointer_left_(ui, viewport);
        ui->tooltip_suppressed_node.id = 0u;
        ui->tooltip_suppressed_sub = 0u;
        if (ui->hovered_node.id != 0u && lnv_ui_node_viewport_(ui, ui->hovered_node) == viewport) {
            lnv_uiev_update_hover_(ui, lnv_uiev_null_node_(), ev->timestamp_ns, lnv_vec2(0.0f, 0.0f), ev);
        }
        break;

    case LNV_EVENT_POINTER_MOVE: {
        LnvVec2 pt = lnv_vec2(ev->u.pointer.x, ev->u.pointer.y);
        LnvUiPointerTrack_ *tr = lnv_uiev_find_pointer_(ui, viewport, ev->u.pointer.pointer_id, false);
        LnvNode target = {0u};
        lnv_uiev_pointer_at_(ui, viewport, &ev->u.pointer);
        if (finger && tr != NULL) {
            aimed = *ev;
            aimed.u.pointer.x = pt.x += tr->touch.shift.x;
            aimed.u.pointer.y = pt.y += tr->touch.shift.y;
            ev = &aimed;
            if (lnv_uitouch_move_(ui, tr, ev)) break;
        }
        if (tr != NULL && tr->capture_node.id != 0u) {
            target = tr->capture_node;
            tr->last_pos = pt;
            tr->has_last_pos = true;
            if (tr->pressed) {
                uint32_t taken = ui->drag != NULL ? ui->drag->taken : 0u;
                float dx = pt.x - tr->down_pos.x;
                float dy = pt.y - tr->down_pos.y;
                float dist = sqrtf(dx * dx + dy * dy);
                float thresh = lnv_uiev_drag_threshold_(ui, tr->pointer_type);
                if (!tr->dragging && dist > thresh) {
                    LnvDragEventArgs da;
                    uint32_t zoom = 0u;
                    if (ui->drag != NULL && tr->pointer_type != LNV_POINTER_TOUCH) { /* a finger rests first (RFC-0040 §8.1) */
                        if (ui->drag->hooks->prepare(ui, tr, ev->timestamp_ns)) break;
                        target = tr->capture_node;
                    }
                    tr->dragging = true;
                    tr->long_press_deadline_ns = INT64_MAX;
                    da.start = tr->down_pos;
                    da.current = pt;
                    da.delta = lnv_vec2(dx, dy);
                    da.pointer_type = tr->pointer_type;
                    da.pointer_id = tr->pointer_id;
                    if (ui->zoom != NULL) zoom = ui->zoom->hooks->drag(ui, tr, ev, &da);
                    if (zoom == 2u) break;
                    if (zoom == 0u) {
                        (void)lnv_uiev_dispatch_internal_(ui, target, LNV_UI_EVENT_DRAG_START, LNV_ROUTING_BUBBLE,
                                                          ev->timestamp_ns, true, pt, ev, &da);
                    }
                } else if (tr->dragging) {
                    LnvDragEventArgs da;
                    da.start = tr->down_pos;
                    da.current = pt;
                    da.delta = lnv_vec2(dx, dy);
                    da.pointer_type = tr->pointer_type;
                    da.pointer_id = tr->pointer_id;
                    (void)lnv_uiev_dispatch_internal_(ui, target, LNV_UI_EVENT_DRAG_MOVE, LNV_ROUTING_BUBBLE,
                                                      ev->timestamp_ns, true, pt, ev, &da);
                }
                /* A handler has started a drag with this pointer; it may have ended again. */
                if (ui->drag != NULL && ui->drag->taken != taken && !tr->pressed) break;
            }
        } else {
            target = lnv_uiev_hit_test_viewport_(ui, viewport, pt);
            lnv_uiev_update_hover_(ui, target, ev->timestamp_ns, pt, ev);
        }
        if (target.id != 0u) {
            (void)lnv_uiev_dispatch_internal_(ui, target, LNV_UI_EVENT_POINTER_MOVE, LNV_ROUTING_TUNNEL_BUBBLE,
                                              ev->timestamp_ns, true, pt, ev, NULL);
        }
        break;
    }

    case LNV_EVENT_POINTER_DOWN: {
        ui->last_input_was_keyboard = false;
        if (lnv_uisb_holds_(ui, ev->u.pointer.pointer_id)) {
            if (ev->u.pointer.button != LNV_BUTTON_LEFT) break; /* another button, while a scroll bar is dragged */
            lnv_uisb_end_drag_(ui); /* the button was let go where nobody told us */
        }
        do {
            LnvVec2 pt = lnv_vec2(ev->u.pointer.x, ev->u.pointer.y);
            LnvNode hit, held = {0u};
            uint32_t waits = LNV_UITOUCH_TOLD_;
            lnv_uiev_pointer_at_(ui, viewport, &ev->u.pointer);
            ui->popup_dismiss_anchor.id = 0u;
            lnv_uiev_hide_tooltip_(ui);
            if (lnv_uipop_on_pointer_down_(ui, viewport, pt)) {
                break;
            }
            hit = lnv_uiev_hit_test_viewport_(ui, viewport, pt);
            if (ui->zoom != NULL && !finger && ui->zoom->hooks->press(ui, viewport, hit, ev)) break;
            if (finger) {
                waits = lnv_uitouch_land_(ui, viewport, ev->u.pointer.pointer_id, &hit, &pt, &held);
                aimed = *ev;
                aimed.u.pointer.x = pt.x;
                aimed.u.pointer.y = pt.y;
                ev = &aimed;
                if (waits != LNV_UITOUCH_TOLD_ &&
                    lnv_uiev_find_pointer_(ui, viewport, ev->u.pointer.pointer_id, true) == NULL) {
                    waits = LNV_UITOUCH_TOLD_; /* more fingers than we can keep in mind */
                    if (held.id != 0u) lnv_uiscroll_let_go_(ui, held, lnv_vec2(0.0f, 0.0f));
                    held.id = 0u;
                }
            }
            {
                uint64_t sup_sub = 0u;
                const char *sup_txt = NULL;
                LnvRect sup_r;
                bool sup_has = false;
                LnvNode sup_tt;
                memset(&sup_r, 0, sizeof(sup_r));
                sup_tt = lnv_uiev_find_tooltip_target_(ui, hit, pt, &sup_sub, &sup_txt, &sup_r, &sup_has);
                ui->tooltip_suppressed_node = sup_tt;
                ui->tooltip_suppressed_sub = sup_sub;
            }
            if (waits != LNV_UITOUCH_SPENT_ && held.id == 0u) lnv_uiev_update_hover_(ui, hit, ev->timestamp_ns, pt, ev);
            if (hit.id != 0u) {
                LnvUiPointerTrack_ *tr;
                bool on_bar;
                if (!lnv_ui_viewport_exists_(ui, viewport) ||
                    lnv_ui_get_node_(ui, hit) == NULL ||
                    lnv_ui_node_viewport_(ui, hit) != viewport) {
                    break;
                }
                on_bar = lnv_uisb_hit_(ui, lnv_ui_get_node_(ui, hit),
                                       lnv_uiev_vp_to_local_(ui, lnv_ui_get_node_(ui, hit), pt));
                if (waits == LNV_UITOUCH_TOLD_) lnv_uiev_focus_pressed_(ui, viewport, hit, on_bar);
                if (!lnv_ui_viewport_exists_(ui, viewport) ||
                    lnv_ui_get_node_(ui, hit) == NULL ||
                    lnv_ui_node_viewport_(ui, hit) != viewport) {
                    break;
                }
                tr = lnv_uiev_find_pointer_(ui, viewport, ev->u.pointer.pointer_id, true);
                if (tr != NULL) {
                    if (tr->pressed && tr->pressed_node.id != 0u) {
                        LnvNode prev_p = tr->pressed_node;
                        tr->pressed = false;
                        tr->pressed_node.id = 0u;
                        lnv_uiev_clear_pressed_from_(ui, prev_p);
                    }
                    tr->pressed = true;
                    tr->dragging = false;
                    tr->long_pressed = false;
                    tr->held = false;
                    tr->long_handled = false;
                    tr->pointer_type = ev->u.pointer.pointer_type;
                    tr->button = ev->u.pointer.button;
                    tr->clicks = ev->u.pointer.clicks > 0u ? ev->u.pointer.clicks : 1u;
                    tr->mods = ev->u.pointer.mods;
                    tr->capture_node = hit;
                    tr->pressed_node = hit;
                    tr->down_pos = pt;
                    tr->last_pos = pt;
                    tr->has_last_pos = true;
                    tr->down_time_ns = ev->timestamp_ns;
                    if (ev->u.pointer.pointer_type != LNV_POINTER_MOUSE) {
                        int64_t base_t = ev->timestamp_ns > 0 ? ev->timestamp_ns : (ui->has_frame ? ui->frame.time_ns : 0);
                        tr->long_press_deadline_ns = lnv_ui_deadline_add_(base_t, LNV_UI_LONG_PRESS_NS);
                    } else {
                        tr->long_press_deadline_ns = INT64_MAX;
                    }
                    if (finger) {
                        lnv_uitouch_begin_(ui, tr, waits, hit, held,
                                           lnv_vec2(pt.x - qe->ev.u.pointer.x, pt.y - qe->ev.u.pointer.y), on_bar);
                        tr->touch.pressure = ev->u.pointer.pressure;
                        if (waits == LNV_UITOUCH_SPENT_ || held.id != 0u) break; /* it stops the content, or does nothing */
                    }
                    if (ui->drag != NULL) ui->drag->hooks->pressed(ui, tr);
                }
                /* Apply LNV_STATE_PRESSED to hit node and its entire ancestor chain (RFC-0011 §7.2). */
                lnv_uiev_set_chain_state_(ui, hit, LNV_STATE_PRESSED, true);
                if (waits != LNV_UITOUCH_TOLD_) break; /* lnv_uitouch_tell_ goes on from here */
                (void)lnv_uiev_dispatch_internal_(ui, hit, LNV_UI_EVENT_POINTER_DOWN, LNV_ROUTING_TUNNEL_BUBBLE,
                                                  ev->timestamp_ns, true, pt, ev, NULL);
                if (on_bar) { /* neither a click nor a drag of the widget, whichever button it is */
                    tr = lnv_uiev_find_pointer_(ui, viewport, ev->u.pointer.pointer_id, false);
                    if (tr != NULL) {
                        tr->pressed = false;
                        tr->pressed_node.id = 0u;
                        tr->long_press_deadline_ns = INT64_MAX;
                    }
                    lnv_uiev_clear_pressed_from_(ui, hit);
                }
            }
        } while (0);
        /* Single exit point: popup_dismiss_anchor is valid only during this POINTER_DOWN (KI-1118). */
        ui->popup_dismiss_anchor.id = 0u;
        break;
    }

    case LNV_EVENT_POINTER_UP: {
        LnvVec2 pt;
        uint64_t pointer_id = ev->u.pointer.pointer_id;
        LnvUiPointerTrack_ *tr = lnv_uiev_find_pointer_(ui, viewport, pointer_id, false);
        LnvNode target;
        bool was_pressed, was_drag, was_long, told;
        LnvSwipeEventArgs swipe;
        LnvDragEventArgs da;
        LnvClickEventArgs ca;
        if (lnv_uisb_holds_(ui, pointer_id) && ev->u.pointer.button != LNV_BUTTON_LEFT &&
            ev->u.pointer.button != LNV_BUTTON_NONE) {
            break;
        }
        swipe.direction = LNV_SWIPE_NONE;
        if (finger) {
            aimed = *ev;
            if (tr != NULL) {
                aimed.u.pointer.x += tr->touch.shift.x;
                aimed.u.pointer.y += tr->touch.shift.y;
            }
            ev = &aimed;
            if (lnv_uitouch_up_(ui, viewport, &aimed, &swipe)) break;
            tr = lnv_uiev_find_pointer_(ui, viewport, pointer_id, false);
        }
        pt = lnv_vec2(ev->u.pointer.x, ev->u.pointer.y);
        target = (tr != NULL && tr->capture_node.id != 0u) ? tr->capture_node : lnv_uiev_null_node_();
        was_pressed = tr != NULL && tr->pressed;
        was_drag = tr != NULL && tr->dragging;
        was_long = tr != NULL && tr->long_pressed;
        told = tr == NULL || tr->touch.mode == LNV_UITOUCH_TOLD_;
        memset(&da, 0, sizeof(da));
        memset(&ca, 0, sizeof(ca));
        if (tr != NULL) {
            da.start = tr->down_pos;
            da.current = pt;
            da.delta = lnv_vec2(pt.x - tr->down_pos.x, pt.y - tr->down_pos.y);
            da.pointer_type = tr->pointer_type;
            da.pointer_id = tr->pointer_id;
            ca.button = ev->u.pointer.button != LNV_BUTTON_NONE ? ev->u.pointer.button : tr->button;
            ca.clicks = ev->u.pointer.clicks > 0u ? ev->u.pointer.clicks : tr->clicks;
            ca.mods = ev->u.pointer.mods;
            /* Mark pointer released before hit-test / POINTER_UP so lnv_ui_start_drag fails (KI-2132). */
            lnv_uiev_clear_pointer_(ui, tr);
        } else {
            ca.button = ev->u.pointer.button;
            ca.clicks = ev->u.pointer.clicks > 0u ? ev->u.pointer.clicks : 1u;
            ca.mods = ev->u.pointer.mods;
        }
        if (target.id == 0u) target = lnv_uiev_hit_test_viewport_(ui, viewport, pt);

        if (target.id != 0u && told) {
            (void)lnv_uiev_dispatch_internal_(ui, target, LNV_UI_EVENT_POINTER_UP, LNV_ROUTING_TUNNEL_BUBBLE,
                                              ev->timestamp_ns, true, pt, ev, NULL);
        }

        if (target.id != 0u && lnv_ui_get_node_(ui, target) != NULL) {
            if (was_drag) {
                (void)lnv_uiev_dispatch_internal_(ui, target, LNV_UI_EVENT_DRAG_END, LNV_ROUTING_BUBBLE,
                                                  ev->timestamp_ns, true, pt, ev, &da);
                if (swipe.direction != LNV_SWIPE_NONE) {
                    (void)lnv_uiev_dispatch_internal_(ui, target, LNV_UI_EVENT_SWIPE, LNV_ROUTING_TUNNEL_BUBBLE,
                                                      ev->timestamp_ns, true, pt, ev, &swipe);
                }
            } else if (was_pressed && !was_long) {
                LnvNode up_hit = lnv_uiev_hit_test_viewport_(ui, viewport, pt);
                /* A finger that has stayed where it was means the control, also if that has moved: the soft keyboard goes away
                 * when a button takes the focus. */
                if (finger && sqrtf(da.delta.x * da.delta.x + da.delta.y * da.delta.y) <= lnv_uiev_drag_threshold_(ui, da.pointer_type) &&
                    lnv_uiev_node_is_interactable_(ui, lnv_ui_get_node_(ui, target))) {
                    up_hit = target;
                }
                if (up_hit.id != 0u && lnv_uiev_is_ancestor_(ui, target, up_hit)) {
                    (void)lnv_uiev_dispatch_internal_(ui, target, LNV_UI_EVENT_CLICK, LNV_ROUTING_BUBBLE,
                                                      ev->timestamp_ns, true, pt, ev, &ca);
                    if (ca.clicks >= 2u && lnv_ui_get_node_(ui, target) != NULL) {
                        (void)lnv_uiev_dispatch_internal_(ui, target, LNV_UI_EVENT_DOUBLE_CLICK, LNV_ROUTING_BUBBLE,
                                                          ev->timestamp_ns, true, pt, ev, &ca);
                    }
                }
            }
        }
        if (lnv_ui_viewport_exists_(ui, viewport)) { /* a finger that is lifted is over nothing */
            lnv_uiev_update_hover_(ui, finger ? lnv_uiev_null_node_() : lnv_uiev_hit_test_viewport_(ui, viewport, pt), ev->timestamp_ns,
                                   pt, ev);
        }
        break;
    }

    case LNV_EVENT_POINTER_CANCEL: {
        LnvVec2 pt = lnv_vec2(ev->u.pointer.x, ev->u.pointer.y);
        LnvUiPointerTrack_ *tr = lnv_uiev_find_pointer_(ui, viewport, ev->u.pointer.pointer_id, false);
        LnvNode target;
        bool was_drag, told = true;
        LnvDragEventArgs da;
        if (finger && tr != NULL && lnv_uitouch_in_pair_(ui, tr)) {
            lnv_uitouch_end_pair_(ui, LNV_GESTURE_CANCEL, ev->timestamp_ns);
            tr = lnv_uiev_find_pointer_(ui, viewport, ev->u.pointer.pointer_id, false);
        }
        target = (tr != NULL && tr->capture_node.id != 0u) ? tr->capture_node : lnv_uiev_null_node_();
        was_drag = tr != NULL && tr->dragging;
        memset(&da, 0, sizeof(da));
        if (tr != NULL) {
            told = tr->touch.mode == LNV_UITOUCH_TOLD_;
            if (finger) {
                aimed = *ev;
                aimed.u.pointer.x = pt.x += tr->touch.shift.x;
                aimed.u.pointer.y = pt.y += tr->touch.shift.y;
                ev = &aimed;
            }
            da.start = tr->down_pos;
            da.current = pt;
            da.delta = lnv_vec2(pt.x - tr->down_pos.x, pt.y - tr->down_pos.y);
            da.pointer_type = tr->pointer_type;
            da.pointer_id = tr->pointer_id;
            lnv_uiev_clear_pointer_(ui, tr);
        }
        if (target.id != 0u) {
            if (told) {
                (void)lnv_uiev_dispatch_internal_(ui, target, LNV_UI_EVENT_POINTER_CANCEL, LNV_ROUTING_TUNNEL_BUBBLE,
                                                  ev->timestamp_ns, true, pt, ev, NULL);
            }
            if (was_drag && lnv_ui_get_node_(ui, target) != NULL) {
                (void)lnv_uiev_dispatch_internal_(ui, target, LNV_UI_EVENT_DRAG_END, LNV_ROUTING_BUBBLE,
                                                  ev->timestamp_ns, true, pt, ev, &da);
            }
        }
        if (finger) lnv_uiev_update_hover_(ui, lnv_uiev_null_node_(), ev->timestamp_ns, pt, ev);
        break;
    }

    case LNV_EVENT_GESTURE_PINCH:
    case LNV_EVENT_GESTURE_ROTATE:
    case LNV_EVENT_GESTURE_SWIPE: lnv_uitouch_gesture_(ui, viewport, ev); break;

    case LNV_EVENT_POINTER_WHEEL: {
        LnvVec2 pt = lnv_vec2(ev->u.pointer.x, ev->u.pointer.y);
        LnvNode hit = lnv_uiev_hit_test_viewport_(ui, viewport, pt);
        if (hit.id != 0u) {
            bool handled = lnv_uiev_dispatch_internal_(ui, hit, LNV_UI_EVENT_POINTER_WHEEL, LNV_ROUTING_TUNNEL_BUBBLE,
                                                       ev->timestamp_ns, true, pt, ev, NULL);
            if (!handled) {
                (void)lnv_uiev_try_wheel_scroll_(ui, hit, lnv_uiev_null_node_(), ev);
            }
        }
        break;
    }

    case LNV_EVENT_KEY_DOWN: {
        LnvNode target = ui->focused_node.id != 0u ? ui->focused_node : lnv_ui_viewport_root_(ui, ui->active_viewport);
        bool handled;
        ui->last_input_was_keyboard = true;
        /* Blocker #1: swallow held auto-repeats of a consumed chord second stroke (or Escape
         * cancelling a pending chord) BEFORE popups or widgets can act on them. */
        if (ev->u.key.repeat && ui->suppress_repeat_key_active &&
            ev->u.key.key == ui->suppress_repeat_key) {
            ui->suppress_text_active = true;
            ui->suppress_text_key = ev->u.key.key;
            ui->suppress_text_time_ns = ev->timestamp_ns;
            break;
        }
        if (!lnv_ui_keymap_is_pure_modifier_(ev->u.key.key, ev->u.key.scancode) &&
            (!ev->u.key.repeat || ev->u.key.key != ui->suppress_repeat_key)) {
            ui->suppress_text_active = false;
            ui->suppress_repeat_key_active = false;
        }
        /* NB#1: cancel an expired pending chord using event timestamp BEFORE widget dispatch
         * so a delayed next key (e.g. Ctrl+A after a stall) routes normally to focused widgets. */
        if (ui->chord_pending && ev->timestamp_ns > 0 && ui->chord_deadline_ns <= ev->timestamp_ns) {
            lnv_ui_keymap_cancel_pending_(ui, LNV_KEY_CHORD_CANCEL_TIMEOUT);
            /* Re-fetch target in case a CANCELLED listener moved focus to another widget. */
            target = ui->focused_node.id != 0u ? ui->focused_node : lnv_ui_viewport_root_(ui, ui->active_viewport);
        }
        lnv_uiev_hide_tooltip_(ui);
        /* While awaiting a second chord stroke, intercept before widgets/popups (RFC-0028 §4.1). */
        if (ui->chord_pending) {
            if (lnv_ui_keymap_on_key_down_(ui, ev, ui->cur_altgr_produces_text)) {
                if (ui->kind.menu_bar != NULL) ui->kind.menu_bar->key_consumed(ui, ev->u.key.mods);
                break;
            }
            target = ui->focused_node.id != 0u ? ui->focused_node : lnv_ui_viewport_root_(ui, ui->active_viewport);
        }
        if (ev->u.key.key == LNV_KEY_ESCAPE && !lnv_uiev_focused_wants_escape_(ui) &&
            lnv_uipop_on_escape_(ui, ui->active_viewport)) {
            break;
        }
        handled = lnv_uiev_dispatch_internal_(ui, target, LNV_UI_EVENT_KEY_DOWN, LNV_ROUTING_TUNNEL_BUBBLE,
                                              ev->timestamp_ns, false, lnv_vec2(0.0f, 0.0f), ev, NULL);
        if (!handled) {
            /* Default Tab/Shift+Tab runs AFTER bubble and BEFORE command matching (RFC-0011 §7.3). */
            if (ev->u.key.key == LNV_KEY_TAB &&
                (ev->u.key.mods & (LNV_MOD_CTRL | LNV_MOD_ALT | LNV_MOD_SUPER)) == 0u) {
                (void)lnv_ui_move_focus(ui, (ev->u.key.mods & LNV_MOD_SHIFT) ? LNV_FOCUS_PREV : LNV_FOCUS_NEXT);
            } else {
                (void)lnv_ui_keymap_on_key_down_(ui, ev, ui->cur_altgr_produces_text);
            }
        }
        break;
    }

    case LNV_EVENT_KEY_UP: {
        LnvNode target = ui->focused_node.id != 0u ? ui->focused_node : lnv_ui_viewport_root_(ui, ui->active_viewport);
        lnv_ui_keymap_on_key_up_(ui, ev->u.key.key);
        (void)lnv_uiev_dispatch_internal_(ui, target, LNV_UI_EVENT_KEY_UP, LNV_ROUTING_TUNNEL_BUBBLE, ev->timestamp_ns,
                                          false, lnv_vec2(0.0f, 0.0f), ev, NULL);
        break;
    }

    case LNV_EVENT_TEXT_INPUT:
    case LNV_EVENT_TEXT_EDITING:
    case LNV_EVENT_TEXT_REPLACE: {
        bool vp_focused = false;
        bool vp_ime_active = false;
        LnvNode target = {0u};
        if (viewport == LNV_VIEWPORT_MAIN) {
            vp_focused = ui->main_window_focused;
            vp_ime_active = ui->main_ime_active;
        } else {
            const LnvUiViewport_ *slot = lnv_ui_viewport_find_const_(ui, viewport);
            if (slot != NULL) {
                vp_focused = slot->window_focused;
                vp_ime_active = slot->ime_active;
            }
        }
        if (qe->native_text_session) {
            /* Native App/Platform->UI boundary (RFC-0026 §2.3, RFC-0025 §5.2, KI-182): drop stale
             * queued text whenever the IME session generation, focused node, or source viewport
             * active/IME state changed between enqueue and update. */
            if (qe->ime_session_gen != ui->ime_session_gen ||
                !vp_focused || !vp_ime_active ||
                ui->focused_node.id == 0u ||
                ui->focused_node.id != qe->expected_focus.id ||
                lnv_ui_node_viewport_(ui, ui->focused_node) != viewport) {
                break;
            }
            target = ui->focused_node;
        } else {
            if (!vp_focused) {
                break;
            }
            if (qe->queued_vp_had_focus && qe->ime_session_gen != ui->ime_session_gen &&
                (ui->focused_node.id == 0u || lnv_ui_node_viewport_(ui, ui->focused_node) != viewport)) {
                break;
            }
            if (viewport != LNV_VIEWPORT_MAIN && viewport != ui->active_viewport &&
                (ui->focused_node.id == 0u || lnv_ui_node_viewport_(ui, ui->focused_node) != viewport)) {
                break;
            }
            target = ui->focused_node.id != 0u ? ui->focused_node : lnv_ui_viewport_root_(ui, ui->active_viewport);
        }
        if (ev->type == LNV_EVENT_TEXT_REPLACE) {
            const LnvUiNode_ *tn = lnv_ui_get_node_(ui, target);
            if (tn != NULL && tn->widget_id == LNV_WIDGET_TEXT_FIELD) {
                ui->kind.text_field->replace(ui, target, ev);
            } else if (tn != NULL && tn->widget_id == LNV_WIDGET_TEXT_AREA) {
                ui->kind.text_area->replace(ui, target, ev);
            }
            break;
        }
        /* Defense-in-depth (RFC-0025 §5.2): drop legacy TEXT_INPUT / TEXT_EDITING while the
         * focused widget owns an active mirror session opened via set_text_input_ex. */
        if (viewport == LNV_VIEWPORT_MAIN && ui->main_ime_active && ui->main_ime_has_mirror &&
            target.id == ui->main_ime_node.id) {
            break;
        }
        if (ev->type == LNV_EVENT_TEXT_EDITING) {
            if (ev->u.editing.text != NULL && ev->u.editing.text[0] != '\0') {
                ui->ime_composing = true;
                ui->ime_composing_gen = ui->ime_session_gen;
                ui->ime_composing_node = target;
                lnv_ui_keymap_cancel_pending_(ui, LNV_KEY_CHORD_CANCEL_IME);
            } else {
                ui->ime_composing = false;
                ui->ime_composing_gen = 0u;
                ui->ime_composing_node.id = 0u;
            }
        } else if (ev->type == LNV_EVENT_TEXT_INPUT && ui->suppress_text_active) {
            bool within_window = true;
            if (ev->timestamp_ns > 0 && ui->suppress_text_time_ns > 0 &&
                ev->timestamp_ns - ui->suppress_text_time_ns > 50 * LNV_NS_PER_MS) {
                within_window = false;
            }
            ui->suppress_text_active = false;
            if (within_window) {
                break;
            }
        }
        {
            LnvUiEventType ui_ev_type = (ev->type == LNV_EVENT_TEXT_INPUT)
                                            ? LNV_UI_EVENT_TEXT_INPUT
                                            : LNV_UI_EVENT_TEXT_EDITING;
            (void)lnv_uiev_dispatch_internal_(ui, target, ui_ev_type, LNV_ROUTING_TUNNEL_BUBBLE,
                                              ev->timestamp_ns, false, lnv_vec2(0.0f, 0.0f), ev, NULL);
        }
        break;
    }

    case LNV_EVENT_APP_MENU_ACTIVATED:
        if (qe->menu_command.id != 0u) lnv_w_menu_bar_edit_role_(ui, ev->u.app_menu.role, qe->menu_command);
        break;

    default:
        break;
    }
    ui->in_event_viewport = saved_ev_vp;
    ui->has_in_event_viewport = saved_has_ev_vp;
}

/* ==== Subsystem Lifecycle & Frame Hooks ====================================================== */

LnvResult lnv_uiev_init_(LnvUi *ui)
{
    LnvResult r;
    uint32_t i;
    r = lnv_handle_table_init(&ui->subs, ui->alloc, sizeof(LnvUiSubEntry_), LNV_ALIGNOF(LnvUiSubEntry_),
                              LNV_HANDLE_TAG_UI_SUBSCRIPTION, 65536u);
    if (r != LNV_OK) return r;
    r = lnv_handle_table_init(&ui->commands, ui->alloc, sizeof(LnvUiCmdEntry_), LNV_ALIGNOF(LnvUiCmdEntry_),
                              LNV_HANDLE_TAG_UI_COMMAND, 16384u);
    if (r != LNV_OK) {
        lnv_handle_table_destroy(&ui->subs);
        return r;
    }
    lnv_vec_init(&ui->ev_queue, ui->alloc, sizeof(LnvUiQueuedEvent_), LNV_ALIGNOF(LnvUiQueuedEvent_));
    lnv_vec_init(&ui->ev_drain, ui->alloc, sizeof(LnvUiQueuedEvent_), LNV_ALIGNOF(LnvUiQueuedEvent_));
    lnv_vec_init(&ui->ev_critical, ui->alloc, sizeof(LnvUiQueuedEvent_), LNV_ALIGNOF(LnvUiQueuedEvent_));
    lnv_vec_init(&ui->ev_str_buf, ui->alloc, sizeof(char), 1u);
    lnv_vec_init(&ui->ev_str_drain, ui->alloc, sizeof(char), 1u);
    lnv_vec_init(&ui->ev_dispatch_scratch, ui->alloc, sizeof(LnvSubscription), LNV_ALIGNOF(LnvSubscription));
    lnv_vec_init(&ui->ev_zorder_scratch, ui->alloc, sizeof(LnvUiZChild_), LNV_ALIGNOF(LnvUiZChild_));
    lnv_vec_init(&ui->ev_focus_scratch, ui->alloc, sizeof(LnvUiFocusCand_), LNV_ALIGNOF(LnvUiFocusCand_));
    lnv_vec_init(&ui->ev_prop_changes, ui->alloc, sizeof(LnvUiPropChange_), LNV_ALIGNOF(LnvUiPropChange_));
    lnv_vec_init(&ui->ev_prop_drain, ui->alloc, sizeof(LnvUiPropChange_), LNV_ALIGNOF(LnvUiPropChange_));
    lnv_vec_init(&ui->timers, ui->alloc, sizeof(LnvUiTimerEntry_), LNV_ALIGNOF(LnvUiTimerEntry_));
    lnv_vec_init(&ui->cmd_listeners, ui->alloc, sizeof(LnvUiCmdListenerEntry_),
                 LNV_ALIGNOF(LnvUiCmdListenerEntry_));
    lnv_vec_init(&ui->internal_cmd_listeners, ui->alloc, sizeof(LnvUiCmdListenerEntry_),
                 LNV_ALIGNOF(LnvUiCmdListenerEntry_));
    ui->next_cmd_listener_id = 1u;
    ui->next_internal_cmd_listener_id = 1u;
    ui->next_cmd_reg_seq = 1u;
    ui->cmd_version = 1u;
    ui->cmd_listener_dispatch_depth = 0u;
    ui->internal_cmd_listener_dispatch_depth = 0u;
    lnv_ui_icons_init_(ui);
    r = lnv_ui_keymap_init_(ui);
    if (r != LNV_OK) {
        lnv_vec_destroy(&ui->internal_cmd_listeners);
        lnv_vec_destroy(&ui->cmd_listeners);
        lnv_vec_destroy(&ui->ev_queue);
        lnv_vec_destroy(&ui->ev_drain);
        lnv_vec_destroy(&ui->ev_critical);
        lnv_vec_destroy(&ui->ev_str_buf);
        lnv_vec_destroy(&ui->ev_str_drain);
        lnv_vec_destroy(&ui->ev_dispatch_scratch);
        lnv_vec_destroy(&ui->ev_zorder_scratch);
        lnv_vec_destroy(&ui->ev_focus_scratch);
        lnv_vec_destroy(&ui->ev_prop_changes);
        lnv_vec_destroy(&ui->ev_prop_drain);
        lnv_vec_destroy(&ui->timers);
        lnv_handle_table_destroy(&ui->commands);
        lnv_handle_table_destroy(&ui->subs);
        return r;
    }
    (void)lnv_vec_reserve(&ui->ev_dispatch_scratch, 64u);
    ui->ev_dispatch_error = LNV_OK;
    for (i = 0u; i < LNV_UI_MAX_ACTIVE_POINTERS; ++i) {
        ui->pointers[i].long_press_deadline_ns = INT64_MAX;
    }
    ui->tooltip_deadline_ns = INT64_MAX;
    return LNV_OK;
}

void lnv_uiev_destroy_(LnvUi *ui)
{
    uint32_t cursor = 0u;
    uint64_t raw = 0u;
    void *payload = NULL;
    while (lnv_handle_table_next(&ui->commands, &cursor, &raw, &payload)) {
        LnvUiCmdEntry_ *ce = (LnvUiCmdEntry_ *)payload;
        lnv_uiev_free_cmd_strings_(ui, ce);
    }
    lnv_ui_keymap_destroy_(ui);
    lnv_ui_icons_destroy_(ui);
    lnv_vec_destroy(&ui->internal_cmd_listeners);
    lnv_vec_destroy(&ui->cmd_listeners);
    lnv_handle_table_destroy(&ui->commands);
    if (ui->cmd_name_buckets != NULL) {
        lnv_free(ui->alloc, ui->cmd_name_buckets, (size_t)ui->cmd_name_bucket_cap * sizeof(uint64_t),
                 LNV_ALIGNOF(uint64_t));
        ui->cmd_name_buckets = NULL;
        ui->cmd_name_bucket_cap = 0u;
    }
    ui->cmd_live_count = 0u;
    lnv_handle_table_destroy(&ui->subs);
    lnv_vec_destroy(&ui->ev_queue);
    lnv_vec_destroy(&ui->ev_drain);
    lnv_vec_destroy(&ui->ev_critical);
    lnv_vec_destroy(&ui->ev_str_buf);
    lnv_vec_destroy(&ui->ev_str_drain);
    {
        size_t pi;
        for (pi = 0u; pi < ui->ev_prop_changes.count; ++pi) {
            lnv_uival_free_(ui, &LNV_VEC_AT(&ui->ev_prop_changes, LnvUiPropChange_, pi)->old_val);
        }
        for (pi = 0u; pi < ui->ev_prop_drain.count; ++pi) {
            lnv_uival_free_(ui, &LNV_VEC_AT(&ui->ev_prop_drain, LnvUiPropChange_, pi)->old_val);
        }
    }
    lnv_vec_destroy(&ui->ev_dispatch_scratch);
    lnv_vec_destroy(&ui->ev_zorder_scratch);
    lnv_vec_destroy(&ui->ev_focus_scratch);
    lnv_vec_destroy(&ui->ev_prop_changes);
    lnv_vec_destroy(&ui->ev_prop_drain);
    if (ui->ev_prop_buckets != NULL) {
        lnv_free(ui->alloc, ui->ev_prop_buckets, (size_t)ui->ev_prop_bucket_cap * sizeof(uint32_t),
                 LNV_ALIGNOF(uint32_t));
        ui->ev_prop_buckets = NULL;
        ui->ev_prop_bucket_cap = 0u;
    }
    lnv_vec_destroy(&ui->timers);
    if (ui->named_handlers != NULL) {
        LnvUiNamedHandlerSlot_ *tab = (LnvUiNamedHandlerSlot_ *)ui->named_handlers;
        uint32_t hi;
        for (hi = 0u; hi < ui->named_handler_cap; ++hi) {
            if (tab[hi].state == 1u && tab[hi].name != NULL) {
                lnv_uival_strfree_(ui->alloc, tab[hi].name);
            }
        }
        lnv_free(ui->alloc, tab, (size_t)ui->named_handler_cap * sizeof(LnvUiNamedHandlerSlot_),
                 LNV_ALIGNOF(LnvUiNamedHandlerSlot_));
        ui->named_handlers = NULL;
        ui->named_handler_cap = 0u;
        ui->named_handler_count = 0u;
        ui->named_handler_used = 0u;
    }
}

static void lnv_uiev_emit_pointer_cancel_(LnvUi *ui, LnvNode target, bool told, bool was_drag, const LnvDragEventArgs *da)
{
    const LnvUiNode_ *tn = lnv_ui_get_node_(ui, target);
    int64_t ts;
    if (ui->ui_destroying || tn == NULL ||
        (tn->flags & (LNV_UI_NODE_FLAG_TEARDOWN | LNV_UI_NODE_FLAG_DESTROYING)) != 0u) {
        return;
    }
    ts = ui->has_frame ? ui->frame.time_ns : 0;
    if (told) {
        (void)lnv_uiev_dispatch_internal_(ui, target, LNV_UI_EVENT_POINTER_CANCEL, LNV_ROUTING_TUNNEL_BUBBLE,
                                          ts, true, da->current, NULL, NULL);
    }
    if (was_drag) {
        tn = lnv_ui_get_node_(ui, target);
        if (tn != NULL && (tn->flags & (LNV_UI_NODE_FLAG_TEARDOWN | LNV_UI_NODE_FLAG_DESTROYING)) == 0u) {
            (void)lnv_uiev_dispatch_internal_(ui, target, LNV_UI_EVENT_DRAG_END, LNV_ROUTING_BUBBLE,
                                              ts, true, da->current, NULL, da);
        }
    }
}

void lnv_uiev_on_node_detach_(LnvUi *ui, LnvUiNode_ *n, LnvNode old_parent)
{
    const LnvNode root_h = n->self_handle;
    uint32_t i;
    bool old_parent_attached = false;
    if (ui->tab_switch != NULL) lnv_uitsw_node_leaving_(ui, root_h);
    if (old_parent.id != 0u) {
        const LnvUiNode_ *opn = lnv_ui_get_node_(ui, old_parent);
        if (opn != NULL && lnv_uiev_node_attached_to_root_(ui, opn)) old_parent_attached = true;
    }

    if (ui->focused_node.id != 0u) {
        /* If focused node is n or inside n's detached subtree, fall back from old_parent. */
        const LnvUiNode_ *fn = lnv_ui_get_node_(ui, ui->focused_node);
        if (fn == NULL || !lnv_uiev_node_attached_to_root_(ui, fn)) {
            lnv_uiev_fallback_focus_at_(ui, old_parent_attached ? old_parent : lnv_uiev_null_node_());
        }
    }

    /* Fix hover chain if hovered_node is n or inside n's detached subtree (RFC-0011 §7.2). */
    if (ui->tooltip_target.id != 0u && lnv_uiev_is_ancestor_(ui, root_h, ui->tooltip_target)) {
        lnv_uiev_hide_tooltip_(ui);
    }
    if (ui->hovered_node.id != 0u && lnv_uiev_is_ancestor_(ui, root_h, ui->hovered_node)) {
        lnv_uiev_clear_chain_until_(ui, ui->hovered_node, root_h, LNV_STATE_HOVER);
        ui->hovered_node = (old_parent_attached && lnv_ui_get_node_(ui, old_parent) != NULL) ? old_parent : lnv_uiev_null_node_();
    }

    if (ui->zoom != NULL) ui->zoom->hooks->check(ui); /* of a button that moves its content nobody has been told */
    /* Fix capture and pressed chains for all active pointers referencing n's detached subtree. */
    lnv_uitouch_node_left_(ui, root_h,
                           (old_parent_attached && lnv_ui_get_node_(ui, old_parent) != NULL) ? old_parent : lnv_uiev_null_node_());
    for (i = 0u; i < LNV_UI_MAX_ACTIVE_POINTERS; ++i) {
        LnvUiPointerTrack_ *tr = &ui->pointers[i];
        bool cap_in_sub, press_in_sub;
        if (!tr->active) continue;
        cap_in_sub = tr->capture_node.id != 0u && lnv_uiev_is_ancestor_(ui, root_h, tr->capture_node);
        press_in_sub = tr->pressed && tr->pressed_node.id != 0u &&
                       lnv_uiev_is_ancestor_(ui, root_h, tr->pressed_node);
        if (cap_in_sub || (tr->capture_node.id == 0u && press_in_sub)) {
            LnvNode target = cap_in_sub ? tr->capture_node : tr->pressed_node;
            LnvNode orig_pressed = tr->pressed ? tr->pressed_node : lnv_uiev_null_node_();
            bool was_drag = tr->dragging, told = tr->touch.mode == LNV_UITOUCH_TOLD_;
            LnvDragEventArgs da;
            da.start = tr->down_pos;
            da.current = tr->last_pos;
            da.delta = lnv_vec2(da.current.x - da.start.x, da.current.y - da.start.y);
            da.pointer_type = tr->pointer_type;
            da.pointer_id = tr->pointer_id;
            if (press_in_sub) {
                lnv_uiev_clear_chain_until_(ui, orig_pressed, root_h, LNV_STATE_PRESSED);
            }
            if (tr->touch.pan.id != 0u) lnv_uitouch_drop_(ui, &tr->touch); /* what it has stopped is somewhere else */
            memset(tr, 0, sizeof(*tr));
            tr->long_press_deadline_ns = INT64_MAX;
            if (press_in_sub) {
                if (old_parent_attached && lnv_ui_get_node_(ui, old_parent) != NULL) lnv_uiev_clear_pressed_from_(ui, old_parent);
            } else if (orig_pressed.id != 0u) {
                lnv_uiev_clear_pressed_from_(ui, orig_pressed);
            }
            /* Emit POINTER_CANCEL (+ DRAG_END if dragging) unless tearing down (KI-362, KI-2125). */
            lnv_uiev_emit_pointer_cancel_(ui, target, told, was_drag, &da);
        } else if (press_in_sub) {
            /* Capture is still held by an attached ancestor (e.g. Button), while pressed leaf (Text) detached. */
            lnv_uiev_clear_chain_until_(ui, tr->pressed_node, root_h, LNV_STATE_PRESSED);
            tr->pressed_node = (old_parent_attached && lnv_ui_get_node_(ui, old_parent) != NULL) ? old_parent : lnv_uiev_null_node_();
        }
    }
}

void lnv_uiev_on_node_destroy_(LnvUi *ui, LnvUiNode_ *n)
{
    LnvSubscription sh = n->first_sub;
    size_t i;
    n->first_sub.id = 0u;
    while (sh.id != 0u) {
        uint64_t raw = lnv_uiev_decode_sub_(ui, sh.id);
        LnvUiSubEntry_ *se = raw != 0u ? (LnvUiSubEntry_ *)lnv_handle_table_get(&ui->subs, raw) : NULL;
        LnvSubscription next = se != NULL ? se->next_on_node : lnv_uiev_null_sub_();
        if (raw != 0u) (void)lnv_handle_table_release(&ui->subs, raw);
        sh = next;
    }
    /* Tombstone pending property-change records for this node (preserves ev_prop_buckets indices). */
    for (i = 0u; i < ui->ev_prop_changes.count; ++i) {
        LnvUiPropChange_ *pc = LNV_VEC_AT(&ui->ev_prop_changes, LnvUiPropChange_, i);
        if (pc->node.id == n->self_handle.id) {
            lnv_uival_free_(ui, &pc->old_val);
            memset(&pc->old_val, 0, sizeof(pc->old_val));
            pc->node.id = 0u;
        }
    }
    /* Remove pending timers for this node. */
    i = 0u;
    while (i < ui->timers.count) {
        const LnvUiTimerEntry_ *te = LNV_VEC_AT(&ui->timers, LnvUiTimerEntry_, i);
        if (te->node.id == n->self_handle.id) {
            *LNV_VEC_AT(&ui->timers, LnvUiTimerEntry_, i) =
                *LNV_VEC_AT(&ui->timers, LnvUiTimerEntry_, ui->timers.count - 1u);
            ui->timers.count--;
        } else {
            i++;
        }
    }
    if (ui->focused_node.id == n->self_handle.id) {
        ui->focused_node.id = 0u;
        ui->ime_session_gen++;
        ui->focus_edit_version++;
    }
    if (ui->main_last_focused.id == n->self_handle.id) {
        ui->main_last_focused.id = 0u;
    }
    if (ui->main_ime_node.id == n->self_handle.id) {
        ui->main_ime_wanted = false;
        ui->main_ime_node.id = 0u;
    }
    if (ui->ime_scroll_node.id == n->self_handle.id) {
        ui->ime_scroll_node.id = 0u;
        ui->ime_scroll_pad_bottom = 0.0f;
    }
    for (i = 0u; i < LNV_UI_MAX_VIEWPORTS; ++i) {
        if (ui->viewports[i].active && ui->viewports[i].ime_node.id == n->self_handle.id) {
            ui->viewports[i].ime_wanted = false;
            ui->viewports[i].ime_node.id = 0u;
        }
        if (ui->viewports[i].active && ui->viewports[i].last_focused.id == n->self_handle.id) {
            ui->viewports[i].last_focused.id = 0u;
        }
    }
    if (ui->hovered_node.id == n->self_handle.id) ui->hovered_node.id = 0u;
    if (ui->popup_dismiss_anchor.id == n->self_handle.id) ui->popup_dismiss_anchor.id = 0u;
    if (ui->tooltip_target.id == n->self_handle.id) lnv_uiev_hide_tooltip_(ui);
    if (ui->tooltip_node.id == n->self_handle.id) {
        ui->tooltip_node.id = 0u;
        ui->tooltip_open = false;
    }
    for (i = 0u; i < LNV_UI_MAX_ACTIVE_POINTERS; ++i) {
        if (ui->pointers[i].active &&
            (ui->pointers[i].capture_node.id == n->self_handle.id ||
             ui->pointers[i].pressed_node.id == n->self_handle.id)) {
            lnv_uiev_clear_pointer_(ui, &ui->pointers[i]);
        }
    }
}

/* `tr` has been in its place long enough at `now_ns`? */
static void lnv_uiev_rest_(LnvUi *ui, LnvUiPointerTrack_ *tr, int64_t now_ns)
{
    LnvNode target;
    LnvVec2 pt = tr->last_pos;
    LnvClickEventArgs ca;
    if (!tr->active || !tr->pressed || tr->dragging || tr->long_pressed || tr->long_press_deadline_ns > now_ns) return;
    if (!lnv_uitouch_tell_(ui, tr)) return; /* `tr` stays the same as long as it is pressed */
    if (ui->drag != NULL && tr->pointer_type == LNV_POINTER_TOUCH && ui->drag->hooks->prepare(ui, tr, now_ns)) return;
    target = tr->capture_node;
    ca.button = tr->button;
    ca.clicks = tr->clicks;
    ca.mods = tr->mods;
    tr->long_pressed = true;
    tr->long_press_deadline_ns = INT64_MAX;
    if (target.id != 0u && lnv_ui_get_node_(ui, target) != NULL &&
        lnv_uiev_dispatch_internal_(ui, target, LNV_UI_EVENT_LONG_PRESS, LNV_ROUTING_BUBBLE, now_ns, true, pt, NULL, &ca)) {
        tr->long_handled = true; /* DOWN clears it, if the pointer is gone by now */
    }
}

void lnv_uiev_fire_timers_(LnvUi *ui)
{
    int64_t now_ns;
    size_t i;
    if (!ui->has_frame) return;
    now_ns = ui->frame.time_ns;

    /* 1. Fire pre-existing widget timers whose deadline <= now_ns. Any timer added or updated by a handler
       during this pass is marked `defer` so it waits for the next frame even if another timer is cancelled
       or its owner node is destroyed via swap-remove (KI-1264). Restart from index 0 after each dispatch so
       swap-removes by handlers can never skip a pre-existing due timer. */
    ui->firing_timers = true;
    for (i = 0u; i < ui->timers.count;) {
        LnvUiTimerEntry_ te = *LNV_VEC_AT(&ui->timers, LnvUiTimerEntry_, i);
        if (te.defer || te.deadline_ns > now_ns) {
            i++;
            continue;
        }
        lnv_vec_swap_remove(&ui->timers, i);
        if (lnv_ui_get_node_(ui, te.node) != NULL) {
            LnvTimerEventArgs args;
            args.id = te.id;
            (void)lnv_uiev_dispatch_internal_(ui, te.node, LNV_UI_EVENT_TIMER, LNV_ROUTING_DIRECT, now_ns, false,
                                              lnv_vec2(0.0f, 0.0f), NULL, &args);
        }
        i = 0u;
    }
    ui->firing_timers = false;
    for (i = 0u; i < ui->timers.count; ++i) {
        LNV_VEC_AT(&ui->timers, LnvUiTimerEntry_, i)->defer = false;
    }

    /* 2. Fire pen long-press gestures whose 500ms deadline <= now_ns (RFC-0011 §7.5). A finger may have gone on before that,
     * and the event for it waits in the queue: lnv_uiev_process_queue_. */
    for (i = 0u; i < LNV_UI_MAX_ACTIVE_POINTERS; ++i) {
        if (ui->pointers[i].pointer_type != LNV_POINTER_TOUCH) lnv_uiev_rest_(ui, &ui->pointers[i], now_ns);
    }

    /* 3. Open built-in hover Tooltip popup when 500ms hover delay expires (T2-UI-02, RFC-0028 §3). */
    if (!ui->tooltip_open && ui->tooltip_target.id != 0u && ui->tooltip_deadline_ns <= now_ns) {
        const char *txt = NULL;
        uint64_t sub_key = 0u;
        LnvRect sub_rect;
        bool has_sub = false;
        const LnvUiNode_ *tn = lnv_ui_get_node_(ui, ui->tooltip_target);
        LnvVec2 pt = ui->has_last_pointer_pos ? ui->last_pointer_pos : lnv_vec2(0.0f, 0.0f);
        memset(&sub_rect, 0, sizeof(sub_rect));
        ui->tooltip_deadline_ns = INT64_MAX;
        if (tn != NULL && lnv_uiev_node_attached_to_root_(ui, tn) &&
            lnv_uiev_find_tooltip_target_(ui, ui->tooltip_target, pt, &sub_key, &txt, &sub_rect, &has_sub).id ==
                ui->tooltip_target.id &&
            sub_key == ui->tooltip_sub_key && txt != NULL) {
            if (ui->tooltip_node.id == 0u || lnv_ui_get_node_(ui, ui->tooltip_node) == NULL) {
                ui->tooltip_node.id = 0u;
                if (lnv_node_create(ui, LNV_WIDGET_TOOLTIP, &ui->tooltip_node) == LNV_OK) {
                    (void)lnv_node_set_bool(ui, ui->tooltip_node, LNV_PROP_HIT_TEST_VISIBLE, false);
                }
            }
            if (ui->tooltip_node.id != 0u) {
                LnvPopupDesc pd = lnv_popup_desc_default();
                (void)lnv_node_set_string(ui, ui->tooltip_node, LNV_PROP_TEXT, txt);
                pd.content = ui->tooltip_node;
                pd.anchor = ui->tooltip_target;
                pd.placement = LNV_POPUP_BELOW;
                if (has_sub) {
                    pd.offset = lnv_vec2(lnv_uipop_leading_(tn, sub_rect), (sub_rect.y + sub_rect.h) - tn->layout.bounds.h + 4.0f);
                } else {
                    pd.offset = lnv_vec2(0.0f, 4.0f);
                }
                pd.flags = LNV_POPUP_NO_FOCUS;
                if (lnv_ui_open_popup(ui, &pd) == LNV_OK) {
                    ui->tooltip_open = true;
                }
            }
        } else {
            ui->tooltip_target.id = 0u;
            ui->tooltip_sub_key = 0u;
            ui->tooltip_has_sub_rect = false;
        }
    }

    /* 4. Expire pending two-chord sequence on timeout (now handled after event queue in lnv_ui_update). */
    LNV_UNUSED(now_ns);
}

bool lnv_uiev_keyboard_waits_(const LnvUi *ui)
{
    size_t i;
    for (i = 0u; i < ui->ev_queue.count; ++i) {
        if (LNV_VEC_AT(&ui->ev_queue, LnvUiQueuedEvent_, i)->ev.type == LNV_EVENT_TEXT_REPLACE) return true;
    }
    return false;
}

void lnv_uiev_process_queue_(LnvUi *ui)
{
    size_t i;
    /* Swap queue/str_buf into drain buffers for zero steady-state allocs and re-entrancy safety. */
    if (ui->ev_queue.count > 0u) {
        LnvVec tmp_ev = ui->ev_drain;
        LnvVec tmp_str = ui->ev_str_drain;
        ui->ev_drain = ui->ev_queue;
        ui->ev_queue = tmp_ev;
        ui->ev_queue.count = 0u;
        ui->ev_str_drain = ui->ev_str_buf;
        ui->ev_str_buf = tmp_str;
        ui->ev_str_buf.count = 0u;
        ui->ev_overflow_warned = false;

        for (i = 0u; i < ui->ev_drain.count; ++i) {
            LnvUiQueuedEvent_ qe = *LNV_VEC_AT(&ui->ev_drain, LnvUiQueuedEvent_, i);
            bool prev_altgr = ui->cur_altgr_produces_text;
            bool altgr_text = false;
            if (qe.has_str && qe.str_offset < ui->ev_str_drain.count) {
                const char *s = LNV_VEC_AT(&ui->ev_str_drain, char, qe.str_offset);
                if (qe.ev.type == LNV_EVENT_TEXT_INPUT) qe.ev.u.text.text = s;
                else if (qe.ev.type == LNV_EVENT_TEXT_EDITING) qe.ev.u.editing.text = s;
                else if (qe.ev.type == LNV_EVENT_TEXT_REPLACE) qe.ev.u.text_replace.text = s;
                else if (qe.ev.type == LNV_EVENT_DROP_FILE || qe.ev.type == LNV_EVENT_DROP_TEXT) qe.ev.u.drop.text = s;
            }
            /* European Windows AltGr lookahead: Ctrl+Alt (without Super) producing non-empty TEXT_INPUT
             * before the next KEY_DOWN/KEY_UP must not trigger Ctrl+Alt shortcuts (RFC-0028 §4.1). */
            if (qe.ev.type == LNV_EVENT_KEY_DOWN) {
                LnvKeyMods nm = lnv_uiev_normalize_mods_(qe.ev.u.key.mods);
                if ((nm & (LNV_MOD_CTRL | LNV_MOD_ALT)) == (LNV_MOD_CTRL | LNV_MOD_ALT) &&
                    (nm & LNV_MOD_SUPER) == 0u) {
                    size_t j;
                    for (j = i + 1u; j < ui->ev_drain.count; ++j) {
                        const LnvUiQueuedEvent_ *nx = LNV_VEC_AT(&ui->ev_drain, LnvUiQueuedEvent_, j);
                        if (nx->ev.type == LNV_EVENT_KEY_DOWN || nx->ev.type == LNV_EVENT_KEY_UP) break;
                        if (nx->ev.type == LNV_EVENT_TEXT_INPUT && nx->has_str &&
                            nx->str_offset < ui->ev_str_drain.count) {
                            const char *ts = LNV_VEC_AT(&ui->ev_str_drain, char, nx->str_offset);
                            if (ts != NULL && ts[0] != '\0') {
                                altgr_text = true;
                                break;
                            }
                        }
                    }
                }
            }
            ui->cur_altgr_produces_text = altgr_text;
            lnv_uiev_handle_platform_event_(ui, &qe);
            ui->cur_altgr_produces_text = prev_altgr;
        }
        ui->ev_drain.count = 0u;
        ui->ev_str_drain.count = 0u;
    }

    /* Always process retained critical UP/CANCEL events after queue overflow! */
    if (ui->ev_critical.count > 0u) {
        for (i = 0u; i < ui->ev_critical.count; ++i) {
            LnvUiQueuedEvent_ qe = *LNV_VEC_AT(&ui->ev_critical, LnvUiQueuedEvent_, i);
            lnv_uiev_handle_platform_event_(ui, &qe);
        }
        ui->ev_critical.count = 0u;
    }
    if (ui->has_frame) {
        for (i = 0u; i < LNV_UI_MAX_ACTIVE_POINTERS; ++i) {
            if (ui->pointers[i].pointer_type == LNV_POINTER_TOUCH) lnv_uiev_rest_(ui, &ui->pointers[i], ui->frame.time_ns);
        }
        lnv_uitouch_pinch_(ui, ui->frame.time_ns);
    }
    if (ui->drag != NULL) ui->drag->hooks->step(ui);
    if (ui->tab_switch != NULL) lnv_uitsw_step_(ui);
}

void lnv_uiev_validate_focus_after_reconcile_(LnvUi *ui)
{
    uint32_t i;
    if (ui->zoom != NULL) ui->zoom->hooks->check(ui);
    if (ui->tab_switch != NULL) lnv_uitsw_check_(ui);
    if (ui->focused_node.id != 0u) {
        const LnvUiNode_ *fn = lnv_ui_get_node_(ui, ui->focused_node);
        if (fn == NULL || !lnv_uiev_node_is_focusable_(ui, fn)) {
            lnv_uiev_fallback_focus_from_(ui, ui->focused_node);
        }
    }
    /* Cancel capture/press and emit POINTER_CANCEL (+ DRAG_END if dragging) when the target becomes
       disabled or hidden/collapsed (finding 14). */
    for (i = 0u; i < LNV_UI_MAX_ACTIVE_POINTERS; ++i) {
        LnvUiPointerTrack_ *pt = &ui->pointers[i];
        LnvNode target;
        const LnvUiNode_ *tn;
        if (!pt->active) continue;
        if (pt->touch.pan.id != 0u) {
            tn = lnv_ui_get_node_(ui, pt->touch.pan);
            if (tn == NULL || !lnv_uiev_node_is_interactable_(ui, tn)) lnv_uitouch_drop_(ui, &pt->touch);
        }
        target = pt->capture_node.id != 0u ? pt->capture_node : (pt->pressed ? pt->pressed_node : lnv_uiev_null_node_());
        if (target.id == 0u) continue;
        tn = lnv_ui_get_node_(ui, target);
        if (tn == NULL || !lnv_uiev_node_is_interactable_(ui, tn)) {
            bool was_drag = pt->dragging, told = pt->touch.mode == LNV_UITOUCH_TOLD_;
            LnvDragEventArgs da;
            da.start = pt->down_pos;
            da.current = pt->last_pos;
            da.delta = lnv_vec2(da.current.x - da.start.x, da.current.y - da.start.y);
            da.pointer_type = pt->pointer_type;
            da.pointer_id = pt->pointer_id;
            lnv_uiev_clear_pointer_(ui, pt);
            lnv_uiev_emit_pointer_cancel_(ui, target, told, was_drag, &da);
        }
    }
    if (ui->hovered_node.id != 0u) {
        const LnvUiNode_ *hn = lnv_ui_get_node_(ui, ui->hovered_node);
        if (hn == NULL || !lnv_uiev_node_is_interactable_(ui, hn)) {
            LnvViewportId hvp = hn != NULL ? lnv_ui_node_viewport_(ui, ui->hovered_node) : LNV_VIEWPORT_MAIN;
            LnvNode new_hit = (hn != NULL && ui->has_last_pointer_pos)
                                  ? lnv_uiev_hit_test_viewport_(ui, hvp, ui->last_pointer_pos)
                                  : lnv_uiev_null_node_();
            int64_t ts = ui->has_frame ? ui->frame.time_ns : 0;
            lnv_uiev_update_hover_(ui, new_hit, ts, ui->last_pointer_pos, NULL);
        }
    }
}

static uint64_t lnv_uiev_prop_change_hash_(uint64_t node_id, LnvPropId prop_id)
{
    uint64_t h = node_id ^ ((uint64_t)prop_id * 11400714819323198485ULL);
    h ^= h >> 30;
    h *= 0xbf58476d1ce4e5b9ULL;
    h ^= h >> 27;
    return h;
}

static bool lnv_uiev_prop_buckets_grow_(LnvUi *ui, uint32_t min_cap)
{
    uint32_t cap = ui->ev_prop_bucket_cap > 0u ? ui->ev_prop_bucket_cap : 64u;
    uint32_t *nb;
    size_t i;
    while (cap < min_cap) {
        if (cap > (UINT32_MAX >> 1)) return false;
        cap <<= 1;
    }
    nb = (uint32_t *)lnv_alloc(ui->alloc, (size_t)cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    if (nb == NULL) return false;
    memset(nb, 0, (size_t)cap * sizeof(uint32_t));
    for (i = 0u; i < ui->ev_prop_changes.count; ++i) {
        const LnvUiPropChange_ *pc = LNV_VEC_AT(&ui->ev_prop_changes, LnvUiPropChange_, i);
        uint32_t mask = cap - 1u;
        uint32_t slot;
        if (pc->node.id == 0u) continue;
        slot = (uint32_t)lnv_uiev_prop_change_hash_(pc->node.id, pc->prop_id) & mask;
        while (nb[slot] != 0u) slot = (slot + 1u) & mask;
        nb[slot] = (uint32_t)(i + 1u);
    }
    if (ui->ev_prop_buckets != NULL) {
        lnv_free(ui->alloc, ui->ev_prop_buckets, (size_t)ui->ev_prop_bucket_cap * sizeof(uint32_t),
                 LNV_ALIGNOF(uint32_t));
    }
    ui->ev_prop_buckets = nb;
    ui->ev_prop_bucket_cap = cap;
    return true;
}

/* false: no memory for it. */
static bool lnv_uiev_queue_prop_change_(LnvUi *ui, LnvNode node, LnvPropId prop_id, const LnvValue *old_val)
{
    LnvUiPropChange_ pc;
    uint64_t h;
    uint32_t mask, slot;

    if (node.id == 0u) return true;
    /* O(1) coalescing via open-addressing hash index (#86 review #5). */
    if (ui->ev_prop_bucket_cap == 0u || (ui->ev_prop_changes.count + 1u) * 2u > (size_t)ui->ev_prop_bucket_cap) {
        uint32_t need = ui->ev_prop_bucket_cap == 0u ? 64u : ui->ev_prop_bucket_cap * 2u;
        if (!lnv_uiev_prop_buckets_grow_(ui, need)) return false;
    }
    h = lnv_uiev_prop_change_hash_(node.id, prop_id);
    mask = ui->ev_prop_bucket_cap - 1u;
    slot = (uint32_t)h & mask;
    while (ui->ev_prop_buckets[slot] != 0u) {
        const LnvUiPropChange_ *ex = LNV_VEC_AT(&ui->ev_prop_changes, LnvUiPropChange_, ui->ev_prop_buckets[slot] - 1u);
        if (ex->node.id == node.id && ex->prop_id == prop_id) return true;
        slot = (slot + 1u) & mask;
    }

    memset(&pc, 0, sizeof(pc));
    pc.node = node;
    pc.prop_id = prop_id;
    if (lnv_uival_copy_in_(ui, old_val, &pc.old_val) != LNV_OK) return false;
    if (lnv_vec_push(&ui->ev_prop_changes, &pc) != LNV_OK) {
        lnv_uival_free_(ui, &pc.old_val);
        return false;
    }
    ui->ev_prop_buckets[slot] = (uint32_t)ui->ev_prop_changes.count;
    return true;
}

void lnv_uiev_record_prop_change_(LnvUi *ui, LnvNode node, LnvPropId prop_id, const LnvValue *old_val)
{
    if (!lnv_uiev_queue_prop_change_(ui, node, prop_id, old_val)) ui->ev_prop_lost = true;
}

/* The event that is sent now tells of this change, too: what is recorded from here on begins with the value of now. */
static void lnv_uiev_forget_prop_change_(LnvUi *ui, LnvNode node, LnvPropId prop_id)
{
    const uint32_t mask = ui->ev_prop_bucket_cap - 1u;
    uint32_t slot = (uint32_t)lnv_uiev_prop_change_hash_(node.id, prop_id) & mask;
    for (; ui->ev_prop_buckets[slot] != 0u; slot = (slot + 1u) & mask) {
        LnvUiPropChange_ *pc = LNV_VEC_AT(&ui->ev_prop_changes, LnvUiPropChange_, ui->ev_prop_buckets[slot] - 1u);
        if (pc->node.id != node.id || pc->prop_id != prop_id) continue;
        lnv_uival_free_(ui, &pc->old_val);
        pc->node.id = 0u;
        return;
    }
}

void lnv_uiev_flush_prop_changes_(LnvUi *ui)
{
    LnvVec tmp;
    size_t i;
    if (ui->ev_prop_changes.count == 0u) return;
    /* Swap into ev_prop_drain and clear hash table (zero steady-state allocs). */
    tmp = ui->ev_prop_drain;
    ui->ev_prop_drain = ui->ev_prop_changes;
    ui->ev_prop_changes = tmp;
    ui->ev_prop_changes.count = 0u;
    if (ui->ev_prop_buckets != NULL && ui->ev_prop_bucket_cap > 0u) {
        memset(ui->ev_prop_buckets, 0, (size_t)ui->ev_prop_bucket_cap * sizeof(uint32_t));
    }

    for (i = 0u; i < ui->ev_prop_drain.count; ++i) {
        LnvUiPropChange_ pc = *LNV_VEC_AT(&ui->ev_prop_drain, LnvUiPropChange_, i);
        if (pc.node.id == 0u) continue;
        lnv_uiev_forget_prop_change_(ui, pc.node, pc.prop_id);
        {
            const LnvUiNode_ *n = lnv_ui_get_node_(ui, pc.node);
            const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pc.prop_id);
            if (n != NULL && pe != NULL && (n->flags & LNV_UI_NODE_FLAG_HAS_PROP_SUB) != 0u) {
                LnvValue old_pub, new_pub;
                LnvUiStoredVal_ now; /* a handler can set the property again, and the node then has another list */
                memset(&now, 0, sizeof(now));
                lnv_uival_materialize_(ui, &pc.old_val, &old_pub);
                (void)lnv_uiprop_eval_(ui, n, pe, &new_pub);
                if (lnv_uival_pub_equals_(&old_pub, &new_pub)) {
                    /* it is as it was */
                } else if (lnv_uival_copy_in_(ui, &new_pub, &now) != LNV_OK) {
                    ui->ev_prop_lost = true;
                } else {
                    LnvValueChangedEventArgs args;
                    args.property = pc.prop_id;
                    args.old_value = old_pub;
                    lnv_uival_materialize_(ui, &now, &args.new_value);
                    ui->ev_dispatch_error = LNV_OK;
                    (void)lnv_uiev_dispatch_internal_(ui, pc.node, LNV_UI_EVENT_PROPERTY_CHANGED, LNV_ROUTING_DIRECT,
                                                      ui->has_frame ? ui->frame.time_ns : 0, false,
                                                      lnv_vec2(0.0f, 0.0f), NULL, &args);
                    if (ui->ev_dispatch_error != LNV_OK) ui->ev_prop_lost = true;
                    lnv_uival_free_(ui, &now);
                }
            }
        }
        lnv_uival_free_(ui, &pc.old_val);
    }
    ui->ev_prop_drain.count = 0u;
}

bool lnv_uiev_needs_frame_(const LnvUi *ui, int64_t *out_deadline_ns)
{
    int64_t earliest = INT64_MAX;
    size_t i;
    if (ui->ev_queue.count > 0u || ui->ev_critical.count > 0u || ui->ev_prop_changes.count > 0u) return true;
    for (i = 0u; i < ui->timers.count; ++i) {
        int64_t d = LNV_VEC_AT(&ui->timers, LnvUiTimerEntry_, i)->deadline_ns;
        if (d < earliest) earliest = d;
    }
    for (i = 0u; i < LNV_UI_MAX_ACTIVE_POINTERS; ++i) {
        const LnvUiPointerTrack_ *tr = &ui->pointers[i];
        if (tr->active && tr->pressed && !tr->dragging && !tr->long_pressed && tr->long_press_deadline_ns < earliest) {
            earliest = tr->long_press_deadline_ns;
        }
    }
    if (!ui->tooltip_open && ui->tooltip_target.id != 0u && ui->tooltip_deadline_ns < earliest) {
        earliest = ui->tooltip_deadline_ns;
    }
    if (ui->chord_pending && ui->chord_deadline_ns < earliest) {
        earliest = ui->chord_deadline_ns;
    }
    if (ui->has_frame && earliest <= ui->frame.time_ns) return true;
    if (out_deadline_ns != NULL && earliest < *out_deadline_ns) *out_deadline_ns = earliest;
    return false;
}

bool lnv_uiev_is_command_disabled_(const LnvUi *ui, LnvCommand cmd)
{
    const LnvUiCmdEntry_ *ce = lnv_uiev_get_cmd_(ui, cmd);
    return ce != NULL && !ce->enabled;
}

bool lnv_uiev_command_info_(const LnvUi *ui, LnvCommand cmd, const char **out_label, bool *out_enabled)
{
    const LnvUiCmdEntry_ *ce = lnv_uiev_get_cmd_(ui, cmd);
    if (ce == NULL) return false;
    if (out_label != NULL) *out_label = ce->label;
    if (out_enabled != NULL) *out_enabled = ce->enabled;
    return true;
}

LnvResult lnv_uiev_exec_command_(LnvUi *ui, LnvCommand cmd, LnvNode source)
{
    (void)source;
    return lnv_ui_command_execute(ui, cmd);
}

/* ==== Public Event, Hit-Test, Capture, Focus, Command & Widget Helper APIs =================== */

/* An event in the queue makes the next frame. What the system tells about displays, files, sound and the GPU is not for a control, and some
 * of it comes because nothing moves (KI-2293). The menu of the application is. */
static bool lnv_uiev_is_for_ui_(LnvEventType type)
{
    return type < LNV_EVENT_CLIPBOARD_CHANGED || type >= LNV_EVENT_USER || type == LNV_EVENT_APP_MENU_ACTIVATED;
}

static LnvResult lnv_ui_push_event_viewport_impl_(LnvUi *ui, LnvViewportId viewport, const LnvEvent *event,
                                                  bool native_app_source, const char *fn)
{
    LnvUiQueuedEvent_ qe;
    const char *src_str = NULL;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && event != NULL);
    r = lnv_ui_enter_(ui, fn);
    if (r != LNV_OK) return r;
    if (!lnv_ui_viewport_exists_(ui, viewport)) {
        return LNV_ERR_NOT_FOUND;
    }
    if (!lnv_uiev_is_for_ui_(event->type)) return LNV_OK;

    memset(&qe, 0, sizeof(qe));
    qe.ev = *event;
    qe.ev.window_id = 0u; /* ignored per RFC-0011 §2 */
    qe.viewport = viewport;

    if (event->type == LNV_EVENT_TEXT_INPUT || event->type == LNV_EVENT_TEXT_EDITING ||
        event->type == LNV_EVENT_TEXT_REPLACE) {
        bool vp_focused = false;
        bool vp_ime_active = false;
        bool vp_has_focus = (ui->focused_node.id != 0u && lnv_ui_node_viewport_(ui, ui->focused_node) == viewport);
        if (viewport == LNV_VIEWPORT_MAIN) {
            vp_focused = ui->main_window_focused;
            vp_ime_active = ui->main_ime_active;
        } else {
            const LnvUiViewport_ *slot = lnv_ui_viewport_find_const_(ui, viewport);
            if (slot != NULL) {
                vp_focused = slot->window_focused;
                vp_ime_active = slot->ime_active;
            }
        }
        if (native_app_source) {
            /* Filter stale native text input immediately at the App/Platform->UI boundary (KI-182). */
            if (!vp_focused || !vp_ime_active || !vp_has_focus) {
                return LNV_OK;
            }
            qe.native_text_session = true;
        }
        qe.queued_vp_had_focus = vp_has_focus;
        qe.ime_session_gen = ui->ime_session_gen;
        qe.expected_focus = ui->focused_node;
    }

    if (ui->ev_queue.count >= LNV_UI_MAX_QUEUED_EVENTS) {
        /* Retain POINTER_UP and POINTER_CANCEL even when queue is full, up to LNV_UI_MAX_CRITICAL_EVENTS (RFC-0011 §14). */
        if (event->type == LNV_EVENT_POINTER_UP || event->type == LNV_EVENT_POINTER_CANCEL) {
            if (ui->ev_critical.count >= LNV_UI_MAX_CRITICAL_EVENTS) {
                ui->ev_dropped_count++;
                return LNV_ERR_LIMIT_EXCEEDED;
            }
            return lnv_vec_push(&ui->ev_critical, &qe);
        }
        ui->ev_dropped_count++;
        if (!ui->ev_overflow_warned) {
            ui->ev_overflow_warned = true;
            LNV_LOG_WARNF(ui->ctx, "ui", "lnv_ui_push_event: queue limit (%u) reached; dropping event",
                          (unsigned)LNV_UI_MAX_QUEUED_EVENTS);
        }
        return LNV_ERR_LIMIT_EXCEEDED;
    }

    if (event->type == LNV_EVENT_TEXT_INPUT) src_str = event->u.text.text;
    else if (event->type == LNV_EVENT_TEXT_EDITING) src_str = event->u.editing.text;
    else if (event->type == LNV_EVENT_TEXT_REPLACE) src_str = event->u.text_replace.text;
    else if (event->type == LNV_EVENT_DROP_FILE || event->type == LNV_EVENT_DROP_TEXT) src_str = event->u.drop.text;

    if (src_str != NULL) {
        size_t len = strlen(src_str);
        size_t next_sz = 0u;
        if (len > LNV_UI_MAX_STRING_BYTES ||
            lnv_add_overflow_size(ui->ev_str_buf.count, len + 1u, &next_sz) ||
            next_sz > (size_t)LNV_UI_MAX_STRING_BYTES) {
            ui->ev_dropped_count++;
            if (!ui->ev_overflow_warned) {
                ui->ev_overflow_warned = true;
                LNV_LOG_WARNF(ui->ctx, "ui", "lnv_ui_push_event: string buffer limit (%u bytes) reached; dropping event",
                              (unsigned)LNV_UI_MAX_STRING_BYTES);
            }
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        if (lnv_vec_reserve(&ui->ev_str_buf, next_sz) != LNV_OK) {
            return LNV_ERR_OUT_OF_MEMORY;
        }
        qe.str_offset = (uint32_t)ui->ev_str_buf.count;
        qe.str_len = (uint32_t)len;
        qe.has_str = true;
        memcpy((char *)ui->ev_str_buf.data + ui->ev_str_buf.count, src_str, len + 1u);
        ui->ev_str_buf.count = next_sz;
    }

    return lnv_vec_push(&ui->ev_queue, &qe);
}

LnvResult lnv_ui_push_event_viewport(LnvUi *ui, LnvViewportId viewport, const LnvEvent *event)
{
    return lnv_ui_push_event_viewport_impl_(ui, viewport, event, false, "lnv_ui_push_event_viewport");
}

LnvResult lnv_ui_push_native_event_viewport_for_app_(LnvUi *ui, LnvViewportId viewport, const LnvEvent *event)
{
    return lnv_ui_push_event_viewport_impl_(ui, viewport, event, true, "lnv_ui_push_native_event_viewport_for_app_");
}

/* A choice in the native menu with a command (RFC-0028 §2.3). It waits its turn behind the keys typed before. */
LnvResult lnv_ui_push_edit_role_for_app_(LnvUi *ui, LnvViewportId viewport, const LnvEvent *event, LnvCommand command)
{
    LnvResult r = lnv_ui_push_event_viewport_impl_(ui, viewport, event, true, "lnv_ui_push_edit_role_for_app_");
    if (r == LNV_OK) {
        LNV_VEC_AT(&ui->ev_queue, LnvUiQueuedEvent_, ui->ev_queue.count - 1u)->menu_command = command;
    }
    return r;
}

bool lnv_ui_has_events_for_app_(const LnvUi *ui)
{
    return ui->ev_queue.count != 0u;
}

uint64_t lnv_ui_focus_edit_version_for_app_(const LnvUi *ui)
{
    return ui != NULL ? ui->focus_edit_version : 0ull;
}

LnvResult lnv_ui_push_event(LnvUi *ui, const LnvEvent *event)
{
    return lnv_ui_push_event_viewport(ui, LNV_VIEWPORT_MAIN, event);
}

LnvResult lnv_node_on(LnvUi *ui, LnvNode node, LnvUiEventType type, uint32_t flags, LnvUiHandlerFn fn, void *user,
                      LnvSubscription *out_sub)
{
    LnvUiNode_ *n;
    uint64_t raw = 0u;
    LnvUiSubEntry_ *se = NULL;
    LnvSubscription sub_h;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL && fn != NULL);
    if (out_sub != NULL) out_sub->id = 0u;
    r = lnv_ui_enter_(ui, "lnv_node_on");
    if (r != LNV_OK) return r;
    if ((flags & ~(LNV_HANDLER_PREVIEW | LNV_HANDLER_HANDLED_TOO)) != 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_on: unknown handler flags");
    }
    if (lnv_uireg_event_by_id_(ui, type) == NULL) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_on: unknown event type %u", (unsigned)type);
    }
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;

    r = lnv_handle_table_create(&ui->subs, &raw, (void **)&se);
    if (r != LNV_OK) return r;
    memset(se, 0, sizeof(*se));
    sub_h.id = lnv_uiev_encode_sub_(ui, raw);
    se->self_handle = sub_h;
    se->node = node;
    se->type = type;
    se->flags = flags;
    se->fn = fn;
    se->user = user;

    /* Append at tail of n's list so handlers run in exact registration order (RFC-0011 §7.1). */
    if (n->first_sub.id == 0u) {
        n->first_sub = sub_h;
    } else {
        LnvSubscription cur_s = n->first_sub;
        LnvUiSubEntry_ *tail = lnv_uiev_get_sub_(ui, cur_s);
        while (tail != NULL && tail->next_on_node.id != 0u) {
            tail = lnv_uiev_get_sub_(ui, tail->next_on_node);
        }
        if (tail != NULL) tail->next_on_node = sub_h;
        else n->first_sub = sub_h;
    }
    if (type == LNV_UI_EVENT_PROPERTY_CHANGED) n->flags |= (uint16_t)LNV_UI_NODE_FLAG_HAS_PROP_SUB;
    if (type == LNV_UI_EVENT_CLICK) lnv_uisem_notify_use_(ui, node);
    if (out_sub != NULL) *out_sub = sub_h;
    return LNV_OK;
}

void lnv_ui_unsubscribe(LnvUi *ui, LnvSubscription sub)
{
    uint64_t raw;
    LnvUiSubEntry_ *se;
    LnvUiNode_ *n;
    if (ui == NULL || sub.id == 0u) return;
    if (lnv_context_check_thread(ui->ctx) != LNV_OK) return;
    if (lnv_uibind_unsubscribe_(ui, sub)) return;
    raw = lnv_uiev_decode_sub_(ui, sub.id);
    if (raw == 0u) return;
    se = (LnvUiSubEntry_ *)lnv_handle_table_get(&ui->subs, raw);
    if (se == NULL) return;
    n = lnv_ui_get_node_(ui, se->node);
    if (n != NULL) {
        LnvSubscription *link = &n->first_sub;
        while (link->id != 0u) {
            if (link->id == sub.id) {
                *link = se->next_on_node;
                break;
            }
            {
                LnvUiSubEntry_ *cur = lnv_uiev_get_sub_(ui, *link);
                if (cur == NULL) break;
                link = &cur->next_on_node;
            }
        }
        if (se->type == LNV_UI_EVENT_PROPERTY_CHANGED) {
            bool has_other = false;
            LnvSubscription cur_s = n->first_sub;
            while (cur_s.id != 0u) {
                const LnvUiSubEntry_ *it = lnv_uiev_get_sub_(ui, cur_s);
                if (it == NULL) break;
                if (it->type == LNV_UI_EVENT_PROPERTY_CHANGED) {
                    has_other = true;
                    break;
                }
                cur_s = it->next_on_node;
            }
            if (!has_other) n->flags &= (uint16_t)(0xFFFFu ^ LNV_UI_NODE_FLAG_HAS_PROP_SUB);
        }
        if (se->type == LNV_UI_EVENT_CLICK) lnv_uisem_notify_use_(ui, se->node);
    }
    (void)lnv_handle_table_release(&ui->subs, raw);
}

LnvResult lnv_ui_dispatch(LnvUi *ui, LnvNode target, LnvUiEventType type, const void *args)
{
    const LnvUiEventEntry_ *ee;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_dispatch");
    if (r != LNV_OK) return r;
    if (lnv_ui_get_node_(ui, target) == NULL) return LNV_ERR_STALE_HANDLE;
    ee = lnv_uireg_event_by_id_(ui, type);
    if (ee == NULL) {
        return lnv_ui_fail_(ui, LNV_ERR_NOT_FOUND, "lnv_ui_dispatch: unknown event type %u", (unsigned)type);
    }
    ui->ev_dispatch_error = LNV_OK;
    (void)lnv_uiev_dispatch_internal_(ui, target, type, ee->routing, 0, false, lnv_vec2(0.0f, 0.0f), NULL, args);
    return ui->ev_dispatch_error;
}

/* The hit_test of a widget is code of the application: the nodes stay until all have been asked (the caller flushes). */
LnvNode lnv_uiev_hit_test_node_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 parent_pt)
{
    bool on_bar = false;
    LnvNode hit;
    ui->self_mut->callback_depth++;
    hit = lnv_uiev_hit_test_rec_(ui, n, parent_pt, &on_bar);
    ui->self_mut->callback_depth--;
    return hit;
}

bool lnv_uiev_is_ancestor_ext_(const LnvUi *ui, LnvNode ancestor, LnvNode node)
{
    return lnv_uiev_is_ancestor_(ui, ancestor, node);
}

bool lnv_uiev_node_is_focusable_ext_(const LnvUi *ui, LnvNode node)
{
    return lnv_uiev_node_is_focusable_(ui, lnv_ui_get_node_(ui, node));
}

bool lnv_uiev_dispatch_ext_(LnvUi *ui, LnvNode target, LnvUiEventType type, uint32_t routing, const void *args)
{
    return lnv_uiev_dispatch_internal_(ui, target, type, routing, ui->has_frame ? ui->frame.time_ns : 0, false,
                                       lnv_vec2(0.0f, 0.0f), NULL, args);
}

uint32_t lnv_uiev_count_handlers_(const LnvUi *ui, LnvNode node, LnvUiEventType type)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvSubscription sh = lnv_uiev_null_sub_();
    uint32_t count = 0u;
    if (n != NULL) sh = n->first_sub;
    while (sh.id != 0u) {
        const LnvUiSubEntry_ *se = lnv_uiev_get_sub_(ui, sh);
        if (se == NULL) break;
        if (se->type == type && (se->flags & LNV_HANDLER_PREVIEW) == 0u) count++;
        sh = se->next_on_node;
    }
    return count;
}

bool lnv_uiev_hears_(const LnvUi *ui, const LnvUiNode_ *n, uint64_t types, bool late)
{
    const LnvUiSubEntry_ *se = lnv_uiev_get_sub_(ui, n->first_sub);
    while (se != NULL) {
        if (se->type < 64u && (types >> se->type & 1u) != 0u && (late || (se->flags & LNV_UIEV_MAY_WAIT_) == 0u)) return true;
        se = lnv_uiev_get_sub_(ui, se->next_on_node);
    }
    return false;
}

void lnv_uiev_may_wait_(LnvUi *ui, LnvSubscription sub)
{
    LnvUiSubEntry_ *se = lnv_uiev_get_sub_(ui, sub);
    if (se != NULL) se->flags |= LNV_UIEV_MAY_WAIT_;
}

bool lnv_uiev_can_reorder_(LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *p = lnv_uireg_prop_by_id_(ui, LNV_PROP_CAN_REORDER);
    LnvValue v;
    /* A class derived from one of these controls that does not extend it has the property as well, but tells nobody about its
     * rows. */
    if (p == NULL || lnv_ui_kind_(ui, n) >= LNV_UI_CUSTOM_ID_FIRST || !lnv_uiprop_is_applicable_(ui, n, p)) return false;
    (void)lnv_uiprop_eval_(ui, n, p, &v);
    if (v.type != LNV_VALUE_BOOL || !v.u.b) return false;
    if (ui->drag != NULL) return true;
    if (!ui->reorder_logged) {
        ui->reorder_logged = true;
        LNV_LOG_WARNF(ui->ctx, "ui", "canReorder needs lnv_app_enable_drag_drop or lnv_ui_enable_drag_drop");
    }
    return false;
}

bool lnv_uiev_reorder_key_(LnvUi *ui, const LnvUiNode_ *n, const LnvKeyEventData *key)
{
    return (key->mods & (LNV_MOD_ALT | LNV_MOD_SHIFT | LNV_MOD_CTRL)) == LNV_MOD_ALT &&
           (key->key == LNV_KEY_UP || key->key == LNV_KEY_DOWN || key->key == LNV_KEY_LEFT || key->key == LNV_KEY_RIGHT) &&
           lnv_uiev_can_reorder_(ui, n) && ui->drag->hooks->key(ui, n, key->key);
}

LnvResult lnv_uiev_reorder_action_(LnvUi *ui, const LnvUiNode_ *n, uint32_t row, uint32_t action)
{
    if (!lnv_uiev_can_reorder_(ui, n)) return LNV_ERR_UNSUPPORTED;
    return ui->drag->hooks->move_rows(ui, n->self_handle, row, action == LNV_SEM_ACTION_MOVE_FORWARD ? 1 : -1, false);
}

void lnv_ui_drop_unheard_(LnvUi *ui)
{
    if (ui->drag != NULL) ui->drag->unheard++;
}

LnvNode lnv_uiev_hit_test_viewport_(const LnvUi *ui, LnvViewportId viewport, LnvVec2 point)
{
    LnvNode none = {0u};
    LnvNode root_h;
    const LnvUiNode_ *root;
    bool blocked_below = false;
    if (ui == NULL || !isfinite(point.x) || !isfinite(point.y)) return none;
    if (lnv_context_check_thread(ui->ctx) != LNV_OK) return none;
    if (ui->popups.count > 0u) {
        LnvNode phit = lnv_uipop_hit_test_(ui, viewport, point, &blocked_below);
        if (phit.id != 0u) return phit;
        if (blocked_below) return none;
    }
    root_h = lnv_ui_viewport_root_(ui, viewport);
    root = lnv_ui_get_node_(ui, root_h);
    if (root == NULL || !root->layout.has_arranged) return none;
    if (viewport == LNV_VIEWPORT_MAIN && ui->ime_pan_y != 0.0f) {
        point.y -= ui->ime_pan_y;
    }
    return lnv_uiev_hit_test_node_(ui, root, point);
}

LnvNode lnv_ui_hit_test(const LnvUi *ui, LnvVec2 point)
{
    LnvNode hit = lnv_uiev_hit_test_viewport_(ui, LNV_VIEWPORT_MAIN, point);
    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK) return hit;
    lnv_ui_flush_deferred_destroys_(ui->self_mut);
    if (lnv_ui_get_node_(ui, hit) == NULL) hit.id = 0u;
    return hit;
}

bool lnv_uiev_has_captured_(const LnvUi *ui, LnvNode node, uint64_t pointer_id)
{
    uint32_t i;
    for (i = 0u; i < LNV_UI_MAX_ACTIVE_POINTERS; ++i) {
        const LnvUiPointerTrack_ *tr = &ui->pointers[i];
        if (tr->active && tr->pointer_id == pointer_id && tr->capture_node.id == node.id) return true;
    }
    return false;
}

LnvResult lnv_node_capture_pointer(LnvUi *ui, LnvNode node, uint64_t pointer_id)
{
    LnvUiNode_ *n;
    LnvUiPointerTrack_ *tr;
    LnvViewportId vp;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_node_capture_pointer");
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    vp = lnv_ui_node_viewport_(ui, node);
    tr = lnv_uiev_find_pointer_(ui, vp, pointer_id, true);
    if (tr == NULL) return LNV_ERR_LIMIT_EXCEEDED;
    tr->capture_node = node;
    tr->held = true;
    return LNV_OK;
}

void lnv_ui_release_pointer(LnvUi *ui, uint64_t pointer_id)
{
    if (ui == NULL || lnv_ui_check_mutable_(ui, "lnv_ui_release_pointer") != LNV_OK) return;
    if (ui->has_in_event_viewport) {
        LnvUiPointerTrack_ *tr = lnv_uiev_find_pointer_(ui, ui->in_event_viewport, pointer_id, false);
        if (tr != NULL && !tr->touch.leaving) {
            bool had_pos = tr->has_last_pos;
            LnvVec2 last_pt = tr->last_pos;
            LnvViewportId tr_vp = tr->viewport;
            int64_t ts = ui->has_frame ? ui->frame.time_ns : 0;
            lnv_uiev_clear_pointer_(ui, tr);
            if (had_pos) {
                lnv_uiev_update_hover_(ui, lnv_uiev_hit_test_viewport_(ui, tr_vp, last_pt), ts, last_pt, NULL);
            }
        }
        return;
    }
    {
        uint32_t i;
        for (i = 0u; i < LNV_UI_MAX_ACTIVE_POINTERS; ++i) {
            if (ui->pointers[i].active && ui->pointers[i].pointer_id == pointer_id && !ui->pointers[i].touch.leaving) {
                bool had_pos = ui->pointers[i].has_last_pos;
                LnvVec2 last_pt = ui->pointers[i].last_pos;
                LnvViewportId tr_vp = ui->pointers[i].viewport;
                int64_t ts = ui->has_frame ? ui->frame.time_ns : 0;
                lnv_uiev_clear_pointer_(ui, &ui->pointers[i]);
                if (had_pos) {
                    lnv_uiev_update_hover_(ui, lnv_uiev_hit_test_viewport_(ui, tr_vp, last_pt), ts, last_pt, NULL);
                }
            }
        }
    }
}

void lnv_widget_set_text_input_ex(const LnvWidgetSelf *self, const LnvTextInputConfig *cfg)
{
    LnvTextInputConfig fwd;
    LnvViewportId vp;
    bool vp_focused = true;
    if (self == NULL || self->ui == NULL || cfg == NULL) return;
    if (lnv_context_check_thread(self->ui->ctx) != LNV_OK) return;
    if (cfg->size < sizeof(uint32_t)) return;
    if (cfg->mirror_len > LNV_TEXT_INPUT_MAX_MIRROR_BYTES) return;
    if (cfg->mirror_len > 0u && cfg->mirror_utf8 == NULL) return;

    fwd = lnv_text_input_config_default();
    {
        size_t copy_sz = (size_t)cfg->size < sizeof(fwd) ? (size_t)cfg->size : sizeof(fwd);
        memcpy(&fwd, cfg, copy_sz);
        fwd.size = (uint32_t)sizeof(fwd);
    }
    if (self->ui->ui_destroying && fwd.enabled) return;

    vp = lnv_ui_node_viewport_(self->ui, self->node);
    if (vp == LNV_VIEWPORT_MAIN) {
        vp_focused = self->ui->main_window_focused;
        if (fwd.enabled) {
            bool caret_only = (self->ui->has_main_ime_cfg &&
                               self->ui->main_ime_node.id == self->node.id &&
                               fwd.mirror_utf8 == NULL && fwd.mirror_len == 0u &&
                               fwd.revision == self->ui->main_ime_cfg.revision);
            self->ui->main_ime_wanted = true;
            self->ui->main_ime_node = self->node;
            self->ui->main_ime_caret_local = fwd.caret_dip;
            if (caret_only) {
                self->ui->main_ime_cfg.caret_dip = fwd.caret_dip;
            } else {
                self->ui->main_ime_cfg = fwd;
                self->ui->main_ime_cfg.mirror_utf8 = NULL; /* never retain borrowed pointer */
                self->ui->main_ime_cfg.mirror_len = 0u;
                self->ui->main_ime_cfg.selection_start = 0u;
                self->ui->main_ime_cfg.selection_end = 0u;
                self->ui->main_ime_cfg.composing_start = -1;
                self->ui->main_ime_cfg.composing_end = -1;
                self->ui->main_ime_has_mirror = (fwd.mirror_utf8 != NULL);
                self->ui->has_main_ime_cfg = true;
            }
        } else if (!self->ui->main_ime_wanted || self->ui->main_ime_node.id == self->node.id) {
            self->ui->main_ime_wanted = false;
            self->ui->main_ime_node.id = 0u;
            self->ui->has_main_ime_cfg = false;
            self->ui->main_ime_has_mirror = false;
        }
    } else {
        LnvUiViewport_ *slot = lnv_ui_viewport_find_(self->ui, vp);
        if (slot != NULL) {
            vp_focused = slot->window_focused;
            if (fwd.enabled) {
                slot->ime_wanted = true;
                slot->ime_node = self->node;
                slot->ime_caret_local = fwd.caret_dip;
            } else if (!slot->ime_wanted || slot->ime_node.id == self->node.id) {
                slot->ime_wanted = false;
                slot->ime_node.id = 0u;
            }
        }
    }
    if (fwd.enabled) {
        if (!vp_focused) return;
        fwd.caret_dip = lnv_uiev_seen_caret_(self->ui, self->node, vp, fwd.caret_dip);
    }
    lnv_ui_viewport_set_ime_state_ex_(self->ui, vp, &fwd);
}

void lnv_widget_set_text_input(const LnvWidgetSelf *self, bool enabled, LnvRect caret)
{
    LnvRect vp_caret = caret;
    LnvViewportId vp;
    bool vp_focused = true;
    if (self == NULL || self->ui == NULL) return;
    if (lnv_context_check_thread(self->ui->ctx) != LNV_OK) return;
    if (self->ui->ui_destroying && enabled) return;
    vp = lnv_ui_node_viewport_(self->ui, self->node);
    if (vp == LNV_VIEWPORT_MAIN) {
        vp_focused = self->ui->main_window_focused;
        if (enabled) {
            self->ui->main_ime_wanted = true;
            self->ui->main_ime_node = self->node;
            self->ui->main_ime_caret_local = caret;
            self->ui->has_main_ime_cfg = false;
            self->ui->main_ime_has_mirror = false;
        } else if (!self->ui->main_ime_wanted || self->ui->main_ime_node.id == self->node.id) {
            self->ui->main_ime_wanted = false;
            self->ui->main_ime_node.id = 0u;
            self->ui->has_main_ime_cfg = false;
            self->ui->main_ime_has_mirror = false;
        }
    } else {
        LnvUiViewport_ *slot = lnv_ui_viewport_find_(self->ui, vp);
        if (slot != NULL) {
            vp_focused = slot->window_focused;
            if (enabled) {
                slot->ime_wanted = true;
                slot->ime_node = self->node;
                slot->ime_caret_local = caret;
            } else if (!slot->ime_wanted || slot->ime_node.id == self->node.id) {
                slot->ime_wanted = false;
                slot->ime_node.id = 0u;
            }
        }
    }
    if (enabled) {
        if (!vp_focused) return;
        vp_caret = lnv_uiev_seen_caret_(self->ui, self->node, vp, vp_caret);
    }
    lnv_ui_viewport_set_ime_state_(self->ui, vp, enabled, vp_caret);
}

void lnv_uiev_resync_active_ime_rect_(LnvUi *ui, bool if_moved)
{
    uint32_t i;
    if (ui == NULL) return;
    if (ui->main_window_focused && ui->main_ime_active && ui->main_ime_wanted &&
        ui->main_ime_node.id != 0u && ui->focused_node.id == ui->main_ime_node.id) {
        const LnvUiNode_ *n = lnv_ui_get_node_(ui, ui->main_ime_node);
        if (n != NULL && n->layout.has_arranged) {
            const LnvRect vp_caret = lnv_uiev_seen_caret_(ui, ui->main_ime_node, LNV_VIEWPORT_MAIN, ui->main_ime_caret_local);
            if (if_moved && memcmp(&vp_caret, &ui->ime_caret_told, sizeof(vp_caret)) == 0) return;
            if (ui->has_main_ime_cfg && ui->host.set_text_input_ex != NULL) {
                LnvTextInputConfig caret_cfg = ui->main_ime_cfg;
                caret_cfg.caret_dip = vp_caret;
                caret_cfg.mirror_utf8 = NULL;
                caret_cfg.mirror_len = 0u;
                caret_cfg.selection_start = 0u;
                caret_cfg.selection_end = 0u;
                caret_cfg.composing_start = -1;
                caret_cfg.composing_end = -1;
                lnv_ui_viewport_set_ime_state_ex_(ui, LNV_VIEWPORT_MAIN, &caret_cfg);
            } else {
                lnv_ui_viewport_set_ime_state_(ui, LNV_VIEWPORT_MAIN, true, vp_caret);
            }
        }
    }
    for (i = 0u; i < LNV_UI_MAX_VIEWPORTS; ++i) {
        LnvUiViewport_ *slot = &ui->viewports[i];
        if (!slot->active) continue;
        if (slot->window_focused && slot->ime_active && slot->ime_wanted &&
            slot->ime_node.id != 0u && ui->focused_node.id == slot->ime_node.id) {
            const LnvUiNode_ *n = lnv_ui_get_node_(ui, slot->ime_node);
            if (n != NULL && n->layout.has_arranged) {
                const LnvRect vp_caret = lnv_uiev_seen_caret_(ui, slot->ime_node, slot->id, slot->ime_caret_local);
                if (if_moved && memcmp(&vp_caret, &ui->ime_caret_told, sizeof(vp_caret)) == 0) return;
                lnv_ui_viewport_set_ime_state_(ui, slot->id, true, vp_caret);
            }
        }
    }
}

void lnv_widget_request_timer(const LnvWidgetSelf *self, int64_t time_ns)
{
    LnvUi *ui;
    size_t i;
    LnvUiTimerEntry_ te;
    if (self == NULL || self->ui == NULL) return;
    ui = self->ui;
    if (lnv_context_check_thread(ui->ctx) != LNV_OK) return;
    if (lnv_ui_get_node_(ui, self->node) == NULL) return;
    for (i = 0u; i < ui->timers.count; ++i) {
        LnvUiTimerEntry_ *cur = LNV_VEC_AT(&ui->timers, LnvUiTimerEntry_, i);
        if (cur->node.id == self->node.id && cur->id == 0u) {
            if (time_ns < cur->deadline_ns) {
                if (ui->firing_timers && cur->deadline_ns > ui->frame.time_ns) cur->defer = true;
                cur->deadline_ns = time_ns;
            }
            return;
        }
    }
    memset(&te, 0, sizeof(te));
    te.node = self->node;
    te.deadline_ns = time_ns;
    te.id = 0u;
    te.defer = ui->firing_timers;
    (void)lnv_vec_push(&ui->timers, &te);
}

/* LNV_STATE_DISABLED is as the last update has left it: takes it from the node and from what is around it where that is enabled
 * again. False: it is still disabled. */
static bool lnv_uiev_enable_now_(LnvUi *ui, LnvNode node, uint32_t depth)
{
    LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    if (n == NULL || depth > LNV_UI_MAX_DEPTH) return false;
    if ((n->states & LNV_STATE_DISABLED) == 0u) return true;
    if (node.id != ui->root.id &&
        !lnv_uiev_enable_now_(ui, n->parent.id != 0u ? n->parent : lnv_uipop_inherit_parent_(ui, node), depth + 1u)) {
        return false;
    }
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL || (n->layout_cache.flags & LNV_UI_HOT_FLAG_ENABLED) == 0u || lnv_uistyle_command_disabled_(ui, n)) return false;
    lnv_uiev_set_managed_state_(ui, n, LNV_STATE_DISABLED, false);
    n = lnv_ui_get_node_(ui, node);
    if (n != NULL) lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_INHERIT); /* the others in it hear of it in the next update */
    return n != NULL;
}

LnvResult lnv_node_focus(LnvUi *ui, LnvNode node, LnvFocusReason reason)
{
    LnvNode old_h;
    LnvUiNode_ *new_n = NULL;
    LnvFocusEventArgs fa;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_node_focus");
    if (r != LNV_OK) return r;
    if (ui->ui_destroying) {
        if (node.id == 0u) ui->focused_node.id = 0u;
        return LNV_OK;
    }
    if (reason > LNV_FOCUS_ARROW) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_node_focus: invalid focus reason %u", (unsigned)reason);
    }

    if (node.id != 0u) {
        new_n = lnv_ui_get_node_(ui, node);
        if (new_n == NULL) return LNV_ERR_STALE_HANDLE;
        (void)lnv_uiev_enable_now_(ui, node, 0u);
        new_n = lnv_ui_get_node_(ui, node);
        if (!lnv_uiev_node_is_focusable_(ui, new_n)) {
            return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "lnv_node_focus: node is not focusable or interactable");
        }
    }

    old_h = ui->focused_node;
    if (old_h.id == node.id) {
        if (new_n != NULL) {
            bool vis = (reason == LNV_FOCUS_TAB || reason == LNV_FOCUS_ARROW);
            lnv_uiev_set_managed_state_(ui, new_n, LNV_STATE_FOCUS_VISIBLE, vis);
            lnv_ui_viewport_record_focus_(ui, node);
        }
        return LNV_OK;
    }

    {
        LnvViewportId old_vp = old_h.id != 0u ? lnv_ui_node_viewport_(ui, old_h) : ui->active_viewport;
        LnvViewportId new_vp = node.id != 0u ? lnv_ui_node_viewport_(ui, node) : ui->active_viewport;
        bool old_ime = (old_vp == LNV_VIEWPORT_MAIN)
                           ? ui->main_ime_active
                           : (lnv_ui_viewport_find_const_(ui, old_vp) != NULL &&
                              lnv_ui_viewport_find_const_(ui, old_vp)->ime_active);

        ui->last_focused_node = old_h;
        ui->focused_node = node;
        ui->ime_session_gen++;
        ui->focus_edit_version++;
        if (node.id != 0u) {
            lnv_ui_viewport_record_focus_(ui, node);
        }
        lnv_uisem_notify_focus_(ui);
        lnv_uisem_focus_moved_(ui, old_h, node);
        lnv_uiev_notify_internal_scope_change_(ui);
        fa.reason = reason;

        if (old_h.id != 0u) {
            LnvUiNode_ *on = lnv_ui_get_node_(ui, old_h);
            if (on != NULL) {
                lnv_uiev_set_managed_state_(ui, on, LNV_STATE_FOCUSED | LNV_STATE_FOCUS_VISIBLE, false);
                (void)lnv_uiev_dispatch_internal_(ui, old_h, LNV_UI_EVENT_FOCUS_LOST, LNV_ROUTING_DIRECT, 0, false,
                                                  lnv_vec2(0.0f, 0.0f), NULL, &fa);
            }
            if (old_vp == LNV_VIEWPORT_MAIN) {
                if (ui->main_ime_node.id == old_h.id) {
                    ui->main_ime_wanted = false;
                    ui->main_ime_node.id = 0u;
                }
            } else {
                LnvUiViewport_ *os = lnv_ui_viewport_find_(ui, old_vp);
                if (os != NULL && os->ime_node.id == old_h.id) {
                    os->ime_wanted = false;
                    os->ime_node.id = 0u;
                }
            }
            /* If focus left an editable control and no control in old_vp still wants IME
               (e.g. FOCUS_LOST did not re-entrantly focus another IME control in old_vp),
               ensure IME is turned off cleanly (RFC-0023 §2.7.1 #5). When focus moves within
               the same viewport without re-entrancy, let the incoming control's FOCUS_GAINED
               update IME seamlessly without an extra off/on toggle. */
            if (old_ime && (ui->focused_node.id != node.id || node.id == 0u || new_vp != old_vp)) {
                bool still_wanted = (old_vp == LNV_VIEWPORT_MAIN)
                                        ? ui->main_ime_wanted
                                        : (lnv_ui_viewport_find_const_(ui, old_vp) != NULL &&
                                           lnv_ui_viewport_find_const_(ui, old_vp)->ime_wanted);
                bool still_ime = (old_vp == LNV_VIEWPORT_MAIN)
                                     ? ui->main_ime_active
                                     : (lnv_ui_viewport_find_const_(ui, old_vp) != NULL &&
                                        lnv_ui_viewport_find_const_(ui, old_vp)->ime_active);
                if (!still_wanted && still_ime) {
                    lnv_ui_viewport_set_ime_state_(ui, old_vp, false, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
                }
            }
        }
        if (node.id != 0u) {
            LnvUiNode_ *nn = lnv_ui_get_node_(ui, node);
            if (nn != NULL && ui->focused_node.id == node.id) {
                LnvStates bits = LNV_STATE_FOCUSED;
                if (reason == LNV_FOCUS_TAB || reason == LNV_FOCUS_ARROW) bits |= LNV_STATE_FOCUS_VISIBLE;
                lnv_uiev_set_managed_state_(ui, nn, LNV_STATE_FOCUSED | LNV_STATE_FOCUS_VISIBLE, false);
                lnv_uiev_set_managed_state_(ui, nn, bits, true);
                (void)lnv_uiev_dispatch_internal_(ui, node, LNV_UI_EVENT_FOCUS_GAINED, LNV_ROUTING_DIRECT, 0, false,
                                                  lnv_vec2(0.0f, 0.0f), NULL, &fa);
            }
        }
    }
    return LNV_OK;
}

LnvNode lnv_ui_focused(const LnvUi *ui)
{
    LnvNode none = {0u};
    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK) return none;
    return lnv_ui_get_node_(ui, ui->focused_node) != NULL ? ui->focused_node : none;
}

static bool lnv_uiev_focus_and_reveal_(LnvUi *ui, LnvNode h, LnvFocusReason reason)
{
    if (lnv_node_focus(ui, h, reason) != LNV_OK) return false;
    if (ui->focused_node.id == h.id) (void)lnv_node_scroll_into_view(ui, h, false);
    return true;
}

bool lnv_ui_move_focus(LnvUi *ui, LnvFocusMove move)
{
    LnvNode scope_h;
    uint32_t doc_counter = 0u;
    size_t i, j, cnt;

    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK) return false;
    if (lnv_ui_is_read_only_(ui)) return false;

    scope_h = lnv_uiev_find_focus_scope_(
        ui, ui->focused_node.id != 0u ? ui->focused_node : lnv_ui_viewport_root_(ui, ui->active_viewport));
    ui->ev_focus_scratch.count = 0u;
    lnv_uiev_collect_focusables_rec_(ui, scope_h, move >= LNV_FOCUS_LEFT, &doc_counter);
    cnt = ui->ev_focus_scratch.count;
    if (cnt == 0u) return false;

    if (move == LNV_FOCUS_NEXT || move == LNV_FOCUS_PREV) {
        size_t cur_idx = cnt;
        size_t target_idx;
        /* Insertion sort by RFC-0011 §7.3 Tab order (tabIndex > 0 ascending, then 0 in doc order). */
        for (i = 1u; i < cnt; ++i) {
            LnvUiFocusCand_ key = *LNV_VEC_AT(&ui->ev_focus_scratch, LnvUiFocusCand_, i);
            j = i;
            while (j > 0u && lnv_uiev_focus_cand_less_(&key, LNV_VEC_AT(&ui->ev_focus_scratch, LnvUiFocusCand_, j - 1u))) {
                *LNV_VEC_AT(&ui->ev_focus_scratch, LnvUiFocusCand_, j) =
                    *LNV_VEC_AT(&ui->ev_focus_scratch, LnvUiFocusCand_, j - 1u);
                j--;
            }
            *LNV_VEC_AT(&ui->ev_focus_scratch, LnvUiFocusCand_, j) = key;
        }
        for (i = 0u; i < cnt; ++i) {
            if (LNV_VEC_AT(&ui->ev_focus_scratch, LnvUiFocusCand_, i)->node.id == ui->focused_node.id) {
                cur_idx = i;
                break;
            }
        }
        if (cur_idx == cnt) {
            target_idx = (move == LNV_FOCUS_NEXT) ? 0u : (cnt - 1u);
        } else if (move == LNV_FOCUS_NEXT) {
            target_idx = (cur_idx + 1u) % cnt;
        } else {
            target_idx = (cur_idx == 0u) ? (cnt - 1u) : (cur_idx - 1u);
        }
        {
            LnvNode next_h = LNV_VEC_AT(&ui->ev_focus_scratch, LnvUiFocusCand_, target_idx)->node;
            return lnv_uiev_focus_and_reveal_(ui, next_h, LNV_FOCUS_TAB);
        }
    }

    /* Directional geometric focus move (LEFT / RIGHT / UP / DOWN). */
    if (ui->focused_node.id == 0u) {
        LnvNode first_h = LNV_VEC_AT(&ui->ev_focus_scratch, LnvUiFocusCand_, 0u)->node;
        return lnv_uiev_focus_and_reveal_(ui, first_h, LNV_FOCUS_ARROW);
    }
    {
        const LnvUiNode_ *cur = lnv_ui_get_node_(ui, ui->focused_node);
        const LnvRect laid = lnv_node_window_bounds(ui, ui->focused_node);
        const LnvRect cur_wb = cur != NULL ? lnv_uiev_seen_box_(ui, cur, laid) : laid;   /* the arrows go by what is seen */
        float cx = cur_wb.x + cur_wb.w * 0.5f;
        float cy = cur_wb.y + cur_wb.h * 0.5f;
        LnvNode best_h = {0u};
        float best_score = INFINITY;

        for (i = 0u; i < cnt; ++i) {
            const LnvUiFocusCand_ *c = LNV_VEC_AT(&ui->ev_focus_scratch, LnvUiFocusCand_, i);
            const LnvUiNode_ *cn = lnv_ui_get_node_(ui, c->node);
            float tx, ty, dx, dy, primary, secondary, score;
            LnvRect wb;
            if (cn == NULL || c->node.id == ui->focused_node.id) continue;
            wb = lnv_uiev_seen_box_(ui, cn, c->wb);
            tx = wb.x + wb.w * 0.5f;
            ty = wb.y + wb.h * 0.5f;
            dx = tx - cx;
            dy = ty - cy;
            if (move == LNV_FOCUS_LEFT) {
                if (dx >= -1e-3f) continue;
                primary = -dx;
                secondary = fabsf(dy);
            } else if (move == LNV_FOCUS_RIGHT) {
                if (dx <= 1e-3f) continue;
                primary = dx;
                secondary = fabsf(dy);
            } else if (move == LNV_FOCUS_UP) {
                if (dy >= -1e-3f) continue;
                primary = -dy;
                secondary = fabsf(dx);
            } else if (move == LNV_FOCUS_DOWN) {
                if (dy <= 1e-3f) continue;
                primary = dy;
                secondary = fabsf(dx);
            } else {
                return false;
            }
            score = primary * primary + secondary * secondary * 4.0f;
            if (score < best_score) {
                best_score = score;
                best_h = c->node;
            }
        }
        if (best_h.id != 0u) {
            return lnv_uiev_focus_and_reveal_(ui, best_h, LNV_FOCUS_ARROW);
        }
    }
    return false;
}

static int lnv_uiev_cmd_enum_cmp_(const void *a, const void *b)
{
    typedef struct { uint64_t seq; LnvCommand h; } Pair;
    const Pair *pa = (const Pair *)a;
    const Pair *pb = (const Pair *)b;
    if (pa->seq != pb->seq) return pa->seq < pb->seq ? -1 : 1;
    return 0;
}

static uint64_t lnv_uiev_cmd_hash_str_(const char *s)
{
    uint64_t h = 14695981039346656037ULL;
    const unsigned char *p = (const unsigned char *)s;
    while (*p != 0u) {
        h ^= (uint64_t)(*p++);
        h *= 1099511628211ULL;
    }
    return h;
}

static LnvResult lnv_uiev_cmd_hash_ensure_(LnvUi *ui)
{
    uint32_t new_cap;
    uint64_t *nb;
    uint32_t i;
    if (ui->cmd_name_bucket_cap != 0u && ((uint64_t)(ui->cmd_live_count + 1u) * 2u) <= (uint64_t)ui->cmd_name_bucket_cap) {
        return LNV_OK;
    }
    new_cap = (ui->cmd_name_bucket_cap == 0u) ? 32u : ui->cmd_name_bucket_cap * 2u;
    nb = (uint64_t *)lnv_alloc_array(ui->alloc, new_cap, sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    if (nb == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(nb, 0, (size_t)new_cap * sizeof(uint64_t));
    if (ui->cmd_name_buckets != NULL) {
        uint32_t mask = new_cap - 1u;
        for (i = 0u; i < ui->cmd_name_bucket_cap; ++i) {
            uint64_t raw = ui->cmd_name_buckets[i];
            while (raw != 0u) {
                LnvUiCmdEntry_ *ce = (LnvUiCmdEntry_ *)lnv_handle_table_get(&ui->commands, raw);
                uint64_t next;
                uint32_t b;
                if (ce == NULL) break;
                next = ce->next_in_bucket;
                b = (uint32_t)(ce->name_hash & (uint64_t)mask);
                ce->next_in_bucket = nb[b];
                nb[b] = raw;
                raw = next;
            }
        }
        lnv_free(ui->alloc, ui->cmd_name_buckets, (size_t)ui->cmd_name_bucket_cap * sizeof(uint64_t),
                 LNV_ALIGNOF(uint64_t));
    }
    ui->cmd_name_buckets = nb;
    ui->cmd_name_bucket_cap = new_cap;
    return LNV_OK;
}

static void lnv_uiev_cmd_hash_insert_(LnvUi *ui, uint64_t raw, LnvUiCmdEntry_ *ce)
{
    uint32_t b = (uint32_t)(ce->name_hash & (uint64_t)(ui->cmd_name_bucket_cap - 1u));
    ce->next_in_bucket = ui->cmd_name_buckets[b];
    ui->cmd_name_buckets[b] = raw;
}

static void lnv_uiev_cmd_hash_remove_(LnvUi *ui, uint64_t raw, uint64_t hash)
{
    uint32_t b;
    uint64_t cur, prev = 0u;
    if (ui->cmd_name_buckets == NULL || ui->cmd_name_bucket_cap == 0u) return;
    b = (uint32_t)(hash & (uint64_t)(ui->cmd_name_bucket_cap - 1u));
    cur = ui->cmd_name_buckets[b];
    while (cur != 0u) {
        LnvUiCmdEntry_ *ce = (LnvUiCmdEntry_ *)lnv_handle_table_get(&ui->commands, cur);
        if (ce == NULL) break;
        if (cur == raw) {
            if (prev == 0u) {
                ui->cmd_name_buckets[b] = ce->next_in_bucket;
            } else {
                LnvUiCmdEntry_ *pce = (LnvUiCmdEntry_ *)lnv_handle_table_get(&ui->commands, prev);
                if (pce != NULL) pce->next_in_bucket = ce->next_in_bucket;
            }
            ce->next_in_bucket = 0u;
            return;
        }
        prev = cur;
        cur = ce->next_in_bucket;
    }
}

LnvResult lnv_ui_command_create(LnvUi *ui, const LnvCommandDesc *desc, LnvCommand *out_command)
{
    uint64_t raw = 0u, name_hash = 0u;
    LnvUiCmdEntry_ *ce = NULL;
    LnvShortcut sc2;
    const char *icon_s = NULL;
    const char *radio_s = NULL;
    const char *cat_s = NULL;
    bool checkable = false;
    bool checked = false;
    size_t nlen;
    LnvVec radio_unchecked;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL && desc != NULL && out_command != NULL);
    out_command->id = 0u;
    sc2.key = LNV_KEY_UNKNOWN;
    sc2.mods = 0u;
    r = lnv_ui_check_mutable_(ui, "lnv_ui_command_create");
    if (r != LNV_OK) return r;
    if (desc->size < offsetof(LnvCommandDesc, shortcut_second) || desc->name == NULL || desc->name[0] == '\0' ||
        desc->execute == NULL) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_command_create: invalid desc/name/execute");
    }
    r = lnv_uiev_validate_cmd_str_(ui, desc->name, 1u, LNV_UI_MAX_COMMAND_STR_BYTES, "name");
    if (r != LNV_OK) return r;
    nlen = strlen(desc->name);
    if (desc->label != NULL) {
        r = lnv_uiev_validate_cmd_str_(ui, desc->label, 0u, LNV_UI_MAX_COMMAND_STR_BYTES, "label");
        if (r != LNV_OK) return r;
    }
    if (LNV_DESC_HAS(desc, LnvCommandDesc, shortcut_second)) sc2 = desc->shortcut_second;
    if (LNV_DESC_HAS(desc, LnvCommandDesc, icon_name)) icon_s = desc->icon_name;
    if (LNV_DESC_HAS(desc, LnvCommandDesc, checkable)) checkable = desc->checkable;
    if (LNV_DESC_HAS(desc, LnvCommandDesc, checked)) checked = desc->checked;
    if (LNV_DESC_HAS(desc, LnvCommandDesc, radio_group)) radio_s = desc->radio_group;
    if (LNV_DESC_HAS(desc, LnvCommandDesc, category)) cat_s = desc->category;
    if (icon_s != NULL && icon_s[0] == '\0') icon_s = NULL;
    if (radio_s != NULL && radio_s[0] == '\0') radio_s = NULL;
    if (cat_s != NULL && cat_s[0] == '\0') cat_s = NULL;

    if (sc2.key != LNV_KEY_UNKNOWN && desc->shortcut.key == LNV_KEY_UNKNOWN) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                            "lnv_ui_command_create: shortcut_second requires shortcut.key");
    }
    if (radio_s != NULL && !checkable) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                            "lnv_ui_command_create: radio_group requires checkable=true");
    }
    if (icon_s != NULL) {
        r = lnv_uiev_validate_cmd_str_(ui, icon_s, 1u, 128u, "icon_name");
        if (r != LNV_OK) return r;
    }
    if (radio_s != NULL) {
        r = lnv_uiev_validate_cmd_str_(ui, radio_s, 1u, 128u, "radio_group");
        if (r != LNV_OK) return r;
    }
    if (cat_s != NULL) {
        r = lnv_uiev_validate_cmd_str_(ui, cat_s, 1u, 128u, "category");
        if (r != LNV_OK) return r;
    }
    if (desc->scope.id != 0u && lnv_ui_get_node_(ui, desc->scope) == NULL) {
        return LNV_ERR_STALE_HANDLE;
    }

    /* Name must be unique within its scope (RFC-0011 §7.4) and total <= LNV_UI_MAX_COMMANDS (RFC-0028 §1.2). */
    name_hash = lnv_uiev_cmd_hash_str_(desc->name);
    if (ui->cmd_name_buckets != NULL && ui->cmd_name_bucket_cap != 0u) {
        uint64_t hraw = ui->cmd_name_buckets[(uint32_t)(name_hash & (uint64_t)(ui->cmd_name_bucket_cap - 1u))];
        while (hraw != 0u) {
            const LnvUiCmdEntry_ *ex = (const LnvUiCmdEntry_ *)lnv_handle_table_get(&ui->commands, hraw);
            if (ex == NULL) break;
            if (!ex->destroying && ex->name_hash == name_hash && ex->scope.id == desc->scope.id &&
                strcmp(ex->name, desc->name) == 0) {
                return lnv_ui_fail_(ui, LNV_ERR_ALREADY_EXISTS, "lnv_ui_command_create: command '%s' already exists in scope",
                                    desc->name);
            }
            hraw = ex->next_in_bucket;
        }
    }
    if (ui->cmd_live_count >= LNV_UI_MAX_COMMANDS) {
        return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "lnv_ui_command_create: max commands (%u) reached",
                            (unsigned)LNV_UI_MAX_COMMANDS);
    }
    r = lnv_uiev_cmd_hash_ensure_(ui);
    if (r != LNV_OK) return r;

    r = lnv_handle_table_create(&ui->commands, &raw, (void **)&ce);
    if (r != LNV_OK) return r;
    memset(ce, 0, sizeof(*ce));
    ce->name = lnv_uival_strdup_(ui->alloc, desc->name, nlen);
    if (ce->name == NULL) goto oom;
    if (desc->label != NULL) {
        ce->label = lnv_uival_strdup_(ui->alloc, desc->label, strlen(desc->label));
        if (ce->label == NULL) goto oom;
    }
    if (icon_s != NULL) {
        ce->icon_name = lnv_uival_strdup_(ui->alloc, icon_s, strlen(icon_s));
        if (ce->icon_name == NULL) goto oom;
    }
    if (radio_s != NULL) {
        ce->radio_group = lnv_uival_strdup_(ui->alloc, radio_s, strlen(radio_s));
        if (ce->radio_group == NULL) goto oom;
    }
    if (cat_s != NULL) {
        ce->category = lnv_uival_strdup_(ui->alloc, cat_s, strlen(cat_s));
        if (ce->category == NULL) goto oom;
    }
    ce->self_handle.id = lnv_uiev_encode_cmd_(ui, raw);
    ce->reg_seq = ui->next_cmd_reg_seq++;
    ce->name_hash = name_hash;
    ce->shortcut = desc->shortcut;
    ce->shortcut_second = sc2;
    ce->scope = desc->scope;
    ce->execute = desc->execute;
    ce->user = desc->user;
    ce->enabled = true;
    ce->checkable = checkable;
    ce->checked = checkable ? checked : false;
    lnv_uiev_cmd_hash_insert_(ui, raw, ce);
    ui->cmd_live_count++;
    *out_command = ce->self_handle;

    lnv_vec_init(&radio_unchecked, ui->alloc, sizeof(LnvCommand), LNV_ALIGNOF(LnvCommand));
    if (ce->checkable && ce->checked && ce->radio_group != NULL) {
        uint32_t rc = 0u;
        uint64_t rraw = 0u;
        void *rp = NULL;
        while (lnv_handle_table_next(&ui->commands, &rc, &rraw, &rp)) {
            LnvUiCmdEntry_ *sib = (LnvUiCmdEntry_ *)rp;
            if (sib->destroying || sib->self_handle.id == ce->self_handle.id) continue;
            if (sib->scope.id == ce->scope.id && sib->radio_group != NULL &&
                strcmp(sib->radio_group, ce->radio_group) == 0 && sib->checked) {
                sib->checked = false;
                (void)lnv_vec_push(&radio_unchecked, &sib->self_handle);
            }
        }
    }
    lnv_ui_keymap_mark_dirty_(ui);
    {
        size_t ui_i;
        LnvCommand new_h = ce->self_handle;
        for (ui_i = 0u; ui_i < radio_unchecked.count; ++ui_i) {
            lnv_uiev_notify_cmd_change_(ui, *LNV_VEC_AT(&radio_unchecked, LnvCommand, ui_i),
                                        LNV_COMMAND_CHANGE_CHECKED);
        }
        lnv_vec_destroy(&radio_unchecked);
        lnv_uiev_notify_cmd_change_(ui, new_h, LNV_COMMAND_CHANGE_CREATED);
    }
    return LNV_OK;

oom:
    lnv_uiev_free_cmd_strings_(ui, ce);
    (void)lnv_handle_table_release(&ui->commands, raw);
    return LNV_ERR_OUT_OF_MEMORY;
}

void lnv_ui_command_destroy(LnvUi *ui, LnvCommand command)
{
    uint64_t raw;
    LnvUiCmdEntry_ *ce;
    if (ui == NULL || command.id == 0u) return;
    if (lnv_ui_check_mutable_(ui, "lnv_ui_command_destroy") != LNV_OK) return;
    raw = lnv_uiev_decode_cmd_(ui, command.id);
    if (raw == 0u) return;
    ce = (LnvUiCmdEntry_ *)lnv_handle_table_get(&ui->commands, raw);
    if (ce == NULL || ce->destroying) return;
    /* Emit DESTROYED while get_info can still read this entry (RFC-0028 §1.3).
     * Remove from the name index immediately so listeners creating a replacement in the same scope succeed. */
    ce->destroying = true;
    lnv_uiev_cmd_hash_remove_(ui, raw, ce->name_hash);
    if (ui->cmd_live_count > 0u) ui->cmd_live_count--;
    lnv_uiev_notify_cmd_change_(ui, command, LNV_COMMAND_CHANGE_DESTROYED);
    ce = (LnvUiCmdEntry_ *)lnv_handle_table_get(&ui->commands, raw);
    if (ce != NULL) {
        lnv_uiev_free_cmd_strings_(ui, ce);
        (void)lnv_handle_table_release(&ui->commands, raw);
    }
    lnv_ui_keymap_mark_dirty_(ui);
    lnv_uistyle_mark_all_dirty_(ui);
}

void lnv_ui_command_set_enabled(LnvUi *ui, LnvCommand command, bool enabled)
{
    LnvUiCmdEntry_ *ce;
    if (ui == NULL || command.id == 0u) return;
    if (lnv_ui_check_mutable_(ui, "lnv_ui_command_set_enabled") != LNV_OK) return;
    ce = lnv_uiev_get_cmd_(ui, command);
    if (ce == NULL || ce->destroying || ce->enabled == enabled) return;
    ce->enabled = enabled;
    /* Any control bound to this command must update LNV_STATE_DISABLED on next update (RFC-0011 §7.4). */
    lnv_uistyle_mark_all_dirty_(ui);
    lnv_uiev_notify_cmd_change_(ui, command, LNV_COMMAND_CHANGE_ENABLED);
}

bool lnv_ui_command_is_enabled(const LnvUi *ui, LnvCommand command)
{
    const LnvUiCmdEntry_ *ce;
    if (ui == NULL || command.id == 0u) return false;
    if (lnv_context_check_thread(ui->ctx) != LNV_OK) return false;
    ce = lnv_uiev_get_cmd_(ui, command);
    return ce != NULL && !ce->destroying && ce->enabled;
}

LnvResult lnv_ui_command_set_checked(LnvUi *ui, LnvCommand command, bool checked)
{
    LnvUiCmdEntry_ *ce;
    LnvVec unchecked;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_command_set_checked");
    if (r != LNV_OK) return r;
    ce = lnv_uiev_get_cmd_(ui, command);
    if (ce == NULL || ce->destroying) return LNV_ERR_STALE_HANDLE;
    if (!ce->checkable) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "lnv_ui_command_set_checked: command is not checkable");
    }
    if (ce->checked == checked) return LNV_OK;

    lnv_vec_init(&unchecked, ui->alloc, sizeof(LnvCommand), LNV_ALIGNOF(LnvCommand));
    if (checked && ce->radio_group != NULL) {
        uint32_t cursor = 0u;
        uint64_t raw = 0u;
        void *payload = NULL;
        while (lnv_handle_table_next(&ui->commands, &cursor, &raw, &payload)) {
            LnvUiCmdEntry_ *sib = (LnvUiCmdEntry_ *)payload;
            if (sib->destroying || sib->self_handle.id == command.id) continue;
            if (sib->scope.id == ce->scope.id && sib->radio_group != NULL &&
                strcmp(sib->radio_group, ce->radio_group) == 0 && sib->checked) {
                sib->checked = false;
                (void)lnv_vec_push(&unchecked, &sib->self_handle);
            }
        }
    }
    ce->checked = checked;
    lnv_uistyle_mark_subtree_dirty_(ui, ui->root);
    {
        size_t i;
        for (i = 0u; i < unchecked.count; ++i) {
            lnv_uiev_notify_cmd_change_(ui, *LNV_VEC_AT(&unchecked, LnvCommand, i), LNV_COMMAND_CHANGE_CHECKED);
        }
    }
    lnv_vec_destroy(&unchecked);
    lnv_uiev_notify_cmd_change_(ui, command, LNV_COMMAND_CHANGE_CHECKED);
    return LNV_OK;
}

bool lnv_ui_command_is_checked(const LnvUi *ui, LnvCommand command)
{
    const LnvUiCmdEntry_ *ce;
    if (ui == NULL || command.id == 0u) return false;
    if (lnv_context_check_thread(ui->ctx) != LNV_OK) return false;
    ce = lnv_uiev_get_cmd_(ui, command);
    return ce != NULL && !ce->destroying && ce->checkable && ce->checked;
}

LnvResult lnv_ui_command_set_label(LnvUi *ui, LnvCommand command, const char *label_utf8)
{
    LnvUiCmdEntry_ *ce;
    char *copy;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && label_utf8 != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_command_set_label");
    if (r != LNV_OK) return r;
    ce = lnv_uiev_get_cmd_(ui, command);
    if (ce == NULL || ce->destroying) return LNV_ERR_STALE_HANDLE;
    r = lnv_uiev_validate_cmd_str_(ui, label_utf8, 0u, LNV_UI_MAX_COMMAND_STR_BYTES, "label");
    if (r != LNV_OK) return r;
    copy = lnv_uival_strdup_(ui->alloc, label_utf8, strlen(label_utf8));
    if (copy == NULL) return LNV_ERR_OUT_OF_MEMORY;
    lnv_uival_strfree_(ui->alloc, ce->label);
    ce->label = copy;
    lnv_uistyle_mark_subtree_dirty_(ui, ui->root);
    lnv_uiev_notify_cmd_change_(ui, command, LNV_COMMAND_CHANGE_LABEL);
    return LNV_OK;
}

LnvResult lnv_ui_command_set_icon(LnvUi *ui, LnvCommand command, const char *icon_name)
{
    LnvUiCmdEntry_ *ce;
    char *copy = NULL;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_command_set_icon");
    if (r != LNV_OK) return r;
    ce = lnv_uiev_get_cmd_(ui, command);
    if (ce == NULL || ce->destroying) return LNV_ERR_STALE_HANDLE;
    if (icon_name != NULL && icon_name[0] != '\0') {
        r = lnv_uiev_validate_cmd_str_(ui, icon_name, 1u, 128u, "icon_name");
        if (r != LNV_OK) return r;
        copy = lnv_uival_strdup_(ui->alloc, icon_name, strlen(icon_name));
        if (copy == NULL) return LNV_ERR_OUT_OF_MEMORY;
    }
    lnv_uival_strfree_(ui->alloc, ce->icon_name);
    ce->icon_name = copy;
    lnv_uistyle_mark_subtree_dirty_(ui, ui->root);
    lnv_uiev_notify_cmd_change_(ui, command, LNV_COMMAND_CHANGE_ICON);
    return LNV_OK;
}

LnvResult lnv_ui_command_get_info(const LnvUi *ui, LnvCommand command, LnvCommandInfo *out_info)
{
    const LnvUiCmdEntry_ *ce;
    LnvCommandInfo tmp;
    uint32_t out_sz;
    size_t copy_sz;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && out_info != NULL);
    r = lnv_ui_enter_(ui, "lnv_ui_command_get_info");
    if (r != LNV_OK) return r;
    if (out_info->size < (uint32_t)sizeof(uint32_t)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_command_get_info: out_info->size too small");
    }
    ce = lnv_uiev_get_cmd_(ui, command);
    if (ce == NULL) return LNV_ERR_STALE_HANDLE;
    tmp = lnv_command_info_default();
    tmp.handle = ce->self_handle;
    tmp.name = ce->name;
    tmp.label = ce->label != NULL ? ce->label : "";
    tmp.icon_name = ce->icon_name;
    tmp.radio_group = ce->radio_group;
    tmp.category = ce->category;
    tmp.scope = ce->scope;
    tmp.default_first = ce->shortcut;
    tmp.default_second = ce->shortcut_second;
    tmp.enabled = ce->enabled;
    tmp.checkable = ce->checkable;
    tmp.checked = ce->checkable && ce->checked;
    out_sz = out_info->size;
    copy_sz = (size_t)out_sz < sizeof(tmp) ? (size_t)out_sz : sizeof(tmp);
    memcpy(out_info, &tmp, copy_sz);
    out_info->size = out_sz;
    return LNV_OK;
}

uint32_t lnv_ui_command_count(const LnvUi *ui)
{
    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK) return 0u;
    return ui->cmd_live_count;
}

LnvResult lnv_ui_command_enumerate(const LnvUi *ui, LnvCommand *out_commands, uint32_t cap, uint32_t *out_total)
{
    typedef struct { uint64_t seq; LnvCommand h; } Pair;
    LnvVec pairs;
    uint32_t cursor = 0u;
    uint64_t raw = 0u;
    void *payload = NULL;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL && out_total != NULL);
    *out_total = 0u;
    if (out_commands == NULL && cap > 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_ui_enter_(ui, "lnv_ui_command_enumerate");
    if (r != LNV_OK) return r;

    lnv_vec_init(&pairs, ui->alloc, sizeof(Pair), LNV_ALIGNOF(Pair));
    while (lnv_handle_table_next(&ui->commands, &cursor, &raw, &payload)) {
        const LnvUiCmdEntry_ *ce = (const LnvUiCmdEntry_ *)payload;
        Pair p;
        if (ce->destroying) continue;
        p.seq = ce->reg_seq;
        p.h = ce->self_handle;
        r = lnv_vec_push(&pairs, &p);
        if (r != LNV_OK) {
            lnv_vec_destroy(&pairs);
            return r;
        }
    }
    if (pairs.count > 1u) {
        qsort(pairs.data, pairs.count, sizeof(Pair), lnv_uiev_cmd_enum_cmp_);
    }
    *out_total = (uint32_t)pairs.count;
    if (out_commands != NULL && cap > 0u) {
        uint32_t take = (uint32_t)pairs.count < cap ? (uint32_t)pairs.count : cap;
        uint32_t i;
        for (i = 0u; i < take; ++i) {
            out_commands[i] = LNV_VEC_AT(&pairs, Pair, i)->h;
        }
    }
    lnv_vec_destroy(&pairs);
    return LNV_OK;
}

LnvResult lnv_uiev_add_internal_cmd_listener_(LnvUi *ui, LnvUiInternalCmdListenerFn_ fn, void *user,
                                              uint64_t *out_id)
{
    LnvUiCmdListenerEntry_ e;
    LnvResult r;
    if (ui == NULL || fn == NULL || out_id == NULL) return LNV_ERR_INVALID_ARGUMENT;
    *out_id = 0u;
    e.id = ui->next_internal_cmd_listener_id++;
    if (e.id == 0u) e.id = ui->next_internal_cmd_listener_id++;
    e.fn = fn;
    e.user = user;
    e.removed = false;
    r = lnv_vec_push(&ui->internal_cmd_listeners, &e);
    if (r != LNV_OK) return r;
    *out_id = e.id;
    return LNV_OK;
}

void lnv_uiev_remove_internal_cmd_listener_(LnvUi *ui, uint64_t id)
{
    size_t i;
    if (ui == NULL || id == 0u) return;
    for (i = 0u; i < ui->internal_cmd_listeners.count; ++i) {
        LnvUiCmdListenerEntry_ *e = LNV_VEC_AT(&ui->internal_cmd_listeners, LnvUiCmdListenerEntry_, i);
        if (e->id == id && !e->removed) {
            e->removed = true;
            break;
        }
    }
    if (ui->internal_cmd_listener_dispatch_depth == 0u) {
        lnv_uiev_compact_cmd_listener_vec_(&ui->internal_cmd_listeners);
    }
}

bool lnv_uiev_find_any_command_(const LnvUi *ui, const char *name, LnvCommand *out_command)
{
    uint64_t h, raw, first = UINT64_MAX;
    if (out_command != NULL) out_command->id = 0u;
    if (ui == NULL || name == NULL || name[0] == '\0' || out_command == NULL ||
        ui->cmd_name_buckets == NULL || ui->cmd_name_bucket_cap == 0u) {
        return false;
    }
    h = lnv_uiev_cmd_hash_str_(name);
    raw = ui->cmd_name_buckets[(uint32_t)(h & (uint64_t)(ui->cmd_name_bucket_cap - 1u))];
    while (raw != 0u) {
        const LnvUiCmdEntry_ *ce = (const LnvUiCmdEntry_ *)lnv_handle_table_get(&ui->commands, raw);
        if (ce == NULL) break;
        /* The one that was registered first: the order of a bucket changes when the table grows. */
        if (!ce->destroying && ce->reg_seq < first && ce->name_hash == h && ce->name != NULL &&
            strcmp(ce->name, name) == 0) {
            out_command->id = lnv_uiev_encode_cmd_(ui, raw);
            first = ce->reg_seq;
        }
        raw = ce->next_in_bucket;
    }
    return out_command->id != 0u;
}

LnvResult lnv_uiev_collect_commands_by_name_(const LnvUi *ui, const char *name, LnvVec *out_handles)
{
    uint64_t h, raw;
    if (ui == NULL || name == NULL || name[0] == '\0' || out_handles == NULL ||
        ui->cmd_name_buckets == NULL || ui->cmd_name_bucket_cap == 0u) {
        return LNV_OK;
    }
    h = lnv_uiev_cmd_hash_str_(name);
    raw = ui->cmd_name_buckets[(uint32_t)(h & (uint64_t)(ui->cmd_name_bucket_cap - 1u))];
    while (raw != 0u) {
        const LnvUiCmdEntry_ *ce = (const LnvUiCmdEntry_ *)lnv_handle_table_get(&ui->commands, raw);
        if (ce == NULL) break;
        if (!ce->destroying && ce->name_hash == h && ce->name != NULL && strcmp(ce->name, name) == 0) {
            LnvResult r = lnv_vec_push(out_handles, &ce->self_handle);
            if (r != LNV_OK) return r;
        }
        raw = ce->next_in_bucket;
    }
    return LNV_OK;
}

LnvResult lnv_ui_command_add_listener(LnvUi *ui, LnvCommandListenerFn fn, void *user, LnvCommandListenerId *out_id)
{
    uint32_t live = 0u;
    size_t i;
    LnvUiCmdListenerEntry_ e;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && fn != NULL && out_id != NULL);
    *out_id = 0u;
    r = lnv_ui_check_mutable_(ui, "lnv_ui_command_add_listener");
    if (r != LNV_OK) return r;
    for (i = 0u; i < ui->cmd_listeners.count; ++i) {
        if (!LNV_VEC_AT(&ui->cmd_listeners, LnvUiCmdListenerEntry_, i)->removed) live++;
    }
    if (live >= LNV_UI_MAX_COMMAND_LISTENERS) {
        return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "lnv_ui_command_add_listener: max listeners (%u) reached",
                            (unsigned)LNV_UI_MAX_COMMAND_LISTENERS);
    }
    e.id = ui->next_cmd_listener_id++;
    if (e.id == 0u) e.id = ui->next_cmd_listener_id++;
    e.fn = fn;
    e.user = user;
    e.removed = false;
    r = lnv_vec_push(&ui->cmd_listeners, &e);
    if (r != LNV_OK) return r;
    *out_id = e.id;
    return LNV_OK;
}

void lnv_ui_command_remove_listener(LnvUi *ui, LnvCommandListenerId id)
{
    size_t i;
    if (ui == NULL || id == 0u) return;
    if (lnv_context_check_thread(ui->ctx) != LNV_OK) return;
    for (i = 0u; i < ui->cmd_listeners.count; ++i) {
        LnvUiCmdListenerEntry_ *e = LNV_VEC_AT(&ui->cmd_listeners, LnvUiCmdListenerEntry_, i);
        if (e->id == id && !e->removed) {
            e->removed = true;
            break;
        }
    }
    if (ui->cmd_listener_dispatch_depth == 0u) {
        lnv_uiev_compact_cmd_listeners_(ui);
    }
}

LnvResult lnv_ui_command_execute(LnvUi *ui, LnvCommand command)
{
    LnvUiCmdEntry_ *ce;
    LnvCommandFn fn;
    void *user;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_command_execute");
    if (r != LNV_OK) return r;
    ce = lnv_uiev_get_cmd_(ui, command);
    if (ce == NULL || ce->destroying) return LNV_ERR_STALE_HANDLE;
    if (!ce->enabled) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "lnv_ui_command_execute: command '%s' is disabled", ce->name);
    }
    fn = ce->execute;
    user = ce->user;
    ui->callback_depth++;
    fn(ui, command, user);
    ui->callback_depth--;
    lnv_ui_flush_deferred_destroys_(ui);
    return LNV_OK;
}

uint64_t lnv_ui_command_place_(const LnvUi *ui, LnvNode focus)
{
    /* Without a focus the keys go by the root, and lnv_ui_find_command only by the commands of the whole window. */
    uint64_t h = focus.id != 0u ? 14695981039346656037ull : 1ull, raw = 0u;
    LnvNode at = focus.id != 0u ? focus : lnv_ui_viewport_root_(ui, ui->active_viewport);
    const LnvUiNode_ *n;
    void *payload = NULL;
    for (; (n = lnv_ui_get_node_(ui, at)) != NULL; at = n->parent) {
        uint32_t cursor = 0u;
        while (lnv_handle_table_next(&ui->commands, &cursor, &raw, &payload)) {
            if (((const LnvUiCmdEntry_ *)payload)->scope.id != at.id) continue;
            h = (h ^ at.id) * 1099511628211ull;
            break;
        }
    }
    return h;
}

LnvResult lnv_ui_find_command(const LnvUi *ui, const char *name, LnvNode scope, LnvCommand *out_command)
{
    LnvNode chain[LNV_UI_MAX_DEPTH + 2u];
    uint32_t chain_len = 0u;
    uint32_t i;
    LnvResult r;

    LNV_VERIFY_ARG(out_command != NULL);
    out_command->id = 0u;
    LNV_VERIFY_ARG(ui != NULL && name != NULL && name[0] != '\0');
    r = lnv_ui_enter_(ui, "lnv_ui_find_command");
    if (r != LNV_OK) return r;

    if (scope.id != 0u) {
        LnvNode cur_h = scope;
        if (lnv_ui_get_node_(ui, scope) == NULL) return LNV_ERR_STALE_HANDLE;
        while (cur_h.id != 0u && chain_len < LNV_UI_MAX_DEPTH + 2u) {
            const LnvUiNode_ *cn = lnv_ui_get_node_(ui, cur_h);
            if (cn == NULL) break;
            chain[chain_len++] = cur_h;
            cur_h = cn->parent;
        }
    }

    /* Nearest scope first along ancestor chain, then global commands (scope == {0}). Disabled commands match too. */
    if (ui->cmd_name_buckets == NULL || ui->cmd_name_bucket_cap == 0u) return LNV_ERR_NOT_FOUND;
    {
        uint64_t h = lnv_uiev_cmd_hash_str_(name);
        uint64_t raw = ui->cmd_name_buckets[(uint32_t)(h & (uint64_t)(ui->cmd_name_bucket_cap - 1u))];
        uint32_t best_depth = chain_len + 1u;
        uint64_t best_raw = 0u;
        while (raw != 0u) {
            const LnvUiCmdEntry_ *ce = (const LnvUiCmdEntry_ *)lnv_handle_table_get(&ui->commands, raw);
            if (ce == NULL) break;
            if (!ce->destroying && ce->name_hash == h && ce->name != NULL && strcmp(ce->name, name) == 0) {
                if (ce->scope.id == 0u) {
                    if (chain_len < best_depth) {
                        best_depth = chain_len;
                        best_raw = raw;
                    }
                } else {
                    for (i = 0u; i < chain_len && i < best_depth; ++i) {
                        if (chain[i].id == ce->scope.id) {
                            best_depth = i;
                            best_raw = raw;
                            break;
                        }
                    }
                    if (best_depth == 0u) break;
                }
            }
            raw = ce->next_in_bucket;
        }
        if (best_raw != 0u) {
            out_command->id = lnv_uiev_encode_cmd_(ui, best_raw);
            return LNV_OK;
        }
    }
    return LNV_ERR_NOT_FOUND;
}

const char *lnv_uiev_key_name_(LnvKey key, char tmp[16])
{
    switch (key) {
    case LNV_KEY_RETURN: return "Enter";
    case LNV_KEY_ESCAPE: return "Esc";
    case LNV_KEY_BACKSPACE: return "Backspace";
    case LNV_KEY_TAB: return "Tab";
    case LNV_KEY_SPACE: return "Space";
    case LNV_KEY_DELETE: return "Delete";
    case LNV_KEY_INSERT: return "Insert";
    case LNV_KEY_HOME: return "Home";
    case LNV_KEY_END: return "End";
    case LNV_KEY_PAGEUP: return "PageUp";
    case LNV_KEY_PAGEDOWN: return "PageDown";
    case LNV_KEY_LEFT: return "Left";
    case LNV_KEY_RIGHT: return "Right";
    case LNV_KEY_UP: return "Up";
    case LNV_KEY_DOWN: return "Down";
    default: break;
    }
    if (key >= LNV_KEY_F1 && key <= LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F12)) {
        uint32_t fnum = (key - LNV_KEY_F1) + 1u;
        (void)snprintf(tmp, 16u, "F%u", (unsigned)fnum);
        return tmp;
    }
    if (key >= (LnvKey)'a' && key <= (LnvKey)'z') {
        tmp[0] = (char)('A' + (key - (LnvKey)'a'));
        tmp[1] = '\0';
        return tmp;
    }
    if (key >= 0x21u && key <= 0x7Eu) {
        tmp[0] = (char)key;
        tmp[1] = '\0';
        return tmp;
    }
    return NULL;
}

LnvResult lnv_ui_shortcut_text(const LnvUi *ui, LnvShortcut shortcut, char *buf, size_t cap, size_t *out_len)
{
    char built[64];
    size_t pos = 0u;
    LnvKeyMods mods;
    char key_tmp[16];
    const char *kname;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_context_check_thread(ui->ctx);
    if (r != LNV_OK) return r;
    if (shortcut.key == LNV_KEY_UNKNOWN) {
        if (out_len != NULL) *out_len = 0u;
        if (buf != NULL && cap > 0u) buf[0] = '\0';
        return LNV_OK;
    }

    mods = lnv_uiev_normalize_mods_(shortcut.mods);
    built[0] = '\0';
    if ((mods & LNV_MOD_CTRL) != 0u) {
        int n = snprintf(built + pos, sizeof(built) - pos, "Ctrl+");
        if (n > 0) pos += (size_t)n;
    }
    if ((mods & LNV_MOD_ALT) != 0u) {
        int n = snprintf(built + pos, sizeof(built) - pos, "Alt+");
        if (n > 0) pos += (size_t)n;
    }
    if ((mods & LNV_MOD_SHIFT) != 0u) {
        int n = snprintf(built + pos, sizeof(built) - pos, "Shift+");
        if (n > 0) pos += (size_t)n;
    }
    if ((mods & LNV_MOD_SUPER) != 0u) {
#if defined(__APPLE__)
        int n = snprintf(built + pos, sizeof(built) - pos, "Cmd+");
#else
        int n = snprintf(built + pos, sizeof(built) - pos, "Super+");
#endif
        if (n > 0) pos += (size_t)n;
    }

    kname = lnv_uiev_key_name_(shortcut.key, key_tmp);
    if (kname == NULL) {
        return lnv_context_fail(ui->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_shortcut_text: unsupported key 0x%x",
                                (unsigned)shortcut.key);
    }
    {
        int n = snprintf(built + pos, sizeof(built) - pos, "%s", kname);
        if (n > 0) pos += (size_t)n;
    }

    if (out_len != NULL) *out_len = pos;
    if (buf == NULL || cap == 0u) return LNV_OK;
    if (cap <= pos) return LNV_ERR_LIMIT_EXCEEDED;
    memcpy(buf, built, pos + 1u);
    return LNV_OK;
}

/* ==== Named Declarative Event Handlers (RFC-0015 §5.2) ======================================= */

static uint64_t lnv_uiev_hash_handler_name_(const char *s, size_t len)
{
    uint64_t h = 14695981039346656037ULL;
    size_t i;
    for (i = 0u; i < len; ++i) {
        h ^= (uint64_t)(unsigned char)s[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static LnvResult lnv_uiev_rehash_handlers_(LnvUi *ui, uint32_t new_cap)
{
    size_t bytes = 0u;
    LnvUiNamedHandlerSlot_ *ntab;
    LnvUiNamedHandlerSlot_ *otab = (LnvUiNamedHandlerSlot_ *)ui->named_handlers;
    uint32_t ocap = ui->named_handler_cap;
    uint32_t i, mask;
    if (lnv_mul_overflow_size((size_t)new_cap, sizeof(LnvUiNamedHandlerSlot_), &bytes)) {
        return LNV_ERR_OUT_OF_MEMORY;
    }
    ntab = (LnvUiNamedHandlerSlot_ *)lnv_alloc(ui->alloc, bytes, LNV_ALIGNOF(LnvUiNamedHandlerSlot_));
    if (ntab == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(ntab, 0, bytes);
    mask = new_cap - 1u;
    for (i = 0u; i < ocap; ++i) {
        if (otab[i].state == 1u) {
            uint32_t idx = (uint32_t)(otab[i].hash & mask);
            while (ntab[idx].state == 1u) idx = (idx + 1u) & mask;
            ntab[idx] = otab[i];
        }
    }
    if (otab != NULL) {
        lnv_free(ui->alloc, otab, (size_t)ocap * sizeof(LnvUiNamedHandlerSlot_), LNV_ALIGNOF(LnvUiNamedHandlerSlot_));
    }
    ui->named_handlers = ntab;
    ui->named_handler_cap = new_cap;
    ui->named_handler_used = ui->named_handler_count;
    return LNV_OK;
}

LnvResult lnv_ui_register_handler(LnvUi *ui, const char *name, LnvUiHandlerFn fn, void *user)
{
    LnvResult r;
    size_t len;
    uint64_t h;
    LnvUiNamedHandlerSlot_ *tab;
    uint32_t mask, idx, first_tomb = UINT32_MAX;
    char *copy;

    LNV_VERIFY_ARG(ui != NULL && name != NULL && fn != NULL);
    r = lnv_ui_enter_(ui, "lnv_ui_register_handler");
    if (r != LNV_OK) return r;
    len = strlen(name);
    if (len == 0u || len > 128u || !lnv_utf8_validate(name, len, NULL)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                            "lnv_ui_register_handler: name must be non-empty valid UTF-8 (<= 128 bytes)");
    }

    h = lnv_uiev_hash_handler_name_(name, len);
    if (ui->named_handler_cap > 0u) {
        tab = (LnvUiNamedHandlerSlot_ *)ui->named_handlers;
        mask = ui->named_handler_cap - 1u;
        idx = (uint32_t)(h & mask);
        while (tab[idx].state != 0u) {
            if (tab[idx].state == 1u && tab[idx].hash == h && tab[idx].len == len &&
                memcmp(tab[idx].name, name, len) == 0) {
                return lnv_ui_fail_(ui, LNV_ERR_ALREADY_EXISTS,
                                    "lnv_ui_register_handler: handler '%s' is already registered", name);
            }
            if (tab[idx].state == 2u && first_tomb == UINT32_MAX) first_tomb = idx;
            idx = (idx + 1u) & mask;
        }
    }

    if (ui->named_handler_count >= LNV_UI_MAX_HANDLERS) {
        return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED,
                            "lnv_ui_register_handler: max named handlers (%u) exceeded", (unsigned)LNV_UI_MAX_HANDLERS);
    }

    if (ui->named_handler_cap == 0u ||
        (ui->named_handler_used + 1u) * 10u >= ui->named_handler_cap * 7u) {
        uint32_t new_cap = ui->named_handler_cap == 0u ? 16u : ui->named_handler_cap;
        if ((ui->named_handler_count + 1u) * 10u >= new_cap * 6u) new_cap *= 2u;
        r = lnv_uiev_rehash_handlers_(ui, new_cap);
        if (r != LNV_OK) return r;
        first_tomb = UINT32_MAX;
    }

    copy = lnv_uival_strdup_(ui->alloc, name, len);
    if (copy == NULL) return LNV_ERR_OUT_OF_MEMORY;

    tab = (LnvUiNamedHandlerSlot_ *)ui->named_handlers;
    mask = ui->named_handler_cap - 1u;
    if (first_tomb != UINT32_MAX) {
        idx = first_tomb;
    } else {
        idx = (uint32_t)(h & mask);
        while (tab[idx].state == 1u) idx = (idx + 1u) & mask;
        if (tab[idx].state == 0u) ui->named_handler_used++;
    }
    tab[idx].name = copy;
    tab[idx].len = len;
    tab[idx].hash = h;
    tab[idx].fn = fn;
    tab[idx].user = user;
    tab[idx].state = 1u;
    ui->named_handler_count++;
    return LNV_OK;
}

void lnv_ui_unregister_handler(LnvUi *ui, const char *name)
{
    size_t len;
    uint64_t h;
    LnvUiNamedHandlerSlot_ *tab;
    uint32_t mask, idx;
    if (ui == NULL || name == NULL || name[0] == '\0' || ui->named_handler_cap == 0u) return;
    if (lnv_context_check_thread(ui->ctx) != LNV_OK) return;
    len = strlen(name);
    h = lnv_uiev_hash_handler_name_(name, len);
    tab = (LnvUiNamedHandlerSlot_ *)ui->named_handlers;
    mask = ui->named_handler_cap - 1u;
    idx = (uint32_t)(h & mask);
    while (tab[idx].state != 0u) {
        if (tab[idx].state == 1u && tab[idx].hash == h && tab[idx].len == len &&
            memcmp(tab[idx].name, name, len) == 0) {
            lnv_uival_strfree_(ui->alloc, tab[idx].name);
            tab[idx].name = NULL;
            tab[idx].len = 0u;
            tab[idx].fn = NULL;
            tab[idx].user = NULL;
            tab[idx].state = 2u;
            if (ui->named_handler_count > 0u) ui->named_handler_count--;
            return;
        }
        idx = (idx + 1u) & mask;
    }
}

bool lnv_ui_dispatch_named_handler_(LnvUi *ui, const char *name, LnvUiEvent *event)
{
    size_t len;
    uint64_t h;
    LnvUiNamedHandlerSlot_ *tab;
    uint32_t mask, idx;
    LnvUiHandlerFn fn = NULL;
    void *user = NULL;
    if (ui == NULL || name == NULL || name[0] == '\0' || event == NULL) return false;
    if (lnv_context_check_thread(ui->ctx) != LNV_OK) return false;
    if (ui->named_handler_cap > 0u) {
        len = strlen(name);
        h = lnv_uiev_hash_handler_name_(name, len);
        tab = (LnvUiNamedHandlerSlot_ *)ui->named_handlers;
        mask = ui->named_handler_cap - 1u;
        idx = (uint32_t)(h & mask);
        while (tab[idx].state != 0u) {
            if (tab[idx].state == 1u && tab[idx].hash == h && tab[idx].len == len &&
                memcmp(tab[idx].name, name, len) == 0) {
                fn = tab[idx].fn;
                user = tab[idx].user;
                break;
            }
            idx = (idx + 1u) & mask;
        }
    }
    if (fn == NULL) {
        lnv_log_write(lnv_context_log_sink(ui->ctx), LNV_LOG_DEBUG, "ui", NULL, 0,
                      "named handler '%s' is not registered; event skipped", name);
        return false;
    }
    fn(ui, event, user);
    return true;
}
