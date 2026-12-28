/*
 * Lunivect UI - Control enter, exit, move, and shared-element motion (T6-FX-10, RFC-0046).
 * Linked only when the application calls lnv_ui_enable_motion.
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"
#include "lunivect/ui_drag.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#define LNV_MOT_FLAG_FADE   0x01u
#define LNV_MOT_FLAG_UP     0x02u
#define LNV_MOT_FLAG_DOWN   0x04u
#define LNV_MOT_FLAG_LEFT   0x08u
#define LNV_MOT_FLAG_RIGHT  0x10u
#define LNV_MOT_FLAG_SCALE  0x20u
#define LNV_MOT_FLAG_APPEAR 0x40u

#define LNV_MOT_K_ENTER     0x01u
#define LNV_MOT_K_MOVE      0x04u
#define LNV_MOT_K_FLY       0x08u
#define LNV_MOT_K_ROW_TOP   0x10u

#define LNV_MOT_ENTER_DEF_NS   250000000LL
#define LNV_MOT_EXIT_DEF_NS    150000000LL
#define LNV_MOT_REDUCED_MAX_NS 150000000LL
#define LNV_MOT_MOVE_DEF_S     0.35f
#define LNV_MOT_MAX_STAGGER    20u
#define LNV_MOT_MAX_ROW_EXITS  256u
#define LNV_MOT_MAX_ROW_RNGS   1024u /* each change goes through them; new rows beyond that do not come in, they are just there */
#define LNV_MOT_FIRST_NS       (17LL * LNV_NS_PER_MS)
#define LNV_MOT_TOMBSTONE      UINT32_MAX

typedef struct LnvUiMotSpring_ {
    float from, target, vel0, cur, cur_vel;
} LnvUiMotSpring_;

typedef struct LnvUiMotionEntry_ {
    LnvNode node;
    LnvViewportId viewport;
    uint32_t update_gen;
    uint8_t kinds, flags, anchored, staggered;
    int64_t start_ns, delay_ns, duration_ns;
    float start_p, p, distance, scale;
    int64_t spring_start_ns;
    float spring_resp_s, spring_bounce;
    LnvUiMotSpring_ sp[4];
} LnvUiMotionEntry_;

typedef char lnv_uimotion_entry_size_check_[(sizeof(LnvUiMotionEntry_) <= 160u) ? 1 : -1];
typedef char lnv_uimotion_rect_layout_check_[(offsetof(LnvRect, x) == 0u && offsetof(LnvRect, y) == 4u &&
                                              offsetof(LnvRect, w) == 8u && offsetof(LnvRect, h) == 12u) ? 1 : -1];

typedef struct LnvUiMotExit_ {
    LnvNode root, parent;
    LnvViewportId viewport;
    LnvRect bounds;          /* parent-local for child exits, viewport-local for popup exits */
    uint64_t row_key;        /* RFC-0047: item_key / TreeView node_id for RESET cancellation */
    float row_dist;          /* distance from visible start edge (for 256-exit cap eviction) */
    uint8_t flags, anchored, is_live, is_popup, has_scrim;
    uint8_t stripped;        /* the application is through with it; before that the end leaves it to the tree */
    uint8_t row_depth, row_flags, from_reset;
    LnvColor8 scrim_col;
    int64_t start_ns, duration_ns;
    float start_p, p, distance, scale;
} LnvUiMotExit_;

typedef char lnv_uimotion_exit_size_check_[(sizeof(LnvUiMotExit_) <= 160u) ? 1 : -1];

typedef struct LnvUiMotRowBefore_ {
    uint64_t list_id;
    LnvNode node;
    uint64_t key;
    LnvRect rect;
    float vel[4];
    uint8_t visible;
} LnvUiMotRowBefore_;

typedef struct LnvUiMotRowAfter_ {
    uint64_t list_id;
    LnvNode node;
    uint64_t key;
    uint32_t index;
    int32_t match;           /* which one of row_before it was, or -1 */
    float dx, dy;
    uint8_t flags;
} LnvUiMotRowAfter_;

typedef struct LnvUiMotRng_ {
    uint64_t list_id;
    uint32_t first, count;
    uint8_t is_drop;
} LnvUiMotRng_;

typedef struct LnvUiMotId_ {
    uint64_t list_id;
    uint64_t id;
    uint8_t is_drop;
} LnvUiMotId_;

typedef struct LnvUiMotRowList_ {
    LnvNode list;            /* id 0: free */
    LnvRect view;
    uint32_t cols;
    uint8_t horiz, has_keys, had_reset, has_batch, committed, has_moves;
} LnvUiMotRowList_;

typedef struct LnvUiMotRect_ {
    LnvNode node;
    LnvRect rect;
    float shift;             /* of rect.y, because of `sticky` */
} LnvUiMotRect_;

typedef struct LnvUiMotMoveReq_ {
    LnvNode node;
    LnvViewportId old_vp;
    LnvRect rect;            /* local old bounds if !reparented; window old bounds if reparented */
    float vel[4];
    uint8_t reparented;
} LnvUiMotMoveReq_;

typedef struct LnvUiMotFlyOut_ {
    uint32_t id_str;         /* retained interned string ID in ui->strings */
    LnvViewportId viewport;
    LnvNode src;
    LnvRect win;
    float vel[4];
    uint8_t is_destroyed, from_fly, matched;
} LnvUiMotFlyOut_;

typedef struct LnvUiMotVpState_ {
    LnvViewportId id;
    float w, h, scale;
    bool valid, resized;
} LnvUiMotVpState_;

typedef struct LnvUiMotion_ {
    LnvUiMotionHead_ head;
    LnvVec entries;          /* LnvUiMotionEntry_ */
    LnvVec exits;            /* LnvUiMotExit_ (insertion order = original draw order) */
    uint32_t *buckets;       /* open addressing: 0 = empty, UINT32_MAX = tombstone, else idx + 1 */
    uint32_t bucket_cap, bucket_used;
    uint32_t exit_hint;      /* where the last exit was found: they are mostly asked for in their order */
    LnvVec arranged;         /* LnvNode */
    LnvVec hidden;           /* LnvUiMotRect_ */
    LnvVec moved;            /* LnvUiMotMoveReq_ (both normal layout moves and reparents) */
    LnvVec fly_out;          /* LnvUiMotFlyOut_ */
    LnvVec row_lists;        /* LnvUiMotRowList_ (RFC-0047) */
    LnvVec row_before;       /* LnvUiMotRowBefore_ */
    LnvVec row_after;        /* LnvUiMotRowAfter_ */
    LnvVec row_rngs;         /* LnvUiMotRng_ (new + dropped index ranges) */
    LnvVec row_ids;          /* LnvUiMotId_ (new + dropped node IDs) */
    LnvUiMotVpState_ vp_state[LNV_UI_MAX_VIEWPORTS + 1u];
    uint32_t update_gen, last_clock_gen;
    bool has_clock_gen;
} LnvUiMotion_;

typedef struct LnvUiMotEfx_ {
    uint32_t raw_flags;
    uint8_t eff;
    int64_t dur;
    float dist, sc;
} LnvUiMotEfx_;

static const struct { uint16_t off, sz, al; } lnv_mot_vecs_[] = {
    {(uint16_t)offsetof(LnvUiMotion_, entries),  (uint16_t)sizeof(LnvUiMotionEntry_), (uint16_t)LNV_ALIGNOF(LnvUiMotionEntry_)},
    {(uint16_t)offsetof(LnvUiMotion_, exits),    (uint16_t)sizeof(LnvUiMotExit_),     (uint16_t)LNV_ALIGNOF(LnvUiMotExit_)},
    {(uint16_t)offsetof(LnvUiMotion_, arranged), (uint16_t)sizeof(LnvNode),           (uint16_t)LNV_ALIGNOF(LnvNode)},
    {(uint16_t)offsetof(LnvUiMotion_, hidden),   (uint16_t)sizeof(LnvUiMotRect_),     (uint16_t)LNV_ALIGNOF(LnvUiMotRect_)},
    {(uint16_t)offsetof(LnvUiMotion_, moved),        (uint16_t)sizeof(LnvUiMotMoveReq_),   (uint16_t)LNV_ALIGNOF(LnvUiMotMoveReq_)},
    {(uint16_t)offsetof(LnvUiMotion_, fly_out),      (uint16_t)sizeof(LnvUiMotFlyOut_),    (uint16_t)LNV_ALIGNOF(LnvUiMotFlyOut_)},
    {(uint16_t)offsetof(LnvUiMotion_, row_lists),    (uint16_t)sizeof(LnvUiMotRowList_),   (uint16_t)LNV_ALIGNOF(LnvUiMotRowList_)},
    {(uint16_t)offsetof(LnvUiMotion_, row_before),   (uint16_t)sizeof(LnvUiMotRowBefore_), (uint16_t)LNV_ALIGNOF(LnvUiMotRowBefore_)},
    {(uint16_t)offsetof(LnvUiMotion_, row_after),    (uint16_t)sizeof(LnvUiMotRowAfter_),  (uint16_t)LNV_ALIGNOF(LnvUiMotRowAfter_)},
    {(uint16_t)offsetof(LnvUiMotion_, row_rngs),     (uint16_t)sizeof(LnvUiMotRng_),       (uint16_t)LNV_ALIGNOF(LnvUiMotRng_)},
    {(uint16_t)offsetof(LnvUiMotion_, row_ids),      (uint16_t)sizeof(LnvUiMotId_),        (uint16_t)LNV_ALIGNOF(LnvUiMotId_)},
};

static LNV_UI_NOINLINE_ bool mot_is_row_container_(const LnvUi *ui, const LnvUiNode_ *pn)
{
    LnvWidgetClassId k;
    if (pn == NULL) return false;
    k = lnv_ui_kind_(ui, pn);
    return k == LNV_WIDGET_LIST_VIEW || k == LNV_WIDGET_TREE_VIEW;
}

static LNV_UI_NOINLINE_ bool mot_parent_is_rows_(const LnvUi *ui, const LnvUiNode_ *n)
{
    return n != NULL && n->parent.id != 0u && mot_is_row_container_(ui, lnv_ui_get_node_(ui, n->parent));
}

static LNV_UI_NOINLINE_ LnvUiMotRowList_ *mot_find_rl_(LnvUiMotion_ *m, uint64_t list_id, bool create)
{
    LnvUiMotRowList_ *rls = (LnvUiMotRowList_ *)m->row_lists.data;
    size_t i, at = m->row_lists.count;
    for (i = 0u; i < m->row_lists.count; ++i) {
        if (rls[i].list.id == list_id) return &rls[i];
        if (rls[i].list.id == 0u) at = i;
    }
    if (!create) return NULL;
    if (at == m->row_lists.count) {
        if (lnv_vec_reserve(&m->row_lists, at + 1u) != LNV_OK) return NULL;
        m->row_lists.count++;
        rls = (LnvUiMotRowList_ *)m->row_lists.data;
    }
    memset(&rls[at], 0, sizeof(*rls));
    rls[at].list.id = list_id;
    return &rls[at];
}

static LNV_UI_NOINLINE_ LnvUiNode_ *mot_raw_node_(const LnvUi *ui, LnvNode h)
{
    uint64_t raw = lnv_ui_decode_handle_(ui, h.id);
    return raw != 0u ? (LnvUiNode_ *)lnv_handle_table_get(&ui->nodes, raw) : NULL;
}

/* `anchored`: a motion begins when it is first drawn. */
#define LNV_MOT_WAITS 0u /* not drawn yet; start_ns: since when, LNV_MOT_LATER: from the next update on */
#define LNV_MOT_RUNS  1u
#define LNV_MOT_DRAWN 2u /* start_ns: the frame that has drawn it */
#define LNV_MOT_LATER INT64_MAX

/* False: it waits. A frame has its time from before its update, which may have taken long, so of what passes between the first
 * picture and the second one no more counts than one frame. A viewport that is not drawn at all, minimised for example, does
 * not keep the others busy for more than a second. */
static LNV_UI_NOINLINE_ bool mot_runs_(uint8_t *anchored, int64_t *start, int64_t now)
{
    if (*anchored == LNV_MOT_WAITS) {
        if (*start > now) *start = now; /* LNV_MOT_LATER */
        if (now - *start < LNV_NS_PER_SEC) return false;
    }
    if (*anchored == LNV_MOT_DRAWN) {
        if (now <= *start) return true; /* the same frame once more: the next one is still the second */
        if (now - *start > LNV_MOT_FIRST_NS) *start = now - LNV_MOT_FIRST_NS;
    }
    *anchored = LNV_MOT_RUNS;
    return true;
}

static bool mot_reduced_(const LnvUi *ui)
{
    return ui->anim_driver != NULL && lnv_anim_driver_reduced_motion(ui->anim_driver);
}

static LNV_UI_NOINLINE_ void mot_push_hidden_(const LnvUi *ui, LnvUiMotion_ *m, const LnvUiNode_ *n)
{
    LnvUiMotRect_ hr;
    hr.node = n->self_handle;
    hr.rect = n->layout.bounds;
    hr.shift = lnv_uisticky_shift_(ui, n);
    (void)lnv_vec_push(&m->hidden, &hr);
}

/* ==== O(1) open-addressing hash table ======================================================== */

static LNV_UI_NOINLINE_ uint32_t mot_probe_(const LnvUiMotion_ *m, uint64_t id, uint32_t *out_idx)
{
    const LnvUiMotionEntry_ *ents = (const LnvUiMotionEntry_ *)m->entries.data;
    uint32_t mask, slot, tomb = UINT32_MAX;
    uint64_t h = id;
    if (out_idx != NULL) *out_idx = UINT32_MAX;
    if (m->bucket_cap == 0u || id == 0u) return UINT32_MAX;
    mask = m->bucket_cap - 1u;
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdULL;
    slot = (uint32_t)(h ^ (h >> 33)) & mask;
    while (m->buckets[slot] != 0u) {
        uint32_t b = m->buckets[slot];
        if (b == LNV_MOT_TOMBSTONE) {
            if (tomb == UINT32_MAX) tomb = slot;
        } else if (ents[b - 1u].node.id == id) {
            if (out_idx != NULL) *out_idx = b - 1u;
            return slot;
        }
        slot = (slot + 1u) & mask;
    }
    return tomb != UINT32_MAX ? tomb : slot;
}

