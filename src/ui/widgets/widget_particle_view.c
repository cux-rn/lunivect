/*
 * Lunivect UI - ParticleView: drives and draws a Render2D LnvParticles pool (T6-FX-08, RFC-0051 §3).
 * SPDX-License-Identifier: MIT
 *
 * Mirrors AnimatedImage: time starts when first drawn, drawing requests the next step via lnv_ui_late_,
 * and nothing advances while hidden, scrolled out of clip, or when the pool is at rest.
 */
#include "widget_common.h"
#include "../ui_late.h"

#include <math.h>
#include <string.h>

#define LNV_WPV_MAX_STEP_NS (100LL * LNV_NS_PER_MS)

#define LNV_WPV_UNSEEN INT64_MIN

typedef struct LnvUiParticleViewState_ {
    LnvUi *ui;
    LnvNode node;
    LnvUiLate_ late;
    LnvParticles *particles;  /* NULL: none */
    bool owned;               /* it is destroyed when it is replaced, or with the view */
    bool moving;              /* there was something that was not at rest; LNV_UI_EVENT_FINISH tells when that is over */
    int64_t since_ns;         /* up to when they have moved; LNV_WPV_UNSEEN: the time begins when they are drawn again */
} LnvUiParticleViewState_;

/* ---- Properties & helpers ------------------------------------------------------------------- */

static LnvValue lnv_wpv_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId id)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, id);
    LnvValue v;
    memset(&v, 0, sizeof(v));
    if (pe != NULL) (void)lnv_uiprop_eval_(ui, n, pe, &v);
    return v;
}

static bool lnv_wpv_reduced_(const LnvUi *ui)
{
    return ui->anim_driver != NULL && lnv_anim_driver_reduced_motion(ui->anim_driver);
}

static bool lnv_wpv_plays_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiParticleViewState_ *st)
{
    return st->particles != NULL && lnv_wpv_prop_(ui, n, LNV_PROP_PLAYING).u.b;
}

static LnvUiParticleViewState_ *lnv_wpv_state_(const LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    return n != NULL ? (LnvUiParticleViewState_ *)lnv_ui_builtin_state_(ui, n, LNV_WIDGET_PARTICLE_VIEW) : NULL;
}

/* Another turn in the next update if something moves, or if it has to be told that nothing does any more. */
static void lnv_wpv_wait_(LnvUi *ui, const LnvUiNode_ *n, LnvUiParticleViewState_ *st)
{
    if (!lnv_wpv_plays_(ui, n, st)) return;
    if (!lnv_wpv_reduced_(ui) && !lnv_particles_at_rest(st->particles)) st->moving = true;
    if (st->moving) lnv_ui_late_(ui, &st->late);
}

static void lnv_wpv_late_(void *user)
{
    LnvUiParticleViewState_ *st = (LnvUiParticleViewState_ *)user;
    LnvUi *ui = st->ui;
    const LnvNode node = st->node;
    LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const int64_t now = ui->frame.time_ns;
    const bool reduced = lnv_wpv_reduced_(ui);
    bool over;

    if (n == NULL || !lnv_wpv_plays_(ui, n, st)) return;
    if (reduced) {
        (void)lnv_particles_settle_(st->particles);
        over = lnv_particles_has_homes_(st->particles) || lnv_particles_at_rest(st->particles);   /* snow does not end */
    } else {
        int64_t dt;
        if (n->layout_cache.visibility != 0u || (n->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u) {
            st->since_ns = LNV_WPV_UNSEEN;
            return;
        }
        dt = st->since_ns == LNV_WPV_UNSEEN || now < st->since_ns ? 0 : now - st->since_ns;
        if (dt > LNV_WPV_MAX_STEP_NS) dt = LNV_WPV_MAX_STEP_NS;
        st->since_ns = now;
        lnv_particles_advance(st->particles, (int64_t)((double)dt * lnv_clampf(lnv_wpv_prop_(ui, n, LNV_PROP_PLAYBACK_SPEED).u.f, 0.1f, 10.0f)));
        over = lnv_particles_at_rest(st->particles);
    }
    lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_RENDER);
    if (!over) {
        if (ui->render2d == NULL && !reduced) lnv_ui_late_(ui, &st->late);   /* otherwise when it is drawn */
        return;
    }
    st->since_ns = LNV_WPV_UNSEEN;
    if (!st->moving) return;
    st->moving = false;
    /* The last thing: the application may destroy the view, give it other particles, or burst again. */
    (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_FINISH, LNV_ROUTING_DIRECT, NULL);
}

/* ---- Widget callbacks ----------------------------------------------------------------------- */

static LnvResult lnv_wpv_init_(const LnvWidgetSelf *self)
{
    LnvUiParticleViewState_ *st = (LnvUiParticleViewState_ *)self->state;
    st->ui = self->ui;
    st->node = self->node;
    st->late.run = lnv_wpv_late_;
    st->late.user = st;
    st->late.after_bindings = true;
    st->since_ns = LNV_WPV_UNSEEN;
    return LNV_OK;
}

static void lnv_wpv_fini_(const LnvWidgetSelf *self)
{
    LnvUiParticleViewState_ *st = (LnvUiParticleViewState_ *)self->state;
    LnvParticles *old = st->particles;
    bool owned = st->owned;
    lnv_ui_late_forget_(self->ui, &st->late);
    st->particles = NULL;
    st->owned = false;
    if (owned && old != NULL) lnv_particles_destroy(old);
}

