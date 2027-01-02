/*
 * Lunivect UI layout engine & built-in container tests (T2-UI-01 PR 3, RFC-0011 §5, §6.2).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/ui.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_widgets.h"
#include "lunivect/ui_workbench.h"

#include <stdlib.h>
#include <math.h>
#include <string.h>

static LnvValue v_len_dp(float x)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_LENGTH;
    v.u.length = lnv_length_dp(x);
    return v;
}

static LnvValue v_len(float x, LnvLengthUnit u)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_LENGTH;
    v.u.length = lnv_length(x, u);
    return v;
}

static LnvValue v_f(float x)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_FLOAT;
    v.u.f = x;
    return v;
}

static LnvValue v_i(int32_t x)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_INT32;
    v.u.i = x;
    return v;
}

static LnvValue v_b(bool b)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_BOOL;
    v.u.b = b;
    return v;
}

static LnvValue v_e(uint32_t bits)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_ENUM;
    v.u.bits = bits;
    return v;
}

static LnvValue v_thick(float l, float t, float r, float b)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = lnv_thickness(l, t, r, b);
    return v;
}

static void step_frame(LnvUi *ui, int64_t t_ns, float w, float h, float scale)
{
    LnvUiFrameInfo fi;
    memset(&fi, 0, sizeof(fi));
    fi.size = (uint32_t)sizeof(fi);
    fi.time_ns = t_ns;
    fi.width = w;
    fi.height = h;
    fi.content_scale = scale;
    LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(ui));
}

/* Custom baseline-reporting leaf widget for Row crossAlign=baseline tests. */
typedef struct BaselineLeafSpec {
    float pref_w;
    float pref_h;
    float baseline;
} BaselineLeafSpec;

static uint32_t g_leaf_measures;       /* all there have been */

static LnvMeasureResult baseline_leaf_measure(const LnvWidgetSelf *self, LnvConstraints c)
{
    const BaselineLeafSpec *st = (const BaselineLeafSpec *)lnv_node_user(self->ui, self->node);
    LnvMeasureResult r;
    LNV_UNUSED(c);
    g_leaf_measures++;
    r.size = st != NULL ? lnv_vec2(st->pref_w, st->pref_h) : lnv_vec2(0.0f, 0.0f);
    r.baseline = st != NULL ? st->baseline : NAN;
    return r;
}

/* Counting allocator (with optional OOM injection) to verify zero steady-state allocs and OOM propagation. */
typedef struct LayAllocStats {
    uint32_t alloc_count;
    uint32_t realloc_count;
    uint32_t free_count;
    bool fail_next_alloc;
} LayAllocStats;

static void *lay_alloc_fn(void *user, size_t size, size_t align)
{
    LayAllocStats *st = (LayAllocStats *)user;
    void *p;
    if (st->fail_next_alloc) return NULL;
    p = lnv_alloc(lnv_default_allocator(), size, align);
    if (p != NULL) st->alloc_count++;
    return p;
}

static void *lay_realloc_fn(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    LayAllocStats *st = (LayAllocStats *)user;
    void *p;
    if (st->fail_next_alloc) return NULL;
    p = lnv_realloc(lnv_default_allocator(), ptr, old_size, new_size, align);
    if (p != NULL) st->realloc_count++;
    return p;
}

static void lay_free_fn(void *user, void *ptr, size_t size, size_t align)
{
    LayAllocStats *st = (LayAllocStats *)user;
    if (ptr != NULL) st->free_count++;
    lnv_free(lnv_default_allocator(), ptr, size, align);
}

/* Custom container widget to test measure/arrange child APIs, cache hits, and immutability. */
typedef struct ProbeWidgetState {
    uint32_t measure_calls;
    uint32_t arrange_calls;
    bool test_mutations;
    LnvResult mutate_set_rc;
    LnvResult mutate_create_rc;
    LnvResult mutate_state_rc;
    LnvResult arrange_set_rc;
    LnvMeasureResult wrong_phase_measure;
} ProbeWidgetState;

static LnvMeasureResult probe_measure(const LnvWidgetSelf *self, LnvConstraints c)
{
    ProbeWidgetState *st = (ProbeWidgetState *)lnv_node_user(self->ui, self->node);
    LnvMeasureResult out = {lnv_vec2(40.0f, 20.0f), 14.0f};
    LnvNode child = lnv_node_first_child(self->ui, self->node);
    if (st != NULL) st->measure_calls++;

    if (st != NULL && st->test_mutations) {
        LnvValue v = v_len_dp(99.0f);
        LnvNode dummy = {0u};
        st->mutate_set_rc = lnv_node_set(self->ui, self->node, LNV_PROP_WIDTH, &v);
        st->mutate_create_rc = lnv_node_create(self->ui, LNV_WIDGET_ROW, &dummy);
        st->mutate_state_rc = lnv_node_set_state(self->ui, self->node, LNV_STATE_CHECKED, true);
        /* Calling arrange_child in measure phase must be rejected cleanly without crashing. */
        if (child.id != 0u) lnv_widget_arrange_child(self, child, lnv_rect(0.0f, 0.0f, 10.0f, 10.0f));
    }

    if (child.id != 0u) {
        LnvMeasureResult cm = lnv_widget_measure_child(self, child, c);
        out.size.x = fmaxf(out.size.x, cm.size.x + 10.0f);
        out.size.y = fmaxf(out.size.y, cm.size.y + 10.0f);
    }
    return out;
}

static void probe_arrange(const LnvWidgetSelf *self, LnvRect r)
{
    ProbeWidgetState *st = (ProbeWidgetState *)lnv_node_user(self->ui, self->node);
    LnvNode child = lnv_node_first_child(self->ui, self->node);
    if (st != NULL) st->arrange_calls++;

    if (st != NULL && st->test_mutations) {
        LnvValue v = v_len_dp(88.0f);
        LnvConstraints dc = {0.0f, 100.0f, 0.0f, 100.0f};
        st->arrange_set_rc = lnv_node_set(self->ui, self->node, LNV_PROP_HEIGHT, &v);
        /* Calling measure_child in arrange phase must return zero safely. */
        if (child.id != 0u) st->wrong_phase_measure = lnv_widget_measure_child(self, child, dc);
    }

    if (child.id != 0u) {
        lnv_widget_arrange_child(
            self, child, lnv_rect(r.x + 5.0f, r.y + 5.0f, fmaxf(0.0f, r.w - 10.0f), fmaxf(0.0f, r.h - 10.0f)));
    }
}

/* --------------------------------------------------------------------------------------------- */
static void test_units_box_visibility_snap(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud;
    LnvNode root, row, a, b, c_node, hidden_n, collapsed_n, snap_row, s1, s2, s3;
    LnvRect rb, wb;
    LnvValue v;

    LNV_CHECK_OK(lnv_context_create(NULL, &ctx));
    memset(&ud, 0, sizeof(ud));
    ud.size = (uint32_t)sizeof(ud);
    LNV_CHECK_OK(lnv_ui_create(ctx, &ud, &ui));

    /* Register layout and basic groups twice (both idempotent). */
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_BASIC));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_BASIC));

    root = lnv_ui_root(ui);
    v = v_f(20.0f);
    LNV_CHECK_OK(lnv_node_set(ui, root, LNV_PROP_FONT_SIZE, &v));

    /* Container with padding=10 and borderThickness=2 -> inset=12 on all sides. */
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ROW, &row));
    v = v_len_dp(400.0f);
    LNV_CHECK_OK(lnv_node_set(ui, row, LNV_PROP_WIDTH, &v));
    v = v_len_dp(200.0f);
    LNV_CHECK_OK(lnv_node_set(ui, row, LNV_PROP_HEIGHT, &v));
    v = v_e(1u); /* start */
    LNV_CHECK_OK(lnv_node_set(ui, row, LNV_PROP_H_ALIGN, &v));
    LNV_CHECK_OK(lnv_node_set(ui, row, LNV_PROP_V_ALIGN, &v));
    v = v_thick(10.0f, 10.0f, 10.0f, 10.0f);
    LNV_CHECK_OK(lnv_node_set(ui, row, LNV_PROP_PADDING, &v));
    v = v_thick(2.0f, 2.0f, 2.0f, 2.0f);
    LNV_CHECK_OK(lnv_node_set(ui, row, LNV_PROP_BORDER_THICKNESS, &v));
    LNV_CHECK_OK(lnv_node_append(ui, root, row));

    /* Child A: 50% of the content width of the row without its margin ((400 - 24 - 8) / 2 = 184dp); height=2em (40dp); margin=4. */
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &a));
    v = v_len(50.0f, LNV_UNIT_PERCENT);
    LNV_CHECK_OK(lnv_node_set(ui, a, LNV_PROP_WIDTH, &v));
    v = v_len_dp(30.0f);
    LNV_CHECK_OK(lnv_node_set(ui, a, LNV_PROP_MIN_WIDTH, &v));
    v = v_len(2.0f, LNV_UNIT_EM);
    LNV_CHECK_OK(lnv_node_set(ui, a, LNV_PROP_HEIGHT, &v));
    v = v_thick(4.0f, 4.0f, 4.0f, 4.0f);
    LNV_CHECK_OK(lnv_node_set(ui, a, LNV_PROP_MARGIN, &v));
    LNV_CHECK_OK(lnv_node_append(ui, row, a));

    /* Child B: 40px width (40dp at 1x, 20dp at 2x), maxWidth=35dp -> 35dp at 1x, 20dp at 2x. */
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &b));
    v = v_len(40.0f, LNV_UNIT_PX);
    LNV_CHECK_OK(lnv_node_set(ui, b, LNV_PROP_WIDTH, &v));
    v = v_len_dp(35.0f);
    LNV_CHECK_OK(lnv_node_set(ui, b, LNV_PROP_MAX_WIDTH, &v));
    v = v_len(50.0f, LNV_UNIT_PERCENT); /* 50% of finite content height (200 - 24 = 176) = 88dp */
    LNV_CHECK_OK(lnv_node_set(ui, b, LNV_PROP_HEIGHT, &v));
    LNV_CHECK_OK(lnv_node_append(ui, row, b));

    /* Hidden child still takes space (25dp); Collapsed child takes 0 space. */
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &hidden_n));
    v = v_len_dp(25.0f);
    LNV_CHECK_OK(lnv_node_set(ui, hidden_n, LNV_PROP_WIDTH, &v));
    v = v_e(1u); /* hidden */
    LNV_CHECK_OK(lnv_node_set(ui, hidden_n, LNV_PROP_VISIBILITY, &v));
    LNV_CHECK_OK(lnv_node_append(ui, row, hidden_n));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &collapsed_n));
    v = v_len_dp(100.0f);
    LNV_CHECK_OK(lnv_node_set(ui, collapsed_n, LNV_PROP_WIDTH, &v));
    v = v_e(2u); /* collapsed */
    LNV_CHECK_OK(lnv_node_set(ui, collapsed_n, LNV_PROP_VISIBILITY, &v));
    LNV_CHECK_OK(lnv_node_append(ui, row, collapsed_n));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &c_node));
    v = v_len_dp(20.0f);
    LNV_CHECK_OK(lnv_node_set(ui, c_node, LNV_PROP_WIDTH, &v));
    LNV_CHECK_OK(lnv_node_append(ui, row, c_node));

    step_frame(ui, 1000000LL, 800.0f, 600.0f, 1.0f);

    rb = lnv_node_bounds(ui, a);
    LNV_CHECK_NEAR(rb.x, 16.0f, 1e-4f); /* inset 12 + margin 4 */
    LNV_CHECK_NEAR(rb.y, 16.0f, 1e-4f);
    LNV_CHECK_NEAR(rb.w, 184.0f, 1e-4f);
    LNV_CHECK_NEAR(rb.h, 40.0f, 1e-4f); /* 2em * 20dp */

    rb = lnv_node_bounds(ui, b);
    LNV_CHECK_NEAR(rb.x, 204.0f, 1e-4f); /* 12 + (184 + 8) */
    LNV_CHECK_NEAR(rb.w, 35.0f, 1e-4f); /* 40px clamped to maxWidth 35 */
    LNV_CHECK_NEAR(rb.h, 88.0f, 1e-4f); /* 50% of 176 */

    rb = lnv_node_bounds(ui, hidden_n);
    LNV_CHECK_NEAR(rb.x, 239.0f, 1e-4f);
    LNV_CHECK_NEAR(rb.w, 25.0f, 1e-4f);

    rb = lnv_node_bounds(ui, collapsed_n);
    LNV_CHECK_NEAR(rb.w, 0.0f, 1e-4f);
    LNV_CHECK_NEAR(rb.h, 0.0f, 1e-4f);

    rb = lnv_node_bounds(ui, c_node);
    LNV_CHECK_NEAR(rb.x, 264.0f, 1e-4f); /* immediately after hidden_n (239 + 25), skipping collapsed_n */
    LNV_CHECK_NEAR(rb.w, 20.0f, 1e-4f);

    /* Changing inherited root fontSize 20 -> 10 MUST dirty descendants and shrink A (height: 2em) from 40dp to 20dp! */
    v = v_f(10.0f);
    LNV_CHECK_OK(lnv_node_set(ui, root, LNV_PROP_FONT_SIZE, &v));
    step_frame(ui, 1500000LL, 800.0f, 600.0f, 1.0f);
    rb = lnv_node_bounds(ui, a);
    LNV_CHECK_NEAR(rb.h, 20.0f, 1e-4f);

    /* Switching content_scale to 2.0 invalidates px measures -> 40px becomes 20dp! */
    step_frame(ui, 2000000LL, 800.0f, 600.0f, 2.0f);
    rb = lnv_node_bounds(ui, b);
    LNV_CHECK_NEAR(rb.w, 20.0f, 1e-4f);

    /* Physical-pixel edge snapping at 1.5x DPI: 3 adjacent 100.1dp siblings have 0 gap! */
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ROW, &snap_row));
    v = v_e(1u);
    LNV_CHECK_OK(lnv_node_set(ui, snap_row, LNV_PROP_H_ALIGN, &v));
    LNV_CHECK_OK(lnv_node_set(ui, snap_row, LNV_PROP_V_ALIGN, &v));
    LNV_CHECK_OK(lnv_node_append(ui, root, snap_row));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &s1));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &s2));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &s3));
    v = v_len_dp(100.1f);
    LNV_CHECK_OK(lnv_node_set(ui, s1, LNV_PROP_WIDTH, &v));
    LNV_CHECK_OK(lnv_node_set(ui, s2, LNV_PROP_WIDTH, &v));
    LNV_CHECK_OK(lnv_node_set(ui, s3, LNV_PROP_WIDTH, &v));
    v = v_len_dp(30.3f);
    LNV_CHECK_OK(lnv_node_set(ui, s1, LNV_PROP_HEIGHT, &v));
    LNV_CHECK_OK(lnv_node_set(ui, s2, LNV_PROP_HEIGHT, &v));
    LNV_CHECK_OK(lnv_node_set(ui, s3, LNV_PROP_HEIGHT, &v));
    LNV_CHECK_OK(lnv_node_append(ui, snap_row, s1));
    LNV_CHECK_OK(lnv_node_append(ui, snap_row, s2));
    LNV_CHECK_OK(lnv_node_append(ui, snap_row, s3));

    step_frame(ui, 3000000LL, 800.0f, 600.0f, 1.5f);
    {
        LnvRect r1 = lnv_node_window_bounds(ui, s1);
        LnvRect r2 = lnv_node_window_bounds(ui, s2);
        LnvRect r3 = lnv_node_window_bounds(ui, s3);
        LNV_CHECK_NEAR(r1.x + r1.w, r2.x, 1e-4f);
        LNV_CHECK_NEAR(r2.x + r2.w, r3.x, 1e-4f);
        /* Every edge lies on an exact 1/1.5 physical pixel grid. */
        LNV_CHECK_NEAR(r1.w * 1.5f, floorf(r1.w * 1.5f + 0.5f), 1e-4f);
        LNV_CHECK_NEAR(r2.x * 1.5f, floorf(r2.x * 1.5f + 0.5f), 1e-4f);
        LNV_CHECK_NEAR(r3.h * 1.5f, floorf(r3.h * 1.5f + 0.5f), 1e-4f);
    }

    /* Check window_bounds vs local bounds consistency. */
    wb = lnv_node_window_bounds(ui, a);
    rb = lnv_node_bounds(ui, a);
    LNV_CHECK_NEAR(wb.x, rb.x, 1e-4f);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* --------------------------------------------------------------------------------------------- */
static void test_row_and_column(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud;
    LnvWidgetCallbacks bl_cb;
    LnvWidgetClassDesc bl_desc;
    LnvWidgetClassId bl_cls = 0u;
    LnvNode root, row, c1, c2, c3, bl_row, bl1, bl2, wrap_row, col;
    BaselineLeafSpec bl_spec1, bl_spec2;
    LnvValue v;
    uint32_t m;

    LNV_CHECK_OK(lnv_context_create(NULL, &ctx));
    memset(&ud, 0, sizeof(ud));
    ud.size = (uint32_t)sizeof(ud);
    LNV_CHECK_OK(lnv_ui_create(ctx, &ud, &ui));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT));

    memset(&bl_cb, 0, sizeof(bl_cb));
    bl_cb.size = (uint32_t)sizeof(bl_cb);
    bl_cb.measure = baseline_leaf_measure;

    memset(&bl_desc, 0, sizeof(bl_desc));
    bl_desc.size = (uint32_t)sizeof(bl_desc);
    bl_desc.name = "BaselineLeaf";
    bl_desc.base = "Control";
    bl_desc.content = LNV_CONTENT_NONE;
    bl_desc.callbacks = &bl_cb;
    LNV_CHECK_OK(lnv_ui_register_widget(ui, &bl_desc, &bl_cls));

    root = lnv_ui_root(ui);

    /* 1. Row with gap=10 and fill weights 1:2 across 320dp -> fixed 50 + gaps 20 -> rem 250 -> 50, 83.33, 166.67. */
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ROW, &row));
    v = v_len_dp(320.0f);
    LNV_CHECK_OK(lnv_node_set(ui, row, LNV_PROP_WIDTH, &v));
    v = v_len_dp(60.0f);
    LNV_CHECK_OK(lnv_node_set(ui, row, LNV_PROP_HEIGHT, &v));
    v = v_f(10.0f);
    LNV_CHECK_OK(lnv_node_set(ui, row, LNV_PROP_GAP, &v));
    v = v_e(1u);
    LNV_CHECK_OK(lnv_node_set(ui, row, LNV_PROP_H_ALIGN, &v));
    LNV_CHECK_OK(lnv_node_set(ui, row, LNV_PROP_V_ALIGN, &v));
    LNV_CHECK_OK(lnv_node_append(ui, root, row));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &c1));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &c2));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &c3));
    v = v_len_dp(50.0f);
    LNV_CHECK_OK(lnv_node_set(ui, c1, LNV_PROP_WIDTH, &v));
    v = v_len(1.0f, LNV_UNIT_FILL);
    LNV_CHECK_OK(lnv_node_set(ui, c2, LNV_PROP_WIDTH, &v));
    v = v_len(2.0f, LNV_UNIT_FILL);
    LNV_CHECK_OK(lnv_node_set(ui, c3, LNV_PROP_WIDTH, &v));
    LNV_CHECK_OK(lnv_node_append(ui, row, c1));
    LNV_CHECK_OK(lnv_node_append(ui, row, c2));
    LNV_CHECK_OK(lnv_node_append(ui, row, c3));

    step_frame(ui, 1000000LL, 600.0f, 400.0f, 1.0f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, c1).x, 0.0f, 1e-3f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, c1).w, 50.0f, 1e-3f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, c2).x, 60.0f, 1e-3f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, c2).w, 83.0f, 1.0f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, c3).x + lnv_node_bounds(ui, c3).w, 320.0f, 1e-3f);

    /* 2. Test all 6 mainAlign modes with 2 fixed children (40dp each, gap=0, row width=200dp -> extra=120dp). */
    lnv_node_destroy(ui, c3);
    v = v_len_dp(40.0f);
    LNV_CHECK_OK(lnv_node_set(ui, c1, LNV_PROP_WIDTH, &v));
    LNV_CHECK_OK(lnv_node_set(ui, c2, LNV_PROP_WIDTH, &v));
    v = v_len_dp(200.0f);
    LNV_CHECK_OK(lnv_node_set(ui, row, LNV_PROP_WIDTH, &v));
    v = v_f(0.0f);
    LNV_CHECK_OK(lnv_node_set(ui, row, LNV_PROP_GAP, &v));

    {
        const float exp_x1[6] = {0.0f, 60.0f, 120.0f, 0.0f, 30.0f, 40.0f};
        const float exp_x2[6] = {40.0f, 100.0f, 160.0f, 160.0f, 130.0f, 120.0f};
        for (m = 0u; m < 6u; ++m) {
            v = v_e(m);
            LNV_CHECK_OK(lnv_node_set(ui, row, LNV_PROP_MAIN_ALIGN, &v));
            step_frame(ui, (int64_t)(2u + m) * 1000000LL, 600.0f, 400.0f, 1.0f);
            LNV_CHECK_NEAR(lnv_node_bounds(ui, c1).x, exp_x1[m], 1e-3f);
            LNV_CHECK_NEAR(lnv_node_bounds(ui, c2).x, exp_x2[m], 1e-3f);
        }
    }

    /* 3. RTL mirroring on Row (mirror=true reverses order; mirror=false keeps LTR). */
    v = v_e(0u); /* start */
    LNV_CHECK_OK(lnv_node_set(ui, row, LNV_PROP_MAIN_ALIGN, &v));
    v = v_e(2u); /* rtl */
    LNV_CHECK_OK(lnv_node_set(ui, row, LNV_PROP_DIRECTION, &v));
    step_frame(ui, 10000000LL, 600.0f, 400.0f, 1.0f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, c1).x, 160.0f, 1e-3f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, c2).x, 120.0f, 1e-3f);

    v = v_b(false);
    LNV_CHECK_OK(lnv_node_set(ui, row, LNV_PROP_MIRROR, &v));
    step_frame(ui, 11000000LL, 600.0f, 400.0f, 1.0f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, c1).x, 0.0f, 1e-3f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, c2).x, 40.0f, 1e-3f);

    /* 4. Row crossAlign=baseline aligns two custom widgets by reported baseline. */
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ROW, &bl_row));
    v = v_e(4u); /* baseline */
    LNV_CHECK_OK(lnv_node_set(ui, bl_row, LNV_PROP_CROSS_ALIGN, &v));
    v = v_e(1u);
    LNV_CHECK_OK(lnv_node_set(ui, bl_row, LNV_PROP_H_ALIGN, &v));
    LNV_CHECK_OK(lnv_node_set(ui, bl_row, LNV_PROP_V_ALIGN, &v));
    LNV_CHECK_OK(lnv_node_append(ui, root, bl_row));

    LNV_CHECK_OK(lnv_node_create(ui, bl_cls, &bl1));
    LNV_CHECK_OK(lnv_node_create(ui, bl_cls, &bl2));
    bl_spec1.pref_w = 50.0f;
    bl_spec1.pref_h = 40.0f;
    bl_spec1.baseline = 30.0f;
    bl_spec2.pref_w = 50.0f;
    bl_spec2.pref_h = 20.0f;
    bl_spec2.baseline = 12.0f;
    lnv_node_set_user(ui, bl1, &bl_spec1);
    lnv_node_set_user(ui, bl2, &bl_spec2);
    LNV_CHECK_OK(lnv_node_append(ui, bl_row, bl1));
    LNV_CHECK_OK(lnv_node_append(ui, bl_row, bl2));

    step_frame(ui, 12000000LL, 600.0f, 400.0f, 1.0f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, bl1).y, 0.0f, 1e-3f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, bl2).y, 18.0f, 1e-3f); /* 30 - 12 = 18 */

    /* 5. Wrapping Row (width=100, gap=10, three 45dp items -> line 1: 2 items, line 2: 1 item). */
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ROW, &wrap_row));
    v = v_len_dp(100.0f);
    LNV_CHECK_OK(lnv_node_set(ui, wrap_row, LNV_PROP_WIDTH, &v));
    v = v_f(10.0f);
    LNV_CHECK_OK(lnv_node_set(ui, wrap_row, LNV_PROP_GAP, &v));
    v = v_b(true);
    LNV_CHECK_OK(lnv_node_set(ui, wrap_row, LNV_PROP_WRAP, &v));
    v = v_e(1u);
    LNV_CHECK_OK(lnv_node_set(ui, wrap_row, LNV_PROP_H_ALIGN, &v));
    LNV_CHECK_OK(lnv_node_set(ui, wrap_row, LNV_PROP_V_ALIGN, &v));
    LNV_CHECK_OK(lnv_node_append(ui, root, wrap_row));

    {
        LnvNode w[3];
        uint32_t i;
        for (i = 0u; i < 3u; ++i) {
            LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &w[i]));
            v = v_len_dp(45.0f);
            LNV_CHECK_OK(lnv_node_set(ui, w[i], LNV_PROP_WIDTH, &v));
            v = v_len_dp(20.0f);
            LNV_CHECK_OK(lnv_node_set(ui, w[i], LNV_PROP_HEIGHT, &v));
            LNV_CHECK_OK(lnv_node_append(ui, wrap_row, w[i]));
        }
        step_frame(ui, 13000000LL, 600.0f, 400.0f, 1.0f);
        LNV_CHECK_NEAR(lnv_node_bounds(ui, w[0]).y, 0.0f, 1e-3f);
        LNV_CHECK_NEAR(lnv_node_bounds(ui, w[1]).x, 55.0f, 1e-3f);
        LNV_CHECK_NEAR(lnv_node_bounds(ui, w[1]).y, 0.0f, 1e-3f);
        LNV_CHECK_NEAR(lnv_node_bounds(ui, w[2]).x, 0.0f, 1e-3f);
        LNV_CHECK_NEAR(lnv_node_bounds(ui, w[2]).y, 30.0f, 1e-3f);
        LNV_CHECK_NEAR(lnv_node_bounds(ui, wrap_row).h, 50.0f, 1e-3f);
    }

    /* 6. Column vertical weights + crossAlign=center. */
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col));
    v = v_len_dp(200.0f);
    LNV_CHECK_OK(lnv_node_set(ui, col, LNV_PROP_WIDTH, &v));
    LNV_CHECK_OK(lnv_node_set(ui, col, LNV_PROP_HEIGHT, &v));
    v = v_e(2u); /* center */
    LNV_CHECK_OK(lnv_node_set(ui, col, LNV_PROP_CROSS_ALIGN, &v));
    v = v_e(1u);
    LNV_CHECK_OK(lnv_node_set(ui, col, LNV_PROP_H_ALIGN, &v));
    LNV_CHECK_OK(lnv_node_set(ui, col, LNV_PROP_V_ALIGN, &v));
    LNV_CHECK_OK(lnv_node_append(ui, root, col));
    {
        LnvNode k1, k2;
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &k1));
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &k2));
        v = v_len_dp(80.0f);
        LNV_CHECK_OK(lnv_node_set(ui, k1, LNV_PROP_WIDTH, &v));
        v = v_len_dp(40.0f);
        LNV_CHECK_OK(lnv_node_set(ui, k1, LNV_PROP_HEIGHT, &v));
        v = v_len_dp(100.0f);
        LNV_CHECK_OK(lnv_node_set(ui, k2, LNV_PROP_WIDTH, &v));
        v = v_len(1.0f, LNV_UNIT_FILL);
        LNV_CHECK_OK(lnv_node_set(ui, k2, LNV_PROP_HEIGHT, &v));
        LNV_CHECK_OK(lnv_node_append(ui, col, k1));
        LNV_CHECK_OK(lnv_node_append(ui, col, k2));
        step_frame(ui, 14000000LL, 600.0f, 400.0f, 1.0f);
        LNV_CHECK_NEAR(lnv_node_bounds(ui, k1).x, 60.0f, 1e-3f); /* (200-80)/2 */
        LNV_CHECK_NEAR(lnv_node_bounds(ui, k1).h, 40.0f, 1e-3f);
        LNV_CHECK_NEAR(lnv_node_bounds(ui, k2).x, 50.0f, 1e-3f); /* (200-100)/2 */
        LNV_CHECK_NEAR(lnv_node_bounds(ui, k2).y, 40.0f, 1e-3f);
        LNV_CHECK_NEAR(lnv_node_bounds(ui, k2).h, 160.0f, 1e-3f);
    }

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* --------------------------------------------------------------------------------------------- */
static void test_grid_stack_absolute_dock(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud;
    LnvNode root, g1, g2, g1_c0, g1_c1, g1_span, g2_c0, stk, sc, abs_n, ac1, ac2, dock, dl, dt, df;
    LnvGridTrack cols1[3], cols2[2], rows1[2];
    LnvValue v;

    LNV_CHECK_OK(lnv_context_create(NULL, &ctx));
    memset(&ud, 0, sizeof(ud));
    ud.size = (uint32_t)sizeof(ud);
    LNV_CHECK_OK(lnv_ui_create(ctx, &ud, &ui));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT));

    root = lnv_ui_root(ui);

    /* 1. Grid: shared_group="label" across g1 (narrow 40dp) and g2 (wide 120dp), plus auto + star + span! */
    memset(cols1, 0, sizeof(cols1));
    cols1[0].size = lnv_length_auto();
    cols1[0].max_size = INFINITY;
    cols1[0].shared_group = "label";
    cols1[1].size = lnv_length_auto();
    cols1[1].max_size = INFINITY;
    cols1[2].size = lnv_length(1.0f, LNV_UNIT_FILL);
    cols1[2].max_size = INFINITY;

    memset(rows1, 0, sizeof(rows1));
    rows1[0].size = lnv_length_dp(30.0f);
    rows1[0].max_size = INFINITY;
    rows1[1].size = lnv_length_auto();
    rows1[1].max_size = INFINITY;

    memset(cols2, 0, sizeof(cols2));
    cols2[0].size = lnv_length_auto();
    cols2[0].max_size = INFINITY;
    cols2[0].shared_group = "label";
    cols2[1].size = lnv_length(1.0f, LNV_UNIT_FILL);
    cols2[1].max_size = INFINITY;

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_GRID, &g1));
    v = v_len_dp(400.0f);
    LNV_CHECK_OK(lnv_node_set(ui, g1, LNV_PROP_WIDTH, &v));
    v = v_f(10.0f);
    LNV_CHECK_OK(lnv_node_set(ui, g1, LNV_PROP_COLUMN_GAP, &v));
    v = v_f(5.0f);
    LNV_CHECK_OK(lnv_node_set(ui, g1, LNV_PROP_ROW_GAP, &v));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_TRACKS;
    v.u.tracks.items = cols1;
    v.u.tracks.count = 3u;
    LNV_CHECK_OK(lnv_node_set(ui, g1, LNV_PROP_COLUMNS, &v));
    v.u.tracks.items = rows1;
    v.u.tracks.count = 2u;
    LNV_CHECK_OK(lnv_node_set(ui, g1, LNV_PROP_ROWS, &v));
    v = v_e(1u);
    LNV_CHECK_OK(lnv_node_set(ui, g1, LNV_PROP_H_ALIGN, &v));
    LNV_CHECK_OK(lnv_node_set(ui, g1, LNV_PROP_V_ALIGN, &v));
    LNV_CHECK_OK(lnv_node_append(ui, root, g1));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &g1_c0));
    v = v_len_dp(40.0f);
    LNV_CHECK_OK(lnv_node_set(ui, g1_c0, LNV_PROP_WIDTH, &v));
    LNV_CHECK_OK(lnv_node_append(ui, g1, g1_c0));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &g1_c1));
    LNV_CHECK_OK(lnv_node_append(ui, g1, g1_c1));
    v = v_len_dp(50.0f);
    LNV_CHECK_OK(lnv_node_set(ui, g1_c1, LNV_PROP_WIDTH, &v));
    v = v_i(1);
    LNV_CHECK_OK(lnv_node_set(ui, g1_c1, LNV_PROP_GRID_COLUMN, &v));

    /* Multi-column span (col 0..1, span=2) requiring 220dp. */
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &g1_span));
    LNV_CHECK_OK(lnv_node_append(ui, g1, g1_span));
    v = v_len_dp(220.0f);
    LNV_CHECK_OK(lnv_node_set(ui, g1_span, LNV_PROP_WIDTH, &v));
    v = v_len_dp(25.0f);
    LNV_CHECK_OK(lnv_node_set(ui, g1_span, LNV_PROP_HEIGHT, &v));
    v = v_i(1);
    LNV_CHECK_OK(lnv_node_set(ui, g1_span, LNV_PROP_GRID_ROW, &v));
    v = v_i(2);
    LNV_CHECK_OK(lnv_node_set(ui, g1_span, LNV_PROP_GRID_COLUMN_SPAN, &v));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_GRID, &g2));
    v = v_len_dp(400.0f);
    LNV_CHECK_OK(lnv_node_set(ui, g2, LNV_PROP_WIDTH, &v));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_TRACKS;
    v.u.tracks.items = cols2;
    v.u.tracks.count = 2u;
    LNV_CHECK_OK(lnv_node_set(ui, g2, LNV_PROP_COLUMNS, &v));
    v = v_e(1u);
    LNV_CHECK_OK(lnv_node_set(ui, g2, LNV_PROP_H_ALIGN, &v));
    LNV_CHECK_OK(lnv_node_set(ui, g2, LNV_PROP_V_ALIGN, &v));
    LNV_CHECK_OK(lnv_node_append(ui, root, g2));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &g2_c0));
    v = v_len_dp(120.0f);
    LNV_CHECK_OK(lnv_node_set(ui, g2_c0, LNV_PROP_WIDTH, &v));
    v = v_len_dp(20.0f);
    LNV_CHECK_OK(lnv_node_set(ui, g2_c0, LNV_PROP_HEIGHT, &v));
    LNV_CHECK_OK(lnv_node_append(ui, g2, g2_c0));

    step_frame(ui, 1000000LL, 800.0f, 600.0f, 1.0f);
    /* Both g1 and g2 synchronize col 0 via shared_group="label" (converging to >= 120). */
    LNV_CHECK(lnv_node_bounds(ui, g1_c1).x >= 130.0f - 1e-3f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, g1_span).y, 35.0f, 1e-3f); /* row0 30 + rowGap 5 */
    LNV_CHECK_NEAR(lnv_node_bounds(ui, g2_c0).w, 120.0f, 1e-3f);

    /* Dirtying ONLY g1 on frame 2 must keep g1 synchronized with g2's 120dp shared_group! */
    v = v_len_dp(45.0f);
    LNV_CHECK_OK(lnv_node_set(ui, g1_c0, LNV_PROP_WIDTH, &v));
    step_frame(ui, 2000000LL, 800.0f, 600.0f, 1.0f);
    LNV_CHECK(lnv_node_bounds(ui, g1_c1).x >= 130.0f - 1e-3f);

    /* Grid RTL mirroring flips columns horizontally. */
    v = v_e(2u); /* rtl */
    LNV_CHECK_OK(lnv_node_set(ui, g2, LNV_PROP_DIRECTION, &v));
    step_frame(ui, 3000000LL, 800.0f, 600.0f, 1.0f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, g2_c0).x, 400.0f - lnv_node_bounds(ui, g2_c0).w, 1e-3f);

    /* 2. Stack overlay alignment. */
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &stk));
    v = v_len_dp(200.0f);
    LNV_CHECK_OK(lnv_node_set(ui, stk, LNV_PROP_WIDTH, &v));
    LNV_CHECK_OK(lnv_node_set(ui, stk, LNV_PROP_HEIGHT, &v));
    v = v_e(1u);
    LNV_CHECK_OK(lnv_node_set(ui, stk, LNV_PROP_H_ALIGN, &v));
    LNV_CHECK_OK(lnv_node_set(ui, stk, LNV_PROP_V_ALIGN, &v));
    LNV_CHECK_OK(lnv_node_append(ui, root, stk));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &sc));
    v = v_len_dp(60.0f);
    LNV_CHECK_OK(lnv_node_set(ui, sc, LNV_PROP_WIDTH, &v));
    v = v_len_dp(40.0f);
    LNV_CHECK_OK(lnv_node_set(ui, sc, LNV_PROP_HEIGHT, &v));
    v = v_e(3u); /* end */
    LNV_CHECK_OK(lnv_node_set(ui, sc, LNV_PROP_H_ALIGN, &v));
    v = v_e(2u); /* center */
    LNV_CHECK_OK(lnv_node_set(ui, sc, LNV_PROP_V_ALIGN, &v));
    LNV_CHECK_OK(lnv_node_append(ui, stk, sc));

    /* 3. Absolute: left+right stretches, right-only anchors right, NO RTL swap! */
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ABSOLUTE, &abs_n));
    v = v_len_dp(300.0f);
    LNV_CHECK_OK(lnv_node_set(ui, abs_n, LNV_PROP_WIDTH, &v));
    v = v_len_dp(200.0f);
    LNV_CHECK_OK(lnv_node_set(ui, abs_n, LNV_PROP_HEIGHT, &v));
    v = v_e(2u); /* rtl: Absolute must NOT swap left/right */
    LNV_CHECK_OK(lnv_node_set(ui, abs_n, LNV_PROP_DIRECTION, &v));
    v = v_e(1u);
    LNV_CHECK_OK(lnv_node_set(ui, abs_n, LNV_PROP_H_ALIGN, &v));
    LNV_CHECK_OK(lnv_node_set(ui, abs_n, LNV_PROP_V_ALIGN, &v));
    LNV_CHECK_OK(lnv_node_append(ui, root, abs_n));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &ac1));
    LNV_CHECK_OK(lnv_node_append(ui, abs_n, ac1));
    v = v_len_dp(20.0f);
    LNV_CHECK_OK(lnv_node_set(ui, ac1, LNV_PROP_ABSOLUTE_LEFT, &v));
    v = v_len_dp(30.0f);
    LNV_CHECK_OK(lnv_node_set(ui, ac1, LNV_PROP_ABSOLUTE_RIGHT, &v));
    v = v_len_dp(15.0f);
    LNV_CHECK_OK(lnv_node_set(ui, ac1, LNV_PROP_ABSOLUTE_TOP, &v));
    v = v_len_dp(50.0f);
    LNV_CHECK_OK(lnv_node_set(ui, ac1, LNV_PROP_HEIGHT, &v));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &ac2));
    LNV_CHECK_OK(lnv_node_append(ui, abs_n, ac2));
    v = v_len_dp(40.0f);
    LNV_CHECK_OK(lnv_node_set(ui, ac2, LNV_PROP_WIDTH, &v));
    v = v_len_dp(30.0f);
    LNV_CHECK_OK(lnv_node_set(ui, ac2, LNV_PROP_HEIGHT, &v));
    v = v_len_dp(10.0f);
    LNV_CHECK_OK(lnv_node_set(ui, ac2, LNV_PROP_ABSOLUTE_RIGHT, &v));
    LNV_CHECK_OK(lnv_node_set(ui, ac2, LNV_PROP_ABSOLUTE_BOTTOM, &v));

    /* 4. Dock: left 60, top 40, lastChildFill fills remaining (240x160); RTL swaps left->right. */
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_DOCK, &dock));
    v = v_len_dp(300.0f);
    LNV_CHECK_OK(lnv_node_set(ui, dock, LNV_PROP_WIDTH, &v));
    v = v_len_dp(200.0f);
    LNV_CHECK_OK(lnv_node_set(ui, dock, LNV_PROP_HEIGHT, &v));
    v = v_e(1u);
    LNV_CHECK_OK(lnv_node_set(ui, dock, LNV_PROP_H_ALIGN, &v));
    LNV_CHECK_OK(lnv_node_set(ui, dock, LNV_PROP_V_ALIGN, &v));
    LNV_CHECK_OK(lnv_node_append(ui, root, dock));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &dl));
    LNV_CHECK_OK(lnv_node_append(ui, dock, dl));
    v = v_len_dp(60.0f);
    LNV_CHECK_OK(lnv_node_set(ui, dl, LNV_PROP_WIDTH, &v));
    v = v_e(0u); /* left */
    LNV_CHECK_OK(lnv_node_set(ui, dl, LNV_PROP_DOCK_SIDE, &v));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &dt));
    LNV_CHECK_OK(lnv_node_append(ui, dock, dt));
    v = v_len_dp(40.0f);
    LNV_CHECK_OK(lnv_node_set(ui, dt, LNV_PROP_HEIGHT, &v));
    v = v_e(1u); /* top */
    LNV_CHECK_OK(lnv_node_set(ui, dt, LNV_PROP_DOCK_SIDE, &v));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &df));
    LNV_CHECK_OK(lnv_node_append(ui, dock, df));

    step_frame(ui, 4000000LL, 800.0f, 600.0f, 1.0f);

    LNV_CHECK_NEAR(lnv_node_bounds(ui, sc).x, 140.0f, 1e-3f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, sc).y, 80.0f, 1e-3f);

    LNV_CHECK_NEAR(lnv_node_bounds(ui, ac1).x, 20.0f, 1e-3f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, ac1).w, 250.0f, 1e-3f); /* 300 - 20 - 30 */
    LNV_CHECK_NEAR(lnv_node_bounds(ui, ac2).x, 250.0f, 1e-3f); /* 300 - 10 - 40 */
    LNV_CHECK_NEAR(lnv_node_bounds(ui, ac2).y, 160.0f, 1e-3f); /* 200 - 10 - 30 */

    LNV_CHECK_NEAR(lnv_node_bounds(ui, dl).x, 0.0f, 1e-3f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, dl).w, 60.0f, 1e-3f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, dt).x, 60.0f, 1e-3f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, dt).w, 240.0f, 1e-3f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, df).x, 60.0f, 1e-3f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, df).y, 40.0f, 1e-3f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, df).w, 240.0f, 1e-3f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, df).h, 160.0f, 1e-3f);

    /* Dock RTL swaps left -> right. */
    v = v_e(2u); /* rtl */
    LNV_CHECK_OK(lnv_node_set(ui, dock, LNV_PROP_DIRECTION, &v));
    step_frame(ui, 5000000LL, 800.0f, 600.0f, 1.0f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, dl).x, 240.0f, 1e-3f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, df).x, 0.0f, 1e-3f);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* --------------------------------------------------------------------------------------------- */