static uint32_t mot_find_(const LnvUiMotion_ *m, uint64_t id)
{
    uint32_t idx;
    (void)mot_probe_(m, id, &idx);
    return idx;
}

static void mot_bput_(LnvUiMotion_ *m, uint64_t id, uint32_t val)
{
    uint32_t slot = mot_probe_(m, id, NULL);
    if (slot == UINT32_MAX) return;
    if (m->buckets[slot] == 0u && val != LNV_MOT_TOMBSTONE) m->bucket_used++;
    m->buckets[slot] = val;
}

static LNV_UI_NOINLINE_ uint32_t mot_get_or_add_(LnvUi *ui, LnvUiMotion_ *m, LnvNode node)
{
    uint32_t idx = mot_find_(m, node.id);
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
        for (i = 0u; i < (uint32_t)m->entries.count; ++i) mot_bput_(m, ents[i].node.id, i + 1u);
    }
    if (lnv_vec_reserve(&m->entries, m->entries.count + 1u) != LNV_OK) return UINT32_MAX;
    idx = (uint32_t)m->entries.count++;
    {
        LnvUiMotionEntry_ *e = &((LnvUiMotionEntry_ *)m->entries.data)[idx];
        memset(e, 0, sizeof(*e));
        e->node = node;
    }
    mot_bput_(m, node.id, idx + 1u);
    return idx;
}

static LNV_UI_NOINLINE_ void mot_refresh_flies_(LnvUiMotion_ *m)
{
    const LnvUiMotionEntry_ *ents = (const LnvUiMotionEntry_ *)m->entries.data;
    size_t i;
    bool flies = false, tops = false;
    for (i = 0u; i < m->entries.count; ++i) {
        if ((ents[i].kinds & LNV_MOT_K_FLY) != 0u) flies = true;
        if ((ents[i].kinds & LNV_MOT_K_ROW_TOP) != 0u) tops = true;
    }
    m->head.has_flies = flies;
    m->head.has_top_rows = tops;
}

static LNV_UI_NOINLINE_ void mot_remove_(LnvUi *ui, LnvUiMotion_ *m, uint32_t idx)
{
    LnvUiMotionEntry_ *ents = (LnvUiMotionEntry_ *)m->entries.data;
    uint32_t last = (uint32_t)(m->entries.count - 1u);
    LnvNode removed = ents[idx].node;
    bool was_special = (ents[idx].kinds & (LNV_MOT_K_FLY | LNV_MOT_K_ROW_TOP)) != 0u;
    LnvUiNode_ *rn = lnv_ui_get_node_(ui, removed);
    if (rn != NULL) rn->layout.motion_flags &= (uint8_t)(0xFFu ^ (LNV_UI_MOT_ACTIVE | LNV_UI_MOT_HIDDEN_BY_FLY));
    mot_bput_(m, removed.id, LNV_MOT_TOMBSTONE);
    if (idx != last) {
        mot_bput_(m, ents[last].node.id, idx + 1u);
        memcpy(&ents[idx], &ents[last], sizeof(*ents));
    }
    m->entries.count--;
    if (was_special) mot_refresh_flies_(m);
}

static LNV_UI_NOINLINE_ void lnv_uimotion_forget_(LnvUi *ui, LnvNode node)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    const uint32_t idx = mot_find_(m, node.id);
    if (idx != UINT32_MAX) mot_remove_(ui, m, idx);
}

/* ==== Property readers & math helpers ======================================================== */

static LNV_UI_NOINLINE_ bool mot_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, LnvValue *out)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    if (pe == NULL) return false;
    (void)lnv_uiprop_eval_(ui, n, pe, out);
    return true;
}

static LNV_UI_NOINLINE_ uint32_t mot_bits_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid)
{
    LnvValue v;
    if (!mot_prop_(ui, n, pid, &v)) return 0u;
    return v.type == LNV_VALUE_BOOL ? (uint32_t)v.u.b : (v.type == LNV_VALUE_FLAGS ? v.u.bits : 0u);
}

static LNV_UI_NOINLINE_ int64_t mot_dur_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid)
{
    LnvValue v;
    return mot_prop_(ui, n, pid, &v) && v.type == LNV_VALUE_DURATION ? v.u.duration_ns : 0;
}

static LNV_UI_NOINLINE_ float mot_flt_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, float def)
{
    LnvValue v;
    return mot_prop_(ui, n, pid, &v) && v.type == LNV_VALUE_FLOAT ? v.u.f : def;
}

static LNV_UI_NOINLINE_ void mot_dir_off_(uint8_t flags, float dist, float *out_dx, float *out_dy)
{
    float dx = 0.0f, dy = 0.0f;
    if ((flags & LNV_MOT_FLAG_LEFT) != 0u) dx += dist;
    if ((flags & LNV_MOT_FLAG_RIGHT) != 0u) dx -= dist;
    if ((flags & LNV_MOT_FLAG_UP) != 0u) dy += dist;
    if ((flags & LNV_MOT_FLAG_DOWN) != 0u) dy -= dist;
    *out_dx = dx;
    *out_dy = dy;
}

static LNV_UI_NOINLINE_ bool mot_read_efx_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId flag_prop,
                                           int64_t def_dur, bool reduced, LnvUiMotEfx_ *out)
{
    float dx, dy;
    if (n == NULL || (n->layout_cache.flags & LNV_UI_HOT_FLAG_MOTION) == 0u) return false;
    out->raw_flags = mot_bits_(ui, n, flag_prop);
    out->eff = (uint8_t)(out->raw_flags & 0x3Fu);
    if (reduced) out->eff &= (uint8_t)LNV_MOT_FLAG_FADE;
    if (out->eff == 0u) return false;
    out->dist = mot_flt_(ui, n, LNV_PROP_MOTION_DISTANCE, 16.0f);
    out->sc = mot_flt_(ui, n, LNV_PROP_MOTION_SCALE, 0.92f);
    mot_dir_off_(out->eff, out->dist, &dx, &dy);
    if ((out->eff & (LNV_MOT_FLAG_FADE | LNV_MOT_FLAG_SCALE)) == 0u && dx == 0.0f && dy == 0.0f) return false;
    out->dur = mot_dur_(ui, n, LNV_PROP_MOTION_DURATION);
    if (out->dur <= 0) out->dur = def_dur;
    if (reduced && out->dur > LNV_MOT_REDUCED_MAX_NS) out->dur = LNV_MOT_REDUCED_MAX_NS;
    return true;
}

static LNV_UI_NOINLINE_ float mot_ease_u_(LnvEaseKind preset, int64_t elapsed, int64_t dur)
{
    LnvEasing ease = lnv_easing_preset(preset);
    return lnv_ease_eval(&ease, (float)((double)elapsed / (double)dur));
}

/* Parameter `n_axes` prevents MSVC /O2 from 4x-unrolling lnv_spring_eval call setup. */
static LNV_UI_NOINLINE_ bool mot_eval_springs_(LnvUiMotionEntry_ *e, int64_t now, int n_axes)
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
    for (k = 0; k < n_axes; ++k) {
        LnvSpringSample samp;
        lnv_spring_eval(&sp, e->sp[k].from, e->sp[k].target, e->sp[k].vel0, dt, &samp);
        e->sp[k].cur = samp.value;
        e->sp[k].cur_vel = samp.velocity;
        if (!samp.settled) all_settled = false;
    }
    return all_settled;
}

static LNV_UI_NOINLINE_ void mot_read_spring_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiMotionEntry_ *e)
{
    int64_t dur = mot_dur_(ui, n, LNV_PROP_MOTION_DURATION);
    e->spring_resp_s = dur > 0 ? (float)((double)dur * 1e-9) : LNV_MOT_MOVE_DEF_S;
    e->spring_bounce = mot_flt_(ui, n, LNV_PROP_MOTION_BOUNCE, 0.0f);
}

static LNV_UI_NOINLINE_ bool mot_setup_spring_(LnvUi *ui, LnvUiMotion_ *m, LnvUiNode_ *n, uint8_t kind,
                                               LnvViewportId vp, const float *s, const float *d, const float *v,
                                               bool force_anchor, int64_t now)
{
    uint32_t idx;
    LnvUiMotionEntry_ *e;
    int k;
    for (k = 0; k < 4; ++k) {
        if (fabsf(d[k] - s[k]) >= 0.5f || fabsf(v[k]) >= 0.25f) break;
    }
    if (k == 4 && !force_anchor) return false;
    idx = mot_get_or_add_(ui, m, n->self_handle);
    if (idx == UINT32_MAX) return false;
    e = &((LnvUiMotionEntry_ *)m->entries.data)[idx];
    e->viewport = vp;
    e->update_gen = m->update_gen;
    e->kinds |= kind;
    if (ui->render2d == NULL) e->anchored = LNV_MOT_RUNS;
    else if (force_anchor) e->anchored = LNV_MOT_DRAWN;
    else if (e->anchored == LNV_MOT_WAITS) m->head.has_unanchored = true;
    e->spring_start_ns = now;
    mot_read_spring_(ui, n, e);
    for (k = 0; k < 4; ++k) {
        e->sp[k].from = e->sp[k].cur = s[k];
        e->sp[k].vel0 = e->sp[k].cur_vel = v[k];
        e->sp[k].target = d[k];
    }
    n->layout.motion_flags |= (uint8_t)LNV_UI_MOT_ACTIVE;
    return true;
}

/* From where it is drawn now, as fast as it is. */
static LNV_UI_NOINLINE_ void mot_retarget_(LnvUiMotionEntry_ *e, const float *d, int64_t now)
{
    int k;
    for (k = 0; k < 4; ++k) {
        e->sp[k].from = e->sp[k].cur;
        e->sp[k].vel0 = e->sp[k].cur_vel;
        e->sp[k].target = d[k];
    }
    e->spring_start_ns = now;
    e->anchored = LNV_MOT_DRAWN;
}

static LNV_UI_NOINLINE_ void mot_retarget_if_changed_(LnvUiMotionEntry_ *e, const float *d, int64_t now)
{
    int k;
    for (k = 0; k < 4; ++k) {
        if (fabsf(e->sp[k].target - d[k]) >= 0.01f) {
            mot_retarget_(e, d, now);
            return;
        }
    }
}

static LNV_UI_NOINLINE_ bool mot_read_active_sp_(const LnvUiMotion_ *m, const LnvUiNode_ *n, uint8_t kind_mask,
                                                 LnvRect base_win, LnvRect *out_win, float out_vel[4])
{
    uint32_t idx = mot_find_(m, n->self_handle.id);
    const LnvUiMotionEntry_ *e;
    int k;
    *out_win = base_win;
    if (out_vel != NULL) memset(out_vel, 0, sizeof(float) * 4u);
    if (idx == UINT32_MAX) return false;
    e = &((const LnvUiMotionEntry_ *)m->entries.data)[idx];
    if ((e->kinds & kind_mask) == 0u) return false;
    if ((e->kinds & LNV_MOT_K_FLY) != 0u && (kind_mask & LNV_MOT_K_FLY) != 0u) {
        *out_win = lnv_rect(e->sp[0].cur, e->sp[1].cur, fmaxf(0.0f, e->sp[2].cur), fmaxf(0.0f, e->sp[3].cur));
        if (out_vel != NULL) for (k = 0; k < 4; ++k) out_vel[k] = e->sp[k].cur_vel;
        return true;
    }
    if ((e->kinds & LNV_MOT_K_MOVE) != 0u && (kind_mask & LNV_MOT_K_MOVE) != 0u) {
        *out_win = lnv_rect(base_win.x + (e->sp[0].cur - n->layout.bounds.x),
                            base_win.y + (e->sp[1].cur - n->layout.bounds.y),
                            fmaxf(0.0f, e->sp[2].cur), fmaxf(0.0f, e->sp[3].cur));
        if (out_vel != NULL) for (k = 0; k < 4; ++k) out_vel[k] = e->sp[k].cur_vel;
        return true;
    }
    return false;
}

/* What an effect puts around a node that is drawn in `box`. False: nothing. */
static LNV_UI_NOINLINE_ bool mot_efx_xform_(LnvRect box, uint8_t flags, float p, float dist, float scale, bool invert_dir, LnvMat3 *out)
{
    const float rem = 1.0f - p, sc = (flags & LNV_MOT_FLAG_SCALE) != 0u ? scale + (1.0f - scale) * p : 1.0f;
    const float cx = box.x + box.w * 0.5f, cy = box.y + box.h * 0.5f;
    float dx = 0.0f, dy = 0.0f;
    *out = lnv_mat3_identity();
    mot_dir_off_(flags, dist, &dx, &dy);
    if (invert_dir) { dx = -dx; dy = -dy; }
    if (sc == 1.0f && dx * rem == 0.0f && dy * rem == 0.0f) return false;
    out->m[0] = out->m[4] = sc;
    out->m[6] = cx + dx * rem - cx * sc;
    out->m[7] = cy + dy * rem - cy * sc;
    return true;
}

static LNV_UI_NOINLINE_ bool mot_apply_efx_draw_(LnvCanvas *canvas, LnvRect box, uint8_t flags,
                                                 float p, float dist, float scale, bool invert_dir,
                                                 float *io_opacity, uint32_t *io_pops)
{
    LnvMat3 xf;
    if ((flags & LNV_MOT_FLAG_FADE) != 0u) {
        *io_opacity *= p;
        if (*io_opacity <= 0.0f) return false;
    }
    if ((flags & LNV_MOT_FLAG_SCALE) != 0u && scale + (1.0f - scale) * p <= 0.0001f) return false;
    if (mot_efx_xform_(box, flags, p, dist, scale, invert_dir, &xf)) {
        lnv_canvas_push_transform(canvas, &xf);
        (*io_pops)++;
    }
    return true;
}

static LNV_UI_NOINLINE_ void mot_draw_override_(LnvUi *ui, LnvUiMotion_ *m, LnvCanvas *canvas,
                                                const LnvUiNode_ *n, LnvRect box, bool draw_exiting)
{
    m->head.draw_override_node = n->self_handle;
    m->head.draw_override_box = box;
    m->head.draw_exiting = draw_exiting;
    lnv_uidraw_node_rec_(ui, canvas, n);
    m->head.draw_exiting = false;
    m->head.draw_override_node.id = 0u;
}

