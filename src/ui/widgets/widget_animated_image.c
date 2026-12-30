/*
 * Lunivect UI - AnimatedImage: the frames of a source one after the other (T6-FX-11, RFC-0049 §4).
 * SPDX-License-Identifier: MIT
 *
 * Whenever the widget is drawn it asks for the time at which the next frame is due, and lnv_ui_update takes the step then. So nothing goes
 * on while the widget is not drawn: hidden, scrolled away, or in a window that shows nothing.
 */
#include "widget_common.h"
#include "../ui_late.h"

#include <math.h>
#include <string.h>

#define LNV_WAI_MAX_STEPS 4u                              /* in one lnv_ui_update */
#define LNV_WAI_NO_DURATION_NS (100LL * LNV_NS_PER_MS)    /* for frames that name none, as browsers have it */
#define LNV_WAI_MAX_DURATION_NS (600LL * 1000LL * LNV_NS_PER_MS)
#define LNV_WAI_UNSEEN INT64_MIN

typedef struct LnvUiAnimatedImageState_ {
    LnvUi *ui;
    LnvNode node;
    LnvUiLate_ late;          /* waits for the time of the next frame */
    LnvUiFrames frames;       /* `next` is NULL: there are none */
    uint32_t source;          /* another number for each source */
    LnvUiFrame shown;         /* the last frame; the source keeps its pixels until the next one, and has written over them if they are NULL */
    uint32_t round;           /* frames of this time through */
    uint32_t loops;           /* how often it has been through */
    int64_t since_ns;         /* when this frame was new; LNV_WAI_UNSEEN: nobody has seen it yet */
    bool finished;
    bool gone;                /* the source could not give `shown` again */
    bool was_playing;
    bool asked;               /* `playing` was turned on after it had been off: it plays although there is to be less motion */
    LnvRender2D *image_of;    /* NULL: there is no texture */
    LnvRender2DImage image;
    uint64_t image_gen;       /* of the device, when all of `shown` was given to it; 0: it was not */
} LnvUiAnimatedImageState_;

/* ---- Properties --------------------------------------------------------------------------------- */

static LnvValue lnv_wai_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId id)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, id);
    LnvValue v;
    memset(&v, 0, sizeof(v));
    if (pe != NULL) (void)lnv_uiprop_eval_(ui, n, pe, &v);
    return v;
}

static bool lnv_wai_runs_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiAnimatedImageState_ *st)
{
    if (st->frames.next == NULL || st->finished || !lnv_wai_prop_(ui, n, LNV_PROP_PLAYING).u.b) return false;
    return st->asked || ui->anim_driver == NULL || !lnv_anim_driver_reduced_motion(ui->anim_driver);
}

/* How long the frame that is shown stays, at the speed of now. */
static int64_t lnv_wai_stays_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiAnimatedImageState_ *st)
{
    const float speed = lnv_wai_prop_(ui, n, LNV_PROP_PLAYBACK_SPEED).u.f;
    int64_t ns = st->shown.duration_ns;
    if (ns <= 0) ns = LNV_WAI_NO_DURATION_NS;
    if (ns > LNV_WAI_MAX_DURATION_NS) ns = LNV_WAI_MAX_DURATION_NS;
    return (int64_t)((double)ns / (speed >= 0.1f ? (double)fminf(speed, 10.0f) : 0.1));
}

/* ---- The texture -------------------------------------------------------------------------------- */

static void lnv_wai_drop_image_(LnvUiAnimatedImageState_ *st)
{
    if (st->image_of != NULL) lnv_render2d_image_destroy(st->image_of, st->image);
    st->image_of = NULL;
}

/* Gives the texture what has changed: the rectangle, or all of the frame if it does not have the one before, or has lost it with the
 * device. It is there from the next lnv_render2d_begin on. True: it was everything. */
static bool lnv_wai_upload_(LnvUi *ui, LnvUiAnimatedImageState_ *st, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    LnvGpuDevice *dev = ui->render2d != NULL ? lnv_r2d_device_(ui->render2d) : NULL;
    const uint8_t *px = (const uint8_t *)st->shown.pixels;
    const uint32_t pitch = st->shown.row_pitch;
    uint64_t gen;
    LnvResult r;
    if (dev == NULL || lnv_gpu_device_is_lost(dev)) return false;
    gen = lnv_gpu_device_generation(dev) + 1u;
    if (px == NULL) {   /* the last update asks for it once more (lnv_wai_again_) if the texture does not have it */
        if (w != 0u && h != 0u) st->image_gen = 0u;
        if (st->image_gen != gen && !st->gone) lnv_ui_late_(ui, &st->late);
        return false;
    }
    if (st->image_of != ui->render2d) {
        LnvRender2DImageDesc d = lnv_render2d_image_desc_default();
        lnv_wai_drop_image_(st);
        d.width = st->frames.width;
        d.height = st->frames.height;
        d.pixels = px;
        d.row_pitch = pitch;
        d.flags = LNV_RENDER2D_IMAGE_DEDICATED;
        if (lnv_render2d_image_create(ui->render2d, &d, &st->image) != LNV_OK) return false;
        st->image_of = ui->render2d;
        st->image_gen = gen;
        return true;
    }
    if (st->image_gen == gen && (w == 0u || h == 0u)) return false;
    if (st->image_gen != gen) {
        x = y = 0u;
        w = st->frames.width;
        h = st->frames.height;
    }
    r = lnv_render2d_image_update(ui->render2d, st->image, x, y, w, h, px + (size_t)y * pitch + (size_t)x * 4u, pitch);
    if (r != LNV_OK) {
        st->image_gen = 0u;   /* another try when it is drawn */
        return false;
    }
    if (st->image_gen == gen) return false;
    st->image_gen = gen;
    return true;
}