static void test_scroll_view(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud;
    LnvNode root, outer_sv, outer_col, spacer, inner_sv, inner_col, deep_spacer, deep_leaf;
    LnvValue v, out_v;
    LnvRect wb;

    LNV_CHECK_OK(lnv_context_create(NULL, &ctx));
    memset(&ud, 0, sizeof(ud));
    ud.size = (uint32_t)sizeof(ud);
    LNV_CHECK_OK(lnv_ui_create(ctx, &ud, &ui));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT));

    root = lnv_ui_root(ui);

    /* Outer ScrollView (200x100) -> outer_col (spacer 200 + inner_sv 100 = 300 tall)
       Inner ScrollView (200x100) -> inner_col (deep_spacer 250 + deep_leaf 50 = 300 tall) */
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &outer_sv));
    v = v_len_dp(200.0f);
    LNV_CHECK_OK(lnv_node_set(ui, outer_sv, LNV_PROP_WIDTH, &v));
    v = v_len_dp(100.0f);
    LNV_CHECK_OK(lnv_node_set(ui, outer_sv, LNV_PROP_HEIGHT, &v));
    v = v_e(1u);
    LNV_CHECK_OK(lnv_node_set(ui, outer_sv, LNV_PROP_H_ALIGN, &v));
    LNV_CHECK_OK(lnv_node_set(ui, outer_sv, LNV_PROP_V_ALIGN, &v));
    LNV_CHECK_OK(lnv_node_append(ui, root, outer_sv));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COLUMN, &outer_col));
    LNV_CHECK_OK(lnv_node_append(ui, outer_sv, outer_col));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &spacer));
    v = v_len_dp(200.0f);
    LNV_CHECK_OK(lnv_node_set(ui, spacer, LNV_PROP_HEIGHT, &v));
    LNV_CHECK_OK(lnv_node_append(ui, outer_col, spacer));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &inner_sv));
    v = v_len_dp(100.0f);
    LNV_CHECK_OK(lnv_node_set(ui, inner_sv, LNV_PROP_HEIGHT, &v));
    LNV_CHECK_OK(lnv_node_append(ui, outer_col, inner_sv));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COLUMN, &inner_col));
    LNV_CHECK_OK(lnv_node_append(ui, inner_sv, inner_col));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &deep_spacer));
    v = v_len_dp(250.0f);
    LNV_CHECK_OK(lnv_node_set(ui, deep_spacer, LNV_PROP_HEIGHT, &v));
    LNV_CHECK_OK(lnv_node_append(ui, inner_col, deep_spacer));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &deep_leaf));
    v = v_len_dp(50.0f);
    LNV_CHECK_OK(lnv_node_set(ui, deep_leaf, LNV_PROP_HEIGHT, &v));
    LNV_CHECK_OK(lnv_node_append(ui, inner_col, deep_leaf));

    step_frame(ui, 1000000LL, 400.0f, 300.0f, 1.0f);

    /* Direct scroll_to clamps negative -> 0 and overflow -> max_y (200). */
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(ui, outer_sv, lnv_vec2(-10.0f, 999.0f), false));
    LNV_CHECK_OK(lnv_node_get(ui, outer_sv, LNV_PROP_SCROLL_OFFSET, &out_v));
    LNV_CHECK_NEAR(out_v.u.vec2.x, 0.0f, 1e-3f);
    LNV_CHECK_NEAR(out_v.u.vec2.y, 200.0f, 1e-3f);

    /* Animated scroll_to transitions smoothly across frames and settles at target. */
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(ui, outer_sv, lnv_vec2(0.0f, 0.0f), true));
    step_frame(ui, 50000000LL, 400.0f, 300.0f, 1.0f);
    LNV_CHECK_OK(lnv_node_get(ui, outer_sv, LNV_PROP_SCROLL_OFFSET, &out_v));
    LNV_CHECK(out_v.u.vec2.y > 0.0f && out_v.u.vec2.y < 200.0f);
    step_frame(ui, 300000000LL, 400.0f, 300.0f, 1.0f);
    LNV_CHECK_OK(lnv_node_get(ui, outer_sv, LNV_PROP_SCROLL_OFFSET, &out_v));
    LNV_CHECK_NEAR(out_v.u.vec2.y, 0.0f, 1e-3f);

    /* Nested scroll_into_view reveals deep_leaf inside BOTH inner_sv and outer_sv! */
    LNV_CHECK_OK(lnv_node_scroll_into_view(ui, deep_leaf, false));
    step_frame(ui, 310000000LL, 400.0f, 300.0f, 1.0f);
    wb = lnv_node_window_bounds(ui, deep_leaf);
    LNV_CHECK(wb.y >= -1e-3f && wb.y + wb.h <= 100.0f + 1e-3f);

    /* Reject non-ScrollView and non-finite offsets. */
    LNV_CHECK(lnv_scroll_view_scroll_to(ui, spacer, lnv_vec2(0.0f, 10.0f), false) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_scroll_view_scroll_to(ui, outer_sv, lnv_vec2(NAN, 0.0f), false) == LNV_ERR_INVALID_ARGUMENT);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* --------------------------------------------------------------------------------------------- */
static void test_custom_widget_cache_immutability_and_zero_alloc(void)
{
    LayAllocStats stats;
    LnvAllocator alloc;
    LnvContextDesc cd;
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud;
    LnvWidgetCallbacks pcb;
    LnvWidgetClassDesc pdesc;
    LnvWidgetClassId pcls = 0u;
    LnvNode root, row, probe, leaf, sv, sv_col;
    ProbeWidgetState pst;
    LnvValue v;
    int i;

    memset(&stats, 0, sizeof(stats));
    memset(&alloc, 0, sizeof(alloc));
    alloc = lnv_allocator_init();
    alloc.alloc = lay_alloc_fn;
    alloc.realloc = lay_realloc_fn;
    alloc.free = lay_free_fn;
    alloc.user = &stats;

    memset(&cd, 0, sizeof(cd));
    cd.size = (uint32_t)sizeof(cd);
    cd.allocator = &alloc;
    LNV_CHECK_OK(lnv_context_create(&cd, &ctx));

    memset(&ud, 0, sizeof(ud));
    ud.size = (uint32_t)sizeof(ud);
    LNV_CHECK_OK(lnv_ui_create(ctx, &ud, &ui));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT));

    memset(&pcb, 0, sizeof(pcb));
    pcb.size = (uint32_t)sizeof(pcb);
    pcb.measure = probe_measure;
    pcb.arrange = probe_arrange;

    memset(&pdesc, 0, sizeof(pdesc));
    pdesc.size = (uint32_t)sizeof(pdesc);
    pdesc.name = "ProbeBox";
    pdesc.base = "Control";
    pdesc.content = LNV_CONTENT_SINGLE;
    pdesc.callbacks = &pcb;
    LNV_CHECK_OK(lnv_ui_register_widget(ui, &pdesc, &pcls));

    root = lnv_ui_root(ui);
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ROW, &row));
    LNV_CHECK_OK(lnv_node_append(ui, root, row));

    LNV_CHECK_OK(lnv_node_create(ui, pcls, &probe));
    memset(&pst, 0, sizeof(pst));
    pst.test_mutations = true;
    lnv_node_set_user(ui, probe, &pst);
    LNV_CHECK_OK(lnv_node_append(ui, row, probe));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &leaf));
    v = v_len_dp(80.0f);
    LNV_CHECK_OK(lnv_node_set(ui, leaf, LNV_PROP_WIDTH, &v));
    v = v_len_dp(30.0f);
    LNV_CHECK_OK(lnv_node_set(ui, leaf, LNV_PROP_HEIGHT, &v));
    LNV_CHECK_OK(lnv_node_append(ui, probe, leaf));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &sv));
    v = v_len_dp(120.0f);
    LNV_CHECK_OK(lnv_node_set(ui, sv, LNV_PROP_WIDTH, &v));
    v = v_len_dp(100.0f);
    LNV_CHECK_OK(lnv_node_set(ui, sv, LNV_PROP_HEIGHT, &v));
    LNV_CHECK_OK(lnv_node_append(ui, row, sv));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COLUMN, &sv_col));
    v = v_len_dp(300.0f);
    LNV_CHECK_OK(lnv_node_set(ui, sv_col, LNV_PROP_HEIGHT, &v));
    LNV_CHECK_OK(lnv_node_append(ui, sv, sv_col));

    /* First frame: verify immutability checks inside measure & arrange! */
    step_frame(ui, 1000000LL, 600.0f, 400.0f, 1.0f);
    LNV_CHECK_EQ_U64(pst.measure_calls, 1u);
    LNV_CHECK_EQ_U64(pst.arrange_calls, 1u);
    LNV_CHECK(pst.mutate_set_rc == LNV_ERR_PRECONDITION);
    LNV_CHECK(pst.mutate_create_rc == LNV_ERR_PRECONDITION);
    LNV_CHECK(pst.mutate_state_rc == LNV_ERR_PRECONDITION);
    LNV_CHECK(pst.arrange_set_rc == LNV_ERR_PRECONDITION);
    LNV_CHECK_NEAR(pst.wrong_phase_measure.size.x, 0.0f, 1e-4f);
    LNV_CHECK_NEAR(lnv_node_bounds(ui, probe).w, 90.0f, 1e-3f); /* 80 + 10 */
    LNV_CHECK_NEAR(lnv_node_bounds(ui, leaf).x, 5.0f, 1e-3f);

    /* Constraint cache hit: scrolling `sv` dirties arrange/layout without dirtying `probe`, so `probe->measure` stays at 1! */
    pst.test_mutations = false;
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(ui, sv, lnv_vec2(0.0f, 20.0f), false));
    step_frame(ui, 2000000LL, 600.0f, 400.0f, 1.0f);
    LNV_CHECK_EQ_U64(pst.measure_calls, 1u);

    /* Warmup local scrollOffset + leaf width slots, then assert ZERO heap allocations across 20 relayout frames! */
    v = v_len_dp(85.0f);
    LNV_CHECK_OK(lnv_node_set(ui, leaf, LNV_PROP_WIDTH, &v));
    step_frame(ui, 3000000LL, 600.0f, 400.0f, 1.0f);

    stats.alloc_count = 0u;
    stats.realloc_count = 0u;
    stats.free_count = 0u;
    for (i = 0; i < 20; ++i) {
        v = v_len_dp(80.0f + (float)(i % 5) * 4.0f);
        LNV_CHECK_OK(lnv_node_set(ui, leaf, LNV_PROP_WIDTH, &v));
        LNV_CHECK_OK(lnv_scroll_view_scroll_to(ui, sv, lnv_vec2(0.0f, (float)(i * 3)), false));
        step_frame(ui, (int64_t)(4 + i) * 1000000LL, 600.0f, 400.0f, 1.0f);
    }
    LNV_CHECK_EQ_U64(stats.alloc_count, 0u);
    LNV_CHECK_EQ_U64(stats.realloc_count, 0u);
    LNV_CHECK_EQ_U64(stats.free_count, 0u);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* --------------------------------------------------------------------------------------------- */
