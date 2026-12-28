/*
 * Lunivect UI - AnimatedImage widget: frame-sequenced RGBA8 playback with dedicated texture,
 * dirty-rect updates, reduced-motion handling, and device-lost recovery (T6-FX-11, RFC-0049 §4).
 * SPDX-License-Identifier: MIT
 */
#include "widget_common.h"
#include "../ui_late.h"

#include <math.h>
#include <string.h>

#define LNV_WAI_MIN_SPEED_ 0.1f
#define LNV_WAI_MAX_SPEED_ 10.0f
#define LNV_WAI_MAX_STEPS_PER_UPDATE_ 4u
#define LNV_WAI_DEFAULT_DUR_NS_ (100LL * LNV_NS_PER_MS)
#define LNV_WAI_MAX_DUR_NS_ (600LL * 1000LL * LNV_NS_PER_MS)

typedef struct LnvUiAnimatedImageState_ {
    LnvUi *ui;
    LnvNode node;
    LnvUiLate_ late;
    LnvUiFrames frames;
    bool has_frames;
    uint32_t source_gen;     /* bumped on every source change so re-entrant callbacks detect swaps */
    uint8_t *cpu_rgba;       /* retained straight RGBA8 last frame for dirty upload & device-lost recovery */
    size_t cpu_bytes;
    LnvRender2D *img_of;
    LnvRender2DImage img;
    uint64_t img_gen;        /* GPU device generation when `img` was last synchronized */
    bool gpu_dirty;          /* full cpu_rgba needs upload (device lost or newly attached) */
    int64_t cur_duration_ns;
    int64_t next_due_ns;
    bool clock_inited;
    uint32_t loops_done;
    bool finished;
    bool prev_playing;       /* tracks playing false -> true transition for reduced-motion override */
    bool user_forced_play;
    bool drawn;              /* drawn since last advance */
    bool held;               /* paused by visibility, scroll-out, undrawn window, or playing=false */
} LnvUiAnimatedImageState_;

static LnvUiAnimatedImageState_ *lnv_wai_state_(const LnvUi *ui, const LnvUiNode_ *n)
{
    if (ui == NULL || n == NULL) return NULL;
    return (LnvUiAnimatedImageState_ *)lnv_ui_builtin_state_(ui, n, LNV_WIDGET_ANIMATED_IMAGE);
}

static uint64_t lnv_wai_gpu_gen_(const LnvUi *ui)
{
    LnvGpuDevice *dev = ui->render2d != NULL ? lnv_r2d_device_(ui->render2d) : NULL;
    return dev != NULL ? lnv_gpu_device_generation(dev) : 0u;
}

static bool lnv_wai_gpu_lost_(const LnvUi *ui)
{
    LnvGpuDevice *dev = ui->render2d != NULL ? lnv_r2d_device_(ui->render2d) : NULL;
    return dev != NULL && lnv_gpu_device_is_lost(dev);
}

static bool lnv_wai_playing_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_PLAYING);
    LnvValue v;
    memset(&v, 0, sizeof(v));
    if (pe != NULL) {
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_BOOL) return v.u.b;
    }
    return true;
}

static float lnv_wai_speed_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_PLAYBACK_SPEED);
    LnvValue v;
    float s = 1.0f;
    memset(&v, 0, sizeof(v));
    if (pe != NULL) {
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_FLOAT && isfinite(v.u.f)) s = v.u.f;
    }
    if (s < LNV_WAI_MIN_SPEED_) s = LNV_WAI_MIN_SPEED_;
    if (s > LNV_WAI_MAX_SPEED_) s = LNV_WAI_MAX_SPEED_;
    return s;
}

static int64_t lnv_wai_norm_dur_(int64_t ns)
{
    if (ns <= 0) return LNV_WAI_DEFAULT_DUR_NS_;
    if (ns > LNV_WAI_MAX_DUR_NS_) return LNV_WAI_MAX_DUR_NS_;
    return ns;
}