static LNV_UI_NOINLINE_ bool mot_vp_resized_(const LnvUiMotion_ *m, LnvViewportId vp)
{
    uint32_t i;
    for (i = 0u; i <= LNV_UI_MAX_VIEWPORTS; ++i) {
        if (m->vp_state[i].valid && m->vp_state[i].id == vp) return m->vp_state[i].resized;
    }
    return false;
}

static LNV_UI_NOINLINE_ void mot_sync_vp_(LnvUiMotVpState_ *st, LnvViewportId id, float w, float h, float sc)
{
    if (sc <= 0.0f) sc = 1.0f;
    st->resized = st->valid && st->id == id && (w != st->w || h != st->h || sc != st->scale);
    st->id = id; st->w = w; st->h = h; st->scale = sc; st->valid = true;
}

/* ==== Visibility & Exit helpers ============================================================== */

static LNV_UI_NOINLINE_ bool mot_visible_now_(const LnvUi *ui, const LnvUiNode_ *n)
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

static LNV_UI_NOINLINE_ size_t mot_find_exit_(LnvUiMotion_ *m, const LnvUiNode_ *n)
{
    const LnvUiMotExit_ *exs = (const LnvUiMotExit_ *)m->exits.data;
    size_t i, count = m->exits.count;
    if ((n->layout.motion_flags & LNV_UI_MOT_IN_EXITS) == 0u) return SIZE_MAX;
    for (i = 0u; i < count; ++i) {
        size_t at = (i + m->exit_hint) % count;
        if (exs[at].root.id == n->self_handle.id) {
            m->exit_hint = (uint32_t)at;
            return at;
        }
    }
    return SIZE_MAX;
}

/* Its place in the list stays until mot_sweep_exits_: many may end at once. */
static LNV_UI_NOINLINE_ void mot_drop_exit_(LnvUi *ui, LnvUiMotion_ *m, size_t idx, bool reclaim_destroyed)
{
    LnvUiMotExit_ *ex = &((LnvUiMotExit_ *)m->exits.data)[idx];
    LnvNode root = ex->root;
    LnvUiNode_ *n = mot_raw_node_(ui, root);
    ex->root.id = 0u;
    if (n == NULL) return;
    n->layout.motion_flags &= (uint8_t)(0xFFu ^ LNV_UI_MOT_IN_EXITS);
    if (!reclaim_destroyed || ex->is_live) return;
    if (ex->stripped) lnv_uitree_finish_exit_rec_(ui, root);
    else n->layout.motion_flags &= (uint8_t)(0xFFu ^ LNV_UI_MOT_EXITING); /* destroyed in a handler that has not returned yet */
}

static LNV_UI_NOINLINE_ void mot_sweep_exits_(LnvUi *ui, LnvUiMotion_ *m)
{
    LnvUiMotExit_ *exs = (LnvUiMotExit_ *)m->exits.data;
    size_t i, kept = 0u;
    int pass;
    m->head.has_vp_exits = false;
    for (pass = 0; pass < 2; ++pass) { /* the parents of those that have ended, then of those that go on */
        for (i = 0u; i < m->exits.count; ++i) {
            LnvUiNode_ *pn;
            if ((exs[i].root.id != 0u) != (pass != 0)) continue;
            pn = exs[i].parent.id != 0u ? mot_raw_node_(ui, exs[i].parent) : NULL;
            if (pn != NULL && pass == 0) pn->layout.motion_flags &= (uint8_t)(0xFFu ^ LNV_UI_MOT_HAS_EXITS);
            if (pass == 0) continue;
            if (pn != NULL) pn->layout.motion_flags |= (uint8_t)LNV_UI_MOT_HAS_EXITS;
            if (exs[i].is_popup) m->head.has_vp_exits = true;
            if (kept != i) memcpy(&exs[kept], &exs[i], sizeof(*exs));
            kept++;
        }
    }
    m->exits.count = kept;
}

/* `shift`: how much of box.y is because of `sticky`; the node may not know any more. */
static LNV_UI_NOINLINE_ bool mot_start_exit_(LnvUi *ui, LnvUiMotion_ *m, LnvUiNode_ *n,
                                             LnvNode parent, LnvViewportId vp, LnvRect box, float shift,
                                             bool is_live, bool is_popup, bool has_scrim, LnvColor8 scrim_col)
{
    LnvUiMotEfx_ efx;
    uint32_t idx;
    float start_p = 1.0f;
    bool from_enter = false;
    LnvUiMotExit_ *ex;

    if (!mot_read_efx_(ui, n, LNV_PROP_EXIT_MOTION, LNV_MOT_EXIT_DEF_NS, mot_reduced_(ui), &efx)) return false;

    idx = mot_find_(m, n->self_handle.id);
    if (idx != UINT32_MAX) {
        LnvUiMotionEntry_ *e = &((LnvUiMotionEntry_ *)m->entries.data)[idx];
        if ((e->kinds & LNV_MOT_K_MOVE) != 0u) {
            box = lnv_rect(e->sp[0].cur, e->sp[1].cur + shift, fmaxf(0.0f, e->sp[2].cur), fmaxf(0.0f, e->sp[3].cur));
        }
        if ((e->kinds & LNV_MOT_K_ENTER) != 0u) { start_p = e->p; from_enter = true; }
        mot_remove_(ui, m, idx);
        if (from_enter && start_p <= 0.001f) return false;
    }

    if (from_enter) efx.dur = (int64_t)((double)efx.dur * (double)start_p);
    if (efx.dur <= 0 || lnv_vec_reserve(&m->exits, m->exits.count + 1u) != LNV_OK) return false;
    ex = &((LnvUiMotExit_ *)m->exits.data)[m->exits.count++];
    memset(ex, 0, sizeof(*ex));
    ex->root = n->self_handle;
    if (!is_popup) ex->parent = parent;
    ex->viewport = vp;
    ex->bounds = box;
    ex->flags = efx.eff;
    ex->anchored = ui->render2d == NULL ? LNV_MOT_RUNS : (from_enter ? LNV_MOT_DRAWN : LNV_MOT_WAITS);
    ex->is_live = is_live ? 1u : 0u;
    ex->is_popup = is_popup ? 1u : 0u;
    ex->has_scrim = has_scrim ? 1u : 0u;
    ex->scrim_col = scrim_col;
    /* Between two frames the time is that of the last one, which may be long ago. */
    ex->start_ns = ex->anchored == LNV_MOT_WAITS ? LNV_MOT_LATER : ui->has_frame ? ui->frame.time_ns : 0;
    ex->duration_ns = efx.dur;
    ex->start_p = ex->p = start_p;
    ex->distance = efx.dist;
    ex->scale = efx.sc;

    if (is_popup) {
        m->head.has_vp_exits = true;
    } else if (parent.id != 0u) {
        LnvUiNode_ *pn = lnv_ui_get_node_(ui, parent);
        if (pn != NULL) pn->layout.motion_flags |= (uint8_t)LNV_UI_MOT_HAS_EXITS;
    }
    if (ex->anchored == LNV_MOT_WAITS) m->head.has_unanchored = true;
    n->layout.motion_flags |= (uint8_t)LNV_UI_MOT_IN_EXITS;
    return true;
}

static LNV_UI_NOINLINE_ void mot_draw_exits_(LnvUi *ui, LnvCanvas *canvas, uint64_t parent_id,
                                             LnvViewportId vp, float vp_w, float vp_h, bool is_popup)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    const LnvUiMotExit_ *exs;
    size_t i;
    if (m == NULL) return;
    exs = (const LnvUiMotExit_ *)m->exits.data;
    for (i = 0u; i < m->exits.count; ++i) {
        const LnvUiMotExit_ *ex = &exs[i];
        const LnvUiNode_ *n;
        float alpha = 1.0f;
        uint32_t pops = 0u;
        if ((ex->is_popup != 0u) != is_popup) continue;
        if (is_popup ? (ex->viewport != vp) : (ex->parent.id != parent_id)) continue;
        n = mot_raw_node_(ui, ex->root);
        if (n == NULL) continue;

        if (is_popup && ex->has_scrim && vp_w > 0.0f && vp_h > 0.0f && ex->scrim_col.a > 0u) {
            int a = (int)lroundf((float)ex->scrim_col.a * ex->p);
            if (a > 0) {
                LnvColor8 sc = ex->scrim_col;
                LnvPaint sp;
                sc.a = (uint8_t)(a > 255 ? 255 : a);
                sp = lnv_paint_solid(sc);
                lnv_canvas_fill_rect(canvas, lnv_rect(0.0f, 0.0f, vp_w, vp_h), &sp);
            }
        }

        if (!mot_apply_efx_draw_(canvas, ex->bounds, ex->flags, ex->p, ex->distance, ex->scale, true, &alpha, &pops)) {
            continue;
        }
        if (alpha < 1.0f) { lnv_canvas_push_opacity(canvas, alpha); pops++; }
        mot_draw_override_(ui, m, canvas, n, ex->bounds, !ex->is_live);
        while (pops-- > 0u) lnv_canvas_pop(canvas);
    }
}

/* ==== Shared-element fly helpers ============================================================= */

static LNV_UI_NOINLINE_ void mot_clear_fly_out_(LnvUi *ui, LnvUiMotion_ *m)
{
    const LnvUiMotFlyOut_ *fo = (const LnvUiMotFlyOut_ *)m->fly_out.data;
    size_t i;
    for (i = 0u; i < m->fly_out.count; ++i) lnv_uival_str_release_(&ui->strings, fo[i].id_str);
    m->fly_out.count = 0u;
}

static LNV_UI_NOINLINE_ uint32_t mot_motion_id_(LnvUi *ui, const LnvUiNode_ *n)
{
    LnvValue v;
    uint32_t sid = 0u;
    if (n == NULL || (n->layout_cache.flags & LNV_UI_HOT_FLAG_MOTION) == 0u) return 0u;
    if (mot_prop_(ui, n, LNV_PROP_MOTION_ID, &v) && v.type == LNV_VALUE_STRING && v.u.str.len > 0u) {
        (void)lnv_uival_intern_(&ui->strings, v.u.str.ptr, v.u.str.len, &sid);
    }
    return sid;
}

static LNV_UI_NOINLINE_ void mot_collect_fly_out_rec_(LnvUi *ui, LnvUiMotion_ *m, LnvUiNode_ *n,
                                                      LnvViewportId vp, LnvRect cur_win, bool is_destroyed)
{
    LnvNode ch;
    uint32_t sid;
    if (n == NULL || (n->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) == 0u) return;
    sid = mot_motion_id_(ui, n);
    if (sid != 0u) {
        LnvUiMotFlyOut_ fo;
        memset(&fo, 0, sizeof(fo));
        fo.id_str = sid;
        fo.viewport = vp;
        fo.src = n->self_handle;
        fo.is_destroyed = is_destroyed ? 1u : 0u;
        if (mot_read_active_sp_(m, n, LNV_MOT_K_FLY, cur_win, &fo.win, fo.vel)) {
            fo.from_fly = 1u;
        } else {
            (void)mot_read_active_sp_(m, n, LNV_MOT_K_MOVE, cur_win, &fo.win, NULL);
        }
        if (lnv_vec_push(&m->fly_out, &fo) != LNV_OK) lnv_uival_str_release_(&ui->strings, sid);
    }
    for (ch = n->first_child; ch.id != 0u;) {
        LnvUiNode_ *cn = is_destroyed ? mot_raw_node_(ui, ch) : lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        if ((cn->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) == 0u &&
            (cn->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) != 0u) {
            LnvRect cw = lnv_rect(cur_win.x + cn->layout.bounds.x, cur_win.y + cn->layout.bounds.y,
                                  cn->layout.bounds.w, cn->layout.bounds.h);
            mot_collect_fly_out_rec_(ui, m, cn, vp, cw, is_destroyed);
        }
        ch = cn->next_sibling;
    }
}

static LNV_UI_NOINLINE_ bool mot_try_fly_node_(LnvUi *ui, LnvUiMotion_ *m, LnvUiNode_ *n, int64_t now, bool reduced)
{
    uint32_t sid = mot_motion_id_(ui, n);
    LnvViewportId vp;
    LnvUiMotFlyOut_ *fos = (LnvUiMotFlyOut_ *)m->fly_out.data;
    size_t i, match = SIZE_MAX, ex_idx;
    LnvUiNode_ *sr;
    if (sid == 0u) return false;
    vp = lnv_ui_node_viewport_(ui, n->self_handle);
    for (i = m->fly_out.count; i > 0u;) {
        LnvUiMotFlyOut_ *fo = &fos[--i];
        if (fo->matched || fo->id_str != sid || fo->viewport != vp || fo->src.id == n->self_handle.id) continue;
        if (!fo->is_destroyed) {
            const LnvUiNode_ *sn = lnv_ui_get_node_(ui, fo->src);
            if (sn != NULL && mot_visible_now_(ui, sn)) continue;
        }
        match = i;
        break;
    }
    lnv_uival_str_release_(&ui->strings, sid);
    if (match == SIZE_MAX) return false;
    for (i = 0u; i < m->fly_out.count; ++i) {
        if (fos[i].id_str == fos[match].id_str && fos[i].viewport == vp) fos[i].matched = 1u;
    }

    sr = mot_raw_node_(ui, fos[match].src);
    if (sr != NULL) {
        ex_idx = mot_find_exit_(m, sr);
        if (ex_idx != SIZE_MAX) mot_drop_exit_(ui, m, ex_idx, true);
        else sr->layout.motion_flags |= (uint8_t)LNV_UI_MOT_HIDDEN_BY_FLY;
    }
    if (!reduced) {
        LnvRect dst_win = lnv_node_window_bounds(ui, n->self_handle);
        if (mot_setup_spring_(ui, m, n, LNV_MOT_K_FLY, vp, &fos[match].win.x, &dst_win.x,
                              fos[match].vel, fos[match].from_fly != 0u, now)) {
            n->layout.motion_flags |= (uint8_t)LNV_UI_MOT_HIDDEN_BY_FLY;
            m->head.has_flies = true;
        }
    }
    return true;
}

/* ==== Tree visibility walk, Enter & Stagger ================================================== */