static void test_scroll_1000_zero_alloc_deep_256_and_oom(void)
{
    LayAllocStats stats;
    LnvAllocator alloc;
    LnvContextDesc cd;
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvUiDesc ud;
    LnvNode root, sv, col;
    LnvValue v;
    uint32_t i;

    memset(&stats, 0, sizeof(stats));
    memset(&alloc, 0, sizeof(alloc));
    alloc = lnv_allocator_init();
    alloc.alloc = lay_alloc_fn;
    alloc.realloc = lay_realloc_fn;
    alloc.free = lay_free_fn;
    alloc.user = &stats;

    memset(&cd, 0, sizeof(cd));
    cd.size = (uint32_t)sizeof(cd);
    cd.allocator = &alloc;
    LNV_CHECK_OK(lnv_context_create(&cd, &ctx));

    /* 1. 1,000-child Column inside ScrollView: warmup then scroll 20 frames with ZERO allocations! */
    memset(&ud, 0, sizeof(ud));
    ud.size = (uint32_t)sizeof(ud);
    LNV_CHECK_OK(lnv_ui_create(ctx, &ud, &ui));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT));

    root = lnv_ui_root(ui);
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &sv));
    v = v_len_dp(400.0f);
    LNV_CHECK_OK(lnv_node_set(ui, sv, LNV_PROP_WIDTH, &v));
    v = v_len_dp(300.0f);
    LNV_CHECK_OK(lnv_node_set(ui, sv, LNV_PROP_HEIGHT, &v));
    LNV_CHECK_OK(lnv_node_append(ui, root, sv));

    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col));
    LNV_CHECK_OK(lnv_node_append(ui, sv, col));

    for (i = 0u; i < 1000u; ++i) {
        LnvNode item;
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &item));
        v = v_len_dp(28.0f);
        LNV_CHECK_OK(lnv_node_set(ui, item, LNV_PROP_HEIGHT, &v));
        LNV_CHECK_OK(lnv_node_append(ui, col, item));
    }

    /* Warmup layout + local scrollOffset slot. */
    step_frame(ui, 1000000LL, 800.0f, 600.0f, 1.0f);
    LNV_CHECK_OK(lnv_scroll_view_scroll_to(ui, sv, lnv_vec2(0.0f, 10.0f), false));
    step_frame(ui, 2000000LL, 800.0f, 600.0f, 1.0f);

    stats.alloc_count = 0u;
    stats.realloc_count = 0u;
    stats.free_count = 0u;
    for (i = 0u; i < 20u; ++i) {
        LNV_CHECK_OK(lnv_scroll_view_scroll_to(ui, sv, lnv_vec2(0.0f, (float)((i + 1u) * 50u)), false));
        step_frame(ui, (int64_t)(3u + i) * 1000000LL, 800.0f, 600.0f, 1.0f);
    }
    LNV_CHECK_EQ_U64(stats.alloc_count, 0u);
    LNV_CHECK_EQ_U64(stats.realloc_count, 0u);
    LNV_CHECK_EQ_U64(stats.free_count, 0u);
    lnv_ui_destroy(ui);
    ui = NULL;

    /* 2. 256-level deep nested Grid/Row tree (LNV_UI_MAX_DEPTH): must complete layout cleanly even under ASan! */
    LNV_CHECK_OK(lnv_ui_create(ctx, &ud, &ui));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT));
    {
        LnvNode cur = lnv_ui_root(ui);
        for (i = 0u; i < LNV_UI_MAX_DEPTH; ++i) {
            LnvNode nxt;
            LnvWidgetClassId cid = (i & 1u) ? LNV_WIDGET_GRID : LNV_WIDGET_ROW;
            LNV_CHECK_OK(lnv_node_create(ui, cid, &nxt));
            LNV_CHECK_OK(lnv_node_append(ui, cur, nxt));
            cur = nxt;
        }
        v = v_len_dp(42.0f);
        LNV_CHECK_OK(lnv_node_set(ui, cur, LNV_PROP_WIDTH, &v));
        v = v_len_dp(24.0f);
        LNV_CHECK_OK(lnv_node_set(ui, cur, LNV_PROP_HEIGHT, &v));
        step_frame(ui, 1000000LL, 800.0f, 600.0f, 1.0f);
        LNV_CHECK_NEAR(lnv_node_bounds(ui, cur).w, 42.0f, 1e-3f);
        LNV_CHECK_NEAR(lnv_node_bounds(ui, cur).h, 24.0f, 1e-3f);
    }
    lnv_ui_destroy(ui);
    ui = NULL;

    /* 3. OOM during layout scratch growth MUST propagate LNV_ERR_OUT_OF_MEMORY out of lnv_ui_update! */
    LNV_CHECK_OK(lnv_ui_create(ctx, &ud, &ui));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT));
    root = lnv_ui_root(ui);
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col));
    LNV_CHECK_OK(lnv_node_append(ui, root, col));
    for (i = 0u; i < 128u; ++i) {
        LnvNode item;
        LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &item));
        v = v_len_dp(10.0f);
        LNV_CHECK_OK(lnv_node_set(ui, item, LNV_PROP_HEIGHT, &v));
        LNV_CHECK_OK(lnv_node_append(ui, col, item));
    }
    /* First update without frame reconciles styles cleanly so only layout scratch needs to grow on next frame. */
    LNV_CHECK_OK(lnv_ui_update(ui));
    {
        LnvUiFrameInfo fi;
        LnvNode first_item = lnv_node_first_child(ui, col);
        memset(&fi, 0, sizeof(fi));
        fi.size = (uint32_t)sizeof(fi);
        fi.time_ns = 1000000LL;
        fi.width = 800.0f;
        fi.height = 600.0f;
        fi.content_scale = 1.0f;
        LNV_CHECK_OK(lnv_ui_begin_frame(ui, &fi));
        stats.fail_next_alloc = true;
        LNV_CHECK(lnv_ui_update(ui) == LNV_ERR_OUT_OF_MEMORY);
        stats.fail_next_alloc = false;
        /* After memory recovers, next update MUST recompute exact layout without stale 0-size measure caches (#85 follow-up)! */
        LNV_CHECK_OK(lnv_ui_update(ui));
        LNV_CHECK_NEAR(lnv_node_bounds(ui, col).w, 800.0f, 1e-3f);
        LNV_CHECK_NEAR(lnv_node_bounds(ui, first_item).h, 10.0f, 1e-3f);
    }

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* --------------------------------------------------------------------------------------------- */
static void test_attached_props_reparent(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root, grid, row, item;
    LnvGridTrack rows[2] = {
        {lnv_length_dp(40.0f), 0.0f, INFINITY, NULL},
        {lnv_length_dp(40.0f), 0.0f, INFINITY, NULL},
    };
    LnvGridTrack cols[1] = {
        {lnv_length_dp(120.0f), 0.0f, INFINITY, NULL},
    };
    LnvValue tv;
    LnvRect b;

    LNV_CHECK_OK(lnv_context_create(NULL, &ctx));
    LNV_CHECK_OK(lnv_ui_create(ctx, NULL, &ui));
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT));

    root = lnv_ui_root(ui);
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_GRID, &grid));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_ROW, &row));
    LNV_CHECK_OK(lnv_node_create(ui, LNV_WIDGET_STACK, &item));

    memset(&tv, 0, sizeof(tv));
    tv.type = LNV_VALUE_TRACKS;
    tv.u.tracks.items = rows;
    tv.u.tracks.count = 2u;
    LNV_CHECK_OK(lnv_node_set(ui, grid, LNV_PROP_ROWS, &tv));
    tv.u.tracks.items = cols;
    tv.u.tracks.count = 1u;
    LNV_CHECK_OK(lnv_node_set(ui, grid, LNV_PROP_COLUMNS, &tv));

    LNV_CHECK_OK(lnv_node_append(ui, root, grid));
    LNV_CHECK_OK(lnv_node_append(ui, root, row));

    /* Set Grid.row on detached node BEFORE appending (RFC-0011 §4.2, PR #97); range still validated. */
    LNV_CHECK_EQ_INT(lnv_node_set_int(ui, item, LNV_PROP_GRID_ROW, -1), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_node_set_int(ui, item, LNV_PROP_GRID_ROW, 1));
    LNV_CHECK_EQ_INT(lnv_node_get_int(ui, item, LNV_PROP_GRID_ROW), 1);
    LNV_CHECK_OK(lnv_node_set_length(ui, item, LNV_PROP_WIDTH, lnv_length_dp(60.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, item, LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));

    /* 1. Append to Grid -> Grid.row=1 takes effect (placed at y = 40 dp). */
    LNV_CHECK_OK(lnv_node_append(ui, grid, item));
    step_frame(ui, 16LL * LNV_NS_PER_MS, 200.0f, 120.0f, 1.0f);
    b = lnv_node_bounds(ui, item);
    LNV_CHECK_NEAR(b.y, 40.0f, 1e-3f);

    /* 2. Reparent to Row -> Row ignores Grid.row (y = 0 dp), value preserved by lnv_node_get. */
    LNV_CHECK_OK(lnv_node_detach(ui, item));
    LNV_CHECK_OK(lnv_node_append(ui, row, item));
    LNV_CHECK_EQ_INT(lnv_node_get_int(ui, item, LNV_PROP_GRID_ROW), 1);
    step_frame(ui, 32LL * LNV_NS_PER_MS, 200.0f, 120.0f, 1.0f);
    b = lnv_node_bounds(ui, item);
    LNV_CHECK_NEAR(b.y, 0.0f, 1e-3f);

    /* 3. Reparent back to Grid -> preserved Grid.row=1 takes effect again (y = 40 dp). */
    LNV_CHECK_OK(lnv_node_detach(ui, item));
    LNV_CHECK_OK(lnv_node_append(ui, grid, item));
    step_frame(ui, 48LL * LNV_NS_PER_MS, 200.0f, 120.0f, 1.0f);
    b = lnv_node_bounds(ui, item);
    LNV_CHECK_NEAR(b.y, 40.0f, 1e-3f);

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

typedef struct ScrollKillModel_ {
    LnvModel base;
    LnvUi *ui;
    LnvNode victim;
    bool armed;
    uint32_t sets;
} ScrollKillModel_;

static LnvResult skm_get_(LnvModel *m, const char *path, LnvValue *out)
{
    LNV_UNUSED(m); LNV_UNUSED(path); LNV_UNUSED(out);
    return LNV_ERR_NOT_FOUND;
}
static LnvResult skm_set_(LnvModel *m, const char *path, const LnvValue *v)
{
    ScrollKillModel_ *k = (ScrollKillModel_ *)m;
    LNV_UNUSED(path); LNV_UNUSED(v);
    k->sets++;
    if (k->armed) {
        k->armed = false;
        lnv_node_destroy(k->ui, k->victim);
    }
    return LNV_OK;
}
static LnvResult skm_sub_(LnvModel *m, const char *path, LnvModelChangedFn fn, void *user, uint64_t *tok)
{
    LNV_UNUSED(m); LNV_UNUSED(path); LNV_UNUSED(fn); LNV_UNUSED(user);
    *tok = 1u;
    return LNV_OK;
}
static const LnvModelVtbl g_skm_vtbl_ = {(uint32_t)sizeof(LnvModelVtbl), skm_get_, skm_set_, skm_sub_, NULL};

static void test_scroll_into_view_model_destroys_view(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode sv = {0u}, col = {0u}, item = {0u};
    ScrollKillModel_ m;
    LnvBindingDesc bd = lnv_binding_desc_default();
    uint32_t i;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    memset(&m, 0, sizeof(m));
    m.base.vtbl = &g_skm_vtbl_;
    m.ui = ui;

    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_SCROLL_VIEW, &sv) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, sv, col));
    for (i = 0u; i < 20u; ++i) {
        LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &item) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(ui, item, LNV_PROP_HEIGHT, lnv_length_dp(50.0f)));
        LNV_CHECK_OK(lnv_node_append(ui, col, item));
    }
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), sv));
    bd.path = "y";
    bd.model = &m.base;
    bd.mode = LNV_BINDING_TWO_WAY;
    LNV_CHECK_OK(lnv_node_bind(ui, sv, LNV_PROP_SCROLL_OFFSET, &bd, NULL));
    step_frame(ui, 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);

    m.victim = sv;
    m.armed = true;
    LNV_CHECK_OK(lnv_node_scroll_into_view(ui, item, false));
    LNV_CHECK_EQ_U64(m.sets, 1u);
    LNV_CHECK(!lnv_node_is_valid(ui, sv));

    lnv_ui_destroy(ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ---- Widgets with one child (KI-2059) ---- */

/* 200 x 10 of text that can be broken anywhere: as wide as it may be, and as high as it then has to be. */
static LnvMeasureResult one_text_measure(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvMeasureResult r;
    LNV_UNUSED(self);
    r.size.x = fminf(200.0f, c.max_width);
    r.size.y = 10.0f * ceilf(200.0f / fmaxf(1.0f, r.size.x));
    r.baseline = 8.0f;
    return r;
}

/* As wide as it may be high, up to 60. */
static LnvMeasureResult one_square_measure(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvMeasureResult r;
    LNV_UNUSED(self);
    r.size.x = r.size.y = fminf(60.0f, c.max_height);
    r.baseline = 8.0f;
    return r;
}

static const BaselineLeafSpec g_one_leaf = {20.0f, 10.0f, 8.0f};

typedef struct OneFix {
    LnvContext *ctx;
    LnvUi *ui;
    LnvWidgetCallbacks leaf_cb, text_cb, square_cb;
    LnvWidgetClassId leaf, text, square;
    LnvNode box, child;
    int64_t now;
} OneFix;

/* `box` with nothing around its child, in the root at its own size. */
static void one_open(OneFix *f, LnvWidgetClassId box, bool wraps)
{
    LnvWidgetClassDesc d;
    const LnvValue none = v_thick(0.0f, 0.0f, 0.0f, 0.0f);
    memset(f, 0, sizeof(*f));
    LNV_REQUIRE(lnv_context_create(NULL, &f->ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(f->ctx, NULL, &f->ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.base = "Control";
    d.content = LNV_CONTENT_NONE;
    f->leaf_cb.size = f->text_cb.size = f->square_cb.size = (uint32_t)sizeof(LnvWidgetCallbacks);
    f->square_cb.measure = one_square_measure;
    f->leaf_cb.measure = baseline_leaf_measure;
    f->text_cb.measure = one_text_measure;
    d.name = "OneLeaf";
    d.callbacks = &f->leaf_cb;
    LNV_REQUIRE(lnv_ui_register_widget(f->ui, &d, &f->leaf) == LNV_OK);
    d.name = "OneText";
    d.callbacks = &f->text_cb;
    LNV_REQUIRE(lnv_ui_register_widget(f->ui, &d, &f->text) == LNV_OK);
    d.name = "OneSquare";
    d.callbacks = &f->square_cb;
    LNV_REQUIRE(lnv_ui_register_widget(f->ui, &d, &f->square) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f->ui, box, &f->box) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f->ui, wraps ? f->text : f->leaf, &f->child) == LNV_OK);
    lnv_node_set_user(f->ui, f->child, (void *)(uintptr_t)&g_one_leaf);
    LNV_CHECK_OK(lnv_node_set(f->ui, f->box, LNV_PROP_PADDING, &none));
    LNV_CHECK_OK(lnv_node_set(f->ui, f->box, LNV_PROP_BORDER_THICKNESS, &none));
    LNV_CHECK_OK(lnv_node_set_enum(f->ui, f->box, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_enum(f->ui, f->box, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
    LNV_CHECK_OK(lnv_node_append(f->ui, f->box, f->child));
    LNV_CHECK_OK(lnv_node_append(f->ui, lnv_ui_root(f->ui), f->box));
}

static void one_close(OneFix *f)
{
    lnv_ui_destroy(f->ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(f->ctx), 0u);
    lnv_context_destroy(f->ctx);
}

static void one_size(OneFix *f, bool fixed, float w, float h)
{
    LNV_CHECK_OK(lnv_node_set_length(f->ui, f->box, fixed ? LNV_PROP_WIDTH : LNV_PROP_MIN_WIDTH, lnv_length_dp(w)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, f->box, fixed ? LNV_PROP_HEIGHT : LNV_PROP_MIN_HEIGHT, lnv_length_dp(h)));
}

static void one_check_at_(OneFix *f, float x, float y, float w, float h, const char *file, int line)
{
    LnvRect r;
    step_frame(f->ui, f->now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    r = lnv_node_bounds(f->ui, f->child);
    if (r.x != x || r.y != y || r.w != w || r.h != h) {
        lnv_test_failf(file, line, "the child is at %g %g, %g x %g; expected %g %g, %g x %g", (double)r.x, (double)r.y,
                       (double)r.w, (double)r.h, (double)x, (double)y, (double)w, (double)h);
    }
}
#define ONE_AT(f, x, y, w, h) one_check_at_((f), (x), (y), (w), (h), __FILE__, __LINE__)

static void test_one_child_alignment(void)
{
    static const LnvWidgetClassId boxes[] = {LNV_WIDGET_PANEL, LNV_WIDGET_WINDOW, LNV_WIDGET_BUTTON, LNV_WIDGET_TOOLTIP};
    uint32_t b, fixed, rtl, ha, va;
    for (b = 0u; b < LNV_ARRAY_COUNT(boxes); ++b) {
        OneFix f;
        for (fixed = 0u; fixed < 2u; ++fixed) {
            one_open(&f, boxes[b], false);
            one_size(&f, fixed != 0u, 100.0f, 60.0f);
            for (rtl = 0u; rtl < 2u; ++rtl) {
                LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.box, LNV_PROP_DIRECTION, 1u + rtl)); /* ltr, rtl */
                for (ha = 0u; ha < 4u; ++ha) {
                    for (va = 0u; va < 4u; ++va) {
                        /* In a button "stretch", which is the default, means the middle: its own label is there, too. */
                        const uint32_t rest = boxes[b] == LNV_WIDGET_BUTTON ? 2u : 0u;
                        const uint32_t h = ha == 0u ? rest : ha, v = va == 0u ? rest : va;
                        const float x = h == 2u ? 40.0f : (h == 3u) != (rtl != 0u && h != 0u) ? 80.0f : 0.0f;
                        const float y = v == 2u ? 25.0f : v == 3u ? 50.0f : 0.0f;
                        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_H_ALIGN, ha));
                        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_V_ALIGN, va));
                        ONE_AT(&f, x, y, h == 0u ? 100.0f : 20.0f, v == 0u ? 60.0f : 10.0f);
                    }
                }
            }
            one_close(&f);
        }
    }
}

static void test_one_child_sizes(void)
{
    static const LnvWidgetClassId boxes[] = {LNV_WIDGET_PANEL, LNV_WIDGET_BUTTON, LNV_WIDGET_WINDOW, LNV_WIDGET_TOOLTIP};
    uint32_t b;
    for (b = 0u; b < LNV_ARRAY_COUNT(boxes); ++b) {
        const bool button = boxes[b] == LNV_WIDGET_BUTTON;
        OneFix f;
        LnvValue v;

        /* Text is as high as it has to be for the width that it gets. */
        one_open(&f, boxes[b], true);
        one_size(&f, true, 100.0f, 60.0f);
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
        ONE_AT(&f, 0.0f, 0.0f, 100.0f, 20.0f);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_WIDTH, lnv_length_dp(50.0f)));
        ONE_AT(&f, button ? 25.0f : 0.0f, 0.0f, 50.0f, 40.0f);
        LNV_CHECK_OK(lnv_node_clear(f.ui, f.child, LNV_PROP_WIDTH));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_MAX_WIDTH, lnv_length_dp(50.0f)));
        ONE_AT(&f, button ? 25.0f : 0.0f, 0.0f, 50.0f, 40.0f);
        one_close(&f);

        /* "fill" fills, whatever the alignment says. */
        one_open(&f, boxes[b], false);
        one_size(&f, true, 100.0f, 60.0f);
        v = v_len(1.0f, LNV_UNIT_FILL);
        LNV_CHECK_OK(lnv_node_set(f.ui, f.child, LNV_PROP_WIDTH, &v));
        ONE_AT(&f, 0.0f, button ? 25.0f : 0.0f, 100.0f, button ? 10.0f : 60.0f);
        LNV_CHECK_OK(lnv_node_set(f.ui, f.child, LNV_PROP_HEIGHT, &v));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_CENTER));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_END));
        ONE_AT(&f, 0.0f, 0.0f, 100.0f, 60.0f);

        /* As much as it may: from the edge, not in the middle. */
        LNV_CHECK_OK(lnv_node_clear(f.ui, f.child, LNV_PROP_H_ALIGN));
        LNV_CHECK_OK(lnv_node_clear(f.ui, f.child, LNV_PROP_V_ALIGN));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_MAX_WIDTH, lnv_length_dp(70.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_MAX_HEIGHT, lnv_length_dp(40.0f)));
        ONE_AT(&f, 0.0f, 0.0f, 70.0f, 40.0f);
        LNV_CHECK_OK(lnv_node_clear(f.ui, f.child, LNV_PROP_MAX_WIDTH));
        LNV_CHECK_OK(lnv_node_clear(f.ui, f.child, LNV_PROP_MAX_HEIGHT));

        /* What does not fit starts at the edge, also where a smaller one would be in the middle. */
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_WIDTH, lnv_length_dp(140.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_HEIGHT, lnv_length_dp(90.0f)));
        ONE_AT(&f, 0.0f, 0.0f, 140.0f, 90.0f);
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_CENTER));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_END));

        /* The margin belongs to the child. */
        LNV_CHECK_OK(lnv_node_clear(f.ui, f.child, LNV_PROP_WIDTH));
        LNV_CHECK_OK(lnv_node_clear(f.ui, f.child, LNV_PROP_HEIGHT));
        v = v_thick(4.0f, 2.0f, 8.0f, 6.0f);
        LNV_CHECK_OK(lnv_node_set(f.ui, f.child, LNV_PROP_MARGIN, &v));
        ONE_AT(&f, 38.0f, 44.0f, 20.0f, 10.0f);

        /* The box is as large as the child needs, if nothing else is said. */
        LNV_CHECK_OK(lnv_node_clear(f.ui, f.box, LNV_PROP_WIDTH));
        LNV_CHECK_OK(lnv_node_clear(f.ui, f.box, LNV_PROP_HEIGHT));
        one_size(&f, false, 0.0f, 0.0f); /* the theme has a least height for buttons */
        ONE_AT(&f, 4.0f, 2.0f, 20.0f, 10.0f);
        LNV_CHECK(lnv_node_bounds(f.ui, f.box).w == 32.0f && lnv_node_bounds(f.ui, f.box).h == 18.0f);

        /* Stretched by what is around it, it does the same as with a size of its own. */
        LNV_CHECK_OK(lnv_node_clear(f.ui, f.child, LNV_PROP_MARGIN));
        LNV_CHECK_OK(lnv_node_clear(f.ui, f.child, LNV_PROP_H_ALIGN));
        LNV_CHECK_OK(lnv_node_clear(f.ui, f.child, LNV_PROP_V_ALIGN));
        LNV_CHECK_OK(lnv_node_clear(f.ui, f.box, LNV_PROP_H_ALIGN));
        LNV_CHECK_OK(lnv_node_clear(f.ui, f.box, LNV_PROP_V_ALIGN));
        if (button) ONE_AT(&f, 190.0f, 145.0f, 20.0f, 10.0f);
        else ONE_AT(&f, 0.0f, 0.0f, 400.0f, 300.0f);
        v = v_len(1.0f, LNV_UNIT_FILL);
        LNV_CHECK_OK(lnv_node_set(f.ui, f.child, LNV_PROP_WIDTH, &v));
        ONE_AT(&f, 0.0f, button ? 145.0f : 0.0f, 400.0f, button ? 10.0f : 300.0f);
        LNV_CHECK_OK(lnv_node_set(f.ui, f.child, LNV_PROP_HEIGHT, &v));
        ONE_AT(&f, 0.0f, 0.0f, 400.0f, 300.0f);
        one_close(&f);
    }
}

/* A percentage is of all the room of the box, once: also in a Button, which puts a small child in the middle. */
static void test_one_child_percent(void)
{
    static const LnvWidgetClassId boxes[] = {LNV_WIDGET_PANEL, LNV_WIDGET_BUTTON};
    size_t b;
    for (b = 0u; b < 2u; ++b) {
        const bool button = boxes[b] == LNV_WIDGET_BUTTON;
        OneFix f;
        one_open(&f, boxes[b], false);
        one_size(&f, true, 100.0f, 60.0f);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_WIDTH, lnv_length(50.0f, LNV_UNIT_PERCENT)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_HEIGHT, lnv_length(50.0f, LNV_UNIT_PERCENT)));
        ONE_AT(&f, button ? 25.0f : 0.0f, button ? 15.0f : 0.0f, 50.0f, 30.0f);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_HEIGHT, lnv_length_dp(50.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_MAX_WIDTH, lnv_length(40.0f, LNV_UNIT_PERCENT)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_MAX_HEIGHT, lnv_length(50.0f, LNV_UNIT_PERCENT)));
        ONE_AT(&f, button ? 30.0f : 0.0f, button ? 15.0f : 0.0f, 40.0f, 30.0f);
        /* hAlign alone, after a frame: the child is measured again. */
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_WIDTH, lnv_length_auto()));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_MAX_WIDTH, lnv_length_auto()));
        ONE_AT(&f, button ? 40.0f : 0.0f, button ? 15.0f : 0.0f, button ? 20.0f : 100.0f, 30.0f);
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_END));
        ONE_AT(&f, 80.0f, button ? 15.0f : 0.0f, 20.0f, 30.0f);
        one_close(&f);
    }
}

static LnvMeasureResult one_own_measure(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvMeasureResult r;
    LNV_UNUSED(self);
    r.size.x = fmaxf(c.min_width, fminf(80.0f, c.max_width));
    r.size.y = fmaxf(c.min_height, fminf(40.0f, c.max_height));
    r.baseline = NAN;
    return r;
}

/* A kind of button that says how large it is without asking its child: nobody knows how large that wants to be, so it fills. */
static void test_one_child_not_measured(void)
{
    static LnvWidgetCallbacks cb;
    LnvWidgetClassDesc d;
    LnvWidgetClassId own;
    const LnvValue none = v_thick(0.0f, 0.0f, 0.0f, 0.0f);
    OneFix f;
    one_open(&f, LNV_WIDGET_PANEL, false);
    memset(&cb, 0, sizeof(cb));
    cb.size = (uint32_t)sizeof(cb);
    cb.measure = one_own_measure;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.name = "OneOwnButton";
    d.base = "Button";
    d.content = LNV_CONTENT_SINGLE;
    d.callbacks = &cb;
    d.flags = LNV_WIDGET_CLASS_EXTENDS_BASE;
    LNV_REQUIRE(lnv_ui_register_widget(f.ui, &d, &own) == LNV_OK);
    lnv_node_destroy(f.ui, f.box);
    LNV_REQUIRE(lnv_node_create(f.ui, own, &f.box) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, f.leaf, &f.child) == LNV_OK);
    lnv_node_set_user(f.ui, f.child, (void *)(uintptr_t)&g_one_leaf);
    LNV_CHECK_OK(lnv_node_set(f.ui, f.box, LNV_PROP_PADDING, &none));
    LNV_CHECK_OK(lnv_node_set(f.ui, f.box, LNV_PROP_BORDER_THICKNESS, &none));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.box, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.box, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.box, f.child));
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), f.box));
    ONE_AT(&f, 0.0f, 0.0f, 80.0f, 40.0f);
    one_close(&f);
}

/* In a row that aligns baselines the text in a box stands on the same line as the text beside the box. */
static void test_one_child_baseline(void)
{
    static const LnvWidgetClassId boxes[] = {LNV_WIDGET_PANEL, LNV_WIDGET_BUTTON};
    const LnvValue fill = v_len(1.0f, LNV_UNIT_FILL);
    uint32_t b, i;
    for (b = 0u; b < LNV_ARRAY_COUNT(boxes); ++b) {
        /* 0..3: auto; 4..7: fill; 8, 9: vAlign = stretch, auto and fill, but not higher than 30 */
        for (i = 0u; i < 10u; ++i) {
            const uint32_t va = i < 8u ? i % 4u : 0u;
            OneFix f;
            LnvNode row, beside;
            LnvRect in, at;
            one_open(&f, boxes[b], false);
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_ROW, &row) == LNV_OK);
            LNV_REQUIRE(lnv_node_create(f.ui, f.leaf, &beside) == LNV_OK);
            lnv_node_set_user(f.ui, beside, (void *)(uintptr_t)&g_one_leaf);
            LNV_CHECK_OK(lnv_node_set_enum(f.ui, row, LNV_PROP_CROSS_ALIGN, 4u)); /* baseline */
            LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), row));
            LNV_CHECK_OK(lnv_node_append(f.ui, row, f.box));
            LNV_CHECK_OK(lnv_node_append(f.ui, row, beside));
            one_size(&f, false, 100.0f, 60.0f);
            LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_V_ALIGN, va));
            if (i >= 4u && i != 8u) LNV_CHECK_OK(lnv_node_set(f.ui, f.child, LNV_PROP_HEIGHT, &fill)); /* at the top, then */
            if (i >= 8u) LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_MAX_HEIGHT, lnv_length_dp(30.0f)));
            step_frame(f.ui, 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
            in = lnv_node_window_bounds(f.ui, f.child);
            at = lnv_node_window_bounds(f.ui, beside);
            if (in.y != at.y) {
                lnv_test_failf(__FILE__, __LINE__, "%s, case %u, vAlign %u: the text is at %g, the one beside it at %g",
                               boxes[b] == LNV_WIDGET_BUTTON ? "button" : "panel", (unsigned)i, (unsigned)va, (double)in.y,
                               (double)at.y);
            }
            LNV_CHECK(lnv_node_bounds(f.ui, f.box).h == 60.0f);
            one_close(&f);
        }
    }
}

/* ---- Percentages (KI-2090) ---- */

typedef struct PctBox {
    const char *name;
    LnvWidgetClassId cls;
    uint32_t cross;              /* crossAlign */
    bool wrap;
    uint32_t side;               /* Dock.side of the child */
} PctBox;

static const PctBox g_pct_boxes[] = {
    {"Stack", LNV_WIDGET_STACK, 0u, false, 0u},      {"Panel", LNV_WIDGET_PANEL, 0u, false, 0u},
    {"Button", LNV_WIDGET_BUTTON, 0u, false, 0u},    {"Grid", LNV_WIDGET_GRID, 0u, false, 0u},
    {"Absolute", LNV_WIDGET_ABSOLUTE, 0u, false, 0u}, {"Dock, left", LNV_WIDGET_DOCK, 0u, false, 0u},
    {"Dock, top", LNV_WIDGET_DOCK, 0u, false, 1u},   {"Dock, right", LNV_WIDGET_DOCK, 0u, false, 2u},
    {"Dock, bottom", LNV_WIDGET_DOCK, 0u, false, 3u}, {"Row", LNV_WIDGET_ROW, 0u, false, 0u},
    {"Row, center", LNV_WIDGET_ROW, 2u, false, 0u},  {"Row, wrap", LNV_WIDGET_ROW, 0u, true, 0u},
    {"Column", LNV_WIDGET_COLUMN, 0u, false, 0u},    {"Column, center", LNV_WIDGET_COLUMN, 2u, false, 0u},
    {"Column, wrap", LNV_WIDGET_COLUMN, 0u, true, 0u}};

static void pct_open(OneFix *f, const PctBox *k, bool wraps)
{
    one_open(f, k->cls, wraps);
    if (k->cross != 0u) LNV_CHECK_OK(lnv_node_set_enum(f->ui, f->box, LNV_PROP_CROSS_ALIGN, k->cross));
    if (k->wrap) LNV_CHECK_OK(lnv_node_set_bool(f->ui, f->box, LNV_PROP_WRAP, true));
    if (k->cls == LNV_WIDGET_DOCK) {
        LNV_CHECK_OK(lnv_node_set_bool(f->ui, f->box, LNV_PROP_LAST_CHILD_FILL, false));
        LNV_CHECK_OK(lnv_node_set_enum(f->ui, f->child, LNV_PROP_DOCK_SIDE, k->side));
    }
}

static void pct_check_(OneFix *f, const char *box, const char *what, float w, float h, const char *file, int line)
{
    LnvRect r;
    step_frame(f->ui, f->now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    r = lnv_node_bounds(f->ui, f->child);
    if (r.w != w || r.h != h) {
        lnv_test_failf(file, line, "%s, %s: %g x %g; expected %g x %g", box, what, (double)r.w, (double)r.h, (double)w, (double)h);
    }
}
#define PCT_IS(f, k, what, w, h) pct_check_((f), (k)->name, (what), (w), (h), __FILE__, __LINE__)

/* A percentage is of the room of the container, once, whichever container it is. */
static void test_percent_in_containers(void)
{
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(g_pct_boxes); ++i) {
        const PctBox *k = &g_pct_boxes[i];
        LnvValue v = v_thick(6.0f, 2.0f, 14.0f, 8.0f);
        OneFix f;
        pct_open(&f, k, false);
        one_size(&f, true, 200.0f, 100.0f);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_WIDTH, lnv_length(50.0f, LNV_UNIT_PERCENT)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_HEIGHT, lnv_length(30.0f, LNV_UNIT_PERCENT)));
        PCT_IS(&f, k, "size", 100.0f, 30.0f);
        LNV_CHECK_OK(lnv_node_set(f.ui, f.child, LNV_PROP_MARGIN, &v));
        PCT_IS(&f, k, "size and margin", 90.0f, 27.0f);
        LNV_CHECK_OK(lnv_node_clear(f.ui, f.child, LNV_PROP_MARGIN));

        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_WIDTH, lnv_length_dp(180.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_HEIGHT, lnv_length_dp(90.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_MAX_WIDTH, lnv_length(40.0f, LNV_UNIT_PERCENT)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_MAX_HEIGHT, lnv_length(50.0f, LNV_UNIT_PERCENT)));
        PCT_IS(&f, k, "largest size", 80.0f, 50.0f);

        LNV_CHECK_OK(lnv_node_clear(f.ui, f.child, LNV_PROP_MAX_WIDTH));
        LNV_CHECK_OK(lnv_node_clear(f.ui, f.child, LNV_PROP_MAX_HEIGHT));
        LNV_CHECK_OK(lnv_node_clear(f.ui, f.child, LNV_PROP_WIDTH));
        LNV_CHECK_OK(lnv_node_clear(f.ui, f.child, LNV_PROP_HEIGHT));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_MIN_WIDTH, lnv_length(60.0f, LNV_UNIT_PERCENT)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_MIN_HEIGHT, lnv_length(20.0f, LNV_UNIT_PERCENT)));
        PCT_IS(&f, k, "least size", 120.0f, 20.0f);

        /* Another size of the container, and back. */
        one_size(&f, true, 100.0f, 200.0f);
        PCT_IS(&f, k, "least size, resized", 60.0f, 40.0f);
        one_size(&f, true, 200.0f, 100.0f);
        PCT_IS(&f, k, "least size, resized back", 120.0f, 20.0f);
        one_close(&f);

        /* Text is as high as it has to be for the width that it gets: 200 x 10 in 100. */
        pct_open(&f, k, true);
        one_size(&f, true, 200.0f, 100.0f);
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_WIDTH, lnv_length(50.0f, LNV_UNIT_PERCENT)));
        PCT_IS(&f, k, "text", 100.0f, 20.0f);
        one_close(&f);
    }
}

/* Where the container has no limit there is nothing to take a percentage of: it counts as "auto" (RFC-0011 5.2). */
static void test_percent_without_limit(void)
{
    static const LnvWidgetClassId outer[] = {LNV_WIDGET_SCROLL_VIEW, LNV_WIDGET_COLUMN};
    size_t i, o;
    for (o = 0u; o < LNV_ARRAY_COUNT(outer); ++o) {
        for (i = 0u; i < LNV_ARRAY_COUNT(g_pct_boxes); ++i) {
            const PctBox *k = &g_pct_boxes[i];
            OneFix f;
            LnvNode around;
            pct_open(&f, k, false);
            LNV_REQUIRE(lnv_node_create(f.ui, outer[o], &around) == LNV_OK);
            LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), around));
            LNV_CHECK_OK(lnv_node_append(f.ui, around, f.box));
            LNV_CHECK_OK(lnv_node_set_length(f.ui, f.box, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
            LNV_CHECK_OK(lnv_node_set_length(f.ui, f.box, LNV_PROP_MIN_HEIGHT, lnv_length_dp(0.0f))); /* the theme has one for buttons */
            LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
            LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_WIDTH, lnv_length(50.0f, LNV_UNIT_PERCENT)));
            LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_HEIGHT, lnv_length(50.0f, LNV_UNIT_PERCENT)));
            PCT_IS(&f, k, "no limit in height", 100.0f, 10.0f);
            LNV_CHECK_OK(lnv_node_clear(f.ui, f.child, LNV_PROP_HEIGHT));
            LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_MAX_HEIGHT, lnv_length(50.0f, LNV_UNIT_PERCENT)));
            LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_MIN_HEIGHT, lnv_length(300.0f, LNV_UNIT_PERCENT)));
            PCT_IS(&f, k, "no limit in height, largest and least", 100.0f, 10.0f);
            one_close(&f);
        }
    }
    for (i = 0u; i < LNV_ARRAY_COUNT(g_pct_boxes); ++i) { /* the other axis: a Row does not limit the width */
        const PctBox *k = &g_pct_boxes[i];
        OneFix f;
        LnvNode around;
        pct_open(&f, k, false);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_ROW, &around) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), around));
        LNV_CHECK_OK(lnv_node_append(f.ui, around, f.box));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.box, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.box, LNV_PROP_MIN_WIDTH, lnv_length_dp(0.0f)));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_WIDTH, lnv_length(50.0f, LNV_UNIT_PERCENT)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_HEIGHT, lnv_length(50.0f, LNV_UNIT_PERCENT)));
        PCT_IS(&f, k, "no limit in width", 20.0f, 50.0f);
        one_close(&f);
    }
}

static LnvNode pct_add(OneFix *f, float w, LnvLengthUnit wu, float h, LnvLengthUnit hu)
{
    LnvNode n = {0};
    if (lnv_node_create(f->ui, f->leaf, &n) != LNV_OK) return n;
    lnv_node_set_user(f->ui, n, (void *)(uintptr_t)&g_one_leaf);
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n, LNV_PROP_WIDTH, lnv_length(w, wu)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, n, LNV_PROP_HEIGHT, lnv_length(h, hu)));
    LNV_CHECK_OK(lnv_node_append(f->ui, f->box, n));
    return n;
}

