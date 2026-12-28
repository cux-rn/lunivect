/*
 * Lunivect UI - EffectText: Text with a gradient, an outline, letters that appear one after another, and a line that runs when it
 * is too long (RFC-0048 §3).
 * SPDX-License-Identifier: MIT
 */
#include "text_select.h"
#include "../ui_late.h"
#include "../../render2d/text_draw_ex.h"
#include "../../text/text_pieces.h"

#include <math.h>
#include <string.h>

#define LNV_WET_AT_ONCE 6.0f             /* as many pieces are on their way at the same time (fade, rise) */
#define LNV_WET_REST_NS 1500000000LL     /* the running line stands still for so long before each round */
#define LNV_WET_MISSED_NS 100000000LL    /* it was not drawn: of the time since then it makes up for so much at most */
#define LNV_WET_FADE 16.0f               /* DIP, at the ends of the running line */

typedef struct LnvUiEffectTextState_ {
    LnvUi *ui;
    LnvNode node;
    LnvUiLate_ late;
    LnvUiTextCache_ whole;    /* the running line: nothing left out */
    double offset;            /* DIP, of the round that it is in */
    int64_t last_ns;
    int64_t rest_ns;          /* > 0: it stands still for so long yet */
    uint32_t text_id;
    bool begun;
    bool held;                /* time does not pass for it */
    bool drawn;               /* since it moved last */
    bool missed;              /* there has been an update that found it not drawn */
} LnvUiEffectTextState_;

static LnvValue lnv_wet_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId id)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, id);
    LnvValue v;
    memset(&v, 0, sizeof(v));
    if (pe != NULL) (void)lnv_uiprop_eval_(ui, n, pe, &v);
    return v;
}

static float lnv_wet_float_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId id)
{
    const LnvValue v = lnv_wet_prop_(ui, n, id);
    return v.type == LNV_VALUE_FLOAT && v.u.f > 0.0f && isfinite(v.u.f) ? v.u.f : 0.0f;
}

static LnvColor8 lnv_wet_color_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId id)
{
    const LnvValue v = lnv_wet_prop_(ui, n, id);
    return v.type == LNV_VALUE_COLOR ? v.u.color : lnv_color8(0u, 0u, 0u, 0u);
}

/* ---- Letters that appear one after another ----------------------------------------------------- */

typedef struct LnvWetReveal_ {
    uint32_t mode;
    float reveal, rise;       /* DIP that a piece comes up */
    bool rest;                /* this pass draws what has not appeared yet */
    /* wipe: */
    float width;              /* of all pieces beside each other */
    float cut;                /* how much of that is over; then, of piece `at` */
    uint32_t at;              /* it is being wiped: those before it are over, those after it not */
    bool only;                /* this pass draws that one alone */
    uint32_t run;
    LnvRect box;
    uint32_t line;
} LnvWetReveal_;

/* How far piece `i` is, 0 to 1. */
static float lnv_wet_done_(const LnvWetReveal_ *r, uint32_t i, uint32_t count)
{
    float t;
    if (r->mode == LNV_PROP_TEXT_REVEAL_MODE_TYPE) return (float)i < floorf(r->reveal * (float)count + 1e-4f) ? 1.0f : 0.0f;
    t = (r->reveal * ((float)count + LNV_WET_AT_ONCE - 1.0f) - (float)i) / LNV_WET_AT_ONCE;
    return t <= 0.0f ? 0.0f : fminf(t, 1.0f);
}

static void lnv_wet_change_(void *user, const LnvGlyphPiece *piece, LnvGlyphChange *io)
{
    const LnvWetReveal_ *r = (const LnvWetReveal_ *)user;
    float done;
    if (r->mode == LNV_PROP_TEXT_REVEAL_MODE_WIPE) {
        io->opacity = (r->only ? piece->index == r->at : r->rest ? piece->index > r->at : piece->index < r->at) ? 1.0f : 0.0f;
        return;
    }
    done = lnv_wet_done_(r, piece->index, piece->count);
    io->opacity = r->rest ? 1.0f - done : done;
    if (!r->rest && r->mode == LNV_PROP_TEXT_REVEAL_MODE_RISE) io->offset.y = (1.0f - done) * r->rise;
}

