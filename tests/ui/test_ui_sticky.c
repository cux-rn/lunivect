/*
 * Lunivect UI - Sticky positioning tests (T6-FX-10, RFC-0050):
 * Stage 1: ScrollView sticky/stickyOffset oracle, draw/hit-test/z-order + OOM fallback,
 *          lifecycle/reparent/hide/destroy/elastic/binding/non-animatable/moveMotion/no-relayout.
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"
#include "lnv_test.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#include "lunivect/ui_custom.h"
#include "ui_gpu.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* ---- Deterministic PRNG & Helpers ----------------------------------------------------------- */

static uint64_t st_rng_next_(uint64_t *s)
{
    uint64_t x = *s;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *s = x;
    return x;
}

static uint32_t st_rng_u32_(uint64_t *s, uint32_t lo, uint32_t hi)
{
    if (hi <= lo) return lo;
    return lo + (uint32_t)(st_rng_next_(s) % (uint64_t)(hi - lo + 1u));
}

static float st_clampf_(float v, float lo, float hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void st_frame_(LnvUi *ui, float w, float h, float scale, int64_t time_ns)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    fi.width = w;
    fi.height = h;
    fi.content_scale = scale;
    fi.time_ns = time_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
}

static void st_set_thickness_(LnvUi *ui, LnvNode node, LnvPropId prop, LnvThickness t)
{
    LnvValue v = lnv_value_thickness(t);
    LNV_CHECK_OK(lnv_node_set(ui, node, prop, &v));
}

/* ---- Minimal Data Model for Sticky Binding Test --------------------------------------------- */

typedef struct StModel_ {
    LnvModel base;
    uint32_t sticky_mode;
    float sticky_offset;
    LnvModelChangedFn cb_mode;
    void *user_mode;
    LnvModelChangedFn cb_off;
    void *user_off;
} StModel_;

static LnvResult st_model_get_(LnvModel *m, const char *path, LnvValue *out)
{
    StModel_ *sm = (StModel_ *)m;
    if (strcmp(path, "mode") == 0) {
        *out = lnv_value_enum(sm->sticky_mode);
        return LNV_OK;
    }
    if (strcmp(path, "off") == 0) {
        *out = lnv_value_float(sm->sticky_offset);
        return LNV_OK;
    }
    return LNV_ERR_NOT_FOUND;
}

static LnvResult st_model_set_(LnvModel *m, const char *path, const LnvValue *val)
{
    LNV_UNUSED(m);
    LNV_UNUSED(path);
    LNV_UNUSED(val);
    return LNV_ERR_UNSUPPORTED;
}

static LnvResult st_model_sub_(LnvModel *m, const char *path, LnvModelChangedFn fn, void *user, uint64_t *out_tok)
{
    StModel_ *sm = (StModel_ *)m;
    if (strcmp(path, "mode") == 0) {
        sm->cb_mode = fn;
        sm->user_mode = user;
        *out_tok = 1u;
        return LNV_OK;
    }
    if (strcmp(path, "off") == 0) {
        sm->cb_off = fn;
        sm->user_off = user;
        *out_tok = 2u;
        return LNV_OK;
    }
    return LNV_ERR_NOT_FOUND;
}

static void st_model_unsub_(LnvModel *m, uint64_t tok)
{
    StModel_ *sm = (StModel_ *)m;
    if (tok == 1u) { sm->cb_mode = NULL; sm->user_mode = NULL; }
    if (tok == 2u) { sm->cb_off = NULL; sm->user_off = NULL; }
}

static const LnvModelVtbl st_model_vtbl_ = {
    (uint32_t)sizeof(LnvModelVtbl),
    st_model_get_, st_model_set_, st_model_sub_, st_model_unsub_
};

/* ---- Custom Leaf Counter Widget (verifies RFC-0050 §2.5 no re-measure/re-arrange on scroll) - */

typedef struct StCountState_ {
    uint32_t measure_count;
    uint32_t arrange_count;
} StCountState_;

static LnvMeasureResult st_count_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    StCountState_ *st = (StCountState_ *)self->state;
    LnvMeasureResult m;
    if (st != NULL) st->measure_count++;
    m.size = lnv_vec2(fminf(80.0f, c.max_width), fminf(20.0f, c.max_height));
    m.baseline = NAN;
    return m;
}

static void st_count_arrange_(const LnvWidgetSelf *self, LnvRect content_rect)
{
    StCountState_ *st = (StCountState_ *)self->state;
    LNV_UNUSED(content_rect);
    if (st != NULL) st->arrange_count++;
}

/* ---- Software GPU Fixture for Draw / Pixel Readback Tests ----------------------------------- */

#define ST_RT_W 128u
#define ST_RT_H 128u
#define ST_RT_PITCH (ST_RT_W * 4u)

typedef struct StGpuFixture_ {
    LnvContext *ctx;
    LnvGpuDevice *dev;
    LnvRender2D *r2d;
    LnvUi *ui;
    LnvGpuTexture tex;
    LnvGpuBuffer rb;
    uint8_t *px;
    int64_t now_ns;
} StGpuFixture_;

static void st_gpu_open_(StGpuFixture_ *f)
{
    LnvGpuDeviceDesc gd = ui_test_gpu_desc();
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvValue bg;

    memset(f, 0, sizeof(*f));
    LNV_REQUIRE(lnv_context_create(NULL, &f->ctx) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_device_create(f->ctx, &gd, &f->dev) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_create(f->dev, NULL, &f->r2d) == LNV_OK);
    ud.render2d = f->r2d;
    LNV_REQUIRE(lnv_ui_create(f->ctx, &ud, &f->ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    bg = lnv_value_brush(lnv_paint_solid(lnv_color8(0u, 0u, 0u, 255u)));
    LNV_CHECK_OK(lnv_node_set(f->ui, lnv_ui_root(f->ui), LNV_PROP_BACKGROUND, &bg));

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = ST_RT_W; td.height = ST_RT_H;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(f->dev, &td, NULL, &f->tex) == LNV_OK);

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)ST_RT_PITCH * ST_RT_H;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(f->dev, &bd, NULL, &f->rb) == LNV_OK);

    f->px = (uint8_t *)malloc((size_t)ST_RT_PITCH * ST_RT_H);
    LNV_REQUIRE(f->px != NULL);
}

static void st_gpu_draw_(StGpuFixture_ *f)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    LnvRender2DTarget rt;
    LnvCanvas *canvas = NULL;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;

    f->now_ns += 16LL * LNV_NS_PER_MS;
    fi.width = (float)ST_RT_W;
    fi.height = (float)ST_RT_H;
    fi.time_ns = f->now_ns;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f->ui));

    LNV_REQUIRE(lnv_gpu_begin_frame(f->dev, NULL) == LNV_OK);
    memset(&rt, 0, sizeof(rt));
    rt.size = (uint32_t)sizeof(rt);
    rt.texture = f->tex;
    rt.load = LNV_GPU_LOAD_CLEAR;
    rt.clear_color = lnv_color8(0u, 0u, 0u, 255u);
    rt.content_scale = 1.0f;
    rt.time_ns = f->now_ns;
    LNV_REQUIRE(lnv_render2d_begin(f->r2d, &rt, &canvas) == LNV_OK);
    LNV_CHECK_OK(lnv_ui_draw(f->ui, canvas));
    LNV_CHECK_OK(lnv_render2d_end(f->r2d, canvas, NULL));

    memset(&reg, 0, sizeof(reg));
    reg.width = ST_RT_W; reg.height = ST_RT_H;
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f->dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, f->tex, &reg, f->rb, 0u, ST_RT_PITCH);
    LNV_REQUIRE(lnv_gpu_submit(f->dev, cmd) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(f->dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(f->dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_buffer_read(f->dev, f->rb, 0u, f->px, (uint64_t)ST_RT_PITCH * ST_RT_H) == LNV_OK);
}

static LnvColor8 st_gpu_px_(const StGpuFixture_ *f, uint32_t x, uint32_t y)
{
    const uint8_t *p = f->px + (size_t)y * ST_RT_PITCH + (size_t)x * 4u;
    return lnv_color8(p[0], p[1], p[2], p[3]);
}

static void st_gpu_close_(StGpuFixture_ *f)
{
    free(f->px);
    lnv_gpu_buffer_destroy(f->dev, f->rb);
    lnv_gpu_texture_destroy(f->dev, f->tex);
    lnv_ui_destroy(f->ui);
    lnv_render2d_destroy(f->r2d);
    lnv_gpu_device_destroy(f->dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(f->ctx), 0u);
    lnv_context_destroy(f->ctx);
}

/* ---- Test 1: Randomized Tree vs Hand-Written RFC-0050 §2 Rule 2 Oracle ---------------------- */

#define ST_MAX_REC 96u

typedef struct StNodeRec_ {
    LnvNode a;              /* sticky UI */
    LnvNode b;              /* plain UI (no sticky anywhere) */
    int parent_idx;         /* -1 for ScrollView itself */
    uint32_t depth;
    uint32_t sticky_mode;   /* 0=none, 1=top, 2=bottom */
    float sticky_offset;
    float pad_top;
    float pad_bottom;
    float brd_top;
    float brd_bottom;
    bool in_barrier;        /* separated from ScrollView by another scrolling widget */
    float oracle_shift;
} StNodeRec_;

static void st_add_twin_panel_(LnvUi *ua, LnvUi *ub, StNodeRec_ *recs, uint32_t *count,
                               int p_idx, uint32_t depth, LnvWidgetClassId cls,
                               float w, float h, LnvThickness pad, LnvThickness brd, LnvThickness mar,
                               uint32_t sticky_mode, float sticky_off, bool in_barrier, int *out_idx)
{
    LnvNode na = {0u}, nb = {0u};
    StNodeRec_ *rec;
    uint32_t idx = *count;
    LNV_REQUIRE(idx < ST_MAX_REC);
    LNV_REQUIRE(lnv_node_create(ua, cls, &na) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ub, cls, &nb) == LNV_OK);
    if (w > 0.0f) {
        LNV_CHECK_OK(lnv_node_set_length(ua, na, LNV_PROP_WIDTH, lnv_length_dp(w)));
        LNV_CHECK_OK(lnv_node_set_length(ub, nb, LNV_PROP_WIDTH, lnv_length_dp(w)));
    }
    if (h > 0.0f) {
        LNV_CHECK_OK(lnv_node_set_length(ua, na, LNV_PROP_HEIGHT, lnv_length_dp(h)));
        LNV_CHECK_OK(lnv_node_set_length(ub, nb, LNV_PROP_HEIGHT, lnv_length_dp(h)));
    }
    st_set_thickness_(ua, na, LNV_PROP_PADDING, pad);
    st_set_thickness_(ub, nb, LNV_PROP_PADDING, pad);
    st_set_thickness_(ua, na, LNV_PROP_BORDER_THICKNESS, brd);
    st_set_thickness_(ub, nb, LNV_PROP_BORDER_THICKNESS, brd);
    st_set_thickness_(ua, na, LNV_PROP_MARGIN, mar);
    st_set_thickness_(ub, nb, LNV_PROP_MARGIN, mar);
    if (sticky_mode != LNV_PROP_STICKY_NONE) {
        LNV_CHECK_OK(lnv_node_set_enum(ua, na, LNV_PROP_STICKY, sticky_mode));
        LNV_CHECK_OK(lnv_node_set_float(ua, na, LNV_PROP_STICKY_OFFSET, sticky_off));
    }
    LNV_CHECK_OK(lnv_node_append(ua, recs[p_idx].a, na));
    LNV_CHECK_OK(lnv_node_append(ub, recs[p_idx].b, nb));

    rec = &recs[idx];
    memset(rec, 0, sizeof(*rec));
    rec->a = na;
    rec->b = nb;
    rec->parent_idx = p_idx;
    rec->depth = depth;
    rec->sticky_mode = sticky_mode;
    rec->sticky_offset = sticky_off;
    rec->pad_top = pad.top;
    rec->pad_bottom = pad.bottom;
    rec->brd_top = brd.top;
    rec->brd_bottom = brd.bottom;
    rec->in_barrier = in_barrier;
    *count = idx + 1u;
    if (out_idx != NULL) *out_idx = (int)idx;
}