static void pct_rect_(OneFix *f, LnvNode n, float x, float y, float w, float h, const char *file, int line)
{
    const LnvRect r = lnv_node_bounds(f->ui, n);
    if (r.x != x || r.y != y || r.w != w || r.h != h) {
        lnv_test_failf(file, line, "at %g,%g: %g x %g; expected %g,%g: %g x %g", (double)r.x, (double)r.y, (double)r.w, (double)r.h,
                       (double)x, (double)y, (double)w, (double)h);
    }
}
#define PCT_AT(f, n, x, y, w, h) pct_rect_((f), (n), (x), (y), (w), (h), __FILE__, __LINE__)

static void pct_tracks(OneFix *f, LnvPropId prop, const LnvGridTrack *items, uint32_t count)
{
    LnvValue v;
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_TRACKS;
    v.u.tracks.items = items;
    v.u.tracks.count = count;
    LNV_CHECK_OK(lnv_node_set(f->ui, f->box, prop, &v));
}

/* What a percentage is of, container by container (RFC-0011 5.2). */
static void test_percent_of_what(void)
{
    const LnvLengthUnit P = LNV_UNIT_PERCENT, D = LNV_UNIT_DP, F = LNV_UNIT_FILL;
    OneFix f;
    LnvNode a, b, c;
    uint32_t i;

    /* Row: neither the other children nor the gap are taken away from it. A child that is "fill": of its share. */
    one_open(&f, LNV_WIDGET_ROW, false);
    one_size(&f, true, 200.0f, 100.0f);
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_VISIBILITY, 2u));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, f.box, LNV_PROP_GAP, 10.0f));
    a = pct_add(&f, 40.0f, D, 10.0f, D);
    b = pct_add(&f, 50.0f, P, 50.0f, P);
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    PCT_AT(&f, a, 0.0f, 0.0f, 40.0f, 10.0f);
    PCT_AT(&f, b, 50.0f, 0.0f, 100.0f, 50.0f);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, b, LNV_PROP_WIDTH, lnv_length(1.0f, F)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, b, LNV_PROP_MAX_WIDTH, lnv_length(50.0f, P)));
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    LNV_CHECK_NEAR(lnv_node_bounds(f.ui, b).w, 75.0f, 0.0f); /* 200 - 40 - 10 */
    one_close(&f);
    one_open(&f, LNV_WIDGET_COLUMN, false);
    one_size(&f, true, 100.0f, 200.0f);
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_VISIBILITY, 2u));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, f.box, LNV_PROP_GAP, 10.0f));
    a = pct_add(&f, 40.0f, D, 40.0f, D);
    b = pct_add(&f, 50.0f, P, 1.0f, F);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, b, LNV_PROP_MAX_HEIGHT, lnv_length(50.0f, P)));
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    LNV_CHECK_NEAR(lnv_node_bounds(f.ui, b).h, 75.0f, 0.0f);
    one_close(&f);

    /* Absolute: between two edges that are given, else of the container. */
    one_open(&f, LNV_WIDGET_ABSOLUTE, false);
    one_size(&f, true, 200.0f, 100.0f);
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_VISIBILITY, 2u));
    a = pct_add(&f, 50.0f, P, 50.0f, P);
    b = pct_add(&f, 50.0f, P, 50.0f, P);
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, a, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, a, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, a, LNV_PROP_ABSOLUTE_LEFT, lnv_length_dp(20.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, a, LNV_PROP_ABSOLUTE_RIGHT, lnv_length_dp(30.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, a, LNV_PROP_ABSOLUTE_TOP, lnv_length_dp(10.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, a, LNV_PROP_ABSOLUTE_BOTTOM, lnv_length_dp(20.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, b, LNV_PROP_ABSOLUTE_RIGHT, lnv_length_dp(30.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, b, LNV_PROP_ABSOLUTE_BOTTOM, lnv_length_dp(20.0f)));
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    PCT_AT(&f, a, 20.0f, 10.0f, 75.0f, 35.0f);
    PCT_AT(&f, b, 70.0f, 30.0f, 100.0f, 50.0f);
    one_close(&f);

    /* Dock: of what the children before it have left. */
    one_open(&f, LNV_WIDGET_DOCK, false);
    one_size(&f, true, 200.0f, 100.0f);
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_VISIBILITY, 2u));
    LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.box, LNV_PROP_LAST_CHILD_FILL, false));
    a = pct_add(&f, 40.0f, D, 100.0f, P);
    b = pct_add(&f, 100.0f, P, 20.0f, D);
    c = pct_add(&f, 50.0f, P, 50.0f, P);
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, a, LNV_PROP_DOCK_SIDE, 0u));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, b, LNV_PROP_DOCK_SIDE, 1u));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, c, LNV_PROP_DOCK_SIDE, 2u));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, c, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    PCT_AT(&f, a, 0.0f, 0.0f, 40.0f, 100.0f);
    PCT_AT(&f, b, 40.0f, 0.0f, 160.0f, 20.0f);
    PCT_AT(&f, c, 120.0f, 20.0f, 80.0f, 40.0f);
    one_close(&f);

    /* As wide as what is in it: 200 of 400 and 20, so 220; then half of that is 110, and the next one begins there. */
    for (i = 0u; i < 2u; ++i) {
        one_open(&f, LNV_WIDGET_DOCK, false);
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_VISIBILITY, 2u));
        LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.box, LNV_PROP_LAST_CHILD_FILL, false));
        a = pct_add(&f, 50.0f, P, 10.0f, D);
        b = pct_add(&f, 20.0f, D, 10.0f, D);
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, a, LNV_PROP_DOCK_SIDE, i == 0u ? 0u : 2u));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, b, LNV_PROP_DOCK_SIDE, i == 0u ? 0u : 2u));
        step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
        PCT_AT(&f, a, i == 0u ? 0.0f : 110.0f, 0.0f, 110.0f, 10.0f);
        PCT_AT(&f, b, i == 0u ? 110.0f : 90.0f, 0.0f, 20.0f, 10.0f);
        one_close(&f);
    }
}

/* Grid: of the cell, but of the grid where the cell is in an "auto" track, whose size comes from what is in it. */
static void test_percent_in_grid(void)
{
    const LnvLengthUnit P = LNV_UNIT_PERCENT;
    LnvGridTrack cols[3], rows[2];
    OneFix f;
    LnvNode n[3], wide;
    uint32_t i;
    memset(cols, 0, sizeof(cols));
    memset(rows, 0, sizeof(rows));
    cols[0].size = lnv_length_dp(40.0f);
    cols[1].size = lnv_length(1.0f, LNV_UNIT_FILL);
    cols[2].size = lnv_length_auto();
    rows[0].size = lnv_length_auto();
    rows[1].size = lnv_length(1.0f, LNV_UNIT_FILL);
    for (i = 0u; i < 3u; ++i) cols[i].max_size = INFINITY;
    for (i = 0u; i < 2u; ++i) rows[i].max_size = INFINITY;

    one_open(&f, LNV_WIDGET_GRID, false);
    one_size(&f, true, 200.0f, 100.0f);
    pct_tracks(&f, LNV_PROP_COLUMNS, cols, 3u);
    pct_tracks(&f, LNV_PROP_ROWS, rows, 2u);
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_VISIBILITY, 2u));
    for (i = 0u; i < 3u; ++i) {
        n[i] = pct_add(&f, 50.0f, P, i == 1u ? 50.0f : 20.0f, P);
        LNV_CHECK_OK(lnv_node_set_int(f.ui, n[i], LNV_PROP_GRID_COLUMN, (int32_t)i));
        LNV_CHECK_OK(lnv_node_set_int(f.ui, n[i], LNV_PROP_GRID_ROW, i == 1u ? 1 : 0));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, n[i], LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, n[i], LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
    }
    wide = pct_add(&f, 50.0f, P, 50.0f, P); /* over the first two columns, in the second row */
    LNV_CHECK_OK(lnv_node_set_int(f.ui, wide, LNV_PROP_GRID_ROW, 1));
    LNV_CHECK_OK(lnv_node_set_int(f.ui, wide, LNV_PROP_GRID_COLUMN_SPAN, 2));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, wide, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, wide, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    /* The columns are 40, 60 and 100 (half of the grid); the rows 20 (a fifth of it) and 80. */
    PCT_AT(&f, n[0], 0.0f, 0.0f, 20.0f, 20.0f);
    PCT_AT(&f, n[1], 40.0f, 20.0f, 30.0f, 40.0f);
    PCT_AT(&f, n[2], 100.0f, 0.0f, 100.0f, 20.0f);
    PCT_AT(&f, wide, 0.0f, 20.0f, 50.0f, 40.0f);
    one_close(&f);

    /* What is in a "fill" track is measured once more when that has its size: with the same percentages as before. */
    one_open(&f, LNV_WIDGET_GRID, true); /* an "auto" column and a "fill" row; text of half the width has two lines */
    one_size(&f, true, 200.0f, 100.0f);
    pct_tracks(&f, LNV_PROP_COLUMNS, &rows[0], 1u);
    pct_tracks(&f, LNV_PROP_ROWS, &rows[1], 1u);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_WIDTH, lnv_length(50.0f, P)));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    PCT_AT(&f, f.child, 0.0f, 0.0f, 100.0f, 20.0f);
    one_close(&f);
    one_open(&f, LNV_WIDGET_GRID, false); /* a "fill" column and an "auto" row; as wide as it is high */
    one_size(&f, true, 200.0f, 100.0f);
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_VISIBILITY, 2u));
    LNV_REQUIRE(lnv_node_create(f.ui, f.square, &wide) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.box, wide));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, wide, LNV_PROP_HEIGHT, lnv_length(50.0f, P)));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, wide, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    PCT_AT(&f, wide, 0.0f, 0.0f, 50.0f, 50.0f);
    one_close(&f);

    /* Over two tracks of which only the second one is "auto". */
    cols[0].size = lnv_length_dp(40.0f);
    cols[1].size = lnv_length_auto();
    one_open(&f, LNV_WIDGET_GRID, false);
    one_size(&f, true, 200.0f, 100.0f);
    pct_tracks(&f, LNV_PROP_COLUMNS, cols, 2u);
    pct_tracks(&f, LNV_PROP_ROWS, cols, 2u);
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_VISIBILITY, 2u));
    wide = pct_add(&f, 50.0f, P, 80.0f, P);
    LNV_CHECK_OK(lnv_node_set_int(f.ui, wide, LNV_PROP_GRID_COLUMN_SPAN, 2));
    LNV_CHECK_OK(lnv_node_set_int(f.ui, wide, LNV_PROP_GRID_ROW_SPAN, 2));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, wide, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, wide, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    PCT_AT(&f, wide, 0.0f, 0.0f, 100.0f, 80.0f);
    one_close(&f);
}

/* A tenth of a Grid of 40 + 50, then of 40 + 100: its cell stays 40 high because of the other one in it. */
static void test_percent_same_slot(void)
{
    LnvGridTrack rows[2];
    OneFix f;
    LnvNode tenth, other, below;
    memset(rows, 0, sizeof(rows));
    rows[0].size = rows[1].size = lnv_length_auto();
    rows[0].max_size = rows[1].max_size = INFINITY;
    one_open(&f, LNV_WIDGET_GRID, false);
    pct_tracks(&f, LNV_PROP_ROWS, rows, 2u);
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_VISIBILITY, 2u));
    tenth = pct_add(&f, 20.0f, LNV_UNIT_DP, 10.0f, LNV_UNIT_PERCENT);
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, tenth, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, tenth, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    other = pct_add(&f, 20.0f, LNV_UNIT_DP, 40.0f, LNV_UNIT_DP);
    below = pct_add(&f, 20.0f, LNV_UNIT_DP, 50.0f, LNV_UNIT_DP);
    LNV_CHECK_OK(lnv_node_set_int(f.ui, below, LNV_PROP_GRID_ROW, 1));
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    PCT_AT(&f, tenth, 0.0f, 0.0f, 20.0f, 9.0f);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, below, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    PCT_AT(&f, tenth, 0.0f, 0.0f, 20.0f, 14.0f);
    LNV_CHECK_NEAR(lnv_node_bounds(f.ui, other).h, 40.0f, 0.0f);
    one_close(&f);
}

/* The container gets smaller than the room that it was measured with, but what is in it does not: a least size in percent, which
 * was the larger one then, does not cut the content off. The text is 200 x 10. */
static void test_percent_least_of_less(void)
{
    static const LnvWidgetClassId boxes[] = {LNV_WIDGET_ROW, LNV_WIDGET_DOCK, LNV_WIDGET_ABSOLUTE};
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(boxes); ++i) {
        OneFix f;
        LnvRect r;
        one_open(&f, boxes[i], true); /* in 400: at least 220, so the box is 220 wide, or 240 with the other one */
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_MIN_WIDTH, lnv_length(55.0f, LNV_UNIT_PERCENT)));
        if (boxes[i] != LNV_WIDGET_ABSOLUTE) (void)pct_add(&f, 20.0f, LNV_UNIT_DP, 10.0f, LNV_UNIT_DP);
        if (boxes[i] == LNV_WIDGET_DOCK) LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.box, LNV_PROP_LAST_CHILD_FILL, false));
        step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
        r = lnv_node_bounds(f.ui, f.child);
        if (r.w < 200.0f || r.h != 10.0f) lnv_test_failf(__FILE__, __LINE__, "box %u: %g x %g", (unsigned)i, (double)r.w, (double)r.h);
        one_close(&f);
    }
    { /* the same, downwards: 20 x 100 in a Column of 300 */
        OneFix f;
        LnvNode tall;
        one_open(&f, LNV_WIDGET_COLUMN, false);
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_VISIBILITY, 2u));
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_STACK, &tall) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(f.ui, f.box, tall));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, tall, LNV_PROP_MIN_HEIGHT, lnv_length(50.0f, LNV_UNIT_PERCENT)));
        LNV_REQUIRE(lnv_node_detach(f.ui, f.child) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(f.ui, tall, f.child));
        LNV_CHECK_OK(lnv_node_clear(f.ui, f.child, LNV_PROP_VISIBILITY));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_HEIGHT, lnv_length_dp(140.0f)));
        step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
        LNV_CHECK(lnv_node_bounds(f.ui, tall).h >= 140.0f);
        one_close(&f);
    }
}

/* Across a Row or Column, a child is aligned by the size that it has in the end: 75 of 150 here, measured as 150 of 300. */
static void test_percent_aligned(void)
{
    uint32_t down, align;
    for (down = 0u; down < 2u; ++down) {
        for (align = 1u; align < 4u; ++align) {
            OneFix f;
            LnvRect r, box;
            float at;
            one_open(&f, down != 0u ? LNV_WIDGET_COLUMN : LNV_WIDGET_ROW, false);
            LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.box, LNV_PROP_CROSS_ALIGN, align));
            LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, down != 0u ? LNV_PROP_WIDTH : LNV_PROP_HEIGHT, lnv_length(50.0f, LNV_UNIT_PERCENT)));
            step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 320.0f, 320.0f, 1.0f);
            r = lnv_node_bounds(f.ui, f.child);
            box = lnv_node_bounds(f.ui, f.box);
            LNV_CHECK_NEAR(down != 0u ? box.w : box.h, 160.0f, 0.0f);
            LNV_CHECK_NEAR(down != 0u ? r.w : r.h, 80.0f, 0.0f);
            at = down != 0u ? r.x : r.y;
            if (at != (align == 1u ? 0.0f : align == 2u ? 40.0f : 80.0f)) {
                lnv_test_failf(__FILE__, __LINE__, "down %u, align %u: at %g", (unsigned)down, (unsigned)align, (double)at);
            }
            one_close(&f);
        }
    }
}

static uint32_t g_pct_arranged;

static void counted_arrange(const LnvWidgetSelf *self, LnvRect r)
{
    LNV_UNUSED(self);
    LNV_UNUSED(r);
    g_pct_arranged++;
}

/* 100% in every row, as everybody writes it: a change elsewhere does not place all of them again. */
static void test_percent_costs_nothing(void)
{
    OneFix f;
    LnvWidgetClassDesc d;
    LnvWidgetCallbacks cb;
    LnvWidgetClassId counted = 0u;
    LnvNode rows, label;
    uint32_t i;
    one_open(&f, LNV_WIDGET_COLUMN, false);
    one_size(&f, true, 200.0f, 100.0f);
    label = f.child;
    memset(&d, 0, sizeof(d));
    memset(&cb, 0, sizeof(cb));
    cb.size = (uint32_t)sizeof(cb);
    cb.arrange = counted_arrange;
    d.size = (uint32_t)sizeof(d);
    d.name = "CountedArrange";
    d.base = "Control";
    d.content = LNV_CONTENT_NONE;
    d.callbacks = &cb;
    LNV_REQUIRE(lnv_ui_register_widget(f.ui, &d, &counted) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &rows) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, rows, LNV_PROP_WIDTH, lnv_length(100.0f, LNV_UNIT_PERCENT)));
    LNV_CHECK_OK(lnv_node_append(f.ui, f.box, rows));
    for (i = 0u; i < 20u; ++i) {
        LnvNode row, cell;
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_ROW, &row) == LNV_OK && lnv_node_create(f.ui, counted, &cell) == LNV_OK);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, row, LNV_PROP_WIDTH, lnv_length(100.0f, LNV_UNIT_PERCENT)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, cell, LNV_PROP_WIDTH, lnv_length(100.0f, LNV_UNIT_PERCENT)));
        LNV_CHECK_OK(lnv_node_append(f.ui, row, cell));
        LNV_CHECK_OK(lnv_node_append(f.ui, rows, row));
    }
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    g_pct_arranged = 0u;
    LNV_CHECK_OK(lnv_node_set_length(f.ui, label, LNV_PROP_WIDTH, lnv_length_dp(50.0f))); /* as high as before */
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    LNV_CHECK_NEAR(lnv_node_bounds(f.ui, label).w, 50.0f, 0.0f);
    LNV_CHECK_EQ_U64(g_pct_arranged, 0u);
    one_close(&f);
}

/* ---- Between two edges of an Absolute (KI-2100) ---- */

static void abs_edge(OneFix *f, LnvPropId prop, float v, LnvLengthUnit u)
{
    const LnvValue x = v_len(v, u);
    LNV_CHECK_OK(lnv_node_set(f->ui, f->child, prop, &x));
}

static void test_absolute_between(void)
{
    static const LnvLengthUnit D = LNV_UNIT_DP, P = LNV_UNIT_PERCENT;
    OneFix f;
    /* A text of 200 x 10 in 300: between 20 and 180 there are 100 for it, so it has two lines. */
    one_open(&f, LNV_WIDGET_ABSOLUTE, true);
    one_size(&f, true, 300.0f, 200.0f);
    abs_edge(&f, LNV_PROP_ABSOLUTE_LEFT, 20.0f, D);
    abs_edge(&f, LNV_PROP_ABSOLUTE_RIGHT, 180.0f, D);
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    PCT_AT(&f, f.child, 20.0f, 0.0f, 100.0f, 20.0f);
    abs_edge(&f, LNV_PROP_ABSOLUTE_RIGHT, 80.0f, D); /* one edge alone: room for one line */
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    PCT_AT(&f, f.child, 20.0f, 0.0f, 200.0f, 10.0f);
    abs_edge(&f, LNV_PROP_ABSOLUTE_RIGHT, 60.0f, P); /* 180 again */
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    PCT_AT(&f, f.child, 20.0f, 0.0f, 100.0f, 20.0f);
    abs_edge(&f, LNV_PROP_ABSOLUTE_BOTTOM, 30.0f, D); /* from below, by the height that it has with two lines */
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    PCT_AT(&f, f.child, 20.0f, 150.0f, 100.0f, 20.0f);
    /* A least width in percent is of what is between them. */
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_MAX_WIDTH, lnv_length(50.0f, P)));
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    PCT_AT(&f, f.child, 20.0f, 130.0f, 50.0f, 40.0f);
    /* One edge only says where it is: it is as wide as it wants, even if that is out of the container. */
    LNV_CHECK_OK(lnv_node_clear(f.ui, f.child, LNV_PROP_MAX_WIDTH));
    LNV_CHECK_OK(lnv_node_clear(f.ui, f.child, LNV_PROP_ABSOLUTE_RIGHT));
    abs_edge(&f, LNV_PROP_ABSOLUTE_LEFT, 150.0f, D);
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    PCT_AT(&f, f.child, 150.0f, 160.0f, 200.0f, 10.0f);
    one_close(&f);

    /* The same downwards: as wide as it may be high. */
    one_open(&f, LNV_WIDGET_ABSOLUTE, false);
    one_size(&f, true, 200.0f, 100.0f);
    LNV_REQUIRE(lnv_node_detach(f.ui, f.child) == LNV_OK);
    lnv_node_destroy(f.ui, f.child);
    LNV_REQUIRE(lnv_node_create(f.ui, f.square, &f.child) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.box, f.child));
    abs_edge(&f, LNV_PROP_ABSOLUTE_TOP, 30.0f, D);
    abs_edge(&f, LNV_PROP_ABSOLUTE_BOTTOM, 30.0f, D);
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    PCT_AT(&f, f.child, 0.0f, 30.0f, 40.0f, 40.0f);
    abs_edge(&f, LNV_PROP_ABSOLUTE_TOP, 10.0f, D);
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    PCT_AT(&f, f.child, 0.0f, 10.0f, 60.0f, 60.0f);
    abs_edge(&f, LNV_PROP_ABSOLUTE_BOTTOM, 40.0f, P); /* of the height */
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    PCT_AT(&f, f.child, 0.0f, 10.0f, 50.0f, 50.0f);
    LNV_CHECK_OK(lnv_node_clear(f.ui, f.child, LNV_PROP_ABSOLUTE_BOTTOM));
    abs_edge(&f, LNV_PROP_ABSOLUTE_TOP, 50.0f, D);
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    PCT_AT(&f, f.child, 0.0f, 50.0f, 60.0f, 60.0f);
    one_close(&f);
}

/* An Absolute without a size of its own is large enough for what is in it, with the room that is asked for at each edge. */
static void test_absolute_own_size(void)
{
    static const LnvLengthUnit D = LNV_UNIT_DP;
    uint32_t i;
    for (i = 0u; i < 4u; ++i) {
        const float l = (i & 1u) != 0u ? 30.0f : 0.0f, r = (i & 2u) != 0u ? 50.0f : 0.0f;
        OneFix f;
        LnvRect b;
        one_open(&f, LNV_WIDGET_ABSOLUTE, false);
        if (l > 0.0f) {
            abs_edge(&f, LNV_PROP_ABSOLUTE_LEFT, l, D);
            abs_edge(&f, LNV_PROP_ABSOLUTE_TOP, l, D);
        }
        if (r > 0.0f) {
            abs_edge(&f, LNV_PROP_ABSOLUTE_RIGHT, r, D);
            abs_edge(&f, LNV_PROP_ABSOLUTE_BOTTOM, r, D);
        }
        step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
        b = lnv_node_bounds(f.ui, f.box);
        if (b.w != l + 20.0f + r || b.h != l + 10.0f + r) lnv_test_failf(__FILE__, __LINE__, "%u: %g x %g", (unsigned)i, (double)b.w, (double)b.h);
        PCT_AT(&f, f.child, l, l, 20.0f, 10.0f);
        if (i == 0u) { /* and also after one of them alone has changed */
            abs_edge(&f, LNV_PROP_ABSOLUTE_LEFT, 40.0f, D);
            step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
            LNV_CHECK_NEAR(lnv_node_bounds(f.ui, f.box).w, 60.0f, 0.0f);
            abs_edge(&f, LNV_PROP_ABSOLUTE_BOTTOM, 40.0f, D);
            step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
            LNV_CHECK_NEAR(lnv_node_bounds(f.ui, f.box).h, 50.0f, 0.0f);
        }
        one_close(&f);
    }
}

/* ---- Percentages where a widget looks at the size of a node first and then places it (KI-2099) ---- */

/* What is in a popup, in a window of 400 x 300: `props` are pairs of a property and its length. */
static LnvRect pct_popup(LnvWidgetClassId cls, float margin, const LnvPropId *props, const LnvLength *lengths, uint32_t count)
{
    OneFix f;
    LnvPopupDesc d = lnv_popup_desc_default();
    LnvNode content = {0};
    LnvRect r = lnv_rect(-1.0f, -1.0f, -1.0f, -1.0f);
    uint32_t i;
    one_open(&f, LNV_WIDGET_STACK, false);
    if (lnv_ui_register_builtin_widgets(f.ui, LNV_WIDGETS_EXTENDED) == LNV_OK && lnv_node_create(f.ui, cls != 0u ? cls : f.leaf, &content) == LNV_OK) {
        const LnvValue around = v_thick(margin, margin, margin, margin);
        if (cls == 0u) lnv_node_set_user(f.ui, content, (void *)(uintptr_t)&g_one_leaf);
        LNV_CHECK_OK(lnv_node_set(f.ui, content, LNV_PROP_MARGIN, &around));
        for (i = 0u; i < count; ++i) LNV_CHECK_OK(lnv_node_set_length(f.ui, content, props[i], lengths[i]));
        d.content = content;
        d.placement = LNV_POPUP_CENTER;
        LNV_CHECK_OK(lnv_ui_open_popup(f.ui, &d));
        step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
        r = lnv_node_window_bounds(f.ui, content);
        lnv_ui_close_popup(f.ui, content);
        lnv_node_destroy(f.ui, content);
    }
    one_close(&f);
    return r;
}

#define PCT_RECT(r, ex, ey, ew, eh)                                                                                            \
    do {                                                                                                                       \
        const LnvRect got_ = (r);                                                                                              \
        if (got_.x != (ex) || got_.y != (ey) || got_.w != (ew) || got_.h != (eh)) {                                            \
            lnv_test_failf(__FILE__, __LINE__, "at %g, %g: %g x %g", (double)got_.x, (double)got_.y, (double)got_.w, (double)got_.h); \
        }                                                                                                                      \
    } while (0)

static void test_percent_in_popup(void)
{
    static const LnvPropId size[] = {LNV_PROP_WIDTH, LNV_PROP_HEIGHT};
    static const LnvPropId limits[] = {LNV_PROP_WIDTH, LNV_PROP_MAX_WIDTH, LNV_PROP_MIN_HEIGHT};
    LnvLength v[3];
    v[0] = v[1] = lnv_length(50.0f, LNV_UNIT_PERCENT);
    PCT_RECT(pct_popup(0u, 0.0f, size, v, 2u), 100.0f, 75.0f, 200.0f, 150.0f);
    PCT_RECT(pct_popup(0u, 10.0f, size, v, 2u), 105.0f, 80.0f, 190.0f, 140.0f); /* of what the margins leave */
    v[0] = lnv_length_dp(300.0f);
    v[1] = lnv_length(25.0f, LNV_UNIT_PERCENT);
    v[2] = lnv_length(20.0f, LNV_UNIT_PERCENT);
    PCT_RECT(pct_popup(0u, 0.0f, limits, v, 3u), 150.0f, 120.0f, 100.0f, 60.0f);
    v[0] = v[1] = lnv_length(50.0f, LNV_UNIT_PERCENT);
    PCT_RECT(pct_popup(LNV_WIDGET_DIALOG, 0.0f, size, v, 2u), 100.0f, 75.0f, 200.0f, 150.0f);
}

typedef struct PctRows {
    LnvListModel list;
    LnvTreeModel tree;
    OneFix *f;
    LnvNode item, text; /* `text`: in a Stack, if there is one */
    bool nested;
    LnvLength w, h;
} PctRows;

static uint32_t pct_rows_count(const LnvListModel *m) { LNV_UNUSED(m); return 1u; }
static LnvResult pct_rows_subscribe(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *out)
{
    LNV_UNUSED(m); LNV_UNUSED(fn); LNV_UNUSED(user);
    *out = 1u;
    return LNV_OK;
}
static void pct_rows_unsubscribe(LnvListModel *m, uint64_t token) { LNV_UNUSED(m); LNV_UNUSED(token); }
static uint32_t pct_tree_count(const LnvTreeModel *m, uint64_t parent) { LNV_UNUSED(m); return parent == 0u ? 1u : 0u; }
static uint64_t pct_tree_id(const LnvTreeModel *m, uint64_t parent, uint32_t i) { LNV_UNUSED(m); LNV_UNUSED(parent); return (uint64_t)i + 1u; }
static bool pct_tree_has(const LnvTreeModel *m, uint64_t id) { LNV_UNUSED(m); return id == 0u; }
static LnvResult pct_tree_subscribe(LnvTreeModel *m, LnvTreeModelChangedFn fn, void *user, uint64_t *out)
{
    LNV_UNUSED(m); LNV_UNUSED(fn); LNV_UNUSED(user);
    *out = 1u;
    return LNV_OK;
}
static void pct_tree_unsubscribe(LnvTreeModel *m, uint64_t token) { LNV_UNUSED(m); LNV_UNUSED(token); }

