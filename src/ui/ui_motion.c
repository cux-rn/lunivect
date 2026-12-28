/*
 * Lunivect UI - Control enter, exit, move, and shared-element motion (T6-FX-10, RFC-0046).
 * Linked only when the application calls lnv_ui_enable_motion.
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"

#include <math.h>
#include <string.h>

#define LNV_MOT_FLAG_FADE   0x01u
#define LNV_MOT_FLAG_UP     0x02u
#define LNV_MOT_FLAG_DOWN   0x04u
#define LNV_MOT_FLAG_LEFT   0x08u
#define LNV_MOT_FLAG_RIGHT  0x10u
#define LNV_MOT_FLAG_SCALE  0x20u
#define LNV_MOT_FLAG_APPEAR 0x40u

#define LNV_MOT_K_ENTER     0x01u
#define LNV_MOT_K_EXIT      0x02u
#define LNV_MOT_K_MOVE      0x04u
#define LNV_MOT_K_FLY       0x08u

#define LNV_MOT_ENTER_DEF_NS   250000000LL
#define LNV_MOT_EXIT_DEF_NS    150000000LL
#define LNV_MOT_REDUCED_MAX_NS 150000000LL
#define LNV_MOT_MAX_STAGGER    20u

typedef struct LnvUiMotSpring_ {
    float from;
    float target;
    float vel0;
    float cur;
    float cur_vel;
} LnvUiMotSpring_;

typedef struct LnvUiMotionEntry_ {
    LnvNode node;
    LnvViewportId viewport;
    uint32_t update_gen;
    uint8_t kinds;
    uint8_t flags;
    uint8_t anchored;
    uint8_t staggered;
    int64_t start_ns;
    int64_t delay_ns;
    int64_t duration_ns;
    float start_p;
    float p;
    float distance;
    float scale;
    int64_t spring_start_ns;
    float spring_resp_s;
    float spring_bounce;
    LnvUiMotSpring_ sp[4];
} LnvUiMotionEntry_;

typedef char lnv_uimotion_entry_size_check_[(sizeof(LnvUiMotionEntry_) <= 160u) ? 1 : -1];

typedef struct LnvUiMotion_ {
    LnvUiMotionHead_ head;
    LnvVec entries;          /* LnvUiMotionEntry_ */
    uint32_t *buckets;       /* open-addressing hash map: 0 = empty, else index + 1 */
    uint32_t bucket_cap;
    LnvVec arranged;         /* LnvNode queued by on_arrange / on_visibility / on_popup_open */
    LnvVec hidden;           /* LnvNode queued by on_visibility / on_node_detach / on_popup_close */
    LnvVec enter_batch;      /* LnvNode entering in the current update (for parent stagger) */
    uint32_t update_gen;
    uint32_t last_clock_gen;
    bool has_clock_gen;
} LnvUiMotion_;

static LnvUiMotion_ *lnv_uimotion_get_(const LnvUi *ui)
{
    return (LnvUiMotion_ *)ui->motion;
}

static bool lnv_uimotion_reduced_(const LnvUi *ui)
{
    return ui->anim_driver != NULL && lnv_anim_driver_reduced_motion(ui->anim_driver);
}

/* ==== O(1) open-addressing hash table (node.id -> entry index) =============================== */

static uint32_t lnv_uimotion_hash_(uint64_t id)
{
    id ^= id >> 33;
    id *= 0xff51afd7ed558ccdULL;
    id ^= id >> 33;
    return (uint32_t)id;
}

static LNV_UI_NOINLINE_ uint32_t lnv_uimotion_find_idx_(const LnvUiMotion_ *m, uint64_t node_id)
{
    uint32_t mask, slot;
    if (m->bucket_cap == 0u || node_id == 0u) return UINT32_MAX;
    mask = m->bucket_cap - 1u;
    slot = lnv_uimotion_hash_(node_id) & mask;
    while (m->buckets[slot] != 0u) {
        uint32_t idx = m->buckets[slot] - 1u;
        if (LNV_VEC_AT(&m->entries, LnvUiMotionEntry_, idx)->node.id == node_id) return idx;
        slot = (slot + 1u) & mask;
    }
    return UINT32_MAX;
}