static int64_t lnv_wai_eff_dur_(int64_t base_ns, float speed)
{
    double scaled = (double)lnv_wai_norm_dur_(base_ns) / (double)speed;
    if (scaled < 1.0) return 1;
    if (scaled > (double)LNV_WAI_MAX_DUR_NS_) return LNV_WAI_MAX_DUR_NS_;
    return (int64_t)(scaled + 0.5);
}

static bool lnv_wai_reduced_motion_(const LnvUi *ui)
{
    return ui->anim_driver != NULL && lnv_anim_driver_reduced_motion(ui->anim_driver);
}

/* True if the node or any ancestor is hidden/collapsed or clips the node completely out of view. */
static bool lnv_wai_is_hidden_or_clipped_(const LnvUi *ui, const LnvUiNode_ *n)
{
    LnvRect r;
    const LnvUiNode_ *cur;
    if (n->layout_cache.visibility != 0u || (n->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u) return true;
    if (!n->layout.has_arranged) return false;
    r = n->layout.bounds;
    if (r.w <= 0.0f || r.h <= 0.0f) return true;
    for (cur = n; cur != NULL; ) {
        const LnvUiNode_ *anc = lnv_ui_get_node_(ui, cur->parent);
        const LnvUiClassEntry_ *cls;
        const LnvUiClassHooks_ *hooks;
        LnvRect clip;
        if (anc == NULL) break;
        if (anc->layout_cache.visibility != 0u || (anc->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u) return true;
        cls = (anc->class_slot < ui->classes.count) ? *LNV_VEC_AT(&ui->classes, LnvUiClassEntry_ *, anc->class_slot) : NULL;
        hooks = cls != NULL ? cls->hooks : NULL;
        if (hooks != NULL && hooks->child_area != NULL && hooks->child_area(ui, anc, &clip)) {
            if (r.x + r.w <= clip.x || r.x >= clip.x + clip.w || r.y + r.h <= clip.y || r.y >= clip.y + clip.h) return true;
        } else if ((anc->layout_cache.flags & LNV_UI_HOT_FLAG_CLIP) != 0u || (hooks != NULL && hooks->clips_children)) {
            clip = lnv_rect(0.0f, 0.0f, anc->layout.bounds.w, anc->layout.bounds.h);
            if (r.x + r.w <= clip.x || r.x >= clip.x + clip.w || r.y + r.h <= clip.y || r.y >= clip.y + clip.h) return true;
        }
        r.x += anc->layout.bounds.x;
        r.y += anc->layout.bounds.y;
        cur = anc;
    }
    return false;
}

static void lnv_wai_clamp_dirty_(const LnvUiFrame *fr, uint32_t w, uint32_t h, bool force_full,
                                 uint32_t *ox, uint32_t *oy, uint32_t *ow, uint32_t *oh)
{
    uint32_t x, y, rw, rh;
    if (force_full) {
        *ox = 0u; *oy = 0u; *ow = w; *oh = h;
        return;
    }
    x = fr->dirty_x < w ? fr->dirty_x : w;
    y = fr->dirty_y < h ? fr->dirty_y : h;
    rw = fr->dirty_width <= w - x ? fr->dirty_width : (w - x);
    rh = fr->dirty_height <= h - y ? fr->dirty_height : (h - y);
    *ox = x; *oy = y; *ow = rw; *oh = rh;
}

static void lnv_wai_copy_rect_(uint8_t *dst_full, uint32_t full_w, const LnvUiFrame *fr,
                               uint32_t x, uint32_t y, uint32_t rw, uint32_t rh)
{
    uint32_t pitch = fr->row_pitch != 0u ? fr->row_pitch : (full_w * 4u);
    const uint8_t *src = (const uint8_t *)fr->pixels;
    uint32_t row;
    if (src == NULL || rw == 0u || rh == 0u) return;
    for (row = 0u; row < rh; ++row) {
        uint8_t *dp = dst_full + ((size_t)(y + row) * (size_t)full_w + (size_t)x) * 4u;
        const uint8_t *sp = src + (size_t)(y + row) * (size_t)pitch + (size_t)x * 4u;
        memcpy(dp, sp, (size_t)rw * 4u);
    }
}

static void lnv_wai_rect_union_(uint32_t *ax, uint32_t *ay, uint32_t *aw, uint32_t *ah,
                                uint32_t bx, uint32_t by, uint32_t bw, uint32_t bh)
{
    if (bw == 0u || bh == 0u) return;
    if (*aw == 0u || *ah == 0u) {
        *ax = bx; *ay = by; *aw = bw; *ah = bh;
        return;
    }
    {
        uint32_t x0 = *ax < bx ? *ax : bx;
        uint32_t y0 = *ay < by ? *ay : by;
        uint32_t x1 = (*ax + *aw) > (bx + bw) ? (*ax + *aw) : (bx + bw);
        uint32_t y1 = (*ay + *ah) > (by + bh) ? (*ay + *ah) : (by + bh);
        *ax = x0; *ay = y0; *aw = x1 - x0; *ah = y1 - y0;
    }
}

static void lnv_wai_destroy_gpu_img_(LnvUiAnimatedImageState_ *st)
{
    if (st->img.id != 0u && st->img_of != NULL) {
        lnv_render2d_image_destroy(st->img_of, st->img);
    }
    st->img.id = 0u;
    st->img_of = NULL;
    st->img_gen = 0u;
}

/* Create or restore the dedicated Render2D texture from `st->cpu_rgba`, or upload a dirty sub-rect.
 * Returns true if a Render2D create/update upload was staged (which flushes on next render2d_begin). */
static bool lnv_wai_upload_gpu_(LnvUi *ui, LnvUiAnimatedImageState_ *st,
                                uint32_t dx, uint32_t dy, uint32_t dw, uint32_t dh)
{
    uint64_t gen;
    if (ui->render2d == NULL || st->cpu_rgba == NULL || !st->has_frames) return false;
    if (lnv_wai_gpu_lost_(ui)) {
        st->gpu_dirty = true;
        return false;
    }
    gen = lnv_wai_gpu_gen_(ui);

    if (st->img.id == 0u || st->img_of != ui->render2d) {
        LnvRender2DImageDesc d = lnv_render2d_image_desc_default();
        lnv_wai_destroy_gpu_img_(st);
        d.width = st->frames.width;
        d.height = st->frames.height;
        d.format = LNV_RENDER2D_IMAGE_RGBA8;
        d.pixels = st->cpu_rgba;
        d.row_pitch = st->frames.width * 4u;
        d.flags = LNV_RENDER2D_IMAGE_DEDICATED;
        if (lnv_render2d_image_create(ui->render2d, &d, &st->img) == LNV_OK) {
            st->img_of = ui->render2d;
            st->img_gen = gen;
            st->gpu_dirty = false;
            return true;
        }
        st->img.id = 0u;
        st->gpu_dirty = true;
        return false;
    }

    if (st->img_gen != gen || st->gpu_dirty) {
        if (lnv_render2d_image_update(ui->render2d, st->img, 0u, 0u, st->frames.width, st->frames.height,
                                      st->cpu_rgba, st->frames.width * 4u) == LNV_OK) {
            st->img_gen = gen;
            st->gpu_dirty = false;
            return true;
        }
        st->gpu_dirty = true;
        return false;
    }

    if (dw > 0u && dh > 0u) {
        const uint8_t *sub = st->cpu_rgba + ((size_t)dy * (size_t)st->frames.width + (size_t)dx) * 4u;
        if (lnv_render2d_image_update(ui->render2d, st->img, dx, dy, dw, dh, sub, st->frames.width * 4u) != LNV_OK) {
            st->gpu_dirty = true;
            return false;
        }
        return true;
    }
    return false;
}

/* Detach and free resources BEFORE calling app's `release` so re-entrancy inside `release` is safe. */
static void lnv_wai_clear_source_(LnvUi *ui, LnvUiAnimatedImageState_ *st)
{
    void (*rel)(void *) = st->frames.release;
    void *rel_user = st->frames.user;
    bool had = st->has_frames;

    lnv_ui_late_forget_(ui, &st->late);
    lnv_wai_destroy_gpu_img_(st);
    if (st->cpu_rgba != NULL) {
        lnv_free(ui->alloc, st->cpu_rgba, st->cpu_bytes, 16u);
        st->cpu_rgba = NULL;
        st->cpu_bytes = 0u;
    }
    memset(&st->frames, 0, sizeof(st->frames));
    st->has_frames = false;
    st->source_gen++;
    st->clock_inited = false;
    st->finished = false;
    st->loops_done = 0u;
    st->gpu_dirty = false;
    st->drawn = false;
    st->held = false;
    st->user_forced_play = false;

    if (had && rel != NULL) rel(rel_user);
}

/* ---- Frame clock & stepping (LnvUiLate_) ---------------------------------------------------- */

static void lnv_wai_late_(void *user)
{
    LnvUiAnimatedImageState_ *st = (LnvUiAnimatedImageState_ *)user;
    LnvUi *ui;
    LnvNode node_h;
    LnvUiNode_ *n;
    uint32_t saved_gen;
    float speed;
    int64_t now_ns;
    bool playing;

    if (st == NULL || st->ui == NULL) return;
    ui = st->ui;
    node_h = st->node;
    n = lnv_ui_get_node_(ui, node_h);
    if (n == NULL || !st->has_frames || st->finished || !ui->has_frame) return;

    playing = lnv_wai_playing_(ui, n);
    if (!playing || (lnv_wai_reduced_motion_(ui) && !st->user_forced_play) || lnv_wai_is_hidden_or_clipped_(ui, n)) {
        st->held = true;
        return;
    }
    /* When a renderer is attached and the widget was not drawn since its last frame step,
     * pause without requesting further frames until draw runs again (RFC-0049 §4). */
    if (ui->render2d != NULL && st->clock_inited && !st->drawn) {
        st->held = true;
        return;
    }

    now_ns = ui->frame.time_ns;
    speed = lnv_wai_speed_(ui, n);

    if (!st->clock_inited || st->held) {
        st->clock_inited = true;
        st->held = false;
        st->next_due_ns = now_ns + lnv_wai_eff_dur_(st->cur_duration_ns, speed);
        lnv_ui_late_at_(ui, &st->late, st->next_due_ns);
        return;
    }

    if (now_ns < st->next_due_ns) {
        lnv_ui_late_at_(ui, &st->late, st->next_due_ns);
        return;
    }

    /* Advance frames (at most 4 per update); copy callback fields to stack before calling app code. */
    saved_gen = st->source_gen;
    {
        uint32_t steps = 0u;
        uint32_t udx = 0u, udy = 0u, udw = 0u, udh = 0u;
        bool updated_pixels = false;

        while (steps < LNV_WAI_MAX_STEPS_PER_UPDATE_ && now_ns >= st->next_due_ns) {
            LnvResult (*next_fn)(void *, bool, LnvUiFrame *) = st->frames.next;
            void *fn_user = st->frames.user;
            uint32_t w = st->frames.width;
            uint32_t h = st->frames.height;
            uint32_t loop_count = st->frames.loop_count;
            LnvUiFrame fr;
            LnvResult r;

            memset(&fr, 0, sizeof(fr));
            r = next_fn(fn_user, false, &fr);

            /* Re-validate node and source generation after application callback! */
            n = lnv_ui_get_node_(ui, node_h);
            st = lnv_wai_state_(ui, n);
            if (st == NULL || !st->has_frames || st->source_gen != saved_gen) return;

            if (r == LNV_ERR_NOT_FOUND) {
                st->loops_done++;
                if (loop_count > 0u && st->loops_done >= loop_count) {
                    st->finished = true;
                    if (updated_pixels) {
                        lnv_wai_upload_gpu_(ui, st, udx, udy, udw, udh);
                        lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_RENDER);
                    }
                    (void)lnv_uiev_dispatch_ext_(ui, node_h, LNV_UI_EVENT_FINISH, LNV_ROUTING_DIRECT, NULL);
                    return;
                }
                memset(&fr, 0, sizeof(fr));
                r = next_fn(fn_user, true, &fr);
                n = lnv_ui_get_node_(ui, node_h);
                st = lnv_wai_state_(ui, n);
                if (st == NULL || !st->has_frames || st->source_gen != saved_gen) return;
                if (r != LNV_OK) {
                    st->finished = true;
                    break;
                }
            } else if (r != LNV_OK) {
                st->finished = true;
                break;
            }

            {
                uint32_t dx = 0u, dy = 0u, dw = 0u, dh = 0u;
                lnv_wai_clamp_dirty_(&fr, w, h, false, &dx, &dy, &dw, &dh);
                lnv_wai_copy_rect_(st->cpu_rgba, w, &fr, dx, dy, dw, dh);
                lnv_wai_rect_union_(&udx, &udy, &udw, &udh, dx, dy, dw, dh);
                updated_pixels = true;
            }
            st->cur_duration_ns = lnv_wai_norm_dur_(fr.duration_ns);
            st->next_due_ns += lnv_wai_eff_dur_(st->cur_duration_ns, speed);
            steps++;
        }

        if (updated_pixels) {
            lnv_wai_upload_gpu_(ui, st, udx, udy, udw, udh);
            st->drawn = false;
            lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_RENDER);
        }

        if (!st->finished) {
            /* Skip without catch-up speedup: if still behind after up to 4 frames, schedule from `now`. */
            if (st->next_due_ns <= now_ns) {
                st->next_due_ns = now_ns + lnv_wai_eff_dur_(st->cur_duration_ns, speed);
            }
            lnv_ui_late_at_(ui, &st->late, st->next_due_ns);
        }
    }
}