static LnvResult pct_rows_create(LnvUi *ui, uint32_t type, void *user, LnvNode *out)
{
    PctRows *rows = (PctRows *)user;
    LnvResult res = lnv_node_create(ui, rows->nested ? LNV_WIDGET_STACK : rows->f->leaf, out);
    LNV_UNUSED(type);
    if (res != LNV_OK) return res;
    if (rows->nested) {
        LNV_CHECK_OK(lnv_node_create(ui, rows->f->text, &rows->text));
        LNV_CHECK_OK(lnv_node_set_enum(ui, rows->text, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
        LNV_CHECK_OK(lnv_node_append(ui, *out, rows->text));
    }
    rows->item = *out;
    lnv_node_set_user(ui, *out, (void *)(uintptr_t)&g_one_leaf);
    LNV_CHECK_OK(lnv_node_set_enum(ui, *out, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_enum(ui, *out, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_length(ui, *out, LNV_PROP_WIDTH, rows->w));
    return lnv_node_set_length(ui, *out, LNV_PROP_HEIGHT, rows->h);
}
static void pct_list_bind(LnvUi *ui, LnvNode n, const LnvListModel *m, uint32_t i, void *user)
{
    LNV_UNUSED(ui); LNV_UNUSED(n); LNV_UNUSED(m); LNV_UNUSED(i); LNV_UNUSED(user);
}
static void pct_cell_bind(LnvUi *ui, LnvNode n, const LnvListModel *m, uint32_t row, uint32_t col, void *user)
{
    LNV_UNUSED(ui); LNV_UNUSED(n); LNV_UNUSED(m); LNV_UNUSED(row); LNV_UNUSED(col); LNV_UNUSED(user);
}
static void pct_tree_bind(LnvUi *ui, LnvNode n, const LnvTreeModel *m, uint64_t id, uint32_t depth, bool open, bool has, void *user)
{
    LNV_UNUSED(ui); LNV_UNUSED(n); LNV_UNUSED(m); LNV_UNUSED(id); LNV_UNUSED(depth); LNV_UNUSED(open); LNV_UNUSED(has); LNV_UNUSED(user);
}

/* A row of a list (0: 40 high, 1: as high as what is in it), of a tree (2) or a cell of a table (3), all 200 wide. With
 * `out_text`, there is a text of 200 x 10 in it, which is placed there. */
static LnvRect pct_row(uint32_t kind, LnvTextAlign align, bool rtl, LnvLength w, LnvLength h, LnvRect *out_text)
{
    static const LnvWidgetClassId classes[] = {LNV_WIDGET_LIST_VIEW, LNV_WIDGET_LIST_VIEW, LNV_WIDGET_TREE_VIEW, LNV_WIDGET_TABLE_VIEW};
    LnvListModelVtbl lv;
    LnvTreeModelVtbl tv;
    OneFix f;
    PctRows rows;
    LnvRect r = lnv_rect(-1.0f, -1.0f, -1.0f, -1.0f);
    LnvNode view = {0};
    const LnvValue none = v_thick(0.0f, 0.0f, 0.0f, 0.0f);
    memset(&lv, 0, sizeof(lv));
    lv.size = (uint32_t)sizeof(lv);
    lv.count = pct_rows_count;
    lv.subscribe = pct_rows_subscribe;
    lv.unsubscribe = pct_rows_unsubscribe;
    memset(&tv, 0, sizeof(tv));
    tv.size = (uint32_t)sizeof(tv);
    tv.child_count = pct_tree_count;
    tv.child_id = pct_tree_id;
    tv.has_children = pct_tree_has;
    tv.subscribe = pct_tree_subscribe;
    tv.unsubscribe = pct_tree_unsubscribe;
    memset(&rows, 0, sizeof(rows));
    rows.list.vtbl = &lv;
    rows.tree.vtbl = &tv;
    rows.f = &f;
    rows.nested = out_text != NULL;
    rows.w = w;
    rows.h = h;
    one_open(&f, LNV_WIDGET_STACK, false);
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f.ui, LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));
    if (lnv_node_create(f.ui, classes[kind], &view) == LNV_OK) {
        LNV_CHECK_OK(lnv_node_append(f.ui, f.box, view));
        LNV_CHECK_OK(lnv_node_set(f.ui, view, LNV_PROP_PADDING, &none));
        LNV_CHECK_OK(lnv_node_set(f.ui, view, LNV_PROP_BORDER_THICKNESS, &none));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, view, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, view, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
        if (rtl) LNV_CHECK_OK(lnv_node_set_enum(f.ui, view, LNV_PROP_DIRECTION, 2u));
        if (kind == 2u) {
            LnvTreeViewDelegate dg = lnv_tree_view_delegate_default();
            dg.create_item = pct_rows_create;
            dg.bind_item = pct_tree_bind;
            dg.user = &rows;
            LNV_CHECK_OK(lnv_tree_view_set_delegate(f.ui, view, &dg));
            LNV_CHECK_OK(lnv_tree_view_set_model(f.ui, view, &rows.tree));
            LNV_CHECK_OK(lnv_node_set_float(f.ui, view, LNV_PROP_ITEM_EXTENT, 40.0f));
        } else if (kind == 3u) {
            LnvTableCellDelegate dg = lnv_table_cell_delegate_default();
            LnvTableColumnDesc col = lnv_table_column_desc_default();
            col.column_id = 0u;
            col.title_utf8 = "Column";
            col.width_dip = 116.0f; /* 100 without the space at both sides */
            col.align = align;
            dg.create_cell = pct_rows_create;
            dg.bind_cell = pct_cell_bind;
            dg.user = &rows;
            LNV_CHECK_OK(lnv_table_view_set_columns(f.ui, view, &col, 1u));
            LNV_CHECK_OK(lnv_table_view_set_delegate(f.ui, view, &dg));
            LNV_CHECK_OK(lnv_table_view_set_model(f.ui, view, &rows.list));
            LNV_CHECK_OK(lnv_node_set_float(f.ui, view, LNV_PROP_ROW_HEIGHT, 40.0f));
        } else {
            LnvListViewDelegate dg = lnv_list_view_delegate_default();
            dg.create_item = pct_rows_create;
            dg.bind_item = pct_list_bind;
            dg.user = &rows;
            LNV_CHECK_OK(lnv_list_view_set_delegate(f.ui, view, &dg));
            LNV_CHECK_OK(lnv_list_view_set_model(f.ui, view, &rows.list));
            if (kind == 0u) LNV_CHECK_OK(lnv_node_set_float(f.ui, view, LNV_PROP_ITEM_EXTENT, 40.0f));
        }
        step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
        step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
        LNV_CHECK(rows.item.id != 0u);
        r = lnv_node_bounds(f.ui, rows.item);
        if (out_text != NULL) *out_text = lnv_node_bounds(f.ui, rows.text);
        lnv_node_destroy(f.ui, view);
    }
    one_close(&f);
    return r;
}

static void test_percent_in_rows(void)
{
    const LnvLength half = lnv_length(50.0f, LNV_UNIT_PERCENT), whole = lnv_length(100.0f, LNV_UNIT_PERCENT);
    LnvRect r, text;
    PCT_RECT(pct_row(0u, 0u, false, half, half, NULL), 0.0f, 0.0f, 100.0f, 20.0f);
    PCT_RECT(pct_row(1u, 0u, false, half, half, NULL), 0.0f, 0.0f, 100.0f, 10.0f); /* no limit in height: as high as it is */
    PCT_RECT(pct_row(1u, 0u, false, whole, whole, NULL), 0.0f, 0.0f, 200.0f, 10.0f);
    r = pct_row(2u, 0u, false, lnv_length_dp(20.0f), half, NULL); /* half of 40, in the middle of them */
    LNV_CHECK_NEAR(r.h, 20.0f, 0.0f);
    LNV_CHECK_NEAR(r.y, 10.0f, 0.0f);
    r = pct_row(3u, LNV_TEXT_ALIGN_START, false, half, half, NULL);
    PCT_RECT(r, 8.0f, r.y, 50.0f, 20.0f);
    r = pct_row(3u, LNV_TEXT_ALIGN_CENTER, false, half, half, NULL);
    PCT_RECT(r, 33.0f, r.y, 50.0f, 20.0f);
    r = pct_row(3u, LNV_TEXT_ALIGN_END, false, half, half, NULL);
    PCT_RECT(r, 58.0f, r.y, 50.0f, 20.0f);
    r = pct_row(3u, LNV_TEXT_ALIGN_CENTER, true, half, half, NULL);
    PCT_RECT(r, 84.0f + 33.0f, r.y, 50.0f, 20.0f);
    /* The text in it is measured with the width that it gets: three lines of 80, and not four of 64. */
    r = pct_row(3u, LNV_TEXT_ALIGN_CENTER, true, lnv_length(80.0f, LNV_UNIT_PERCENT), whole, &text);
    LNV_CHECK_NEAR(r.w, 80.0f, 0.0f);
    PCT_RECT(text, 0.0f, 0.0f, 80.0f, 30.0f);
}

/* Down a ScrollView there is no limit, so a percentage there is "auto"; "50%" cut off half of what was in it. */
static void test_percent_in_scroll(void)
{
    static const LnvLengthUnit P = LNV_UNIT_PERCENT;
    OneFix f;
    LnvNode part;
    one_open(&f, LNV_WIDGET_SCROLL_VIEW, false);
    one_size(&f, true, 200.0f, 100.0f);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_STACK, &part) == LNV_OK);
    LNV_REQUIRE(lnv_node_detach(f.ui, f.child) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.box, part));
    LNV_CHECK_OK(lnv_node_append(f.ui, part, f.child));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, part, LNV_PROP_WIDTH, lnv_length(50.0f, P)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, part, LNV_PROP_HEIGHT, lnv_length(50.0f, P)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_HEIGHT, lnv_length_dp(400.0f)));
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    LNV_CHECK_NEAR(lnv_node_bounds(f.ui, part).w, 100.0f, 0.0f);
    LNV_CHECK_NEAR(lnv_node_bounds(f.ui, part).h, 400.0f, 0.0f);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, part, LNV_PROP_HEIGHT, lnv_length(100.0f, P)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_HEIGHT, lnv_length_dp(10.0f)));
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    LNV_CHECK_NEAR(lnv_node_bounds(f.ui, part).h, 100.0f, 0.0f); /* it fills the view, as without a height */
    one_close(&f);
}

/* ---- The tracks of a Grid (KI-2097, KI-2098) ---- */

enum { TR_AUTO, TR_FILL, TR_FILL2, TR_60 };

static LnvGridTrack track_of(int kind, float max_size)
{
    LnvGridTrack t;
    memset(&t, 0, sizeof(t));
    t.size = kind == TR_AUTO ? lnv_length_auto() : kind == TR_60 ? lnv_length_dp(60.0f) : lnv_length(kind == TR_FILL2 ? 2.0f : 1.0f, LNV_UNIT_FILL);
    t.max_size = max_size;
    return t;
}

/* A Grid with up to 2 x 2 tracks; its own child is not there. */
static void grid_open(OneFix *f, float w, float h, int col0, int col1, int row0, int row1)
{
    LnvGridTrack cols[2], rows[2];
    one_open(f, LNV_WIDGET_GRID, false);
    LNV_CHECK_OK(lnv_node_set_enum(f->ui, f->child, LNV_PROP_VISIBILITY, 2u));
    if (w > 0.0f) LNV_CHECK_OK(lnv_node_set_length(f->ui, f->box, LNV_PROP_WIDTH, lnv_length_dp(w)));
    if (h > 0.0f) LNV_CHECK_OK(lnv_node_set_length(f->ui, f->box, LNV_PROP_HEIGHT, lnv_length_dp(h)));
    cols[0] = track_of(col0, INFINITY);
    cols[1] = track_of(col1, INFINITY);
    rows[0] = track_of(row0, INFINITY);
    rows[1] = track_of(row1, INFINITY);
    pct_tracks(f, LNV_PROP_COLUMNS, cols, 2u);
    pct_tracks(f, LNV_PROP_ROWS, rows, 2u);
}

static LnvNode grid_add(OneFix *f, LnvWidgetClassId cls, int col, int col_span, int row, int row_span)
{
    LnvNode n = {0};
    if (lnv_node_create(f->ui, cls, &n) != LNV_OK) return n;
    lnv_node_set_user(f->ui, n, (void *)(uintptr_t)&g_one_leaf);
    LNV_CHECK_OK(lnv_node_set_int(f->ui, n, LNV_PROP_GRID_COLUMN, col));
    LNV_CHECK_OK(lnv_node_set_int(f->ui, n, LNV_PROP_GRID_COLUMN_SPAN, col_span));
    LNV_CHECK_OK(lnv_node_set_int(f->ui, n, LNV_PROP_GRID_ROW, row));
    LNV_CHECK_OK(lnv_node_set_int(f->ui, n, LNV_PROP_GRID_ROW_SPAN, row_span));
    LNV_CHECK_OK(lnv_node_append(f->ui, f->box, n));
    return n;
}

static void grid_step(OneFix *f)
{
    step_frame(f->ui, f->now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
}

/* An "auto" row is as high as its text is in the width of its columns, whatever makes that width. The text is 200 x 10. */
static void test_grid_text_height(void)
{
    OneFix f;
    LnvNode a, b;

    grid_open(&f, 200.0f, 0.0f, TR_FILL, TR_FILL, TR_AUTO, TR_AUTO);
    a = grid_add(&f, f.text, 0, 1, 0, 1);
    b = grid_add(&f, f.leaf, 1, 1, 1, 1);
    grid_step(&f);
    PCT_AT(&f, a, 0.0f, 0.0f, 100.0f, 20.0f);
    PCT_AT(&f, b, 100.0f, 20.0f, 100.0f, 10.0f);
    LNV_CHECK_NEAR(lnv_node_bounds(f.ui, f.box).h, 30.0f, 0.0f);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, f.box, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    grid_step(&f);
    PCT_AT(&f, a, 0.0f, 0.0f, 50.0f, 40.0f);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, f.box, LNV_PROP_WIDTH, lnv_length_dp(400.0f)));
    grid_step(&f);
    PCT_AT(&f, a, 0.0f, 0.0f, 200.0f, 10.0f);
    one_close(&f);

    grid_open(&f, 200.0f, 0.0f, TR_60, TR_60, TR_AUTO, TR_AUTO); /* two fixed columns: 120 */
    a = grid_add(&f, f.text, 0, 2, 0, 1);
    grid_step(&f);
    PCT_AT(&f, a, 0.0f, 0.0f, 120.0f, 20.0f);
    one_close(&f);

    grid_open(&f, 200.0f, 0.0f, TR_AUTO, TR_FILL, TR_AUTO, TR_AUTO); /* what is left beside an "auto" column of 20 */
    b = grid_add(&f, f.leaf, 0, 1, 0, 1);
    a = grid_add(&f, f.text, 1, 1, 0, 1);
    grid_step(&f);
    PCT_AT(&f, b, 0.0f, 0.0f, 20.0f, 20.0f);
    PCT_AT(&f, a, 20.0f, 0.0f, 180.0f, 20.0f);
    one_close(&f);

    { /* an "auto" column that may not be wider than 50 */
        LnvGridTrack cols[2];
        grid_open(&f, 200.0f, 0.0f, TR_AUTO, TR_FILL, TR_AUTO, TR_AUTO);
        cols[0] = track_of(TR_AUTO, 50.0f);
        cols[1] = track_of(TR_FILL, INFINITY);
        pct_tracks(&f, LNV_PROP_COLUMNS, cols, 2u);
        a = grid_add(&f, f.text, 0, 1, 0, 1);
        grid_step(&f);
        PCT_AT(&f, a, 0.0f, 0.0f, 50.0f, 40.0f);
        one_close(&f);
    }

    grid_open(&f, 200.0f, 100.0f, TR_FILL, TR_FILL, TR_AUTO, TR_FILL); /* a "fill" row gets what the final "auto" row leaves */
    a = grid_add(&f, f.text, 0, 1, 0, 1);
    b = grid_add(&f, f.leaf, 1, 1, 1, 1);
    grid_step(&f);
    PCT_AT(&f, a, 0.0f, 0.0f, 100.0f, 20.0f);
    PCT_AT(&f, b, 100.0f, 20.0f, 100.0f, 80.0f);
    one_close(&f);
}

/* What spans a "fill" track does not make the "auto" tracks beside it larger: there is room in the "fill" one. */
static void test_grid_span_over_fill(void)
{
    OneFix f;
    LnvNode title, label, field;
    grid_open(&f, 200.0f, 0.0f, TR_AUTO, TR_FILL, TR_AUTO, TR_AUTO);
    title = grid_add(&f, f.text, 0, 2, 0, 1); /* as wide as the grid */
    label = grid_add(&f, f.leaf, 0, 1, 1, 1);
    field = grid_add(&f, f.leaf, 1, 1, 1, 1);
    grid_step(&f);
    PCT_AT(&f, title, 0.0f, 0.0f, 200.0f, 10.0f);
    PCT_AT(&f, label, 0.0f, 10.0f, 20.0f, 10.0f);
    PCT_AT(&f, field, 20.0f, 10.0f, 180.0f, 10.0f);
    one_close(&f);
}

/* Without a limit there is nothing to share: "fill" tracks are as large as what is in them, and keep their proportions. */
static void test_grid_fill_without_limit(void)
{
    OneFix f;
    LnvNode around, a, b, c;
    uint32_t down;
    for (down = 0u; down < 2u; ++down) {
        const LnvWidgetClassId outer = down != 0u ? LNV_WIDGET_COLUMN : LNV_WIDGET_ROW;
        const int d = (int)down;
        LnvRect ra, rb, rc, box;
        if (d != 0) grid_open(&f, 100.0f, 0.0f, TR_AUTO, TR_AUTO, TR_FILL, TR_FILL2);
        else grid_open(&f, 0.0f, 100.0f, TR_FILL, TR_FILL2, TR_AUTO, TR_AUTO);
        LNV_REQUIRE(lnv_node_create(f.ui, outer, &around) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), around));
        LNV_CHECK_OK(lnv_node_append(f.ui, around, f.box));
        a = grid_add(&f, f.leaf, 0, 1, 0, 1); /* 20 x 10 */
        b = grid_add(&f, f.leaf, d != 0 ? 0 : 1, 1, d, 1);
        c = grid_add(&f, f.leaf, d != 0 ? 1 : 0, d != 0 ? 1 : 2, d != 0 ? 0 : 1, d != 0 ? 2 : 1); /* over both */
        LNV_CHECK_OK(lnv_node_set_length(f.ui, b, d != 0 ? LNV_PROP_HEIGHT : LNV_PROP_WIDTH, lnv_length_dp(50.0f)));
        grid_step(&f);
        ra = lnv_node_bounds(f.ui, a);
        rb = lnv_node_bounds(f.ui, b);
        rc = lnv_node_bounds(f.ui, c);
        box = lnv_node_bounds(f.ui, f.box);
        LNV_CHECK_NEAR(d != 0 ? ra.h : ra.w, 25.0f, 0.0f); /* half of the other, which needs 50 */
        LNV_CHECK_NEAR(d != 0 ? rb.y : rb.x, 25.0f, 0.0f);
        LNV_CHECK_NEAR(d != 0 ? rb.h : rb.w, 50.0f, 0.0f);
        LNV_CHECK_NEAR(d != 0 ? rc.h : rc.w, 75.0f, 0.0f);
        LNV_CHECK_NEAR(d != 0 ? box.h : box.w, 75.0f, 0.0f);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, c, d != 0 ? LNV_PROP_MIN_HEIGHT : LNV_PROP_MIN_WIDTH, lnv_length_dp(120.0f)));
        grid_step(&f);
        box = lnv_node_bounds(f.ui, f.box);
        LNV_CHECK(d != 0 ? box.h >= 120.0f : box.w >= 120.0f); /* what is over both has room */
        one_close(&f);
    }
}

/* "fill" tracks that their least or largest size holds back: the others share what is left, so there is no gap, and nothing sticks
 * out as long as the least sizes fit. */
static void test_grid_fill_limits(void)
{
    static const struct { float room, gap, weight[3], least[3], most[3], want[3]; } c[] = {
        {200.0f, 0.0f, {1.0f, 2.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {12.0f, 0.0f, 0.0f}, {12.0f, 188.0f, 0.0f}},
        {120.0f, 0.0f, {1.0f, 1.0f, 0.0f}, {90.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {90.0f, 30.0f, 0.0f}},
        {300.0f, 0.0f, {1.0f, 1.0f, 1.0f}, {0.0f, 200.0f, 0.0f}, {50.0f, 0.0f, 0.0f}, {50.0f, 200.0f, 50.0f}},
        {320.0f, 10.0f, {1.0f, 1.0f, 1.0f}, {0.0f, 130.0f, 0.0f}, {20.0f, 0.0f, 0.0f}, {20.0f, 140.0f, 140.0f}}, /* 100 each at first */
        {300.0f, 0.0f, {1.0f, 1.0f, 1.0f}, {160.0f, 80.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {160.0f, 80.0f, 60.0f}}, /* the second only after the first */
        {300.0f, 0.0f, {1.0f, 1.0f, 1.0f}, {0.0f, 200.0f, 0.0f}, {90.0f, 0.0f, 0.0f}, {50.0f, 200.0f, 50.0f}}, /* 100 is too much for the first, 50 not */
        {300.0f, 0.0f, {1.0f, 2.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {50.0f, 70.0f, 0.0f}, {50.0f, 70.0f, 0.0f}}, /* none is left that could */
        {100.0f, 0.0f, {1.0f, 1.0f, 0.0f}, {80.0f, 70.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {80.0f, 70.0f, 0.0f}}, /* too large in any case */
    };
    size_t i;
    uint32_t down, k;
    for (i = 0u; i < LNV_ARRAY_COUNT(c); ++i) {
        for (down = 0u; down < 2u; ++down) {
            const uint32_t count = c[i].weight[2] > 0.0f ? 3u : 2u;
            LnvGridTrack t[3];
            LnvNode n[3];
            OneFix f;
            float at = 0.0f;
            grid_open(&f, down != 0u ? 100.0f : c[i].room, down != 0u ? c[i].room : 100.0f, TR_FILL, 0, TR_FILL, 0);
            for (k = 0u; k < count; ++k) {
                t[k] = track_of(TR_FILL, c[i].most[k] > 0.0f ? c[i].most[k] : INFINITY);
                t[k].size.value = c[i].weight[k];
                t[k].min_size = c[i].least[k];
                n[k] = grid_add(&f, f.leaf, down != 0u ? 0 : (int)k, 1, down != 0u ? (int)k : 0, 1);
            }
            pct_tracks(&f, down != 0u ? LNV_PROP_ROWS : LNV_PROP_COLUMNS, t, count);
            LNV_CHECK_OK(lnv_node_set_float(f.ui, f.box, down != 0u ? LNV_PROP_ROW_GAP : LNV_PROP_COLUMN_GAP, c[i].gap));
            grid_step(&f);
            for (k = 0u; k < count; ++k) {
                const LnvRect r = lnv_node_bounds(f.ui, n[k]);
                const float size = down != 0u ? r.h : r.w, pos = down != 0u ? r.y : r.x;
                if (fabsf(size - c[i].want[k]) > 0.01f || fabsf(pos - at) > 0.01f) {
                    lnv_test_failf(__FILE__, __LINE__, "case %d, down %u, track %u: %g at %g; expected %g at %g", (int)i, (unsigned)down, (unsigned)k,
                                   (double)size, (double)pos, (double)c[i].want[k], (double)at);
                }
                at += c[i].want[k] + c[i].gap;
            }
            one_close(&f);
        }
    }
    { /* Without a limit the text next to a small one gets the room that it was measured with. */
        LnvGridTrack t[2];
        OneFix f;
        LnvNode around, a, b;
        grid_open(&f, 0.0f, 0.0f, TR_FILL, 0, TR_AUTO, 0);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_ROW, &around) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), around));
        LNV_CHECK_OK(lnv_node_append(f.ui, around, f.box));
        t[0] = track_of(TR_FILL, 12.0f);
        t[1] = track_of(TR_FILL2, INFINITY);
        pct_tracks(&f, LNV_PROP_COLUMNS, t, 2u);
        a = grid_add(&f, f.leaf, 0, 1, 0, 1);
        b = grid_add(&f, f.text, 1, 1, 0, 1);
        grid_step(&f);
        LNV_CHECK_NEAR(lnv_node_bounds(f.ui, a).w, 12.0f, 0.0f);
        LNV_CHECK_NEAR(lnv_node_bounds(f.ui, b).w, 200.0f, 0.0f);
        LNV_CHECK_NEAR(lnv_node_bounds(f.ui, b).h, 10.0f, 0.0f);
        one_close(&f);
    }
}

/* What is over "auto" tracks grows all of them; what one cannot take because of its largest size goes to the others. */
static void test_grid_span_limits(void)
{
    OneFix f;
    LnvNode over, a, b;
    LnvGridTrack t[3];
    grid_open(&f, 400.0f, 100.0f, TR_AUTO, 0, TR_AUTO, 0);
    t[0] = track_of(TR_AUTO, 12.0f);
    t[1] = track_of(TR_AUTO, INFINITY);
    t[1].min_size = 25.0f;
    t[2] = track_of(TR_AUTO, 40.0f);
    pct_tracks(&f, LNV_PROP_COLUMNS, t, 3u);
    over = grid_add(&f, f.leaf, 0, 3, 0, 1);
    a = grid_add(&f, f.leaf, 0, 1, 1, 1);
    b = grid_add(&f, f.leaf, 1, 1, 1, 1);
    pct_tracks(&f, LNV_PROP_ROWS, &t[1], 1u);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, over, LNV_PROP_WIDTH, lnv_length_dp(120.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, a, LNV_PROP_WIDTH, lnv_length(1.0f, LNV_UNIT_FILL)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, b, LNV_PROP_WIDTH, lnv_length(1.0f, LNV_UNIT_FILL)));
    grid_step(&f); /* 12, 25 and 0; 83 more: 41.5 for each of two, but only 40 in the third */
    LNV_CHECK_NEAR(lnv_node_bounds(f.ui, a).w, 12.0f, 0.0f);
    LNV_CHECK_NEAR(lnv_node_bounds(f.ui, b).w, 68.0f, 0.0f);
    { /* A "fill" track counts too where there is no limit. */
        LnvNode around;
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_ROW, &around) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), around));
        LNV_CHECK_OK(lnv_node_detach(f.ui, f.box));
        LNV_CHECK_OK(lnv_node_append(f.ui, around, f.box));
        LNV_CHECK_OK(lnv_node_clear(f.ui, f.box, LNV_PROP_WIDTH));
        t[0] = track_of(TR_FILL, 12.0f);
        t[1] = track_of(TR_AUTO, INFINITY);
        pct_tracks(&f, LNV_PROP_COLUMNS, t, 2u);
        LNV_CHECK_OK(lnv_node_set_length(f.ui, a, LNV_PROP_WIDTH, lnv_length_dp(12.0f)));
        grid_step(&f);
        LNV_CHECK_NEAR(lnv_node_bounds(f.ui, b).x, 12.0f, 0.0f);
        LNV_CHECK_NEAR(lnv_node_bounds(f.ui, b).w, 108.0f, 0.0f);
        /* What is over "auto" and "fill" makes the "fill" track larger, as it does where there is a limit. If the "auto" track grew
         * too, it would lose that when the grid is arranged, and the "2fill" track beside them would get a part of it. */
        t[0] = track_of(TR_AUTO, INFINITY);
        t[1] = track_of(TR_FILL, INFINITY);
        t[2] = track_of(TR_FILL, INFINITY);
        t[2].size = lnv_length(2.0f, LNV_UNIT_FILL);
        pct_tracks(&f, LNV_PROP_COLUMNS, t, 3u);
        LNV_CHECK_OK(lnv_node_set_int(f.ui, over, LNV_PROP_GRID_COLUMN_SPAN, 2));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, a, LNV_PROP_WIDTH, lnv_length_dp(20.0f)));
        grid_step(&f);
        LNV_CHECK_NEAR(lnv_node_bounds(f.ui, b).x, 20.0f, 0.0f);
        LNV_CHECK_NEAR(lnv_node_bounds(f.ui, b).w, 100.0f, 0.0f);
        LNV_CHECK_NEAR(lnv_node_bounds(f.ui, f.box).w, 320.0f, 0.0f);
    }
    one_close(&f);
}

static void grid_tracks(OneFix *f, LnvPropId prop, LnvGridTrack a, LnvGridTrack b)
{
    LnvGridTrack t[2];
    t[0] = a;
    t[1] = b;
    pct_tracks(f, prop, t, 2u);
}

/* An edge in the middle of a pixel goes to the next one, for both nodes that meet there. */
static void test_half_pixel(void)
{
    OneFix f;
    LnvNode a, b;
    grid_open(&f, 200.0f, 100.0f, TR_AUTO, TR_AUTO, TR_AUTO, TR_AUTO);
    a = grid_add(&f, f.leaf, 0, 1, 0, 1);
    b = grid_add(&f, f.leaf, 1, 1, 1, 1);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, a, LNV_PROP_WIDTH, lnv_length_dp(10.5f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, a, LNV_PROP_HEIGHT, lnv_length_dp(6.5f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, b, LNV_PROP_WIDTH, lnv_length_dp(10.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, b, LNV_PROP_HEIGHT, lnv_length_dp(6.0f)));
    grid_step(&f);
    PCT_AT(&f, a, 0.0f, 0.0f, 11.0f, 7.0f);
    PCT_AT(&f, b, 11.0f, 7.0f, 10.0f, 6.0f); /* 20.5 is 21 */
    LNV_CHECK_OK(lnv_node_set_length(f.ui, a, LNV_PROP_WIDTH, lnv_length_dp(10.46f)));
    grid_step(&f);
    PCT_AT(&f, a, 0.0f, 0.0f, 10.0f, 7.0f);
    one_close(&f);
}

/* The width of the widget here depends on the height that it may have, up to 60 x 60. */
static void test_grid_room(void)
{
    OneFix f;
    LnvNode a, b;
    LnvGridTrack t;

    /* An "auto" column beside a "fill" row, which has no size yet when the column gets its own. */
    grid_open(&f, 200.0f, 100.0f, TR_AUTO, TR_FILL, TR_FILL, TR_AUTO);
    a = grid_add(&f, f.square, 0, 1, 0, 1);
    b = grid_add(&f, f.leaf, 1, 1, 0, 1);
    grid_step(&f);
    PCT_AT(&f, a, 0.0f, 0.0f, 60.0f, 100.0f);
    PCT_AT(&f, b, 60.0f, 0.0f, 140.0f, 100.0f);
    one_close(&f);

    /* A fixed row of 30: known from the beginning. */
    grid_open(&f, 200.0f, 100.0f, TR_AUTO, TR_FILL, TR_AUTO, TR_AUTO);
    t = track_of(TR_60, INFINITY);
    t.size = lnv_length_dp(30.0f);
    grid_tracks(&f, LNV_PROP_ROWS, t, track_of(TR_AUTO, INFINITY));
    a = grid_add(&f, f.square, 0, 1, 0, 1);
    b = grid_add(&f, f.leaf, 1, 1, 0, 1);
    grid_step(&f);
    PCT_AT(&f, a, 0.0f, 0.0f, 30.0f, 30.0f);
    PCT_AT(&f, b, 30.0f, 0.0f, 170.0f, 30.0f);
    one_close(&f);

    /* A "fill" row that an "auto" one of 10 leaves 40. */
    grid_open(&f, 200.0f, 50.0f, TR_FILL, TR_FILL, TR_AUTO, TR_FILL);
    (void)grid_add(&f, f.leaf, 0, 1, 0, 1);
    a = grid_add(&f, f.square, 1, 1, 1, 1);
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, a, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    grid_step(&f);
    PCT_AT(&f, a, 100.0f, 10.0f, 40.0f, 40.0f);
    one_close(&f);

    /* Percentages are of the grid also in tracks that may not get so large. */
    grid_open(&f, 200.0f, 100.0f, TR_FILL, TR_FILL, TR_AUTO, TR_AUTO);
    grid_tracks(&f, LNV_PROP_ROWS, track_of(TR_AUTO, 30.0f), track_of(TR_AUTO, INFINITY));
    a = grid_add(&f, f.square, 0, 1, 0, 1);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, a, LNV_PROP_HEIGHT, lnv_length(50.0f, LNV_UNIT_PERCENT)));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, a, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, a, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
    grid_step(&f);
    PCT_AT(&f, a, 0.0f, 0.0f, 50.0f, 50.0f);
    one_close(&f);
    grid_open(&f, 200.0f, 100.0f, TR_AUTO, TR_FILL, TR_AUTO, TR_AUTO);
    grid_tracks(&f, LNV_PROP_COLUMNS, track_of(TR_AUTO, 60.0f), track_of(TR_FILL, INFINITY));
    a = grid_add(&f, f.text, 0, 1, 0, 1);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, a, LNV_PROP_WIDTH, lnv_length(50.0f, LNV_UNIT_PERCENT)));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, a, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, a, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
    grid_step(&f);
    PCT_AT(&f, a, 0.0f, 0.0f, 100.0f, 20.0f);
    one_close(&f);

    /* What is over two tracks also has the gap: 45 + 20 + 45, so the text has two lines. */
    grid_open(&f, 110.0f, 0.0f, TR_FILL, TR_FILL, TR_AUTO, TR_AUTO);
    LNV_CHECK_OK(lnv_node_set_float(f.ui, f.box, LNV_PROP_COLUMN_GAP, 20.0f));
    a = grid_add(&f, f.text, 0, 2, 0, 1);
    grid_step(&f);
    PCT_AT(&f, a, 0.0f, 0.0f, 110.0f, 20.0f);
    one_close(&f);
}