static LNV_UI_NOINLINE_ bool lnv_uimotion_rehash_(LnvUi *ui, LnvUiMotion_ *m, uint32_t new_cap)
{
    uint32_t *nb = (uint32_t *)lnv_alloc(ui->alloc, (size_t)new_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    uint32_t mask, i;
    if (nb == NULL) return false;
    memset(nb, 0, (size_t)new_cap * sizeof(uint32_t));
    mask = new_cap - 1u;
    for (i = 0u; i < (uint32_t)m->entries.count; ++i) {
        uint64_t id = LNV_VEC_AT(&m->entries, LnvUiMotionEntry_, i)->node.id;
        uint32_t slot = lnv_uimotion_hash_(id) & mask;
        while (nb[slot] != 0u) slot = (slot + 1u) & mask;
        nb[slot] = i + 1u;
    }
    if (m->buckets != NULL) {
        lnv_free(ui->alloc, m->buckets, (size_t)m->bucket_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    m->buckets = nb;
    m->bucket_cap = new_cap;
    return true;
}

static LNV_UI_NOINLINE_ void lnv_uimotion_bucket_insert_(LnvUiMotion_ *m, uint64_t id, uint32_t idx)
{
    uint32_t mask = m->bucket_cap - 1u;
    uint32_t slot = lnv_uimotion_hash_(id) & mask;
    while (m->buckets[slot] != 0u) slot = (slot + 1u) & mask;
    m->buckets[slot] = idx + 1u;
}

static LNV_UI_NOINLINE_ void lnv_uimotion_bucket_remove_(LnvUiMotion_ *m, uint64_t id)
{
    uint32_t mask, slot, next;
    if (m->bucket_cap == 0u) return;
    mask = m->bucket_cap - 1u;
    slot = lnv_uimotion_hash_(id) & mask;
    while (m->buckets[slot] != 0u) {
        uint32_t idx = m->buckets[slot] - 1u;
        if (LNV_VEC_AT(&m->entries, LnvUiMotionEntry_, idx)->node.id == id) break;
        slot = (slot + 1u) & mask;
    }
    if (m->buckets[slot] == 0u) return;
    /* Backward-shift deletion avoids tombstones so probe chains stay short indefinitely. */
    next = (slot + 1u) & mask;
    while (m->buckets[next] != 0u) {
        uint32_t nidx = m->buckets[next] - 1u;
        uint32_t home = lnv_uimotion_hash_(LNV_VEC_AT(&m->entries, LnvUiMotionEntry_, nidx)->node.id) & mask;
        if (((next - home) & mask) < ((next - slot) & mask)) {
            next = (next + 1u) & mask;
            continue;
        }
        m->buckets[slot] = m->buckets[next];
        slot = next;
        next = (next + 1u) & mask;
    }
    m->buckets[slot] = 0u;
}

/* Returns entry index, or UINT32_MAX on OOM (caller skips motion gracefully). */
static LNV_UI_NOINLINE_ uint32_t lnv_uimotion_get_or_add_(LnvUi *ui, LnvUiMotion_ *m, LnvNode node)
{
    uint32_t idx = lnv_uimotion_find_idx_(m, node.id);
    LnvUiMotionEntry_ fresh;
    if (idx != UINT32_MAX) return idx;
    if ((m->entries.count + 1u) * 2u >= (size_t)m->bucket_cap) {
        uint32_t next_cap = m->bucket_cap == 0u ? 16u : m->bucket_cap * 2u;
        if (!lnv_uimotion_rehash_(ui, m, next_cap)) return UINT32_MAX;
    }
    memset(&fresh, 0, sizeof(fresh));
    fresh.node = node;
    if (lnv_vec_push(&m->entries, &fresh) != LNV_OK) return UINT32_MAX;
    idx = (uint32_t)(m->entries.count - 1u);
    lnv_uimotion_bucket_insert_(m, node.id, idx);
    return idx;
}

static LNV_UI_NOINLINE_ void lnv_uimotion_remove_idx_(LnvUi *ui, LnvUiMotion_ *m, uint32_t idx)
{
    uint32_t last = (uint32_t)(m->entries.count - 1u);
    LnvUiMotionEntry_ *e = LNV_VEC_AT(&m->entries, LnvUiMotionEntry_, idx);
    LnvNode removed = e->node;
    LnvUiNode_ *rn = lnv_ui_get_node_(ui, removed);
    if (rn != NULL) rn->layout.motion_flags &= (uint8_t)(0xFFu ^ LNV_UI_MOT_ACTIVE);
    lnv_uimotion_bucket_remove_(m, removed.id);
    if (idx != last) {
        LnvUiMotionEntry_ moved = *LNV_VEC_AT(&m->entries, LnvUiMotionEntry_, last);
        lnv_uimotion_bucket_remove_(m, moved.node.id);
        *LNV_VEC_AT(&m->entries, LnvUiMotionEntry_, idx) = moved;
        m->entries.count--;
        lnv_uimotion_bucket_insert_(m, moved.node.id, idx);
    } else {
        m->entries.count--;
    }
}

/* ==== Property readers ======================================================================= */

static LNV_UI_NOINLINE_ bool lnv_uimotion_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, LnvValue *out)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    if (pe == NULL) return false;
    (void)lnv_uiprop_eval_(ui, n, pe, out);
    return true;
}

static uint32_t lnv_uimotion_prop_flags_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid)
{
    LnvValue v;
    return lnv_uimotion_prop_(ui, n, pid, &v) && v.type == LNV_VALUE_FLAGS ? v.u.bits : 0u;
}