static void test_sticky_random_oracle(void)
{
    static const float k_scales[4] = {1.0f, 1.25f, 1.5f, 2.0f};
    uint64_t rng = 0x571C4E0123456789ULL;
    uint32_t trial;

    for (trial = 0u; trial < 24u; ++trial) {
        LnvContext *ctx = NULL;
        LnvUi *ua = NULL, *ub = NULL;
        StNodeRec_ recs[ST_MAX_REC];
        uint32_t count = 0u;
        float scale = k_scales[st_rng_u32_(&rng, 0u, 3u)];
        bool rtl = st_rng_u32_(&rng, 0u, 1u) != 0u;
        uint32_t bar_style = st_rng_u32_(&rng, 0u, 1u) ? LNV_PROP_SCROLL_BAR_STYLE_OVERLAY : LNV_PROP_SCROLL_BAR_STYLE_CLASSIC;
        uint32_t sx = st_rng_u32_(&rng, 0u, 2u);
        uint32_t sy = (trial % 6u == 5u) ? LNV_PROP_SCROLL_Y_NONE : st_rng_u32_(&rng, 1u, 2u);
        float sv_w = (float)st_rng_u32_(&rng, 180u, 300u);
        float sv_h = (float)st_rng_u32_(&rng, 140u, 240u);
        LnvThickness sv_pad = lnv_thickness((float)st_rng_u32_(&rng, 0u, 8u), (float)st_rng_u32_(&rng, 0u, 10u),
                                            (float)st_rng_u32_(&rng, 0u, 8u), (float)st_rng_u32_(&rng, 0u, 10u));
        LnvThickness sv_brd = lnv_thickness((float)st_rng_u32_(&rng, 0u, 3u), (float)st_rng_u32_(&rng, 0u, 3u),
                                            (float)st_rng_u32_(&rng, 0u, 3u), (float)st_rng_u32_(&rng, 0u, 3u));
        LnvThickness sv_ins = lnv_thickness((float)st_rng_u32_(&rng, 0u, 12u), (float)st_rng_u32_(&rng, 0u, 20u),
                                            (float)st_rng_u32_(&rng, 0u, 12u), (float)st_rng_u32_(&rng, 0u, 20u));
        LnvNode sva = {0u}, svb = {0u};
        int col_idx = 0;
        uint32_t sec, secs, step;

        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ua) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ub) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ua, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ub, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_widget_scroll_area(ua) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_widget_scroll_area(ub) == LNV_OK);

        if (rtl) {
            LNV_CHECK_OK(lnv_node_set_enum(ua, lnv_ui_root(ua), LNV_PROP_DIRECTION, 2u));
            LNV_CHECK_OK(lnv_node_set_enum(ub, lnv_ui_root(ub), LNV_PROP_DIRECTION, 2u));
        }

        LNV_REQUIRE(lnv_node_create(ua, LNV_WIDGET_SCROLL_VIEW, &sva) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ub, LNV_WIDGET_SCROLL_VIEW, &svb) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ua, sva, LNV_PROP_WIDTH, lnv_length_dp(sv_w)));
        LNV_CHECK_OK(lnv_node_set_length(ub, svb, LNV_PROP_WIDTH, lnv_length_dp(sv_w)));
        LNV_CHECK_OK(lnv_node_set_length(ua, sva, LNV_PROP_HEIGHT, lnv_length_dp(sv_h)));
        LNV_CHECK_OK(lnv_node_set_length(ub, svb, LNV_PROP_HEIGHT, lnv_length_dp(sv_h)));
        LNV_CHECK_OK(lnv_node_set_enum(ua, sva, LNV_PROP_SCROLL_X, sx));
        LNV_CHECK_OK(lnv_node_set_enum(ub, svb, LNV_PROP_SCROLL_X, sx));
        LNV_CHECK_OK(lnv_node_set_enum(ua, sva, LNV_PROP_SCROLL_Y, sy));
        LNV_CHECK_OK(lnv_node_set_enum(ub, svb, LNV_PROP_SCROLL_Y, sy));
        LNV_CHECK_OK(lnv_node_set_enum(ua, sva, LNV_PROP_SCROLL_BAR_STYLE, bar_style));
        LNV_CHECK_OK(lnv_node_set_enum(ub, svb, LNV_PROP_SCROLL_BAR_STYLE, bar_style));
        st_set_thickness_(ua, sva, LNV_PROP_PADDING, sv_pad);
        st_set_thickness_(ub, svb, LNV_PROP_PADDING, sv_pad);
        st_set_thickness_(ua, sva, LNV_PROP_BORDER_THICKNESS, sv_brd);
        st_set_thickness_(ub, svb, LNV_PROP_BORDER_THICKNESS, sv_brd);
        st_set_thickness_(ua, sva, LNV_PROP_CONTENT_INSETS, sv_ins);
        st_set_thickness_(ub, svb, LNV_PROP_CONTENT_INSETS, sv_ins);
        LNV_CHECK_OK(lnv_node_append(ua, lnv_ui_root(ua), sva));
        LNV_CHECK_OK(lnv_node_append(ub, lnv_ui_root(ub), svb));

        memset(&recs[0], 0, sizeof(recs[0]));
        recs[0].a = sva;
        recs[0].b = svb;
        recs[0].parent_idx = -1;
        recs[0].depth = 0u;
        recs[0].pad_top = sv_pad.top;
        recs[0].pad_bottom = sv_pad.bottom;
        recs[0].brd_top = sv_brd.top;
        recs[0].brd_bottom = sv_brd.bottom;
        count = 1u;

        /* Level 1: outer Column inside ScrollView. */
        st_add_twin_panel_(ua, ub, recs, &count, 0, 1u, LNV_WIDGET_COLUMN,
                           (sx != LNV_PROP_SCROLL_X_NONE) ? (sv_w + 80.0f) : 0.0f, 0.0f,
                           lnv_thickness(4.0f, (float)st_rng_u32_(&rng, 0u, 10u), 4.0f, (float)st_rng_u32_(&rng, 0u, 10u)),
                           lnv_thickness_all(0.0f), lnv_thickness_all(0.0f),
                           LNV_PROP_STICKY_NONE, 0.0f, false, &col_idx);

        /* Direct top-level sticky banner on outer Column (stays stuck through entire ScrollView). */
        if (st_rng_u32_(&rng, 0u, 1u) != 0u) {
            st_add_twin_panel_(ua, ub, recs, &count, col_idx, 2u, LNV_WIDGET_PANEL,
                               0.0f, (float)st_rng_u32_(&rng, 18u, 30u),
                               lnv_thickness_all(0.0f), lnv_thickness_all(0.0f),
                               lnv_thickness(0.0f, (float)st_rng_u32_(&rng, 0u, 6u), 0.0f, 0.0f),
                               LNV_PROP_STICKY_TOP, (float)st_rng_u32_(&rng, 0u, 12u), false, NULL);
        }

        /* 2..4 sections (depths 2..4) with random top/bottom headers, tall-header overflow, and inner ScrollArea barrier. */
        secs = st_rng_u32_(&rng, 2u, 4u);
        for (sec = 0u; sec < secs; ++sec) {
            int sec_idx = 0;
            bool cramped = (sec == 1u && (trial % 3u == 0u));
            LnvThickness sp = lnv_thickness(2.0f, (float)st_rng_u32_(&rng, 0u, 10u), 2.0f, (float)st_rng_u32_(&rng, 0u, 12u));
            LnvThickness sb = lnv_thickness_all((float)st_rng_u32_(&rng, 0u, 3u));
            st_add_twin_panel_(ua, ub, recs, &count, col_idx, 2u, LNV_WIDGET_COLUMN,
                               0.0f, cramped ? 28.0f : 0.0f, sp, sb,
                               lnv_thickness(0.0f, 0.0f, 0.0f, (float)st_rng_u32_(&rng, 0u, 8u)),
                               LNV_PROP_STICKY_NONE, 0.0f, false, &sec_idx);

            /* Top sticky header (or taller-than-parent when cramped). */
            st_add_twin_panel_(ua, ub, recs, &count, sec_idx, 3u, LNV_WIDGET_PANEL,
                               0.0f, cramped ? 50.0f : (float)st_rng_u32_(&rng, 16u, 32u),
                               lnv_thickness_all(0.0f), lnv_thickness_all(0.0f),
                               lnv_thickness(0.0f, (float)st_rng_u32_(&rng, 0u, 4u), 0.0f, (float)st_rng_u32_(&rng, 0u, 4u)),
                               LNV_PROP_STICKY_TOP, (float)st_rng_u32_(&rng, 0u, 24u), false, NULL);

            if (!cramped) {
                /* Optional depth-4 nested group with its own sticky header. */
                if (st_rng_u32_(&rng, 0u, 1u) != 0u && count + 4u < ST_MAX_REC) {
                    int sub_idx = 0;
                    st_add_twin_panel_(ua, ub, recs, &count, sec_idx, 3u, LNV_WIDGET_COLUMN,
                                       0.0f, 0.0f, lnv_thickness(0.0f, 4.0f, 0.0f, 6.0f),
                                       lnv_thickness_all(1.0f), lnv_thickness_all(0.0f),
                                       st_rng_u32_(&rng, 0u, 2u), (float)st_rng_u32_(&rng, 0u, 9u), false, &sub_idx);
                    st_add_twin_panel_(ua, ub, recs, &count, sub_idx, 4u, LNV_WIDGET_PANEL,
                                       0.0f, (float)st_rng_u32_(&rng, 14u, 24u),
                                       lnv_thickness_all(0.0f), lnv_thickness_all(0.0f), lnv_thickness_all(0.0f),
                                       LNV_PROP_STICKY_TOP, 0.5f * (float)st_rng_u32_(&rng, 0u, 32u), false, NULL);
                    st_add_twin_panel_(ua, ub, recs, &count, sub_idx, 4u, LNV_WIDGET_PANEL,
                                       0.0f, (float)st_rng_u32_(&rng, 60u, 140u),
                                       lnv_thickness_all(0.0f), lnv_thickness_all(0.0f), lnv_thickness_all(0.0f),
                                       LNV_PROP_STICKY_NONE, 0.0f, false, NULL);
                }

                /* Body content. */
                st_add_twin_panel_(ua, ub, recs, &count, sec_idx, 3u, LNV_WIDGET_PANEL,
                                   0.0f, (float)st_rng_u32_(&rng, 90u, 220u),
                                   lnv_thickness_all(0.0f), lnv_thickness_all(0.0f), lnv_thickness_all(0.0f),
                                   LNV_PROP_STICKY_NONE, 0.0f, false, NULL);

                /* Optional bottom-sticky footer inside section. */
                if (st_rng_u32_(&rng, 0u, 1u) != 0u && count + 1u < ST_MAX_REC) {
                    st_add_twin_panel_(ua, ub, recs, &count, sec_idx, 3u, LNV_WIDGET_PANEL,
                                       0.0f, (float)st_rng_u32_(&rng, 18u, 30u),
                                       lnv_thickness_all(0.0f), lnv_thickness_all(0.0f),
                                       lnv_thickness(0.0f, 0.0f, 0.0f, (float)st_rng_u32_(&rng, 0u, 4u)),
                                       LNV_PROP_STICKY_BOTTOM, (float)st_rng_u32_(&rng, 0u, 20u), false, NULL);
                }
            }
        }

        /* Inner horizontal-only ScrollView barrier: sticky child inside it must NOT stick to outer ScrollView (Rule 1). */
        if (count + 3u < ST_MAX_REC) {
            int sa_idx = 0;
            st_add_twin_panel_(ua, ub, recs, &count, col_idx, 2u, LNV_WIDGET_SCROLL_VIEW,
                               0.0f, 90.0f, lnv_thickness_all(0.0f), lnv_thickness_all(0.0f), lnv_thickness_all(0.0f),
                               LNV_PROP_STICKY_NONE, 0.0f, true, &sa_idx);
            LNV_CHECK_OK(lnv_node_set_enum(ua, recs[sa_idx].a, LNV_PROP_SCROLL_Y, LNV_PROP_SCROLL_Y_NONE));
            LNV_CHECK_OK(lnv_node_set_enum(ub, recs[sa_idx].b, LNV_PROP_SCROLL_Y, LNV_PROP_SCROLL_Y_NONE));
            LNV_CHECK_OK(lnv_node_set_enum(ua, recs[sa_idx].a, LNV_PROP_SCROLL_X, LNV_PROP_SCROLL_X_AUTO));
            LNV_CHECK_OK(lnv_node_set_enum(ub, recs[sa_idx].b, LNV_PROP_SCROLL_X, LNV_PROP_SCROLL_X_AUTO));
            st_add_twin_panel_(ua, ub, recs, &count, sa_idx, 3u, LNV_WIDGET_PANEL,
                               0.0f, 24.0f, lnv_thickness_all(0.0f), lnv_thickness_all(0.0f), lnv_thickness_all(0.0f),
                               LNV_PROP_STICKY_TOP, 0.0f, true, NULL);
        }

        /* Initial layout to discover content height, then sweep 10 scroll offsets (+ mid-trial resize). */
        st_frame_(ua, sv_w + 40.0f, sv_h + 40.0f, scale, 100LL * LNV_NS_PER_MS);
        st_frame_(ub, sv_w + 40.0f, sv_h + 40.0f, scale, 100LL * LNV_NS_PER_MS);

        for (step = 0u; step < 10u; ++step) {
            const LnvUiNode_ *sv_bn = lnv_ui_get_node_(ub, svb);
            const LnvUiClassEntry_ *sv_cls = lnv_uireg_class_by_slot_(ub, sv_bn->class_slot);
            LnvUiScrollRange_ sr;
            LnvUiScrollBars_ sb;
            float max_y = 0.0f, max_x = 0.0f;
            float oy, ox;
            LnvRect sv_wb;
            float view_top, view_bottom;
            uint32_t k, d;

            memset(&sr, 0, sizeof(sr));
            sv_cls->hooks->scroll_range(ub, sv_bn, &sr);
            max_x = (float)(sr.back[0] + sr.forward[0]);
            max_y = (float)(sr.back[1] + sr.forward[1]);
            oy = (step == 0u) ? 0.0f : (step == 9u ? max_y : (max_y * (float)st_rng_u32_(&rng, 0u, 1000u) / 1000.0f));
            ox = (sx != LNV_PROP_SCROLL_X_NONE && max_x > 0.0f)
                     ? (max_x * (float)st_rng_u32_(&rng, 0u, 100u) / 100.0f) : 0.0f;

            if (step == 5u) {
                sv_h = (float)st_rng_u32_(&rng, 120u, 220u);
                LNV_CHECK_OK(lnv_node_set_length(ua, sva, LNV_PROP_HEIGHT, lnv_length_dp(sv_h)));
                LNV_CHECK_OK(lnv_node_set_length(ub, svb, LNV_PROP_HEIGHT, lnv_length_dp(sv_h)));
            }

            LNV_CHECK_OK(lnv_scroll_view_scroll_to(ua, sva, lnv_vec2(ox, oy), false));
            LNV_CHECK_OK(lnv_scroll_view_scroll_to(ub, svb, lnv_vec2(ox, oy), false));
            st_frame_(ua, sv_w + 40.0f, sv_h + 40.0f, scale, (int64_t)(200u + step * 16u) * LNV_NS_PER_MS);
            st_frame_(ub, sv_w + 40.0f, sv_h + 40.0f, scale, (int64_t)(200u + step * 16u) * LNV_NS_PER_MS);

            sv_bn = lnv_ui_get_node_(ub, svb);
            sv_cls = lnv_uireg_class_by_slot_(ub, sv_bn->class_slot);
            memset(&sb, 0, sizeof(sb));
            sv_cls->hooks->scroll_bars(ub, sv_bn, &sb);
            sv_wb = lnv_node_window_bounds(ub, svb);
            view_top = sv_wb.y + recs[0].pad_top + lnv_uilay_snap_border_(recs[0].brd_top, scale) + sv_ins.top;
            view_bottom = view_top + (float)sb.view[1];

            /* Compute independent oracle shifts in ascending depth order. */
            for (k = 0u; k < count; ++k) recs[k].oracle_shift = 0.0f;
            for (d = 1u; d <= 4u; ++d) {
                for (k = 1u; k < count; ++k) {
                    float anc_shift = 0.0f;
                    int p;
                    if (recs[k].depth != d) continue;
                    for (p = recs[k].parent_idx; p > 0; p = recs[p].parent_idx) {
                        anc_shift += recs[p].oracle_shift;
                    }
                    if (recs[k].sticky_mode != LNV_PROP_STICKY_NONE && !recs[k].in_barrier && sy != LNV_PROP_SCROLL_Y_NONE) {
                        LnvRect owb = lnv_node_window_bounds(ub, recs[k].b);
                        LnvRect pwb = lnv_node_window_bounds(ub, recs[recs[k].parent_idx].b);
                        float orig_top = owb.y + anc_shift;
                        float orig_bot = orig_top + owb.h;
                        float p_top = pwb.y + anc_shift + recs[recs[k].parent_idx].pad_top +
                                      lnv_uilay_snap_border_(recs[recs[k].parent_idx].brd_top, scale);
                        float p_bot = pwb.y + anc_shift + pwb.h - recs[recs[k].parent_idx].pad_bottom -
                                      lnv_uilay_snap_border_(recs[recs[k].parent_idx].brd_bottom, scale);
                        if (recs[k].sticky_mode == LNV_PROP_STICKY_TOP) {
                            float line = view_top + recs[k].sticky_offset;
                            float max_s = p_bot - orig_bot;
                            recs[k].oracle_shift = (max_s > 0.0f) ? st_clampf_(line - orig_top, 0.0f, max_s) : 0.0f;
                        } else if (recs[k].sticky_mode == LNV_PROP_STICKY_BOTTOM) {
                            float line = view_bottom - recs[k].sticky_offset;
                            float max_up = orig_top - p_top;
                            recs[k].oracle_shift = (max_up > 0.0f) ? -st_clampf_(orig_bot - line, 0.0f, max_up) : 0.0f;
                        }
                        recs[k].oracle_shift = lnv_lay_snap_edge_(recs[k].oracle_shift, scale);   /* whole pixels */
                    }
                }
            }

            /* Compare EVERY node (non-sticky identical; sticky matches oracle within 1e-3 DIP). */
            for (k = 1u; k < count; ++k) {
                LnvRect ba = lnv_node_bounds(ua, recs[k].a);
                LnvRect bb = lnv_node_bounds(ub, recs[k].b);
                float got_shift = ba.y - bb.y;
                LNV_CHECK(fabsf(ba.x - bb.x) < 1e-3f);
                LNV_CHECK(fabsf(ba.w - bb.w) < 1e-3f);
                LNV_CHECK(fabsf(ba.h - bb.h) < 1e-3f);
                LNV_CHECK(fabsf(got_shift - recs[k].oracle_shift) < 1e-3f);

                /* Check semantic bounds match shifted window bounds on a sample of sticky nodes. */
                if (recs[k].sticky_mode != LNV_PROP_STICKY_NONE && !recs[k].in_barrier) {
                    LnvRect wba = lnv_node_window_bounds(ua, recs[k].a);
                    LnvSemanticId sid;
                    LnvSemanticInfo si;
                    sid.node = recs[k].a;
                    sid.sub_id = 0u;
                    sid.reserved = 0u;
                    memset(&si, 0, sizeof(si));
                    si.size = (uint32_t)sizeof(si);
                    LNV_CHECK_OK(lnv_ui_semantic_info(ua, sid, &si));
                    LNV_CHECK(fabsf(si.bounds_dip.y - wba.y) < 1e-3f);
                }
            }
        }

        lnv_ui_destroy(ua);
        lnv_ui_destroy(ub);
        lnv_context_destroy(ctx);
    }
}

/* ---- Test 2: Draw Order, Hit-Test Priority, zIndex Precedence, and OOM Z-Scan Fallback ------ */