/* ---- Widget callbacks ----------------------------------------------------------------------- */

static LnvResult lnv_wai_init_(const LnvWidgetSelf *self)
{
    LnvUiAnimatedImageState_ *st = (LnvUiAnimatedImageState_ *)self->state;
    if (st != NULL) {
        st->ui = self->ui;
        st->node = self->node;
        st->late.run = lnv_wai_late_;
        st->late.user = st;
        st->late.after_bindings = true;
        st->prev_playing = true;
    }
    return LNV_OK;
}

static void lnv_wai_fini_(const LnvWidgetSelf *self)
{
    LnvUiAnimatedImageState_ *st = (LnvUiAnimatedImageState_ *)self->state;
    if (st != NULL) {
        lnv_wai_clear_source_(self->ui, st);
    }
}

static LnvMeasureResult lnv_wai_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    const LnvUiAnimatedImageState_ *st = (const LnvUiAnimatedImageState_ *)self->state;
    uint32_t iw = (st != NULL && st->has_frames) ? st->frames.width : 0u;
    uint32_t ih = (st != NULL && st->has_frames) ? st->frames.height : 0u;
    return lnv_wm_img_measure_dims_(self->ui, n, c, iw, ih);
}

static void lnv_wai_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiAnimatedImageState_ *st = (LnvUiAnimatedImageState_ *)self->state;
    if (n == NULL || st == NULL || !st->has_frames) return;
    if (lnv_wai_is_hidden_or_clipped_(ui, n)) return;

    /* After device loss or an earlier upload failure, the re-upload flushes on the next render2d_begin. */
    if (lnv_wai_upload_gpu_(ui, st, 0u, 0u, 0u, 0u)) ui->tree_dirty |= LNV_UI_DIRTY_RENDER;
    st->drawn = true;
    if (st->held && !st->finished && lnv_wai_playing_(ui, n) &&
        (!lnv_wai_reduced_motion_(ui) || st->user_forced_play)) {
        if (ui->has_frame) {
            st->held = false;
            st->clock_inited = true;
            st->next_due_ns = ui->frame.time_ns + lnv_wai_eff_dur_(st->cur_duration_ns, lnv_wai_speed_(ui, n));
            lnv_ui_late_at_(ui, &st->late, st->next_due_ns);
        } else {
            lnv_ui_late_(ui, &st->late);
        }
    }
    if (st->img.id != 0u) {
        lnv_wm_img_draw_handle_(ui, n, canvas, bounds, st->img, st->frames.width, st->frames.height);
    }
}