static LNV_UI_NOINLINE_ void mot_begin_enter_(LnvUi *ui, LnvUiMotion_ *m, LnvUiNode_ *n, LnvViewportId vp,
                                              const LnvUiMotEfx_ *efx, int64_t now, int64_t delay_ns,
                                              float start_p, bool from_exit, bool staggered)
{
    uint32_t idx = mot_get_or_add_(ui, m, n->self_handle);
    LnvUiMotionEntry_ *e;
    if (idx == UINT32_MAX) return;
    e = &((LnvUiMotionEntry_ *)m->entries.data)[idx];
    e->viewport = vp;
    e->update_gen = m->update_gen;
    e->kinds = (uint8_t)((staggered ? (e->kinds & (uint8_t)(0xFFu ^ (LNV_MOT_K_MOVE | LNV_MOT_K_ROW_TOP))) : e->kinds) |
                         LNV_MOT_K_ENTER);
    e->flags = efx->eff;
    e->anchored = ui->render2d == NULL ? LNV_MOT_RUNS : (from_exit ? LNV_MOT_DRAWN : LNV_MOT_WAITS);
    e->staggered = (from_exit || staggered) ? 1u : 0u;
    e->start_ns = now;
    e->delay_ns = delay_ns;
    e->duration_ns = efx->dur;
    e->start_p = e->p = start_p;
    e->distance = efx->dist;
    e->scale = efx->sc;
    n->layout.motion_flags |= (uint8_t)LNV_UI_MOT_ACTIVE;
    if (e->anchored == LNV_MOT_WAITS) m->head.has_unanchored = true;
}

static LNV_UI_NOINLINE_ void mot_try_enter_node_(LnvUi *ui, LnvUiMotion_ *m, LnvUiNode_ *n,
                                                 int64_t now, bool reduced, bool *io_need_stagger)
{
    LnvUiMotEfx_ efx;
    size_t ex_idx;
    bool eligible = false, from_exit = false;
    float start_p = 0.0f;

    if (mot_parent_is_rows_(ui, n)) return;
    ex_idx = mot_find_exit_(m, n);
    if (ex_idx != SIZE_MAX) {
        start_p = ((const LnvUiMotExit_ *)m->exits.data)[ex_idx].p;
        from_exit = true;
        mot_drop_exit_(ui, m, ex_idx, false);
    }

    if ((n->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) == 0u && m->fly_out.count > 0u &&
        mot_try_fly_node_(ui, m, n, now, reduced)) {
        return;
    }
    if ((n->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) != 0u ||
        !mot_read_efx_(ui, n, LNV_PROP_ENTER_MOTION, LNV_MOT_ENTER_DEF_NS, reduced, &efx)) {
        return;
    }
    if ((efx.raw_flags & LNV_MOT_FLAG_APPEAR) != 0u || (n->flags & LNV_UI_NODE_FLAG_POPUP_ROOT) != 0u) {
        eligible = true;
    } else if (n->parent.id != 0u) {
        const LnvUiNode_ *pn = lnv_ui_get_node_(ui, n->parent);
        if (pn != NULL && (pn->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) != 0u) eligible = true;
    }
    if (!eligible) return;

    if (from_exit) {
        if (start_p >= 0.999f) return;
        efx.dur = (int64_t)((double)efx.dur * (double)(1.0f - start_p));
        if (efx.dur <= 0) return;
    }

    mot_begin_enter_(ui, m, n, lnv_ui_node_viewport_(ui, n->self_handle), &efx, now, 0, start_p, from_exit, false);
    if (!from_exit && n->parent.id != 0u) {
        const LnvUiNode_ *pn = lnv_ui_get_node_(ui, n->parent);
        if (pn != NULL && (pn->layout_cache.flags & LNV_UI_HOT_FLAG_MOTION) != 0u) *io_need_stagger = true;
    }
}

/* Unified subtree walk: mode 0 = clear_vis, 1 = mark_vis, 2 = try_enter. What is marked already is not walked again, so that
 * many nodes that come at once, each of them asked for, are gone through once and not once for every node above them. */
static LNV_UI_NOINLINE_ void mot_walk_tree_(LnvUi *ui, LnvUiMotion_ *m, LnvUiNode_ *n, int mode,
                                            int64_t now, bool reduced, bool *io_stagger)
{
    LnvNode ch;
    if (n == NULL) return;
    if (mode == 0) {
        n->layout.motion_flags &= (uint8_t)(0xFFu ^ LNV_UI_MOT_WAS_VISIBLE);
        if ((n->layout.motion_flags & LNV_UI_MOT_ACTIVE) != 0u) {
            uint32_t idx = mot_find_(m, n->self_handle.id);
            if (idx != UINT32_MAX) {
                LnvUiMotionEntry_ *e = &((LnvUiMotionEntry_ *)m->entries.data)[idx];
                e->kinds &= (uint8_t)(0xFFu ^ (LNV_MOT_K_ENTER | LNV_MOT_K_MOVE));
                if (e->kinds == 0u) mot_remove_(ui, m, idx);
            }
        }
    } else {
        if (!n->layout.has_arranged || n->layout_cache.visibility != 0u ||
            (n->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u) {
            return;
        }
        if (mode == 1) {
            n->layout.motion_flags = (uint8_t)((n->layout.motion_flags | LNV_UI_MOT_WAS_VISIBLE) & (0xFFu ^ LNV_UI_MOT_WALKED));
            if ((n->layout.motion_flags & LNV_UI_MOT_HIDDEN_BY_FLY) != 0u) {
                uint32_t idx = mot_find_(m, n->self_handle.id);
                if (idx == UINT32_MAX || (((const LnvUiMotionEntry_ *)m->entries.data)[idx].kinds & LNV_MOT_K_FLY) == 0u) {
                    n->layout.motion_flags &= (uint8_t)(0xFFu ^ LNV_UI_MOT_HIDDEN_BY_FLY);
                }
            }
        } else {
            n->layout.motion_flags |= (uint8_t)LNV_UI_MOT_WALKED;
            mot_try_enter_node_(ui, m, n, now, reduced, io_stagger);
        }
    }
    for (ch = n->first_child; ch.id != 0u;) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        if ((cn->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) == 0u &&
            ((cn->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) != 0u) == (mode == 0) &&
            (mode != 2 || (cn->layout.motion_flags & LNV_UI_MOT_WALKED) == 0u)) {
            mot_walk_tree_(ui, m, cn, mode, now, reduced, io_stagger);
        }
        ch = cn->next_sibling;
    }
}

static LNV_UI_NOINLINE_ void mot_apply_stagger_(LnvUi *ui, LnvUiMotion_ *m)
{
    LnvUiMotionEntry_ *ents = (LnvUiMotionEntry_ *)m->entries.data;
    size_t i;
    for (i = 0u; i < m->entries.count; ++i) {
        LnvUiNode_ *n;
        const LnvUiNode_ *p;
        int64_t stagger;
        uint32_t step = 0u;
        LnvNode ch;
        if (ents[i].update_gen != m->update_gen || (ents[i].kinds & LNV_MOT_K_ENTER) == 0u || ents[i].staggered) {
            continue;
        }
        n = lnv_ui_get_node_(ui, ents[i].node);
        if (n == NULL || n->parent.id == 0u) continue;
        p = lnv_ui_get_node_(ui, n->parent);
        if (p == NULL || (p->layout_cache.flags & LNV_UI_HOT_FLAG_MOTION) == 0u) continue;
        stagger = mot_dur_(ui, p, LNV_PROP_MOTION_STAGGER);
        if (stagger <= 0) continue;
        for (ch = p->first_child; ch.id != 0u;) {
            const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
            uint32_t cidx;
            if (cn == NULL) break;
            cidx = mot_find_(m, ch.id);
            if (cidx != UINT32_MAX && ents[cidx].update_gen == m->update_gen &&
                (ents[cidx].kinds & LNV_MOT_K_ENTER) != 0u && !ents[cidx].staggered) {
                ents[cidx].delay_ns = (int64_t)(step > LNV_MOT_MAX_STAGGER ? LNV_MOT_MAX_STAGGER : step) * stagger;
                ents[cidx].staggered = 1u;
                step++;
            }
            ch = cn->next_sibling;
        }
    }
}

/* ==== Move & Step ============================================================================ */

static LNV_UI_NOINLINE_ void mot_start_move_(LnvUi *ui, LnvUiMotion_ *m, LnvUiNode_ *n,
                                             const LnvUiMotMoveReq_ *req, int64_t now, bool reduced)
{
    LnvViewportId vp = lnv_ui_node_viewport_(ui, n->self_handle);
    LnvRect start_local = req->rect;
    uint32_t idx = mot_find_(m, n->self_handle.id);
    bool slide = !reduced && !mot_vp_resized_(m, vp) && (n->layout_cache.flags & LNV_UI_HOT_FLAG_MOTION) != 0u &&
                 mot_bits_(ui, n, LNV_PROP_MOVE_MOTION) != 0u;

    /* One that flies is on its way to wherever it is now, and its spring is in window coordinates. */
    if (idx != UINT32_MAX && (((LnvUiMotionEntry_ *)m->entries.data)[idx].kinds & LNV_MOT_K_FLY) != 0u) return;
    if (req->reparented) {
        LnvRect cw = lnv_node_window_bounds(ui, n->self_handle);
        if (vp != req->old_vp) slide = false;
        start_local = lnv_rect(req->rect.x - (cw.x - n->layout.bounds.x),
                               req->rect.y - (cw.y - n->layout.bounds.y), req->rect.w, req->rect.h);
    }
    if (slide && n->parent.id != 0u) { /* a view that scrolls moves its rows or uses them again for others */
        const LnvUiNode_ *pn = lnv_ui_get_node_(ui, n->parent);
        const LnvUiClassEntry_ *pc = pn != NULL ? lnv_uireg_class_by_slot_(ui, pn->class_slot) : NULL;
        if (pc != NULL && pc->hooks != NULL && pc->hooks->scroll_range != NULL) slide = false;
    }
    if (lnv_uisticky_shift_(ui, n) != 0.0f) slide = false; /* it is stuck now, wherever the layout has put it */
    if (!slide) { /* and a motion that it has is in the coordinates of the place it was in */
        if (idx != UINT32_MAX) {
            LnvUiMotionEntry_ *e = &((LnvUiMotionEntry_ *)m->entries.data)[idx];
            e->kinds &= (uint8_t)(0xFFu ^ LNV_MOT_K_MOVE);
            if (e->kinds == 0u) mot_remove_(ui, m, idx);
        }
        return;
    }

    if (!req->reparented && idx != UINT32_MAX && (((LnvUiMotionEntry_ *)m->entries.data)[idx].kinds & LNV_MOT_K_MOVE) != 0u) {
        LnvUiMotionEntry_ *e = &((LnvUiMotionEntry_ *)m->entries.data)[idx];
        LnvRect dst = lnv_uisticky_base_bounds_(ui, n);
        mot_retarget_(e, &dst.x, now);
        mot_read_spring_(ui, n, e);
        return;
    }
    {
        LnvRect dst = lnv_uisticky_base_bounds_(ui, n);
        (void)mot_setup_spring_(ui, m, n, LNV_MOT_K_MOVE, vp, &start_local.x, &dst.x,
                                req->vel, req->reparented != 0u, now);
    }
}

static LNV_UI_NOINLINE_ void mot_step_active_(LnvUi *ui, LnvUiMotion_ *m, int64_t now, bool reduced)
{
    size_t i = m->entries.count;
    while (i > 0u) {
        LnvUiMotionEntry_ *e = &((LnvUiMotionEntry_ *)m->entries.data)[--i];
        int64_t last = e->start_ns > e->spring_start_ns ? e->start_ns : e->spring_start_ns, start = last;
        if (!mot_runs_(&e->anchored, &start, now)) continue;
        if (e->start_ns == last) e->start_ns = start;
        if (e->spring_start_ns == last) e->spring_start_ns = start;
        if ((e->kinds & LNV_MOT_K_ENTER) != 0u) {
            int64_t t0 = e->start_ns + e->delay_ns;
            if (e->duration_ns <= 0 || now >= t0 + e->duration_ns) {
                e->kinds &= (uint8_t)(0xFFu ^ LNV_MOT_K_ENTER);
                e->p = 1.0f;
            } else {
                e->p = now <= t0 ? e->start_p
                                 : e->start_p + (1.0f - e->start_p) * mot_ease_u_(LNV_EASE_DECELERATE, now - t0, e->duration_ns);
            }
        }
        if ((e->kinds & LNV_MOT_K_MOVE) != 0u) {
            const LnvUiNode_ *mn = lnv_ui_get_node_(ui, e->node);
            if (mn != NULL) {
                LnvRect dst = lnv_uisticky_base_bounds_(ui, mn);
                mot_retarget_if_changed_(e, &dst.x, now);
            }
            if (reduced || mot_vp_resized_(m, e->viewport) || mot_eval_springs_(e, now, 4)) {
                e->kinds &= (uint8_t)(0xFFu ^ (LNV_MOT_K_MOVE | LNV_MOT_K_ROW_TOP));
            }
        }
        if ((e->kinds & LNV_MOT_K_FLY) != 0u) {
            LnvUiNode_ *fn = lnv_ui_get_node_(ui, e->node);
            bool done = fn == NULL || !mot_visible_now_(ui, fn) || reduced || mot_vp_resized_(m, e->viewport);
            if (!done) {
                LnvRect dw = lnv_node_window_bounds(ui, e->node);
                mot_retarget_if_changed_(e, &dw.x, now);
                done = mot_eval_springs_(e, now, 4);
            }
            if (done) {
                if (fn != NULL) fn->layout.motion_flags &= (uint8_t)(0xFFu ^ LNV_UI_MOT_HIDDEN_BY_FLY);
                e->kinds &= (uint8_t)(0xFFu ^ LNV_MOT_K_FLY);
            }
        }
        if (e->kinds == 0u) mot_remove_(ui, m, (uint32_t)i);
    }
    mot_refresh_flies_(m);

    for (i = 0u; i < m->exits.count; ++i) {
        LnvUiMotExit_ *ex = &((LnvUiMotExit_ *)m->exits.data)[i];
        if (!mot_runs_(&ex->anchored, &ex->start_ns, now)) continue;
        if (ex->duration_ns <= 0 || now >= ex->start_ns + ex->duration_ns) {
            mot_drop_exit_(ui, m, i, true);
        } else if (now > ex->start_ns) {
            ex->p = ex->start_p * (1.0f - mot_ease_u_(LNV_EASE_ACCELERATE, now - ex->start_ns, ex->duration_ns));
        }
    }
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
    for (i = 0u; i < (uint32_t)m->exits.count; ++i) mot_drop_exit_(ui, m, i, true);
    mot_sweep_exits_(ui, m);
    mot_clear_fly_out_(ui, m);
    m->row_lists.count = m->row_before.count = m->row_after.count = m->row_rngs.count = m->row_ids.count = 0u;
    m->head.has_flies = false;
    m->head.has_top_rows = false;
    m->head.has_unanchored = false;
}