/* ---- Frames ------------------------------------------------------------------------------------- */

static LnvUiAnimatedImageState_ *lnv_wai_state_(const LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    return n != NULL ? (LnvUiAnimatedImageState_ *)lnv_ui_builtin_state_(ui, n, LNV_WIDGET_ANIMATED_IMAGE) : NULL;
}

/* `release` alone does not say so: that of image_ui.h is another one in each file that includes it. */
static bool lnv_wai_same_(const LnvUiFrames *a, const LnvUiFrames *b)
{
    return a->user == b->user && (a->user != NULL || a->release == b->release);
}

/* What `next` of the application says, with a rectangle that is inside of the picture. */
static LnvResult lnv_wai_ask_(const LnvUiFrames *s, bool restart, LnvUiFrame *f)
{
    LnvResult r;
    memset(f, 0, sizeof(*f));
    r = s->next(s->user, restart, f);
    if (r != LNV_OK) return r;
    if (f->row_pitch == 0u) f->row_pitch = s->width * 4u;
    if (f->pixels == NULL || f->row_pitch < s->width * 4u) return LNV_ERR_INVALID_DATA;
    if (f->dirty_x > s->width) f->dirty_x = s->width;
    if (f->dirty_y > s->height) f->dirty_y = s->height;
    if (f->dirty_width > s->width - f->dirty_x) f->dirty_width = s->width - f->dirty_x;
    if (f->dirty_height > s->height - f->dirty_y) f->dirty_height = s->height - f->dirty_y;
    return LNV_OK;
}

/* The next frame, or the first one again. A frame that cannot be read ends the round as the last one does. LNV_ERR_NOT_FOUND: that was the
 * last time. LNV_ERR_CANCELLED: the application has taken the source or the widget away in `next`. */
static LnvResult lnv_wai_step_(LnvUi *ui, LnvUiAnimatedImageState_ *st)
{
    const LnvUiFrames s = st->frames;
    const LnvNode node = st->node;
    const uint32_t source = st->source;
    bool restart = false;
    for (;;) {
        LnvUiFrame f;
        const LnvResult r = lnv_wai_ask_(&s, restart, &f);
        if (lnv_wai_state_(ui, node) != st || st->source != source) return LNV_ERR_CANCELLED;
        if (r == LNV_OK) {
            st->shown = f;
            st->round = restart ? 1u : st->round + 1u;
            return LNV_OK;
        }
        if (r != LNV_ERR_NOT_FOUND) st->shown.pixels = NULL;   /* it may have begun to write there */
        /* A picture that does not move is not asked for again and again. */
        if (restart || st->round < 2u || (++st->loops >= s.loop_count && s.loop_count != 0u)) return LNV_ERR_NOT_FOUND;
        restart = true;
    }
}

/* The source has written over the frame that is shown: goes through it again, up to that frame. LNV_ERR_CANCELLED as above. */
static LnvResult lnv_wai_again_(LnvUi *ui, LnvUiAnimatedImageState_ *st)
{
    const LnvUiFrames s = st->frames;
    const LnvNode node = st->node;
    const uint32_t source = st->source;
    LnvUiFrame f;
    uint32_t i;
    memset(&f, 0, sizeof(f));
    for (i = 0u; i < st->round; ++i) {
        const LnvResult r = lnv_wai_ask_(&s, i == 0u, &f);
        if (lnv_wai_state_(ui, node) != st || st->source != source) return LNV_ERR_CANCELLED;
        if (r != LNV_OK) {
            st->gone = true;
            return r;
        }
    }
    st->shown = f;
    return LNV_OK;
}