static void test_grid_track_sizes(void)
{
    OneFix f;
    LnvNode a, b, wide;
    LnvGridTrack t;

    /* The least size of a "fill" track is no share. */
    grid_open(&f, 200.0f, 100.0f, TR_FILL, TR_FILL, TR_AUTO, TR_AUTO);
    t = track_of(TR_FILL, INFINITY);
    t.min_size = 10.0f;
    grid_tracks(&f, LNV_PROP_COLUMNS, t, track_of(TR_FILL, INFINITY));
    a = grid_add(&f, f.leaf, 1, 1, 0, 1);
    grid_step(&f);
    PCT_AT(&f, a, 100.0f, 0.0f, 100.0f, 10.0f);
    one_close(&f);

    /* First what is in one column, then what is over both, in whatever order they are. */
    grid_open(&f, 200.0f, 100.0f, TR_AUTO, TR_AUTO, TR_AUTO, TR_AUTO);
    wide = grid_add(&f, f.leaf, 0, 2, 0, 1);
    a = grid_add(&f, f.leaf, 0, 1, 1, 1);
    b = grid_add(&f, f.leaf, 1, 1, 1, 1);
    LNV_CHECK_OK(lnv_node_set_length(f.ui, wide, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, a, LNV_PROP_WIDTH, lnv_length_dp(50.0f)));
    grid_step(&f);
    LNV_CHECK_NEAR(lnv_node_bounds(f.ui, b).x, 55.0f, 0.0f); /* 50 and 20, then 5 more for each */
    LNV_CHECK_NEAR(lnv_node_bounds(f.ui, b).w, 25.0f, 0.0f);
    one_close(&f);
}

/* The size of a Grid that is as large as what is in it is the one that its columns have in the end. */
static void test_grid_own_size(void)
{
    OneFix f;
    LnvGridTrack t;
    LnvNode grid2, column, small, large;
    LnvValue v;

    grid_open(&f, 0.0f, 100.0f, TR_AUTO, TR_AUTO, TR_FILL, TR_AUTO); /* 60 x 60 in a row that gets its height last */
    (void)grid_add(&f, f.square, 0, 1, 0, 1);
    grid_step(&f);
    LNV_CHECK_NEAR(lnv_node_bounds(f.ui, f.box).w, 60.0f, 0.0f);
    t = track_of(TR_60, INFINITY);
    t.size = lnv_length_dp(30.0f);
    grid_tracks(&f, LNV_PROP_ROWS, t, track_of(TR_AUTO, INFINITY)); /* 30 x 30 in a fixed one */
    grid_step(&f);
    LNV_CHECK_NEAR(lnv_node_bounds(f.ui, f.box).w, 30.0f, 0.0f);
    one_close(&f);

    /* Two Grids with a common column: the one that was measured first gets the width of the other in the same frame. */
    grid_open(&f, 0.0f, 0.0f, TR_AUTO, TR_AUTO, TR_AUTO, TR_AUTO);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &column) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), column));
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_GRID, &grid2) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, grid2, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    LNV_CHECK_OK(lnv_node_append(f.ui, column, f.box));
    LNV_CHECK_OK(lnv_node_append(f.ui, column, grid2));
    t = track_of(TR_AUTO, INFINITY);
    t.shared_group = "labels";
    pct_tracks(&f, LNV_PROP_COLUMNS, &t, 1u);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_TRACKS;
    v.u.tracks.items = &t;
    v.u.tracks.count = 1u;
    LNV_CHECK_OK(lnv_node_set(f.ui, grid2, LNV_PROP_COLUMNS, &v));
    small = grid_add(&f, f.leaf, 0, 1, 0, 1);
    large = grid_add(&f, f.leaf, 0, 1, 0, 1);
    LNV_CHECK_OK(lnv_node_detach(f.ui, large));
    LNV_CHECK_OK(lnv_node_append(f.ui, grid2, large));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, large, LNV_PROP_WIDTH, lnv_length_dp(50.0f)));
    grid_step(&f);
    LNV_CHECK_NEAR(lnv_node_bounds(f.ui, grid2).w, 50.0f, 0.0f);
    LNV_CHECK_NEAR(lnv_node_bounds(f.ui, f.box).w, 50.0f, 0.0f);
    LNV_CHECK_NEAR(lnv_node_bounds(f.ui, small).w, 50.0f, 0.0f);
    one_close(&f);
}

static uint32_t g_grid_measured;

static LnvMeasureResult counted_measure(const LnvWidgetSelf *self, LnvConstraints c)
{
    g_grid_measured++;
    return one_text_measure(self, c);
}

/* What is in a cell is measured as seldom as possible: Grids in Grids multiply that. */
static void test_grid_measures_once(void)
{
    static const struct { int col, row; uint32_t most; } cases[] = {
        {TR_FILL, TR_AUTO, 1u}, {TR_FILL, TR_FILL, 1u}, {TR_60, TR_AUTO, 1u}, {TR_60, TR_60, 1u}, {TR_AUTO, TR_AUTO, 2u}, {TR_AUTO, TR_FILL, 2u}, {TR_AUTO, TR_60, 2u}};
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(cases); ++i) {
        OneFix f;
        LnvWidgetClassDesc d;
        LnvWidgetCallbacks cb;
        LnvWidgetClassId counted = 0u;
        grid_open(&f, 200.0f, 100.0f, cases[i].col, TR_FILL, cases[i].row, TR_FILL);
        memset(&d, 0, sizeof(d));
        memset(&cb, 0, sizeof(cb));
        cb.size = (uint32_t)sizeof(cb);
        cb.measure = counted_measure;
        d.size = (uint32_t)sizeof(d);
        d.name = "Counted";
        d.base = "Control";
        d.content = LNV_CONTENT_NONE;
        d.callbacks = &cb;
        LNV_REQUIRE(lnv_ui_register_widget(f.ui, &d, &counted) == LNV_OK);
        (void)grid_add(&f, counted, 0, 1, 0, 1);
        g_grid_measured = 0u;
        grid_step(&f);
        if (g_grid_measured == 0u || g_grid_measured > cases[i].most) {
            lnv_test_failf(__FILE__, __LINE__, "column %d, row %d: measured %u times; %u are enough", cases[i].col, cases[i].row,
                           (unsigned)g_grid_measured, (unsigned)cases[i].most);
        }
        one_close(&f);
    }
}

/* A container that is as large as what is in it: the room that a percentage is of changes with the other child, while the one
 * with the percentage is not measured again, and can even keep its slot. It must be where it would be in a new tree. */
static void test_percent_after_change(void)
{
    static const float sizes[][2] = {{60.0f, 60.0f}, {250.0f, 60.0f}, {250.0f, 200.0f}, {330.0f, 260.0f}, {60.0f, 60.0f}, {300.0f, 180.0f}};
    static const LnvPropId props[][2] = {{LNV_PROP_WIDTH, LNV_PROP_HEIGHT}, {LNV_PROP_MAX_WIDTH, LNV_PROP_MAX_HEIGHT}, {LNV_PROP_MIN_WIDTH, LNV_PROP_MIN_HEIGHT}};
    size_t i, kind, step;
    uint32_t cross, axes;
    for (i = 0u; i < LNV_ARRAY_COUNT(g_pct_boxes); ++i) {
        const PctBox *k = &g_pct_boxes[i];
        if (k->cls == LNV_WIDGET_PANEL || k->cls == LNV_WIDGET_BUTTON) continue; /* one child only */
        for (kind = 0u; kind < LNV_ARRAY_COUNT(props); ++kind) {
            for (cross = 0u; cross < 4u; ++cross) for (axes = 1u; axes < 4u; ++axes) { /* bit 0: a percentage in width, bit 1: in height */
                OneFix kept, fresh;
                LnvNode other[2];
                uint32_t which;
                memset(&kept, 0, sizeof(kept));
                memset(&fresh, 0, sizeof(fresh));
                for (step = 0u; step < LNV_ARRAY_COUNT(sizes); ++step) {
                    LnvRect a, b;
                    for (which = 0u; which < 2u; ++which) {
                        OneFix *f = which == 0u ? &kept : &fresh;
                        if (which == 1u || step == 0u) {
                            pct_open(f, k, false);
                            if (k->cls == LNV_WIDGET_ROW || k->cls == LNV_WIDGET_COLUMN) LNV_CHECK_OK(lnv_node_set_enum(f->ui, f->box, LNV_PROP_CROSS_ALIGN, cross));
                            LNV_CHECK_OK(lnv_node_set_enum(f->ui, f->child, LNV_PROP_H_ALIGN, cross));
                            LNV_CHECK_OK(lnv_node_set_enum(f->ui, f->child, LNV_PROP_V_ALIGN, cross));
                            if (kind == 1u) { /* larger than the limit */
                                LNV_CHECK_OK(lnv_node_set_length(f->ui, f->child, LNV_PROP_WIDTH, lnv_length_dp(390.0f)));
                                LNV_CHECK_OK(lnv_node_set_length(f->ui, f->child, LNV_PROP_HEIGHT, lnv_length_dp(290.0f)));
                            }
                            if ((axes & 1u) != 0u) LNV_CHECK_OK(lnv_node_set_length(f->ui, f->child, props[kind][0], lnv_length(30.0f, LNV_UNIT_PERCENT)));
                            if ((axes & 2u) != 0u) LNV_CHECK_OK(lnv_node_set_length(f->ui, f->child, props[kind][1], lnv_length(20.0f, LNV_UNIT_PERCENT)));
                            LNV_REQUIRE(lnv_node_create(f->ui, LNV_WIDGET_STACK, &other[which]) == LNV_OK);
                            LNV_CHECK_OK(lnv_node_append(f->ui, f->box, other[which]));
                        }
                        LNV_CHECK_OK(lnv_node_set_length(f->ui, other[which], LNV_PROP_WIDTH, lnv_length_dp(sizes[step][0])));
                        LNV_CHECK_OK(lnv_node_set_length(f->ui, other[which], LNV_PROP_HEIGHT, lnv_length_dp(sizes[step][1])));
                        step_frame(f->ui, f->now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
                    }
                    a = lnv_node_bounds(kept.ui, kept.child);
                    b = lnv_node_bounds(fresh.ui, fresh.child);
                    if (a.x != b.x || a.y != b.y || a.w != b.w || a.h != b.h) {
                        lnv_test_failf(__FILE__, __LINE__, "%s, kind %u, align %u, axes %u, step %u: %g,%g %g x %g; in a new tree %g,%g %g x %g", k->name,
                                       (unsigned)kind, (unsigned)cross, (unsigned)axes, (unsigned)step, (double)a.x, (double)a.y, (double)a.w, (double)a.h,
                                       (double)b.x, (double)b.y, (double)b.w, (double)b.h);
                    }
                    one_close(&fresh);
                }
                one_close(&kept);
            }
        }
    }
}

/* Quarters meet, and end where the container ends, on every display scale and at every width; they never need a second line.
 * An edge is often in the middle of a pixel then, and must be rounded to the same side for both that meet there (KI-2096). */
static void test_percent_edges(void)
{
    static const float scales[] = {1.0f, 1.25f, 1.5f, 1.75f, 2.0f};
    uint32_t test, s, step, i;
    for (test = 0u; test < 16u; ++test) {
        /* Row, Row with wrap, Column, Column with wrap; percentages as the size, the largest, the least, or "fill" */
        const uint32_t mode = test % 4u, kind = test / 4u;
        const bool horiz = mode < 2u;
        const uint32_t count = 4u;
        OneFix f;
        LnvNode n[4], inner;
        one_open(&f, LNV_WIDGET_PANEL, false);
        LNV_REQUIRE(lnv_node_create(f.ui, horiz ? LNV_WIDGET_ROW : LNV_WIDGET_COLUMN, &inner) == LNV_OK);
        if ((mode & 1u) != 0u) LNV_CHECK_OK(lnv_node_set_bool(f.ui, inner, LNV_PROP_WRAP, true));
        LNV_CHECK_OK(lnv_node_detach(f.ui, f.child));
        LNV_CHECK_OK(lnv_node_append(f.ui, f.box, inner));
        for (i = 0u; i < count; ++i) {
            LNV_REQUIRE(lnv_node_create(f.ui, f.leaf, &n[i]) == LNV_OK);
            lnv_node_set_user(f.ui, n[i], (void *)(uintptr_t)&g_one_leaf);
            if (kind == 1u) LNV_CHECK_OK(lnv_node_set_length(f.ui, n[i], horiz ? LNV_PROP_WIDTH : LNV_PROP_HEIGHT, lnv_length_dp(90.0f)));
            LNV_CHECK_OK(lnv_node_set_length(f.ui, n[i], horiz ? (kind == 0u ? LNV_PROP_WIDTH : kind == 1u ? LNV_PROP_MAX_WIDTH : LNV_PROP_MIN_WIDTH)
                                                               : (kind == 0u ? LNV_PROP_HEIGHT : kind == 1u ? LNV_PROP_MAX_HEIGHT : LNV_PROP_MIN_HEIGHT),
                                             lnv_length(25.0f, LNV_UNIT_PERCENT)));
            if (kind == 3u) {
                LNV_CHECK_OK(lnv_node_clear(f.ui, n[i], horiz ? LNV_PROP_MIN_WIDTH : LNV_PROP_MIN_HEIGHT));
                LNV_CHECK_OK(lnv_node_set_length(f.ui, n[i], horiz ? LNV_PROP_WIDTH : LNV_PROP_HEIGHT, lnv_length(1.0f, LNV_UNIT_FILL)));
            }
            LNV_CHECK_OK(lnv_node_append(f.ui, inner, n[i]));
        }
        LNV_CHECK_OK(lnv_node_append(f.ui, inner, f.child));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_VISIBILITY, 2u)); /* takes no room */
        for (s = 0u; s < LNV_ARRAY_COUNT(scales); ++s) {
            for (step = 0u; step < 40u; ++step) {
                const float pixel = 1.0f / scales[s] + 1e-3f;
                float end = 0.0f, room;
                LnvValue m = v_thick(0.3f * (float)(step % 7u), 0.4f * (float)(step % 5u), 0.0f, 0.0f);
                LnvRect in;
                one_size(&f, true, 100.0f + 1.37f * (float)step, 80.0f + 0.61f * (float)step);
                LNV_CHECK_OK(lnv_node_set(f.ui, f.box, LNV_PROP_MARGIN, &m));
                step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, scales[s]);
                in = lnv_node_bounds(f.ui, inner);
                room = horiz ? in.w : in.h;
                for (i = 0u; i < count; ++i) {
                    const LnvRect r = lnv_node_bounds(f.ui, n[i]);
                    const float at = horiz ? r.x : r.y, size = horiz ? r.w : r.h, across = horiz ? r.y : r.x;
                    if (fabsf(at - end) > 1e-3f || fabsf(size - room * 0.25f) > pixel || across != 0.0f) {
                        lnv_test_failf(__FILE__, __LINE__, "test %u, scale %g, step %u, child %u: at %g (after %g), across %g, size %g of %g",
                                       (unsigned)test, (double)scales[s], (unsigned)step, (unsigned)i, (double)at, (double)end,
                                       (double)across, (double)size, (double)room);
                    }
                    end = at + size;
                }
                if (fabsf(end - room) > 1e-3f) {
                    lnv_test_failf(__FILE__, __LINE__, "test %u, scale %g, step %u: they end at %g of %g", (unsigned)test,
                                   (double)scales[s], (unsigned)step, (double)end, (double)room);
                }
            }
        }
        one_close(&f);
    }
}

/* ==== Random RTL Mirror Differential Test (RFC-0011 §5.2, KI-2091, KI-2118) ================== */

typedef struct RtlTreeNode_ {
    LnvNode node;
    int parent_idx;
    LnvWidgetClassId kind;
    bool mirror;
    bool fixed_dir;
    bool is_absolute;
} RtlTreeNode_;

static uint32_t rtl_rng_(uint32_t *s)
{
    uint32_t x = *s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}

static void rtl_build_node_(LnvUi *ui, uint32_t *rng, RtlTreeNode_ *arr, int *count, int max_nodes,
                            int parent_idx, int depth, bool parent_is_abs, bool parent_no_mirror,
                            bool parent_fixed_dir, uint32_t grid_r, uint32_t grid_c)
{
    static const LnvWidgetClassId k_kinds[6] = {
        LNV_WIDGET_ROW, LNV_WIDGET_COLUMN, LNV_WIDGET_STACK,
        LNV_WIDGET_GRID, LNV_WIDGET_ABSOLUTE, LNV_WIDGET_PANEL
    };
    int idx;
    LnvWidgetClassId kind;
    LnvNode n;
    bool no_mirror = parent_no_mirror;
    bool fixed_dir = parent_fixed_dir;
    uint32_t r;

    if (*count >= max_nodes) return;
    if (depth >= 3 || (*count > 4 && (rtl_rng_(rng) % 3u) == 0u)) {
        kind = LNV_WIDGET_PANEL;
    } else {
        kind = k_kinds[rtl_rng_(rng) % 6u];
    }
    n.id = 0u;
    LNV_REQUIRE(lnv_node_create(ui, kind, &n) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, arr[parent_idx].node, n));

    /* Symmetric horizontal padding & margin so LTR <-> RTL mirror is exact. */
    {
        float pad_x = (float)((rtl_rng_(rng) % 3u) * 4u);
        float pad_y = (float)((rtl_rng_(rng) % 3u) * 2u);
        float mar_x = (float)((rtl_rng_(rng) % 3u) * 2u);
        float mar_y = (float)((rtl_rng_(rng) % 3u) * 2u);
        LnvValue pv = v_thick(pad_x, pad_y, pad_x, pad_y);
        LnvValue mv = v_thick(mar_x, mar_y, mar_x, mar_y);
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_PADDING, &pv));
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_MARGIN, &mv));
    }

    /* Random mirror=false or explicit direction=ltr subtrees (exclude from flip). */
    if (!no_mirror && depth == 1 && arr[parent_idx].kind == LNV_WIDGET_STACK && (rtl_rng_(rng) % 5u) == 0u) {
        no_mirror = true;
    }
    if (no_mirror) {
        LnvValue bv = v_b(false);
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_MIRROR, &bv));
    }
    if (!fixed_dir && depth == 1 && arr[parent_idx].kind == LNV_WIDGET_STACK && (rtl_rng_(rng) % 5u) == 0u) {
        LnvValue dv = v_e(1u); /* explicit ltr */
        fixed_dir = true;
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_DIRECTION, &dv));
    }

    /* Random sizing, min/max, alignment. */
    r = rtl_rng_(rng) % 4u;
    if (r == 0u) {
        LnvValue wv = v_len_dp((float)(20u + (rtl_rng_(rng) % 6u) * 12u));
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_WIDTH, &wv));
    } else if (r == 1u && arr[parent_idx].kind == LNV_WIDGET_ROW) {
        LnvValue wv = v_len((float)(1u + (rtl_rng_(rng) % 2u)), LNV_UNIT_FILL);
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_WIDTH, &wv));
    } else if (r == 2u) {
        LnvValue mx = v_len_dp((float)(24u + (rtl_rng_(rng) % 5u) * 14u));
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_MAX_WIDTH, &mx));
    }
    if ((rtl_rng_(rng) % 3u) == 0u) {
        LnvValue mn = v_len_dp((float)(12u + (rtl_rng_(rng) % 3u) * 8u));
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_MIN_WIDTH, &mn));
    }
    {
        LnvValue hv = v_len_dp((float)(18u + (rtl_rng_(rng) % 4u) * 10u));
        LnvValue ha = v_e(rtl_rng_(rng) % 4u); /* stretch, start, center, end */
        LnvValue va = v_e(rtl_rng_(rng) % 4u);
        if (kind == LNV_WIDGET_PANEL || (rtl_rng_(rng) & 1u)) {
            LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_HEIGHT, &hv));
        }
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_H_ALIGN, &ha));
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_V_ALIGN, &va));
    }

    if (parent_is_abs) {
        /* Absolute child: explicit left/top (never swapped in RTL); set mirror=false on child so its own hAlign doesn't flip. */
        LnvValue lv = v_len_dp((float)((rtl_rng_(rng) % 5u) * 10u));
        LnvValue tv = v_len_dp((float)((rtl_rng_(rng) % 4u) * 8u));
        LnvValue bv = v_b(false);
        no_mirror = true;
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_ABSOLUTE_LEFT, &lv));
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_ABSOLUTE_TOP, &tv));
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_MIRROR, &bv));
    }
    if (arr[parent_idx].kind == LNV_WIDGET_GRID) {
        LnvValue rv = v_i((int32_t)grid_r);
        LnvValue cv = v_i((int32_t)grid_c);
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_GRID_ROW, &rv));
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_GRID_COLUMN, &cv));
    }

    idx = (*count)++;
    arr[idx].node = n;
    arr[idx].parent_idx = parent_idx;
    arr[idx].kind = kind;
    arr[idx].mirror = !no_mirror;
    arr[idx].fixed_dir = fixed_dir;
    arr[idx].is_absolute = (kind == LNV_WIDGET_ABSOLUTE);

    if (depth >= 3 || *count >= max_nodes) return;

    if (kind == LNV_WIDGET_ROW || kind == LNV_WIDGET_COLUMN) {
        LnvValue gv = v_f((float)((rtl_rng_(rng) % 3u) * 4u));
        LnvValue ma = v_e(rtl_rng_(rng) % 6u);
        LnvValue ca = v_e(rtl_rng_(rng) % 4u);
        LnvValue wr = v_b((rtl_rng_(rng) % 4u) == 0u);
        int nc = 1 + (int)(rtl_rng_(rng) % 3u);
        int k;
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_GAP, &gv));
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_MAIN_ALIGN, &ma));
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_CROSS_ALIGN, &ca));
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_WRAP, &wr));
        for (k = 0; k < nc && *count < max_nodes; ++k) {
            rtl_build_node_(ui, rng, arr, count, max_nodes, idx, depth + 1, false, no_mirror, fixed_dir, 0u, 0u);
        }
    } else if (kind == LNV_WIDGET_GRID) {
        LnvGridTrack cols[3], rows[2];
        LnvValue cv, rv, cg, rg;
        uint32_t ncols = 2u + (rtl_rng_(rng) % 2u);
        uint32_t nrows = 1u + (rtl_rng_(rng) % 2u);
        uint32_t ci, ri;
        memset(cols, 0, sizeof(cols));
        memset(rows, 0, sizeof(rows));
        for (ci = 0u; ci < ncols; ++ci) {
            uint32_t u = rtl_rng_(rng) % 3u;
            cols[ci].size = (u == 0u) ? lnv_length_dp((float)(30u + (rtl_rng_(rng) % 3u) * 20u))
                            : (u == 1u) ? lnv_length((float)(1u + (rtl_rng_(rng) % 2u)), LNV_UNIT_FILL)
                                        : lnv_length_auto();
            cols[ci].max_size = INFINITY;
        }
        for (ri = 0u; ri < nrows; ++ri) {
            rows[ri].size = lnv_length_auto();
            rows[ri].max_size = INFINITY;
        }
        memset(&cv, 0, sizeof(cv));
        cv.type = LNV_VALUE_TRACKS;
        cv.u.tracks.items = cols;
        cv.u.tracks.count = ncols;
        memset(&rv, 0, sizeof(rv));
        rv.type = LNV_VALUE_TRACKS;
        rv.u.tracks.items = rows;
        rv.u.tracks.count = nrows;
        cg = v_f((float)((rtl_rng_(rng) % 3u) * 4u));
        rg = v_f((float)((rtl_rng_(rng) % 3u) * 4u));
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_COLUMNS, &cv));
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_ROWS, &rv));
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_COLUMN_GAP, &cg));
        LNV_CHECK_OK(lnv_node_set(ui, n, LNV_PROP_ROW_GAP, &rg));
        for (ri = 0u; ri < nrows && *count < max_nodes; ++ri) {
            for (ci = 0u; ci < ncols && *count < max_nodes; ++ci) {
                rtl_build_node_(ui, rng, arr, count, max_nodes, idx, depth + 1, false, no_mirror, fixed_dir, ri, ci);
            }
        }
    } else if (kind == LNV_WIDGET_STACK || kind == LNV_WIDGET_ABSOLUTE) {
        int nc = 1 + (int)(rtl_rng_(rng) % 3u);
        int k;
        for (k = 0; k < nc && *count < max_nodes; ++k) {
            rtl_build_node_(ui, rng, arr, count, max_nodes, idx, depth + 1, kind == LNV_WIDGET_ABSOLUTE,
                            no_mirror, fixed_dir, 0u, 0u);
        }
    } else if (kind == LNV_WIDGET_PANEL && (rtl_rng_(rng) & 1u)) {
        rtl_build_node_(ui, rng, arr, count, max_nodes, idx, depth + 1, false, no_mirror, fixed_dir, 0u, 0u);
    }
}

static void test_layout_random_rtl_mirror(void)
{
    uint32_t rng = 0x5711F11Fu;
    int tree_i;
    for (tree_i = 0; tree_i < 120; ++tree_i) {
        LnvContext *ctx = NULL;
        LnvUi *ui = NULL;
        RtlTreeNode_ arr[24];
        LnvRect ltr_b[24], rtl_b[24];
        int count = 1, i;
        LnvValue dir_ltr = v_e(1u);
        LnvValue dir_rtl = v_e(2u);

        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
        LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

        memset(arr, 0, sizeof(arr));
        arr[0].node = lnv_ui_root(ui);
        arr[0].parent_idx = -1;
        arr[0].kind = LNV_WIDGET_STACK;
        arr[0].mirror = true;
        arr[0].fixed_dir = false;
        arr[0].is_absolute = false;

        rtl_build_node_(ui, &rng, arr, &count, 20, 0, 0, false, false, false, 0u, 0u);

        LNV_CHECK_OK(lnv_node_set(ui, arr[0].node, LNV_PROP_DIRECTION, &dir_ltr));
        step_frame(ui, 1000000LL, 400.0f, 300.0f, 1.0f);
        for (i = 0; i < count; ++i) ltr_b[i] = lnv_node_bounds(ui, arr[i].node);

        LNV_CHECK_OK(lnv_node_set(ui, arr[0].node, LNV_PROP_DIRECTION, &dir_rtl));
        step_frame(ui, 2000000LL, 400.0f, 300.0f, 1.0f);
        for (i = 0; i < count; ++i) rtl_b[i] = lnv_node_bounds(ui, arr[i].node);

        for (i = 1; i < count; ++i) {
            int p = arr[i].parent_idx;
            bool should_mirror = !arr[p].fixed_dir && arr[p].mirror && !arr[p].is_absolute && arr[i].mirror;
            LnvValue pv_pad, pv_brd;
            float inset_x, span_w;
            float exp_x;
            memset(&pv_pad, 0, sizeof(pv_pad));
            memset(&pv_brd, 0, sizeof(pv_brd));
            (void)lnv_node_get(ui, arr[p].node, LNV_PROP_PADDING, &pv_pad);
            (void)lnv_node_get(ui, arr[p].node, LNV_PROP_BORDER_THICKNESS, &pv_brd);
            /* content_rect.w is clamped >= 0, so a box crushed narrower than 2*inset mirrors around its 0-wide content box. */
            inset_x = pv_pad.u.thickness.left + pv_pad.u.thickness.right +
                      pv_brd.u.thickness.left + pv_brd.u.thickness.right;
            span_w = fmaxf(rtl_b[p].w, inset_x);
            exp_x = should_mirror ? (span_w - (ltr_b[i].x + ltr_b[i].w)) : ltr_b[i].x;
            /* Allow <= 1.01 DIP for half-pixel tie-breaking on odd centered/spaced edges. */
            if (fabsf(rtl_b[i].w - ltr_b[i].w) > 1.01f || fabsf(rtl_b[i].h - ltr_b[i].h) > 1.01f ||
                fabsf(rtl_b[i].y - ltr_b[i].y) > 1.01f || fabsf(rtl_b[i].x - exp_x) > 1.01f) {
                LnvValue pv_ha, pv_mar;
                (void)lnv_node_get(ui, arr[i].node, LNV_PROP_H_ALIGN, &pv_ha);
                (void)lnv_node_get(ui, arr[i].node, LNV_PROP_MARGIN, &pv_mar);
                lnv_test_failf(__FILE__, __LINE__,
                               "tree %d node %d (kind=%u parent_kind=%u mirror=%d/%d fixed=%d ha=%u ppad=%.1f mar=%.1f): "
                               "ltr=(%.1f,%.1f %.1fx%.1f) rtl=(%.1f,%.1f %.1fx%.1f) exp_x=%.1f pw=%.1f",
                               tree_i, i, (unsigned)arr[i].kind, (unsigned)arr[p].kind,
                               (int)arr[p].mirror, (int)arr[i].mirror, (int)arr[p].fixed_dir,
                               (unsigned)pv_ha.u.bits, pv_pad.u.thickness.left, pv_mar.u.thickness.left,
                               ltr_b[i].x, ltr_b[i].y, ltr_b[i].w, ltr_b[i].h,
                               rtl_b[i].x, rtl_b[i].y, rtl_b[i].w, rtl_b[i].h, exp_x, rtl_b[p].w);
                lnv_ui_destroy(ui);
                lnv_context_destroy(ctx);
                return;
            }
        }
        lnv_ui_destroy(ui);
        lnv_context_destroy(ctx);
    }
}

