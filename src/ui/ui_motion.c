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
#define LNV_MOT_MOVE_DEF_S     0.35f
#define LNV_MOT_MAX_STAGGER    20u
#define LNV_MOT_TOMBSTONE      UINT32_MAX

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

typedef struct LnvUiMotMoved_ {
    LnvNode node;
    LnvRect old_rect;
} LnvUiMotMoved_;

typedef struct LnvUiMotReparent_ {
    LnvNode node;
    LnvViewportId old_vp;
    LnvRect old_win;
    float vel[4];
} LnvUiMotReparent_;

typedef struct LnvUiMotVpState_ {
    LnvViewportId id;
    float w;
    float h;
    float scale;
    bool valid;
    bool resized;
} LnvUiMotVpState_;

typedef struct LnvUiMotion_ {
    LnvUiMotionHead_ head;
    LnvVec entries;          /* LnvUiMotionEntry_ */
    uint32_t *buckets;       /* open addressing: 0 = empty, UINT32_MAX = tombstone, else idx + 1 */
    uint32_t bucket_cap;
    uint32_t bucket_used;
    LnvVec arranged;         /* LnvNode */
    LnvVec hidden;           /* LnvNode */
    LnvVec enter_batch;      /* LnvNode */
    LnvVec moved;            /* LnvUiMotMoved_ */
    LnvVec reparented;       /* LnvUiMotReparent_ */
    LnvUiMotVpState_ vp_state[LNV_UI_MAX_VIEWPORTS + 1u];
    uint32_t update_gen;
    uint32_t last_clock_gen;
    bool has_clock_gen;
} LnvUiMotion_;

static bool lnv_uimotion_reduced_(const LnvUi *ui)
{
    return ui->anim_driver != NULL && lnv_anim_driver_reduced_motion(ui->anim_driver);
}

/* ==== O(1) open-addressing hash table ======================================================== */

static uint32_t lnv_uimotion_hash_(uint64_t id)
{
    id ^= id >> 33;
    id *= 0xff51afd7ed558ccdULL;
    return (uint32_t)(id ^ (id >> 33));
}

static LNV_UI_NOINLINE_ uint32_t lnv_uimotion_find_idx_(const LnvUiMotion_ *m, uint64_t node_id)
{
    const LnvUiMotionEntry_ *ents = (const LnvUiMotionEntry_ *)m->entries.data;
    uint32_t mask, slot;
    if (m->bucket_cap == 0u || node_id == 0u) return UINT32_MAX;
    mask = m->bucket_cap - 1u;
    slot = lnv_uimotion_hash_(node_id) & mask;
    while (m->buckets[slot] != 0u) {
        uint32_t b = m->buckets[slot];
        if (b != LNV_MOT_TOMBSTONE && ents[b - 1u].node.id == node_id) return b - 1u;
        slot = (slot + 1u) & mask;
    }
    return UINT32_MAX;
}

static LNV_UI_NOINLINE_ void lnv_uimotion_bucket_set_(LnvUiMotion_ *m, uint64_t id, uint32_t val)
{
    const LnvUiMotionEntry_ *ents = (const LnvUiMotionEntry_ *)m->entries.data;
    uint32_t mask = m->bucket_cap - 1u;
    uint32_t slot = lnv_uimotion_hash_(id) & mask;
    uint32_t tomb = UINT32_MAX;
    while (m->buckets[slot] != 0u) {
        uint32_t b = m->buckets[slot];
        if (b == LNV_MOT_TOMBSTONE) {
            if (tomb == UINT32_MAX) tomb = slot;
        } else if (ents[b - 1u].node.id == id) {
            m->buckets[slot] = val;
            return;
        }
        slot = (slot + 1u) & mask;
    }
    if (val != LNV_MOT_TOMBSTONE) {
        if (tomb != UINT32_MAX) m->buckets[tomb] = val;
        else { m->buckets[slot] = val; m->bucket_used++; }
    }
}

