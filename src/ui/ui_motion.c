/*
 * Lunivect UI - Control enter, exit, move, and shared-element motion (T6-FX-10, RFC-0046).
 * Linked only when the application calls lnv_ui_enable_motion.
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"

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

#define LNV_MOT_ENTER_DEF_NS   250000000LL
#define LNV_MOT_EXIT_DEF_NS    150000000LL
#define LNV_MOT_REDUCED_MAX_NS 150000000LL
#define LNV_MOT_MOVE_DEF_S     0.35f
#define LNV_MOT_MAX_STAGGER    20u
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
    LnvNode root;
    LnvNode parent;          /* {0} for popup exits */
    LnvViewportId viewport;
    LnvRect bounds;          /* parent-local for child exits, viewport-local for popup exits */
    uint8_t flags;           /* LNV_MOT_FLAG_* (excluding appear) */
    uint8_t anchored;
    uint8_t is_live;         /* 1 = live node (visibility hidden/collapsed or closed popup); 0 = destroyed subtree */
    uint8_t is_popup;        /* 1 = closed popup drawn in draw_viewport_exits */
    uint8_t has_scrim;
    LnvColor8 scrim_col;
    int64_t start_ns, duration_ns;
    float start_p, p, distance, scale;
} LnvUiMotExit_;

typedef char lnv_uimotion_exit_size_check_[(sizeof(LnvUiMotExit_) <= 160u) ? 1 : -1];

typedef struct LnvUiMotRect_ {
    LnvNode node;
    LnvRect rect;
} LnvUiMotRect_;

typedef struct LnvUiMotReparent_ {
    LnvNode node;
    LnvViewportId old_vp;
    LnvRect old_win;
    float vel[4];
} LnvUiMotReparent_;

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
    LnvVec arranged;         /* LnvNode */
    LnvVec hidden;           /* LnvUiMotRect_ (captures pre-collapse bounds for visibility exits) */
    LnvVec moved;            /* LnvUiMotRect_ */
    LnvVec reparented;       /* LnvUiMotReparent_ */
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
    {(uint16_t)offsetof(LnvUiMotion_, entries),    (uint16_t)sizeof(LnvUiMotionEntry_), (uint16_t)LNV_ALIGNOF(LnvUiMotionEntry_)},
    {(uint16_t)offsetof(LnvUiMotion_, exits),      (uint16_t)sizeof(LnvUiMotExit_),     (uint16_t)LNV_ALIGNOF(LnvUiMotExit_)},
    {(uint16_t)offsetof(LnvUiMotion_, arranged),   (uint16_t)sizeof(LnvNode),           (uint16_t)LNV_ALIGNOF(LnvNode)},
    {(uint16_t)offsetof(LnvUiMotion_, hidden),     (uint16_t)sizeof(LnvUiMotRect_),     (uint16_t)LNV_ALIGNOF(LnvUiMotRect_)},
    {(uint16_t)offsetof(LnvUiMotion_, moved),      (uint16_t)sizeof(LnvUiMotRect_),     (uint16_t)LNV_ALIGNOF(LnvUiMotRect_)},
    {(uint16_t)offsetof(LnvUiMotion_, reparented), (uint16_t)sizeof(LnvUiMotReparent_), (uint16_t)LNV_ALIGNOF(LnvUiMotReparent_)},
};

static LNV_UI_NOINLINE_ LnvUiNode_ *mot_raw_node_(const LnvUi *ui, LnvNode h)
{
    uint64_t raw = lnv_ui_decode_handle_(ui, h.id);
    return raw != 0u ? (LnvUiNode_ *)lnv_handle_table_get(&ui->nodes, raw) : NULL;
}

static bool mot_reduced_(const LnvUi *ui)
{
    return ui->anim_driver != NULL && lnv_anim_driver_reduced_motion(ui->anim_driver);
}

static bool mot_parent_live_(const LnvUi *ui, LnvNode p)
{
    const LnvUiNode_ *pn = lnv_ui_get_node_(ui, p);
    return pn != NULL && (pn->flags & (LNV_UI_NODE_FLAG_DESTROYING | LNV_UI_NODE_FLAG_TEARDOWN)) == 0u;
}