static bool lnv_wet_add_width_(void *user, const LnvGlyphPiece *piece, const LnvTextPieceAt_ *at)
{
    LNV_UNUSED(at);
    ((LnvWetReveal_ *)user)->width += piece->box.w;
    return true;
}

static bool lnv_wet_find_cut_(void *user, const LnvGlyphPiece *piece, const LnvTextPieceAt_ *at)
{
    LnvWetReveal_ *r = (LnvWetReveal_ *)user;
    r->at = piece->index;
    if (r->cut < piece->box.w) {
        r->run = at->run;
        r->box = piece->box;
        r->line = piece->line;
        return false;
    }
    r->cut -= piece->box.w;
    r->at++;
    return true;
}

typedef struct LnvWetText_ {
    LnvUi *ui;
    LnvCanvas *canvas;
    const LnvUiTextCache_ *tc;
    LnvVec2 origin;
    LnvUiTextIn_ in;          /* how the lines lie in the box */
    LnvR2dTextDraw_ d;
    const LnvPaint *fill, *rest;
} LnvWetText_;

static void lnv_wet_pass_(LnvWetText_ *t, LnvWetReveal_ *r, uint32_t parts, bool rest)
{
    if (r != NULL) r->rest = rest;
    t->d.parts = parts;
    t->d.fill = rest ? t->rest : t->fill;
    t->d.change = r != NULL ? lnv_wet_change_ : NULL;
    t->d.user = r;
    lnv_r2d_draw_text_ex_(t->canvas, t->tc->layout, t->origin, &t->d);
}

/* One side of the piece that is being wiped. */
static void lnv_wet_side_(LnvWetText_ *t, LnvWetReveal_ *r, uint32_t parts, bool rest)
{
    const float far_ = 1e6f, dx = t->d.line_dx != NULL ? t->d.line_dx(t->d.line_user, r->line) : 0.0f;
    LnvGlyphRun run;
    const bool rtl = lnv_text_layout_run(t->tc->layout, r->run, &run) && (run.bidi_level & 1u) != 0u;
    /* At a whole pixel, or both sides would be in the one that is cut. */
    const float x = lnv_w_snap_px_(t->origin.x + dx + r->box.x + (rtl ? r->box.w - r->cut : r->cut), t->ui->draw_active_scale);
    const bool all = r->cut <= 0.0f;   /* also what is before its box: a slanted letter, the line under a space */
    if (!all) lnv_uidraw_push_clip_rect_(t->ui, t->canvas, lnv_rect(rtl != rest ? x : x - far_, t->origin.y - far_, far_, 2.0f * far_));
    r->only = true;
    lnv_wet_pass_(t, r, parts, rest);
    r->only = false;
    if (!all) lnv_canvas_pop(t->canvas);
}

/* The outlines first, so that none is over a letter of another part. */
static void lnv_wet_draw_text_(LnvWetText_ *t, LnvRect room, float reveal, uint32_t mode)
{
    const float pad = 2.0f * t->tc->font_size + t->d.outline_width;
    LnvWetReveal_ r;
    uint32_t part;
    bool group;
    if (reveal >= 1.0f) {
        lnv_wet_pass_(t, NULL, LNV_R2D_TEXT_ALL, false);
        return;
    }
    memset(&r, 0, sizeof(r));
    r.mode = mode;
    r.reveal = reveal;
    r.rise = 0.5f * t->tc->font_size;
    if (mode == LNV_PROP_TEXT_REVEAL_MODE_WIPE) {
        (void)lnv_text_layout_visit_pieces_(t->tc->layout, lnv_wet_add_width_, &r);
        r.cut = reveal * r.width;
        (void)lnv_text_layout_visit_pieces_(t->tc->layout, lnv_wet_find_cut_, &r);
    }
    group = t->d.outline != NULL &&
            lnv_r2d_text_push_group_(t->canvas, lnv_rect(room.x - pad, room.y - pad, room.w + 2.0f * pad, room.h + 2.0f * pad));
    for (part = LNV_R2D_TEXT_OUTLINE; part <= LNV_R2D_TEXT_FILL; ++part) {
        if (part == LNV_R2D_TEXT_OUTLINE && t->d.outline == NULL) continue;
        if (part == LNV_R2D_TEXT_OUTLINE && t->rest != NULL && mode == LNV_PROP_TEXT_REVEAL_MODE_WIPE) {
            lnv_wet_pass_(t, NULL, part, false);   /* that of both sides is the same */
            continue;
        }
        if (t->rest != NULL) lnv_wet_pass_(t, &r, part, true);
        if (reveal > 0.0f) lnv_wet_pass_(t, &r, part, false);
        if (r.box.w > 0.0f) {
            if (t->rest != NULL) lnv_wet_side_(t, &r, part, true);
            if (r.cut > 0.0f) lnv_wet_side_(t, &r, part, false);
        }
    }
    if (group) lnv_canvas_pop(t->canvas);
}