static LNV_UI_NOINLINE_ uint32_t lnv_uimotion_get_or_add_(LnvUi *ui, LnvUiMotion_ *m, LnvNode node)
{
    uint32_t idx = lnv_uimotion_find_idx_(m, node.id);
    LnvUiMotionEntry_ fresh;
    if (idx != UINT32_MAX) return idx;
    if ((size_t)(m->bucket_used + 1u) * 2u >= (size_t)m->bucket_cap) {
        uint32_t nc = m->bucket_cap == 0u ? 16u
                                          : ((m->entries.count * 4u >= (size_t)m->bucket_cap) ? m->bucket_cap * 2u : m->bucket_cap);
        uint32_t *nb = (uint32_t *)lnv_alloc(ui->alloc, (size_t)nc * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
        const LnvUiMotionEntry_ *ents = (const LnvUiMotionEntry_ *)m->entries.data;
        uint32_t i;
        if (nb == NULL) return UINT32_MAX;
        memset(nb, 0, (size_t)nc * sizeof(uint32_t));
        if (m->buckets != NULL) {
            lnv_free(ui->alloc, m->buckets, (size_t)m->bucket_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
        }
        m->buckets = nb;
        m->bucket_cap = nc;
        m->bucket_used = 0u;
        for (i = 0u; i < (uint32_t)m->entries.count; ++i) lnv_uimotion_bucket_set_(m, ents[i].node.id, i + 1u);
    }
    memset(&fresh, 0, sizeof(fresh));
    fresh.node = node;
    if (lnv_vec_push(&m->entries, &fresh) != LNV_OK) return UINT32_MAX;
    idx = (uint32_t)(m->entries.count - 1u);
    lnv_uimotion_bucket_set_(m, node.id, idx + 1u);
    return idx;
}

static LNV_UI_NOINLINE_ void lnv_uimotion_remove_idx_(LnvUi *ui, LnvUiMotion_ *m, uint32_t idx)
{
    LnvUiMotionEntry_ *ents = (LnvUiMotionEntry_ *)m->entries.data;
    uint32_t last = (uint32_t)(m->entries.count - 1u);
    LnvNode removed = ents[idx].node;
    LnvUiNode_ *rn = lnv_ui_get_node_(ui, removed);
    if (rn != NULL) rn->layout.motion_flags &= (uint8_t)(0xFFu ^ LNV_UI_MOT_ACTIVE);
    lnv_uimotion_bucket_set_(m, removed.id, LNV_MOT_TOMBSTONE);
    if (idx != last) {
        LnvUiMotionEntry_ moved = ents[last];
        lnv_uimotion_bucket_set_(m, moved.node.id, idx + 1u);
        ents[idx] = moved;
    }
    m->entries.count--;
}

/* ==== Compact property readers & spring helpers ============================================== */

static LNV_UI_NOINLINE_ bool lnv_uimotion_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, LnvValue *out)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    if (pe == NULL) return false;
    (void)lnv_uiprop_eval_(ui, n, pe, out);
    return true;
}

static LNV_UI_NOINLINE_ uint32_t lnv_uimotion_prop_bits_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid)
{
    LnvValue v;
    if (!lnv_uimotion_prop_(ui, n, pid, &v)) return 0u;
    return v.type == LNV_VALUE_BOOL ? (uint32_t)v.u.b : (v.type == LNV_VALUE_FLAGS ? v.u.bits : 0u);
}

static LNV_UI_NOINLINE_ int64_t lnv_uimotion_prop_dur_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid)
{
    LnvValue v;
    return lnv_uimotion_prop_(ui, n, pid, &v) && v.type == LNV_VALUE_DURATION ? v.u.duration_ns : 0;
}

static LNV_UI_NOINLINE_ float lnv_uimotion_prop_float_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, float def)
{
    LnvValue v;
    return lnv_uimotion_prop_(ui, n, pid, &v) && v.type == LNV_VALUE_FLOAT ? v.u.f : def;
}

static LNV_UI_NOINLINE_ bool lnv_uimotion_eval_spring4_(LnvUiMotionEntry_ *e, int64_t now)
{
    float omega = 6.28318530718f / (e->spring_resp_s > 0.001f ? e->spring_resp_s : LNV_MOT_MOVE_DEF_S);
    float zeta = 1.0f - e->spring_bounce;
    LnvSpringParams sp;
    double dt = now > e->spring_start_ns ? (double)(now - e->spring_start_ns) * 1e-9 : 0.0;
    bool all_settled = true;
    int k;
    if (zeta < 0.05f) zeta = 0.05f;
    sp = lnv_spring_from_ratio(zeta, omega * omega);
    sp.rest_delta = 0.05f;
    sp.rest_velocity = 0.25f;
    for (k = 0; k < 4; ++k) {
        LnvSpringSample samp;
        lnv_spring_eval(&sp, e->sp[k].from, e->sp[k].target, e->sp[k].vel0, dt, &samp);
        e->sp[k].cur = samp.value;
        e->sp[k].cur_vel = samp.velocity;
        if (!samp.settled) all_settled = false;
    }
    return all_settled;
}

static LNV_UI_NOINLINE_ void lnv_uimotion_set_spring4_(LnvUiMotionEntry_ *e, const float s[4],
                                                       const float d[4], const float v[4])
{
    int k;
    for (k = 0; k < 4; ++k) {
        e->sp[k].from = e->sp[k].cur = s[k];
        e->sp[k].vel0 = e->sp[k].cur_vel = v[k];
        e->sp[k].target = d[k];
    }
}