static LNV_UI_NOINLINE_ void mot_push_hidden_(LnvUiMotion_ *m, LnvNode node, LnvRect rect)
{
    LnvUiMotRect_ hr;
    hr.node = node;
    hr.rect = rect;
    (void)lnv_vec_push(&m->hidden, &hr);
}

/* ==== O(1) open-addressing hash table ======================================================== */

/* Unified probe: returns bucket slot for `id` (or first reusable/empty slot if absent). Sets *out_idx if found. */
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
    uint32_t found;
    uint32_t slot = mot_probe_(m, id, &found);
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

static LNV_UI_NOINLINE_ void mot_remove_(LnvUi *ui, LnvUiMotion_ *m, uint32_t idx)
{
    LnvUiMotionEntry_ *ents = (LnvUiMotionEntry_ *)m->entries.data;
    uint32_t last = (uint32_t)(m->entries.count - 1u);
    LnvNode removed = ents[idx].node;
    LnvUiNode_ *rn = lnv_ui_get_node_(ui, removed);
    if (rn != NULL) rn->layout.motion_flags &= (uint8_t)(0xFFu ^ LNV_UI_MOT_ACTIVE);
    mot_bput_(m, removed.id, LNV_MOT_TOMBSTONE);
    if (idx != last) {
        uint64_t mid = ents[last].node.id;
        mot_bput_(m, mid, idx + 1u);
        memcpy(&ents[idx], &ents[last], sizeof(*ents));
    }
    m->entries.count--;
}