/* It fades out with its particles if they are its own. Those of the application, or its picture, can be gone as soon as the node is. */
static bool lnv_wpv_leave_(const LnvWidgetSelf *self)
{
    const LnvUiParticleViewState_ *st = (const LnvUiParticleViewState_ *)self->state;
    return st->owned && st->particles != NULL && lnv_particles_style(st->particles)->look != LNV_PARTICLE_IMAGE;
}

static const LnvUiClassHooks_ lnv_hooks_particle_view_ = LNV_UI_LEAVE_HOOKS_(lnv_wpv_leave_);

static void lnv_wpv_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvUi *ui = self->ui;
    LnvUiParticleViewState_ *st = (LnvUiParticleViewState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvRect vis;

    if (n == NULL || st->particles == NULL) return;
    vis = lnv_rect(bounds.x, bounds.y, bounds.w > 0.0f ? bounds.w : 1.0f, bounds.h > 0.0f ? bounds.h : 1.0f);
    if (!lnv_r2d_canvas_shows_(canvas, vis)) return;
    if (lnv_wpv_reduced_(ui)) {
        const bool homes = lnv_particles_has_homes_(st->particles);
        if (lnv_particles_settle_(st->particles)) st->moving = true;
        else if (!homes && !lnv_particles_at_rest(st->particles)) st->moving = false;   /* snow: that does not end */
        if (homes) lnv_particles_draw(st->particles, canvas, lnv_vec2(bounds.x, bounds.y));
    } else {
        const int64_t now = ui->frame.time_ns;
        if (st->since_ns == LNV_WPV_UNSEEN || now < st->since_ns || now - st->since_ns > LNV_WPV_MAX_STEP_NS) st->since_ns = now;
        lnv_particles_draw(st->particles, canvas, lnv_vec2(bounds.x, bounds.y));
    }
    lnv_wpv_wait_(ui, n, st);
}

static void lnv_wpv_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LnvUi *ui = self->ui;
    LnvUiParticleViewState_ *st = (LnvUiParticleViewState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    if (n == NULL || (prop != LNV_PROP_PLAYING && prop != LNV_PROP_VISIBILITY)) return;
    if (prop == LNV_PROP_PLAYING && !lnv_wpv_plays_(ui, n, st)) {
        lnv_ui_late_forget_(ui, &st->late);
        st->since_ns = LNV_WPV_UNSEEN;
    }
    if (ui->render2d == NULL) lnv_wpv_wait_(ui, n, st);   /* otherwise it is drawn again */
}

static const LnvWidgetCallbacks lnv_cb_particle_view_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks),
    lnv_wpv_init_, lnv_wpv_fini_, NULL, NULL, lnv_wpv_draw_,
    NULL, NULL, lnv_wpv_prop_changed_, NULL,
    NULL, NULL, NULL, NULL, NULL,
    NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
    NULL,
};

/* ---- Public API ----------------------------------------------------------------------------- */

LnvResult lnv_ui_register_widget_particle_view(LnvUi *ui)
{
    LnvResult r;
    if (ui == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_particle_view_, &lnv_cb_particle_view_,
                                          sizeof(LnvUiParticleViewState_), LNV_ALIGNOF(LnvUiParticleViewState_));
    if (r == LNV_OK) lnv_uireg_set_hooks_(ui, LNV_WIDGET_PARTICLE_VIEW, &lnv_hooks_particle_view_);
    return r;
}

LnvResult lnv_particle_view_set(LnvUi *ui, LnvNode node, LnvParticles *p, bool take)
{
    static const char fn[] = "lnv_particle_view_set";
    LnvUiParticleViewState_ *st;
    LnvUiNode_ *n;
    LnvParticles *old;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, fn);
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    st = lnv_wpv_state_(ui, node);
    if (st == NULL) return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: the node is not a ParticleView", fn);

    lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_RENDER);
    old = st->owned && st->particles != p ? st->particles : NULL;
    st->owned = take && p != NULL;
    if (st->particles != p) {
        lnv_ui_late_forget_(ui, &st->late);
        st->particles = p;
        st->since_ns = LNV_WPV_UNSEEN;
        st->moving = false;
    }
    lnv_particles_destroy(old);
    if (ui->render2d == NULL) lnv_wpv_wait_(ui, n, st);
    return LNV_OK;
}

LnvParticles *lnv_particle_view_particles(const LnvUi *ui, LnvNode node)
{
    const LnvUiParticleViewState_ *st;
    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK) return NULL;
    st = lnv_wpv_state_(ui, node);
    return st != NULL ? st->particles : NULL;
}

LnvResult lnv_particle_view_burst(LnvUi *ui, LnvNode node, LnvVec2 at, uint32_t count)
{
    static const char fn[] = "lnv_particle_view_burst";
    LnvUiParticleViewState_ *st;
    LnvUiNode_ *n;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, fn);
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    st = lnv_wpv_state_(ui, node);
    if (st == NULL) return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: the node is not a ParticleView", fn);
    if (!isfinite(at.x) || !isfinite(at.y)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: non-finite burst position", fn);
    }
    if (st->particles == NULL) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "%s: no LnvParticles attached", fn);
    }

    if (!lnv_wpv_reduced_(ui)) {
        if (lnv_particles_burst(st->particles, at, count) > 0u) st->moving = true;
    } else if (count > 0u && !lnv_particles_has_homes_(st->particles)) {
        st->moving = true;   /* it is over at once */
        lnv_ui_late_(ui, &st->late);
    }
    lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_RENDER);
    if (ui->render2d == NULL) lnv_wpv_wait_(ui, n, st);
    return LNV_OK;
}