static LNV_UI_NOINLINE_ bool lnv_uimotion_vp_resized_(const LnvUiMotion_ *m, LnvViewportId vp)
{
    uint32_t i;
    if (vp == LNV_VIEWPORT_MAIN) return m->vp_state[0].resized;
    for (i = 1u; i <= LNV_UI_MAX_VIEWPORTS; ++i) {
        if (m->vp_state[i].valid && m->vp_state[i].id == vp) return m->vp_state[i].resized;
    }
    return false;
}

static LNV_UI_NOINLINE_ void lnv_uimotion_sync_vp_slot_(LnvUiMotVpState_ *st, LnvViewportId id,
                                                        float w, float h, float sc)
{
    st->resized = st->valid && st->id == id && (w != st->w || h != st->h || sc != st->scale);
    st->id = id;
    st->w = w;
    st->h = h;
    st->scale = sc;
    st->valid = true;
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
    if (n == NULL) return;
    n->layout.motion_flags &= (uint8_t)(0xFFu ^ LNV_UI_MOT_WAS_VISIBLE);
    if ((n->layout.motion_flags & LNV_UI_MOT_ACTIVE) != 0u) {
        uint32_t idx = lnv_uimotion_find_idx_(m, n->self_handle.id);
        if (idx != UINT32_MAX) {
            LnvUiMotionEntry_ *e = &((LnvUiMotionEntry_ *)m->entries.data)[idx];
            e->kinds &= (uint8_t)(0xFFu ^ (LNV_MOT_K_ENTER | LNV_MOT_K_MOVE));
            if (e->kinds == 0u) lnv_uimotion_remove_idx_(ui, m, idx);
        }
    }
    for (ch = n->first_child; ch.id != 0u;) {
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
    for (ch = n->first_child; ch.id != 0u;) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        if ((cn->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) == 0u) lnv_uimotion_mark_vis_rec_(ui, cn);
        ch = cn->next_sibling;
    }
}

static LNV_UI_NOINLINE_ void lnv_uimotion_dir_offset_(uint8_t flags, float dist, float *out_dx, float *out_dy)
{
    float dx = 0.0f, dy = 0.0f;
    if ((flags & LNV_MOT_FLAG_LEFT) != 0u) dx += dist;
    if ((flags & LNV_MOT_FLAG_RIGHT) != 0u) dx -= dist;
    if ((flags & LNV_MOT_FLAG_UP) != 0u) dy += dist;
    if ((flags & LNV_MOT_FLAG_DOWN) != 0u) dy -= dist;
    *out_dx = dx;
    *out_dy = dy;
}

/* ==== Enter & stagger ======================================================================== */