static void test_sticky_draw_hit_zorder_and_oom(void)
{
    StGpuFixture_ f;
    LnvNode sv = {0u}, col = {0u}, sec1 = {0u}, hdr1 = {0u}, body1 = {0u}, over_z = {0u};
    LnvNode sec2 = {0u}, hdr2 = {0u}, body2 = {0u};
    LnvValue v_red, v_green, v_blue, v_yellow;
    LnvColor8 px;
    LnvNode hit;

    st_gpu_open_(&f);
    v_red = lnv_value_brush(lnv_paint_solid(lnv_color8(240u, 20u, 20u, 255u)));
    v_green = lnv_value_brush(lnv_paint_solid(lnv_color8(20u, 220u, 20u, 255u)));
    v_blue = lnv_value_brush(lnv_paint_solid(lnv_color8(20u, 60u, 240u, 255u)));
    v_yellow = lnv_value_brush(lnv_paint_solid(lnv_color8(240u, 230u, 20u, 255u)));

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_SCROLL_VIEW, &sv) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &sec1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &hdr1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &body1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &over_z) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &sec2) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &hdr2) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &body2) == LNV_OK);

    LNV_CHECK_OK(lnv_node_set_length(f.ui, sv, LNV_PROP_WIDTH, lnv_length_dp(128.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, sv, LNV_PROP_HEIGHT, lnv_length_dp(128.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, sv, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_OVERLAY));

    LNV_CHECK_OK(lnv_node_set_length(f.ui, hdr1, LNV_PROP_HEIGHT, lnv_length_dp(24.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, hdr1, LNV_PROP_STICKY, LNV_PROP_STICKY_TOP));
    LNV_CHECK_OK(lnv_node_set(f.ui, hdr1, LNV_PROP_BACKGROUND, &v_red));

    LNV_CHECK_OK(lnv_node_set_length(f.ui, body1, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set(f.ui, body1, LNV_PROP_BACKGROUND, &v_green));

    /* Sibling after body1 with zIndex = 1: when scrolled under hdr1 (zIndex 0, stuck), zIndex 1 wins! */
    LNV_CHECK_OK(lnv_node_set_length(f.ui, over_z, LNV_PROP_HEIGHT, lnv_length_dp(60.0f)));
    LNV_CHECK_OK(lnv_node_set_int(f.ui, over_z, LNV_PROP_Z_INDEX, 1));
    LNV_CHECK_OK(lnv_node_set(f.ui, over_z, LNV_PROP_BACKGROUND, &v_yellow));

    LNV_CHECK_OK(lnv_node_set_length(f.ui, hdr2, LNV_PROP_HEIGHT, lnv_length_dp(24.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, hdr2, LNV_PROP_STICKY, LNV_PROP_STICKY_TOP));
    LNV_CHECK_OK(lnv_node_set(f.ui, hdr2, LNV_PROP_BACKGROUND, &v_blue));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, body2, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set(f.ui, body2, LNV_PROP_BACKGROUND, &v_green));

    LNV_CHECK_OK(lnv_node_append(f.ui, sec1, hdr1));
    LNV_CHECK_OK(lnv_node_append(f.ui, sec1, body1));
    LNV_CHECK_OK(lnv_node_append(f.ui, sec1, over_z));
    LNV_CHECK_OK(lnv_node_append(f.ui, sec2, hdr2));
    LNV_CHECK_OK(lnv_node_append(f.ui, sec2, body2));
    LNV_CHECK_OK(lnv_node_append(f.ui, col, sec1));
    LNV_CHECK_OK(lnv_node_append(f.ui, col, sec2));
    LNV_CHECK_OK(lnv_node_append(f.ui, sv, col));
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), sv));

    st_gpu_draw_(&f);

    /* Scroll 50 dp: hdr1 (red, stuck) sits over body1 (green). Must draw RED and hit hdr1. */
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(f.ui, sv, lnv_vec2(0.0f, 50.0f), false));
    st_gpu_draw_(&f);
    px = st_gpu_px_(&f, 40u, 12u);
    LNV_CHECK(px.r > 200u && px.g < 60u);
    hit = lnv_ui_hit_test(f.ui, lnv_vec2(40.0f, 12.0f));
    LNV_CHECK_EQ_U64(hit.id, hdr1.id);
    /* Below hdr1 (y = 40) hits body1 (green). */
    px = st_gpu_px_(&f, 40u, 40u);
    LNV_CHECK(px.g > 180u && px.r < 60u);
    hit = lnv_ui_hit_test(f.ui, lnv_vec2(40.0f, 40.0f));
    LNV_CHECK_EQ_U64(hit.id, body1.id);

    /* Scroll 130 dp: over_z (zIndex=1, yellow, at sec1 y=124..184) overlaps hdr1 (zIndex=0, stuck at 130..154).
     * Higher zIndex must win both draw and hit-test (RFC-0050 §2.4). */
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(f.ui, sv, lnv_vec2(0.0f, 130.0f), false));
    st_gpu_draw_(&f);
    px = st_gpu_px_(&f, 40u, 12u);
    LNV_CHECK(px.r > 200u && px.g > 190u && px.b < 60u);
    hit = lnv_ui_hit_test(f.ui, lnv_vec2(40.0f, 12.0f));
    LNV_CHECK_EQ_U64(hit.id, over_z.id);

    /* Scroll 200 dp: sec1 (height 184) is completely scrolled past; hdr2 (blue) is now stuck at top. */
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(f.ui, sv, lnv_vec2(0.0f, 200.0f), false));
    st_gpu_draw_(&f);
    px = st_gpu_px_(&f, 40u, 12u);
    LNV_CHECK(px.b > 200u && px.r < 60u);
    hit = lnv_ui_hit_test(f.ui, lnv_vec2(40.0f, 12.0f));
    LNV_CHECK_EQ_U64(hit.id, hdr2.id);

    /* OOM z-order fallback check: exercise lnv_uiev_next_zchild_ directly on sec1 at scroll=50 (hdr1 stuck, over_z z=1). */
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(f.ui, sv, lnv_vec2(0.0f, 50.0f), false));
    st_gpu_draw_(&f);
    {
        const LnvUiNode_ *sec1_n = lnv_ui_get_node_(f.ui, sec1);
        const LnvUiNode_ *cn;
        bool has_prev = false;
        int64_t prev_z = 0, cur_z = 0;
        uint32_t prev_doc = 0u, cur_doc = 0u;
        LnvNode asc[3];
        uint32_t cnt = 0u;
        memset(asc, 0, sizeof(asc));
        while ((cn = lnv_uiev_next_zchild_(f.ui, sec1_n, false, has_prev, prev_z, prev_doc, &cur_z, &cur_doc)) != NULL) {
            has_prev = true;
            prev_z = cur_z;
            prev_doc = cur_doc;
            if (cnt < 3u) asc[cnt] = cn->self_handle;
            cnt++;
        }
        /* Ascending draw order: body1 (z=0, unstuck), hdr1 (z=0, stuck), over_z (z=1). */
        LNV_CHECK_EQ_U64(cnt, 3u);
        LNV_CHECK_EQ_U64(asc[0].id, body1.id);
        LNV_CHECK_EQ_U64(asc[1].id, hdr1.id);
        LNV_CHECK_EQ_U64(asc[2].id, over_z.id);
    }

    st_gpu_close_(&f);
}

/* ---- Test 3: Lifecycle, Reparent, Hide, Destroy, Binding, Non-Animatable, MoveMotion, No-Relayout */

static void test_sticky_lifecycle_elastic_binding_and_motion(void)
{
    LnvTrackingAllocator track;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode sv = {0u}, sv2 = {0u}, col = {0u}, sec = {0u}, hdr = {0u}, leaf = {0u}, body = {0u}, outer = {0u};
    LnvWidgetClassId count_cls = 0u;
    LnvWidgetClassDesc cdesc;
    LnvWidgetCallbacks ccb;
    StCountState_ *leaf_st = NULL;
    StModel_ model;
    LnvBindingDesc bd;
    LnvAnimDesc ad;
    LnvAnim ah;
    LnvRect b0, b1;
    LnvAllocStats st;

    LNV_REQUIRE(lnv_tracking_allocator_init(&track, NULL) == LNV_OK);
    cd.allocator = &track.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_ui_enable_motion(ui) == LNV_OK);

    /* Register custom counting leaf widget to verify Rule 5 (no re-measure / re-arrange on scroll). */
    ccb = lnv_widget_callbacks_init();
    ccb.measure = st_count_measure_;
    ccb.arrange = st_count_arrange_;
    cdesc = lnv_widget_class_desc_default();
    cdesc.name = "StickyCountLeaf";
    cdesc.base = "Control";
    cdesc.state_size = sizeof(StCountState_);
    cdesc.state_align = LNV_ALIGNOF(StCountState_);
    cdesc.callbacks = &ccb;
    LNV_REQUIRE(lnv_ui_register_widget(ui, &cdesc, &count_cls) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &sv) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &sec) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &hdr) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, count_cls, &leaf) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &body) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &outer) == LNV_OK);

    LNV_CHECK_OK(lnv_node_set_length(ui, sv, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sv, LNV_PROP_HEIGHT, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, hdr, LNV_PROP_HEIGHT, lnv_length_dp(24.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(ui, hdr, LNV_PROP_STICKY, LNV_PROP_STICKY_TOP));
    LNV_CHECK_OK(lnv_node_set_bool(ui, hdr, LNV_PROP_MOVE_MOTION, true));
    LNV_CHECK_OK(lnv_node_set_length(ui, body, LNV_PROP_HEIGHT, lnv_length_dp(400.0f)));

    LNV_CHECK_OK(lnv_node_append(ui, hdr, leaf));
    LNV_CHECK_OK(lnv_node_append(ui, sec, hdr));
    LNV_CHECK_OK(lnv_node_append(ui, sec, body));
    LNV_CHECK_OK(lnv_node_append(ui, col, sec));
    LNV_CHECK_OK(lnv_node_append(ui, sv, col));
    LNV_CHECK_OK(lnv_node_append(ui, outer, sv));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), outer));

    /* Rule 9: sticky and stickyOffset cannot be animated. */
    ad = lnv_anim_desc_default();
    ad.to.type = LNV_ANIM_VALUE_FLOAT;
    ad.to.v.f32 = 20.0f;
    ad.duration_ns = 200LL * LNV_NS_PER_MS;
    LNV_CHECK_EQ_INT(lnv_node_animate(ui, hdr, LNV_PROP_STICKY_OFFSET, &ad, &ah), LNV_ERR_INVALID_ARGUMENT);
    ad.to.v.f32 = 2.0f;
    LNV_CHECK_EQ_INT(lnv_node_animate(ui, hdr, LNV_PROP_STICKY, &ad, &ah), LNV_ERR_INVALID_ARGUMENT);

    st_frame_(ui, 240.0f, 300.0f, 1.0f, 100LL * LNV_NS_PER_MS);
    leaf_st = (StCountState_ *)lnv_ui_get_node_(ui, leaf)->widget_state;
    {
        uint32_t m0 = leaf_st->measure_count;
        uint32_t a0 = leaf_st->arrange_count;
        const LnvUiNode_ *hn;
        LnvRect drawn;
        /* Scroll to 80 dp: hdr sticks at y=80 inside sec. */
        LNV_CHECK_OK(lnv_scroll_view_scroll_to(ui, sv, lnv_vec2(0.0f, 80.0f), false));
        st_frame_(ui, 240.0f, 300.0f, 1.0f, 116LL * LNV_NS_PER_MS);
        b1 = lnv_node_bounds(ui, hdr);
        LNV_CHECK(fabsf(b1.y - 80.0f) < 1e-3f);
        /* Rule 5: inner leaf was NOT re-measured or re-arranged on pure scroll. */
        LNV_CHECK_EQ_U64(leaf_st->measure_count, m0);
        LNV_CHECK_EQ_U64(leaf_st->arrange_count, a0);
        /* Rule 8: moveMotion did NOT start a slide for sticky shift! */
        hn = lnv_ui_get_node_(ui, hdr);
        drawn = lnv_uimotion_drawn_rect_(ui, hn, NULL);
        LNV_CHECK(fabsf(drawn.y - 80.0f) < 1e-3f);
        LNV_CHECK((hn->layout.motion_flags & LNV_UI_MOT_ACTIVE) == 0u);
    }

    /* Hide & un-hide: hidden un-sticks, visible sticks again. */
    LNV_CHECK_OK(lnv_node_set_enum(ui, hdr, LNV_PROP_VISIBILITY, LNV_PROP_VISIBILITY_HIDDEN));
    st_frame_(ui, 240.0f, 300.0f, 1.0f, 132LL * LNV_NS_PER_MS);
    LNV_CHECK(fabsf(lnv_node_bounds(ui, hdr).y - 0.0f) < 1e-3f);
    LNV_CHECK_OK(lnv_node_set_enum(ui, hdr, LNV_PROP_VISIBILITY, LNV_PROP_VISIBILITY_VISIBLE));
    st_frame_(ui, 240.0f, 300.0f, 1.0f, 148LL * LNV_NS_PER_MS);
    LNV_CHECK(fabsf(lnv_node_bounds(ui, hdr).y - 80.0f) < 1e-3f);

    /* Collapsed: nothing is left of where it was. */
    LNV_CHECK_OK(lnv_node_set_enum(ui, hdr, LNV_PROP_VISIBILITY, LNV_PROP_VISIBILITY_COLLAPSED));
    st_frame_(ui, 240.0f, 300.0f, 1.0f, 150LL * LNV_NS_PER_MS);
    b0 = lnv_node_bounds(ui, hdr);
    LNV_CHECK(b0.y == 0.0f);
    LNV_CHECK_OK(lnv_node_set_enum(ui, hdr, LNV_PROP_VISIBILITY, LNV_PROP_VISIBILITY_VISIBLE));
    st_frame_(ui, 240.0f, 300.0f, 1.0f, 152LL * LNV_NS_PER_MS);
    LNV_CHECK(fabsf(lnv_node_bounds(ui, hdr).y - 80.0f) < 1e-3f);

    /* All of the content goes to a place that does not scroll, and comes back. */
    LNV_CHECK_OK(lnv_node_append(ui, outer, col));
    st_frame_(ui, 240.0f, 300.0f, 1.0f, 154LL * LNV_NS_PER_MS);
    LNV_CHECK(lnv_node_bounds(ui, hdr).y == 0.0f);
    LNV_CHECK_OK(lnv_node_append(ui, sv, col));
    st_frame_(ui, 240.0f, 300.0f, 1.0f, 155LL * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(ui, sv, lnv_vec2(0.0f, 80.0f), false));
    st_frame_(ui, 240.0f, 300.0f, 1.0f, 156LL * LNV_NS_PER_MS);
    LNV_CHECK(fabsf(lnv_node_bounds(ui, hdr).y - 80.0f) < 1e-3f);

    /* Data binding for sticky & stickyOffset (Rule 9). */
    memset(&model, 0, sizeof(model));
    model.base.vtbl = &st_model_vtbl_;
    model.sticky_mode = LNV_PROP_STICKY_TOP;
    model.sticky_offset = 15.0f;
    bd = lnv_binding_desc_default();
    bd.model = &model.base;
    bd.path = "mode";
    LNV_CHECK_OK(lnv_node_bind(ui, hdr, LNV_PROP_STICKY, &bd, NULL));
    bd.path = "off";
    LNV_CHECK_OK(lnv_node_bind(ui, hdr, LNV_PROP_STICKY_OFFSET, &bd, NULL));
    st_frame_(ui, 240.0f, 300.0f, 1.0f, 164LL * LNV_NS_PER_MS);
    LNV_CHECK(fabsf(lnv_node_bounds(ui, hdr).y - 95.0f) < 1e-3f);

    model.sticky_mode = LNV_PROP_STICKY_NONE;
    if (model.cb_mode != NULL) model.cb_mode(model.user_mode, "mode");
    st_frame_(ui, 240.0f, 300.0f, 1.0f, 180LL * LNV_NS_PER_MS);
    LNV_CHECK(fabsf(lnv_node_bounds(ui, hdr).y - 0.0f) < 1e-3f);

    model.sticky_mode = LNV_PROP_STICKY_TOP;
    model.sticky_offset = 0.0f;
    if (model.cb_mode != NULL) model.cb_mode(model.user_mode, "mode");
    if (model.cb_off != NULL) model.cb_off(model.user_off, "off");
    st_frame_(ui, 240.0f, 300.0f, 1.0f, 196LL * LNV_NS_PER_MS);
    LNV_CHECK(fabsf(lnv_node_bounds(ui, hdr).y - 80.0f) < 1e-3f);

    /* Reparent the ENTIRE section (containing stuck hdr) out of ScrollView into plain `outer`:
     * shift must reset to 0 even though hdr's own slot inside sec did not change! */
    LNV_CHECK_OK(lnv_node_append(ui, outer, sec));
    st_frame_(ui, 240.0f, 300.0f, 1.0f, 212LL * LNV_NS_PER_MS);
    b0 = lnv_node_bounds(ui, hdr);
    LNV_CHECK(fabsf(b0.y - 0.0f) < 1e-3f);

    /* Reparent section into a brand-new ScrollView sv2 and scroll sv2 -> sticks to sv2. */
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &sv2) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, sv2, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sv2, LNV_PROP_HEIGHT, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, sv2, sec));
    LNV_CHECK_OK(lnv_node_append(ui, outer, sv2));
    st_frame_(ui, 240.0f, 300.0f, 1.0f, 228LL * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(ui, sv2, lnv_vec2(0.0f, 60.0f), false));
    st_frame_(ui, 240.0f, 300.0f, 1.0f, 244LL * LNV_NS_PER_MS);
    LNV_CHECK(fabsf(lnv_node_bounds(ui, hdr).y - 60.0f) < 1e-3f);

    /* Elastic overscroll at top (pull down past y=0): top sticky header moves down with content (shift == 0). */
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(ui, sv2, lnv_vec2(0.0f, 0.0f), false));
    st_frame_(ui, 240.0f, 300.0f, 1.0f, 260LL * LNV_NS_PER_MS);
    {
        /* Simulate touch drag downward past top of sv2. */
        LnvRect sv2_wb = lnv_node_window_bounds(ui, sv2);
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_POINTER_DOWN;
        ev.timestamp_ns = 270LL * LNV_NS_PER_MS;
        ev.u.pointer.pointer_id = 1u;
        ev.u.pointer.pointer_type = LNV_POINTER_TOUCH;
        ev.u.pointer.button = LNV_BUTTON_LEFT;
        ev.u.pointer.clicks = 1u;
        ev.u.pointer.x = sv2_wb.x + 50.0f;
        ev.u.pointer.y = sv2_wb.y + 40.0f;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        st_frame_(ui, 240.0f, 300.0f, 1.0f, 276LL * LNV_NS_PER_MS);
        ev.type = LNV_EVENT_POINTER_MOVE;
        ev.timestamp_ns = 286LL * LNV_NS_PER_MS;
        ev.u.pointer.button = LNV_BUTTON_NONE;
        ev.u.pointer.y = sv2_wb.y + 100.0f;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        st_frame_(ui, 240.0f, 300.0f, 1.0f, 292LL * LNV_NS_PER_MS);
        /* Header stays at local y == 0 (moves down with sec), never negative shift! */
        LNV_CHECK(fabsf(lnv_node_bounds(ui, hdr).y - 0.0f) < 1e-3f);
        ev.type = LNV_EVENT_POINTER_UP;
        ev.timestamp_ns = 300LL * LNV_NS_PER_MS;
        ev.u.pointer.button = LNV_BUTTON_LEFT;
        LNV_CHECK_OK(lnv_ui_push_event(ui, &ev));
        st_frame_(ui, 240.0f, 300.0f, 1.0f, 310LL * LNV_NS_PER_MS);
    }

    /* Destroy stuck node -> clean removal, zero leaks. */
    lnv_node_destroy(ui, hdr);
    st_frame_(ui, 240.0f, 300.0f, 1.0f, 326LL * LNV_NS_PER_MS);

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&track, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&track);
}