static void lnv_wai_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LnvUi *ui = self->ui;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    LnvUiAnimatedImageState_ *st = (LnvUiAnimatedImageState_ *)self->state;
    if (n == NULL || st == NULL) return;

    if (prop == LNV_PROP_PLAYING) {
        bool now_playing = lnv_wai_playing_(ui, n);
        if (!st->prev_playing && now_playing) {
            /* App toggled playing false -> true: treat as explicit user play over reduced motion. */
            st->user_forced_play = true;
        } else if (!now_playing) {
            st->user_forced_play = false;
        }
        st->prev_playing = now_playing;
        if (!now_playing) {
            st->held = true;
            lnv_ui_late_forget_(ui, &st->late);
        } else if (st->has_frames && !st->finished) {
            st->clock_inited = false;
            lnv_ui_late_(ui, &st->late);
        }
    } else if (prop == LNV_PROP_PLAYBACK_SPEED) {
        if (st->has_frames && !st->finished && lnv_wai_playing_(ui, n)) {
            if (ui->has_frame && st->clock_inited && !st->held) {
                int64_t new_due = ui->frame.time_ns + lnv_wai_eff_dur_(st->cur_duration_ns, lnv_wai_speed_(ui, n));
                if (new_due < st->next_due_ns) st->next_due_ns = new_due;
                lnv_ui_late_at_(ui, &st->late, st->next_due_ns);
            } else {
                lnv_ui_late_(ui, &st->late);
            }
        }
    } else if (prop == LNV_PROP_VISIBILITY) {
        if (n->layout_cache.visibility != 0u) {
            st->held = true;
            lnv_ui_late_forget_(ui, &st->late);
        } else if (st->has_frames && !st->finished) {
            lnv_ui_late_(ui, &st->late);
        }
    }
}