static LNV_UI_NOINLINE_ void lnv_uimotion_try_enter_node_(LnvUi *ui, LnvUiMotion_ *m, LnvUiNode_ *n,
                                                          int64_t now, bool reduced)
{
    uint32_t raw_flags, eff, idx;
    bool eligible = false;
    float dx = 0.0f, dy = 0.0f, dist, sc;
    int64_t dur;
    LnvUiMotionEntry_ *e;

    if ((n->layout_cache.flags & LNV_UI_HOT_FLAG_MOTION) == 0u ||
        (n->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) != 0u) {
        return;
    }
    idx = lnv_uimotion_find_idx_(m, n->self_handle.id);
    if (idx != UINT32_MAX) {
        e = &((LnvUiMotionEntry_ *)m->entries.data)[idx];
        if (e->update_gen == m->update_gen && (e->kinds & LNV_MOT_K_ENTER) != 0u) return;
    }

    raw_flags = lnv_uimotion_prop_bits_(ui, n, LNV_PROP_ENTER_MOTION);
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
    if (idx == UINT32_MAX) return;
    e = &((LnvUiMotionEntry_ *)m->entries.data)[idx];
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

static LNV_UI_NOINLINE_ void lnv_uimotion_try_enter_rec_(LnvUi *ui, LnvUiMotion_ *m, LnvUiNode_ *n,
                                                         int64_t now, bool reduced)
{
    LnvNode ch;
    if (n == NULL || !n->layout.has_arranged || n->layout_cache.visibility != 0u ||
        (n->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u) {
        return;
    }
    lnv_uimotion_try_enter_node_(ui, m, n, now, reduced);
    for (ch = n->first_child; ch.id != 0u;) {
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
    const LnvNode *batch = (const LnvNode *)m->enter_batch.data;
    LnvUiMotionEntry_ *ents = (LnvUiMotionEntry_ *)m->entries.data;
    size_t i;
    for (i = 0u; i < m->enter_batch.count; ++i) {
        LnvUiNode_ *n = lnv_ui_get_node_(ui, batch[i]);
        const LnvUiNode_ *p;
        int64_t stagger;
        uint32_t idx, step = 0u;
        LnvNode ch;
        if (n == NULL || n->parent.id == 0u) continue;
        idx = lnv_uimotion_find_idx_(m, batch[i].id);
        if (idx == UINT32_MAX || ents[idx].staggered) continue;
        p = lnv_ui_get_node_(ui, n->parent);
        if (p == NULL) continue;
        stagger = lnv_uimotion_prop_dur_(ui, p, LNV_PROP_MOTION_STAGGER);
        if (stagger <= 0) continue;
        for (ch = p->first_child; ch.id != 0u;) {
            const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
            uint32_t cidx;
            if (cn == NULL) break;
            cidx = lnv_uimotion_find_idx_(m, ch.id);
            if (cidx != UINT32_MAX) {
                LnvUiMotionEntry_ *ce = &ents[cidx];
                if (ce->update_gen == m->update_gen && (ce->kinds & LNV_MOT_K_ENTER) != 0u && !ce->staggered) {
                    ce->delay_ns = (int64_t)(step > LNV_MOT_MAX_STAGGER ? LNV_MOT_MAX_STAGGER : step) * stagger;
                    ce->staggered = 1u;
                    step++;
                }
            }
            ch = cn->next_sibling;
        }
    }
}

/* ==== Move motion ============================================================================ */

static LNV_UI_NOINLINE_ void lnv_uimotion_start_move_(LnvUi *ui, LnvUiMotion_ *m, LnvUiNode_ *n,
                                                      LnvRect start_local, const float vel0[4],
                                                      bool from_reparent, int64_t now, bool reduced)
{
    LnvViewportId vp;
    uint32_t idx;
    float s[4], d[4], cur_s[4], cur_v[4], resp_s, bounce;
    int64_t dur;
    bool move_on = false;
    LnvUiMotionEntry_ *e;
    int k;

    if (n->parent.id != 0u) {
        const LnvUiNode_ *pn = lnv_ui_get_node_(ui, n->parent);
        if (pn != NULL &&
            (pn->widget_id == LNV_WIDGET_LIST_VIEW || pn->widget_id == LNV_WIDGET_TREE_VIEW ||
             pn->widget_id == LNV_WIDGET_TABLE_VIEW || pn->widget_id == LNV_WIDGET_SCROLL_VIEW ||
             pn->widget_id == LNV_WIDGET_SCROLL_AREA)) {
            return;
        }
    }

    vp = lnv_ui_node_viewport_(ui, n->self_handle);
    if ((n->layout_cache.flags & LNV_UI_HOT_FLAG_MOTION) != 0u) {
        move_on = lnv_uimotion_prop_bits_(ui, n, LNV_PROP_MOVE_MOTION) != 0u;
    }
    idx = lnv_uimotion_find_idx_(m, n->self_handle.id);

    if (!move_on || reduced || lnv_uimotion_vp_resized_(m, vp)) {
        if (idx != UINT32_MAX) {
            e = &((LnvUiMotionEntry_ *)m->entries.data)[idx];
            e->kinds &= (uint8_t)(0xFFu ^ LNV_MOT_K_MOVE);
            if (e->kinds == 0u) lnv_uimotion_remove_idx_(ui, m, idx);
        }
        return;
    }

    s[0] = start_local.x;     s[1] = start_local.y;     s[2] = start_local.w;     s[3] = start_local.h;
    d[0] = n->layout.bounds.x; d[1] = n->layout.bounds.y; d[2] = n->layout.bounds.w; d[3] = n->layout.bounds.h;
    dur = lnv_uimotion_prop_dur_(ui, n, LNV_PROP_MOTION_DURATION);
    resp_s = dur > 0 ? (float)((double)dur * 1e-9) : LNV_MOT_MOVE_DEF_S;
    bounce = lnv_uimotion_prop_float_(ui, n, LNV_PROP_MOTION_BOUNCE, 0.0f);

    if (idx != UINT32_MAX && (((LnvUiMotionEntry_ *)m->entries.data)[idx].kinds & LNV_MOT_K_MOVE) != 0u) {
        bool same = !from_reparent;
        e = &((LnvUiMotionEntry_ *)m->entries.data)[idx];
        for (k = 0; k < 4; ++k) {
            if (fabsf(e->sp[k].target - d[k]) >= 0.01f) same = false;
            cur_s[k] = from_reparent ? s[k] : e->sp[k].cur;
            cur_v[k] = from_reparent ? vel0[k] : e->sp[k].cur_vel;
        }
        if (same) return;
        e->viewport = vp;
        e->spring_start_ns = now;
        e->spring_resp_s = resp_s;
        e->spring_bounce = bounce;
        e->anchored = 1u;
        lnv_uimotion_set_spring4_(e, cur_s, d, cur_v);
        return;
    }

    for (k = 0; k < 4; ++k) {
        if (fabsf(d[k] - s[k]) >= 0.5f || fabsf(vel0[k]) >= 0.25f) break;
    }
    if (k == 4) return;

    idx = lnv_uimotion_get_or_add_(ui, m, n->self_handle);
    if (idx == UINT32_MAX) return;
    e = &((LnvUiMotionEntry_ *)m->entries.data)[idx];
    e->viewport = vp;
    e->kinds |= (uint8_t)LNV_MOT_K_MOVE;
    if (!e->anchored) e->anchored = (ui->render2d == NULL) ? 1u : 0u;
    e->spring_start_ns = now;
    e->spring_resp_s = resp_s;
    e->spring_bounce = bounce;
    lnv_uimotion_set_spring4_(e, s, d, vel0);
    n->layout.motion_flags |= (uint8_t)LNV_UI_MOT_ACTIVE;
}

static LNV_UI_NOINLINE_ bool lnv_uimotion_step_active_(LnvUi *ui, LnvUiMotion_ *m, int64_t now, bool reduced)
{
    bool any_unanchored = false;
    size_t i = m->entries.count;
    while (i > 0u) {
        LnvUiMotionEntry_ *e;
        --i;
        e = &((LnvUiMotionEntry_ *)m->entries.data)[i];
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
        if ((e->kinds & LNV_MOT_K_MOVE) != 0u) {
            if (reduced || lnv_uimotion_vp_resized_(m, e->viewport) || lnv_uimotion_eval_spring4_(e, now)) {
                e->kinds &= (uint8_t)(0xFFu ^ LNV_MOT_K_MOVE);
            }
        }
        if (e->kinds == 0u) lnv_uimotion_remove_idx_(ui, m, (uint32_t)i);
    }
    return any_unanchored;
}

/* ==== Hook implementations =================================================================== */

static LNV_UI_NOINLINE_ void lnv_uimotion_finish_(LnvUi *ui)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    const LnvUiMotionEntry_ *ents;
    uint32_t i;
    if (m == NULL) return;
    ents = (const LnvUiMotionEntry_ *)m->entries.data;
    for (i = 0u; i < (uint32_t)m->entries.count; ++i) {
        LnvUiNode_ *n = lnv_ui_get_node_(ui, ents[i].node);
        if (n != NULL) n->layout.motion_flags &= (uint8_t)(0xFFu ^ (LNV_UI_MOT_ACTIVE | LNV_UI_MOT_HIDDEN_BY_FLY));
    }
    m->entries.count = 0u;
    if (m->buckets != NULL) memset(m->buckets, 0, (size_t)m->bucket_cap * sizeof(uint32_t));
    m->bucket_used = 0u;
    m->head.has_vp_exits = false;
    m->head.has_flies = false;
    m->head.has_unanchored = false;
}

static void lnv_uimotion_destroy_(LnvUi *ui)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    if (m == NULL) return;
    lnv_uimotion_finish_(ui);
    if (m->buckets != NULL) {
        lnv_free(ui->alloc, m->buckets, (size_t)m->bucket_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    lnv_vec_destroy(&m->entries);
    lnv_vec_destroy(&m->arranged);
    lnv_vec_destroy(&m->hidden);
    lnv_vec_destroy(&m->enter_batch);
    lnv_vec_destroy(&m->moved);
    lnv_vec_destroy(&m->reparented);
    ui->motion = NULL;
    lnv_free(ui->alloc, m, sizeof(*m), LNV_ALIGNOF(LnvUiMotion_));
}

static bool lnv_uimotion_needs_frame_(const LnvUi *ui, int64_t *io_deadline_ns)
{
    const LnvUiMotion_ *m = (const LnvUiMotion_ *)ui->motion;
    const LnvUiMotionEntry_ *ents;
    int64_t now, earliest = INT64_MAX;
    size_t i;
    if (m == NULL || m->entries.count == 0u) return false;
    ents = (const LnvUiMotionEntry_ *)m->entries.data;
    now = ui->has_frame ? ui->frame.time_ns : 0;
    for (i = 0u; i < m->entries.count; ++i) {
        int64_t t0;
        if (!ents[i].anchored || (ents[i].kinds & (uint8_t)(0xFFu ^ LNV_MOT_K_ENTER)) != 0u) return true;
        t0 = ents[i].start_ns + ents[i].delay_ns;
        if (now >= t0) return true;
        if (t0 < earliest) earliest = t0;
    }
    if (io_deadline_ns != NULL && earliest < *io_deadline_ns) *io_deadline_ns = earliest;
    return false;
}

static void lnv_uimotion_begin_update_(LnvUi *ui)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    uint32_t vi;
    if (m == NULL) return;
    if (ui->has_frame) {
        float sc = ui->frame.content_scale > 0.0f ? ui->frame.content_scale : 1.0f;
        lnv_uimotion_sync_vp_slot_(&m->vp_state[0], LNV_VIEWPORT_MAIN, ui->frame.width, ui->frame.height, sc);
    }
    for (vi = 0u; vi < LNV_UI_MAX_VIEWPORTS; ++vi) {
        if (ui->viewports[vi].active) {
            float sc = ui->viewports[vi].metrics.content_scale > 0.0f ? ui->viewports[vi].metrics.content_scale : 1.0f;
            lnv_uimotion_sync_vp_slot_(&m->vp_state[vi + 1u], ui->viewports[vi].id,
                                       ui->viewports[vi].metrics.width, ui->viewports[vi].metrics.height, sc);
        } else {
            m->vp_state[vi + 1u].valid = false;
            m->vp_state[vi + 1u].resized = false;
        }
    }
}

static void lnv_uimotion_on_arrange_(LnvUi *ui, LnvUiNode_ *n, LnvRect prev_bounds, bool was_arranged)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    if (m == NULL) return;
    if ((n->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) == 0u) {
        if (n->layout_cache.visibility == 0u && (n->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) == 0u) {
            (void)lnv_vec_push(&m->arranged, &n->self_handle);
        }
    } else if (was_arranged && (n->dirty & LNV_UI_DIRTY_MOT_MOVED) == 0u &&
               ((n->layout_cache.flags & LNV_UI_HOT_FLAG_MOTION) != 0u ||
                (n->layout.motion_flags & LNV_UI_MOT_ACTIVE) != 0u)) {
        LnvUiMotMoved_ mv;
        mv.node = n->self_handle;
        mv.old_rect = prev_bounds;
        if (lnv_vec_push(&m->moved, &mv) == LNV_OK) n->dirty |= (uint16_t)LNV_UI_DIRTY_MOT_MOVED;
    }
}

static void lnv_uimotion_end_layout_(LnvUi *ui)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    int64_t now;
    bool reduced, any_unanchored;
    size_t i;
    if (m == NULL) return;
    m->update_gen++;
    now = ui->has_frame ? ui->frame.time_ns : 0;
    reduced = lnv_uimotion_reduced_(ui);

    if (ui->has_frame) {
        if (m->has_clock_gen && ui->frame.clock_generation != m->last_clock_gen) lnv_uimotion_finish_(ui);
        m->last_clock_gen = ui->frame.clock_generation;
        m->has_clock_gen = true;
    }

    any_unanchored = lnv_uimotion_step_active_(ui, m, now, reduced);

    for (i = 0u; i < m->hidden.count; ++i) {
        LnvUiNode_ *n = lnv_ui_get_node_(ui, ((const LnvNode *)m->hidden.data)[i]);
        if (n != NULL && !lnv_uimotion_is_visible_now_(ui, n)) lnv_uimotion_clear_vis_rec_(ui, m, n);
    }
    m->hidden.count = 0u;

    for (i = 0u; i < m->reparented.count; ++i) {
        const LnvUiMotReparent_ *rep = &((const LnvUiMotReparent_ *)m->reparented.data)[i];
        LnvUiNode_ *n = lnv_ui_get_node_(ui, rep->node);
        if (n == NULL) continue;
        n->layout.motion_flags &= (uint8_t)(0xFFu ^ LNV_UI_MOT_REPARENTED);
        n->dirty &= (uint16_t)(0xFFFFu ^ LNV_UI_DIRTY_MOT_MOVED);
        if ((n->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) != 0u && lnv_uimotion_is_visible_now_(ui, n) &&
            lnv_ui_node_viewport_(ui, rep->node) == rep->old_vp) {
            LnvRect cw = lnv_node_window_bounds(ui, rep->node);
            LnvRect sl = lnv_rect(rep->old_win.x - (cw.x - n->layout.bounds.x),
                                  rep->old_win.y - (cw.y - n->layout.bounds.y),
                                  rep->old_win.w, rep->old_win.h);
            lnv_uimotion_start_move_(ui, m, n, sl, rep->vel, true, now, reduced);
        }
    }
    m->reparented.count = 0u;

    for (i = 0u; i < m->moved.count; ++i) {
        static const float k_zv[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        const LnvUiMotMoved_ *mv = &((const LnvUiMotMoved_ *)m->moved.data)[i];
        LnvUiNode_ *n = lnv_ui_get_node_(ui, mv->node);
        if (n == NULL || (n->dirty & LNV_UI_DIRTY_MOT_MOVED) == 0u) continue;
        n->dirty &= (uint16_t)(0xFFFFu ^ LNV_UI_DIRTY_MOT_MOVED);
        if ((n->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) != 0u && lnv_uimotion_is_visible_now_(ui, n)) {
            lnv_uimotion_start_move_(ui, m, n, mv->old_rect, k_zv, false, now, reduced);
        }
    }
    m->moved.count = 0u;

    if (m->arranged.count > 0u) {
        const LnvNode *arr = (const LnvNode *)m->arranged.data;
        m->enter_batch.count = 0u;
        for (i = 0u; i < m->arranged.count; ++i) {
            LnvUiNode_ *n = lnv_ui_get_node_(ui, arr[i]);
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
            LnvUiNode_ *n = lnv_ui_get_node_(ui, arr[i]);
            if (n != NULL && lnv_uimotion_is_visible_now_(ui, n)) lnv_uimotion_mark_vis_rec_(ui, n);
        }
        m->arranged.count = 0u;
    }

    if (!any_unanchored) {
        const LnvUiMotionEntry_ *ents = (const LnvUiMotionEntry_ *)m->entries.data;
        for (i = 0u; i < m->entries.count; ++i) {
            if (!ents[i].anchored) { any_unanchored = true; break; }
        }
    }
    m->head.has_unanchored = any_unanchored;
}

static void lnv_uimotion_on_visibility_(LnvUi *ui, LnvUiNode_ *n, uint8_t old_vis, uint8_t new_vis)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    if (m == NULL) return;
    if (old_vis != 0u && new_vis == 0u) (void)lnv_vec_push(&m->arranged, &n->self_handle);
    else if (old_vis == 0u && new_vis != 0u) (void)lnv_vec_push(&m->hidden, &n->self_handle);
}