/* ---- What Moves Away Stays Where It Was Seen; Pixels; Things at the Side ------------------- */

typedef struct StSide_ {
    LnvContext *ctx;
    LnvUi *ui;
    LnvNode sv, row, side, main, hdr, buttons[12];
} StSide_;

/* A tall navigation at the left that stays, and at the right a header and buttons. */
static void st_side_open_(StSide_ *t, float header_offset)
{
    LnvNode sec = {0u};
    uint32_t i;
    memset(t, 0, sizeof(*t));
    LNV_REQUIRE(lnv_context_create(NULL, &t->ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(t->ctx, NULL, &t->ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(t->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_ui_enable_motion(t->ui) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(t->ui, LNV_WIDGET_SCROLL_VIEW, &t->sv) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(t->ui, LNV_WIDGET_ROW, &t->row) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(t->ui, LNV_WIDGET_PANEL, &t->side) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(t->ui, LNV_WIDGET_COLUMN, &sec) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(t->ui, LNV_WIDGET_PANEL, &t->hdr) == LNV_OK);
    t->main = sec;
    LNV_CHECK_OK(lnv_node_set_length(t->ui, t->sv, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(t->ui, t->sv, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(t->ui, t->side, LNV_PROP_WIDTH, lnv_length_dp(60.0f)));
    LNV_CHECK_OK(lnv_node_set_length(t->ui, t->side, LNV_PROP_HEIGHT, lnv_length_dp(150.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(t->ui, t->side, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_enum(t->ui, t->side, LNV_PROP_STICKY, LNV_PROP_STICKY_TOP));
    LNV_CHECK_OK(lnv_node_set_length(t->ui, t->hdr, LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(t->ui, t->hdr, LNV_PROP_STICKY, LNV_PROP_STICKY_TOP));
    LNV_CHECK_OK(lnv_node_set_float(t->ui, t->hdr, LNV_PROP_STICKY_OFFSET, header_offset));
    LNV_CHECK_OK(lnv_node_append(t->ui, sec, t->hdr));
    for (i = 0u; i < 12u; ++i) {
        LNV_REQUIRE(lnv_node_create(t->ui, LNV_WIDGET_BUTTON, &t->buttons[i]) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(t->ui, t->buttons[i], LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
        LNV_CHECK_OK(lnv_node_append(t->ui, sec, t->buttons[i]));
    }
    LNV_CHECK_OK(lnv_node_append(t->ui, t->row, t->side));
    LNV_CHECK_OK(lnv_node_append(t->ui, t->row, sec));
    LNV_CHECK_OK(lnv_node_append(t->ui, t->sv, t->row));
    LNV_CHECK_OK(lnv_node_append(t->ui, lnv_ui_root(t->ui), t->sv));
}

static void st_side_close_(StSide_ *t)
{
    lnv_ui_destroy(t->ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(t->ctx), 0u);
    lnv_context_destroy(t->ctx);
}

static float st_side_offset_(StSide_ *t)
{
    LnvValue v;
    LNV_CHECK_OK(lnv_node_get(t->ui, t->sv, LNV_PROP_SCROLL_OFFSET, &v));
    return v.u.vec2.y;
}

static void test_sticky_side_and_pixels(void)
{
    StSide_ t;
    LnvRect h, b;
    float y;

    /* What is stuck beside the target does not cover it. */
    st_side_open_(&t, 0.0f);
    st_frame_(t.ui, 240.0f, 240.0f, 1.0f, 10LL * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_node_scroll_into_view(t.ui, t.buttons[8], false));
    st_frame_(t.ui, 240.0f, 240.0f, 1.0f, 20LL * LNV_NS_PER_MS);
    LNV_CHECK(lnv_node_window_bounds(t.ui, t.side).y == lnv_node_window_bounds(t.ui, t.sv).y);
    LNV_CHECK(st_side_offset_(&t) == 20.0f + 9.0f * 40.0f - 200.0f);   /* just far enough down */
    y = st_side_offset_(&t);
    LNV_CHECK_OK(lnv_node_scroll_into_view(t.ui, t.buttons[6], false));   /* it is in the middle: nothing to do */
    LNV_CHECK(st_side_offset_(&t) == y);
    LNV_CHECK_OK(lnv_node_scroll_into_view(t.ui, t.buttons[2], false));   /* under the header, which is 20 high */
    st_frame_(t.ui, 240.0f, 240.0f, 1.0f, 30LL * LNV_NS_PER_MS);
    h = lnv_node_window_bounds(t.ui, t.hdr);
    b = lnv_node_window_bounds(t.ui, t.buttons[2]);
    LNV_CHECK(b.y == h.y + h.h);
    st_side_close_(&t);

    /* It stops on whole pixels, wherever that is asked for: or its text is blurred. */
    st_side_open_(&t, 0.3f);
    st_frame_(t.ui, 240.0f, 240.0f, 1.25f, 10LL * LNV_NS_PER_MS);
    for (y = 10.1f; y < 90.0f; y += 7.3f) {
        float px;
        LNV_CHECK_OK(lnv_scroll_view_scroll_to(t.ui, t.sv, lnv_vec2(0.0f, y), false));
        st_frame_(t.ui, 240.0f, 240.0f, 1.25f, (int64_t)(y * 100.0f) * LNV_NS_PER_MS);
        px = lnv_node_window_bounds(t.ui, t.hdr).y * 1.25f;
        LNV_CHECK(fabsf(px - floorf(px + 0.5f)) < 1e-2f);
    }
    st_side_close_(&t);
}

/* A group that goes with a motion takes its header along where it is seen, not where it would be without `sticky`. */
static void test_sticky_goes_where_it_is(void)
{
    StSide_ t;
    LnvValue fade = lnv_value_flags(1u /* fade */);
    LnvRect was;
    const LnvUiNode_ *n;
    st_side_open_(&t, 0.0f);
    LNV_CHECK_OK(lnv_node_set(t.ui, t.main, LNV_PROP_EXIT_MOTION, &fade));
    st_frame_(t.ui, 240.0f, 240.0f, 1.0f, 10LL * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(t.ui, t.sv, lnv_vec2(0.0f, 100.0f), false));
    st_frame_(t.ui, 240.0f, 240.0f, 1.0f, 20LL * LNV_NS_PER_MS);
    was = lnv_node_bounds(t.ui, t.hdr);
    LNV_CHECK(was.y == 100.0f);
    lnv_node_destroy(t.ui, t.main);
    n = (const LnvUiNode_ *)lnv_handle_table_get(&t.ui->nodes, lnv_ui_decode_handle_(t.ui, t.hdr.id));
    LNV_REQUIRE(n != NULL);   /* it is still there while it fades */
    LNV_CHECK(n->layout.bounds.y == 100.0f);
    LNV_CHECK((n->layout_cache.sticky & LNV_UI_STICKY_STUCK_) != 0u);
    st_frame_(t.ui, 240.0f, 240.0f, 1.0f, 30LL * LNV_NS_PER_MS);
    st_frame_(t.ui, 240.0f, 240.0f, 1.0f, 3000LL * LNV_NS_PER_MS);
    st_side_close_(&t);
}

/* The focus goes back to a button in a header that has gone with its group: just far enough. */
static void test_sticky_back_to_a_header(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode outer = {0u}, page = {0u}, tail = {0u}, sv = {0u}, col = {0u}, space = {0u}, sec = {0u}, hdr = {0u}, btn = {0u}, body = {0u}, rest = {0u};
    LnvNode *const panels[6] = {&space, &hdr, &body, &rest, &tail, NULL};
    static const float k_heights[5] = {100.0f, 20.0f, 200.0f, 800.0f, 300.0f};
    LnvValue off;
    uint32_t i;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &sv) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &sec) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &outer) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &page) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn) == LNV_OK);
    for (i = 0u; panels[i] != NULL; ++i) {
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, panels[i]) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, *panels[i], LNV_PROP_HEIGHT, lnv_length_dp(k_heights[i])));
    }
    LNV_CHECK_OK(lnv_node_set_length(ui, sv, LNV_PROP_HEIGHT, lnv_length_dp(180.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(ui, hdr, LNV_PROP_STICKY, LNV_PROP_STICKY_TOP));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, hdr, btn));
    LNV_CHECK_OK(lnv_node_append(ui, sec, hdr));
    LNV_CHECK_OK(lnv_node_append(ui, sec, body));
    LNV_CHECK_OK(lnv_node_append(ui, col, space));
    LNV_CHECK_OK(lnv_node_append(ui, col, sec));
    LNV_CHECK_OK(lnv_node_append(ui, col, rest));
    LNV_CHECK_OK(lnv_node_append(ui, sv, col));
    LNV_CHECK_OK(lnv_node_set_length(ui, outer, LNV_PROP_HEIGHT, lnv_length_dp(190.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, page, sv));
    LNV_CHECK_OK(lnv_node_append(ui, page, tail));
    LNV_CHECK_OK(lnv_node_append(ui, outer, page));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), outer));
    st_frame_(ui, 240.0f, 240.0f, 1.0f, 10LL * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(ui, sv, lnv_vec2(0.0f, 700.0f), false));
    st_frame_(ui, 240.0f, 240.0f, 1.0f, 20LL * LNV_NS_PER_MS);
    LNV_CHECK(lnv_node_window_bounds(ui, hdr).y == 300.0f - 700.0f);
    LNV_CHECK_OK(lnv_node_scroll_into_view(ui, btn, false));
    LNV_CHECK_OK(lnv_node_get(ui, sv, LNV_PROP_SCROLL_OFFSET, &off));
    LNV_CHECK(off.u.vec2.y == 100.0f + lnv_node_bounds(ui, btn).y);   /* the panel has a border */
    LNV_CHECK_OK(lnv_node_get(ui, outer, LNV_PROP_SCROLL_OFFSET, &off));   /* where all of it can be seen as it is */
    LNV_CHECK(off.u.vec2.y == 0.0f);
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

/* ---- Test 4: Keyboard Focus Avoids Stuck Top/Bottom Widgets (RFC-0050 §2.7) ----------------- */

static void test_sticky_focus_avoids_stuck(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode sv = {0u}, col = {0u}, sec1 = {0u}, hdr1 = {0u}, btn_in_hdr = {0u}, btn1 = {0u}, pad1 = {0u};
    LnvNode sec2 = {0u}, hdr2 = {0u}, btn2 = {0u}, pad2 = {0u}, btn_low = {0u}, ftr = {0u};
    LnvValue off_before, off_after;
    LnvRect hwb, bwb, fwb;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &sv) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &sec1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &hdr1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn_in_hdr) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &pad1) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &sec2) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &hdr2) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn2) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &pad2) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &btn_low) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &ftr) == LNV_OK);

    LNV_CHECK_OK(lnv_node_set_length(ui, sv, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, sv, LNV_PROP_HEIGHT, lnv_length_dp(180.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(ui, sv, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_OVERLAY));

    /* Section 1: 44dp sticky-top header (containing focusable button), btn1 right below, then 180dp filler. */
    LNV_CHECK_OK(lnv_node_set_length(ui, hdr1, LNV_PROP_HEIGHT, lnv_length_dp(44.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(ui, hdr1, LNV_PROP_STICKY, LNV_PROP_STICKY_TOP));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn_in_hdr, LNV_PROP_HEIGHT, lnv_length_dp(24.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn1, LNV_PROP_HEIGHT, lnv_length_dp(28.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, pad1, LNV_PROP_HEIGHT, lnv_length_dp(180.0f)));

    /* Section 2: 20dp sticky-top header, btn2, 160dp filler, btn_low. */
    LNV_CHECK_OK(lnv_node_set_length(ui, hdr2, LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(ui, hdr2, LNV_PROP_STICKY, LNV_PROP_STICKY_TOP));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn2, LNV_PROP_HEIGHT, lnv_length_dp(28.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, pad2, LNV_PROP_HEIGHT, lnv_length_dp(160.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn_low, LNV_PROP_HEIGHT, lnv_length_dp(28.0f)));

    /* Bottom-sticky footer on outer Column (32dp tall). */
    LNV_CHECK_OK(lnv_node_set_length(ui, ftr, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(ui, ftr, LNV_PROP_STICKY, LNV_PROP_STICKY_BOTTOM));

    LNV_CHECK_OK(lnv_node_append(ui, hdr1, btn_in_hdr));
    LNV_CHECK_OK(lnv_node_append(ui, sec1, hdr1));
    LNV_CHECK_OK(lnv_node_append(ui, sec1, btn1));
    LNV_CHECK_OK(lnv_node_append(ui, sec1, pad1));
    LNV_CHECK_OK(lnv_node_append(ui, sec2, hdr2));
    LNV_CHECK_OK(lnv_node_append(ui, sec2, btn2));
    LNV_CHECK_OK(lnv_node_append(ui, sec2, pad2));
    LNV_CHECK_OK(lnv_node_append(ui, sec2, btn_low));
    LNV_CHECK_OK(lnv_node_append(ui, col, sec1));
    LNV_CHECK_OK(lnv_node_append(ui, col, sec2));
    LNV_CHECK_OK(lnv_node_append(ui, col, ftr));
    LNV_CHECK_OK(lnv_node_append(ui, sv, col));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), sv));

    st_frame_(ui, 240.0f, 240.0f, 1.0f, 100LL * LNV_NS_PER_MS);

    /* 1. Scroll down 60dp so btn1 (at y=44..72) is partially hidden under stuck hdr1 (at y=0..44 in view).
     * Focusing btn_in_hdr (inside stuck hdr1) must NOT scroll at all. */
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(ui, sv, lnv_vec2(0.0f, 60.0f), false));
    st_frame_(ui, 240.0f, 240.0f, 1.0f, 116LL * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_node_get(ui, sv, LNV_PROP_SCROLL_OFFSET, &off_before));
    LNV_CHECK(lnv_ui_move_focus(ui, LNV_FOCUS_NEXT)); /* focuses btn_in_hdr */
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, btn_in_hdr.id);
    st_frame_(ui, 240.0f, 240.0f, 1.0f, 132LL * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_node_get(ui, sv, LNV_PROP_SCROLL_OFFSET, &off_after));
    LNV_CHECK(fabsf(off_after.u.vec2.y - off_before.u.vec2.y) < 1e-3f);
    LNV_CHECK_OK(lnv_node_scroll_into_view(ui, btn_in_hdr, false));
    st_frame_(ui, 240.0f, 240.0f, 1.0f, 140LL * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_node_get(ui, sv, LNV_PROP_SCROLL_OFFSET, &off_after));
    LNV_CHECK(fabsf(off_after.u.vec2.y - off_before.u.vec2.y) < 1e-3f);

    /* 2. Tab to btn1 (which was covered by stuck hdr1): must scroll so btn1 sits cleanly below hdr1. */
    LNV_CHECK(lnv_ui_move_focus(ui, LNV_FOCUS_NEXT));
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, btn1.id);
    st_frame_(ui, 240.0f, 240.0f, 1.0f, 156LL * LNV_NS_PER_MS);
    hwb = lnv_node_window_bounds(ui, hdr1);
    bwb = lnv_node_window_bounds(ui, btn1);
    LNV_CHECK(bwb.y >= hwb.y + hwb.h - 1e-3f);

    /* 3. Tab down to btn2 then btn_low (below viewport): must stop cleanly ABOVE stuck bottom footer `ftr`! */
    LNV_CHECK(lnv_ui_move_focus(ui, LNV_FOCUS_NEXT));
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, btn2.id);
    st_frame_(ui, 240.0f, 240.0f, 1.0f, 172LL * LNV_NS_PER_MS);
    LNV_CHECK(lnv_ui_move_focus(ui, LNV_FOCUS_NEXT));
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, btn_low.id);
    st_frame_(ui, 240.0f, 240.0f, 1.0f, 188LL * LNV_NS_PER_MS);
    fwb = lnv_node_window_bounds(ui, ftr);
    bwb = lnv_node_window_bounds(ui, btn_low);
    LNV_CHECK(bwb.y + bwb.h <= fwb.y + 1e-3f);

    /* 4. Cross-section taller header: while in sec2 (hdr2 is 20dp), Shift+Tab twice back to btn1 in sec1 (hdr1 is 44dp).
     * btn1 must end up cleanly BELOW 44dp hdr1, not covered by it! */
    LNV_CHECK(lnv_ui_move_focus(ui, LNV_FOCUS_PREV)); /* btn2 */
    st_frame_(ui, 240.0f, 240.0f, 1.0f, 204LL * LNV_NS_PER_MS);
    LNV_CHECK(lnv_ui_move_focus(ui, LNV_FOCUS_PREV)); /* btn1 */
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, btn1.id);
    st_frame_(ui, 240.0f, 240.0f, 1.0f, 220LL * LNV_NS_PER_MS);
    hwb = lnv_node_window_bounds(ui, hdr1);
    bwb = lnv_node_window_bounds(ui, btn1);
    LNV_CHECK(bwb.y >= hwb.y + hwb.h - 1e-3f);

    /* 5. The header has gone with its section, and the focus goes to the button in it: back to where the header can be seen. */
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(ui, sv, lnv_vec2(0.0f, 300.0f), false));
    st_frame_(ui, 240.0f, 240.0f, 1.0f, 236LL * LNV_NS_PER_MS);
    LNV_CHECK(lnv_node_window_bounds(ui, hdr1).y + 44.0f <= 0.0f);
    LNV_CHECK(lnv_ui_move_focus(ui, LNV_FOCUS_PREV));
    LNV_CHECK_EQ_U64(lnv_ui_focused(ui).id, btn_in_hdr.id);
    st_frame_(ui, 240.0f, 240.0f, 1.0f, 252LL * LNV_NS_PER_MS);
    bwb = lnv_node_window_bounds(ui, btn_in_hdr);
    LNV_CHECK(bwb.y >= 0.0f && bwb.y + bwb.h <= 180.0f);

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