static void mot_clear_kind_(LnvUi *ui, LnvUiMotion_ *m, uint32_t idx, uint8_t kind_mask)
{
    LnvUiMotionEntry_ *e = &((LnvUiMotionEntry_ *)m->entries.data)[idx];
    e->kinds &= (uint8_t)(0xFFu ^ kind_mask);
    if (e->kinds == 0u) mot_remove_(ui, m, idx);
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

static LNV_UI_NOINLINE_ void mot_set_spring4_(LnvUiMotionEntry_ *e, const float *s, const float *d, const float *v)
{
    int k;
    for (k = 0; k < 4; ++k) {
        e->sp[k].from = e->sp[k].cur = s[k];
        e->sp[k].vel0 = e->sp[k].cur_vel = v[k];
        e->sp[k].target = d[k];
    }
}

static LNV_UI_NOINLINE_ bool mot_apply_efx_draw_(LnvCanvas *canvas, LnvRect box, uint8_t flags,
                                                 float p, float dist, float scale, bool invert_dir,
                                                 float *io_opacity, uint32_t *io_pops)
{
    float rem = 1.0f - p, dx = 0.0f, dy = 0.0f, tx, ty, sc = 1.0f;
    if ((flags & LNV_MOT_FLAG_FADE) != 0u) {
        *io_opacity *= p;
        if (*io_opacity <= 0.0f) return false;
    }
    if ((flags & LNV_MOT_FLAG_SCALE) != 0u) {
        sc = scale + (1.0f - scale) * p;
        if (sc <= 0.0001f) return false;
    }
    mot_dir_off_(flags, dist, &dx, &dy);
    if (invert_dir) { dx = -dx; dy = -dy; }
    tx = dx * rem;
    ty = dy * rem;
    if (sc != 1.0f || tx != 0.0f || ty != 0.0f) {
        float cx = box.x + box.w * 0.5f;
        float cy = box.y + box.h * 0.5f;
        LnvMat3 xf = lnv_mat3_identity();
        xf.m[0] = sc; xf.m[4] = sc;
        xf.m[6] = cx + tx - cx * sc;
        xf.m[7] = cy + ty - cy * sc;
        lnv_canvas_push_transform(canvas, &xf);
        (*io_pops)++;
    }
    return true;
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

/* ==== Exit list helpers ====================================================================== */

static LNV_UI_NOINLINE_ size_t mot_find_exit_(const LnvUiMotion_ *m, uint64_t root_id)
{
    const LnvUiMotExit_ *exs = (const LnvUiMotExit_ *)m->exits.data;
    size_t i;
    for (i = 0u; i < m->exits.count; ++i) {
        if (exs[i].root.id == root_id) return i;
    }
    return SIZE_MAX;
}

static LNV_UI_NOINLINE_ void mot_remove_exit_(LnvUi *ui, LnvUiMotion_ *m, size_t idx, bool reclaim_destroyed)
{
    LnvUiMotExit_ *exs = (LnvUiMotExit_ *)m->exits.data;
    LnvNode parent = exs[idx].parent, root = exs[idx].root;
    bool reclaim = reclaim_destroyed && !exs[idx].is_live;
    bool has_p = false, has_pop = false;
    size_t i;
    if (idx + 1u < m->exits.count) {
        memmove(&exs[idx], &exs[idx + 1u], (m->exits.count - idx - 1u) * sizeof(LnvUiMotExit_));
    }
    m->exits.count--;
    for (i = 0u; i < m->exits.count; ++i) {
        if (exs[i].is_popup) has_pop = true;
        if (parent.id != 0u && exs[i].parent.id == parent.id) has_p = true;
    }
    m->head.has_vp_exits = has_pop;
    if (parent.id != 0u && !has_p) {
        LnvUiNode_ *pn = mot_raw_node_(ui, parent);
        if (pn != NULL) pn->layout.motion_flags &= (uint8_t)(0xFFu ^ LNV_UI_MOT_HAS_EXITS);
    }
    if (reclaim) lnv_uitree_finish_exit_rec_(ui, root);
}

static LNV_UI_NOINLINE_ bool mot_start_exit_(LnvUi *ui, LnvUiMotion_ *m, LnvUiNode_ *n,
                                             LnvNode parent, LnvViewportId vp, LnvRect box,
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
            box = lnv_rect(e->sp[0].cur, e->sp[1].cur, fmaxf(0.0f, e->sp[2].cur), fmaxf(0.0f, e->sp[3].cur));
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
    ex->parent = is_popup ? (LnvNode){0u} : parent;
    ex->viewport = vp;
    ex->bounds = box;
    ex->flags = efx.eff;
    ex->anchored = (from_enter || ui->render2d == NULL) ? 1u : 0u;
    ex->is_live = is_live ? 1u : 0u;
    ex->is_popup = is_popup ? 1u : 0u;
    ex->has_scrim = has_scrim ? 1u : 0u;
    ex->scrim_col = scrim_col;
    ex->start_ns = ui->has_frame ? ui->frame.time_ns : 0;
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
    if (!ex->anchored) m->head.has_unanchored = true;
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
        float alpha;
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

        alpha = 1.0f;
        if (!mot_apply_efx_draw_(canvas, ex->bounds, ex->flags, ex->p, ex->distance, ex->scale, true, &alpha, &pops)) {
            continue;
        }
        if (alpha < 1.0f) { lnv_canvas_push_opacity(canvas, alpha); pops++; }
        m->head.draw_override_node = ex->root;
        m->head.draw_override_box = ex->bounds;
        if (!ex->is_live) m->head.draw_exiting = true;
        lnv_uidraw_node_rec_(ui, canvas, n);
        m->head.draw_exiting = false;
        m->head.draw_override_node.id = 0u;
        while (pops-- > 0u) lnv_canvas_pop(canvas);
    }
}

/* ==== Visibility & tree helpers ============================================================== */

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

static LNV_UI_NOINLINE_ void mot_clear_vis_rec_(LnvUi *ui, LnvUiMotion_ *m, LnvUiNode_ *n)
{
    LnvNode ch;
    if (n == NULL) return;
    n->layout.motion_flags &= (uint8_t)(0xFFu ^ LNV_UI_MOT_WAS_VISIBLE);
    if ((n->layout.motion_flags & LNV_UI_MOT_ACTIVE) != 0u) {
        uint32_t idx = mot_find_(m, n->self_handle.id);
        if (idx != UINT32_MAX) mot_clear_kind_(ui, m, idx, LNV_MOT_K_ENTER | LNV_MOT_K_MOVE);
    }
    for (ch = n->first_child; ch.id != 0u;) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        if ((cn->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) == 0u &&
            (cn->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) != 0u) {
            mot_clear_vis_rec_(ui, m, cn);
        }
        ch = cn->next_sibling;
    }
}

static LNV_UI_NOINLINE_ void mot_mark_vis_rec_(LnvUi *ui, LnvUiNode_ *n)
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
        if ((cn->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) == 0u) mot_mark_vis_rec_(ui, cn);
        ch = cn->next_sibling;
    }
}