static bool lnv_uimotion_on_node_destroy_(LnvUi *ui, LnvNode node, LnvNode old_parent, LnvViewportId vp,
                                          LnvRect local_bounds, LnvRect win_bounds, bool was_visible)
{
    (void)ui; (void)node; (void)old_parent; (void)vp;
    (void)local_bounds; (void)win_bounds; (void)was_visible;
    return false;
}

static void lnv_uimotion_on_node_reclaim_(LnvUi *ui, LnvUiNode_ *n)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    uint32_t idx;
    if (m == NULL || (n->layout.motion_flags & LNV_UI_MOT_ACTIVE) == 0u) return;
    idx = lnv_uimotion_find_idx_(m, n->self_handle.id);
    if (idx != UINT32_MAX) lnv_uimotion_remove_idx_(ui, m, idx);
}

static void lnv_uimotion_on_node_detach_(LnvUi *ui, LnvUiNode_ *n, LnvNode old_parent, LnvViewportId old_vp,
                                         LnvRect win_bounds)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    (void)old_parent;
    if (m == NULL) return;
    (void)lnv_vec_push(&m->hidden, &n->self_handle);
    if ((n->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) != 0u &&
        (n->layout.motion_flags & LNV_UI_MOT_REPARENTED) == 0u &&
        ((n->layout_cache.flags & LNV_UI_HOT_FLAG_MOTION) != 0u ||
         (n->layout.motion_flags & LNV_UI_MOT_ACTIVE) != 0u)) {
        LnvUiMotReparent_ rep;
        uint32_t idx = lnv_uimotion_find_idx_(m, n->self_handle.id);
        memset(&rep, 0, sizeof(rep));
        rep.node = n->self_handle;
        rep.old_vp = old_vp;
        rep.old_win = win_bounds;
        if (idx != UINT32_MAX) {
            const LnvUiMotionEntry_ *e = &((const LnvUiMotionEntry_ *)m->entries.data)[idx];
            if ((e->kinds & LNV_MOT_K_MOVE) != 0u) {
                float ox = win_bounds.x - n->layout.bounds.x;
                float oy = win_bounds.y - n->layout.bounds.y;
                rep.old_win = lnv_rect(ox + e->sp[0].cur, oy + e->sp[1].cur, e->sp[2].cur, e->sp[3].cur);
                rep.vel[0] = e->sp[0].cur_vel;
                rep.vel[1] = e->sp[1].cur_vel;
                rep.vel[2] = e->sp[2].cur_vel;
                rep.vel[3] = e->sp[3].cur_vel;
            }
        }
        if (lnv_vec_push(&m->reparented, &rep) == LNV_OK) n->layout.motion_flags |= (uint8_t)LNV_UI_MOT_REPARENTED;
    }
}