static int64_t lnv_uimotion_prop_dur_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid)
{
    LnvValue v;
    return lnv_uimotion_prop_(ui, n, pid, &v) && v.type == LNV_VALUE_DURATION ? v.u.duration_ns : 0;
}

static float lnv_uimotion_prop_float_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, float def)
{
    LnvValue v;
    return lnv_uimotion_prop_(ui, n, pid, &v) && v.type == LNV_VALUE_FLOAT ? v.u.f : def;
}

/* ==== Visibility & tree helpers ============================================================== */

static LNV_UI_NOINLINE_ bool lnv_uimotion_is_visible_now_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiNode_ *cur = n;
    uint32_t guard = 0u;
    while (cur != NULL && guard++ <= LNV_UI_MAX_DEPTH + 2u) {
        if (!cur->layout.has_arranged || cur->layout_cache.visibility != 0u ||
            (cur->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u) {
            return false;
        }
        if ((cur->flags & (LNV_UI_NODE_FLAG_ROOT | LNV_UI_NODE_FLAG_VIEWPORT_ROOT | LNV_UI_NODE_FLAG_POPUP_ROOT)) != 0u) {
            return true;
        }
        if (cur->parent.id == 0u) return false;
        cur = lnv_ui_get_node_(ui, cur->parent);
    }
    return false;
}

static LNV_UI_NOINLINE_ void lnv_uimotion_clear_vis_rec_(LnvUi *ui, LnvUiMotion_ *m, LnvUiNode_ *n)
{
    LnvNode ch;
    uint32_t idx;
    if (n == NULL) return;
    n->layout.motion_flags &= (uint8_t)(0xFFu ^ LNV_UI_MOT_WAS_VISIBLE);
    if ((n->layout.motion_flags & LNV_UI_MOT_ACTIVE) != 0u) {
        idx = lnv_uimotion_find_idx_(m, n->self_handle.id);
        if (idx != UINT32_MAX) {
            LnvUiMotionEntry_ *e = LNV_VEC_AT(&m->entries, LnvUiMotionEntry_, idx);
            e->kinds &= (uint8_t)(0xFFu ^ LNV_MOT_K_ENTER);
            if (e->kinds == 0u) lnv_uimotion_remove_idx_(ui, m, idx);
        }
    }
    ch = n->first_child;
    while (ch.id != 0u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        if ((cn->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) == 0u &&
            (cn->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) != 0u) {
            lnv_uimotion_clear_vis_rec_(ui, m, cn);
        }
        ch = cn->next_sibling;
    }
}