/* ---- The line that runs ------------------------------------------------------------------------- */

static void lnv_wet_stop_(LnvUiEffectTextState_ *st)
{
    st->offset = 0.0;
    st->rest_ns = LNV_WET_REST_NS;
    st->begun = st->held = st->missed = false;
}

/* Whether the text runs: one line, which is wider than `room`. Lays the whole line out. */
static bool lnv_wet_runs_(LnvUi *ui, const LnvUiNode_ *n, LnvUiEffectTextState_ *st, LnvRect room, const LnvUiTextCache_ *tc, bool fitted)
{
    LnvUiTextParams_ tp;
    LnvTextMetrics tm;
    LnvValue text;
    const float pixel = 1.0f / (ui->layout_active_scale > 0.0f ? ui->layout_active_scale : 1.0f);
    if (!lnv_wet_prop_(ui, n, LNV_PROP_MARQUEE).u.b || lnv_wet_float_(ui, n, LNV_PROP_MARQUEE_SPEED) <= 0.0f) return false;
    if (fitted || room.w <= 0.0f || tc == NULL || tc->layout == NULL || lnv_wet_prop_(ui, n, LNV_PROP_SELECTABLE).u.b) return false;
    if (ui->anim_driver != NULL && lnv_anim_driver_reduced_motion(ui->anim_driver)) return false;
    lnv_text_layout_metrics(tc->layout, &tm);
    text = lnv_wet_prop_(ui, n, LNV_PROP_TEXT);
    if (tm.line_count != 1u || text.type != LNV_VALUE_STRING || text.u.str.len == 0u) return false;
    memset(&tp, 0, sizeof(tp));
    tp.text = text.u.str.ptr;
    tp.text_len = text.u.str.len;
    tp.line_height = tc->line_height;
    tp.decoration = tc->decoration;
    tp.decoration_style = tc->decoration_style;
    (void)lnv_w_text_cache_measure_(ui, n, &st->whole, &tp);
    if (st->whole.layout == NULL) return false;
    lnv_text_layout_metrics(st->whole.layout, &tm);
    if (tm.line_count != 1u || tm.width <= room.w + pixel) return false;
    if (st->text_id != st->whole.text_str_id) {   /* another title begins at its beginning */
        st->text_id = st->whole.text_str_id;
        lnv_wet_stop_(st);
    }
    return true;
}

/* Someone looks at it, or nobody can. */
static bool lnv_wet_waits_(const LnvUiNode_ *n)
{
    return (n->states & (LNV_STATE_HOVER | LNV_STATE_DISABLED)) != 0u || n->layout_cache.visibility != 0u ||
           (n->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u || !n->layout.has_arranged;
}

static double lnv_wet_round_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiEffectTextState_ *st)
{
    LnvTextMetrics tm;
    lnv_text_layout_metrics(st->whole.layout, &tm);
    return (double)tm.width + (double)lnv_wet_float_(ui, n, LNV_PROP_MARQUEE_GAP);
}

/* True if it has moved. */
static bool lnv_wet_move_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiEffectTextState_ *st, int64_t passed_ns)
{
    if (passed_ns < st->rest_ns) {
        if (passed_ns > 0) st->rest_ns -= passed_ns;
        return false;
    }
    passed_ns -= st->rest_ns;
    st->rest_ns = 0;
    st->offset += (double)lnv_wet_float_(ui, n, LNV_PROP_MARQUEE_SPEED) * ((double)passed_ns * 1e-9);
    if (st->offset >= lnv_wet_round_(ui, n, st)) {
        st->offset = 0.0;
        st->rest_ns = LNV_WET_REST_NS;
    }
    return true;
}

