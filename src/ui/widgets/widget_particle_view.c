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

typedef struct LnvUiParticleViewState_ {
    LnvUi *ui;
    LnvNode node;
    LnvUiLate_ late;
    LnvParticles *particles;  /* NULL: none */
    bool owned;               /* true: destroy on replace or fini */
    int64_t since_ns;         /* last frame time_ns seen; 0: nobody has seen it yet */
    bool active;              /* was running (not at_rest); fires onFinish once on transition */
    bool reduced_finish;      /* burst while reduced motion is on: fire onFinish on next update */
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

static bool lnv_wpv_runs_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiParticleViewState_ *st)
{
    if (st->particles == NULL || lnv_wpv_reduced_(ui)) return false;
    if (!lnv_wpv_prop_(ui, n, LNV_PROP_PLAYING).u.b) return false;
    return !lnv_particles_at_rest(st->particles);
}

static LnvUiParticleViewState_ *lnv_wpv_state_(const LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    return n != NULL ? (LnvUiParticleViewState_ *)lnv_ui_builtin_state_(ui, n, LNV_WIDGET_PARTICLE_VIEW) : NULL;
}

static void lnv_wpv_wait_(LnvUi *ui, const LnvUiNode_ *n, LnvUiParticleViewState_ *st)
{
    int64_t now;
    if (!ui->has_frame || !lnv_wpv_runs_(ui, n, st)) return;
    now = ui->frame.time_ns;
    st->active = true;
    if (st->since_ns == 0 || now - st->since_ns > LNV_WPV_MAX_STEP_NS || now < st->since_ns) {
        st->since_ns = now;
    }
    lnv_ui_late_(ui, &st->late);
}

static void lnv_wpv_late_(void *user)
{
    LnvUiParticleViewState_ *st = (LnvUiParticleViewState_ *)user;
    LnvUi *ui = st->ui;
    const LnvNode node = st->node;
    LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    int64_t now, dt_ns;
    float speed;
    bool fire_finish = false;

    if (n == NULL) return;
    if (st->reduced_finish) {
        st->reduced_finish = false;
        (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_FINISH, LNV_ROUTING_DIRECT, NULL);
        return;
    }
    if (!lnv_wpv_runs_(ui, n, st)) {
        st->since_ns = 0;
        return;
    }
    if (n->layout_cache.visibility != 0u || (n->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u) {
        st->since_ns = 0;
        return;
    }

    now = ui->frame.time_ns;
    if (st->since_ns == 0) {
        st->since_ns = now;
        dt_ns = 0;
    } else {
        dt_ns = now - st->since_ns;
        st->since_ns = now;
    }
    if (dt_ns < 0) dt_ns = 0;
    if (dt_ns > LNV_WPV_MAX_STEP_NS) dt_ns = LNV_WPV_MAX_STEP_NS;

    speed = lnv_wpv_prop_(ui, n, LNV_PROP_PLAYBACK_SPEED).u.f;
    if (!(speed >= 0.1f)) speed = 0.1f;
    if (speed > 10.0f) speed = 10.0f;

    if (dt_ns > 0) {
        int64_t scaled = (int64_t)((double)dt_ns * (double)speed);
        st->active = true;
        lnv_particles_advance(st->particles, scaled);
    }
    lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_RENDER);

    if (lnv_particles_at_rest(st->particles)) {
        if (st->active) {
            st->active = false;
            fire_finish = true;
        }
        st->since_ns = 0;
    } else if (ui->render2d == NULL) {
        lnv_ui_late_(ui, &st->late);
    }

    /* Dispatch last: handler may destroy this node, swap particles, or burst again. */
    if (fire_finish) {
        (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_FINISH, LNV_ROUTING_DIRECT, NULL);
    }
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
        if (lnv_particles_has_homes_(st->particles)) {
            lnv_particles_snap_homes_(st->particles);
            lnv_particles_draw(st->particles, canvas, lnv_vec2(bounds.x, bounds.y));
        }
        return;
    }

    lnv_particles_draw(st->particles, canvas, lnv_vec2(bounds.x, bounds.y));
    lnv_wpv_wait_(ui, n, st);
}

static void lnv_wpv_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LnvUi *ui = self->ui;
    LnvUiParticleViewState_ *st = (LnvUiParticleViewState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    if (n == NULL || (prop != LNV_PROP_PLAYING && prop != LNV_PROP_PLAYBACK_SPEED && prop != LNV_PROP_VISIBILITY)) return;
    if (prop == LNV_PROP_PLAYING && !lnv_wpv_prop_(ui, n, LNV_PROP_PLAYING).u.b) {
        lnv_ui_late_forget_(ui, &st->late);
        st->since_ns = 0;
        return;
    }
    if (prop == LNV_PROP_VISIBILITY &&
        (n->layout_cache.visibility != 0u || (n->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u)) {
        lnv_ui_late_forget_(ui, &st->late);
        st->since_ns = 0;
        return;
    }
    if (ui->render2d == NULL && lnv_wpv_runs_(ui, n, st)) lnv_ui_late_(ui, &st->late);
}

static const LnvWidgetCallbacks lnv_cb_particle_view_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks),
    lnv_wpv_init_, lnv_wpv_fini_, NULL, NULL, lnv_wpv_draw_,
    NULL, NULL, lnv_wpv_prop_changed_, NULL,
    NULL, NULL, NULL, NULL, NULL,
    NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
};

/* ---- Public API ----------------------------------------------------------------------------- */

LnvResult lnv_ui_register_widget_particle_view(LnvUi *ui)
{
    LnvResult r;
    if (ui == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_particle_view_, &lnv_cb_particle_view_,
                                          sizeof(LnvUiParticleViewState_), LNV_ALIGNOF(LnvUiParticleViewState_));
    if (r == LNV_OK) lnv_uireg_set_hooks_(ui, LNV_WIDGET_PARTICLE_VIEW, &lnv_hooks_leave_);
    return r;
}

LnvResult lnv_particle_view_set(LnvUi *ui, LnvNode node, LnvParticles *p, bool take)
{
    static const char fn[] = "lnv_particle_view_set";
    LnvUiParticleViewState_ *st;
    LnvUiNode_ *n;
    LnvParticles *old;
    bool old_owned;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, fn);
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    st = lnv_wpv_state_(ui, node);
    if (st == NULL) return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: the node is not a ParticleView", fn);

    if (p == st->particles) {
        st->owned = (p != NULL && take);
        st->since_ns = 0;
        lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_RENDER);
        return LNV_OK;
    }

    old = st->particles;
    old_owned = st->owned;
    lnv_ui_late_forget_(ui, &st->late);
    st->particles = p;
    st->owned = (p != NULL && take);
    st->since_ns = 0;
    st->reduced_finish = false;
    st->active = (p != NULL && !lnv_particles_at_rest(p));
    lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_RENDER);
    if (old_owned && old != NULL) lnv_particles_destroy(old);

    if (ui->render2d == NULL && lnv_wpv_runs_(ui, n, st)) lnv_ui_late_(ui, &st->late);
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

    if (lnv_wpv_reduced_(ui)) {
        if (!lnv_particles_has_homes_(st->particles)) {
            st->reduced_finish = true;
            lnv_ui_late_(ui, &st->late);
            lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_RENDER);
        }
        return LNV_OK;
    }

    (void)lnv_particles_burst(st->particles, at, count);
    if (!lnv_particles_at_rest(st->particles)) st->active = true;
    lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_RENDER);
    if (ui->render2d == NULL && lnv_wpv_runs_(ui, n, st)) lnv_ui_late_(ui, &st->late);
    return LNV_OK;
}