/* ---- Stage 3: ListView `header_of` Model & Delegate Helpers (RFC-0050 §3) ------------------- */

typedef struct StListModel_ {
    LnvListModel base;
    uint32_t total;
    uint32_t *group_starts; /* sorted ascending start index of each group */
    uint32_t group_count;
    uint32_t group_cap;
    uint64_t id_base;
    LnvListModelChangedFn cb;
    void *cb_user;
    bool return_bad;
    uint32_t header_calls;
    uint32_t bind_calls;
    uint32_t header_bind_calls;
    uint32_t hdr0_bind_calls;
    uint32_t last_bound_header;
    LnvNode last_header_node;
    bool variable_heights;
} StListModel_;

static uint32_t st_lm_find_group_(const StListModel_ *m, uint32_t idx)
{
    uint32_t lo = 0u, hi = m->group_count;
    if (hi == 0u || idx < m->group_starts[0]) return LNV_LIST_NO_INDEX;
    while (lo + 1u < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (m->group_starts[mid] <= idx) lo = mid;
        else hi = mid;
    }
    return lo;
}

static uint32_t st_lm_count_(const LnvListModel *lm)
{
    return ((const StListModel_ *)lm)->total;
}

static uint64_t st_lm_key_(const LnvListModel *lm, uint32_t idx)
{
    const StListModel_ *m = (const StListModel_ *)lm;
    return m->id_base + (uint64_t)idx + 1u;
}

static uint32_t st_lm_vtype_(const LnvListModel *lm, uint32_t idx)
{
    const StListModel_ *m = (const StListModel_ *)lm;
    uint32_t g = st_lm_find_group_(m, idx);
    return (g != LNV_LIST_NO_INDEX && m->group_starts[g] == idx) ? 1u : 0u;
}

static LnvResult st_lm_sub_(LnvListModel *lm, LnvListModelChangedFn fn, void *user, uint64_t *tok)
{
    StListModel_ *m = (StListModel_ *)lm;
    m->cb = fn;
    m->cb_user = user;
    *tok = 1u;
    return LNV_OK;
}

static void st_lm_unsub_(LnvListModel *lm, uint64_t tok)
{
    StListModel_ *m = (StListModel_ *)lm;
    LNV_UNUSED(tok);
    m->cb = NULL;
    m->cb_user = NULL;
}

static const LnvListModelVtbl st_lm_vtbl_ = {
    (uint32_t)sizeof(LnvListModelVtbl),
    st_lm_count_, st_lm_key_, st_lm_vtype_, NULL, st_lm_sub_, st_lm_unsub_
};

static uint32_t st_lv_header_of_(const LnvListModel *lm, uint32_t index, void *user)
{
    StListModel_ *m = (StListModel_ *)user;
    uint32_t g;
    LNV_UNUSED(lm);
    m->header_calls++;
    if (m->return_bad) {
        return (index % 2u == 0u) ? (index + 5u) : (m->total + 10u);
    }
    g = st_lm_find_group_(m, index);
    return (g != LNV_LIST_NO_INDEX) ? m->group_starts[g] : LNV_LIST_NO_INDEX;
}

static LnvResult st_lv_create_(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_node)
{
    StListModel_ *m = (StListModel_ *)user;
    LnvNode p = {0u};
    LnvResult r = lnv_node_create(ui, LNV_WIDGET_PANEL, &p);
    if (r != LNV_OK) return r;
    if (view_type == 1u) {
        LnvValue red = lnv_value_brush(lnv_paint_solid(lnv_color8(230u, 30u, 30u, 255u)));
        LNV_CHECK_OK(lnv_node_set(ui, p, LNV_PROP_BACKGROUND, &red));
        if (m->variable_heights) LNV_CHECK_OK(lnv_node_set_length(ui, p, LNV_PROP_HEIGHT, lnv_length_dp(32.0f)));
    } else {
        LnvValue green = lnv_value_brush(lnv_paint_solid(lnv_color8(30u, 210u, 40u, 255u)));
        LNV_CHECK_OK(lnv_node_set(ui, p, LNV_PROP_BACKGROUND, &green));
        if (m->variable_heights) LNV_CHECK_OK(lnv_node_set_length(ui, p, LNV_PROP_HEIGHT, lnv_length_dp(24.0f)));
    }
    *out_node = p;
    return LNV_OK;
}

static void st_lv_bind_(LnvUi *ui, LnvNode item_node, const LnvListModel *lm, uint32_t index, void *user)
{
    StListModel_ *m = (StListModel_ *)user;
    LNV_UNUSED(ui);
    m->bind_calls++;
    if (st_lm_vtype_(lm, index) == 1u) {
        m->header_bind_calls++;
        if (index == 0u) m->hdr0_bind_calls++;
        m->last_bound_header = index;
        m->last_header_node = item_node;
    }
}

static void st_lm_build_million_(StListModel_ *m, uint32_t total, uint64_t seed)
{
    uint64_t rng = seed;
    uint32_t pos = 0u;
    memset(m, 0, sizeof(*m));
    m->base.vtbl = &st_lm_vtbl_;
    m->total = total;
    m->group_cap = 8192u;
    m->group_starts = (uint32_t *)malloc((size_t)m->group_cap * sizeof(uint32_t));
    LNV_REQUIRE(m->group_starts != NULL);
    while (pos < total) {
        if (m->group_count == m->group_cap) {
            m->group_cap *= 2u;
            m->group_starts = (uint32_t *)realloc(m->group_starts, (size_t)m->group_cap * sizeof(uint32_t));
            LNV_REQUIRE(m->group_starts != NULL);
        }
        m->group_starts[m->group_count++] = pos;
        pos += st_rng_u32_(&rng, 1u, 500u);
    }
}

static void st_lm_free_(StListModel_ *m)
{
    free(m->group_starts);
    m->group_starts = NULL;
    m->group_count = 0u;
}

static LnvNode st_lv_find_row_node_(const LnvUi *ui, LnvNode lv, uint32_t row_idx)
{
    const LnvUiNode_ *lvn = lnv_ui_get_node_(ui, lv);
    LnvNode ch;
    LnvNode none = {0u};
    if (lvn == NULL) return none;
    for (ch = lnv_node_first_child(ui, lv); ch.id != 0u; ch = lnv_node_next_sibling(ui, ch)) {
        if (lnv_uidrag_rows_list_view_.of_node(ui, lvn, ch) == row_idx) return ch;
    }
    return none;
}

/* ---- A List That Is Edited and Scrolled at Random, Against What Can Be Seen ----------------- */

#define ST_ROWS 400u

typedef struct StRow_ {
    uint64_t key;
    float h;
    bool header;
} StRow_;

typedef struct StRows_ {
    LnvListModel base;
    StRow_ r[ST_ROWS];
    uint32_t n, asked;
    uint64_t next_key, rng;
    LnvListModelChangedFn cb;
    void *cb_user;
} StRows_;

static uint32_t st_rows_count_(const LnvListModel *m) { return ((const StRows_ *)m)->n; }
static uint64_t st_rows_key_(const LnvListModel *m, uint32_t i) { return ((const StRows_ *)m)->r[i].key; }
static uint32_t st_rows_type_(const LnvListModel *m, uint32_t i) { return ((const StRows_ *)m)->r[i].header ? 1u : 0u; }

static LnvResult st_rows_sub_(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *tok)
{
    ((StRows_ *)m)->cb = fn;
    ((StRows_ *)m)->cb_user = user;
    *tok = 1u;
    return LNV_OK;
}

static void st_rows_unsub_(LnvListModel *m, uint64_t tok)
{
    LNV_UNUSED(tok);
    ((StRows_ *)m)->cb = NULL;
}

static const LnvListModelVtbl st_rows_vtbl_ = {
    (uint32_t)sizeof(LnvListModelVtbl), st_rows_count_, st_rows_key_, st_rows_type_, NULL, st_rows_sub_, st_rows_unsub_
};

static uint32_t st_rows_header_(const StRows_ *m, uint32_t i)
{
    for (;; --i) {
        if (m->r[i].header) return i;
        if (i == 0u) return LNV_LIST_NO_INDEX;
    }
}

static uint32_t st_rows_header_of_(const LnvListModel *lm, uint32_t i, void *user)
{
    StRows_ *m = (StRows_ *)user;
    LNV_UNUSED(lm);
    LNV_CHECK(i < m->n);
    m->asked++;
    return st_rows_header_(m, i);
}

static LnvResult st_rows_create_(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out)
{
    LNV_UNUSED(view_type);
    LNV_UNUSED(user);
    return lnv_node_create(ui, LNV_WIDGET_PANEL, out);
}

static void st_rows_bind_(LnvUi *ui, LnvNode node, const LnvListModel *lm, uint32_t i, void *user)
{
    LNV_UNUSED(user);
    LNV_CHECK_OK(lnv_node_set_length(ui, node, LNV_PROP_HEIGHT, lnv_length_dp(((const StRows_ *)lm)->r[i].h)));
}

static StRow_ st_rows_new_(StRows_ *m)
{
    StRow_ r;
    r.key = ++m->next_key;
    r.header = st_rng_u32_(&m->rng, 0u, 5u) == 0u;
    r.h = (float)st_rng_u32_(&m->rng, 12u, 44u);
    return r;
}

static void st_rows_say_(StRows_ *m, LnvListChangeKind kind, uint32_t index, uint32_t count, uint32_t to)
{
    LnvListChange c;
    memset(&c, 0, sizeof(c));
    c.kind = kind;
    c.index = index;
    c.count = count;
    c.to_index = to;
    if (m->cb != NULL) m->cb(m->cb_user, &c);
}

static void st_rows_edit_(StRows_ *m)
{
    const uint32_t what = st_rng_u32_(&m->rng, 0u, 9u);
    uint32_t i, at, count = st_rng_u32_(&m->rng, 1u, 7u);
    if (what < 4u && m->n + count <= ST_ROWS) {
        at = st_rng_u32_(&m->rng, 0u, m->n);
        memmove(&m->r[at + count], &m->r[at], (m->n - at) * sizeof(StRow_));
        for (i = 0u; i < count; ++i) m->r[at + i] = st_rows_new_(m);
        m->n += count;
        st_rows_say_(m, LNV_LIST_CHANGE_INSERT, at, count, 0u);
    } else if (what < 7u && m->n > count) {
        at = st_rng_u32_(&m->rng, 0u, m->n - count);
        memmove(&m->r[at], &m->r[at + count], (m->n - at - count) * sizeof(StRow_));
        m->n -= count;
        st_rows_say_(m, LNV_LIST_CHANGE_REMOVE, at, count, 0u);
    } else if (what == 7u && m->n > 0u) {   /* a row that was not a header is one now, and the other way round */
        at = st_rng_u32_(&m->rng, 0u, m->n - 1u);
        m->r[at].header = !m->r[at].header;
        m->r[at].h = (float)st_rng_u32_(&m->rng, 12u, 44u);
        st_rows_say_(m, LNV_LIST_CHANGE_UPDATE, at, 1u, 0u);
    } else if (what == 8u && m->n > count) {
        StRow_ part[8];
        uint32_t to = st_rng_u32_(&m->rng, 0u, m->n - count);
        at = st_rng_u32_(&m->rng, 0u, m->n - count);
        memcpy(part, &m->r[at], count * sizeof(StRow_));
        memmove(&m->r[at], &m->r[at + count], (m->n - at - count) * sizeof(StRow_));
        memmove(&m->r[to + count], &m->r[to], (m->n - count - to) * sizeof(StRow_));
        memcpy(&m->r[to], part, count * sizeof(StRow_));
        st_rows_say_(m, LNV_LIST_CHANGE_MOVE, at, count, to);
    } else if (what == 9u && st_rng_u32_(&m->rng, 0u, 2u) == 0u) {
        for (i = 0u; i < m->n; ++i) m->r[i] = st_rows_new_(m);
        st_rows_say_(m, LNV_LIST_CHANGE_RESET, 0u, 0u, 0u);
    }
}