/* In every lnv_ui_update while it moves; while it stands still, in the one that starts it again. */
static void lnv_wet_late_(void *user)
{
    LnvUiEffectTextState_ *st = (LnvUiEffectTextState_ *)user;
    LnvUi *ui = st->ui;
    LnvUiNode_ *n = lnv_ui_get_node_(ui, st->node);
    const LnvUiTextCache_ *tc = NULL;
    bool fitted = false;
    int64_t passed;
    if (n == NULL || !ui->has_frame || !lnv_wb_text_effect_view_(ui, n, &tc, &fitted)) return;
    if (!lnv_wet_runs_(ui, n, st, lnv_w_content_rect_(n, n->layout.bounds), tc, fitted)) {
        if (st->begun) lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_RENDER);
        lnv_wet_stop_(st);
        return;
    }
    if (lnv_wet_waits_(n)) {   /* the next time it is drawn it goes on */
        st->held = true;
        return;
    }
    if (st->begun && !st->drawn) {   /* as well; if this was only the second update for one picture, no time is lost */
        st->missed = true;
        return;
    }
    passed = st->begun && !st->held ? ui->frame.time_ns - st->last_ns : 0;
    if (st->missed && passed > LNV_WET_MISSED_NS) passed = LNV_WET_MISSED_NS;
    st->begun = true;
    st->held = st->missed = false;
    st->last_ns = ui->frame.time_ns;
    if (lnv_wet_move_(ui, n, st, passed)) {
        st->drawn = false;
        lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_RENDER);
    }
    if (st->rest_ns > 0) lnv_ui_late_at_(ui, &st->late, ui->frame.time_ns + st->rest_ns);
    else lnv_ui_late_(ui, &st->late);
}

static void lnv_wet_draw_running_(LnvUiEffectTextState_ *st, const LnvUiNode_ *n, LnvWetText_ *t, LnvRect room, float reveal, uint32_t mode)
{
    const float round_ = (float)lnv_wet_round_(t->ui, n, st), off = (float)st->offset, fade = fminf(LNV_WET_FADE, 0.5f * room.w);
    const float pad = t->d.outline_width + t->tc->font_size, still = off > 0.0f ? fade : 0.0f;
    LnvTextMetrics tm;
    LnvTextLine ln;
    LnvInsets ends = {0.0f, 0.0f, 0.0f, 0.0f};
    uint32_t i;
    bool rtl;
    lnv_text_layout_metrics(st->whole.layout, &tm);
    rtl = lnv_text_layout_line(st->whole.layout, 0u, &ln) && ln.rtl;
    ends.left = rtl ? fade : still;   /* the end that it starts from is whole while it stands there */
    ends.right = rtl ? still : fade;
    lnv_canvas_push_edge_fade(t->canvas, lnv_rect(room.x, room.y - pad, room.w, room.h + 2.0f * pad), ends);
    t->tc = &st->whole;
    t->d.line_dx = NULL;
    for (i = 0u; i < 2u; ++i) {
        const float gone = off - (float)i * round_;
        t->origin.x = rtl ? room.x + room.w - tm.width + gone : room.x - gone;
        if (t->origin.x < room.x + room.w + pad && t->origin.x + tm.width > room.x - pad) lnv_wet_draw_text_(t, room, reveal, mode);
    }
    lnv_canvas_pop(t->canvas);
}

/* ---- Callbacks ---------------------------------------------------------------------------------- */

static LnvResult lnv_wet_init_(const LnvWidgetSelf *self)
{
    LnvUiEffectTextState_ *st = (LnvUiEffectTextState_ *)self->state;
    st->ui = self->ui;
    st->node = self->node;
    st->late.run = lnv_wet_late_;
    st->late.user = st;
    st->late.after_bindings = true;
    st->rest_ns = LNV_WET_REST_NS;
    return LNV_OK;
}

static void lnv_wet_fini_(const LnvWidgetSelf *self)
{
    LnvUiEffectTextState_ *st = (LnvUiEffectTextState_ *)self->state;
    lnv_ui_late_forget_(self->ui, &st->late);
    lnv_w_text_cache_fini_(self->ui, &st->whole);
}

static bool lnv_wet_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUiEffectTextState_ *st = (LnvUiEffectTextState_ *)self->state;
    if (event->type == LNV_UI_EVENT_POINTER_LEAVE && st->whole.layout != NULL) lnv_ui_late_(self->ui, &st->late);
    return false; /* Text sees it as well */
}