/* KI-2091 (RFC-0011 §5.2): under RTL + mirror, hAlign=stretch that does not fill its slot (maxWidth
 * or definite width) must align to the leading (right) edge like hAlign=start; mirror=false stays left. */
static void test_layout_rtl_stretch_max_width(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode stack, col, c_stack, c_col, c_nomir;
    LnvValue dir_rtl = v_e(2u);
    LnvValue w200 = v_len_dp(200.0f), h100 = v_len_dp(100.0f), h20 = v_len_dp(20.0f), max50 = v_len_dp(50.0f);
    LnvValue nomir = v_b(false);
    LnvRect b;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    stack.id = col.id = c_stack.id = c_col.id = c_nomir.id = 0u;
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_STACK, &stack) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &c_stack) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &c_col) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &c_nomir) == LNV_OK);

    LNV_CHECK_OK(lnv_node_set(ui, stack, LNV_PROP_DIRECTION, &dir_rtl));
    LNV_CHECK_OK(lnv_node_set(ui, stack, LNV_PROP_WIDTH, &w200));
    LNV_CHECK_OK(lnv_node_set(ui, stack, LNV_PROP_HEIGHT, &h100));
    LNV_CHECK_OK(lnv_node_set(ui, c_stack, LNV_PROP_MAX_WIDTH, &max50));
    LNV_CHECK_OK(lnv_node_set(ui, c_stack, LNV_PROP_HEIGHT, &h20));

    LNV_CHECK_OK(lnv_node_set(ui, col, LNV_PROP_DIRECTION, &dir_rtl));
    LNV_CHECK_OK(lnv_node_set(ui, col, LNV_PROP_WIDTH, &w200));
    LNV_CHECK_OK(lnv_node_set(ui, col, LNV_PROP_HEIGHT, &h100));
    LNV_CHECK_OK(lnv_node_set(ui, c_col, LNV_PROP_MAX_WIDTH, &max50));
    LNV_CHECK_OK(lnv_node_set(ui, c_col, LNV_PROP_HEIGHT, &h20));
    LNV_CHECK_OK(lnv_node_set(ui, c_nomir, LNV_PROP_MAX_WIDTH, &max50));
    LNV_CHECK_OK(lnv_node_set(ui, c_nomir, LNV_PROP_HEIGHT, &h20));
    LNV_CHECK_OK(lnv_node_set(ui, c_nomir, LNV_PROP_MIRROR, &nomir));

    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), stack));
    LNV_CHECK_OK(lnv_node_append(ui, stack, c_stack));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), col));
    LNV_CHECK_OK(lnv_node_append(ui, col, c_col));
    LNV_CHECK_OK(lnv_node_append(ui, col, c_nomir));

    step_frame(ui, 1000000LL, 400.0f, 300.0f, 1.0f);

    b = lnv_node_bounds(ui, c_stack);
    LNV_CHECK_NEAR(b.w, 50.0f, 0.01f);
    LNV_CHECK_NEAR(b.x, 150.0f, 0.01f);

    b = lnv_node_bounds(ui, c_col);
    LNV_CHECK_NEAR(b.w, 50.0f, 0.01f);
    LNV_CHECK_NEAR(b.x, 150.0f, 0.01f);

    b = lnv_node_bounds(ui, c_nomir);
    LNV_CHECK_NEAR(b.w, 50.0f, 0.01f);
    LNV_CHECK_NEAR(b.x, 0.0f, 0.01f);

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

/* On which side a child starts is about the container. Its own direction is about what is in it. */
/* The child of a Button is in the middle at its own size; one that has no room there begins where the button begins. */
static void test_layout_rtl_center_too_wide(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode box = {0u}, child = {0u};
    LnvValue v = v_len_dp(200.0f);
    uint32_t dir, wide;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_BUTTON, &box) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_STACK, &child) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set(ui, box, LNV_PROP_WIDTH, &v));
    v = v_thick(0.0f, 0.0f, 0.0f, 0.0f);
    LNV_CHECK_OK(lnv_node_set(ui, box, LNV_PROP_PADDING, &v));
    LNV_CHECK_OK(lnv_node_set(ui, box, LNV_PROP_BORDER_THICKNESS, &v));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), box));
    LNV_CHECK_OK(lnv_node_append(ui, box, child));
    for (wide = 0u; wide < 2u; ++wide) {
        const float w = wide != 0u ? 300.0f : 100.0f;
        v = v_len_dp(w);
        LNV_CHECK_OK(lnv_node_set(ui, child, LNV_PROP_WIDTH, &v));
        for (dir = 1u; dir < 3u; ++dir) {
            LnvRect o, b;
            LNV_CHECK_OK(lnv_node_set_enum(ui, box, LNV_PROP_DIRECTION, dir));
            step_frame(ui, (int64_t)(wide * 2u + dir) * 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
            o = lnv_node_window_bounds(ui, box);
            b = lnv_node_window_bounds(ui, child);
            LNV_CHECK_NEAR(o.w, 200.0f, 0.01f);
            LNV_CHECK_NEAR(b.w, w, 0.01f);
            LNV_CHECK_NEAR(b.x - o.x, wide == 0u ? 50.0f : dir == 2u ? -100.0f : 0.0f, 0.01f);
        }
    }
    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

static void test_layout_rtl_island(void)
{
    static const LnvWidgetClassId boxes[] = {LNV_WIDGET_STACK, LNV_WIDGET_COLUMN, LNV_WIDGET_PANEL, LNV_WIDGET_GRID};
    size_t i;
    uint32_t align, child_dir, dir, nomir;
    for (i = 0u; i < LNV_ARRAY_COUNT(boxes); ++i) {
        for (align = 0u; align < 4u; ++align) for (child_dir = 0u; child_dir < 3u; ++child_dir) for (nomir = 0u; nomir < 2u; ++nomir) {
            LnvContext *ctx = NULL;
            LnvUi *ui = NULL;
            LnvNode box = {0u}, child = {0u}, inner = {0u};
            LnvValue v;
            int64_t now = 0;
            LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
            LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
            LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
            LNV_REQUIRE(lnv_node_create(ui, boxes[i], &box) == LNV_OK);
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_STACK, &child) == LNV_OK);
            LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_STACK, &inner) == LNV_OK);
            v = v_len_dp(200.0f);
            LNV_CHECK_OK(lnv_node_set(ui, box, LNV_PROP_WIDTH, &v));
            if (boxes[i] == LNV_WIDGET_PANEL) {
                v = v_thick(0.0f, 0.0f, 0.0f, 0.0f);
                LNV_CHECK_OK(lnv_node_set(ui, box, LNV_PROP_BORDER_THICKNESS, &v));
            }
            v = v_len_dp(50.0f);
            LNV_CHECK_OK(lnv_node_set(ui, child, LNV_PROP_WIDTH, &v));
            LNV_CHECK_OK(lnv_node_set_enum(ui, child, LNV_PROP_H_ALIGN, align));
            if (child_dir != 0u) LNV_CHECK_OK(lnv_node_set_enum(ui, child, LNV_PROP_DIRECTION, child_dir));
            if (nomir != 0u) LNV_CHECK_OK(lnv_node_set_bool(ui, child, LNV_PROP_MIRROR, false));
            v = v_len_dp(10.0f);
            LNV_CHECK_OK(lnv_node_set(ui, inner, LNV_PROP_WIDTH, &v));
            LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), box));
            LNV_CHECK_OK(lnv_node_append(ui, box, child));
            LNV_CHECK_OK(lnv_node_append(ui, child, inner));
            for (dir = 1u; dir < 5u; ++dir) { /* and back: the slot of the child stays the same */
                const bool right = (dir & 1u) == 0u, own = child_dir == 2u || (child_dir == 0u && right);
                float want = align == 2u ? 75.0f : align == 3u ? 150.0f : 0.0f;
                LnvRect b;
                if (right && nomir == 0u) want = 150.0f - want;
                LNV_CHECK_OK(lnv_node_set_enum(ui, box, LNV_PROP_DIRECTION, right ? 2u : 1u));
                step_frame(ui, now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
                b = lnv_node_bounds(ui, child);
                LNV_CHECK_NEAR(b.x, want, 0.01f);
                LNV_CHECK_NEAR(b.w, 50.0f, 0.01f);
                b = lnv_node_bounds(ui, inner);
                LNV_CHECK_NEAR(b.x, own && nomir == 0u ? 40.0f : 0.0f, 0.01f);
            }
            lnv_ui_destroy(ui);
            lnv_context_destroy(ctx);
        }
    }
}

/* KI-2118 (RFC-0011 §5.2): under RTL + mirror, Column mirrors crossAlign (start=right, end=left)
 * and wrapped columns right-to-left; mirror=false stays LTR. */
static void test_layout_rtl_column_cross_align(void)
{
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode col_s, col_e, col_nm, c_s, c_e, c_nm;
    LnvValue dir_rtl = v_e(2u);
    LnvValue w200 = v_len_dp(200.0f), h100 = v_len_dp(100.0f), w40 = v_len_dp(40.0f), h20 = v_len_dp(20.0f);
    LnvValue ca_start = v_e(1u), ca_end = v_e(3u), nomir = v_b(false);
    LnvRect b;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);

    col_s.id = col_e.id = col_nm.id = c_s.id = c_e.id = c_nm.id = 0u;
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col_s) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col_e) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_COLUMN, &col_nm) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &c_s) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &c_e) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &c_nm) == LNV_OK);

    LNV_CHECK_OK(lnv_node_set(ui, col_s, LNV_PROP_DIRECTION, &dir_rtl));
    LNV_CHECK_OK(lnv_node_set(ui, col_s, LNV_PROP_WIDTH, &w200));
    LNV_CHECK_OK(lnv_node_set(ui, col_s, LNV_PROP_HEIGHT, &h100));
    LNV_CHECK_OK(lnv_node_set(ui, col_s, LNV_PROP_CROSS_ALIGN, &ca_start));
    LNV_CHECK_OK(lnv_node_set(ui, c_s, LNV_PROP_WIDTH, &w40));
    LNV_CHECK_OK(lnv_node_set(ui, c_s, LNV_PROP_HEIGHT, &h20));

    LNV_CHECK_OK(lnv_node_set(ui, col_e, LNV_PROP_DIRECTION, &dir_rtl));
    LNV_CHECK_OK(lnv_node_set(ui, col_e, LNV_PROP_WIDTH, &w200));
    LNV_CHECK_OK(lnv_node_set(ui, col_e, LNV_PROP_HEIGHT, &h100));
    LNV_CHECK_OK(lnv_node_set(ui, col_e, LNV_PROP_CROSS_ALIGN, &ca_end));
    LNV_CHECK_OK(lnv_node_set(ui, c_e, LNV_PROP_WIDTH, &w40));
    LNV_CHECK_OK(lnv_node_set(ui, c_e, LNV_PROP_HEIGHT, &h20));

    LNV_CHECK_OK(lnv_node_set(ui, col_nm, LNV_PROP_DIRECTION, &dir_rtl));
    LNV_CHECK_OK(lnv_node_set(ui, col_nm, LNV_PROP_MIRROR, &nomir));
    LNV_CHECK_OK(lnv_node_set(ui, col_nm, LNV_PROP_WIDTH, &w200));
    LNV_CHECK_OK(lnv_node_set(ui, col_nm, LNV_PROP_HEIGHT, &h100));
    LNV_CHECK_OK(lnv_node_set(ui, col_nm, LNV_PROP_CROSS_ALIGN, &ca_start));
    LNV_CHECK_OK(lnv_node_set(ui, c_nm, LNV_PROP_WIDTH, &w40));
    LNV_CHECK_OK(lnv_node_set(ui, c_nm, LNV_PROP_HEIGHT, &h20));
    LNV_CHECK_OK(lnv_node_set(ui, c_nm, LNV_PROP_MIRROR, &nomir));

    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), col_s));
    LNV_CHECK_OK(lnv_node_append(ui, col_s, c_s));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), col_e));
    LNV_CHECK_OK(lnv_node_append(ui, col_e, c_e));
    LNV_CHECK_OK(lnv_node_append(ui, lnv_ui_root(ui), col_nm));
    LNV_CHECK_OK(lnv_node_append(ui, col_nm, c_nm));

    step_frame(ui, 1000000LL, 400.0f, 300.0f, 1.0f);

    b = lnv_node_bounds(ui, c_s);
    LNV_CHECK_NEAR(b.x, 160.0f, 0.01f);
    LNV_CHECK_NEAR(b.w, 40.0f, 0.01f);

    b = lnv_node_bounds(ui, c_e);
    LNV_CHECK_NEAR(b.x, 0.0f, 0.01f);
    LNV_CHECK_NEAR(b.w, 40.0f, 0.01f);

    b = lnv_node_bounds(ui, c_nm);
    LNV_CHECK_NEAR(b.x, 0.0f, 0.01f);

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

/* KI-2092: Stack baseline must reflect vAlign offset (center/end), and Panel/Button/Stack
 * children with height=fill + maxHeight must use their clamped placed height for baseline offset. */
static void test_layout_stack_and_fill_max_height_baseline(void)
{
    static const LnvWidgetClassId boxes[] = {LNV_WIDGET_STACK, LNV_WIDGET_PANEL, LNV_WIDGET_BUTTON};
    const LnvValue fill = v_len(1.0f, LNV_UNIT_FILL);
    uint32_t b, va, mode;
    for (b = 0u; b < LNV_ARRAY_COUNT(boxes); ++b) {
        /* mode 0: auto height; mode 1: height=fill + maxHeight=50; mode 2 (Stack only): auto-height Stack with 60-tall sibling */
        uint32_t modes = (boxes[b] == LNV_WIDGET_STACK) ? 3u : 2u;
        for (mode = 0u; mode < modes; ++mode) {
            for (va = 0u; va < 4u; ++va) {
                OneFix f;
                LnvNode row, beside, tall;
                LnvRect in, at;
                one_open(&f, boxes[b], false);
                LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_ROW, &row) == LNV_OK);
                LNV_REQUIRE(lnv_node_create(f.ui, f.leaf, &beside) == LNV_OK);
                lnv_node_set_user(f.ui, beside, (void *)(uintptr_t)&g_one_leaf);
                LNV_CHECK_OK(lnv_node_set_enum(f.ui, row, LNV_PROP_CROSS_ALIGN, 4u)); /* baseline */
                LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), row));
                LNV_CHECK_OK(lnv_node_append(f.ui, row, f.box));
                LNV_CHECK_OK(lnv_node_append(f.ui, row, beside));
                if (mode == 2u) {
                    tall.id = 0u;
                    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &tall) == LNV_OK);
                    LNV_CHECK_OK(lnv_node_set_length(f.ui, tall, LNV_PROP_WIDTH, lnv_length_dp(20.0f)));
                    LNV_CHECK_OK(lnv_node_set_length(f.ui, tall, LNV_PROP_HEIGHT, lnv_length_dp(60.0f)));
                    LNV_CHECK_OK(lnv_node_append(f.ui, f.box, tall));
                } else {
                    one_size(&f, false, 100.0f, 60.0f);
                }
                LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_V_ALIGN, va));
                if (mode == 1u) {
                    LNV_CHECK_OK(lnv_node_set(f.ui, f.child, LNV_PROP_HEIGHT, &fill));
                    LNV_CHECK_OK(lnv_node_set_length(f.ui, f.child, LNV_PROP_MAX_HEIGHT, lnv_length_dp(50.0f)));
                }
                step_frame(f.ui, 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
                in = lnv_node_window_bounds(f.ui, f.child);
                at = lnv_node_window_bounds(f.ui, beside);
                if (fabsf(in.y - at.y) > 0.01f) {
                    lnv_test_failf(__FILE__, __LINE__, "box %u mode %u vAlign %u: child.y=%g beside.y=%g",
                                   (unsigned)b, (unsigned)mode, (unsigned)va, (double)in.y, (double)at.y);
                }
                one_close(&f);
            }
        }
    }
}

/* A collapsed child of a Row, a Column or a Stack is as good as none: no room, no gap, no margin, no part of what is left over, no line
 * of its own, and the line of the next one is that of the container. */
static void test_layout_collapsed_is_no_child(void)
{
    static const LnvWidgetClassId boxes[] = {LNV_WIDGET_ROW, LNV_WIDGET_COLUMN, LNV_WIDGET_STACK};
    uint32_t b, align, cross, where, wrap;
    for (b = 0u; b < LNV_ARRAY_COUNT(boxes); ++b) {
        for (align = 0u; align < 6u; ++align) {
            for (cross = 0u; cross < (boxes[b] == LNV_WIDGET_ROW ? 5u : 4u); ++cross) {
                for (where = 0u; where < 8u; ++where) {       /* 0 to 3: before which one it is; 4 to 7: the container is as large as they are */
                    for (wrap = 0u; wrap < (b < 2u ? 2u : 1u); ++wrap) {
                        LnvRect with[5], without[5];
                        uint32_t k, i;
                        for (k = 0u; k < 2u; ++k) {
                            OneFix f;
                            LnvNode row, beside, kids[3], gone;
                            LnvValue v;
                            one_open(&f, boxes[b], false);
                            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_ROW, &row) == LNV_OK);
                            LNV_REQUIRE(lnv_node_create(f.ui, f.leaf, &beside) == LNV_OK);
                            lnv_node_set_user(f.ui, beside, (void *)(uintptr_t)&g_one_leaf);
                            LNV_CHECK_OK(lnv_node_set_enum(f.ui, row, LNV_PROP_CROSS_ALIGN, 4u)); /* baseline */
                            LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), row));
                            LNV_CHECK_OK(lnv_node_append(f.ui, row, f.box));
                            LNV_CHECK_OK(lnv_node_append(f.ui, row, beside));
                            lnv_node_destroy(f.ui, f.child);
                            if (boxes[b] != LNV_WIDGET_STACK) {
                                LNV_CHECK_OK(lnv_node_set_float(f.ui, f.box, LNV_PROP_GAP, 7.0f));
                                LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.box, LNV_PROP_MAIN_ALIGN, align));
                                LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.box, LNV_PROP_CROSS_ALIGN, cross));
                                LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.box, LNV_PROP_WRAP, wrap != 0u));
                            }
                            if (where < 4u) one_size(&f, false, wrap != 0u ? 50.0f : 120.0f, wrap != 0u ? 50.0f : 120.0f);
                            for (i = 0u; i < 4u; ++i) {
                                if (i == where % 4u && k == 0u) {
                                    LNV_REQUIRE(lnv_node_create(f.ui, f.leaf, &gone) == LNV_OK);
                                    lnv_node_set_user(f.ui, gone, (void *)(uintptr_t)&g_one_leaf);
                                    v = v_thick(5.0f, 5.0f, 5.0f, 5.0f);
                                    LNV_CHECK_OK(lnv_node_set(f.ui, gone, LNV_PROP_MARGIN, &v));
                                    v = v_len(1.0f, LNV_UNIT_FILL);
                                    LNV_CHECK_OK(lnv_node_set(f.ui, gone, b == 1u ? LNV_PROP_HEIGHT : LNV_PROP_WIDTH, &v));
                                    LNV_CHECK_OK(lnv_node_set_enum(f.ui, gone, LNV_PROP_VISIBILITY, 2u));
                                    LNV_CHECK_OK(lnv_node_append(f.ui, f.box, gone));
                                }
                                if (i == 3u) break;
                                LNV_REQUIRE(lnv_node_create(f.ui, f.leaf, &kids[i]) == LNV_OK);
                                lnv_node_set_user(f.ui, kids[i], (void *)(uintptr_t)&g_one_leaf);
                                LNV_CHECK_OK(lnv_node_append(f.ui, f.box, kids[i]));
                            }
                            v = v_thick(0.0f, 2.0f * (float)align, 0.0f, 0.0f);
                            LNV_CHECK_OK(lnv_node_set(f.ui, kids[0], LNV_PROP_MARGIN, &v));
                            step_frame(f.ui, 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
                            for (i = 0u; i < 5u; ++i) {
                                (k == 0u ? with : without)[i] = lnv_node_window_bounds(f.ui, i < 3u ? kids[i] : i == 3u ? f.box : beside);
                            }
                            one_close(&f);
                        }
                        for (i = 0u; i < 5u; ++i) {
                            if (fabsf(with[i].x - without[i].x) + fabsf(with[i].y - without[i].y) + fabsf(with[i].w - without[i].w) +
                                    fabsf(with[i].h - without[i].h) > 0.01f) {
                                lnv_test_failf(__FILE__, __LINE__, "box %u, mainAlign %u, crossAlign %u, at %u, wrap %u: %u is at %g, %g and not at %g, %g",
                                               (unsigned)b, (unsigned)align, (unsigned)cross, (unsigned)where, (unsigned)wrap, (unsigned)i,
                                               (double)with[i].x, (double)with[i].y, (double)without[i].x, (double)without[i].y);
                            }
                        }
                        if (b == 2u && align + cross > 0u) where = 8u;      /* a Stack has none of them */
                    }
                }
            }
        }
    }
}

/* A child of a Stack is as high as the Stack unless it says something else, and a Button has its text in the middle of that: what is
 * beside it on the line stands where it does for a Button that is that high by itself. */
static void test_layout_stack_baseline_of_a_stretched_child(void)
{
    /* 0: the Button itself; 1, 2: in a Panel, a Stack of that height; 3: in a Stack that is as high because of another child;
     * 4: that in one more Stack; 5: in a Stack with a maxHeight of its own, which it is smaller than */
    static const char *const how[] = {"alone", "Panel", "Stack", "Stack with a high child", "Stack in a Stack", "maxHeight"};
    float y[LNV_ARRAY_COUNT(how)] = {0};
    uint32_t k;
    for (k = 0u; k < LNV_ARRAY_COUNT(how); ++k) {
        const LnvValue none = v_thick(0.0f, 0.0f, 0.0f, 0.0f);
        OneFix f;
        LnvNode row, beside, tall, in;
        one_open(&f, LNV_WIDGET_BUTTON, false);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_ROW, &row) == LNV_OK);
        LNV_REQUIRE(lnv_node_create(f.ui, f.leaf, &beside) == LNV_OK);
        lnv_node_set_user(f.ui, beside, (void *)(uintptr_t)&g_one_leaf);
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, row, LNV_PROP_CROSS_ALIGN, 4u)); /* baseline */
        LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), row));
        in = f.box;
        if (k != 0u) {
            LNV_REQUIRE(lnv_node_create(f.ui, k == 1u ? LNV_WIDGET_PANEL : LNV_WIDGET_STACK, &in) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set(f.ui, in, LNV_PROP_PADDING, &none));
            LNV_CHECK_OK(lnv_node_set(f.ui, in, LNV_PROP_BORDER_THICKNESS, &none));
            LNV_CHECK_OK(lnv_node_append(f.ui, in, f.box));
            LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.box, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_STRETCH));
        }
        if (k == 4u) {
            LnvNode outer = {0u};
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_STACK, &outer) == LNV_OK);
            LNV_CHECK_OK(lnv_node_append(f.ui, outer, in));
            in = outer;
        }
        if (k == 3u) {
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &tall) == LNV_OK);
            LNV_CHECK_OK(lnv_node_set_length(f.ui, tall, LNV_PROP_HEIGHT, lnv_length_dp(60.0f)));
            LNV_CHECK_OK(lnv_node_append(f.ui, in, tall));
        } else {
            LNV_CHECK_OK(lnv_node_set_length(f.ui, in, LNV_PROP_HEIGHT, lnv_length_dp(60.0f)));
        }
        if (k == 5u) LNV_CHECK_OK(lnv_node_set_length(f.ui, f.box, LNV_PROP_MAX_HEIGHT, lnv_length_dp(40.0f)));
        LNV_CHECK_OK(lnv_node_append(f.ui, row, in));
        LNV_CHECK_OK(lnv_node_append(f.ui, row, beside));
        step_frame(f.ui, 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
        {
            const LnvRect child = lnv_node_window_bounds(f.ui, f.child), at = lnv_node_window_bounds(f.ui, beside);
            y[k] = at.y;
            if (fabsf(child.y - at.y) > 0.01f) {
                lnv_test_failf(__FILE__, __LINE__, "%s: the text in the button is at %g, that beside it at %g", how[k], (double)child.y, (double)at.y);
            }
        }
        one_close(&f);
    }
    LNV_CHECK_NEAR(y[2], y[0], 0.01f);
}

/* To know where the line of a stretched child is, a Stack measures it twice. What is inside of it must not be measured again for that,
 * neither at once nor in the next layouts: a page in a Stack of the size of the window is the usual thing. */
static void test_layout_stack_measures_little(void)
{
    uint32_t boxed;
    uint32_t first[2], later[2];
    for (boxed = 0u; boxed < 2u; ++boxed) {       /* 0: the page in a Panel; 1: in two Stacks */
        OneFix f;
        LnvNode page, row, leaf = {0u}, second = {0u};
        uint32_t i, k;
        one_open(&f, boxed != 0u ? LNV_WIDGET_STACK : LNV_WIDGET_PANEL, false);
        one_size(&f, false, 400.0f, 300.0f);
        lnv_node_destroy(f.ui, f.child);
        LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &page) == LNV_OK);
        if (boxed != 0u) {
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_STACK, &second) == LNV_OK);
            LNV_CHECK_OK(lnv_node_append(f.ui, f.box, second));
        }
        LNV_CHECK_OK(lnv_node_append(f.ui, boxed != 0u ? second : f.box, page));
        for (i = 0u; i < 10u; ++i) {
            LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_ROW, &row) == LNV_OK);
            LNV_CHECK_OK(lnv_node_append(f.ui, page, row));
            for (k = 0u; k < 10u; ++k) {
                LNV_REQUIRE(lnv_node_create(f.ui, f.leaf, &leaf) == LNV_OK);
                lnv_node_set_user(f.ui, leaf, (void *)(uintptr_t)&g_one_leaf);
                LNV_CHECK_OK(lnv_node_append(f.ui, row, leaf));
            }
        }
        g_leaf_measures = 0u;
        step_frame(f.ui, 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
        first[boxed] = g_leaf_measures;
        g_leaf_measures = 0u;
        for (i = 0u; i < 10u; ++i) {
            LNV_CHECK_OK(lnv_node_set_length(f.ui, leaf, LNV_PROP_MIN_WIDTH, lnv_length_dp((float)(21u + i))));
            step_frame(f.ui, (int64_t)(17u + i) * 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
        }
        later[boxed] = g_leaf_measures;
        one_close(&f);
    }
    if (first[1] > first[0] || later[1] > later[0]) {
        lnv_test_failf(__FILE__, __LINE__, "leaves measured: first %u in a Panel, %u in Stacks; then %u and %u for ten changes of one",
                       (unsigned)first[0], (unsigned)first[1], (unsigned)later[0], (unsigned)later[1]);
    }
}

/* KI-2102: Grid % tracks and Absolute % edges on an axis measured without an upper bound
 * must behave the same in arrange (track -> auto, edge -> 0) as in measure. */
static void test_layout_unbounded_percent_grid_and_absolute(void)
{
    LnvGridTrack tr[2];
    OneFix f;
    LnvNode outer, c0, c1;

    /* 1. Row { Grid { columns = ["40%", "auto"] } }, cells 100 and 20 wide -> x=0 w=100, x=100 w=20. */
    memset(tr, 0, sizeof(tr));
    tr[0].size = lnv_length(40.0f, LNV_UNIT_PERCENT);
    tr[0].max_size = INFINITY;
    tr[1].size = lnv_length_auto();
    tr[1].max_size = INFINITY;

    one_open(&f, LNV_WIDGET_GRID, false);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_ROW, &outer) == LNV_OK);
    LNV_CHECK_OK(lnv_node_detach(f.ui, f.box));
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), outer));
    LNV_CHECK_OK(lnv_node_append(f.ui, outer, f.box));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_VISIBILITY, 2u));
    pct_tracks(&f, LNV_PROP_COLUMNS, tr, 2u);
    c0 = pct_add(&f, 100.0f, LNV_UNIT_DP, 20.0f, LNV_UNIT_DP);
    c1 = pct_add(&f, 20.0f, LNV_UNIT_DP, 20.0f, LNV_UNIT_DP);
    LNV_CHECK_OK(lnv_node_set_int(f.ui, c0, LNV_PROP_GRID_COLUMN, 0));
    LNV_CHECK_OK(lnv_node_set_int(f.ui, c1, LNV_PROP_GRID_COLUMN, 1));
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    LNV_CHECK_NEAR(lnv_node_bounds(f.ui, f.box).w, 120.0f, 0.01f);
    PCT_AT(&f, c0, 0.0f, 0.0f, 100.0f, 20.0f);
    PCT_AT(&f, c1, 100.0f, 0.0f, 20.0f, 20.0f);

    /* Explicit width bounds inner measure -> 40% of 200 = 80. */
    LNV_CHECK_OK(lnv_node_set_length(f.ui, f.box, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    PCT_AT(&f, c1, 80.0f, 0.0f, 20.0f, 20.0f);
    one_close(&f);

    /* 2. Column { Grid { rows = ["40%", "auto"] } }, cells 100 and 20 tall -> y=0 h=100, y=100 h=20. */
    one_open(&f, LNV_WIDGET_GRID, false);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &outer) == LNV_OK);
    LNV_CHECK_OK(lnv_node_detach(f.ui, f.box));
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), outer));
    LNV_CHECK_OK(lnv_node_append(f.ui, outer, f.box));
    LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_VISIBILITY, 2u));
    pct_tracks(&f, LNV_PROP_ROWS, tr, 2u);
    c0 = pct_add(&f, 40.0f, LNV_UNIT_DP, 100.0f, LNV_UNIT_DP);
    c1 = pct_add(&f, 40.0f, LNV_UNIT_DP, 20.0f, LNV_UNIT_DP);
    LNV_CHECK_OK(lnv_node_set_int(f.ui, c0, LNV_PROP_GRID_ROW, 0));
    LNV_CHECK_OK(lnv_node_set_int(f.ui, c1, LNV_PROP_GRID_ROW, 1));
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    LNV_CHECK_NEAR(lnv_node_bounds(f.ui, f.box).h, 120.0f, 0.01f);
    PCT_AT(&f, c0, 0.0f, 0.0f, 40.0f, 100.0f);
    PCT_AT(&f, c1, 0.0f, 100.0f, 40.0f, 20.0f);
    one_close(&f);

    /* 3. Row { Absolute { text { left = 0; right = "40%" } } } -> full 200x10 text, not 120 truncated. */
    one_open(&f, LNV_WIDGET_ABSOLUTE, true);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_ROW, &outer) == LNV_OK);
    LNV_CHECK_OK(lnv_node_detach(f.ui, f.box));
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), outer));
    LNV_CHECK_OK(lnv_node_append(f.ui, outer, f.box));
    abs_edge(&f, LNV_PROP_ABSOLUTE_LEFT, 0.0f, LNV_UNIT_DP);
    abs_edge(&f, LNV_PROP_ABSOLUTE_RIGHT, 40.0f, LNV_UNIT_PERCENT);
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    LNV_CHECK_NEAR(lnv_node_bounds(f.ui, f.box).w, 200.0f, 0.01f);
    PCT_AT(&f, f.child, 0.0f, 0.0f, 200.0f, 10.0f);

    /* Explicit width on Absolute bounds inner measure -> right=40% of 200 = 80, text wraps in 120. */
    LNV_CHECK_OK(lnv_node_set_length(f.ui, f.box, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    PCT_AT(&f, f.child, 0.0f, 0.0f, 120.0f, 20.0f);
    one_close(&f);

    /* 4. Column { Absolute { square { top = 0; bottom = "40%" } } } -> unbounded height, bottom ignored. */
    one_open(&f, LNV_WIDGET_ABSOLUTE, false);
    LNV_REQUIRE(lnv_node_create(f.ui, LNV_WIDGET_COLUMN, &outer) == LNV_OK);
    LNV_CHECK_OK(lnv_node_detach(f.ui, f.box));
    LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), outer));
    LNV_CHECK_OK(lnv_node_append(f.ui, outer, f.box));
    LNV_CHECK_OK(lnv_node_detach(f.ui, f.child));
    lnv_node_destroy(f.ui, f.child);
    LNV_REQUIRE(lnv_node_create(f.ui, f.square, &f.child) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(f.ui, f.box, f.child));
    abs_edge(&f, LNV_PROP_ABSOLUTE_TOP, 0.0f, LNV_UNIT_DP);
    abs_edge(&f, LNV_PROP_ABSOLUTE_BOTTOM, 40.0f, LNV_UNIT_PERCENT);
    step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 400.0f, 300.0f, 1.0f);
    PCT_AT(&f, f.child, 0.0f, 0.0f, 60.0f, 60.0f);
    one_close(&f);
}