static void lnv_uimotion_destroy_(LnvUi *ui)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    size_t i;
    if (m == NULL) return;
    lnv_uimotion_finish_(ui);
    if (m->buckets != NULL) {
        lnv_free(ui->alloc, m->buckets, (size_t)m->bucket_cap * sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    }
    for (i = 0u; i < sizeof(lnv_mot_vecs_) / sizeof(lnv_mot_vecs_[0]); ++i) {
        lnv_vec_destroy((LnvVec *)((char *)m + lnv_mot_vecs_[i].off));
    }
    ui->motion = NULL;
    lnv_free(ui->alloc, m, sizeof(*m), LNV_ALIGNOF(LnvUiMotion_));
}

static bool lnv_uimotion_needs_frame_(const LnvUi *ui, int64_t *io_deadline_ns)
{
    const LnvUiMotion_ *m = (const LnvUiMotion_ *)ui->motion;
    const LnvUiMotionEntry_ *ents;
    int64_t now, earliest = INT64_MAX;
    size_t i;
    if (m == NULL) return false;
    if (m->exits.count > 0u) return true;
    if (m->entries.count == 0u) return false;
    ents = (const LnvUiMotionEntry_ *)m->entries.data;
    now = ui->has_frame ? ui->frame.time_ns : 0;
    for (i = 0u; i < m->entries.count; ++i) {
        int64_t t0;
        if (ents[i].anchored != LNV_MOT_RUNS || (ents[i].kinds & (uint8_t)(0xFFu ^ LNV_MOT_K_ENTER)) != 0u) return true;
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
        mot_sync_vp_(&m->vp_state[0], LNV_VIEWPORT_MAIN, ui->frame.width, ui->frame.height, ui->frame.content_scale);
    }
    for (vi = 0u; vi < LNV_UI_MAX_VIEWPORTS; ++vi) {
        if (ui->viewports[vi].active) {
            mot_sync_vp_(&m->vp_state[vi + 1u], ui->viewports[vi].id, ui->viewports[vi].metrics.width,
                         ui->viewports[vi].metrics.height, ui->viewports[vi].metrics.content_scale);
        } else {
            m->vp_state[vi + 1u].valid = m->vp_state[vi + 1u].resized = false;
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
                (n->layout.motion_flags & LNV_UI_MOT_ACTIVE) != 0u) &&
               !mot_parent_is_rows_(ui, n)) {
        LnvUiMotMoveReq_ mv;
        memset(&mv, 0, sizeof(mv));
        mv.node = n->self_handle;
        mv.rect = prev_bounds;
        if (lnv_vec_push(&m->moved, &mv) == LNV_OK) n->dirty |= (uint16_t)LNV_UI_DIRTY_MOT_MOVED;
    }
}

static LNV_UI_NOINLINE_ void mot_apply_row_batches_(LnvUi *ui, LnvUiMotion_ *m, int64_t now, bool reduced);

static void lnv_uimotion_end_layout_(LnvUi *ui)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    int64_t now;
    bool reduced;
    size_t i;
    if (m == NULL) return;
    m->update_gen++;
    now = ui->has_frame ? ui->frame.time_ns : 0;
    reduced = mot_reduced_(ui);

    if (ui->has_frame) {
        if (m->has_clock_gen && ui->frame.clock_generation != m->last_clock_gen) lnv_uimotion_finish_(ui);
        m->last_clock_gen = ui->frame.clock_generation;
        m->has_clock_gen = true;
    }

    mot_step_active_(ui, m, now, reduced);

    for (i = 0u; i < m->hidden.count; ++i) {
        const LnvUiMotRect_ *hr = &((const LnvUiMotRect_ *)m->hidden.data)[i];
        LnvUiNode_ *n = lnv_ui_get_node_(ui, hr->node);
        size_t ex_idx;
        if (n == NULL) continue;
        ex_idx = mot_find_exit_(m, n);
        if (mot_visible_now_(ui, n)) {
            /* A popup that has been closed and opened again since the last frame, or its content put somewhere else. */
            if (ex_idx != SIZE_MAX && (n->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) != 0u) mot_drop_exit_(ui, m, ex_idx, false);
            continue;
        }
        if ((n->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) != 0u && n->parent.id != 0u && ex_idx == SIZE_MAX &&
            (n->layout_cache.visibility != 0u || (n->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u)) {
            const LnvUiNode_ *pn = lnv_ui_get_node_(ui, n->parent);
            if (pn != NULL && mot_visible_now_(ui, pn)) {
                (void)mot_start_exit_(ui, m, n, n->parent, lnv_ui_node_viewport_(ui, hr->node), hr->rect, hr->shift,
                                      true, false, false, lnv_color8(0u, 0u, 0u, 0u));
            }
        }
        mot_walk_tree_(ui, m, n, 0, now, reduced, NULL);
    }
    m->hidden.count = 0u;

    for (i = 0u; i < m->moved.count; ++i) {
        const LnvUiMotMoveReq_ *mv = &((const LnvUiMotMoveReq_ *)m->moved.data)[i];
        LnvUiNode_ *n = lnv_ui_get_node_(ui, mv->node);
        if (n == NULL) continue;
        if (mv->reparented) {
            n->layout.motion_flags &= (uint8_t)(0xFFu ^ LNV_UI_MOT_REPARENTED);
            n->dirty &= (uint16_t)(0xFFFFu ^ LNV_UI_DIRTY_MOT_MOVED);
        } else {
            if ((n->dirty & LNV_UI_DIRTY_MOT_MOVED) == 0u) continue;
            n->dirty &= (uint16_t)(0xFFFFu ^ LNV_UI_DIRTY_MOT_MOVED);
        }
        if ((n->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) != 0u && mot_visible_now_(ui, n)) {
            mot_start_move_(ui, m, n, mv, now, reduced);
        }
    }
    m->moved.count = 0u;

    if (m->arranged.count > 0u) {
        const LnvNode *arr = (const LnvNode *)m->arranged.data;
        bool need_stagger = false;
        for (i = 0u; i < m->arranged.count; ++i) {
            LnvUiNode_ *n = lnv_ui_get_node_(ui, arr[i]);
            if (n != NULL && (n->layout.motion_flags & (LNV_UI_MOT_WAS_VISIBLE | LNV_UI_MOT_WALKED)) == 0u && mot_visible_now_(ui, n)) {
                mot_walk_tree_(ui, m, n, 2, now, reduced, &need_stagger);
            }
        }
        if (need_stagger) mot_apply_stagger_(ui, m);
        for (i = 0u; i < m->arranged.count; ++i) {
            LnvUiNode_ *n = lnv_ui_get_node_(ui, arr[i]);
            if (n != NULL && (n->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) == 0u && mot_visible_now_(ui, n)) {
                mot_walk_tree_(ui, m, n, 1, now, reduced, NULL);
            }
        }
        m->arranged.count = 0u;
    }
    if (m->row_lists.count > 0u) mot_apply_row_batches_(ui, m, now, reduced);
    if (m->fly_out.count > 0u) mot_clear_fly_out_(ui, m);
    if (m->exits.count > 0u) mot_sweep_exits_(ui, m);
}

static void lnv_uimotion_on_visibility_(LnvUi *ui, LnvUiNode_ *n, uint8_t old_vis, uint8_t new_vis)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    if (m == NULL) return;
    if (mot_parent_is_rows_(ui, n)) {
        if (new_vis != 0u) lnv_uimotion_forget_(ui, n->self_handle); /* kept for another row of the tree */
        return;
    }
    if (old_vis != 0u && new_vis == 0u) {
        (void)lnv_vec_push(&m->arranged, &n->self_handle);
    } else if (old_vis == 0u && new_vis != 0u) {
        if ((n->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) != 0u) {
            mot_collect_fly_out_rec_(ui, m, n, lnv_ui_node_viewport_(ui, n->self_handle),
                                     lnv_node_window_bounds(ui, n->self_handle), false);
        }
        mot_push_hidden_(ui, m, n);
    }
}

static void lnv_uimotion_on_side_(LnvUi *ui, LnvUiNode_ *n, bool shown)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    const LnvUiNode_ *pn = n->parent.id != 0u ? lnv_ui_get_node_(ui, n->parent) : NULL;
    if (!shown) mot_walk_tree_(ui, m, n, 0, 0, false, NULL);
    else if (pn != NULL && (pn->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) != 0u) mot_walk_tree_(ui, m, n, 1, 0, false, NULL);
}

static bool lnv_uimotion_on_node_destroy_(LnvUi *ui, LnvNode node, LnvNode old_parent, LnvViewportId vp,
                                          LnvRect local_bounds, LnvRect win_bounds, bool was_visible)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    LnvUiNode_ *n;
    const LnvUiNode_ *pn;
    size_t ex_idx;
    if (m == NULL || ui->ui_destroying) return false;
    n = mot_raw_node_(ui, node);
    if (n == NULL) return false;
    if (was_visible) mot_collect_fly_out_rec_(ui, m, n, vp, win_bounds, true);

    ex_idx = mot_find_exit_(m, n);
    if (ex_idx != SIZE_MAX) {
        LnvUiMotExit_ *ex = &((LnvUiMotExit_ *)m->exits.data)[ex_idx];
        if (!ex->is_popup && ex->parent.id != 0u) {
            pn = lnv_ui_get_node_(ui, ex->parent);
            if (pn == NULL || (pn->flags & (LNV_UI_NODE_FLAG_DESTROYING | LNV_UI_NODE_FLAG_TEARDOWN)) != 0u) {
                mot_drop_exit_(ui, m, ex_idx, false);
                mot_sweep_exits_(ui, m);
                return false;
            }
        }
        ex->is_live = 0u;
        n->layout.motion_flags |= (uint8_t)LNV_UI_MOT_EXITING;
        return true;
    }

    pn = old_parent.id != 0u ? lnv_ui_get_node_(ui, old_parent) : NULL;
    if (mot_is_row_container_(ui, pn)) {
        if (!m->head.allow_row_exit) return false;
        m->head.allow_row_exit = false; /* for this one */
    }
    if (!was_visible || pn == NULL || (pn->flags & (LNV_UI_NODE_FLAG_DESTROYING | LNV_UI_NODE_FLAG_TEARDOWN)) != 0u ||
        !mot_start_exit_(ui, m, n, old_parent, vp, local_bounds, local_bounds.y - n->layout.bounds.y, false, false, false, lnv_color8(0u, 0u, 0u, 0u))) {
        return false;
    }
    n->layout.motion_flags |= (uint8_t)LNV_UI_MOT_EXITING;
    return true;
}

static void lnv_uimotion_on_node_reclaim_(LnvUi *ui, LnvUiNode_ *n)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    size_t i, ex_idx;
    if (m == NULL) return;
    if ((n->layout.motion_flags & LNV_UI_MOT_ACTIVE) != 0u) {
        uint32_t idx = mot_find_(m, n->self_handle.id);
        if (idx != UINT32_MAX) mot_remove_(ui, m, idx);
    }
    if (m->row_lists.count > 0u) {
        LnvUiMotRowList_ *rl = mot_find_rl_(m, n->self_handle.id, false);
        if (rl != NULL) memset(rl, 0, sizeof(*rl)); /* stays where it is: they may be gone through just now */
    }
    ex_idx = mot_find_exit_(m, n);
    if ((n->layout.motion_flags & LNV_UI_MOT_EXITING) != 0u) ex_idx = SIZE_MAX; /* it goes on */
    if (ex_idx == SIZE_MAX && (n->layout.motion_flags & LNV_UI_MOT_HAS_EXITS) == 0u) return;
    if (ex_idx != SIZE_MAX) mot_drop_exit_(ui, m, ex_idx, false);
    for (i = 0u; i < m->exits.count; ++i) {
        const LnvUiMotExit_ *ex = &((const LnvUiMotExit_ *)m->exits.data)[i];
        if (ex->parent.id == n->self_handle.id && ex->root.id != 0u) mot_drop_exit_(ui, m, i, true);
    }
    mot_sweep_exits_(ui, m);
}

static bool lnv_uimotion_on_exit_strip_(LnvUi *ui, LnvUiNode_ *n, bool done)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    const size_t ex_idx = mot_find_exit_(m, n);
    LnvUiMotExit_ *ex;
    if (ex_idx == SIZE_MAX) return !done;
    ex = &((LnvUiMotExit_ *)m->exits.data)[ex_idx];
    if (!done) return ex->stripped == 0u;
    ex->stripped = 1u;
    return true;
}

static void lnv_uimotion_on_node_detach_(LnvUi *ui, LnvUiNode_ *n, LnvNode old_parent, LnvViewportId old_vp,
                                         LnvRect win_bounds)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    if (m == NULL) return;
    if (mot_is_row_container_(ui, lnv_ui_get_node_(ui, old_parent))) {
        lnv_uimotion_forget_(ui, n->self_handle); /* kept for another row of the list */
        return;
    }
    mot_push_hidden_(ui, m, n);
    if ((n->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) != 0u &&
        (n->layout.motion_flags & LNV_UI_MOT_REPARENTED) == 0u &&
        ((n->layout_cache.flags & LNV_UI_HOT_FLAG_MOTION) != 0u ||
         (n->layout.motion_flags & LNV_UI_MOT_ACTIVE) != 0u)) {
        LnvUiMotMoveReq_ rep;
        memset(&rep, 0, sizeof(rep));
        rep.node = n->self_handle;
        rep.old_vp = old_vp;
        rep.reparented = 1u;
        if (mot_read_active_sp_(m, n, LNV_MOT_K_MOVE, win_bounds, &rep.rect, rep.vel)) rep.rect.y += lnv_uisticky_shift_(ui, n);
        if (lnv_vec_push(&m->moved, &rep) == LNV_OK) n->layout.motion_flags |= (uint8_t)LNV_UI_MOT_REPARENTED;
    }
}

static void lnv_uimotion_on_popup_open_(LnvUi *ui, LnvNode content, LnvViewportId vp)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    (void)vp;
    if (m != NULL) (void)lnv_vec_push(&m->arranged, &content);
}