static void lnv_wet_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvUi *ui = self->ui;
    LnvUiEffectTextState_ *st = (LnvUiEffectTextState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, self->node);
    const LnvUiTextCache_ *tc = NULL;
    const LnvValue brush = n != NULL ? lnv_wet_prop_(ui, n, LNV_PROP_TEXT_PAINT) : lnv_value_float(0.0f);
    LnvPaint fill, outline, rest;
    LnvWetText_ t;
    LnvColor8 rest_color;
    LnvRect room;
    float reveal;
    uint32_t mode;
    bool fitted = false, clip;

    if (n == NULL || !lnv_wb_text_effect_view_(ui, n, &tc, &fitted) || tc->layout == NULL) return;
    room = lnv_w_content_rect_(n, bounds);
    if (room.w <= 0.0f || room.h <= 0.0f) return;

    memset(&t, 0, sizeof(t));
    t.ui = ui;
    t.canvas = canvas;
    t.tc = tc;
    t.origin = lnv_vec2(room.x, room.y);
    t.in.tc = tc;
    t.in.width = room.w;
    if (!fitted) {
        t.d.line_dx = lnv_w_text_line_dx_;
        t.d.line_user = &t.in;
    }
    if (!lnv_uidraw_value_to_paint_(&brush, &fill)) fill = lnv_paint_solid(lnv_w_effective_fg_(ui, n));
    t.fill = &fill;
    t.d.decoration_color = lnv_wet_color_(ui, n, LNV_PROP_TEXT_DECORATION_COLOR);
    outline = lnv_paint_solid(lnv_wet_color_(ui, n, LNV_PROP_TEXT_OUTLINE_COLOR));
    t.d.outline_width = lnv_wet_float_(ui, n, LNV_PROP_TEXT_OUTLINE_WIDTH);
    if (outline.color.a == 0u) t.d.outline_width = 0.0f;
    if (t.d.outline_width > 0.0f) t.d.outline = &outline;
    rest_color = lnv_wet_color_(ui, n, LNV_PROP_TEXT_REST_COLOR);
    rest = lnv_paint_solid(rest_color);
    if (rest_color.a != 0u) t.rest = &rest;
    reveal = fminf(lnv_wet_float_(ui, n, LNV_PROP_TEXT_REVEAL), 1.0f);
    mode = (uint32_t)lnv_wet_prop_(ui, n, LNV_PROP_TEXT_REVEAL_MODE).u.bits;

    if (lnv_wet_runs_(ui, n, st, room, tc, fitted)) {
        st->drawn = true;
        if (!st->late.waits && !lnv_wet_waits_(n)) lnv_ui_late_(ui, &st->late);
        lnv_wet_draw_running_(st, n, &t, room, reveal, mode);
        return;
    }
    clip = lnv_w_text_too_large_(ui, tc, room);
    if (clip) {
        const float more = t.d.outline_width, low = reveal < 1.0f && mode == LNV_PROP_TEXT_REVEAL_MODE_RISE ? 0.5f * tc->font_size : 0.0f;
        lnv_uidraw_push_clip_rect_(ui, canvas, lnv_rect(room.x - more, room.y - more, room.w + 2.0f * more, room.h + 2.0f * more + low));
    }
    lnv_wb_text_draw_sel_(ui, n, canvas, room);
    lnv_wet_draw_text_(&t, room, reveal, mode);
    if (clip) lnv_canvas_pop(canvas);
}

static const LnvWidgetCallbacks lnv_cb_effect_text_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks),
    lnv_wet_init_, lnv_wet_fini_, NULL, NULL, lnv_wet_draw_,
    lnv_wet_event_, NULL, NULL, NULL,
    NULL, NULL, NULL, NULL, NULL,
    NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
};

LnvResult lnv_ui_register_widget_effect_text(LnvUi *ui)
{
    LnvResult r;
    if (ui == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_ui_register_widget_text(ui);
    if (r != LNV_OK && r != LNV_ERR_ALREADY_EXISTS) return r;
    return lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_effect_text_, &lnv_cb_effect_text_,
                                             sizeof(LnvUiEffectTextState_), LNV_ALIGNOF(LnvUiEffectTextState_));
}