static void test_sticky_list_random_edits(void)
{
    static const float k_scales[3] = {1.0f, 1.25f, 1.5f};
    uint32_t trial;
    for (trial = 0u; trial < 12u; ++trial) {
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        LnvNode lv = {0u};
        LnvListViewDelegate del = lnv_list_view_delegate_default();
        const float scale = k_scales[trial % 3u], near_px = 1.01f / scale, inset = (trial & 1u) != 0u ? 10.0f : 0.0f;
        StRows_ *m = (StRows_ *)calloc(1u, sizeof(StRows_));
        float *natural = (float *)malloc(ST_ROWS * sizeof(float));
        LnvNode *nodes = (LnvNode *)malloc(ST_ROWS * sizeof(LnvNode));
        int64_t now = 10LL * LNV_NS_PER_MS;
        uint32_t step, i, seen_stuck = 0u, seen_pushed = 0u;

        LNV_REQUIRE(m != NULL && natural != NULL && nodes != NULL);
        m->base.vtbl = &st_rows_vtbl_;
        m->rng = 0x9E3779B97F4A7C15ULL + trial;
        for (m->n = 0u; m->n < 120u; ++m->n) m->r[m->n] = st_rows_new_(m);
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_widget_list_view(ui) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &lv) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
        LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 0.0f));   /* each row as high as it wants */
        st_set_thickness_(ui, lv, LNV_PROP_CONTENT_INSETS, lnv_thickness(0.0f, inset, 0.0f, 0.0f));
        LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), lv));
        del.create_item = st_rows_create_;
        del.bind_item = st_rows_bind_;
        del.user = m;
        del.header_of = st_rows_header_of_;
        LNV_CHECK_OK(lnv_list_view_set_delegate(ui, lv, &del));
        LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, &m->base));

        for (step = 0u; step < 250u; ++step) {
            const LnvUiNode_ *lvn;
            uint32_t went = LNV_LIST_NO_INDEX, top = LNV_LIST_NO_INDEX, stuck = LNV_LIST_NO_INDEX, header, next, last = 0u;
            float pin, want;
            LnvNode ch;
            int k;

            if (st_rng_u32_(&m->rng, 0u, 2u) == 0u) st_rows_edit_(m);
            if (m->n > 0u && st_rng_u32_(&m->rng, 0u, 3u) == 0u) {
                went = st_rng_u32_(&m->rng, 0u, m->n - 1u);
                LNV_CHECK_OK(lnv_list_view_scroll_to_index(ui, lv, went, st_rng_u32_(&m->rng, 0u, 1u) != 0u ? LNV_LIST_SCROLL_START
                                                                                                     : LNV_LIST_SCROLL_NEAREST, false));
            } else {
                LNV_CHECK_OK(lnv_node_set(ui, lv, LNV_PROP_SCROLL_OFFSET,
                                          &(LnvValue){.type = LNV_VALUE_POINT, .u.vec2 = {0.0f, 0.1f * (float)st_rng_u32_(&m->rng, 0u, 30000u)}}));
            }
            for (k = 0; k < 4; ++k) {   /* heights are found out by and by */
                now += 16LL * LNV_NS_PER_MS;
                m->asked = 0u;
                st_frame_(ui, 260.0f, 220.0f, scale, now);
            }
            if (m->n == 0u) continue;
            LNV_CHECK(m->asked <= 2u + 200u / 12u + 1u);

            lvn = lnv_ui_get_node_(ui, lv);
            pin = lvn->layout_cache.inset.top + inset;
            for (i = 0u; i < ST_ROWS; ++i) { nodes[i].id = 0u; natural[i] = NAN; }
            for (ch = lnv_node_first_child(ui, lv); ch.id != 0u; ch = lnv_node_next_sibling(ui, ch)) {
                const LnvUiNode_ *cn = lnv_ui_get_node_(ui, ch);
                i = lnv_uidrag_rows_list_view_.of_node(ui, lvn, ch);
                if (i >= m->n) continue;   /* put away */
                LNV_CHECK(nodes[i].id == 0u);
                LNV_CHECK(i >= last);      /* in the order of the rows */
                last = i;
                nodes[i] = ch;
                if ((cn->layout_cache.sticky & LNV_UI_STICKY_STUCK_) != 0u) {
                    LNV_CHECK(stuck == LNV_LIST_NO_INDEX);
                    stuck = i;
                } else {
                    natural[i] = lnv_node_bounds(ui, ch).y;
                }
                LNV_CHECK(fabsf(lnv_node_bounds(ui, ch).h - m->r[i].h) < near_px);
            }
            if (stuck != LNV_LIST_NO_INDEX && stuck + 1u < m->n && nodes[stuck + 1u].id != 0u) {
                natural[stuck] = natural[stuck + 1u] - m->r[stuck].h;
            }
            for (i = 0u; i < m->n; ++i) {
                if (isnan(natural[i])) continue;
                if (i + 1u < m->n && !isnan(natural[i + 1u])) LNV_CHECK(fabsf(natural[i] + m->r[i].h - natural[i + 1u]) < near_px);
                if (top == LNV_LIST_NO_INDEX && natural[i] + m->r[i].h > pin + near_px) top = i;
            }
            if (top == LNV_LIST_NO_INDEX || natural[top] > pin + near_px) continue;   /* less than fills the view */
            if (natural[top] + m->r[top].h < pin + 2.0f * near_px || fabsf(natural[top] - pin) < near_px) continue;   /* on the line */
            header = st_rows_header_(m, top);
            if (header == LNV_LIST_NO_INDEX) {
                LNV_CHECK(stuck == LNV_LIST_NO_INDEX);
                continue;
            }
            LNV_REQUIRE(nodes[header].id != 0u);
            for (next = header + 1u; next < m->n && !m->r[next].header; ++next) {}
            want = pin;
            if (next < m->n && !isnan(natural[next]) && natural[next] - m->r[header].h < pin) {
                want = natural[next] - m->r[header].h;
                seen_pushed++;
            }
            LNV_CHECK(fabsf(lnv_node_bounds(ui, nodes[header]).y - want) < near_px);
            /* A header with nothing under it before the next one is pushed as fast as it is scrolled. */
            if (isnan(natural[header]) || natural[header] < want - near_px) {
                LNV_CHECK_EQ_U64(stuck, header);
                seen_stuck++;
            }
            if (went != LNV_LIST_NO_INDEX && went != header) {   /* it is under the header, not behind it */
                LNV_REQUIRE(nodes[went].id != 0u);
                LNV_CHECK(natural[went] > want + m->r[header].h - near_px);
            }
        }
        LNV_CHECK(seen_stuck > 100u && seen_pushed > 10u);
        lnv_ui_destroy(ui);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
        free(nodes);
        free(natural);
        free(m);
    }
}

/* ---- Test 5: ListView 1,000,000 Rows Random Scroll, Mutations, Call Budget & Bad Returns ---- */

static void test_sticky_list_random_million(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode lv = {0u};
    StListModel_ m;
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    uint64_t rng = 0x1000000CAFEBABEULL;
    uint32_t step;

    st_lm_build_million_(&m, 1000000u, 0xA1B2C3D4ULL);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_list_view(ui) == LNV_OK);

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_LIST_VIEW, &lv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_WIDTH, lnv_length_dp(240.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, lv, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_float(ui, lv, LNV_PROP_ITEM_EXTENT, 25.0f));
    LNV_CHECK_OK(lnv_node_set_enum(ui, lv, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_OVERLAY));
    st_set_thickness_(ui, lv, LNV_PROP_CONTENT_INSETS, lnv_thickness(0.0f, 10.0f, 0.0f, 0.0f));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), lv));

    del.create_item = st_lv_create_;
    del.bind_item = st_lv_bind_;
    del.user = &m;
    del.header_of = st_lv_header_of_;
    LNV_CHECK_OK(lnv_list_view_set_delegate(ui, lv, &del));
    LNV_CHECK_OK(lnv_list_view_set_model(ui, lv, &m.base));

    st_frame_(ui, 260.0f, 220.0f, 1.0f, 100LL * LNV_NS_PER_MS);

    /* 1. Random scroll across 1,000,000 rows: check pinned header identity, non-overlap with next header,
     *    and header_of call budget <= visible_rows + 2 (200dp / 25dp = 8..9 visible -> <= 11 calls). */
    for (step = 0u; step < 30u; ++step) {
        uint32_t target = (step == 0u) ? 0u : st_rng_u32_(&rng, 0u, m.total - 10u);
        uint32_t g = st_lm_find_group_(&m, target);
        uint32_t expected_hdr = m.group_starts[g];
        uint32_t next_hdr = (g + 1u < m.group_count) ? m.group_starts[g + 1u] : LNV_LIST_NO_INDEX;
        LnvNode hdr_node = {0u}, next_node = {0u};
        LnvRect hr, nr;
        LnvValue off_v;

        m.header_calls = 0u;
        memset(&off_v, 0, sizeof(off_v));
        off_v.type = LNV_VALUE_POINT;
        off_v.u.vec2 = lnv_vec2(0.0f, (float)target * 25.0f + 5.0f);
        LNV_CHECK_OK(lnv_node_set(ui, lv, LNV_PROP_SCROLL_OFFSET, &off_v));
        st_frame_(ui, 260.0f, 220.0f, 1.0f, (int64_t)(120u + step * 16u) * LNV_NS_PER_MS);

        /* Budget: 200dp viewport / 25dp row -> at most 9 visible rows + 2 = 11 calls. */
        LNV_CHECK(m.header_calls <= 11u);

        /* Sticky header row MUST have a realized child node even if hundreds of rows above `target`. */
        {
            float lv_top = lnv_ui_get_node_(ui, lv)->layout_cache.inset.top;
            hdr_node = st_lv_find_row_node_(ui, lv, expected_hdr);
            LNV_REQUIRE(hdr_node.id != 0u);
            hr = lnv_node_bounds(ui, hdr_node);
            /* Header top is <= lv_top + contentInsets.top (10dp). */
            LNV_CHECK(hr.y <= lv_top + 10.0f + 1e-2f);
        }
        if (next_hdr != LNV_LIST_NO_INDEX && next_hdr < target + 10u) {
            next_node = st_lv_find_row_node_(ui, lv, next_hdr);
            if (next_node.id != 0u) {
                nr = lnv_node_bounds(ui, next_node);
                LNV_CHECK(hr.y + hr.h <= nr.y + 1e-2f); /* never overlaps next header */
            }
        }
    }

    /* 2. Keep exact same node & zero extra bind_item when header scrolls far out of window and back,
     *    preserving selection and focus on the stuck header! */
    {
        uint32_t g0 = 0u, hdr0 = 0u, g_len = m.group_count > 1u ? m.group_starts[1] : 100u;
        uint32_t far_row = g_len > 30u ? (g_len - 5u) : (g_len > 2u ? g_len - 1u : 0u);
        LnvNode h_before, h_mid, h_back;
        uint32_t h_binds_before;
        LnvValue off_v;
        LNV_UNUSED(g0);

        memset(&off_v, 0, sizeof(off_v));
        off_v.type = LNV_VALUE_POINT;
        off_v.u.vec2 = lnv_vec2(0.0f, 0.0f);
        LNV_CHECK_OK(lnv_node_set(ui, lv, LNV_PROP_SCROLL_OFFSET, &off_v));
        st_frame_(ui, 260.0f, 220.0f, 1.0f, 700LL * LNV_NS_PER_MS);
        LNV_CHECK_OK(lnv_list_view_set_selection(ui, lv, &hdr0, 1u));
        LNV_CHECK_OK(lnv_node_focus(ui, lv, LNV_FOCUS_PROGRAM));
        st_frame_(ui, 260.0f, 220.0f, 1.0f, 716LL * LNV_NS_PER_MS);

        h_before = st_lv_find_row_node_(ui, lv, hdr0);
        LNV_REQUIRE(h_before.id != 0u);
        h_binds_before = m.hdr0_bind_calls;

        /* Scroll far inside group 0 so row 0 is way above overscan, then scroll back to 0. */
        off_v.u.vec2 = lnv_vec2(0.0f, (float)far_row * 25.0f);
        LNV_CHECK_OK(lnv_node_set(ui, lv, LNV_PROP_SCROLL_OFFSET, &off_v));
        st_frame_(ui, 260.0f, 220.0f, 1.0f, 732LL * LNV_NS_PER_MS);
        h_mid = st_lv_find_row_node_(ui, lv, hdr0);
        LNV_CHECK_EQ_U64(h_mid.id, h_before.id);
        LNV_CHECK_EQ_U64(m.hdr0_bind_calls, h_binds_before);
        LNV_CHECK((lnv_ui_get_node_(ui, h_mid)->states & LNV_STATE_SELECTED) != 0u);

        off_v.u.vec2 = lnv_vec2(0.0f, 0.0f);
        LNV_CHECK_OK(lnv_node_set(ui, lv, LNV_PROP_SCROLL_OFFSET, &off_v));
        st_frame_(ui, 260.0f, 220.0f, 1.0f, 748LL * LNV_NS_PER_MS);
        h_back = st_lv_find_row_node_(ui, lv, hdr0);
        LNV_CHECK_EQ_U64(h_back.id, h_before.id);
        LNV_CHECK_EQ_U64(m.hdr0_bind_calls, h_binds_before);
    }

    /* 3. Model insert/remove updates sticky header cleanly. */
    {
        uint32_t i;
        LnvListChange ch;
        /* Insert 3 rows at index 0 -> old group 0 shifts to index 3; new rows 0..2 have no group (< group_starts[0]). */
        for (i = 0u; i < m.group_count; ++i) m.group_starts[i] += 3u;
        m.total += 3u;
        memset(&ch, 0, sizeof(ch));
        ch.kind = LNV_LIST_CHANGE_INSERT;
        ch.index = 0u;
        ch.count = 3u;
        if (m.cb != NULL) m.cb(m.cb_user, &ch);
        st_frame_(ui, 260.0f, 220.0f, 1.0f, 780LL * LNV_NS_PER_MS);

        /* Remove those 3 rows back. */
        for (i = 0u; i < m.group_count; ++i) m.group_starts[i] -= 3u;
        m.total -= 3u;
        ch.kind = LNV_LIST_CHANGE_REMOVE;
        if (m.cb != NULL) m.cb(m.cb_user, &ch);
        st_frame_(ui, 260.0f, 220.0f, 1.0f, 796LL * LNV_NS_PER_MS);
    }

    /* 4. Invalid header_of returns (> index or >= count) treated as LNV_LIST_NO_INDEX cleanly (logged once). */
    m.return_bad = true;
    {
        LnvValue off_v;
        memset(&off_v, 0, sizeof(off_v));
        off_v.type = LNV_VALUE_POINT;
        off_v.u.vec2 = lnv_vec2(0.0f, 5000.0f);
        LNV_CHECK_OK(lnv_node_set(ui, lv, LNV_PROP_SCROLL_OFFSET, &off_v));
        st_frame_(ui, 260.0f, 220.0f, 1.0f, 820LL * LNV_NS_PER_MS);
        {
            LnvNode ch;
            for (ch = lnv_node_first_child(ui, lv); ch.id != 0u; ch = lnv_node_next_sibling(ui, ch)) {
                LNV_CHECK((lnv_ui_get_node_(ui, ch)->layout_cache.sticky & LNV_UI_STICKY_STUCK_) == 0u);
            }
        }
    }

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
    st_lm_free_(&m);
}

/* ---- Test 6: ListView Draw/Hit/ScrollTo/Keyboard/Motion/Drop/Semantics/Grid&Horiz Skip ------ */