static void lnv_uimotion_on_popup_close_(LnvUi *ui, const LnvUiPopupEntry_ *pe, LnvUiNode_ *cn)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    LnvRect wb;
    if (m == NULL || pe == NULL || cn == NULL) return;
    wb = lnv_node_window_bounds(ui, pe->content);
    if ((cn->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) != 0u) {
        mot_collect_fly_out_rec_(ui, m, cn, pe->viewport, wb, false);
    }
    mot_push_hidden_(ui, m, cn);
    if ((cn->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) != 0u && mot_find_exit_(m, cn) == SIZE_MAX) {
        LnvColor8 scrim = lnv_color8(0u, 0u, 0u, 89u);
        bool has_scrim = (pe->flags & LNV_POPUP_SCRIM) != 0u;
        if (has_scrim) {
            const LnvTheme *th = lnv_uistyle_effective_theme_ext_(ui, cn);
            LnvValue tv;
            if (th != NULL && lnv_theme_token(th, "color.scrim", &tv) == LNV_OK && tv.type == LNV_VALUE_COLOR) {
                scrim = tv.u.color;
            }
        }
        (void)mot_start_exit_(ui, m, cn, cn->parent, pe->viewport, wb, 0.0f, true, true, has_scrim, scrim);
    }
}

static void lnv_uimotion_on_viewport_destroy_(LnvUi *ui, LnvViewportId vp)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    size_t i;
    if (m == NULL) return;
    for (i = m->entries.count; i > 0u;) {
        if (((const LnvUiMotionEntry_ *)m->entries.data)[--i].viewport == vp) mot_remove_(ui, m, (uint32_t)i);
    }
    for (i = 0u; i < m->exits.count; ++i) {
        if (((const LnvUiMotExit_ *)m->exits.data)[i].viewport == vp) mot_drop_exit_(ui, m, i, true);
    }
    mot_sweep_exits_(ui, m);
}

static bool lnv_uimotion_draw_node_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *n,
                                    LnvRect *io_box, float *io_opacity, uint32_t *io_pushes)
{
    const LnvUiMotion_ *m = (const LnvUiMotion_ *)ui->motion;
    uint32_t idx;
    const LnvUiMotionEntry_ *e;
    if ((n->layout.motion_flags & LNV_UI_MOT_HIDDEN_BY_FLY) != 0u) return false;
    if (m == NULL) return true;
    idx = mot_find_(m, n->self_handle.id);
    if (idx == UINT32_MAX) return true;
    e = &((const LnvUiMotionEntry_ *)m->entries.data)[idx];

    if ((e->kinds & LNV_MOT_K_ROW_TOP) != 0u && m->head.draw_top_node.id != n->self_handle.id) return false;
    if ((e->kinds & LNV_MOT_K_MOVE) != 0u) {
        *io_box = lnv_rect(e->sp[0].cur, e->sp[1].cur + lnv_uisticky_shift_(ui, n), fmaxf(0.0f, e->sp[2].cur), fmaxf(0.0f, e->sp[3].cur));
    }
    if ((e->kinds & LNV_MOT_K_ENTER) != 0u &&
        !mot_apply_efx_draw_(canvas, *io_box, e->flags, e->p, e->distance, e->scale, false, io_opacity, io_pushes)) {
        return false;
    }
    return true;
}

static void lnv_uimotion_draw_exiting_children_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *parent)
{
    if (parent != NULL) mot_draw_exits_(ui, canvas, parent->self_handle.id, 0u, 0.0f, 0.0f, false);
}

static void lnv_uimotion_draw_viewport_exits_(LnvUi *ui, LnvViewportId vp, LnvCanvas *canvas, float vp_w, float vp_h)
{
    mot_draw_exits_(ui, canvas, 0u, vp, vp_w, vp_h, true);
}

static void lnv_uimotion_draw_viewport_flies_(LnvUi *ui, LnvViewportId viewport, LnvCanvas *canvas)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    const LnvUiMotionEntry_ *ents;
    size_t i;
    if (m == NULL) return;
    ents = (const LnvUiMotionEntry_ *)m->entries.data;
    for (i = 0u; i < m->entries.count; ++i) {
        const LnvUiMotionEntry_ *e = &ents[i];
        const LnvUiNode_ *n;
        float cw, ch, dw, dh;
        LnvMat3 xf;
        if ((e->kinds & LNV_MOT_K_FLY) == 0u || e->viewport != viewport) continue;
        n = lnv_ui_get_node_(ui, e->node);
        if (n == NULL) continue;
        cw = e->sp[2].cur; ch = e->sp[3].cur;
        dw = n->layout.bounds.w; dh = n->layout.bounds.h;
        if (cw <= 0.001f || ch <= 0.001f || dw <= 0.001f || dh <= 0.001f) continue;
        xf = lnv_mat3_identity();
        xf.m[0] = cw / dw; xf.m[4] = ch / dh;
        xf.m[6] = e->sp[0].cur; xf.m[7] = e->sp[1].cur;
        lnv_canvas_push_transform(canvas, &xf);
        mot_draw_override_(ui, m, canvas, n, lnv_rect(0.0f, 0.0f, dw, dh), false);
        lnv_canvas_pop(canvas);
    }
}

static void lnv_uimotion_on_viewport_drawn_(LnvUi *ui, LnvViewportId viewport)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    LnvUiMotionEntry_ *ents;
    LnvUiMotExit_ *exs;
    int64_t now;
    bool any_left = false;
    size_t i;
    if (m == NULL) return;
    ents = (LnvUiMotionEntry_ *)m->entries.data;
    exs = (LnvUiMotExit_ *)m->exits.data;
    now = ui->has_frame ? ui->frame.time_ns : 0;
    for (i = 0u; i < m->entries.count; ++i) {
        if (ents[i].anchored == LNV_MOT_WAITS) {
            if (ents[i].viewport == viewport) {
                ents[i].anchored = LNV_MOT_DRAWN; ents[i].start_ns = now; ents[i].spring_start_ns = now;
            } else any_left = true;
        }
    }
    for (i = 0u; i < m->exits.count; ++i) {
        if (exs[i].anchored == LNV_MOT_WAITS) {
            if (exs[i].viewport == viewport) { exs[i].anchored = LNV_MOT_DRAWN; exs[i].start_ns = now; }
            else any_left = true;
        }
    }
    m->head.has_unanchored = any_left;
}

/* ==== RFC-0047: Virtualized Row Motions ====================================================== */

static LNV_UI_NOINLINE_ bool mot_rect_overlaps_(LnvRect a, LnvRect b)
{
    return a.x + a.w > b.x && a.x < b.x + b.w && a.y + a.h > b.y && a.y < b.y + b.h;
}

static LNV_UI_NOINLINE_ bool mot_row_marked_(const LnvUiMotion_ *m, uint64_t list_id,
                                             uint32_t idx, uint64_t key, uint8_t is_drop)
{
    const LnvUiMotRng_ *rs = (const LnvUiMotRng_ *)m->row_rngs.data;
    const LnvUiMotId_ *ids = (const LnvUiMotId_ *)m->row_ids.data;
    size_t i;
    for (i = 0u; i < m->row_rngs.count; ++i) {
        if (rs[i].list_id == list_id && rs[i].is_drop == is_drop &&
            idx >= rs[i].first && idx - rs[i].first < rs[i].count) {
            return true;
        }
    }
    if (key != 0u) {
        for (i = 0u; i < m->row_ids.count; ++i) {
            if (ids[i].list_id == list_id && ids[i].is_drop == is_drop && ids[i].id == key) return true;
        }
    }
    return false;
}

static LNV_UI_NOINLINE_ void mot_cancel_reset_exits_(LnvUi *ui, LnvUiMotion_ *m, uint64_t list_id,
                                                     uint64_t match_key, bool all_reset)
{
    LnvUiMotExit_ *exs = (LnvUiMotExit_ *)m->exits.data;
    size_t i;
    for (i = 0u; i < m->exits.count; ++i) {
        if (exs[i].root.id == 0u || exs[i].parent.id != list_id || !exs[i].from_reset) continue;
        if (all_reset || (match_key != 0u && exs[i].row_key == match_key)) {
            mot_drop_exit_(ui, m, i, true);
        }
    }
}

static LNV_UI_NOINLINE_ bool mot_can_row_move_(const LnvUi *ui, const LnvUiNode_ *n)
{
    return (n->layout_cache.flags & LNV_UI_HOT_FLAG_MOTION) != 0u && mot_bits_(ui, n, LNV_PROP_MOVE_MOTION) != 0u;
}

static LNV_UI_NOINLINE_ void mot_start_row_slide_(LnvUi *ui, LnvUiMotion_ *m, LnvUiNode_ *n, LnvViewportId vp,
                                                  LnvRect view, bool horiz, LnvRect start, const float *vel,
                                                  bool was_moving, bool on_top, int64_t now)
{
    LnvRect target = n->layout.bounds;
    float v_lo = horiz ? view.x : view.y;
    float v_hi = horiz ? (view.x + view.w) : (view.y + view.h);
    float row_ext = horiz ? target.w : target.h;
    float *s = horiz ? &start.x : &start.y;
    float t = horiz ? target.x : target.y;
    static const float zvel[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    if (!was_moving && ((*s + row_ext <= v_lo && t + row_ext <= v_lo) || (*s >= v_hi && t >= v_hi))) return;
    if (*s < t) {
        float lo = fminf(t, v_lo - row_ext);
        if (*s < lo) *s = lo;
    } else if (*s > t) {
        float hi = fmaxf(t, v_hi);
        if (*s > hi) *s = hi;
    }
    if (mot_setup_spring_(ui, m, n, LNV_MOT_K_MOVE, vp, &start.x, &target.x, vel != NULL ? vel : zvel, was_moving, now) && on_top) {
        uint32_t idx = mot_find_(m, n->self_handle.id);
        if (idx != UINT32_MAX) {
            ((LnvUiMotionEntry_ *)m->entries.data)[idx].kinds |= (uint8_t)LNV_MOT_K_ROW_TOP;
            m->head.has_top_rows = true;
        }
    }
}

/* The one of row_before that `a` was, or -1. They are nearly in the same order, so it is looked for behind the last one that was found. */
static LNV_UI_NOINLINE_ int32_t mot_row_was_(const LnvUiMotion_ *m, const LnvUiMotRowList_ *rl, const LnvUiMotRowAfter_ *a,
                                             size_t *io_from)
{
    const LnvUiMotRowBefore_ *bef = (const LnvUiMotRowBefore_ *)m->row_before.data;
    const bool by_key = rl->has_keys && a->key != 0u;
    size_t k, j = *io_from;
    if (!by_key && (rl->had_reset || (a->flags & LNV_MOT_ROW_KEPT) == 0u)) return -1;
    for (k = 0u; k < m->row_before.count; ++k, ++j) {
        if (j >= m->row_before.count) j = 0u;
        if (bef[j].list_id == rl->list.id && (by_key ? bef[j].key == a->key : bef[j].node.id == a->node.id)) {
            *io_from = j + 1u;
            return (int32_t)j;
        }
    }
    return -1;
}

static LNV_UI_NOINLINE_ void mot_apply_one_row_list_(LnvUi *ui, LnvUiMotion_ *m, LnvUiMotRowList_ *rl,
                                                     int64_t now, bool reduced)
{
    const LnvUiNode_ *pn = lnv_ui_get_node_(ui, rl->list);
    const LnvUiMotRowBefore_ *bef = (const LnvUiMotRowBefore_ *)m->row_before.data;
    LnvUiMotRowAfter_ *aft = (LnvUiMotRowAfter_ *)m->row_after.data;
    size_t acnt = m->row_after.count, i, from = 0u, prev = SIZE_MAX, next = 0u;
    uint32_t matched = 0u, stagger_step = 0u;
    LnvViewportId vp;
    int64_t stagger_ns;
    bool can_slide;

    if (pn == NULL || !rl->committed || !mot_visible_now_(ui, pn)) {
        mot_cancel_reset_exits_(ui, m, rl->list.id, 0u, true);
        return;
    }

    for (i = 0u; i < acnt; ++i) {
        if (aft[i].list_id != rl->list.id) continue;
        aft[i].match = mot_row_was_(m, rl, &aft[i], &from);
        if (aft[i].match >= 0) matched++;
    }

    if (rl->had_reset && (!rl->has_keys || matched == 0u)) { /* another content */
        mot_cancel_reset_exits_(ui, m, rl->list.id, 0u, true);
        return;
    }

    if (rl->had_reset) {
        LnvUiMotExit_ *exs = (LnvUiMotExit_ *)m->exits.data;
        for (i = 0u; i < acnt; ++i) {
            if (aft[i].list_id == rl->list.id && aft[i].match >= 0 && aft[i].key != 0u) {
                mot_cancel_reset_exits_(ui, m, rl->list.id, aft[i].key, false);
            }
        }
        for (i = 0u; i < m->exits.count; ++i) {
            if (exs[i].parent.id == rl->list.id) exs[i].from_reset = 0u;
        }
    }

    vp = lnv_ui_node_viewport_(ui, rl->list);
    stagger_ns = (pn->layout_cache.flags & LNV_UI_HOT_FLAG_MOTION) != 0u ? mot_dur_(ui, pn, LNV_PROP_MOTION_STAGGER) : 0;
    can_slide = !reduced && !mot_vp_resized_(m, vp);

    for (i = 0u; i < acnt; ++i) {
        LnvUiNode_ *an;
        LnvRect start;
        const float *vp_vel;
        bool was_moving = false;
        if (aft[i].list_id != rl->list.id || aft[i].match < 0) continue;
        an = lnv_ui_get_node_(ui, aft[i].node);
        if (an == NULL) { aft[i].match = -1; continue; }
        if (mot_row_marked_(m, rl->list.id, aft[i].index, aft[i].key, 1u)) {
            lnv_uimotion_forget_(ui, an->self_handle); /* the hand has brought it there */
            aft[i].match = -1;
            continue;
        }
        {
            uint32_t aidx = aft[i].node.id == bef[aft[i].match].node.id ? mot_find_(m, an->self_handle.id) : UINT32_MAX;
            const LnvUiMotionEntry_ *ae = aidx != UINT32_MAX ? &((const LnvUiMotionEntry_ *)m->entries.data)[aidx] : NULL;
            if (ae != NULL && (ae->kinds & LNV_MOT_K_MOVE) != 0u) {
                start = lnv_rect(ae->sp[0].cur, ae->sp[1].cur, fmaxf(0.0f, ae->sp[2].cur), fmaxf(0.0f, ae->sp[3].cur));
                vp_vel = bef[aft[i].match].vel;
                was_moving = true;
            } else {
                start = bef[aft[i].match].rect;
                vp_vel = bef[aft[i].match].vel;
            }
        }
        aft[i].dx = start.x - an->layout.bounds.x;
        aft[i].dy = start.y - an->layout.bounds.y;
        if (can_slide && mot_can_row_move_(ui, an)) {
            mot_start_row_slide_(ui, m, an, vp, rl->view, rl->horiz != 0u, start, vp_vel, was_moving,
                                 (aft[i].flags & LNV_MOT_ROW_MOVED) != 0u, now);
            rl->has_moves = 1u;
        }
    }

    for (i = 0u; i < acnt; ++i) {
        LnvUiNode_ *an;
        if (aft[i].list_id != rl->list.id) continue;
        if (aft[i].match >= 0) {
            if ((aft[i].flags & LNV_MOT_ROW_MOVED) == 0u) prev = i;   /* one that is moved goes its own way */
            continue;
        }
        an = lnv_ui_get_node_(ui, aft[i].node);
        if (an == NULL || mot_row_marked_(m, rl->list.id, aft[i].index, aft[i].key, 1u)) continue;
        if (rl->had_reset || mot_row_marked_(m, rl->list.id, aft[i].index, aft[i].key, 0u)) {
            LnvUiMotEfx_ efx;
            if (mot_rect_overlaps_(an->layout.bounds, rl->view) &&
                mot_read_efx_(ui, an, LNV_PROP_ENTER_MOTION, LNV_MOT_ENTER_DEF_NS, reduced, &efx)) {
                int64_t del = stagger_ns > 0
                            ? (int64_t)(stagger_step > LNV_MOT_MAX_STAGGER ? LNV_MOT_MAX_STAGGER : stagger_step) * stagger_ns
                            : 0;
                stagger_step++;
                mot_begin_enter_(ui, m, an, vp, &efx, now, del, 0.0f, false, true);
            }
        } else if (can_slide && mot_can_row_move_(ui, an)) {
            size_t best = prev; /* the nearest one that was here before: the last one, or the next one */
            if (next <= i) {
                for (next = i + 1u; next < acnt && (aft[next].list_id != rl->list.id || aft[next].match < 0 ||
                                                    (aft[next].flags & LNV_MOT_ROW_MOVED) != 0u); ++next) {}
            }
            if (next < acnt && (prev == SIZE_MAX || aft[next].index - aft[i].index < aft[i].index - aft[prev].index)) best = next;
            if (best != SIZE_MAX) {
                LnvRect start = lnv_rect(an->layout.bounds.x + aft[best].dx, an->layout.bounds.y + aft[best].dy,
                                         an->layout.bounds.w, an->layout.bounds.h);
                mot_start_row_slide_(ui, m, an, vp, rl->view, rl->horiz != 0u, start, NULL, false, false, now);
                rl->has_moves = 1u;
            }
        }
    }
}

static LNV_UI_NOINLINE_ void mot_apply_row_batches_(LnvUi *ui, LnvUiMotion_ *m, int64_t now, bool reduced)
{
    LnvUiMotRowList_ *rls = (LnvUiMotRowList_ *)m->row_lists.data;
    size_t i;
    for (i = 0u; i < m->row_lists.count; ++i) {
        if (!rls[i].has_batch) continue;
        mot_apply_one_row_list_(ui, m, &rls[i], now, reduced);
        rls[i].has_batch = rls[i].committed = rls[i].had_reset = 0u;
    }
    m->row_before.count = m->row_after.count = m->row_rngs.count = m->row_ids.count = 0u;
    mot_refresh_flies_(m);
}

static LNV_UI_NOINLINE_ void mot_clear_list_(LnvUi *ui, LnvUiMotion_ *m, LnvNode list, LnvUiMotRowList_ *rl)
{
    const LnvUiNode_ *pn = lnv_ui_get_node_(ui, list);
    size_t i;
    if (rl != NULL) rl->has_batch = rl->committed = rl->had_reset = rl->has_moves = 0u;
    if (pn != NULL) {
        LnvNode ch;
        for (ch = pn->first_child; ch.id != 0u;) {
            const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
            uint32_t idx;
            if (cn == NULL) break;
            if ((cn->layout.motion_flags & LNV_UI_MOT_ACTIVE) != 0u && (idx = mot_find_(m, ch.id)) != UINT32_MAX) {
                mot_remove_(ui, m, idx);
            }
            ch = cn->next_sibling;
        }
    }
    for (i = 0u; i < m->exits.count; ++i) {
        if (((const LnvUiMotExit_ *)m->exits.data)[i].parent.id == list.id) mot_drop_exit_(ui, m, i, true);
    }
    mot_sweep_exits_(ui, m);
}

static bool lnv_uimotion_rows_open_(LnvUi *ui, LnvNode list, LnvRect view, uint32_t flags)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    LnvUiMotRowList_ *rl;
    if (m == NULL) return false;
    rl = mot_find_rl_(m, list.id, true);
    if (rl == NULL) return false;
    if ((flags & LNV_MOT_OPEN_RESET) != 0u) rl->had_reset = 1u;
    if (rl->has_batch) return false;
    rl->has_batch = 1u;
    rl->committed = 0u;
    rl->view = view;
    rl->horiz = (flags & LNV_MOT_OPEN_HORIZ) != 0u ? 1u : 0u;
    rl->has_keys = (flags & LNV_MOT_OPEN_KEYS) != 0u ? 1u : 0u;
    return true;
}