static const LnvWidgetCallbacks lnv_cb_animated_image_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks),
    lnv_wai_init_, lnv_wai_fini_, lnv_wai_measure_, NULL, lnv_wai_draw_,
    NULL, NULL, lnv_wai_prop_changed_, NULL,
    NULL, NULL, NULL, NULL, NULL,
    NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
};

/* ---- Public API ----------------------------------------------------------------------------- */

LnvResult lnv_ui_register_widget_animated_image(LnvUi *ui)
{
    LnvResult r;
    if (ui == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_ui_register_widget_image(ui);
    if (r != LNV_OK && r != LNV_ERR_ALREADY_EXISTS) return r;
    r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_animated_image_, &lnv_cb_animated_image_,
                                          sizeof(LnvUiAnimatedImageState_), LNV_ALIGNOF(LnvUiAnimatedImageState_));
    if (r == LNV_OK) lnv_uireg_set_hooks_(ui, LNV_WIDGET_ANIMATED_IMAGE, &lnv_hooks_leave_);
    return r;
}

LnvResult lnv_animated_image_set_frames(LnvUi *ui, LnvNode node, const LnvUiFrames *frames)
{
    static const char fn[] = "lnv_animated_image_set_frames";
    LnvUiNode_ *n;
    const LnvUiClassEntry_ *cls;
    LnvUiAnimatedImageState_ *st;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, fn);
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;

    cls = lnv_uireg_class_by_id_(ui, LNV_WIDGET_ANIMATED_IMAGE);
    if (cls == NULL || !lnv_uireg_class_is_a_(ui, n->class_slot, cls->slot)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: node is not an AnimatedImage", fn);
    }
    st = lnv_wai_state_(ui, n);
    if (st == NULL) return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: missing AnimatedImage state", fn);

    if (frames == NULL) {
        lnv_wai_clear_source_(ui, st);
        n = lnv_ui_get_node_(ui, node);
        if (n != NULL) {
            lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
        }
        return LNV_OK;
    }

    if (!LNV_DESC_HAS(frames, LnvUiFrames, release) || frames->next == NULL ||
        frames->width == 0u || frames->height == 0u) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: invalid LnvUiFrames", fn);
    }
    if (frames->width > LNV_GPU_TEXTURE_SIZE_LIMIT || frames->height > LNV_GPU_TEXTURE_SIZE_LIMIT) {
        return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "%s: %ux%u exceeds GPU texture size limit (%u)", fn,
                            (unsigned)frames->width, (unsigned)frames->height, (unsigned)LNV_GPU_TEXTURE_SIZE_LIMIT);
    }

    {
        size_t row = 0u, bytes = 0u;
        uint8_t *new_cpu = NULL;
        LnvUiFrame fr0;
        LnvUiFrames copy = *frames;
        void (*old_rel)(void *) = NULL;
        void *old_user = NULL;
        bool had_old = false;

        if (lnv_mul_overflow_size((size_t)copy.width, 4u, &row) ||
            lnv_mul_overflow_size(row, (size_t)copy.height, &bytes)) {
            return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "%s: frame buffer size overflow", fn);
        }
        new_cpu = (uint8_t *)lnv_alloc(ui->alloc, bytes, 16u);
        if (new_cpu == NULL) {
            return lnv_ui_fail_(ui, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory (%ux%u)", fn,
                                (unsigned)copy.width, (unsigned)copy.height);
        }
        memset(new_cpu, 0, bytes);

        /* Fetch frame 0 before replacing the old source; if it fails, old source stays intact
         * and caller retains ownership of `frames` (release is NOT called on error). */
        memset(&fr0, 0, sizeof(fr0));
        r = copy.next(copy.user, true, &fr0);
        if (r != LNV_OK) {
            lnv_free(ui->alloc, new_cpu, bytes, 16u);
            return r;
        }
        lnv_wai_copy_rect_(new_cpu, copy.width, &fr0, 0u, 0u, copy.width, copy.height);

        /* Re-fetch node in case `copy.next` destroyed it. */
        n = lnv_ui_get_node_(ui, node);
        st = lnv_wai_state_(ui, n);
        if (st == NULL) {
            lnv_free(ui->alloc, new_cpu, bytes, 16u);
            return LNV_ERR_STALE_HANDLE;
        }

        /* Swap state first, then invoke old `release` last so re-entrancy inside `release` is safe. */
        lnv_ui_late_forget_(ui, &st->late);
        lnv_wai_destroy_gpu_img_(st);
        if (st->cpu_rgba != NULL) {
            lnv_free(ui->alloc, st->cpu_rgba, st->cpu_bytes, 16u);
        }
        old_rel = st->frames.release;
        old_user = st->frames.user;
        had_old = st->has_frames;

        st->frames = copy;
        st->has_frames = true;
        st->source_gen++;
        st->cpu_rgba = new_cpu;
        st->cpu_bytes = bytes;
        st->cur_duration_ns = lnv_wai_norm_dur_(fr0.duration_ns);
        st->clock_inited = false;
        st->next_due_ns = 0;
        st->loops_done = 0u;
        st->finished = false;
        st->gpu_dirty = true;
        st->drawn = true;
        st->held = false;
        st->user_forced_play = false;
        st->prev_playing = lnv_wai_playing_(ui, n);

        lnv_wai_upload_gpu_(ui, st, 0u, 0u, copy.width, copy.height);
        lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
        if (st->prev_playing) lnv_ui_late_(ui, &st->late);

        if (had_old && old_rel != NULL) old_rel(old_user);
    }
    return LNV_OK;
}