static void test_sticky_list_scroll_draw_hit_motion_drop_sem(void)
{
    StGpuFixture_ f;
    LnvNode lv = {0u};
    StListModel_ m;
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    uint32_t starts[3] = {0u, 10u, 20u};
    LnvNode hdr0, row3, hit;
    LnvRect hr, rr;
    LnvColor8 px;
    LnvValue off_v;

    st_gpu_open_(&f);
    LNV_REQUIRE(lnv_ui_register_widget_list_view(f.ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_enable_motion(f.ui) == LNV_OK);

    memset(&m, 0, sizeof(m));
    m.base.vtbl = &st_lm_vtbl_;
    m.total = 30u;
    m.group_starts = starts;
    m.group_count = 3u;
    m.variable_heights = true; /* headers 32dp (red), items 24dp (green) */

    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_LIST_VIEW, &lv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, lv, LNV_PROP_WIDTH, lnv_length_dp(128.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, lv, LNV_PROP_HEIGHT, lnv_length_dp(128.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, lv, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_OVERLAY));
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), lv));

    /* Old-size delegate (without header_of) must still be accepted for binary compatibility. */
    {
        LnvListViewDelegate old_del = lnv_list_view_delegate_default();
        old_del.size = (uint32_t)offsetof(LnvListViewDelegate, header_of);
        old_del.create_item = st_lv_create_;
        old_del.bind_item = st_lv_bind_;
        old_del.user = &m;
        LNV_CHECK_OK(lnv_list_view_set_delegate(f.ui, lv, &old_del));
    }

    del.create_item = st_lv_create_;
    del.bind_item = st_lv_bind_;
    del.user = &m;
    del.header_of = st_lv_header_of_;
    LNV_CHECK_OK(lnv_list_view_set_delegate(f.ui, lv, &del));
    LNV_CHECK_OK(lnv_list_view_set_model(f.ui, lv, &m.base));
    st_gpu_draw_(&f);

    /* Scroll down 70dp: hdr0 (red, 32dp) sticks at y=0..32 above green rows. Must draw RED and hit hdr0. */
    memset(&off_v, 0, sizeof(off_v));
    off_v.type = LNV_VALUE_POINT;
    off_v.u.vec2 = lnv_vec2(0.0f, 70.0f);
    LNV_CHECK_OK(lnv_node_set(f.ui, lv, LNV_PROP_SCROLL_OFFSET, &off_v));
    st_gpu_draw_(&f);
    hdr0 = st_lv_find_row_node_(f.ui, lv, 0u);
    LNV_REQUIRE(hdr0.id != 0u);
    px = st_gpu_px_(&f, 40u, 16u);
    LNV_CHECK(px.r > 190u && px.g < 70u);
    hit = lnv_ui_hit_test(f.ui, lnv_vec2(40.0f, 16.0f));
    LNV_CHECK_EQ_U64(hit.id, hdr0.id);

    /* Rule 8: real child order (semantic order) keeps hdr0 first (ascending model index). */
    LNV_CHECK_EQ_U64(lnv_node_first_child(f.ui, lv).id, hdr0.id);

    /* Rule 5: scroll_to_index(START) on row 3 puts row 3 cleanly BELOW 32dp hdr0; on hdr0 puts hdr0 at top (0). */
    LNV_CHECK_OK(lnv_list_view_scroll_to_index(f.ui, lv, 3u, LNV_LIST_SCROLL_START, false));
    st_gpu_draw_(&f);
    st_gpu_draw_(&f);
    hdr0 = st_lv_find_row_node_(f.ui, lv, 0u);
    row3 = st_lv_find_row_node_(f.ui, lv, 3u);
    LNV_REQUIRE(hdr0.id != 0u && row3.id != 0u);
    hr = lnv_node_bounds(f.ui, hdr0);
    rr = lnv_node_bounds(f.ui, row3);
    LNV_CHECK(rr.y >= hr.y + hr.h - 1e-2f);

    LNV_CHECK_OK(lnv_list_view_scroll_to_index(f.ui, lv, 10u, LNV_LIST_SCROLL_START, false));
    st_gpu_draw_(&f);
    st_gpu_draw_(&f);
    {
        LnvNode hdr10 = st_lv_find_row_node_(f.ui, lv, 10u);
        float lv_top = lnv_ui_get_node_(f.ui, lv)->layout_cache.inset.top;
        LNV_REQUIRE(hdr10.id != 0u);
        LNV_CHECK(fabsf(lnv_node_bounds(f.ui, hdr10).y - lv_top) < 1e-2f);
    }

    /* Rule 6 (RFC-0047 row motion): insert a row below stuck hdr0 -> hdr0 must NOT slide. */
    off_v.u.vec2 = lnv_vec2(0.0f, 70.0f);
    LNV_CHECK_OK(lnv_node_set(f.ui, lv, LNV_PROP_SCROLL_OFFSET, &off_v));
    st_gpu_draw_(&f);
    {
        LnvListChange ch;
        starts[1] += 1u;
        starts[2] += 1u;
        m.total += 1u;
        memset(&ch, 0, sizeof(ch));
        ch.kind = LNV_LIST_CHANGE_INSERT;
        ch.index = 2u;
        ch.count = 1u;
        if (m.cb != NULL) m.cb(m.cb_user, &ch);
        st_gpu_draw_(&f);
        hdr0 = st_lv_find_row_node_(f.ui, lv, 0u);
        LNV_REQUIRE(hdr0.id != 0u);
        LNV_CHECK((lnv_ui_get_node_(f.ui, hdr0)->layout.motion_flags & LNV_UI_MOT_ACTIVE) == 0u);
    }

    /* Rule 7: LnvUiRows_.sticky_top covers stuck header so drag-drop rejects drop on it. */
    {
        LnvUiRows_ info;
        memset(&info, 0, sizeof(info));
        lnv_uidrag_rows_list_view_.info(f.ui, lnv_ui_get_node_(f.ui, lv), &info);
        LNV_CHECK(info.sticky_top >= 31.5f);
    }

    /* Rule 9: Grid (minTileExtent > 0) and horizontal ListView never call header_of. */
    LNV_CHECK_OK(lnv_node_set_float(f.ui, lv, LNV_PROP_MIN_TILE_EXTENT, 48.0f));
    m.header_calls = 0u;
    st_gpu_draw_(&f);
    LNV_CHECK_EQ_U64(m.header_calls, 0u);

    LNV_CHECK_OK(lnv_node_set_float(f.ui, lv, LNV_PROP_MIN_TILE_EXTENT, 0.0f));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, lv, LNV_PROP_ORIENTATION, 0u)); /* horizontal */
    m.header_calls = 0u;
    st_gpu_draw_(&f);
    LNV_CHECK_EQ_U64(m.header_calls, 0u);

    st_gpu_close_(&f);
}

/* ---- What the Review of Batch 20 Has Found ---------------------------------------------------- */

typedef struct StPage_ {
    LnvContext *ctx;
    LnvUi *ui;
    LnvNode sv, col;
    int64_t now;
} StPage_;

static LnvNode st_page_add_(StPage_ *t, LnvWidgetClassId widget, LnvNode parent, float height)
{
    LnvNode n = {0u};
    LNV_CHECK_OK(lnv_node_create(t->ui, widget, &n));
    if (height > 0.0f) LNV_CHECK_OK(lnv_node_set_length(t->ui, n, LNV_PROP_HEIGHT, lnv_length_dp(height)));
    LNV_CHECK_OK(lnv_node_append(t->ui, parent, n));
    return n;
}

static void st_page_stick_(StPage_ *t, LnvNode n, uint32_t mode, float offset)
{
    LNV_CHECK_OK(lnv_node_set_enum(t->ui, n, LNV_PROP_STICKY, mode));
    LNV_CHECK_OK(lnv_node_set_float(t->ui, n, LNV_PROP_STICKY_OFFSET, offset));
}

static void st_page_open_(StPage_ *t, float height)
{
    memset(t, 0, sizeof(*t));
    LNV_REQUIRE(lnv_context_create(NULL, &t->ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(t->ctx, NULL, &t->ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(t->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_list_view(t->ui) == LNV_OK);
    t->sv = st_page_add_(t, LNV_WIDGET_SCROLL_VIEW, lnv_ui_root(t->ui), height);
    t->col = st_page_add_(t, LNV_WIDGET_COLUMN, t->sv, 0.0f);
}

static void st_page_frame_(StPage_ *t)
{
    t->now += 16LL * LNV_NS_PER_MS;
    st_frame_(t->ui, 400.0f, 400.0f, 1.0f, t->now);
}

static float st_page_offset_(const StPage_ *t, LnvNode sv)
{
    LnvValue v;
    LNV_CHECK_OK(lnv_node_get(t->ui, sv, LNV_PROP_SCROLL_OFFSET, &v));
    return v.u.vec2.y;
}

static float st_page_top_(const StPage_ *t, LnvNode n)
{
    return lnv_node_window_bounds(t->ui, n).y;
}

static void st_page_close_(StPage_ *t)
{
    lnv_ui_destroy(t->ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(t->ctx), 0u);
    lnv_context_destroy(t->ctx);
}

/* A ScrollView in the page scrolls, and then the page does not have to: also if there is something sticky, wherever that is. */
static void test_sticky_view_in_a_view(void)
{
    uint32_t bar, i;
    for (bar = 0u; bar < 2u; ++bar) {
        StPage_ t;
        LnvNode inner, in_col, last = {0u}, foot;
        st_page_open_(&t, 300.0f);
        inner = st_page_add_(&t, LNV_WIDGET_SCROLL_VIEW, t.col, 200.0f);
        in_col = st_page_add_(&t, LNV_WIDGET_COLUMN, inner, 0.0f);
        for (i = 0u; i < 40u; ++i) last = st_page_add_(&t, LNV_WIDGET_BUTTON, in_col, 40.0f);
        (void)st_page_add_(&t, LNV_WIDGET_PANEL, t.col, 3000.0f);
        foot = st_page_add_(&t, LNV_WIDGET_PANEL, t.col, 20.0f);
        if (bar != 0u) st_page_stick_(&t, foot, LNV_PROP_STICKY_TOP, 0.0f);
        st_page_frame_(&t);
        LNV_CHECK(lnv_ui_move_focus(t.ui, LNV_FOCUS_PREV));   /* to the last one */
        LNV_CHECK_EQ_U64(lnv_ui_focused(t.ui).id, last.id);
        st_page_frame_(&t);
        LNV_CHECK(st_page_offset_(&t, inner) == 1400.0f);
        LNV_CHECK(st_page_offset_(&t, t.sv) == 0.0f);
        LNV_CHECK(st_page_top_(&t, last) == 160.0f);
        st_page_close_(&t);
    }
}

/* Tab is pressed faster than there are frames. */
static void test_sticky_tabs_in_one_frame(void)
{
    uint32_t bar, i;
    for (bar = 0u; bar < 2u; ++bar) {
        StPage_ t;
        LnvNode b[20];
        LnvEvent ev;
        st_page_open_(&t, 200.0f);
        if (bar != 0u) st_page_stick_(&t, st_page_add_(&t, LNV_WIDGET_PANEL, t.col, 20.0f), LNV_PROP_STICKY_TOP, 0.0f);
        for (i = 0u; i < 20u; ++i) b[i] = st_page_add_(&t, LNV_WIDGET_BUTTON, t.col, 40.0f);
        st_page_frame_(&t);
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_KEY_DOWN;
        ev.timestamp_ns = t.now;
        ev.u.key.key = LNV_KEY_TAB;
        for (i = 0u; i < 8u; ++i) LNV_CHECK_OK(lnv_ui_push_event(t.ui, &ev));
        st_page_frame_(&t);
        LNV_CHECK_EQ_U64(lnv_ui_focused(t.ui).id, b[7].id);
        LNV_CHECK(st_page_top_(&t, b[7]) == 160.0f);   /* just far enough, as with one in each frame */
        st_page_close_(&t);
    }
}

static LnvResult st_page_row_(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out)
{
    LnvNode b = {0u};
    LNV_UNUSED(view_type);
    LNV_UNUSED(user);
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_PANEL, out));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_BUTTON, &b));
    return lnv_node_append(ui, *out, b);
}

static void st_page_bind_(LnvUi *ui, LnvNode node, const LnvListModel *lm, uint32_t i, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(node);
    LNV_UNUSED(lm);
    LNV_UNUSED(i);
    LNV_UNUSED(user);
}

/* The page stays where it is for a row that is beyond the edge of its list, and for what is in another window. */
static void test_sticky_page_stays(void)
{
    StPage_ t;
    LnvNode list, pane, b[4];
    LnvListViewDelegate del = lnv_list_view_delegate_default();
    LnvUiViewportMetrics vm = lnv_ui_viewport_metrics_default();
    LnvViewportId second = LNV_VIEWPORT_MAIN;
    StRows_ *m = (StRows_ *)calloc(1u, sizeof(StRows_));
    uint32_t i;

    LNV_REQUIRE(m != NULL);
    m->base.vtbl = &st_rows_vtbl_;
    m->rng = 7u;
    for (m->n = 0u; m->n < 60u; ++m->n) m->r[m->n] = st_rows_new_(m);
    st_page_open_(&t, 300.0f);
    list = st_page_add_(&t, LNV_WIDGET_LIST_VIEW, t.col, 200.0f);
    LNV_CHECK_OK(lnv_node_set_float(t.ui, list, LNV_PROP_ITEM_EXTENT, 34.0f));
    del.create_item = st_page_row_;
    del.bind_item = st_page_bind_;
    LNV_CHECK_OK(lnv_list_view_set_delegate(t.ui, list, &del));
    LNV_CHECK_OK(lnv_list_view_set_model(t.ui, list, &m->base));
    (void)st_page_add_(&t, LNV_WIDGET_PANEL, t.col, 1000.0f);
    st_page_frame_(&t);
    st_page_frame_(&t);
    for (i = 0u; i < 9u; ++i) {
        LNV_CHECK(lnv_ui_move_focus(t.ui, LNV_FOCUS_NEXT));
        st_page_frame_(&t);
        LNV_CHECK(st_page_offset_(&t, t.sv) == 0.0f);
    }
    st_page_close_(&t);

    st_page_open_(&t, 200.0f);
    (void)st_page_add_(&t, LNV_WIDGET_PANEL, t.col, 300.0f);
    pane = st_page_add_(&t, LNV_WIDGET_COLUMN, t.col, 0.0f);
    for (i = 0u; i < 4u; ++i) b[i] = st_page_add_(&t, LNV_WIDGET_BUTTON, pane, 100.0f);
    (void)st_page_add_(&t, LNV_WIDGET_PANEL, t.col, 900.0f);
    vm.width = 300.0f;
    vm.height = 500.0f;
    LNV_REQUIRE(lnv_ui_viewport_create_(t.ui, pane, "Two", lnv_rect(0.0f, 0.0f, 300.0f, 500.0f), &vm, &second) == LNV_OK);
    st_page_frame_(&t);
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(t.ui, t.sv, lnv_vec2(0.0f, 400.0f), false));
    LNV_CHECK_OK(lnv_ui_set_active_viewport(t.ui, second));
    st_page_frame_(&t);
    for (i = 0u; i < 5u; ++i) {
        LNV_CHECK(lnv_ui_move_focus(t.ui, LNV_FOCUS_NEXT));
        st_page_frame_(&t);
        LNV_CHECK(st_page_offset_(&t, t.sv) == 400.0f);
    }
    LNV_CHECK(lnv_ui_focused(t.ui).id == b[0].id || lnv_ui_focused(t.ui).id == b[1].id);
    st_page_close_(&t);
    free(m);
}

/* A header that is being pushed out goes under a bar that is stuck above it: a button in it cannot be seen there. */
static void test_sticky_header_under_a_bar(void)
{
    StPage_ t;
    LnvNode bar, bar_button, sec, hdr, button, next, below;
    float y;
    st_page_open_(&t, 300.0f);
    bar = st_page_add_(&t, LNV_WIDGET_PANEL, t.col, 40.0f);
    st_page_stick_(&t, bar, LNV_PROP_STICKY_TOP, 0.0f);
    bar_button = st_page_add_(&t, LNV_WIDGET_BUTTON, bar, 28.0f);
    sec = st_page_add_(&t, LNV_WIDGET_COLUMN, t.col, 0.0f);
    hdr = st_page_add_(&t, LNV_WIDGET_PANEL, sec, 40.0f);
    st_page_stick_(&t, hdr, LNV_PROP_STICKY_TOP, 40.0f);
    button = st_page_add_(&t, LNV_WIDGET_BUTTON, hdr, 28.0f);
    (void)st_page_add_(&t, LNV_WIDGET_PANEL, sec, 200.0f);
    next = st_page_add_(&t, LNV_WIDGET_COLUMN, t.col, 0.0f);
    below = st_page_add_(&t, LNV_WIDGET_BUTTON, next, 40.0f);
    (void)st_page_add_(&t, LNV_WIDGET_PANEL, next, 900.0f);
    st_page_frame_(&t);
    for (y = 190.0f; y <= 290.0f; y += 10.0f) {
        LNV_CHECK_OK(lnv_scroll_view_scroll_to(t.ui, t.sv, lnv_vec2(0.0f, y), false));
        st_page_frame_(&t);
        LNV_CHECK_OK(lnv_node_focus(t.ui, below, LNV_FOCUS_PROGRAM));
        LNV_CHECK(lnv_ui_move_focus(t.ui, LNV_FOCUS_PREV));
        LNV_CHECK_EQ_U64(lnv_ui_focused(t.ui).id, button.id);
        st_page_frame_(&t);
        LNV_CHECK(st_page_top_(&t, button) >= st_page_top_(&t, bar) + 40.0f);
        if (y == 190.0f) LNV_CHECK(st_page_offset_(&t, t.sv) == y);   /* it was seen */

        /* But the bar is over the header: for a button in the bar there is nothing to do. */
        LNV_CHECK_OK(lnv_scroll_view_scroll_to(t.ui, t.sv, lnv_vec2(0.0f, y), false));
        st_page_frame_(&t);
        LNV_CHECK(lnv_ui_move_focus(t.ui, LNV_FOCUS_PREV));
        LNV_CHECK_EQ_U64(lnv_ui_focused(t.ui).id, bar_button.id);
        LNV_CHECK(st_page_offset_(&t, t.sv) == y);
    }
    st_page_close_(&t);
}