static void lnv_uimotion_row_put_(LnvUi *ui, LnvNode list, LnvNode row, uint64_t key, uint32_t index, uint32_t flags)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    const LnvUiNode_ *in = lnv_ui_get_node_(ui, row);
    LnvUiMotRowList_ *rl;
    if (m == NULL || in == NULL) return;
    rl = mot_find_rl_(m, list.id, false);
    if (rl == NULL || !rl->has_batch) return;
    if ((flags & LNV_MOT_ROW_AFTER) == 0u) {
        LnvUiMotRowBefore_ *b;
        if (!in->layout.has_arranged || lnv_vec_reserve(&m->row_before, m->row_before.count + 1u) != LNV_OK) return;
        b = &((LnvUiMotRowBefore_ *)m->row_before.data)[m->row_before.count++];
        memset(b, 0, sizeof(*b));
        b->list_id = list.id;
        b->node = row;
        b->key = rl->has_keys ? key : 0u;
        (void)mot_read_active_sp_(m, in, LNV_MOT_K_MOVE, in->layout.bounds, &b->rect, b->vel);
        b->visible = mot_rect_overlaps_(b->rect, rl->view) ? 1u : 0u;
    } else if (lnv_vec_reserve(&m->row_after, m->row_after.count + 1u) == LNV_OK) {
        LnvUiMotRowAfter_ *a = &((LnvUiMotRowAfter_ *)m->row_after.data)[m->row_after.count++];
        /* From the top to the bottom, whatever the order of the nodes is: that is how they come in one after the other. */
        for (; a > (LnvUiMotRowAfter_ *)m->row_after.data && a[-1].list_id == list.id && a[-1].index > index; --a) a[0] = a[-1];
        memset(a, 0, sizeof(*a));
        a->list_id = list.id;
        a->node = row;
        a->key = rl->has_keys ? key : 0u;
        a->index = index;
        a->match = -1;
        a->flags = (uint8_t)(flags & 0x7Fu);
    }
}

static bool lnv_uimotion_row_exit_(LnvUi *ui, LnvNode list, LnvNode row, uint64_t key, uint32_t flags)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    LnvUiNode_ *n = lnv_ui_get_node_(ui, row), *pn = lnv_ui_get_node_(ui, list);
    LnvUiMotRowList_ *rl;
    LnvUiMotEfx_ efx;
    LnvRect vis_r;
    float dist = 0.0f;
    bool vis = false, from_reset = (flags & LNV_MOT_EXIT_RESET) != 0u;
    uint32_t saved_lay;
    size_t i, ex_idx;
    if (m == NULL || ui->ui_destroying || n == NULL || pn == NULL ||
        (pn->flags & (LNV_UI_NODE_FLAG_DESTROYING | LNV_UI_NODE_FLAG_TEARDOWN)) != 0u) {
        return false;
    }
    rl = mot_find_rl_(m, list.id, false);
    if (from_reset && (rl == NULL || !rl->has_keys)) return false;

    vis_r = n->layout.bounds;
    if (rl != NULL && rl->has_batch) {
        const LnvUiMotRowBefore_ *bef = (const LnvUiMotRowBefore_ *)m->row_before.data;
        for (i = 0u; i < m->row_before.count; ++i) {
            if (bef[i].list_id == list.id && bef[i].node.id == row.id) {
                vis = bef[i].visible != 0u;
                vis_r = bef[i].rect;
                break;
            }
        }
    } else if (rl != NULL) {
        vis = mot_rect_overlaps_(vis_r, rl->view);
    }

    if (!vis || !mot_read_efx_(ui, n, LNV_PROP_EXIT_MOTION, LNV_MOT_EXIT_DEF_NS, mot_reduced_(ui), &efx)) {
        if (vis) mot_collect_fly_out_rec_(ui, m, n, lnv_ui_node_viewport_(ui, row), lnv_node_window_bounds(ui, row), false);
        return false;
    }

    if (rl != NULL) dist = fmaxf(0.0f, rl->horiz ? (vis_r.x - rl->view.x) : (vis_r.y - rl->view.y));
    n->layout.motion_flags |= (uint8_t)LNV_UI_MOT_WAS_VISIBLE;
    saved_lay = ui->in_layout_depth;
    ui->in_layout_depth = 0u;
    m->head.allow_row_exit = true;
    lnv_node_destroy(ui, row); /* handlers of the application: `rl`, `n` and `pn` may be others now */
    m->head.allow_row_exit = false;
    ui->in_layout_depth = saved_lay;

    ex_idx = mot_find_exit_(m, mot_raw_node_(ui, row));
    if (ex_idx != SIZE_MAX) {
        LnvUiMotExit_ *exs = (LnvUiMotExit_ *)m->exits.data, *ex = &exs[ex_idx];
        uint32_t cnt = 0u;
        size_t worst = SIZE_MAX;
        float worst_d = -1.0f;
        ex->bounds = vis_r;
        ex->row_key = key;
        ex->from_reset = from_reset ? 1u : 0u;
        ex->row_depth = (uint8_t)((flags >> 8) & 0xFFu);
        ex->row_flags = (uint8_t)(flags & (LNV_MOT_ROW_HAS_KIDS | LNV_MOT_ROW_EXPANDED));
        ex->row_dist = dist;
        for (i = 0u; i < m->exits.count; ++i) {
            if (exs[i].root.id == 0u || exs[i].parent.id != list.id) continue;
            cnt++;
            if (exs[i].row_dist > worst_d) { worst_d = exs[i].row_dist; worst = i; }
        }
        if (cnt > LNV_MOT_MAX_ROW_EXITS && worst != SIZE_MAX) {
            mot_drop_exit_(ui, m, worst, true);
            mot_sweep_exits_(ui, m);
        }
    }
    return true;
}

static void lnv_uimotion_rows_end_(LnvUi *ui, LnvNode list, LnvRect view, uint32_t cols, float dx, float dy)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    LnvUiMotRowList_ *rl;
    const LnvUiNode_ *pn;
    size_t i;
    if (m == NULL) return;
    rl = mot_find_rl_(m, list.id, false);
    if (cols == 0u) { mot_clear_list_(ui, m, list, rl); return; }
    if (rl == NULL) return;

    if (dx != 0.0f || dy != 0.0f) {
        if (rl->has_batch) {
            LnvUiMotRowBefore_ *bef = (LnvUiMotRowBefore_ *)m->row_before.data;
            for (i = 0u; i < m->row_before.count; ++i) {
                if (bef[i].list_id == list.id) { bef[i].rect.x += dx; bef[i].rect.y += dy; }
            }
        }
        pn = lnv_ui_get_node_(ui, list);
        if (pn != NULL && rl->has_moves) {
            LnvNode ch;
            bool any = false;
            for (ch = pn->first_child; ch.id != 0u;) {
                const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
                uint32_t idx;
                if (cn == NULL) break;
                if ((cn->layout.motion_flags & LNV_UI_MOT_ACTIVE) != 0u && (idx = mot_find_(m, ch.id)) != UINT32_MAX) {
                    LnvUiMotionEntry_ *e = &((LnvUiMotionEntry_ *)m->entries.data)[idx];
                    if ((e->kinds & LNV_MOT_K_MOVE) != 0u) {
                        e->sp[0].from += dx; e->sp[0].target += dx; e->sp[0].cur += dx;
                        e->sp[1].from += dy; e->sp[1].target += dy; e->sp[1].cur += dy;
                        any = true;
                    }
                }
                ch = cn->next_sibling;
            }
            rl->has_moves = any ? 1u : 0u;
        }
        if (pn != NULL && (pn->layout.motion_flags & LNV_UI_MOT_HAS_EXITS) != 0u) {
            LnvUiMotExit_ *exs = (LnvUiMotExit_ *)m->exits.data;
            for (i = 0u; i < m->exits.count; ++i) {
                if (exs[i].root.id != 0u && exs[i].parent.id == list.id) {
                    exs[i].bounds.x += dx;
                    exs[i].bounds.y += dy;
                }
            }
        }
    }

    if (!rl->has_batch) {
        if (rl->has_moves && (rl->cols != cols || fabsf(rl->view.w - view.w) > 0.5f || fabsf(rl->view.h - view.h) > 0.5f)) {
            mot_clear_list_(ui, m, list, rl);
        }
        rl->view = view;
        rl->cols = cols;
        return;
    }
    rl->view = view;
    rl->cols = cols;
    rl->committed = 1u;
}

static uint32_t mot_map_move_idx_(uint32_t idx, uint32_t from, uint32_t cnt, uint32_t to)
{
    if (idx >= from && idx - from < cnt) return to + (idx - from);
    if (to > from && idx >= from + cnt && idx < to + cnt) return idx - cnt;
    if (to < from && idx >= to && idx < from) return idx + cnt;
    return idx;
}