/* ==== Enter & stagger ======================================================================== */

static LNV_UI_NOINLINE_ void mot_try_enter_node_(LnvUi *ui, LnvUiMotion_ *m, LnvUiNode_ *n,
                                                 int64_t now, bool reduced, bool *io_need_stagger)
{
    LnvUiMotEfx_ efx;
    uint32_t idx;
    size_t ex_idx;
    bool eligible = false, from_exit = false;
    float start_p = 0.0f;
    LnvUiMotionEntry_ *e;

    ex_idx = mot_find_exit_(m, n->self_handle.id);
    if (ex_idx != SIZE_MAX) {
        start_p = ((const LnvUiMotExit_ *)m->exits.data)[ex_idx].p;
        from_exit = true;
        mot_remove_exit_(ui, m, ex_idx, false);
    }

    if ((n->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) != 0u ||
        !mot_read_efx_(ui, n, LNV_PROP_ENTER_MOTION, LNV_MOT_ENTER_DEF_NS, reduced, &efx)) {
        return;
    }
    idx = mot_find_(m, n->self_handle.id);
    if (idx != UINT32_MAX) {
        e = &((LnvUiMotionEntry_ *)m->entries.data)[idx];
        if (e->update_gen == m->update_gen && (e->kinds & LNV_MOT_K_ENTER) != 0u) return;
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

    idx = mot_get_or_add_(ui, m, n->self_handle);
    if (idx == UINT32_MAX) return;
    e = &((LnvUiMotionEntry_ *)m->entries.data)[idx];
    e->viewport = lnv_ui_node_viewport_(ui, n->self_handle);
    e->update_gen = m->update_gen;
    e->kinds |= (uint8_t)LNV_MOT_K_ENTER;
    e->flags = efx.eff;
    e->anchored = (from_exit || ui->render2d == NULL) ? 1u : 0u;
    e->staggered = from_exit ? 1u : 0u;
    e->start_ns = now;
    e->delay_ns = 0;
    e->duration_ns = efx.dur;
    e->start_p = e->p = start_p;
    e->distance = efx.dist;
    e->scale = efx.sc;
    n->layout.motion_flags |= (uint8_t)LNV_UI_MOT_ACTIVE;
    if (!e->anchored) m->head.has_unanchored = true;
    if (!from_exit && n->parent.id != 0u) {
        const LnvUiNode_ *pn = lnv_ui_get_node_(ui, n->parent);
        if (pn != NULL && (pn->layout_cache.flags & LNV_UI_HOT_FLAG_MOTION) != 0u) *io_need_stagger = true;
    }
}

static LNV_UI_NOINLINE_ void mot_try_enter_rec_(LnvUi *ui, LnvUiMotion_ *m, LnvUiNode_ *n,
                                                int64_t now, bool reduced, bool *io_need_stagger)
{
    LnvNode ch;
    if (n == NULL || !n->layout.has_arranged || n->layout_cache.visibility != 0u ||
        (n->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u) {
        return;
    }
    mot_try_enter_node_(ui, m, n, now, reduced, io_need_stagger);
    for (ch = n->first_child; ch.id != 0u;) {
        LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
        if (cn == NULL) break;
        if ((cn->flags & LNV_UI_NODE_FLAG_VIEWPORT_ROOT) == 0u &&
            (cn->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) == 0u) {
            mot_try_enter_rec_(ui, m, cn, now, reduced, io_need_stagger);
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

/* ==== Move motion ============================================================================ */

static LNV_UI_NOINLINE_ void mot_start_move_(LnvUi *ui, LnvUiMotion_ *m, LnvUiNode_ *n,
                                             LnvRect start_local, const float vel0[4],
                                             bool from_reparent, int64_t now, bool reduced)
{
    LnvViewportId vp;
    uint32_t idx;
    const float *s = &start_local.x, *d = &n->layout.bounds.x;
    float cur_s[4], cur_v[4], resp_s, bounce;
    int64_t dur;
    bool move_on = false, retarget;
    LnvUiMotionEntry_ *e;
    int k;

    if (n->parent.id != 0u) {
        const LnvUiNode_ *pn = lnv_ui_get_node_(ui, n->parent);
        if (pn != NULL) {
            switch (pn->widget_id) {
            case LNV_WIDGET_LIST_VIEW:
            case LNV_WIDGET_TREE_VIEW:
            case LNV_WIDGET_TABLE_VIEW:
            case LNV_WIDGET_SCROLL_VIEW:
            case LNV_WIDGET_SCROLL_AREA:
                return;
            default:
                break;
            }
        }
    }

    vp = lnv_ui_node_viewport_(ui, n->self_handle);
    if ((n->layout_cache.flags & LNV_UI_HOT_FLAG_MOTION) != 0u) move_on = mot_bits_(ui, n, LNV_PROP_MOVE_MOTION) != 0u;
    idx = mot_find_(m, n->self_handle.id);

    if (!move_on || reduced || mot_vp_resized_(m, vp)) {
        if (idx != UINT32_MAX) mot_clear_kind_(ui, m, idx, LNV_MOT_K_MOVE);
        return;
    }

    retarget = idx != UINT32_MAX && (((LnvUiMotionEntry_ *)m->entries.data)[idx].kinds & LNV_MOT_K_MOVE) != 0u;
    if (retarget) {
        bool same = !from_reparent;
        e = &((LnvUiMotionEntry_ *)m->entries.data)[idx];
        for (k = 0; k < 4; ++k) {
            if (fabsf(e->sp[k].target - d[k]) >= 0.01f) same = false;
            cur_s[k] = from_reparent ? s[k] : e->sp[k].cur;
            cur_v[k] = from_reparent ? vel0[k] : e->sp[k].cur_vel;
        }
        if (same) return;
        s = cur_s;
        vel0 = cur_v;
    } else {
        for (k = 0; k < 4; ++k) {
            if (fabsf(d[k] - s[k]) >= 0.5f || fabsf(vel0[k]) >= 0.25f) break;
        }
        if (k == 4) return;
        idx = mot_get_or_add_(ui, m, n->self_handle);
        if (idx == UINT32_MAX) return;
        e = &((LnvUiMotionEntry_ *)m->entries.data)[idx];
    }

    dur = mot_dur_(ui, n, LNV_PROP_MOTION_DURATION);
    resp_s = dur > 0 ? (float)((double)dur * 1e-9) : LNV_MOT_MOVE_DEF_S;
    bounce = mot_flt_(ui, n, LNV_PROP_MOTION_BOUNCE, 0.0f);

    e->viewport = vp;
    e->kinds |= (uint8_t)LNV_MOT_K_MOVE;
    if (retarget || ui->render2d == NULL) e->anchored = 1u;
    else if (!e->anchored) m->head.has_unanchored = true;
    e->spring_start_ns = now;
    e->spring_resp_s = resp_s;
    e->spring_bounce = bounce;
    mot_set_spring4_(e, s, d, vel0);
    n->layout.motion_flags |= (uint8_t)LNV_UI_MOT_ACTIVE;
}

static LNV_UI_NOINLINE_ void mot_step_active_(LnvUi *ui, LnvUiMotion_ *m, int64_t now, bool reduced)
{
    size_t i = m->entries.count;
    while (i > 0u) {
        LnvUiMotionEntry_ *e = &((LnvUiMotionEntry_ *)m->entries.data)[--i];
        if (!e->anchored) continue;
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
        if ((e->kinds & LNV_MOT_K_MOVE) != 0u &&
            (reduced || mot_vp_resized_(m, e->viewport) || mot_eval_springs_(e, now, 4))) {
            e->kinds &= (uint8_t)(0xFFu ^ LNV_MOT_K_MOVE);
        }
        if (e->kinds == 0u) mot_remove_(ui, m, (uint32_t)i);
    }

    i = m->exits.count;
    while (i > 0u) {
        LnvUiMotExit_ *ex = &((LnvUiMotExit_ *)m->exits.data)[--i];
        if (!ex->anchored) continue;
        if (ex->duration_ns <= 0 || now >= ex->start_ns + ex->duration_ns) {
            mot_remove_exit_(ui, m, i, true);
        } else if (now > ex->start_ns) {
            LnvEasing ease = lnv_easing_preset(LNV_EASE_ACCELERATE);
            float u = (float)((double)(now - ex->start_ns) / (double)ex->duration_ns);
            ex->p = ex->start_p * (1.0f - lnv_ease_eval(&ease, u));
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
    while (m->exits.count > 0u) mot_remove_exit_(ui, m, m->exits.count - 1u, true);
    m->head.has_vp_exits = false;
    m->head.has_flies = false;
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
                (n->layout.motion_flags & LNV_UI_MOT_ACTIVE) != 0u)) {
        LnvUiMotRect_ mv;
        mv.node = n->self_handle;
        mv.rect = prev_bounds;
        if (lnv_vec_push(&m->moved, &mv) == LNV_OK) n->dirty |= (uint16_t)LNV_UI_DIRTY_MOT_MOVED;
    }
}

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
        if (n == NULL || mot_visible_now_(ui, n)) continue;
        if ((n->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) != 0u && n->layout_cache.visibility != 0u &&
            n->parent.id != 0u && mot_find_exit_(m, hr->node.id) == SIZE_MAX) {
            const LnvUiNode_ *pn = lnv_ui_get_node_(ui, n->parent);
            if (pn != NULL && mot_visible_now_(ui, pn)) {
                (void)mot_start_exit_(ui, m, n, n->parent, lnv_ui_node_viewport_(ui, hr->node), hr->rect,
                                      true, false, false, lnv_color8(0u, 0u, 0u, 0u));
            }
        }
        mot_clear_vis_rec_(ui, m, n);
    }
    m->hidden.count = 0u;

    for (i = 0u; i < m->reparented.count; ++i) {
        const LnvUiMotReparent_ *rep = &((const LnvUiMotReparent_ *)m->reparented.data)[i];
        LnvUiNode_ *n = lnv_ui_get_node_(ui, rep->node);
        if (n == NULL) continue;
        n->layout.motion_flags &= (uint8_t)(0xFFu ^ LNV_UI_MOT_REPARENTED);
        n->dirty &= (uint16_t)(0xFFFFu ^ LNV_UI_DIRTY_MOT_MOVED);
        if ((n->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) != 0u && mot_visible_now_(ui, n) &&
            lnv_ui_node_viewport_(ui, rep->node) == rep->old_vp) {
            LnvRect cw = lnv_node_window_bounds(ui, rep->node);
            LnvRect sl = lnv_rect(rep->old_win.x - (cw.x - n->layout.bounds.x),
                                  rep->old_win.y - (cw.y - n->layout.bounds.y),
                                  rep->old_win.w, rep->old_win.h);
            mot_start_move_(ui, m, n, sl, rep->vel, true, now, reduced);
        }
    }
    m->reparented.count = 0u;

    for (i = 0u; i < m->moved.count; ++i) {
        static const float k_zv[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        const LnvUiMotRect_ *mv = &((const LnvUiMotRect_ *)m->moved.data)[i];
        LnvUiNode_ *n = lnv_ui_get_node_(ui, mv->node);
        if (n == NULL || (n->dirty & LNV_UI_DIRTY_MOT_MOVED) == 0u) continue;
        n->dirty &= (uint16_t)(0xFFFFu ^ LNV_UI_DIRTY_MOT_MOVED);
        if ((n->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) != 0u && mot_visible_now_(ui, n)) {
            mot_start_move_(ui, m, n, mv->rect, k_zv, false, now, reduced);
        }
    }
    m->moved.count = 0u;

    if (m->arranged.count > 0u) {
        const LnvNode *arr = (const LnvNode *)m->arranged.data;
        bool need_stagger = false;
        for (i = 0u; i < m->arranged.count; ++i) {
            LnvUiNode_ *n = lnv_ui_get_node_(ui, arr[i]);
            if (n != NULL && (n->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) == 0u && mot_visible_now_(ui, n)) {
                mot_try_enter_rec_(ui, m, n, now, reduced, &need_stagger);
            }
        }
        if (need_stagger) mot_apply_stagger_(ui, m);
        for (i = 0u; i < m->arranged.count; ++i) {
            LnvUiNode_ *n = lnv_ui_get_node_(ui, arr[i]);
            if (n != NULL && mot_visible_now_(ui, n)) mot_mark_vis_rec_(ui, n);
        }
        m->arranged.count = 0u;
    }
}

static void lnv_uimotion_on_visibility_(LnvUi *ui, LnvUiNode_ *n, uint8_t old_vis, uint8_t new_vis)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    if (m == NULL) return;
    if (old_vis != 0u && new_vis == 0u) (void)lnv_vec_push(&m->arranged, &n->self_handle);
    else if (old_vis == 0u && new_vis != 0u) mot_push_hidden_(m, n->self_handle, n->layout.bounds);
}

static bool lnv_uimotion_on_node_destroy_(LnvUi *ui, LnvNode node, LnvNode old_parent, LnvViewportId vp,
                                          LnvRect local_bounds, LnvRect win_bounds, bool was_visible)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    LnvUiNode_ *n;
    size_t ex_idx;
    (void)win_bounds;
    if (m == NULL || ui->ui_destroying) return false;
    n = mot_raw_node_(ui, node);
    if (n == NULL) return false;

    ex_idx = mot_find_exit_(m, node.id);
    if (ex_idx != SIZE_MAX) {
        LnvUiMotExit_ *ex = &((LnvUiMotExit_ *)m->exits.data)[ex_idx];
        if (!ex->is_popup && ex->parent.id != 0u && !mot_parent_live_(ui, ex->parent)) {
            mot_remove_exit_(ui, m, ex_idx, false);
            return false;
        }
        ex->is_live = 0u;
        n->layout.motion_flags |= (uint8_t)LNV_UI_MOT_EXITING;
        return true;
    }

    if (!was_visible || old_parent.id == 0u || !mot_parent_live_(ui, old_parent)) return false;
    if (!mot_start_exit_(ui, m, n, old_parent, vp, local_bounds,
                         false, false, false, lnv_color8(0u, 0u, 0u, 0u))) {
        return false;
    }
    n->layout.motion_flags |= (uint8_t)LNV_UI_MOT_EXITING;
    return true;
}

static void lnv_uimotion_on_node_reclaim_(LnvUi *ui, LnvUiNode_ *n)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    if (m == NULL) return;
    if ((n->layout.motion_flags & LNV_UI_MOT_ACTIVE) != 0u) {
        uint32_t idx = mot_find_(m, n->self_handle.id);
        if (idx != UINT32_MAX) mot_remove_(ui, m, idx);
    }
    if ((n->layout.motion_flags & LNV_UI_MOT_HAS_EXITS) != 0u) {
        size_t i = m->exits.count;
        while (i > 0u) {
            if (((const LnvUiMotExit_ *)m->exits.data)[--i].parent.id == n->self_handle.id) {
                mot_remove_exit_(ui, m, i, true);
            }
        }
        n->layout.motion_flags &= (uint8_t)(0xFFu ^ LNV_UI_MOT_HAS_EXITS);
    }
    if ((n->layout.motion_flags & LNV_UI_MOT_EXITING) == 0u && m->exits.count > 0u) {
        size_t ex_idx = mot_find_exit_(m, n->self_handle.id);
        if (ex_idx != SIZE_MAX) mot_remove_exit_(ui, m, ex_idx, false);
    }
}

static void lnv_uimotion_on_node_detach_(LnvUi *ui, LnvUiNode_ *n, LnvNode old_parent, LnvViewportId old_vp,
                                         LnvRect win_bounds)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    (void)old_parent;
    if (m == NULL) return;
    mot_push_hidden_(m, n->self_handle, n->layout.bounds);
    if ((n->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) != 0u &&
        (n->layout.motion_flags & LNV_UI_MOT_REPARENTED) == 0u &&
        ((n->layout_cache.flags & LNV_UI_HOT_FLAG_MOTION) != 0u ||
         (n->layout.motion_flags & LNV_UI_MOT_ACTIVE) != 0u)) {
        LnvUiMotReparent_ rep;
        uint32_t idx = mot_find_(m, n->self_handle.id);
        memset(&rep, 0, sizeof(rep));
        rep.node = n->self_handle;
        rep.old_vp = old_vp;
        rep.old_win = win_bounds;
        if (idx != UINT32_MAX) {
            const LnvUiMotionEntry_ *e = &((const LnvUiMotionEntry_ *)m->entries.data)[idx];
            if ((e->kinds & LNV_MOT_K_MOVE) != 0u) {
                float ox = win_bounds.x - n->layout.bounds.x;
                float oy = win_bounds.y - n->layout.bounds.y;
                int k;
                rep.old_win = lnv_rect(ox + e->sp[0].cur, oy + e->sp[1].cur, e->sp[2].cur, e->sp[3].cur);
                for (k = 0; k < 4; ++k) rep.vel[k] = e->sp[k].cur_vel;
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

static void lnv_uimotion_on_popup_close_(LnvUi *ui, const LnvUiPopupEntry_ *pe, LnvUiNode_ *cn)
{
    LnvUiMotion_ *m = (LnvUiMotion_ *)ui->motion;
    if (m == NULL || pe == NULL || cn == NULL) return;
    mot_push_hidden_(m, pe->content, cn->layout.bounds);
    if ((cn->layout.motion_flags & LNV_UI_MOT_WAS_VISIBLE) != 0u && mot_find_exit_(m, pe->content.id) == SIZE_MAX) {
        LnvColor8 scrim = lnv_color8(0u, 0u, 0u, 89u);
        bool has_scrim = (pe->flags & LNV_POPUP_SCRIM) != 0u;
        if (has_scrim) {
            const LnvTheme *th = lnv_uistyle_effective_theme_ext_(ui, cn);
            LnvValue tv;
            if (th != NULL && lnv_theme_token(th, "color.scrim", &tv) == LNV_OK && tv.type == LNV_VALUE_COLOR) {
                scrim = tv.u.color;
            }
        }
        (void)mot_start_exit_(ui, m, cn, (LnvNode){0u}, pe->viewport, lnv_node_window_bounds(ui, pe->content),
                              true, true, has_scrim, scrim);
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
    for (i = m->exits.count; i > 0u;) {
        if (((const LnvUiMotExit_ *)m->exits.data)[--i].viewport == vp) mot_remove_exit_(ui, m, i, true);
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
    idx = mot_find_(m, n->self_handle.id);
    if (idx == UINT32_MAX) return true;
    e = &((const LnvUiMotionEntry_ *)m->entries.data)[idx];

    if ((e->kinds & LNV_MOT_K_MOVE) != 0u) {
        io_box->x = e->sp[0].cur;
        io_box->y = e->sp[1].cur;
        io_box->w = fmaxf(0.0f, e->sp[2].cur);
        io_box->h = fmaxf(0.0f, e->sp[3].cur);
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
    (void)ui; (void)viewport; (void)canvas;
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
        if (!ents[i].anchored) {
            if (ents[i].viewport == viewport) {
                ents[i].anchored = 1u; ents[i].start_ns = now; ents[i].spring_start_ns = now;
            } else any_left = true;
        }
    }
    for (i = 0u; i < m->exits.count; ++i) {
        if (!exs[i].anchored) {
            if (exs[i].viewport == viewport) { exs[i].anchored = 1u; exs[i].start_ns = now; }
            else any_left = true;
        }
    }
    m->head.has_unanchored = any_left;
}

static const LnvUiMotionHooks_ lnv_uimotion_hooks_ = {
    lnv_uimotion_destroy_, lnv_uimotion_finish_, lnv_uimotion_needs_frame_,
    lnv_uimotion_begin_update_, lnv_uimotion_on_arrange_, lnv_uimotion_end_layout_,
    lnv_uimotion_on_visibility_, lnv_uimotion_on_node_destroy_, lnv_uimotion_on_node_reclaim_,
    lnv_uimotion_on_node_detach_, lnv_uimotion_on_popup_open_, lnv_uimotion_on_popup_close_,
    lnv_uimotion_on_viewport_destroy_, lnv_uimotion_draw_node_,
    lnv_uimotion_draw_exiting_children_, lnv_uimotion_draw_viewport_exits_,
    lnv_uimotion_draw_viewport_flies_, lnv_uimotion_on_viewport_drawn_,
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

    mot_mark_vis_rec_(ui, lnv_ui_get_node_(ui, ui->root));
    for (vi = 0u; vi < LNV_UI_MAX_VIEWPORTS; ++vi) {
        if (ui->viewports[vi].active) mot_mark_vis_rec_(ui, lnv_ui_get_node_(ui, ui->viewports[vi].root));
    }
    for (i = 0u; i < ui->popups.count; ++i) {
        mot_mark_vis_rec_(ui, lnv_ui_get_node_(ui, LNV_VEC_AT(&ui->popups, LnvUiPopupEntry_, i)->content));
    }
    return LNV_OK;
}