static LNV_UI_NOINLINE_ void lnv_uimotion_mark_vis_rec_(LnvUi *ui, LnvUiNode_ *n)
{
    LnvNode ch;
    if (n == NULL || !n->layout.has_arranged || n->layout_cache.visibility != 0u ||
        (n->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u) {
        return;
    }
    n->layout.motion_flags |= (uint8_t)(LNV_UI_MOT_SHOWN | LNV_UI_MOT_WAS_VISIBLE);
    ch = n->first_child;
    while (ch.id != 0u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        if ((cn->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) == 0u) {
            lnv_uimotion_mark_vis_rec_(ui, cn);
        }
        ch = cn->next_sibling;
    }
}

/* Compute enter offset along x, y (opposite directions cancel; left/right do not mirror in RTL). */
static void lnv_uimotion_dir_offset_(uint8_t flags, float dist, float *out_dx, float *out_dy)
{
    float dx = 0.0f, dy = 0.0f;
    if ((flags & LNV_MOT_FLAG_LEFT) != 0u) dx += dist;
    if ((flags & LNV_MOT_FLAG_RIGHT) != 0u) dx -= dist;
    if ((flags & LNV_MOT_FLAG_UP) != 0u) dy += dist;
    if ((flags & LNV_MOT_FLAG_DOWN) != 0u) dy -= dist;
    *out_dx = dx;
    *out_dy = dy;
}

static LNV_UI_NOINLINE_ void lnv_uimotion_try_enter_node_(LnvUi *ui, LnvUiMotion_ *m, LnvUiNode_ *n, int64_t now, bool reduced)
{
    uint32_t raw_flags, eff, idx;
    bool eligible = false;
    float dx = 0.0f, dy = 0.0f, dist = 16.0f, sc = 0.92f;
    int64_t dur;
    LnvUiMotionEntry_ *e;

    if ((n->layout_cache.flags & LNV_UI_HOT_FLAG_MOTION) == 0u) return;
    if ((n->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) != 0u) return;
    /* Already queued an enter in this update? */
    idx = lnv_uimotion_find_idx_(m, n->self_handle.id);
    if (idx != UINT32_MAX && LNV_VEC_AT(&m->entries, LnvUiMotionEntry_, idx)->update_gen == m->update_gen &&
        (LNV_VEC_AT(&m->entries, LnvUiMotionEntry_, idx)->kinds & LNV_MOT_K_ENTER) != 0u) {
        return;
    }

    raw_flags = lnv_uimotion_prop_flags_(ui, n, LNV_PROP_ENTER_MOTION);
    eff = raw_flags & 0x3Fu;
    if (reduced) eff &= LNV_MOT_FLAG_FADE;
    if (eff == 0u) return;

    if ((raw_flags & LNV_MOT_FLAG_APPEAR) != 0u || (n->flags & LNV_UI_NODE_FLAG_POPUP_ROOT) != 0u) {
        eligible = true;
    } else if (n->parent.id != 0u) {
        const LnvUiNode_ *pn = lnv_ui_get_node_(ui, n->parent);
        if (pn != NULL && (pn->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) != 0u) eligible = true;
    }
    if (!eligible) return;

    dist = lnv_uimotion_prop_float_(ui, n, LNV_PROP_MOTION_DISTANCE, 16.0f);
    sc = lnv_uimotion_prop_float_(ui, n, LNV_PROP_MOTION_SCALE, 0.92f);
    lnv_uimotion_dir_offset_((uint8_t)eff, dist, &dx, &dy);
    if ((eff & (LNV_MOT_FLAG_FADE | LNV_MOT_FLAG_SCALE)) == 0u && dx == 0.0f && dy == 0.0f) return;

    dur = lnv_uimotion_prop_dur_(ui, n, LNV_PROP_MOTION_DURATION);
    if (dur <= 0) dur = LNV_MOT_ENTER_DEF_NS;
    if (reduced && dur > LNV_MOT_REDUCED_MAX_NS) dur = LNV_MOT_REDUCED_MAX_NS;

    idx = lnv_uimotion_get_or_add_(ui, m, n->self_handle);
    if (idx == UINT32_MAX) return; /* OOM: degrade gracefully to no animation */
    e = LNV_VEC_AT(&m->entries, LnvUiMotionEntry_, idx);
    e->viewport = lnv_ui_node_viewport_(ui, n->self_handle);
    e->update_gen = m->update_gen;
    e->kinds = (uint8_t)((e->kinds & (uint8_t)(0xFFu ^ LNV_MOT_K_EXIT)) | LNV_MOT_K_ENTER);
    e->flags = (uint8_t)eff;
    e->anchored = (ui->render2d == NULL) ? 1u : 0u;
    e->staggered = 0u;
    e->start_ns = now;
    e->delay_ns = 0;
    e->duration_ns = dur;
    e->start_p = 0.0f;
    e->p = 0.0f;
    e->distance = dist;
    e->scale = sc;
    n->layout.motion_flags |= (uint8_t)LNV_UI_MOT_ACTIVE;
    if (n->parent.id != 0u) {
        const LnvUiNode_ *pn = lnv_ui_get_node_(ui, n->parent);
        if (pn != NULL && (pn->layout_cache.flags & LNV_UI_HOT_FLAG_MOTION) != 0u) {
            (void)lnv_vec_push(&m->enter_batch, &n->self_handle);
        }
    }
}

static void lnv_uimotion_try_enter_rec_(LnvUi *ui, LnvUiMotion_ *m, LnvUiNode_ *n, int64_t now, bool reduced)
{
    LnvNode ch;
    if (n == NULL || !n->layout.has_arranged || n->layout_cache.visibility != 0u ||
        (n->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u) {
        return;
    }
    lnv_uimotion_try_enter_node_(ui, m, n, now, reduced);
    ch = n->first_child;
    while (ch.id != 0u) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        if ((cn->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) == 0u &&
            (cn->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) == 0u) {
            lnv_uimotion_try_enter_rec_(ui, m, cn, now, reduced);
        }
        ch = cn->next_sibling;
    }
}

static LNV_UI_NOINLINE_ void lnv_uimotion_apply_stagger_(LnvUi *ui, LnvUiMotion_ *m)
{
    size_t i;
    for (i = 0u; i < m->enter_batch.count; ++i) {
        LnvNode h = *LNV_VEC_AT(&m->enter_batch, LnvNode, i);
        LnvUiNode_ *n = lnv_ui_get_node_(ui, h);
        const LnvUiNode_ *p;
        int64_t stagger;
        uint32_t idx, step;
        LnvNode ch;
        if (n == NULL || n->parent.id == 0u) continue;
        idx = lnv_uimotion_find_idx_(m, h.id);
        if (idx == UINT32_MAX || LNV_VEC_AT(&m->entries, LnvUiMotionEntry_, idx)->staggered) continue;
        p = lnv_ui_get_node_(ui, n->parent);
        if (p == NULL) continue;
        stagger = lnv_uimotion_prop_dur_(ui, p, LNV_PROP_MOTION_STAGGER);
        if (stagger <= 0) continue;
        step = 0u;
        ch = p->first_child;
        while (ch.id != 0u) {
            const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
            uint32_t cidx;
            if (cn == NULL) break;
            cidx = lnv_uimotion_find_idx_(m, ch.id);
            if (cidx != UINT32_MAX) {
                LnvUiMotionEntry_ *ce = LNV_VEC_AT(&m->entries, LnvUiMotionEntry_, cidx);
                if (ce->update_gen == m->update_gen && (ce->kinds & LNV_MOT_K_ENTER) != 0u && !ce->staggered) {
                    uint32_t clamped = step > LNV_MOT_MAX_STAGGER ? LNV_MOT_MAX_STAGGER : step;
                    ce->delay_ns = (int64_t)clamped * stagger;
                    ce->staggered = 1u;
                    step++;
                }
            }
            ch = cn->next_sibling;
        }
    }
}

/* ==== Hook implementations =================================================================== */

static void lnv_uimotion_finish_(LnvUi *ui)
{
    LnvUiMotion_ *m = lnv_uimotion_get_(ui);
    uint32_t i;
    if (m == NULL) return;
    for (i = 0u; i < (uint32_t)m->entries.count; ++i) {
        LnvUiNode_ *n = lnv_ui_get_node_(ui, LNV_VEC_AT(&m->entries, LnvUiMotionEntry_, i)->node);
        if (n != NULL) n->layout.motion_flags &= (uint8_t)(0xFFu ^ (LNV_UI_MOT_ACTIVE | LNV_UI_MOT_HIDDEN_BY_FLY));
    }
    m->entries.count = 0u;
    if (m->buckets != NULL) memset(m->buckets, 0, (size_t)m->bucket_cap * sizeof(uint32_t));
    m->head.has_vp_exits = false;
    m->head.has_flies = false;
    m->head.has_unanchored = false;
}

static void lnv_uimotion_destroy_(LnvUi *ui)
{
    LnvUiMotion_ *m = lnv_uimotion_get_(ui);
    if (m == NULL) return;
    lnv_uimotion_finish_(ui);
    if (m->buckets != NULL) {
        lnv_free(ui->alloc, m->buckets, (size_t)m->bucket_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    lnv_vec_destroy(&m->entries);
    lnv_vec_destroy(&m->arranged);
    lnv_vec_destroy(&m->hidden);
    lnv_vec_destroy(&m->enter_batch);
    ui->motion = NULL;
    lnv_free(ui->alloc, m, sizeof(*m), LNV_ALIGNOF(LnvUiMotion_));
}

static bool lnv_uimotion_needs_frame_(const LnvUi *ui, int64_t *io_deadline_ns)
{
    const LnvUiMotion_ *m = lnv_uimotion_get_(ui);
    int64_t now, earliest = INT64_MAX;
    size_t i;
    if (m == NULL || m->entries.count == 0u) return false;
    now = ui->has_frame ? ui->frame.time_ns : 0;
    for (i = 0u; i < m->entries.count; ++i) {
        const LnvUiMotionEntry_ *e = LNV_VEC_AT(&m->entries, LnvUiMotionEntry_, i);
        int64_t t0;
        if (!e->anchored) return true;
        if ((e->kinds & (uint8_t)(0xFFu ^ LNV_MOT_K_ENTER)) != 0u) return true;
        t0 = e->start_ns + e->delay_ns;
        if (now >= t0) return true;
        if (t0 < earliest) earliest = t0;
    }
    if (io_deadline_ns != NULL && earliest < *io_deadline_ns) *io_deadline_ns = earliest;
    return false;
}

static void lnv_uimotion_begin_update_(LnvUi *ui)
{
    (void)ui;
}

static void lnv_uimotion_on_arrange_(LnvUi *ui, LnvUiNode_ *n, LnvRect prev_bounds, bool was_arranged)
{
    LnvUiMotion_ *m = lnv_uimotion_get_(ui);
    (void)prev_bounds;
    (void)was_arranged;
    if (m == NULL) return;
    if ((n->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) == 0u && n->layout_cache.visibility == 0u &&
        (n->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) == 0u) {
        (void)lnv_vec_push(&m->arranged, &n->self_handle);
    }
}

static void lnv_uimotion_end_layout_(LnvUi *ui)
{
    LnvUiMotion_ *m = lnv_uimotion_get_(ui);
    int64_t now;
    bool reduced, any_unanchored = false;
    size_t i;
    if (m == NULL) return;
    m->update_gen++;
    now = ui->has_frame ? ui->frame.time_ns : 0;
    reduced = lnv_uimotion_reduced_(ui);

    if (ui->has_frame) {
        if (m->has_clock_gen && ui->frame.clock_generation != m->last_clock_gen) {
            lnv_uimotion_finish_(ui);
        }
        m->last_clock_gen = ui->frame.clock_generation;
        m->has_clock_gen = true;
    }

    /* 1. Advance active anchored entries. */
    i = m->entries.count;
    while (i > 0u) {
        LnvUiMotionEntry_ *e;
        --i;
        e = LNV_VEC_AT(&m->entries, LnvUiMotionEntry_, i);
        if (!e->anchored) {
            any_unanchored = true;
            continue;
        }
        if ((e->kinds & LNV_MOT_K_ENTER) != 0u) {
            int64_t t0 = e->start_ns + e->delay_ns;
            if (e->duration_ns <= 0 || now >= t0 + e->duration_ns) {
                e->kinds &= (uint8_t)(0xFFu ^ LNV_MOT_K_ENTER);
                e->p = 1.0f;
            } else if (now <= t0) {
                e->p = e->start_p;
            } else {
                LnvEasing ease = lnv_easing_preset(LNV_EASE_DECELERATE);
                float u = (float)((double)(now - t0) / (double)e->duration_ns);
                e->p = e->start_p + (1.0f - e->start_p) * lnv_ease_eval(&ease, u);
            }
        }
        if (e->kinds == 0u) {
            lnv_uimotion_remove_idx_(ui, m, (uint32_t)i);
        }
    }

    /* 2. Process hidden / detached / closed-popup nodes first. */
    for (i = 0u; i < m->hidden.count; ++i) {
        LnvUiNode_ *n = lnv_ui_get_node_(ui, *LNV_VEC_AT(&m->hidden, LnvNode, i));
        if (n != NULL && !lnv_uimotion_is_visible_now_(ui, n)) {
            lnv_uimotion_clear_vis_rec_(ui, m, n);
        }
    }
    m->hidden.count = 0u;

    /* 3. Detect enters using previous update's WAS_VISIBLE, apply stagger, then commit WAS_VISIBLE. */
    m->enter_batch.count = 0u;
    for (i = 0u; i < m->arranged.count; ++i) {
        LnvUiNode_ *n = lnv_ui_get_node_(ui, *LNV_VEC_AT(&m->arranged, LnvNode, i));
        if (n != NULL && (n->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) == 0u &&
            lnv_uimotion_is_visible_now_(ui, n)) {
            lnv_uimotion_try_enter_rec_(ui, m, n, now, reduced);
        }
    }
    if (m->enter_batch.count > 0u) {
        lnv_uimotion_apply_stagger_(ui, m);
        m->enter_batch.count = 0u;
    }
    for (i = 0u; i < m->arranged.count; ++i) {
        LnvUiNode_ *n = lnv_ui_get_node_(ui, *LNV_VEC_AT(&m->arranged, LnvNode, i));
        if (n != NULL && lnv_uimotion_is_visible_now_(ui, n)) {
            lnv_uimotion_mark_vis_rec_(ui, n);
        }
    }
    m->arranged.count = 0u;

    if (!any_unanchored) {
        for (i = 0u; i < m->entries.count; ++i) {
            if (!LNV_VEC_AT(&m->entries, LnvUiMotionEntry_, i)->anchored) {
                any_unanchored = true;
                break;
            }
        }
    }
    m->head.has_unanchored = any_unanchored;
}

static void lnv_uimotion_on_visibility_(LnvUi *ui, LnvUiNode_ *n, uint8_t old_vis, uint8_t new_vis)
{
    LnvUiMotion_ *m = lnv_uimotion_get_(ui);
    if (m == NULL) return;
    if (old_vis != 0u && new_vis == 0u) {
        (void)lnv_vec_push(&m->arranged, &n->self_handle);
    } else if (old_vis == 0u && new_vis != 0u) {
        (void)lnv_vec_push(&m->hidden, &n->self_handle);
    }
}

static bool lnv_uimotion_on_node_destroy_(LnvUi *ui, LnvNode node, LnvNode old_parent, LnvViewportId vp,
                                          LnvRect local_bounds, LnvRect win_bounds, bool was_visible)
{
    (void)ui;
    (void)node;
    (void)old_parent;
    (void)vp;
    (void)local_bounds;
    (void)win_bounds;
    (void)was_visible;
    return false;
}

static void lnv_uimotion_on_node_reclaim_(LnvUi *ui, LnvUiNode_ *n)
{
    LnvUiMotion_ *m = lnv_uimotion_get_(ui);
    uint32_t idx;
    if (m == NULL || (n->layout.motion_flags & LNV_UI_MOT_ACTIVE) == 0u) return;
    idx = lnv_uimotion_find_idx_(m, n->self_handle.id);
    if (idx != UINT32_MAX) lnv_uimotion_remove_idx_(ui, m, idx);
}

static void lnv_uimotion_on_node_detach_(LnvUi *ui, LnvUiNode_ *n, LnvNode old_parent, LnvViewportId old_vp,
                                         LnvRect win_bounds)
{
    LnvUiMotion_ *m = lnv_uimotion_get_(ui);
    (void)old_parent;
    (void)old_vp;
    (void)win_bounds;
    if (m == NULL) return;
    (void)lnv_vec_push(&m->hidden, &n->self_handle);
}

static void lnv_uimotion_on_popup_open_(LnvUi *ui, LnvNode content, LnvViewportId vp)
{
    LnvUiMotion_ *m = lnv_uimotion_get_(ui);
    (void)vp;
    if (m == NULL) return;
    (void)lnv_vec_push(&m->arranged, &content);
}

static void lnv_uimotion_on_popup_close_(LnvUi *ui, const LnvUiPopupEntry_ *pe, bool was_visible, LnvRect win_bounds)
{
    LnvUiMotion_ *m = lnv_uimotion_get_(ui);
    (void)was_visible;
    (void)win_bounds;
    if (m == NULL || pe == NULL) return;
    (void)lnv_vec_push(&m->hidden, &pe->content);
}

static void lnv_uimotion_on_viewport_destroy_(LnvUi *ui, LnvViewportId vp)
{
    LnvUiMotion_ *m = lnv_uimotion_get_(ui);
    size_t i;
    if (m == NULL) return;
    i = m->entries.count;
    while (i > 0u) {
        --i;
        if (LNV_VEC_AT(&m->entries, LnvUiMotionEntry_, i)->viewport == vp) {
            lnv_uimotion_remove_idx_(ui, m, (uint32_t)i);
        }
    }
}

static bool lnv_uimotion_draw_node_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *n,
                                    LnvRect *io_box, float *io_opacity, uint32_t *io_pushes)
{
    const LnvUiMotion_ *m = lnv_uimotion_get_(ui);
    uint32_t idx;
    const LnvUiMotionEntry_ *e;
    if ((n->layout.motion_flags & LNV_UI_MOT_HIDDEN_BY_FLY) != 0u) return false;
    if (m == NULL) return true;
    idx = lnv_uimotion_find_idx_(m, n->self_handle.id);
    if (idx == UINT32_MAX) return true;
    e = LNV_VEC_AT(&m->entries, LnvUiMotionEntry_, idx);

    if ((e->kinds & (LNV_MOT_K_ENTER | LNV_MOT_K_EXIT)) != 0u) {
        float rem = 1.0f - e->p;
        float dx = 0.0f, dy = 0.0f;
        float tx, ty, sc = 1.0f;
        if ((e->flags & LNV_MOT_FLAG_FADE) != 0u) {
            *io_opacity *= e->p;
            if (*io_opacity <= 0.0f) return false;
        }
        lnv_uimotion_dir_offset_(e->flags, e->distance, &dx, &dy);
        tx = dx * rem;
        ty = dy * rem;
        if ((e->flags & LNV_MOT_FLAG_SCALE) != 0u) {
            sc = e->scale + (1.0f - e->scale) * e->p;
            if (sc <= 0.0001f) return false;
        }
        if (sc != 1.0f || tx != 0.0f || ty != 0.0f) {
            float cx = io_box->x + io_box->w * 0.5f;
            float cy = io_box->y + io_box->h * 0.5f;
            LnvMat3 xf = lnv_mat3_identity();
            xf.m[0] = sc;
            xf.m[4] = sc;
            xf.m[6] = cx + tx - cx * sc;
            xf.m[7] = cy + ty - cy * sc;
            lnv_canvas_push_transform(canvas, &xf);
            (*io_pushes)++;
        }
    }
    return true;
}

static void lnv_uimotion_draw_exiting_children_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *parent)
{
    (void)ui;
    (void)canvas;
    (void)parent;
}

static void lnv_uimotion_draw_viewport_exits_(LnvUi *ui, LnvViewportId viewport, LnvCanvas *canvas,
                                              float vp_w, float vp_h)
{
    (void)ui;
    (void)viewport;
    (void)canvas;
    (void)vp_w;
    (void)vp_h;
}

static void lnv_uimotion_draw_viewport_flies_(LnvUi *ui, LnvViewportId viewport, LnvCanvas *canvas)
{
    (void)ui;
    (void)viewport;
    (void)canvas;
}

static void lnv_uimotion_on_viewport_drawn_(LnvUi *ui, LnvViewportId viewport)
{
    LnvUiMotion_ *m = lnv_uimotion_get_(ui);
    int64_t now;
    bool any_left = false;
    size_t i;
    if (m == NULL) return;
    now = ui->has_frame ? ui->frame.time_ns : 0;
    for (i = 0u; i < m->entries.count; ++i) {
        LnvUiMotionEntry_ *e = LNV_VEC_AT(&m->entries, LnvUiMotionEntry_, i);
        if (!e->anchored) {
            if (e->viewport == viewport) {
                e->anchored = 1u;
                e->start_ns = now;
                e->spring_start_ns = now;
            } else {
                any_left = true;
            }
        }
    }
    m->head.has_unanchored = any_left;
}

static const LnvUiMotionHooks_ lnv_uimotion_hooks_ = {
    lnv_uimotion_destroy_,
    lnv_uimotion_finish_,
    lnv_uimotion_needs_frame_,
    lnv_uimotion_begin_update_,
    lnv_uimotion_on_arrange_,
    lnv_uimotion_end_layout_,
    lnv_uimotion_on_visibility_,
    lnv_uimotion_on_node_destroy_,
    lnv_uimotion_on_node_reclaim_,
    lnv_uimotion_on_node_detach_,
    lnv_uimotion_on_popup_open_,
    lnv_uimotion_on_popup_close_,
    lnv_uimotion_on_viewport_destroy_,
    lnv_uimotion_draw_node_,
    lnv_uimotion_draw_exiting_children_,
    lnv_uimotion_draw_viewport_exits_,
    lnv_uimotion_draw_viewport_flies_,
    lnv_uimotion_on_viewport_drawn_,
};

LnvResult lnv_ui_enable_motion(LnvUi *ui)
{
    LnvUiMotion_ *m;
    LnvResult r;
    uint32_t vi;
    size_t pi;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_enable_motion");
    if (r != LNV_OK) return r;
    if (ui->motion != NULL) return LNV_OK;
    m = (LnvUiMotion_ *)lnv_alloc(ui->alloc, sizeof(*m), LNV_ALIGNOF(LnvUiMotion_));
    if (m == NULL) return lnv_ui_fail_(ui, LNV_ERR_OUT_OF_MEMORY, "lnv_ui_enable_motion: out of memory");
    memset(m, 0, sizeof(*m));
    m->head.hooks = &lnv_uimotion_hooks_;
    lnv_vec_init(&m->entries, ui->alloc, sizeof(LnvUiMotionEntry_), LNV_ALIGNOF(LnvUiMotionEntry_));
    lnv_vec_init(&m->arranged, ui->alloc, sizeof(LnvNode), LNV_ALIGNOF(LnvNode));
    lnv_vec_init(&m->hidden, ui->alloc, sizeof(LnvNode), LNV_ALIGNOF(LnvNode));
    lnv_vec_init(&m->enter_batch, ui->alloc, sizeof(LnvNode), LNV_ALIGNOF(LnvNode));
    ui->motion = &m->head;

    /* Seed already-shown nodes so enabling motion mid-session does not trigger spurious enters. */
    lnv_uimotion_mark_vis_rec_(ui, lnv_ui_get_node_(ui, ui->root));
    for (vi = 0u; vi < LNV_UI_MAX_VIEWPORTS; ++vi) {
        if (ui->viewports[vi].active) {
            lnv_uimotion_mark_vis_rec_(ui, lnv_ui_get_node_(ui, ui->viewports[vi].root));
        }
    }
    for (pi = 0u; pi < ui->popups.count; ++pi) {
        const LnvUiPopupEntry_ *pe = LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, pi);
        lnv_uimotion_mark_vis_rec_(ui, lnv_ui_get_node_(ui, pe->content));
    }
    return LNV_OK;
}