/* KI-2103: A definite width/height (clamped by min/max) larger than the parent must still measure
 * children with that definite size (RFC-0011 §5.1); likewise a Grid auto track whose min_size
 * exceeds the Grid's own size must not cap cell measurement down to the smaller Grid size. */
static void test_layout_definite_size_exceeds_parent(void)
{
    static const LnvWidgetClassId boxes[] = {
        LNV_WIDGET_STACK, LNV_WIDGET_ROW, LNV_WIDGET_COLUMN, LNV_WIDGET_GRID, LNV_WIDGET_PANEL, LNV_WIDGET_ABSOLUTE,
    };
    uint32_t i;

    /* 1. All containers with width=220 in a 60-wide window: 200x10 text stays 1 line (h=10), not wrapped at 60 (h=40). */
    for (i = 0u; i < LNV_ARRAY_COUNT(boxes); ++i) {
        OneFix f;
        LnvRect r;
        one_open(&f, boxes[i], true);
        if (boxes[i] == LNV_WIDGET_ROW) {
            /* Wrap enables finite main-axis child constraints in Row so width/maxWidth govern wrapping. */
            LNV_CHECK_OK(lnv_node_set_bool(f.ui, f.box, LNV_PROP_WRAP, true));
        }
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.box, LNV_PROP_WIDTH, lnv_length_dp(220.0f)));
        step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 60.0f, 300.0f, 1.0f);
        r = lnv_node_bounds(f.ui, f.child);
        if (fabsf(r.h - 10.0f) > 0.01f) {
            lnv_test_failf(__FILE__, __LINE__, "box %u (width=220 in 60w): child=%g x %g; expected h=10",
                           (unsigned)i, (double)r.w, (double)r.h);
        }
        /* Clamp by maxWidth=100: 200x10 text wraps into 2 lines (h=20), not 4 lines (h=40). */
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.box, LNV_PROP_MAX_WIDTH, lnv_length_dp(100.0f)));
        step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 60.0f, 300.0f, 1.0f);
        r = lnv_node_bounds(f.ui, f.child);
        if (fabsf(r.h - 20.0f) > 0.01f) {
            lnv_test_failf(__FILE__, __LINE__, "box %u (width=220 maxWidth=100 in 60w): child=%g x %g; expected h=20",
                           (unsigned)i, (double)r.w, (double)r.h);
        }
        one_close(&f);
    }

    /* 2. Vertical axis: Stack with height=100 in a 30-high window, containing square (up to 60x60) -> 60x60, not 30x30. */
    {
        OneFix f;
        LnvRect r;
        one_open(&f, LNV_WIDGET_STACK, false);
        LNV_CHECK_OK(lnv_node_detach(f.ui, f.child));
        lnv_node_destroy(f.ui, f.child);
        LNV_REQUIRE(lnv_node_create(f.ui, f.square, &f.child) == LNV_OK);
        LNV_CHECK_OK(lnv_node_append(f.ui, f.box, f.child));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, f.child, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.box, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
        step_frame(f.ui, f.now += 16LL * LNV_NS_PER_MS, 200.0f, 30.0f, 1.0f);
        r = lnv_node_bounds(f.ui, f.child);
        LNV_CHECK_NEAR(r.w, 60.0f, 0.01f);
        LNV_CHECK_NEAR(r.h, 60.0f, 0.01f);
        one_close(&f);
    }

    /* 3. Grid: 77-high Grid with auto row min=90 and 20-wide col; 200x10 text needs 100h at 20w -> gets 90h, not 77h. */
    {
        OneFix f;
        LnvGridTrack col, row;
        LnvNode a;
        LnvRect r;
        grid_open(&f, 20.0f, 77.0f, TR_60, 0, TR_AUTO, 0);
        col = track_of(TR_60, INFINITY);
        col.size = lnv_length_dp(20.0f);
        row = track_of(TR_AUTO, INFINITY);
        row.min_size = 90.0f;
        pct_tracks(&f, LNV_PROP_COLUMNS, &col, 1u);
        pct_tracks(&f, LNV_PROP_ROWS, &row, 1u);
        a = grid_add(&f, f.text, 0, 1, 0, 1);
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, a, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
        grid_step(&f);
        r = lnv_node_bounds(f.ui, a);
        LNV_CHECK_NEAR(r.w, 20.0f, 0.01f);
        LNV_CHECK_NEAR(r.h, 90.0f, 0.01f);
        one_close(&f);
    }

    /* 4. Grid horizontal: 60-wide Grid with auto col min=200 and auto row; 200x10 text stays 1 line (h=10), not wrapped at 60. */
    {
        OneFix f;
        LnvGridTrack col, row;
        LnvNode a;
        LnvRect r;
        grid_open(&f, 60.0f, 200.0f, TR_AUTO, 0, TR_AUTO, 0);
        col = track_of(TR_AUTO, INFINITY);
        col.min_size = 200.0f;
        row = track_of(TR_AUTO, INFINITY);
        pct_tracks(&f, LNV_PROP_COLUMNS, &col, 1u);
        pct_tracks(&f, LNV_PROP_ROWS, &row, 1u);
        a = grid_add(&f, f.text, 0, 1, 0, 1);
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, a, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
        LNV_CHECK_OK(lnv_node_set_enum(f.ui, a, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
        grid_step(&f);
        r = lnv_node_bounds(f.ui, a);
        LNV_CHECK_NEAR(r.w, 200.0f, 0.01f);
        LNV_CHECK_NEAR(r.h, 10.0f, 0.01f);
        one_close(&f);
    }
}

/* ==== A tree that is changed step by step, against a new one ================================= */

/* What the layout keeps from the last time must not show: after every change each node is where it would be in a tree that is built
 * like that from the beginning. */
#define RL_NODES 18
#define RL_FIRST 1000u /* from here on 300 of them find each of the faults that were tried */
#define RL_RUNS 300u
#define RL_STEPS 12

enum { RL_LENGTH_FILL, RL_LENGTH, RL_THICKNESS, RL_CHOICE, RL_BOOL, RL_FLOAT, RL_INT, RL_TRACKS };

static const struct RlProp {
    LnvPropId id;
    uint32_t kind, first, count;
} g_rl_props[] = {
    {LNV_PROP_WIDTH, RL_LENGTH_FILL, 0u, 0u},         {LNV_PROP_HEIGHT, RL_LENGTH_FILL, 0u, 0u},
    {LNV_PROP_MIN_WIDTH, RL_LENGTH, 0u, 0u},          {LNV_PROP_MIN_HEIGHT, RL_LENGTH, 0u, 0u},
    {LNV_PROP_MAX_WIDTH, RL_LENGTH, 0u, 0u},          {LNV_PROP_MAX_HEIGHT, RL_LENGTH, 0u, 0u},
    {LNV_PROP_ABSOLUTE_LEFT, RL_LENGTH, 0u, 0u},      {LNV_PROP_ABSOLUTE_TOP, RL_LENGTH, 0u, 0u},
    {LNV_PROP_ABSOLUTE_RIGHT, RL_LENGTH, 0u, 0u},     {LNV_PROP_ABSOLUTE_BOTTOM, RL_LENGTH, 0u, 0u},
    {LNV_PROP_MARGIN, RL_THICKNESS, 0u, 6u},          {LNV_PROP_PADDING, RL_THICKNESS, 0u, 6u},
    {LNV_PROP_BORDER_THICKNESS, RL_THICKNESS, 0u, 3u}, {LNV_PROP_H_ALIGN, RL_CHOICE, 0u, 4u},
    {LNV_PROP_V_ALIGN, RL_CHOICE, 0u, 4u},            {LNV_PROP_VISIBILITY, RL_CHOICE, 0u, 3u},
    {LNV_PROP_DIRECTION, RL_CHOICE, 1u, 2u},          {LNV_PROP_CROSS_ALIGN, RL_CHOICE, 0u, 5u},
    {LNV_PROP_MAIN_ALIGN, RL_CHOICE, 0u, 6u},         {LNV_PROP_MIRROR, RL_BOOL, 0u, 2u},
    {LNV_PROP_WRAP, RL_BOOL, 0u, 2u},                 {LNV_PROP_GAP, RL_FLOAT, 0u, 10u},
    {LNV_PROP_COLUMN_GAP, RL_FLOAT, 0u, 10u},         {LNV_PROP_ROW_GAP, RL_FLOAT, 0u, 10u},
    {LNV_PROP_FONT_SIZE, RL_FLOAT, 8u, 20u},          {LNV_PROP_GRID_ROW, RL_INT, 0u, 3u},
    {LNV_PROP_GRID_COLUMN, RL_INT, 0u, 3u},           {LNV_PROP_GRID_ROW_SPAN, RL_INT, 1u, 2u},
    {LNV_PROP_GRID_COLUMN_SPAN, RL_INT, 1u, 2u},      {LNV_PROP_Z_INDEX, RL_INT, 0u, 3u},
    {LNV_PROP_COLUMNS, RL_TRACKS, 0u, 0u},            {LNV_PROP_ROWS, RL_TRACKS, 1u, 0u},
};
#define RL_PROPS LNV_ARRAY_COUNT(g_rl_props)

typedef struct RlNode {
    LnvWidgetClassId cls; /* 0: a leaf that wraps like a text */
    int parent;
    uint32_t order; /* among all, by when it was put where it is */
    uintptr_t length;
    bool has[RL_PROPS];
    LnvValue value[RL_PROPS];
    LnvGridTrack tracks[2][3];
} RlNode;

typedef struct RlTree {
    RlNode node[RL_NODES];
    uint32_t orders;
    uint32_t rng;
} RlTree;

typedef struct RlUi {
    LnvContext *ctx;
    LnvUi *ui;
    LnvNode node[RL_NODES];
} RlUi;

static uint32_t rl_below(RlTree *t, uint32_t n) { return rtl_rng_(&t->rng) % n; }

static LnvMeasureResult rl_measure(const LnvWidgetSelf *self, LnvConstraints c)
{
    const float length = (float)(uintptr_t)lnv_node_user(self->ui, self->node);
    LnvMeasureResult m;
    m.size = lnv_vec2(length, 10.0f);
    if (length > c.max_width) m.size = lnv_vec2(c.max_width, 10.0f * (c.max_width > 1.0f ? ceilf(length / c.max_width) : length));
    m.size.x = fmaxf(m.size.x, c.min_width);
    m.size.y = fminf(fmaxf(m.size.y, c.min_height), c.max_height);
    m.baseline = 8.0f;
    return m;
}

static void rl_choose(RlTree *t, int i, size_t p)
{
    const struct RlProp *k = &g_rl_props[p];
    RlNode *n = &t->node[i];
    LnvValue v;
    uint32_t j, pick;
    memset(&v, 0, sizeof(v));
    switch (k->kind) {
    case RL_LENGTH_FILL:
    case RL_LENGTH:
        pick = rl_below(t, k->kind == RL_LENGTH ? 7u : 8u);
        v = pick < 4u ? v_len_dp((float)(5u + rl_below(t, 20u) * 9u))
                      : pick < 7u ? v_len((float)(10u + rl_below(t, 12u) * 10u), LNV_UNIT_PERCENT) : v_len(1.0f, LNV_UNIT_FILL);
        break;
    case RL_THICKNESS:
        v = v_thick((float)rl_below(t, k->count), (float)rl_below(t, k->count), (float)rl_below(t, k->count), (float)rl_below(t, k->count));
        break;
    case RL_CHOICE: v = v_e(k->first + rl_below(t, k->count)); break;
    case RL_BOOL: v = v_b(rl_below(t, 2u) != 0u); break;
    case RL_FLOAT: v = v_f((float)(k->first + rl_below(t, k->count))); break;
    case RL_INT: v = v_i((int32_t)(k->first + rl_below(t, k->count))); break;
    default:
        v.type = LNV_VALUE_TRACKS;
        v.u.tracks.items = n->tracks[k->first];
        v.u.tracks.count = 1u + rl_below(t, 3u);
        for (j = 0u; j < v.u.tracks.count; ++j) {
            LnvGridTrack *tr = &n->tracks[k->first][j];
            memset(tr, 0, sizeof(*tr));
            tr->max_size = INFINITY;
            pick = rl_below(t, 5u);
            tr->size = pick == 0u   ? lnv_length_dp((float)(10u + rl_below(t, 9u) * 10u))
                       : pick == 1u ? lnv_length((float)(1u + rl_below(t, 2u)), LNV_UNIT_FILL)
                       : pick == 2u ? lnv_length((float)(10u + rl_below(t, 8u) * 10u), LNV_UNIT_PERCENT)
                                    : lnv_length_auto();
            if (rl_below(t, 4u) == 0u) tr->min_size = (float)(rl_below(t, 12u) * 10u);
        }
        break;
    }
    n->value[p] = v;
    n->has[p] = true;
}

/* Many do not apply to the class: then nobody has them. */
static void rl_set(const RlUi *u, RlTree *t, int i, size_t p)
{
    if (lnv_node_set(u->ui, u->node[i], g_rl_props[p].id, &t->node[i].value[p]) != LNV_OK) t->node[i].has[p] = false;
}

/* Half of all changes are of a size or a place: these have the most to do with what other nodes get. */
static size_t rl_pick(RlTree *t) { return rl_below(t, rl_below(t, 2u) != 0u ? 6u : (uint32_t)RL_PROPS); }

static bool rl_takes_child(const RlTree *t, int parent)
{
    const LnvWidgetClassId cls = t->node[parent].cls;
    int i;
    if (cls != LNV_WIDGET_PANEL && cls != LNV_WIDGET_SCROLL_VIEW) return cls != 0u;
    for (i = 1; i < RL_NODES; ++i) {
        if (t->node[i].parent == parent) return false;
    }
    return true;
}

static bool rl_is_in(const RlTree *t, int node, int box)
{
    while (node >= 0 && node != box) node = t->node[node].parent;
    return node == box;
}

static void rl_open(RlUi *u, RlTree *t)
{
    LnvWidgetCallbacks cb;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId leaf;
    uint32_t order;
    size_t p;
    int i;
    memset(u, 0, sizeof(*u));
    memset(&cb, 0, sizeof(cb));
    cb.size = (uint32_t)sizeof(cb);
    cb.measure = rl_measure;
    d.name = "RandomLeaf";
    d.content = LNV_CONTENT_NONE;
    d.callbacks = &cb;
    LNV_REQUIRE(lnv_context_create(NULL, &u->ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(u->ctx, NULL, &u->ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(u->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget(u->ui, &d, &leaf) == LNV_OK);
    u->node[0] = lnv_ui_root(u->ui);
    for (i = 1; i < RL_NODES; ++i) {
        LNV_REQUIRE(lnv_node_create(u->ui, t->node[i].cls != 0u ? t->node[i].cls : leaf, &u->node[i]) == LNV_OK);
        lnv_node_set_user(u->ui, u->node[i], (void *)t->node[i].length);
        for (p = 0u; p < RL_PROPS; ++p) {
            if (t->node[i].has[p]) rl_set(u, t, i, p);
        }
    }
    for (order = 1u; order <= t->orders; ++order) {
        for (i = 1; i < RL_NODES; ++i) {
            if (t->node[i].order == order) LNV_CHECK_OK(lnv_node_append(u->ui, u->node[t->node[i].parent], u->node[i]));
        }
    }
}

static void rl_close(RlUi *u)
{
    lnv_ui_destroy(u->ui);
    lnv_context_destroy(u->ctx);
}

static bool rl_same(const RlUi *kept, const RlUi *fresh, const RlTree *t, uint32_t run, int step)
{
    int i, up;
    for (i = 0; i < RL_NODES; ++i) {
        const LnvRect a = lnv_node_bounds(kept->ui, kept->node[i]), b = lnv_node_bounds(fresh->ui, fresh->node[i]);
        LnvValue v;
        bool gone = false;
        for (up = i; up > 0 && !gone; up = t->node[up].parent) {
            gone = lnv_node_get(fresh->ui, fresh->node[up], LNV_PROP_VISIBILITY, &v) == LNV_OK && v.u.bits == 2u;
        }
        if (gone || (fabsf(a.x - b.x) < 1e-3f && fabsf(a.y - b.y) < 1e-3f && fabsf(a.w - b.w) < 1e-3f && fabsf(a.h - b.h) < 1e-3f)) continue;
        lnv_test_failf(__FILE__, __LINE__, "run %u, step %d, node %d (class %u in %u): %g,%g %g x %g; in a new tree %g,%g %g x %g",
                       (unsigned)run, step, i, (unsigned)t->node[i].cls, (unsigned)(i > 0 ? t->node[t->node[i].parent].cls : 0u),
                       (double)a.x, (double)a.y, (double)a.w, (double)a.h, (double)b.x, (double)b.y, (double)b.w, (double)b.h);
        return false;
    }
    return true;
}

static void test_layout_random_changes(void)
{
    static const LnvWidgetClassId classes[] = {LNV_WIDGET_STACK, LNV_WIDGET_ROW, LNV_WIDGET_COLUMN, LNV_WIDGET_GRID,
                                               LNV_WIDGET_ABSOLUTE, LNV_WIDGET_PANEL, LNV_WIDGET_SCROLL_VIEW};
    RlTree *t = (RlTree *)calloc(1u, sizeof(*t));
    uint32_t run;
    LNV_REQUIRE(t != NULL);
    for (run = RL_FIRST; run < RL_FIRST + RL_RUNS; ++run) {
        RlUi kept, fresh;
        float w = 400.0f, h = 300.0f;
        bool same = true;
        int i, k, step;
        memset(t, 0, sizeof(*t));
        t->rng = run * 2654435761u | 1u;
        t->node[0].cls = LNV_WIDGET_STACK;
        t->node[0].parent = -1;
        for (i = 1; i < RL_NODES; ++i) {
            RlNode *n = &t->node[i];
            n->cls = i > 1 && rl_below(t, 5u) < 2u ? 0u : classes[rl_below(t, (uint32_t)LNV_ARRAY_COUNT(classes))];
            n->length = 10u + rl_below(t, 30u) * 10u;
            for (k = 0; k < 40; ++k) {
                const int parent = (int)rl_below(t, (uint32_t)i);
                if (!rl_takes_child(t, parent) || (parent == 0 && rl_below(t, 3u) != 0u)) continue;
                n->parent = parent;
                break;
            }
            n->order = ++t->orders;
            for (k = 0; k < 4; ++k) rl_choose(t, i, rl_pick(t));
        }
        rl_open(&kept, t);
        for (step = 0; step < RL_STEPS && same; ++step) {
            step_frame(kept.ui, 16LL * LNV_NS_PER_MS * (step + 1), w, h, 1.0f);
            rl_open(&fresh, t);
            step_frame(fresh.ui, 16LL * LNV_NS_PER_MS, w, h, 1.0f);
            same = rl_same(&kept, &fresh, t, run, step);
            rl_close(&fresh);
            for (k = (int)rl_below(t, 3u); k >= 0; --k) {
                const uint32_t what = rl_below(t, 10u);
                const size_t p = rl_pick(t);
                i = 1 + (int)rl_below(t, RL_NODES - 1u);
                if (what < 7u) {
                    rl_choose(t, i, p);
                    rl_set(&kept, t, i, p);
                } else if (what == 7u) {
                    if (t->node[i].has[p]) LNV_CHECK_OK(lnv_node_clear(kept.ui, kept.node[i], g_rl_props[p].id));
                    t->node[i].has[p] = false;
                } else if (what == 8u) {
                    const int to = (int)rl_below(t, RL_NODES);
                    if (!rl_takes_child(t, to) || rl_is_in(t, to, i)) continue;
                    LNV_CHECK_OK(lnv_node_append(kept.ui, kept.node[to], kept.node[i]));
                    t->node[i].parent = to;
                    t->node[i].order = ++t->orders;
                } else {
                    w = (float)(60u + rl_below(t, 40u) * 10u);
                    h = (float)(40u + rl_below(t, 30u) * 10u);
                }
            }
        }
        rl_close(&kept);
    }
    free(t);
}

/* KI-2178: borderThickness snaps to whole physical pixels at every display scale (1.0..2.0), matching Render2D
 * LNV_STROKE_INSIDE so a child filling a bordered container never paints over the right/bottom border at 1.5x. */
static void test_layout_border_snaps_to_pixels(void)
{
    static const float scales[] = {1.0f, 1.25f, 1.5f, 1.75f, 2.0f};
    LnvContextDesc cdesc = lnv_context_desc_default();
    LnvUiDesc udesc = lnv_ui_desc_default();
    LnvContext *ctx = NULL;
    LnvUi *ui = NULL;
    LnvNode root = {0u}, outer = {0u}, inner = {0u};
    LnvValue v_brd = v_thick(1.0f, 1.0f, 1.0f, 1.0f);
    LnvValue v_pad = v_thick(0.0f, 0.0f, 0.0f, 0.0f);
    size_t si;
    int64_t now = 1000000LL;

    LNV_REQUIRE(lnv_context_create(&cdesc, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &udesc, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_BASIC) == LNV_OK);
    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &outer) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_PANEL, &inner) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, outer, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, outer, LNV_PROP_HEIGHT, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set(ui, outer, LNV_PROP_BORDER_THICKNESS, &v_brd));
    LNV_CHECK_OK(lnv_node_set(ui, outer, LNV_PROP_PADDING, &v_pad));
    LNV_CHECK_OK(lnv_node_set_length(ui, inner, LNV_PROP_WIDTH, lnv_length_fill(1.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, inner, LNV_PROP_HEIGHT, lnv_length_fill(1.0f)));
    LNV_CHECK_OK(lnv_node_append(ui, outer, inner));
    LNV_CHECK_OK(lnv_node_append(ui, root, outer));

    /* Walk 1.0 -> 1.25 -> 1.5 -> 1.75 -> 2.0 -> 1.5 -> 1.0 to verify both initial and dynamic scale updates. */
    for (si = 0u; si < LNV_ARRAY_COUNT(scales) + 2u; ++si) {
        const float sc = si < LNV_ARRAY_COUNT(scales) ? scales[si] : (si == LNV_ARRAY_COUNT(scales) ? 1.5f : 1.0f);
        const float exp_px = fmaxf(1.0f, floorf(1.0f * sc + 0.5f));
        LnvRect ob, ib;
        float left_px, right_px, top_px, bottom_px;

        step_frame(ui, now += 16LL * LNV_NS_PER_MS, 200.0f, 100.0f, sc);
        ob = lnv_node_bounds(ui, outer);
        ib = lnv_node_bounds(ui, inner);
        left_px = ib.x * sc;
        top_px = ib.y * sc;
        right_px = (ob.w - (ib.x + ib.w)) * sc;
        bottom_px = (ob.h - (ib.y + ib.h)) * sc;
        LNV_CHECK_NEAR(left_px, exp_px, 1e-3f);
        LNV_CHECK_NEAR(top_px, exp_px, 1e-3f);
        LNV_CHECK_NEAR(right_px, exp_px, 1e-3f);
        LNV_CHECK_NEAR(bottom_px, exp_px, 1e-3f);
    }

    /* Non-uniform border (zero on top) plus padding at 1.5x: zero sides stay zero, positive sides snap. */
    {
        LnvValue v_nu = v_thick(1.0f, 0.0f, 1.0f, 2.0f);
        LnvValue v_p = v_thick(2.0f, 2.0f, 2.0f, 2.0f);
        LnvRect ob, ib;
        LNV_CHECK_OK(lnv_node_set(ui, outer, LNV_PROP_BORDER_THICKNESS, &v_nu));
        LNV_CHECK_OK(lnv_node_set(ui, outer, LNV_PROP_PADDING, &v_p));
        step_frame(ui, now += 16LL * LNV_NS_PER_MS, 200.0f, 100.0f, 1.5f);
        ob = lnv_node_bounds(ui, outer);
        ib = lnv_node_bounds(ui, inner);
        /* left: 2*1.5 + snap(1*1.5)=2 -> 5 px; top: 2*1.5 + 0 -> 3 px; right: 5 px; bottom: 3 + snap(2*1.5)=3 -> 6 px. */
        LNV_CHECK_NEAR(ib.x * 1.5f, 5.0f, 1e-3f);
        LNV_CHECK_NEAR(ib.y * 1.5f, 3.0f, 1e-3f);
        LNV_CHECK_NEAR((ob.w - (ib.x + ib.w)) * 1.5f, 5.0f, 1e-3f);
        LNV_CHECK_NEAR((ob.h - (ib.y + ib.h)) * 1.5f, 6.0f, 1e-3f);
    }

    lnv_ui_destroy(ui);
    lnv_context_destroy(ctx);
}

LNV_TEST_SUITE(ui_layout) = {
    {"ui.layout.units_box_visibility_snap", test_units_box_visibility_snap},
    {"ui.layout.row_and_column", test_row_and_column},
    {"ui.layout.grid_stack_absolute_dock", test_grid_stack_absolute_dock},
    {"ui.layout.scroll_view", test_scroll_view},
    {"ui.layout.custom_widget_cache_immutability_and_zero_alloc",
     test_custom_widget_cache_immutability_and_zero_alloc},
    {"ui.layout.scroll_1000_zero_alloc_deep_256_and_oom", test_scroll_1000_zero_alloc_deep_256_and_oom},
    {"ui.layout.attached_props_reparent", test_attached_props_reparent},
    {"ui.layout.scroll_into_view_model_destroys_view", test_scroll_into_view_model_destroys_view},
    {"ui.layout.one_child_alignment", test_one_child_alignment},
    {"ui.layout.one_child_sizes", test_one_child_sizes},
    {"ui.layout.one_child_baseline", test_one_child_baseline},
    {"ui.layout.percent_in_containers", test_percent_in_containers},
    {"ui.layout.percent_without_limit", test_percent_without_limit},
    {"ui.layout.percent_of_what", test_percent_of_what},
    {"ui.layout.percent_in_grid", test_percent_in_grid},
    {"ui.layout.percent_after_change", test_percent_after_change},
    {"ui.layout.grid_text_height", test_grid_text_height},
    {"ui.layout.grid_span_over_fill", test_grid_span_over_fill},
    {"ui.layout.grid_fill_without_limit", test_grid_fill_without_limit},
    {"ui.layout.grid_fill_limits", test_grid_fill_limits},
    {"ui.layout.grid_span_limits", test_grid_span_limits},
    {"ui.layout.half_pixel", test_half_pixel},
    {"ui.layout.grid_room", test_grid_room},
    {"ui.layout.grid_track_sizes", test_grid_track_sizes},
    {"ui.layout.grid_own_size", test_grid_own_size},
    {"ui.layout.grid_measures_once", test_grid_measures_once},
    {"ui.layout.percent_same_slot", test_percent_same_slot},
    {"ui.layout.absolute_between", test_absolute_between},
    {"ui.layout.absolute_own_size", test_absolute_own_size},
    {"ui.layout.percent_in_popup", test_percent_in_popup},
    {"ui.layout.percent_in_rows", test_percent_in_rows},
    {"ui.layout.percent_in_scroll", test_percent_in_scroll},
    {"ui.layout.percent_least_of_less", test_percent_least_of_less},
    {"ui.layout.percent_aligned", test_percent_aligned},
    {"ui.layout.percent_costs_nothing", test_percent_costs_nothing},
    {"ui.layout.percent_edges", test_percent_edges},
    {"ui.layout.one_child_percent", test_one_child_percent},
    {"ui.layout.one_child_not_measured", test_one_child_not_measured},
    {"ui.layout.rtl_stretch_max_width", test_layout_rtl_stretch_max_width},
    {"ui.layout.rtl_center_too_wide", test_layout_rtl_center_too_wide},
    {"ui.layout.rtl_island", test_layout_rtl_island},
    {"ui.layout.rtl_column_cross_align", test_layout_rtl_column_cross_align},
    {"ui.layout.stack_and_fill_max_height_baseline", test_layout_stack_and_fill_max_height_baseline},
    {"ui.layout.stack_measures_little", test_layout_stack_measures_little},
    {"ui.layout.collapsed_is_no_child", test_layout_collapsed_is_no_child},
    {"ui.layout.stack_baseline_of_a_stretched_child", test_layout_stack_baseline_of_a_stretched_child},
    {"ui.layout.unbounded_percent_grid_and_absolute", test_layout_unbounded_percent_grid_and_absolute},
    {"ui.layout.definite_size_exceeds_parent", test_layout_definite_size_exceeds_parent},
    {"ui.layout.random_changes", test_layout_random_changes},
    {"ui.layout.random_rtl_mirror", test_layout_random_rtl_mirror},
    {"ui.layout.border_snaps_to_pixels", test_layout_border_snaps_to_pixels},
};
LNV_TEST_SUITE_COUNT(ui_layout);