/* Where the only red thing is that a page of 128 by 128 shows. */
static bool st_red_(const StGpuFixture_ *f, uint32_t *out_from, uint32_t *out_to)
{
    uint32_t from, to, y;
    for (from = 0u; from < ST_RT_H && st_gpu_px_(f, 40u, from).r < 100u; ++from) {}
    for (to = from; to < ST_RT_H && st_gpu_px_(f, 40u, to).r >= 100u; ++to) {}
    for (y = to; y < ST_RT_H; ++y) {
        if (st_gpu_px_(f, 40u, y).r >= 100u) return false;
    }
    *out_from = from;
    *out_to = to;
    return to > from;
}

/* What fades out does that where it was seen: a group with its header, and a header that is on its way to another place while it
 * is stuck. */
static void test_sticky_fades_where_it_is(void)
{
    uint32_t how, slides;
    for (slides = 0u; slides < 2u; ++slides) {
        for (how = 0u; how < 3u; ++how) {   /* hidden, collapsed, destroyed */
            StGpuFixture_ f;
            LnvNode sv = {0u}, col = {0u}, sec = {0u}, above = {0u}, hdr = {0u}, body = {0u}, rest = {0u}, goes;
            LnvNode *const parts[4] = {&above, &hdr, &body, &rest};
            static const float k_heights[4] = {60.0f, 30.0f, 400.0f, 600.0f};
            LnvValue red = lnv_value_brush(lnv_paint_solid(lnv_color8(240u, 0u, 0u, 255u)));
            LnvValue fade = lnv_value_flags(1u /* fade */), v;
            uint32_t i, from = 0u, to = 0u, was = 0u;

            st_gpu_open_(&f);
            LNV_REQUIRE(lnv_ui_enable_motion(f.ui) == LNV_OK);
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_SCROLL_VIEW, &sv) == LNV_OK);
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &sec) == LNV_OK);
            for (i = 0u; i < 4u; ++i) {   /* only the header is seen */
                LNV_REQUIRE(lnv_node_create(f.ui, i == 1u ? LNV_WIDGET_PANEL : LNV_WIDGET_STACK, parts[i]) == LNV_OK);
                LNV_CHECK_OK(lnv_node_set_length(f.ui, *parts[i], LNV_PROP_HEIGHT, lnv_length_dp(k_heights[i])));
                LNV_CHECK_OK(lnv_node_append(f.ui, i == 3u ? col : sec, *parts[i]));
            }
            LNV_CHECK_OK(lnv_node_set(f.ui, hdr, LNV_PROP_BACKGROUND, &red));
            st_set_thickness_(f.ui, hdr, LNV_PROP_BORDER_THICKNESS, lnv_thickness_all(0.0f));
            LNV_CHECK_OK(lnv_node_insert_before(f.ui, col, sec, rest));
            LNV_CHECK_OK(lnv_node_append(f.ui, sv, col));
            LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), sv));
            LNV_CHECK_OK(lnv_node_set_length(f.ui, sv, LNV_PROP_HEIGHT, lnv_length_dp(128.0f)));
            LNV_CHECK_OK(lnv_node_set_enum(f.ui, hdr, LNV_PROP_STICKY, LNV_PROP_STICKY_TOP));
            LNV_CHECK_OK(lnv_node_set_float(f.ui, hdr, LNV_PROP_STICKY_OFFSET, 50.0f));
            goes = slides != 0u ? hdr : sec;
            memset(&v, 0, sizeof(v));
            v.type = LNV_VALUE_DURATION;
            v.u.duration_ns = 4000LL * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_node_set(f.ui, goes, LNV_PROP_EXIT_MOTION, &fade));
            LNV_CHECK_OK(lnv_node_set(f.ui, goes, LNV_PROP_MOTION_DURATION, &v));
            LNV_CHECK_OK(lnv_node_set_bool(f.ui, hdr, LNV_PROP_MOVE_MOTION, true));
            st_gpu_draw_(&f);
            if (slides != 0u) {   /* it begins to go down by 30 before it is stuck, and is nearly where it was for a long time */
                LNV_CHECK_OK(lnv_node_set_length(f.ui, above, LNV_PROP_HEIGHT, lnv_length_dp(90.0f)));
                st_gpu_draw_(&f);
            }
            LNV_CHECK_OK(lnv_scroll_view_scroll_to(f.ui, sv, lnv_vec2(0.0f, 200.0f), false));
            st_gpu_draw_(&f);
            LNV_CHECK(st_red_(&f, &was, &to));
            if (slides == 0u) LNV_CHECK(was == 50u && to == 80u);
            if (how == 2u) lnv_node_destroy(f.ui, goes);
            else LNV_CHECK_OK(lnv_node_set_enum(f.ui, goes, LNV_PROP_VISIBILITY, how == 0u ? LNV_PROP_VISIBILITY_HIDDEN : LNV_PROP_VISIBILITY_COLLAPSED));
            for (i = 0u; i < 2u; ++i) {
                st_gpu_draw_(&f);
                LNV_CHECK(st_red_(&f, &from, &to));
                LNV_CHECK(to - from == 30u && from + 2u >= was && from <= was + 2u);
            }
            st_gpu_close_(&f);
        }
    }
}

/* What is above a stuck header gets higher: the header is where it was, also if it slides to its places. */
static void test_sticky_stuck_does_not_slide(void)
{
    StPage_ t;
    LnvNode above, hdr;
    uint32_t i;
    st_page_open_(&t, 200.0f);
    LNV_REQUIRE(lnv_ui_enable_motion(t.ui) == LNV_OK);
    above = st_page_add_(&t, LNV_WIDGET_PANEL, t.col, 30.0f);
    hdr = st_page_add_(&t, LNV_WIDGET_PANEL, t.col, 20.0f);
    (void)st_page_add_(&t, LNV_WIDGET_PANEL, t.col, 900.0f);
    st_page_stick_(&t, hdr, LNV_PROP_STICKY_TOP, 0.0f);
    LNV_CHECK_OK(lnv_node_set_bool(t.ui, hdr, LNV_PROP_MOVE_MOTION, true));
    st_page_frame_(&t);
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(t.ui, t.sv, lnv_vec2(0.0f, 200.0f), false));
    st_page_frame_(&t);
    LNV_CHECK_OK(lnv_node_set_length(t.ui, above, LNV_PROP_HEIGHT, lnv_length_dp(90.0f)));
    for (i = 0u; i < 4u; ++i) {
        st_page_frame_(&t);
        LNV_CHECK(fabsf(lnv_uimotion_drawn_rect_(t.ui, lnv_ui_get_node_(t.ui, hdr), NULL).y - 200.0f) < 0.01f);
    }
    LNV_CHECK_OK(lnv_node_set_length(t.ui, above, LNV_PROP_HEIGHT, lnv_length_dp(300.0f)));   /* and now it is not stuck any more */
    st_page_frame_(&t);
    LNV_CHECK(fabsf(lnv_uimotion_drawn_rect_(t.ui, lnv_ui_get_node_(t.ui, hdr), NULL).y - 300.0f) < 0.01f);
    LNV_CHECK_OK(lnv_node_set_length(t.ui, above, LNV_PROP_HEIGHT, lnv_length_dp(340.0f)));   /* so this is a slide */
    st_page_frame_(&t);
    LNV_CHECK(lnv_uimotion_drawn_rect_(t.ui, lnv_ui_get_node_(t.ui, hdr), NULL).y < 330.0f);
    st_page_close_(&t);
}

/* A stuck header that is taken out and put in again at the same place is where it was: nothing slides. */
static void test_sticky_put_in_again(void)
{
    StPage_ t;
    LnvNode hdr, body;
    st_page_open_(&t, 200.0f);
    LNV_REQUIRE(lnv_ui_enable_motion(t.ui) == LNV_OK);
    hdr = st_page_add_(&t, LNV_WIDGET_PANEL, t.col, 20.0f);
    body = st_page_add_(&t, LNV_WIDGET_PANEL, t.col, 900.0f);
    st_page_stick_(&t, hdr, LNV_PROP_STICKY_TOP, 0.0f);
    LNV_CHECK_OK(lnv_node_set_bool(t.ui, hdr, LNV_PROP_MOVE_MOTION, true));
    st_page_frame_(&t);
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(t.ui, t.sv, lnv_vec2(0.0f, 100.0f), false));
    st_page_frame_(&t);
    LNV_CHECK_OK(lnv_node_detach(t.ui, hdr));
    LNV_CHECK_OK(lnv_node_insert_before(t.ui, t.col, hdr, body));
    st_page_frame_(&t);
    LNV_CHECK(fabsf(lnv_uimotion_drawn_rect_(t.ui, lnv_ui_get_node_(t.ui, hdr), NULL).y - 100.0f) < 1.0f);
    st_page_frame_(&t);
    LNV_CHECK(fabsf(lnv_uimotion_drawn_rect_(t.ui, lnv_ui_get_node_(t.ui, hdr), NULL).y - 100.0f) < 1.0f);
    st_page_close_(&t);
}

/* A bar with a text field at the bottom comes up with the keyboard, and the page does not run to its end. */
static void test_sticky_bar_and_keyboard(void)
{
    StPage_ t;
    LnvNode bar, field;
    LnvUiSafeInsets in = lnv_ui_safe_insets_default();
    float y;
    uint32_t i;
    st_page_open_(&t, 400.0f);
    (void)st_page_add_(&t, LNV_WIDGET_PANEL, t.col, 3000.0f);
    bar = st_page_add_(&t, LNV_WIDGET_PANEL, t.col, 44.0f);
    st_page_stick_(&t, bar, LNV_PROP_STICKY_BOTTOM, 0.0f);
    field = st_page_add_(&t, LNV_WIDGET_TEXT_FIELD, bar, 0.0f);
    LNV_CHECK_OK(lnv_ui_set_safe_area_mode(t.ui, LNV_SAFE_AREA_MANUAL));
    st_page_frame_(&t);
    LNV_CHECK(st_page_top_(&t, bar) == 356.0f);
    LNV_CHECK_OK(lnv_node_focus(t.ui, field, LNV_FOCUS_POINTER));
    st_page_frame_(&t);
    in.ime.bottom = 160.0f;
    in.ime_visible = true;
    LNV_CHECK_OK(lnv_ui_set_safe_insets(t.ui, &in));
    st_page_frame_(&t);
    LNV_CHECK(st_page_top_(&t, bar) + 44.0f <= 240.0f);
    y = st_page_offset_(&t, t.sv);
    LNV_CHECK(y <= 160.0f + 12.0f);
    for (i = 0u; i < 5u; ++i) st_page_frame_(&t);
    LNV_CHECK(st_page_offset_(&t, t.sv) == y);
    in.ime.bottom = 0.0f;
    in.ime_visible = false;
    LNV_CHECK_OK(lnv_ui_set_safe_insets(t.ui, &in));
    st_page_frame_(&t);
    LNV_CHECK(st_page_top_(&t, bar) == 356.0f);
    st_page_close_(&t);
}

/* A keyboard comes up in many steps, each with another height. What it does not cover is not measured and not arranged for it. */
static void test_sticky_keyboard_lays_out_nothing(void)
{
    StPage_ t;
    LnvWidgetClassId cls = 0u;
    LnvWidgetClassDesc cdesc = lnv_widget_class_desc_default();
    LnvWidgetCallbacks ccb = lnv_widget_callbacks_init();
    LnvUiSafeInsets in = lnv_ui_safe_insets_default();
    LnvNode beside, inside, field, top;
    const StCountState_ *b, *i;
    StCountState_ b0, i0;
    uint32_t step;
    st_page_open_(&t, 300.0f);
    ccb.measure = st_count_measure_;
    ccb.arrange = st_count_arrange_;
    cdesc.name = "StickyCountLeaf";
    cdesc.base = "Control";
    cdesc.state_size = sizeof(StCountState_);
    cdesc.state_align = LNV_ALIGNOF(StCountState_);
    cdesc.callbacks = &ccb;
    LNV_REQUIRE(lnv_ui_register_widget(t.ui, &cdesc, &cls) == LNV_OK);
    beside = st_page_add_(&t, cls, lnv_ui_root(t.ui), 20.0f);
    inside = st_page_add_(&t, cls, t.col, 20.0f);
    top = st_page_add_(&t, LNV_WIDGET_TEXT_FIELD, t.col, 30.0f);
    (void)st_page_add_(&t, LNV_WIDGET_PANEL, t.col, 150.0f);
    field = st_page_add_(&t, LNV_WIDGET_TEXT_FIELD, t.col, 30.0f);
    in.safe.top = 30.0f;
    LNV_CHECK_OK(lnv_ui_set_safe_insets(t.ui, &in));
    LNV_CHECK_OK(lnv_node_focus(t.ui, top, LNV_FOCUS_POINTER));
    st_page_frame_(&t);
    st_page_frame_(&t);
    b = (const StCountState_ *)lnv_ui_get_node_(t.ui, beside)->widget_state;
    i = (const StCountState_ *)lnv_ui_get_node_(t.ui, inside)->widget_state;
    LNV_CHECK(b->measure_count > 0u && i->measure_count > 0u);
    b0 = *b;
    i0 = *i;
    in.ime_visible = true;
    for (step = 1u; step <= 20u; ++step) {                 /* the field is above all of it: nothing on the page moves */
        in.ime.bottom = 5.0f * (float)step;
        LNV_CHECK_OK(lnv_ui_set_safe_insets(t.ui, &in));
        LNV_CHECK((t.ui->tree_dirty & (LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_ARRANGE)) == 0u);
        st_page_frame_(&t);
    }
    LNV_CHECK(b->measure_count == b0.measure_count && b->arrange_count == b0.arrange_count);
    LNV_CHECK(i->measure_count == i0.measure_count && i->arrange_count == i0.arrange_count);
    LNV_CHECK(st_page_offset_(&t, t.sv) == 0.0f);
    LNV_CHECK_OK(lnv_node_focus(t.ui, field, LNV_FOCUS_POINTER));
    st_page_frame_(&t);
    for (step = 1u; step <= 10u; ++step) {                 /* this one is behind it: the page scrolls, and nothing in it is measured */
        in.ime.bottom = 100.0f + 10.0f * (float)step;
        LNV_CHECK_OK(lnv_ui_set_safe_insets(t.ui, &in));
        st_page_frame_(&t);
        LNV_CHECK(st_page_top_(&t, field) + 30.0f <= 400.0f - in.ime.bottom);
    }
    LNV_CHECK(st_page_offset_(&t, t.sv) > 0.0f);
    LNV_CHECK(b->measure_count == b0.measure_count && b->arrange_count == b0.arrange_count);
    LNV_CHECK(i->measure_count == i0.measure_count && i->arrange_count == i0.arrange_count);
    in.safe.top = 50.0f;                                   /* and this moves everything */
    LNV_CHECK_OK(lnv_ui_set_safe_insets(t.ui, &in));
    st_page_frame_(&t);
    LNV_CHECK(fabsf(lnv_node_window_bounds(t.ui, t.sv).y - 50.0f) < 0.5f);
    st_page_close_(&t);
}

LNV_TEST_SUITE(ui_sticky) = {
    {"ui.sticky.random_oracle", test_sticky_random_oracle},
    {"ui.sticky.draw_hit_zorder_and_oom", test_sticky_draw_hit_zorder_and_oom},
    {"ui.sticky.lifecycle_elastic_binding_and_motion", test_sticky_lifecycle_elastic_binding_and_motion},
    {"ui.sticky.focus_avoids_stuck", test_sticky_focus_avoids_stuck},
    {"ui.sticky.side_and_pixels", test_sticky_side_and_pixels},
    {"ui.sticky.goes_where_it_is", test_sticky_goes_where_it_is},
    {"ui.sticky.back_to_a_header", test_sticky_back_to_a_header},
    {"ui.sticky.view_in_a_view", test_sticky_view_in_a_view},
    {"ui.sticky.tabs_in_one_frame", test_sticky_tabs_in_one_frame},
    {"ui.sticky.page_stays", test_sticky_page_stays},
    {"ui.sticky.header_under_a_bar", test_sticky_header_under_a_bar},
    {"ui.sticky.fades_where_it_is", test_sticky_fades_where_it_is},
    {"ui.sticky.stuck_does_not_slide", test_sticky_stuck_does_not_slide},
    {"ui.sticky.put_in_again", test_sticky_put_in_again},
    {"ui.sticky.bar_and_keyboard", test_sticky_bar_and_keyboard},
    {"ui.sticky.keyboard_lays_out_nothing", test_sticky_keyboard_lays_out_nothing},
    {"ui.sticky.list_random_edits", test_sticky_list_random_edits},
    {"ui.sticky.list_random_million", test_sticky_list_random_million},
    {"ui.sticky.list_scroll_draw_hit_motion_drop_sem", test_sticky_list_scroll_draw_hit_motion_drop_sem},
};
LNV_TEST_SUITE_COUNT(ui_sticky);