/* While it is drawn. If it should be gone already nobody was looking: it stays as long as if it were new. */
static void lnv_wai_wait_(LnvUi *ui, const LnvUiNode_ *n, LnvUiAnimatedImageState_ *st)
{
    const int64_t now = ui->frame.time_ns, stays = lnv_wai_stays_(ui, n, st);
    if (!ui->has_frame || !lnv_wai_runs_(ui, n, st)) return;
    /* After `now`: that was another clock. */
    if (st->since_ns == LNV_WAI_UNSEEN || st->since_ns > now || lnv_ui_deadline_add_(st->since_ns, stays) <= now) st->since_ns = now;
    lnv_ui_late_at_(ui, &st->late, lnv_ui_deadline_add_(st->since_ns, stays));
}

static void lnv_wai_late_(void *user)
{
    LnvUiAnimatedImageState_ *st = (LnvUiAnimatedImageState_ *)user;
    LnvUi *ui = st->ui;
    const LnvNode node = st->node;
    LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    uint32_t x0 = UINT32_MAX, y0 = UINT32_MAX, x1 = 0u, y1 = 0u, i;
    if (n != NULL && st->frames.next != NULL && st->shown.pixels == NULL && !st->gone) {
        if (lnv_wai_again_(ui, st) != LNV_OK) return;
        (void)lnv_wai_upload_(ui, st, 0u, 0u, 0u, 0u);
        lnv_ui_mark_node_dirty_(ui, lnv_ui_get_node_(ui, node), LNV_UI_DIRTY_RENDER);
        return;
    }
    if (n == NULL || !lnv_wai_runs_(ui, n, st)) return;
    if (n->layout_cache.visibility != 0u || (n->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u) {
        st->since_ns = LNV_WAI_UNSEEN;
        return;
    }
    for (i = 0u; i < LNV_WAI_MAX_STEPS; ++i) {
        const int64_t due = st->since_ns == LNV_WAI_UNSEEN ? INT64_MAX : lnv_ui_deadline_add_(st->since_ns, lnv_wai_stays_(ui, n, st));
        const LnvUiFrame *f = &st->shown;
        LnvResult r;
        if (due > ui->frame.time_ns) break;
        r = lnv_wai_step_(ui, st);
        if (r == LNV_ERR_CANCELLED) return;
        n = lnv_ui_get_node_(ui, node);
        if (r != LNV_OK) {
            st->finished = true;
            break;
        }
        if (st->since_ns != LNV_WAI_UNSEEN) st->since_ns = due;   /* otherwise the application has turned it off in `next` */
        if (f->dirty_width == 0u || f->dirty_height == 0u) continue;
        if (f->dirty_x < x0) x0 = f->dirty_x;
        if (f->dirty_y < y0) y0 = f->dirty_y;
        if (f->dirty_x + f->dirty_width > x1) x1 = f->dirty_x + f->dirty_width;
        if (f->dirty_y + f->dirty_height > y1) y1 = f->dirty_y + f->dirty_height;
    }
    if (i == 0u && !st->finished) {   /* there is a new source, or it has become slower */
        lnv_wai_wait_(ui, n, st);
        return;
    }
    if (x1 != 0u) (void)lnv_wai_upload_(ui, st, x0, y0, x1 - x0, y1 - y0);
    lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_RENDER);   /* also if nothing in it has changed: drawing it asks for the next one */
    if (ui->render2d == NULL) lnv_wai_wait_(ui, n, st);     /* nobody draws */
    if (st->finished && st->frames.loop_count != 0u) (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_FINISH, LNV_ROUTING_DIRECT, NULL);
}

/* The application may do anything in `release`, so it comes last. */
static void lnv_wai_replace_(LnvUi *ui, LnvUiAnimatedImageState_ *st, const LnvUiFrames *frames, const LnvUiFrame *first)
{
    const LnvUiFrames old = st->frames;
    lnv_ui_late_forget_(ui, &st->late);
    lnv_wai_drop_image_(st);
    memset(&st->frames, 0, sizeof(st->frames));
    memset(&st->shown, 0, sizeof(st->shown));
    if (frames != NULL) {
        st->frames = *frames;
        st->shown = *first;
    }
    st->source++;
    st->round = 1u;
    st->loops = 0u;
    st->since_ns = LNV_WAI_UNSEEN;
    st->finished = st->gone = st->asked = false;
    if (old.release == NULL || (frames != NULL && lnv_wai_same_(&old, &st->frames))) return;   /* it is still needed */
    old.release(old.user);
}

/* ---- Callbacks ---------------------------------------------------------------------------------- */

static LnvResult lnv_wai_init_(const LnvWidgetSelf *self)
{
    LnvUiAnimatedImageState_ *st = (LnvUiAnimatedImageState_ *)self->state;
    st->ui = self->ui;
    st->node = self->node;
    st->late.run = lnv_wai_late_;
    st->late.user = st;
    st->late.after_bindings = true;
    st->since_ns = LNV_WAI_UNSEEN;
    st->was_playing = true;
    return LNV_OK;
}