static LNV_UI_NOINLINE_ void mot_push_rng_(LnvUiMotion_ *m, uint64_t list_id, uint32_t first, uint32_t count, uint8_t is_drop)
{
    LnvUiMotRng_ r;
    if (count == 0u || m->row_rngs.count >= LNV_MOT_MAX_ROW_RNGS) return;
    r.list_id = list_id; r.first = first; r.count = count; r.is_drop = is_drop;
    (void)lnv_vec_push(&m->row_rngs, &r);
}

static LNV_UI_NOINLINE_ void mot_split_move_rng_(LnvUiMotion_ *m, uint64_t list_id, uint32_t cur, uint32_t end,
                                                 uint32_t from, uint32_t cnt, uint32_t to)
{
    uint32_t s_lo = to < from ? to : from, s_hi = (to > from ? to : from) + cnt;
    while (cur < end) {
        uint32_t nxt = end;
        if (s_lo > cur && s_lo < nxt) nxt = s_lo;
        if (from > cur && from < nxt) nxt = from;
        if (from + cnt > cur && from + cnt < nxt) nxt = from + cnt;
        if (s_hi > cur && s_hi < nxt) nxt = s_hi;
        mot_push_rng_(m, list_id, mot_map_move_idx_(cur, from, cnt, to), nxt - cur, 0u);
        cur = nxt;
    }
}

static void lnv_uimotion_rows_mark_(LnvUi *ui, LnvNode list, uint32_t op,
                                    const void *a, uint32_t a_cnt, const void *b, uint32_t b_cnt)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    LnvUiMotRowList_ *rl;
    size_t i;
    uint32_t j;
    if (m == NULL) return;
    rl = mot_find_rl_(m, list.id, false);
    if (rl == NULL || !rl->has_batch) return;

    if (op == 0u) {
        const LnvListChange *c = (a_cnt > 0u) ? (const LnvListChange *)a : NULL;
        size_t n0 = m->row_rngs.count;
        bool in_one = false;
        if (c == NULL || c->kind == LNV_LIST_CHANGE_RESET) {
            LnvUiMotRng_ *rs = (LnvUiMotRng_ *)m->row_rngs.data;
            for (i = 0u; i < n0; ++i) if (rs[i].list_id == list.id && !rs[i].is_drop) rs[i].count = 0u;
            return;
        }
        for (i = 0u; i < n0; ++i) {
            LnvUiMotRng_ *rs = (LnvUiMotRng_ *)m->row_rngs.data, r;
            if (rs[i].list_id != list.id || rs[i].is_drop || rs[i].count == 0u) continue;
            r = rs[i];
            if (c->kind == LNV_LIST_CHANGE_INSERT) {
                if (!in_one && c->index >= r.first && c->index - r.first <= r.count) {
                    rs[i].count += c->count; /* in the middle of new ones, or beside them: many are often put in one by one */
                    in_one = true;
                } else if (r.first >= c->index) {
                    rs[i].first += c->count;
                }
            } else if (c->kind == LNV_LIST_CHANGE_REMOVE) {
                uint32_t hi = r.first + r.count, rhi = c->index + c->count;
                if (r.first >= rhi) rs[i].first -= c->count;
                else if (hi > c->index) {
                    uint32_t kl = r.first < c->index ? (c->index - r.first) : 0u;
                    uint32_t kr = hi > rhi ? (hi - rhi) : 0u;
                    rs[i].first = kl > 0u ? r.first : c->index;
                    rs[i].count = kl + kr;
                }
            } else if (c->kind == LNV_LIST_CHANGE_MOVE) {
                rs[i].count = 0u;
                mot_split_move_rng_(m, list.id, r.first, r.first + r.count, c->index, c->count, c->to_index);
            }
        }
        if (c->kind == LNV_LIST_CHANGE_INSERT && !in_one) mot_push_rng_(m, list.id, c->index, c->count, 0u);
    } else if (op == 1u) {
        const LnvWtvRow_ *old_r = (const LnvWtvRow_ *)a, *vis_r = (const LnvWtvRow_ *)b;
        uint64_t bloom = 0u;
        size_t base = m->row_ids.count, k;
        uint32_t lim = b_cnt < 256u ? b_cnt : 256u;
        for (j = 0u; j < lim; ++j) {
            LnvUiMotId_ id;
            id.list_id = list.id; id.id = vis_r[j].node_id; id.is_drop = 0u;
            if (lnv_vec_push(&m->row_ids, &id) == LNV_OK) bloom |= 1ull << ((id.id * 11400714819323198485ull) >> 58);
        }
        for (j = 0u; j < a_cnt && m->row_ids.count > base; ++j) {
            uint64_t aid = old_r[j].node_id;
            if ((bloom & (1ull << ((aid * 11400714819323198485ull) >> 58))) == 0u) continue;
            for (k = base; k < m->row_ids.count; ++k) {
                LnvUiMotId_ *ids = (LnvUiMotId_ *)m->row_ids.data;
                if (ids[k].id == aid) { ids[k] = ids[--m->row_ids.count]; break; }
            }
        }
    } else if (op == 2u) {
        const LnvListRange *rngs = (const LnvListRange *)a;
        const uint64_t *ids = (const uint64_t *)b;
        for (j = 0u; rngs != NULL && j < a_cnt; ++j) mot_push_rng_(m, list.id, rngs[j].first, rngs[j].count, 1u);
        for (j = 0u; ids != NULL && j < b_cnt; ++j) {
            LnvUiMotId_ di;
            di.list_id = list.id; di.id = ids[j]; di.is_drop = 1u;
            (void)lnv_vec_push(&m->row_ids, &di);
        }
    }
}

static LnvRect lnv_uimotion_drawn_rect_hook_(const LnvUi *ui, const LnvUiNode_ *n, float *out_opacity)
{
    const LnvUiMotion_ *m = (const LnvUiMotion_ *)ui->motion;
    LnvRect box = n->layout.bounds;
    float alpha = 1.0f;
    uint32_t idx;
    if (m != NULL && (idx = mot_find_(m, n->self_handle.id)) != UINT32_MAX) {
        const LnvUiMotionEntry_ *e = &((const LnvUiMotionEntry_ *)m->entries.data)[idx];
        if ((e->kinds & LNV_MOT_K_MOVE) != 0u) {
            box = lnv_rect(e->sp[0].cur, e->sp[1].cur + lnv_uisticky_shift_(ui, n), fmaxf(0.0f, e->sp[2].cur), fmaxf(0.0f, e->sp[3].cur));
        }
        if ((e->kinds & LNV_MOT_K_ENTER) != 0u) {
            float rem = 1.0f - e->p, dx = 0.0f, dy = 0.0f;
            if ((e->flags & LNV_MOT_FLAG_FADE) != 0u) alpha = e->p;
            mot_dir_off_(e->flags, e->distance, &dx, &dy);
            box.x += dx * rem;
            box.y += dy * rem;
            if ((e->flags & LNV_MOT_FLAG_SCALE) != 0u) {
                float sc = e->scale + (1.0f - e->scale) * e->p;
                box.x += box.w * (1.0f - sc) * 0.5f;
                box.y += box.h * (1.0f - sc) * 0.5f;
                box.w *= sc;
                box.h *= sc;
            }
        }
    }
    if (out_opacity != NULL) *out_opacity = alpha;
    return box;
}

static void lnv_uimotion_draw_top_children_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *parent)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    LnvNode ch;
    if (m == NULL || !mot_is_row_container_(ui, parent)) return;
    for (ch = parent->first_child; ch.id != 0u;) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        uint32_t idx;
        if (cn == NULL) break;
        if ((cn->layout.motion_flags & LNV_UI_MOT_ACTIVE) != 0u &&
            (idx = mot_find_(m, ch.id)) != UINT32_MAX &&
            ((((const LnvUiMotionEntry_ *)m->entries.data)[idx].kinds & LNV_MOT_K_ROW_TOP) != 0u)) {
            m->head.draw_top_node = ch;
            lnv_uidraw_node_rec_(ui, canvas, cn);
            m->head.draw_top_node.id = 0u;
        }
        ch = cn->next_sibling;
    }
}

static bool lnv_uimotion_next_row_exit_(const LnvUi *ui, const LnvUiNode_ *parent, size_t *io_cursor,
                                        LnvUiMotRowExitInfo_ *out)
{
    const LnvUiMotion_ *m = (const LnvUiMotion_ *)ui->motion;
    const LnvUiMotExit_ *exs;
    size_t i;
    if (m == NULL || parent == NULL || io_cursor == NULL || out == NULL) return false;
    exs = (const LnvUiMotExit_ *)m->exits.data;
    for (i = *io_cursor; i < m->exits.count; ++i) {
        const LnvUiMotExit_ *ex = &exs[i];
        float dx = 0.0f, dy = 0.0f, rem;
        if (ex->root.id == 0u || ex->is_popup || ex->parent.id != parent->self_handle.id) continue;
        *io_cursor = i + 1u;
        rem = 1.0f - ex->p;
        mot_dir_off_(ex->flags, ex->distance, &dx, &dy);
        out->dx = -dx * rem;
        out->y = ex->bounds.y - dy * rem;
        out->h = ex->bounds.h;
        out->opacity = (ex->flags & LNV_MOT_FLAG_FADE) != 0u ? ex->p : 1.0f;
        out->depth = ex->row_depth;
        out->flags = ex->row_flags;
        return true;
    }
    *io_cursor = m->exits.count;
    return false;
}

static void lnv_uimotion_pose_(const LnvUi *ui, const LnvUiNode_ *n, LnvRect *io_box, LnvMat3 *out_around)
{
    const LnvUiMotion_ *m = (const LnvUiMotion_ *)ui->motion;
    const uint32_t idx = mot_find_(m, n->self_handle.id);
    const LnvUiMotionEntry_ *e;
    *out_around = lnv_mat3_identity();
    if (idx == UINT32_MAX) return;
    e = &((const LnvUiMotionEntry_ *)m->entries.data)[idx];
    if ((e->kinds & LNV_MOT_K_MOVE) != 0u) {
        *io_box = lnv_rect(e->sp[0].cur, e->sp[1].cur + lnv_uisticky_shift_(ui, n), fmaxf(0.0f, e->sp[2].cur), fmaxf(0.0f, e->sp[3].cur));
    }
    if ((e->kinds & LNV_MOT_K_ENTER) != 0u) (void)mot_efx_xform_(*io_box, e->flags, e->p, e->distance, e->scale, false, out_around);
}

static const LnvUiNode_ *lnv_uimotion_next_exit_(LnvUi *ui, const LnvUiNode_ *parent, size_t *io_cursor, LnvRect *out_box, LnvMat3 *out_around)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    size_t i;
    for (i = *io_cursor; i < m->exits.count; ++i) {
        const LnvUiMotExit_ *ex = &((const LnvUiMotExit_ *)m->exits.data)[i];
        const LnvUiNode_ *n = ex->root.id != 0u && !ex->is_popup && ex->parent.id == parent->self_handle.id ? mot_raw_node_(ui, ex->root) : NULL;
        if (n == NULL) continue;
        *io_cursor = i + 1u;
        *out_box = ex->bounds;
        (void)mot_efx_xform_(ex->bounds, ex->flags, ex->p, ex->distance, ex->scale, true, out_around);
        m->head.draw_exiting = !ex->is_live;
        return n;
    }
    m->head.draw_exiting = false;
    return NULL;
}

static const LnvUiMotionHooks_ lnv_uimotion_hooks_ = {
    lnv_uimotion_destroy_, lnv_uimotion_finish_, lnv_uimotion_needs_frame_,
    lnv_uimotion_begin_update_, lnv_uimotion_on_arrange_, lnv_uimotion_end_layout_,
    lnv_uimotion_on_visibility_, lnv_uimotion_on_side_, lnv_uimotion_on_node_destroy_, lnv_uimotion_on_node_reclaim_,
    lnv_uimotion_on_exit_strip_,
    lnv_uimotion_on_node_detach_, lnv_uimotion_forget_, lnv_uimotion_on_popup_open_, lnv_uimotion_on_popup_close_,
    lnv_uimotion_on_viewport_destroy_, lnv_uimotion_draw_node_,
    lnv_uimotion_draw_exiting_children_, lnv_uimotion_draw_viewport_exits_,
    lnv_uimotion_draw_viewport_flies_, lnv_uimotion_on_viewport_drawn_,
    lnv_uimotion_rows_open_, lnv_uimotion_row_put_, lnv_uimotion_row_exit_,
    lnv_uimotion_rows_end_, lnv_uimotion_rows_mark_,
    lnv_uimotion_drawn_rect_hook_, lnv_uimotion_draw_top_children_, lnv_uimotion_next_row_exit_,
    lnv_uimotion_pose_, lnv_uimotion_next_exit_,
};

LnvResult lnv_ui_enable_motion(LnvUi *ui)
{
    LnvUiMotion_ *m;
    LnvResult r;
    uint32_t vi;
    size_t i;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, "lnv_ui_enable_motion");
    if (r != LNV_OK) return r;
    if (ui->motion != NULL) return LNV_OK;
    m = (LnvUiMotion_ *)lnv_alloc(ui->alloc, sizeof(*m), LNV_ALIGNOF(LnvUiMotion_));
    if (m == NULL) return lnv_ui_fail_(ui, LNV_ERR_OUT_OF_MEMORY, "lnv_ui_enable_motion: out of memory");
    memset(m, 0, sizeof(*m));
    m->head.hooks = &lnv_uimotion_hooks_;
    for (i = 0u; i < sizeof(lnv_mot_vecs_) / sizeof(lnv_mot_vecs_[0]); ++i) {
        lnv_vec_init((LnvVec *)((char *)m + lnv_mot_vecs_[i].off), ui->alloc, lnv_mot_vecs_[i].sz, lnv_mot_vecs_[i].al);
    }
    ui->motion = &m->head;

    mot_walk_tree_(ui, m, lnv_ui_get_node_(ui, ui->root), 1, 0, false, NULL);
    for (vi = 0u; vi < LNV_UI_MAX_VIEWPORTS; ++vi) {
        if (ui->viewports[vi].active) mot_walk_tree_(ui, m, lnv_ui_get_node_(ui, ui->viewports[vi].root), 1, 0, false, NULL);
    }
    for (i = 0u; i < ui->popups.count; ++i) {
        mot_walk_tree_(ui, m, lnv_ui_get_node_(ui, LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i)->content), 1, 0, false, NULL);
    }
    return LNV_OK;
}