static void lnv_uimotion_on_popup_open_(LnvUi *ui, LnvNode content, LnvViewportId vp)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    (void)vp;
    if (m != NULL) (void)lnv_vec_push(&m->arranged, &content);
}

static void lnv_uimotion_on_popup_close_(LnvUi *ui, const LnvUiPopupEntry_ *pe, bool was_visible, LnvRect win_bounds)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    (void)was_visible; (void)win_bounds;
    if (m != NULL && pe != NULL) (void)lnv_vec_push(&m->hidden, &pe->content);
}

static void lnv_uimotion_on_viewport_destroy_(LnvUi *ui, LnvViewportId vp)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    size_t i;
    if (m == NULL) return;
    for (i = m->entries.count; i > 0u;) {
        --i;
        if (((const LnvUiMotionEntry_ *)m->entries.data)[i].viewport == vp) lnv_uimotion_remove_idx_(ui, m, (uint32_t)i);
    }
}

static bool lnv_uimotion_draw_node_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *n,
                                    LnvRect *io_box, float *io_opacity, uint32_t *io_pushes)
{
    const LnvUiMotion_ *m = (const LnvUiMotion_ *)ui->motion;
    uint32_t idx;
    const LnvUiMotionEntry_ *e;
    if ((n->layout.motion_flags & LNV_UI_MOT_HIDDEN_BY_FLY) != 0u) return false;
    if (m == NULL) return true;
    idx = lnv_uimotion_find_idx_(m, n->self_handle.id);
    if (idx == UINT32_MAX) return true;
    e = &((const LnvUiMotionEntry_ *)m->entries.data)[idx];

    if ((e->kinds & LNV_MOT_K_MOVE) != 0u) {
        io_box->x = e->sp[0].cur;
        io_box->y = e->sp[1].cur;
        io_box->w = fmaxf(0.0f, e->sp[2].cur);
        io_box->h = fmaxf(0.0f, e->sp[3].cur);
    }

    if ((e->kinds & (LNV_MOT_K_ENTER | LNV_MOT_K_EXIT)) != 0u) {
        float rem = 1.0f - e->p, dx = 0.0f, dy = 0.0f, tx, ty, sc = 1.0f;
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
    (void)ui; (void)canvas; (void)parent;
}

static void lnv_uimotion_draw_viewport_exits_(LnvUi *ui, LnvViewportId viewport, LnvCanvas *canvas,
                                              float vp_w, float vp_h)
{
    (void)ui; (void)viewport; (void)canvas; (void)vp_w; (void)vp_h;
}

static void lnv_uimotion_draw_viewport_flies_(LnvUi *ui, LnvViewportId viewport, LnvCanvas *canvas)
{
    (void)ui; (void)viewport; (void)canvas;
}

static void lnv_uimotion_on_viewport_drawn_(LnvUi *ui, LnvViewportId viewport)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    LnvUiMotionEntry_ *ents;
    int64_t now;
    bool any_left = false;
    size_t i;
    if (m == NULL) return;
    ents = (LnvUiMotionEntry_ *)m->entries.data;
    now = ui->has_frame ? ui->frame.time_ns : 0;
    for (i = 0u; i < m->entries.count; ++i) {
        if (!ents[i].anchored) {
            if (ents[i].viewport == viewport) {
                ents[i].anchored = 1u;
                ents[i].start_ns = now;
                ents[i].spring_start_ns = now;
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
    lnv_vec_init(&m->moved, ui->alloc, sizeof(LnvUiMotMoved_), LNV_ALIGNOF(LnvUiMotMoved_));
    lnv_vec_init(&m->reparented, ui->alloc, sizeof(LnvUiMotReparent_), LNV_ALIGNOF(LnvUiMotReparent_));
    ui->motion = &m->head;

    lnv_uimotion_mark_vis_rec_(ui, lnv_ui_get_node_(ui, ui->root));
    for (vi = 0u; vi < LNV_UI_MAX_VIEWPORTS; ++vi) {
        if (ui->viewports[vi].active) lnv_uimotion_mark_vis_rec_(ui, lnv_ui_get_node_(ui, ui->viewports[vi].root));
    }
    for (pi = 0u; pi < ui->popups.count; ++pi) {
        lnv_uimotion_mark_vis_rec_(ui, lnv_ui_get_node_(ui, LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, pi)->content));
    }
    return LNV_OK;
}