static void lnv_wai_fini_(const LnvWidgetSelf *self)
{
    lnv_wai_replace_(self->ui, (LnvUiAnimatedImageState_ *)self->state, NULL, NULL);
}

static LnvMeasureResult lnv_wai_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    const LnvUiAnimatedImageState_ *st = (const LnvUiAnimatedImageState_ *)self->state;
    return lnv_wm_img_measure_dims_(self->ui, lnv_ui_get_node_(self->ui, self->node), c, st->frames.width, st->frames.height);
}

static void lnv_wai_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvUi *ui = self->ui;
    LnvUiAnimatedImageState_ *st = (LnvUiAnimatedImageState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    if (n == NULL || st->frames.next == NULL || !lnv_r2d_canvas_shows_(canvas, bounds)) return;
    if (lnv_wai_upload_(ui, st, 0u, 0u, 0u, 0u)) ui->tree_dirty |= LNV_UI_DIRTY_RENDER;
    if (st->image_of != NULL) lnv_wm_img_draw_handle_(ui, n, canvas, bounds, st->image, st->frames.width, st->frames.height);
    lnv_wai_wait_(ui, n, st);
}

static void lnv_wai_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LnvUi *ui = self->ui;
    LnvUiAnimatedImageState_ *st = (LnvUiAnimatedImageState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    if (n == NULL || (prop != LNV_PROP_PLAYING && prop != LNV_PROP_PLAYBACK_SPEED && prop != LNV_PROP_VISIBILITY)) return;
    if (prop == LNV_PROP_PLAYING) {
        const bool plays = lnv_wai_prop_(ui, n, LNV_PROP_PLAYING).u.b;
        st->asked = plays && (st->asked || !st->was_playing);
        st->was_playing = plays;
        if (!plays) {
            lnv_ui_late_forget_(ui, &st->late);
            st->since_ns = LNV_WAI_UNSEEN;
        }
    }
    if (ui->render2d == NULL && lnv_wai_runs_(ui, n, st)) lnv_ui_late_(ui, &st->late);   /* otherwise it is drawn again */
}

static const LnvWidgetCallbacks lnv_cb_animated_image_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks),
    lnv_wai_init_, lnv_wai_fini_, lnv_wai_measure_, NULL, lnv_wai_draw_,
    NULL, NULL, lnv_wai_prop_changed_, NULL,
    NULL, NULL, NULL, NULL, NULL,
    NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
    NULL,
};

/* ---- Public API --------------------------------------------------------------------------------- */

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
    LnvUiAnimatedImageState_ *st;
    LnvUiFrames source;
    LnvUiFrame first;
    LnvUiNode_ *n;
    LnvResult r;

    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_check_mutable_(ui, fn);
    if (r != LNV_OK) return r;
    if (lnv_ui_get_node_(ui, node) == NULL) return LNV_ERR_STALE_HANDLE;
    st = lnv_wai_state_(ui, node);
    if (st == NULL) return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: the node is not an AnimatedImage", fn);
    if (frames != NULL) {
        if (!LNV_DESC_HAS(frames, LnvUiFrames, release) || frames->next == NULL || frames->width == 0u || frames->height == 0u) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: size, next, width or height is missing", fn);
        }
        if (frames->width > LNV_GPU_TEXTURE_SIZE_LIMIT || frames->height > LNV_GPU_TEXTURE_SIZE_LIMIT) {
            return lnv_ui_fail_(ui, LNV_ERR_LIMIT_EXCEEDED, "%s: %ux%u is larger than a texture can be (%u)", fn, (unsigned)frames->width,
                                (unsigned)frames->height, (unsigned)LNV_GPU_TEXTURE_SIZE_LIMIT);
        }
        source = *frames;
        r = lnv_wai_ask_(&source, true, &first);   /* the old source stays if this one has nothing */
        st = lnv_wai_state_(ui, node);
        if (r != LNV_OK) {
            if (st != NULL && lnv_wai_same_(&source, &st->frames)) st->shown.pixels = NULL;   /* the one that it has already: written over */
            return lnv_ui_fail_(ui, r == LNV_ERR_NOT_FOUND ? LNV_ERR_INVALID_DATA : r, "%s: there is no first frame", fn);
        }
        if (st == NULL) return LNV_ERR_STALE_HANDLE;
    }
    n = lnv_ui_get_node_(ui, node);
    lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE | LNV_UI_DIRTY_RENDER);
    lnv_wai_replace_(ui, st, frames != NULL ? &source : NULL, &first);
    st = lnv_wai_state_(ui, node);   /* `release` may have taken it away */
    if (st == NULL || st->frames.next == NULL) return LNV_OK;
    (void)lnv_wai_upload_(ui, st, 0u, 0u, 0u, 0u);
    if (ui->render2d == NULL) lnv_ui_late_(ui, &st->late);
    return LNV_OK;
}
