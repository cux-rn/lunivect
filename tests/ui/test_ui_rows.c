/*
 * Lunivect UI tests: a ScrollArea whose content is rows of one height, and what its class is spared by that (RFC-0043 §17.1 to
 * §17.5).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/ui.h"
#include "lunivect/ui_custom.h"
#include "lunivect/ui_widgets.h"
#include "ui_internal.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define RW_FRAME 16666667LL
#define RW_NONE UINT64_MAX
#define RW_CELL (LNV_SCROLL_PART_ID + 5u)

/* ==== A widget with rows ===================================================================== */

typedef struct RwSays_ { /* what the test says and hears; the widget points to it */
    LnvScrollContent c;       /* area.w 0: all of the box, right of `left` */
    float left;               /* for numbers that do not scroll sideways */
    uint64_t caret;           /* RW_NONE: none */
    bool cell;                /* the caret is in a cell of its own */
    bool twice;               /* say it twice in an arrange, the second time without at_* */
    LnvResult row_result;     /* of semantic_row */
    LnvNode child;            /* over the third row in view */
    bool ask;                 /* scroll from `arrange` */
    bool destroy;             /* itself, in semantic_row_action */
    bool read_only;           /* say it while the UI asks an application for something, too */
    LnvResult asked;
    /* heard */
    LnvRect area;             /* as it was said, not on whole pixels */
    LnvRect view;
    LnvScrollState arranged, drawn;
    uint32_t arranges, scrolls;
    uint64_t acted_row;
    uint32_t acted;           /* the action */
    char name[64];
} RwSays_;

static RwSays_ *g_rw_says; /* of the widgets that are created now */

typedef struct RwState_ {
    RwSays_ *says;
} RwState_;

static RwSays_ *rw_says_(const LnvWidgetSelf *self)
{
    return ((RwState_ *)self->state)->says;
}

static LnvResult rw_init_(const LnvWidgetSelf *self)
{
    ((RwState_ *)self->state)->says = g_rw_says;
    return LNV_OK;
}

static void rw_arrange_(const LnvWidgetSelf *self, LnvRect box)
{
    RwSays_ *y = rw_says_(self);
    LnvScrollContent c = y->c;
    if (!(c.area.w > 0.0f)) c.area = lnv_rect(box.x + y->left, box.y, fmaxf(0.0f, box.w - y->left), box.h);
    y->area = c.area;
    y->arranges++;
    LNV_CHECK_OK(lnv_scroll_area_set_content(self->ui, self->node, &c, &y->view));
    y->c.at_x = y->c.at_y = y->c.at_row = (double)NAN; /* it is said once */
    if (y->read_only) {
        lnv_ui_begin_read_only_(self->ui);
        LNV_CHECK_EQ_INT(lnv_scroll_area_set_content(self->ui, self->node, &c, NULL), LNV_ERR_PRECONDITION);
        lnv_ui_end_read_only_(self->ui);
        LNV_CHECK_OK(lnv_scroll_area_set_content(self->ui, self->node, &c, NULL));
    }
    if (y->twice) {
        c.at_x = c.at_y = c.at_row = (double)NAN;
        LNV_CHECK_OK(lnv_scroll_area_set_content(self->ui, self->node, &c, &y->view));
    }
    if (y->ask) y->asked = lnv_scroll_area_reveal_row(self->ui, self->node, 9u, NAN, 0.0, LNV_LIST_SCROLL_START, false);
    y->arranged = lnv_scroll_state_init();
    LNV_CHECK_OK(lnv_scroll_area_state(self->ui, self->node, &y->arranged));
    if (y->child.id != 0u) lnv_widget_arrange_child(self, y->child, lnv_scroll_row_rect(&y->arranged, y->arranged.first_row + 2u));
}

static bool rw_event_(const LnvWidgetSelf *self, LnvUiEvent *e)
{
    if (e->type == LNV_UI_EVENT_SCROLL) rw_says_(self)->scrolls++;
    return false;
}

static LnvResult rw_row_(const LnvWidgetSelf *self, uint64_t row, LnvSemanticInfo *io_info)
{
    RwSays_ *y = rw_says_(self);
    (void)snprintf(y->name, sizeof(y->name), "row %llu", (unsigned long long)row);
    LNV_CHECK_EQ_INT((int)io_info->base.role, (int)LNV_ROLE_LIST_ITEM);
    LNV_CHECK_EQ_INT((int)io_info->base.actions, (int)LNV_SEM_ACTION_SCROLL_INTO_VIEW);
    io_info->base.name = y->name;
    io_info->base.actions |= LNV_SEM_ACTION_SELECT;
    if (row == y->caret) io_info->base.states |= LNV_SEM_STATE_SELECTED;
    return y->row_result;
}

static LnvResult rw_row_action_(const LnvWidgetSelf *self, uint64_t row, uint32_t action, const LnvValue *arg)
{
    RwSays_ *y = rw_says_(self);
    LNV_UNUSED(arg);
    y->acted_row = row;
    y->acted = action;
    if (y->destroy) lnv_node_destroy(self->ui, self->node);
    return action == LNV_SEM_ACTION_SELECT ? LNV_OK : LNV_ERR_UNSUPPORTED;
}

static uint64_t rw_focused_row_(const LnvWidgetSelf *self)
{
    return rw_says_(self)->caret;
}

static LnvResult rw_state_(const LnvUi *ui, LnvNode node, LnvScrollState *out)
{
    *out = lnv_scroll_state_init();
    return lnv_scroll_area_state(ui, node, out);
}

/* The cell of the caret, 10 wide at 30 of the content: a part that the class makes itself. */
static uint32_t rw_cells_(const LnvWidgetSelf *self, uint32_t *out_ids, uint32_t max)
{
    const RwSays_ *y = rw_says_(self);
    if (!y->cell) return 0u;
    if (max > 0u) out_ids[0] = RW_CELL;
    return 1u; /* it says so also while it is out of view: what it says about it is what counts */
}

static LnvRect rw_cell_rect_(const LnvWidgetSelf *self)
{
    LnvScrollState st;
    LnvRect r;
    LNV_CHECK_OK(rw_state_(self->ui, self->node, &st));
    r = lnv_scroll_row_rect(&st, rw_says_(self)->caret);
    return lnv_rect(st.view.x + (float)(30.0 - st.x), r.y, 10.0f, r.h);
}

static LnvResult rw_cell_info_(const LnvWidgetSelf *self, uint32_t id, LnvSemanticInfo *io_info)
{
    RwSays_ *y = rw_says_(self);
    LnvScrollState st;
    LnvRect box = lnv_node_window_bounds(self->ui, self->node), r;
    if (id == 0u) return LNV_OK;
    LNV_CHECK_EQ_U64(id, RW_CELL); /* never a row */
    LNV_CHECK_OK(rw_state_(self->ui, self->node, &st));
    if (!y->cell || !lnv_scroll_row_in_view(&st, y->caret)) return LNV_ERR_NOT_FOUND;
    r = rw_cell_rect_(self);
    io_info->base.role = LNV_ROLE_TABLE_CELL;
    io_info->base.name = "cell";
    io_info->base.actions = LNV_SEM_ACTION_CLICK;
    io_info->bounds_dip = lnv_rect(box.x + r.x, box.y + r.y, r.w, r.h);
    return LNV_OK;
}

static LnvResult rw_cell_action_(const LnvWidgetSelf *self, uint32_t id, uint32_t action, const LnvValue *arg)
{
    LNV_UNUSED(arg);
    if (id == 0u) return LNV_ERR_UNSUPPORTED;
    LNV_CHECK_EQ_U64(id, RW_CELL);
    rw_says_(self)->acted_row = RW_NONE;
    rw_says_(self)->acted = action;
    return LNV_OK;
}

static uint32_t rw_cell_focused_(const LnvWidgetSelf *self)
{
    return rw_says_(self)->cell ? RW_CELL : 0u;
}

static uint32_t rw_cell_at_(const LnvWidgetSelf *self, LnvVec2 at)
{
    LnvScrollState st;
    const LnvRect r = rw_cell_rect_(self);
    LNV_CHECK_OK(rw_state_(self->ui, self->node, &st));
    if (!rw_says_(self)->cell || !lnv_scroll_row_in_view(&st, rw_says_(self)->caret)) return 0u;
    return at.x >= r.x && at.x < r.x + r.w && at.y >= r.y && at.y < r.y + r.h ? RW_CELL : 0u;
}

/* ==== A UI with one of them ================================================================== */

typedef struct RwRig_ {
    LnvTrackingAllocator ta;
    LnvContext *ctx;
    LnvUi *ui;
    int64_t t;
    float scale;
    LnvWidgetClassId plain, rows, cells; /* no rows for a reader, rows, rows and a cell */
    LnvWidgetClassId kid;                /* goes on where `cells` ends, with a state of its own */
    LnvNode node;
    RwSays_ says;
    uint32_t told;                       /* LNV_SEM_EVENT_STRUCTURE_CHANGED of `node` */
    LnvSemanticId focus;                 /* the last that a reader has heard of */
    uint32_t gone[8], gone_count;        /* parts that it has heard to be gone */
} RwRig_;

static LnvWidgetClassId rw_class_(LnvUi *ui, const char *name, const LnvWidgetCallbacks *cb)
{
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    d.name = name;
    d.base = "ScrollArea";
    d.content = LNV_CONTENT_MULTIPLE;
    d.semantic_role = LNV_ROLE_LIST;
    d.focusable = true;
    d.callbacks = cb;
    d.state_size = sizeof(RwState_);
    LNV_CHECK_OK(lnv_ui_register_widget(ui, &d, &id));
    return id;
}

#define RW_MAGIC 0x51C0A5EDu
static LnvResult rw_kid_init_(const LnvWidgetSelf *self)
{
    LNV_CHECK_EQ_U64(*(const uint32_t *)self->state, 0u);
    *(uint32_t *)self->state = RW_MAGIC;
    return LNV_OK;
}
static void rw_kid_fini_(const LnvWidgetSelf *self) { LNV_CHECK_EQ_U64(*(const uint32_t *)self->state, RW_MAGIC); }

static bool rw_open_(RwRig_ *g)
{
    static LnvWidgetCallbacks plain, rows, cells, kid;
    LnvWidgetClassDesc kd = lnv_widget_class_desc_default();
    LnvContextDesc cd = lnv_context_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();
    memset(g, 0, sizeof(*g));
    lnv_tracking_allocator_init(&g->ta, NULL);
    cd.allocator = &g->ta.iface;
    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    g->scale = 1.0f;
    g->t = 1000000000LL;
    g->says.c = lnv_scroll_content_default();
    g->says.caret = RW_NONE;
    if (lnv_context_create(&cd, &g->ctx) != LNV_OK) return false;
    if (lnv_ui_create(g->ctx, &ud, &g->ui) != LNV_OK) return false;
    if (lnv_ui_register_builtin_widgets(g->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED) != LNV_OK) return false;
    LNV_CHECK_OK(lnv_ui_register_widget_scroll_area(g->ui));
    plain = lnv_widget_callbacks_init();
    plain.init = rw_init_;
    plain.arrange = rw_arrange_;
    plain.event = rw_event_;
    rows = plain;
    rows.semantic_row = rw_row_;
    rows.semantic_row_action = rw_row_action_;
    rows.semantic_focused_row = rw_focused_row_;
    cells = rows;
    cells.semantic_virtual_children = rw_cells_;
    cells.semantic_info = rw_cell_info_;
    cells.semantic_action = rw_cell_action_;
    cells.semantic_focused_sub_id = rw_cell_focused_;
    cells.semantic_hit_test_sub_id = rw_cell_at_;
    g->plain = rw_class_(g->ui, "RwPlain", &plain);
    g->rows = rw_class_(g->ui, "RwRows", &rows);
    g->cells = rw_class_(g->ui, "RwCells", &cells);
    kid = lnv_widget_callbacks_init();
    kid.init = rw_kid_init_;
    kid.fini = rw_kid_fini_;
    kd.name = "RwKid";
    kd.base = "RwCells";
    kd.semantic_role = LNV_ROLE_LIST;
    kd.focusable = true;
    kd.callbacks = &kid;
    kd.state_size = 64u;
    LNV_CHECK_OK(lnv_ui_register_widget(g->ui, &kd, &g->kid));
    return g->plain != 0u && g->rows != 0u && g->cells != 0u;
}

static void rw_close_(RwRig_ *g)
{
    LnvAllocStats st;
    lnv_ui_destroy(g->ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(g->ctx), 0u);
    lnv_context_destroy(g->ctx);
    lnv_tracking_allocator_stats(&g->ta, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&g->ta);
}

static void rw_frame_(RwRig_ *g)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    g->t += RW_FRAME;
    fi.time_ns = g->t;
    fi.width = 400.0f;
    fi.height = 400.0f;
    fi.content_scale = g->scale;
    LNV_CHECK_OK(lnv_ui_begin_frame(g->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(g->ui));
}

static void rw_settle_(RwRig_ *g)
{
    int i;
    for (i = 0; i < 2000; ++i) {
        int64_t deadline = INT64_MAX;
        if (!lnv_ui_needs_frame(g->ui, &deadline)) return;
        rw_frame_(g);
    }
    LNV_CHECK(false);
}

/* What the widget has to say is different now. */
static void rw_again_(RwRig_ *g)
{
    lnv_node_invalidate_layout(g->ui, g->node);
    rw_frame_(g);
}

static LnvScrollState rw_at_(const RwRig_ *g)
{
    LnvScrollState st;
    LNV_CHECK_OK(rw_state_(g->ui, g->node, &st));
    return st;
}

static void rw_size_(RwRig_ *g, float w, float h)
{
    LNV_CHECK_OK(lnv_node_set_length(g->ui, g->node, LNV_PROP_WIDTH, lnv_length_dp(w)));
    LNV_CHECK_OK(lnv_node_set_length(g->ui, g->node, LNV_PROP_HEIGHT, lnv_length_dp(h)));
}

/* Without a border, so that numbers are easy; the bars ask for no frames. */
static void rw_make_(RwRig_ *g, LnvWidgetClassId cls, float w, float h, double row_height, uint64_t rows)
{
    LnvValue v;
    g->says.c.row_height = row_height;
    g->says.c.row_count = rows;
    g->says.c.width = 100.0;
    g_rw_says = &g->says;
    LNV_CHECK_OK(lnv_node_create(g->ui, cls, &g->node));
    rw_size_(g, w, h);
    LNV_CHECK_OK(lnv_node_set_enum(g->ui, g->node, LNV_PROP_H_ALIGN, LNV_PROP_H_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_enum(g->ui, g->node, LNV_PROP_V_ALIGN, LNV_PROP_V_ALIGN_START));
    LNV_CHECK_OK(lnv_node_set_enum(g->ui, g->node, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_NEVER));
    LNV_CHECK_OK(lnv_node_set_bool(g->ui, g->node, LNV_PROP_SMOOTH_SCROLL, true));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    LNV_CHECK_OK(lnv_node_set(g->ui, g->node, LNV_PROP_BORDER_THICKNESS, &v));
    LNV_CHECK_OK(lnv_node_append(g->ui, lnv_ui_root(g->ui), g->node));
    rw_frame_(g);
}

static void rw_wheel_(RwRig_ *g, float notches)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_WHEEL;
    ev.timestamp_ns = g->t;
    ev.u.pointer.x = 50.0f;
    ev.u.pointer.y = 50.0f;
    ev.u.pointer.wheel_y = notches;
    ev.u.pointer.wheel_unit_dip = 48.0f;
    LNV_CHECK_OK(lnv_ui_push_event(g->ui, &ev));
}

static void rw_finger_(RwRig_ *g, LnvEventType type, float y)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = g->t;
    ev.u.pointer.pointer_type = LNV_POINTER_TOUCH;
    ev.u.pointer.pointer_id = 7u;
    ev.u.pointer.button = type == LNV_EVENT_POINTER_MOVE ? LNV_BUTTON_NONE : LNV_BUTTON_LEFT;
    ev.u.pointer.buttons = type == LNV_EVENT_POINTER_UP ? 0u : LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
    ev.u.pointer.x = 50.0f;
    ev.u.pointer.y = y;
    LNV_CHECK_OK(lnv_ui_push_event(g->ui, &ev));
    rw_frame_(g);
}

static bool rw_whole_(double dip, double scale)
{
    return fabs(dip * scale - floor(dip * scale + 0.5)) < 0.01;
}

/* The rows are where they have to be, from the definition: whole pixels, one below the other, and in view is what has a pixel there. */
static bool rw_sound_(const RwRig_ *g, const char *when)
{
    const LnvScrollState s = rw_at_(g);
    const double scale = (double)g->scale, h = g->says.c.row_height;
    const double px = fmax(1.0, floor(h * scale + 0.5));
    const double from = floor(g->says.c.y * scale + 0.5) / scale; /* the first row is on a whole pixel as well */
    const double top = floor((s.y - from) * scale + 0.5), high = floor((double)s.view.h * scale + 0.5); /* pixels */
    const uint64_t count = g->says.c.row_count;
    uint64_t r = s.first_row > 3u ? s.first_row - 3u : 0u, hit = 0u;
    uint32_t in_view = 0u;
    bool ok = fabs(s.row_height * scale - px) < 1e-6 && s.row_count == count;
    double all = (double)count * s.row_height;
    LnvValue in;
    LNV_CHECK_OK(lnv_node_get(g->ui, g->node, LNV_PROP_CONTENT_INSETS, &in));
    if (count > 0u) all += (double)in.u.thickness.top + (double)in.u.thickness.bottom;
    ok = ok && fabs(s.min_y - from) < 1e-9;
    all -= (double)s.view.h;
    if (all <= (double)g->says.area.h - (double)s.view.h + 1e-4) all = 0.0; /* there was room for all of it before the area went to pixels */
    ok = ok && fabs((s.max_y - s.min_y) - all) <= 0.01 + 1e-15 * (double)count * px;
    for (; ok && r < count && r < s.first_row + s.rows_in_view + 3u; ++r) {
        const double y0 = (double)r * px - top; /* below the top of the view */
        const bool seen = high > 0.0 && y0 < high && y0 + px > 0.0;
        const LnvRect at = lnv_scroll_row_rect(&s, r);
        ok = ok && seen == lnv_scroll_row_in_view(&s, r) && fabs((double)(at.y - s.view.y) * scale - y0) < 0.05 &&
             rw_whole_((double)at.y, scale) && at.x == s.view.x && at.w == s.view.w && (double)at.h == (double)(float)s.row_height;
        if (seen && in_view++ == 0u) ok = ok && r == s.first_row && at.y == s.first_row_y;
        /* Every point of it in the view is on it. */
        if (seen) {
            const float y = at.y > s.view.y ? at.y : s.view.y;
            ok = ok && lnv_scroll_row_at(&s, y, &hit) && hit == r;
        }
    }
    ok = ok && in_view == s.rows_in_view;
    if (!ok) {
        printf("%s: scale %g, row height %g is %g, first %llu at %g, %u in view, y %.6f, view %g %g, %llu rows\n", when, scale, h, s.row_height,
               (unsigned long long)s.first_row, (double)s.first_row_y, (unsigned)s.rows_in_view, s.y, (double)s.view.y, (double)s.view.h,
               (unsigned long long)count);
        LNV_CHECK(false);
    }
    return ok;
}

/* ==== Where the rows are ===================================================================== */

static void test_rows_whole_pixels(void)
{
    static const float scales[] = {1.0f, 1.1f, 1.25f, 1.5f, 1.75f, 2.0f, 2.25f, 3.0f};
    static const double heights[] = {20.0, 18.4, 18.5, 7.77, 1.0, 0.2, 33.3333333, 250.0};
    static RwRig_ g;
    size_t i, k;
    LNV_REQUIRE(rw_open_(&g));
    rw_make_(&g, g.plain, 200.0f, 200.0f, 20.0, 1000u);
    for (i = 0u; i < LNV_ARRAY_COUNT(scales); ++i) {
        for (k = 0u; k < LNV_ARRAY_COUNT(heights); ++k) {
            g.scale = scales[i];
            g.says.c.row_height = heights[k];
            rw_again_(&g);
            LNV_CHECK(rw_sound_(&g, "whole pixels"));
            LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 123.4 * heights[k], false));
            LNV_CHECK(rw_sound_(&g, "scrolled"));
            LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, INFINITY, false));
            LNV_CHECK(rw_sound_(&g, "at the end"));
            LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 0.0, false));
        }
    }
    rw_close_(&g);
}

static void test_rows_first_row_stays(void)
{
    static RwRig_ g;
    LnvScrollState s;
    double cut;
    LNV_REQUIRE(rw_open_(&g));
    rw_make_(&g, g.plain, 200.0f, 200.0f, 18.0, 10000000u);
    /* what the blind test has seen: line 4 999 992, and another font size */
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 4999992.0 * 18.0, false));
    rw_frame_(&g);
    LNV_CHECK_EQ_U64(rw_at_(&g).first_row, 4999992u);
    g.says.scrolls = 0u;
    g.says.c.row_height = 21.0;
    rw_again_(&g);
    s = rw_at_(&g);
    LNV_CHECK_EQ_U64(s.first_row, 4999992u);
    LNV_CHECK(s.first_row_y == s.view.y);
    LNV_CHECK_EQ_U64(g.says.scrolls, 0u);
    LNV_CHECK_EQ_U64(g.says.arranged.first_row, 4999992u); /* `arrange` knows it at once */
    /* another monitor: 21 DIP are 32 pixels now */
    g.scale = 1.5f;
    rw_frame_(&g);
    s = rw_at_(&g);
    LNV_CHECK_EQ_U64(s.first_row, 4999992u);
    LNV_CHECK(fabs(s.row_height * 1.5 - 32.0) < 1e-9);
    LNV_CHECK(s.first_row_y == s.view.y);
    LNV_CHECK(rw_sound_(&g, "another scale"));
    /* the rows are as high on both monitors, but the first one is not on a whole pixel of the one: it goes to another place, and all of
     * them with it */
    g.scale = 1.0f;
    g.says.c.y = -68.5;
    g.says.c.row_height = 41.0;
    rw_again_(&g);
    LNV_CHECK_OK(lnv_scroll_area_reveal_row(g.ui, g.node, 319u, NAN, 0.0, LNV_LIST_SCROLL_START, false));
    LNV_CHECK_OK(lnv_scroll_area_reveal_row(g.ui, g.node, 919u, NAN, 0.0, LNV_LIST_SCROLL_START, true));
    rw_frame_(&g);
    g.scale = 2.0f;
    rw_frame_(&g);
    rw_settle_(&g);
    s = rw_at_(&g);
    LNV_CHECK(s.min_y == -68.5 && s.first_row == 919u && s.first_row_y == s.view.y);
    g.scale = 1.0f;
    rw_frame_(&g);
    s = rw_at_(&g);
    LNV_CHECK(s.min_y == -68.0 && s.first_row == 919u && s.first_row_y == s.view.y);
    g.says.c.y = 0.0;
    /* a part of it is cut off, and as much afterwards */
    g.scale = 1.0f;
    g.says.c.row_height = 20.0;
    rw_again_(&g);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 700.0 * 20.0 + 15.0, false));
    g.says.c.row_height = 40.0;
    rw_again_(&g);
    s = rw_at_(&g);
    LNV_CHECK_EQ_U64(s.first_row, 700u);
    cut = (double)(s.view.y - s.first_row_y);
    LNV_CHECK(cut == 30.0);
    g.says.c.row_height = 4.0;
    rw_again_(&g);
    LNV_CHECK_EQ_U64(rw_at_(&g).first_row, 700u);
    /* the same after many changes, and only the number of rows does nothing */
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 1234567.0 * 4.0, false));
    {
        int i;
        for (i = 0; i < 200; ++i) {
            g.says.c.row_height = 9.0 + (double)((i * 7) % 31) * 0.7;
            g.scale = 1.0f + 0.25f * (float)(i % 5);
            rw_again_(&g);
        }
    }
    s = rw_at_(&g);
    LNV_CHECK_EQ_U64(s.first_row, 1234567u);
    LNV_CHECK(s.first_row_y == s.view.y);
    g.says.c.row_count += 1000u;
    rw_again_(&g);
    LNV_CHECK_EQ_U64(rw_at_(&g).first_row, 1234567u);
    LNV_CHECK(rw_at_(&g).pos_y == s.pos_y);
    /* fewer rows than there have been in front of it */
    g.says.c.row_count = 50u;
    g.says.c.row_height = 30.0;
    g.scale = 1.0f;
    rw_again_(&g);
    s = rw_at_(&g);
    LNV_CHECK(s.pos_y == s.max_y && s.max_y == 50.0 * 30.0 - 200.0);
    LNV_CHECK(rw_sound_(&g, "few rows"));
    rw_close_(&g);
}

/* At both ends, with and without LNV_SCROLL_STICK_BOTTOM, and when the content does not begin at 0. */
static void test_rows_ends_stay(void)
{
    static RwRig_ g;
    LnvScrollState s;
    int stick;
    LNV_REQUIRE(rw_open_(&g));
    rw_make_(&g, g.plain, 200.0f, 200.0f, 20.0, 1000u);
    g.says.c.y = -77.0;
    g.says.c.row_height = 25.0;
    rw_again_(&g);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, -INFINITY, false));
    for (stick = 0; stick < 2; ++stick) {
        g.says.c.flags = stick != 0 ? LNV_SCROLL_STICK_BOTTOM : 0u;
        LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, -INFINITY, false));
        g.says.c.row_height = 25.0;
        rw_again_(&g);
        g.says.c.row_height = 31.0;
        rw_again_(&g);
        s = rw_at_(&g);
        LNV_CHECK(s.pos_y == s.min_y && s.min_y == -77.0 && s.first_row == 0u && s.first_row_y == s.view.y);
        LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, -77.0 + 31.0 * 500.0, false));
        LNV_CHECK_EQ_U64(rw_at_(&g).first_row, 500u);
        g.says.c.y = 1000.0; /* the coordinates begin elsewhere, and the rows are higher */
        g.says.c.row_height = 20.0;
        rw_again_(&g);
        LNV_CHECK_EQ_U64(rw_at_(&g).first_row, 500u);
        g.says.c.y = -77.0;
        g.says.c.row_height = 21.0;
        rw_again_(&g);
        LNV_CHECK_EQ_U64(rw_at_(&g).first_row, 500u);
        LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, INFINITY, false));
        s = rw_at_(&g);
        g.says.c.row_height = 40.0; /* fewer rows go into the view: the end is further down */
        rw_again_(&g);
        if (stick != 0) {
            LNV_CHECK(rw_at_(&g).pos_y == rw_at_(&g).max_y);
        } else {
            LNV_CHECK_EQ_U64(rw_at_(&g).first_row, s.first_row);
        }
    }
    rw_close_(&g);
}

/* A terminal forgets its oldest lines: the content begins further down, and what is in view stays there. */
static void test_rows_forget_the_oldest(void)
{
    static RwRig_ g;
    LnvScrollState s;
    int k;
    LNV_REQUIRE(rw_open_(&g));
    g.scale = 1.5f;
    rw_make_(&g, g.plain, 200.0f, 200.0f, 17.3, 1000u);
    LNV_CHECK_OK(lnv_scroll_area_reveal_row(g.ui, g.node, 700u, NAN, 0.0, LNV_LIST_SCROLL_START, false));
    s = rw_at_(&g);
    g.says.scrolls = 0u;
    for (k = 1; k <= 30; ++k) {
        g.says.c.y += 10.0 * rw_at_(&g).row_height;
        g.says.c.row_count -= 10u;
        rw_again_(&g);
        LNV_CHECK(rw_at_(&g).pos_y == s.pos_y && rw_at_(&g).first_row == (uint64_t)(700 - 10 * k) && rw_at_(&g).first_row_y == s.view.y);
    }
    LNV_CHECK_EQ_U64(g.says.scrolls, 0u);
    /* and then another size of the font: the same row */
    g.says.c.row_height = 25.0;
    rw_again_(&g);
    LNV_CHECK(rw_at_(&g).first_row == 400u && rw_at_(&g).first_row_y == s.view.y);
    rw_close_(&g);
}

/* Between a change of the pixels per DIP and the next arrange, where events come and a screen reader may ask, all is where it is
 * seen: the rows are still whole ones of the old pixels. */
static void test_rows_other_pixels(void)
{
    static const struct {
        float from, to;
        double row_height;
    } all[] = {{1.5f, 1.25f, 18.0}, {1.25f, 1.5f, 13.3}, {1.0f, 2.0f, 18.0}, {2.5f, 1.0f, 0.2}}; /* the last one: one pixel */
    static RwRig_ g;
    uint32_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(all); ++i) {
        LnvUiFrameInfo fi = lnv_ui_frame_info_default();
        LnvScrollState was, now;
        uint64_t row[2] = {0u, 0u};
        LNV_REQUIRE(rw_open_(&g));
        g.scale = all[i].from;
        rw_make_(&g, g.plain, 200.0f, 200.0f, all[i].row_height, 10000000u);
        LNV_CHECK_OK(lnv_scroll_area_reveal_row(g.ui, g.node, 5000000u, NAN, 0.0, LNV_LIST_SCROLL_START, false));
        was = rw_at_(&g);
        LNV_CHECK(lnv_scroll_row_at(&was, 100.0f, &row[0]));
        g.scale = all[i].to;
        fi.time_ns = g.t += RW_FRAME;
        fi.width = fi.height = 400.0f;
        fi.content_scale = g.scale;
        LNV_CHECK_OK(lnv_ui_begin_frame(g.ui, &fi)); /* the events of this frame come before its layout */
        now = rw_at_(&g);
        LNV_CHECK(lnv_scroll_row_at(&now, 100.0f, &row[1]));
        LNV_CHECK_EQ_U64(row[1], row[0]);
        LNV_CHECK_EQ_U64(now.first_row, was.first_row);
        LNV_CHECK_EQ_U64(now.rows_in_view, was.rows_in_view);
        LNV_CHECK(now.first_row_y == was.first_row_y);
        LNV_CHECK_OK(lnv_ui_update(g.ui));
        LNV_CHECK_EQ_U64(rw_at_(&g).first_row, 5000000u);
        rw_close_(&g);
    }
}

/* A log that sticks to its end gets a line in each frame; whoever goes a little way up gets there. */
static void test_rows_leave_the_end(void)
{
    static const double up[] = {0.6, 3.0, 17.0, 40.0, 2000.0};
    static RwRig_ g;
    size_t i;
    int k;
    LNV_REQUIRE(rw_open_(&g));
    g.says.c.flags = LNV_SCROLL_STICK_BOTTOM;
    rw_make_(&g, g.plain, 200.0f, 200.0f, 20.0, 1000u);
    for (i = 0u; i < LNV_ARRAY_COUNT(up); ++i) {
        double to;
        LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, INFINITY, false));
        rw_frame_(&g);
        LNV_CHECK(rw_at_(&g).pos_y == rw_at_(&g).max_y);
        to = rw_at_(&g).pos_y - up[i];
        LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, to, true));
        for (k = 0; k < 60; ++k) {
            g.says.c.row_count++;
            rw_again_(&g);
        }
        LNV_CHECK(fabs(rw_at_(&g).pos_y - to) <= 0.5);
        LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, INFINITY, true)); /* and back, to an end that goes away */
        for (k = 0; k < 60; ++k) {
            g.says.c.row_count++;
            rw_again_(&g);
        }
        LNV_CHECK(rw_at_(&g).pos_y == rw_at_(&g).max_y);
    }
    rw_close_(&g);
}

static void test_rows_far(void)
{
    static const uint64_t at[] = {0u, 1u, 4999999999u, 99999999000u, 99999999990u};
    static RwRig_ g;
    size_t i;
    int k;
    LNV_REQUIRE(rw_open_(&g));
    g.scale = 1.5f;
    rw_make_(&g, g.plain, 200.0f, 200.0f, 100.0, 100000000000u); /* 1e11 rows, 1e13 DIP */
    for (i = 0u; i < LNV_ARRAY_COUNT(at); ++i) {
        LnvScrollState s;
        LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, (double)at[i] * rw_at_(&g).row_height, false));
        rw_frame_(&g);
        LNV_CHECK(rw_sound_(&g, "far"));
        s = rw_at_(&g);
        LNV_CHECK_EQ_U64(s.first_row, at[i]);
        LNV_CHECK(s.first_row_y == s.view.y);
        g.says.c.row_height = 30.0;
        rw_again_(&g);
        LNV_CHECK_EQ_U64(rw_at_(&g).first_row, at[i]);
        LNV_CHECK(rw_sound_(&g, "far, lower"));
        g.says.c.row_height = 100.0;
        rw_again_(&g);
        LNV_CHECK_EQ_U64(rw_at_(&g).first_row, at[i]);
        if (i + 1u == LNV_ARRAY_COUNT(at)) break; /* lower ones cannot be at the top so close to the end */
        for (k = 0; k < 200; ++k) { /* nothing adds up */
            g.says.c.row_height = 7.0 + (double)((k * 13) % 89);
            g.scale = 1.0f + 0.25f * (float)(k % 7);
            rw_again_(&g);
        }
        LNV_CHECK_EQ_U64(rw_at_(&g).first_row, at[i]);
        LNV_CHECK(rw_at_(&g).first_row_y == s.view.y);
        g.scale = 1.5f;
        g.says.c.row_height = 100.0;
        rw_again_(&g);
    }
    rw_close_(&g);
}

/* So many rows that a double knows no single pixel any more: those in view are still counted by what is seen of them. */
static void test_rows_beyond_pixels(void)
{
    static const double heights[] = {7.0, 17.0, 20.0, 23.0};
    static RwRig_ g;
    uint32_t wrong = 0u, tried = 0u;
    size_t i, k;
    LNV_REQUIRE(rw_open_(&g));
    rw_make_(&g, g.plain, 200.0f, 200.0f, 20.0, 1ull << 53);
    for (k = 0u; k < LNV_ARRAY_COUNT(heights); ++k) {
        for (i = 0u; i < 60u; ++i) {
            LnvScrollState s;
            uint32_t seen = 0u;
            float y;
            g.scale = 1.0f + 0.25f * (float)(i % 5u);
            g.says.c.row_height = heights[k];
            rw_again_(&g);
            LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, (double)((1ull << 53) / 64u * (i + 2u)) * heights[k] + (double)i, false));
            rw_frame_(&g);
            s = rw_at_(&g);
            for (y = s.first_row_y; y < s.view.y + s.view.h - 0.01f; y += (float)s.row_height) seen++;
            tried++;
            if (s.rows_in_view != seen || !(s.first_row_y + (float)s.row_height > s.view.y)) wrong++;
        }
    }
    LNV_CHECK_EQ_U64(tried, 240u);
    LNV_CHECK_EQ_U64(wrong, 0u);
    rw_close_(&g);
}

/* A motion that has a goal goes to the same row, whatever height the rows get on the way. */
static void test_rows_motion(void)
{
    static RwRig_ g;
    LnvScrollState s;
    int i;
    LNV_REQUIRE(rw_open_(&g));
    rw_make_(&g, g.plain, 200.0f, 200.0f, 20.0, 1000u);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 600.0 * 20.0, true));
    for (i = 0; i < 4; ++i) rw_frame_(&g);
    LNV_CHECK(rw_at_(&g).first_row < 600u);
    g.says.c.row_height = 33.0;
    rw_again_(&g);
    rw_settle_(&g);
    s = rw_at_(&g);
    LNV_CHECK_EQ_U64(s.first_row, 600u);
    LNV_CHECK(s.first_row_y == s.view.y);
    /* the wheel goes on for as long as it would have */
    rw_wheel_(&g, -4.0f);
    rw_frame_(&g);
    rw_frame_(&g);
    g.says.c.row_height = 20.0;
    rw_again_(&g);
    rw_settle_(&g);
    LNV_CHECK(rw_at_(&g).first_row > 600u && rw_at_(&g).first_row < 612u);
    LNV_CHECK(rw_sound_(&g, "after the wheel"));
    rw_close_(&g);
}

static void test_rows_insets_and_pull(void)
{
    static RwRig_ g;
    LnvScrollState s;
    LnvValue v;
    LNV_REQUIRE(rw_open_(&g));
    rw_make_(&g, g.plain, 200.0f, 200.0f, 20.0, 1000u);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = lnv_thickness(0.0f, 30.0f, 0.0f, 0.0f);
    LNV_CHECK_OK(lnv_node_set(g.ui, g.node, LNV_PROP_CONTENT_INSETS, &v));
    rw_frame_(&g);
    s = rw_at_(&g);
    LNV_CHECK(s.first_row == 0u && s.first_row_y == s.view.y + 30.0f); /* comes out from under what is there */
    LNV_CHECK(rw_sound_(&g, "insets"));
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 400.0, false));
    s = rw_at_(&g);
    LNV_CHECK(s.first_row == 18u && s.first_row_y == s.view.y - 10.0f); /* 20 is right below the inset */
    g.says.c.row_height = 30.0;
    rw_again_(&g);
    s = rw_at_(&g);
    LNV_CHECK(lnv_scroll_row_rect(&s, 20u).y == s.view.y + 30.0f);
    /* a finger pulls the beginning down */
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 0.0, false));
    rw_frame_(&g);
    rw_finger_(&g, LNV_EVENT_POINTER_DOWN, 50.0f);
    rw_finger_(&g, LNV_EVENT_POINTER_MOVE, 90.0f);
    rw_finger_(&g, LNV_EVENT_POINTER_MOVE, 140.0f);
    s = rw_at_(&g);
    LNV_CHECK(s.y < -30.0);
    LNV_CHECK(rw_sound_(&g, "pulled"));
    LNV_CHECK(s.first_row == 0u && s.first_row_y > s.view.y + 30.0f);
    rw_finger_(&g, LNV_EVENT_POINTER_UP, 140.0f);
    rw_settle_(&g);
    /* all of them are above the view, clear of what is at the bottom: the last one is the nearest */
    v.u.thickness = lnv_thickness(0.0f, 0.0f, 0.0f, 250.0f);
    LNV_CHECK_OK(lnv_node_set(g.ui, g.node, LNV_PROP_CONTENT_INSETS, &v));
    rw_frame_(&g);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, INFINITY, false));
    s = rw_at_(&g);
    LNV_CHECK(s.y == 1000.0 * 30.0 + 50.0);
    LNV_CHECK(s.rows_in_view == 0u && s.first_row == 999u && s.first_row_y == s.view.y - 80.0f);
    LNV_CHECK(rw_sound_(&g, "beyond the end"));
    rw_close_(&g);
}

/* A point beside the rows is at the nearest one, for selecting; and it says that it is beside them. */
static void test_rows_row_at(void)
{
    static RwRig_ g;
    LnvScrollState s;
    uint64_t row = 7u;
    LNV_REQUIRE(rw_open_(&g));
    g.says.left = 40.0f;
    rw_make_(&g, g.plain, 200.0f, 190.0f, 20.0, 1000u);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 2010.0, false));
    s = rw_at_(&g);
    LNV_CHECK(s.first_row == 100u && s.rows_in_view == 10u && s.first_row_y == -10.0f);
    LNV_CHECK(lnv_scroll_row_at(&s, 0.0f, &row) && row == 100u);
    LNV_CHECK(lnv_scroll_row_at(&s, 9.5f, &row) && row == 100u);
    LNV_CHECK(lnv_scroll_row_at(&s, 10.0f, &row) && row == 101u);
    LNV_CHECK(lnv_scroll_row_at(&s, 189.0f, &row) && row == 109u);
    LNV_CHECK(!lnv_scroll_row_at(&s, -0.5f, &row) && row == 100u); /* it is on the row, but not where that is seen */
    LNV_CHECK(!lnv_scroll_row_at(&s, -1e30f, &row) && row == 100u);
    LNV_CHECK(!lnv_scroll_row_at(&s, 190.0f, &row) && row == 109u);
    LNV_CHECK(!lnv_scroll_row_at(&s, 1e30f, &row) && row == 109u);
    LNV_CHECK(!lnv_scroll_row_at(&s, INFINITY, &row) && row == 109u);
    LNV_CHECK(!lnv_scroll_row_at(&s, NAN, &row) && row == 100u);
    LNV_CHECK(lnv_scroll_row_rect(&s, 100u).x == 40.0f && lnv_scroll_row_rect(&s, 100u).w == 160.0f);
    LNV_CHECK(lnv_scroll_row_rect(&s, 95u).y == -110.0f && lnv_scroll_row_rect(&s, 115u).y == 290.0f);
    /* fewer rows than there is room for */
    g.says.c.row_count = 3u;
    rw_again_(&g);
    s = rw_at_(&g);
    LNV_CHECK(s.first_row == 0u && s.rows_in_view == 3u);
    LNV_CHECK(lnv_scroll_row_at(&s, 59.0f, &row) && row == 2u);
    LNV_CHECK(!lnv_scroll_row_at(&s, 60.0f, &row) && row == 2u);
    LNV_CHECK(!lnv_scroll_row_in_view(&s, 3u) && lnv_scroll_row_in_view(&s, 2u));
    /* none */
    g.says.c.row_count = 0u;
    rw_again_(&g);
    s = rw_at_(&g);
    LNV_CHECK(s.row_height == 20.0 && s.row_count == 0u && s.rows_in_view == 0u && s.max_y == 0.0);
    LNV_CHECK(!lnv_scroll_row_at(&s, 5.0f, &row) && row == 0u);
    LNV_CHECK(!lnv_scroll_row_in_view(&s, 0u));
    /* no font yet: the class does not know how high they are */
    g.says.c.row_count = 10u;
    g.says.c.row_height = 0.0;
    g.says.c.height = 555.0;
    rw_again_(&g);
    s = rw_at_(&g);
    LNV_CHECK(s.row_height == 0.0 && s.row_count == 0u && s.rows_in_view == 0u && s.first_row == 0u && s.first_row_y == 0.0f);
    LNV_CHECK(s.max_y == 555.0 - 190.0);
    LNV_CHECK(!lnv_scroll_row_at(&s, 5.0f, &row) && row == 0u);
    LNV_CHECK_EQ_U64(lnv_scroll_row_id(0u), 1u);
    LNV_CHECK_EQ_U64(lnv_scroll_row_id(0x7FFFFFFEu), 0x7FFFFFFFu);
    LNV_CHECK_EQ_U64(lnv_scroll_row_id(0x7FFFFFFFu), 1u);
    rw_close_(&g);
}

static void test_rows_arguments(void)
{
    static const double bad[] = {-1.0, (double)NAN, INFINITY, -INFINITY, 1e31};
    static RwRig_ g;
    LnvScrollContent c;
    LnvScrollState s;
    size_t i;
    LNV_REQUIRE(rw_open_(&g));
    rw_make_(&g, g.plain, 200.0f, 200.0f, 20.0, 1000u);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, 0.0, 100.0, false));
    for (i = 0u; i < LNV_ARRAY_COUNT(bad); ++i) {
        c = g.says.c;
        c.area = lnv_rect(0.0f, 0.0f, 200.0f, 200.0f);
        c.row_height = bad[i];
        LNV_CHECK_EQ_INT(lnv_scroll_area_set_content(g.ui, g.node, &c, NULL), LNV_ERR_INVALID_ARGUMENT);
    }
    c = g.says.c;
    c.area = lnv_rect(0.0f, 0.0f, 200.0f, 200.0f);
    c.row_height = 1e29; /* all together it is beyond what there can be */
    LNV_CHECK_EQ_INT(lnv_scroll_area_set_content(g.ui, g.node, &c, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(rw_at_(&g).pos_y == 100.0 && rw_at_(&g).row_height == 20.0);
    /* a program that was built before there were rows */
    memset(&c, 0, sizeof(c));
    c.size = LNV_SIZE_THROUGH(LnvScrollContent, height);
    c.area = lnv_rect(0.0f, 0.0f, 200.0f, 200.0f);
    c.height = 5000.0;
    c.row_height = 12345.0; /* beyond `size` */
    LNV_CHECK_OK(lnv_scroll_area_set_content(g.ui, g.node, &c, NULL));
    memset(&s, 0x5A, sizeof(s));
    s.size = LNV_SIZE_THROUGH(LnvScrollState, max_y);
    LNV_CHECK_OK(lnv_scroll_area_state(g.ui, g.node, &s));
    LNV_CHECK(s.pos_y == 100.0 && s.max_y == 4800.0 && s.rows_in_view == 0x5A5A5A5Au);
    LNV_CHECK(rw_at_(&g).row_height == 0.0);
    rw_close_(&g);
}

/* KI-1270: row_height > 1e6 DIP must be rejected with LNV_ERR_INVALID_ARGUMENT so float first_row_y
 * stays accurate to sub-pixel, while row_height == 1e6 remains valid and accurate. */
static void test_rows_row_height_limit(void)
{
    static RwRig_ g;
    LnvScrollContent c;
    LnvScrollState s;
    uint64_t row = 99u;

    LNV_REQUIRE(rw_open_(&g));
    rw_make_(&g, g.plain, 200.0f, 400.0f, 20.0, 2u);

    /* Reject row_height > 1e6 DIP (both with rows and with row_count == 0). */
    c = g.says.c;
    c.area = lnv_rect(0.0f, 0.0f, 200.0f, 400.0f);
    c.row_height = 1e6 + 1.0;
    c.row_count = 2u;
    LNV_CHECK_EQ_INT(lnv_scroll_area_set_content(g.ui, g.node, &c, NULL), LNV_ERR_INVALID_ARGUMENT);
    c.row_height = 8589934592.0;
    LNV_CHECK_EQ_INT(lnv_scroll_area_set_content(g.ui, g.node, &c, NULL), LNV_ERR_INVALID_ARGUMENT);
    c.row_count = 0u;
    LNV_CHECK_EQ_INT(lnv_scroll_area_set_content(g.ui, g.node, &c, NULL), LNV_ERR_INVALID_ARGUMENT);

    /* Boundary row_height == 1e6 DIP is accepted and keeps row 1 / hit-testing accurate near row 0 bottom. */
    g.says.c.row_height = 1e6;
    g.says.c.row_count = 2u;
    rw_again_(&g);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 1e6 - 200.0, false));
    s = rw_at_(&g);
    LNV_CHECK_EQ_U64(s.first_row, 0u);
    LNV_CHECK_NEAR(lnv_scroll_row_rect(&s, 1u).y, 200.0f, 0.05f);
    LNV_CHECK(lnv_scroll_row_at(&s, 100.0f, &row) && row == 0u);
    LNV_CHECK(lnv_scroll_row_at(&s, 250.0f, &row) && row == 1u);

    rw_close_(&g);
}

/* ==== Where to stop (§17.2) ================================================================== */

static void test_rows_at(void)
{
    static RwRig_ g;
    LnvScrollState s;
    LNV_REQUIRE(rw_open_(&g));
    g.says.c.at_row = 300.0; /* before the first layout nobody else can say it */
    g.scale = 1.5f;
    rw_make_(&g, g.plain, 200.0f, 200.0f, 18.4, 1000u);
    s = rw_at_(&g);
    LNV_CHECK(s.first_row == 300u && s.first_row_y == s.view.y && g.says.arranged.first_row == 300u);
    LNV_CHECK_EQ_U64(g.says.scrolls, 0u);
    g.scale = 1.0f;
    rw_frame_(&g);
    LNV_CHECK_EQ_U64(rw_at_(&g).first_row, 300u);
    /* more items in each row, and another height at the same time: only the class knows what that is */
    g.says.c.row_height = 25.0;
    g.says.c.row_count = 500u;
    g.says.c.at_row = 150.5;
    g.says.twice = true; /* the second time it does not say it again */
    rw_again_(&g);
    s = rw_at_(&g);
    LNV_CHECK(s.first_row == 150u && s.pos_y == 150.5 * 25.0);
    LNV_CHECK_EQ_U64(g.says.scrolls, 0u);
    rw_again_(&g); /* and then it is an arrange like any other */
    LNV_CHECK(rw_at_(&g).pos_y == 150.5 * 25.0);
    /* as a number of the content; at_row wins */
    g.says.c.at_x = 7.0;
    g.says.c.width = 500.0;
    g.says.c.at_y = 1111.0;
    rw_again_(&g);
    s = rw_at_(&g);
    LNV_CHECK(s.pos_x == 7.0 && s.pos_y == 1111.0);
    g.says.c.at_y = 50.0;
    g.says.c.at_row = 9.0;
    rw_again_(&g);
    s = rw_at_(&g);
    LNV_CHECK(s.pos_x == 7.0 && s.pos_y == 225.0);
    /* and with another beginning of the content */
    g.says.c.y = 1000.0;
    g.says.c.at_row = 9.0;
    rw_again_(&g);
    s = rw_at_(&g);
    LNV_CHECK(s.min_y == 1000.0 && s.pos_y == 1225.0 && s.first_row == 9u);
    g.says.c.y = 1000.3; /* which goes to the same pixel */
    g.says.c.at_y = 1300.0;
    rw_again_(&g);
    LNV_CHECK(rw_at_(&g).pos_y == 1300.0);
    g.says.c.y = 0.0;
    g.says.c.at_y = 225.0;
    rw_again_(&g);
    LNV_CHECK(rw_at_(&g).pos_y == 225.0);
    /* limited to what there is */
    g.says.c.at_row = 1e9;
    rw_again_(&g);
    LNV_CHECK(rw_at_(&g).pos_y == rw_at_(&g).max_y);
    g.says.c.at_row = -5.0;
    rw_again_(&g);
    LNV_CHECK(rw_at_(&g).pos_y == 0.0);
    g.says.c.at_row = INFINITY;
    g.says.c.at_x = INFINITY;
    rw_again_(&g);
    LNV_CHECK(rw_at_(&g).pos_y == rw_at_(&g).max_y && rw_at_(&g).pos_x == rw_at_(&g).max_x);
    g.says.c.at_y = -INFINITY;
    rw_again_(&g);
    LNV_CHECK(rw_at_(&g).pos_y == 0.0);
    /* without rows, at_row means nothing */
    g.says.c.row_height = 0.0;
    g.says.c.height = 5000.0;
    g.says.c.at_row = 3.0;
    g.says.c.at_y = 123.0;
    rw_again_(&g);
    LNV_CHECK(rw_at_(&g).pos_y == 123.0);
    LNV_CHECK_EQ_U64(g.says.scrolls, 0u);
    rw_close_(&g);
}

static void test_rows_at_and_motions(void)
{
    static RwRig_ g;
    LnvScrollContent c;
    LnvScrollState s;
    int i;
    LNV_REQUIRE(rw_open_(&g));
    /* the class has the last word about the first layout */
    g.says.c.width = 1000.0;
    g.says.c.at_row = 40.0;
    g.says.c.row_height = 20.0;
    g.says.c.row_count = 1000u;
    g_rw_says = &g.says;
    LNV_CHECK_OK(lnv_node_create(g.ui, g.plain, &g.node));
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 5000.0, false));
    lnv_node_destroy(g.ui, g.node);
    rw_make_(&g, g.plain, 200.0f, 200.0f, 20.0, 1000u);
    LNV_CHECK_EQ_U64(rw_at_(&g).first_row, 40u);
    /* an animation ends there */
    for (i = 0; i < 2; ++i) {
        if (i == 0) LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 15000.0, true));
        else rw_wheel_(&g, -20.0f);
        rw_frame_(&g);
        rw_frame_(&g);
        g.says.c.at_row = 100.0;
        rw_again_(&g);
        LNV_CHECK(rw_at_(&g).pos_y == 2000.0);
        rw_settle_(&g);
        LNV_CHECK(rw_at_(&g).pos_y == 2000.0);
    }
    /* a finger that is down goes on from there */
    rw_finger_(&g, LNV_EVENT_POINTER_DOWN, 150.0f);
    rw_finger_(&g, LNV_EVENT_POINTER_MOVE, 120.0f);
    rw_finger_(&g, LNV_EVENT_POINTER_MOVE, 100.0f);
    g.says.c.at_row = 500.0;
    rw_again_(&g);
    s = rw_at_(&g);
    LNV_CHECK(s.pos_y == 10000.0);
    rw_finger_(&g, LNV_EVENT_POINTER_MOVE, 90.0f);
    LNV_CHECK(rw_at_(&g).pos_y == 10010.0);
    rw_finger_(&g, LNV_EVENT_POINTER_MOVE, 90.0f);
    rw_finger_(&g, LNV_EVENT_POINTER_UP, 90.0f);
    rw_settle_(&g);
    /* the end that is reached so is an end that it sticks to */
    g.says.c.flags = LNV_SCROLL_STICK_BOTTOM;
    g.says.c.at_row = INFINITY;
    rw_again_(&g);
    g.says.c.row_count += 100u;
    rw_again_(&g);
    LNV_CHECK(rw_at_(&g).pos_y == rw_at_(&g).max_y && rw_at_(&g).max_y == 1100.0 * 20.0 - 200.0);
    /* and it is not pulled to the end when the class says another place in the frame in which the content grows */
    g.says.c.row_count += 100u;
    g.says.c.at_row = 10.0;
    g.says.twice = true;
    rw_again_(&g);
    LNV_CHECK_EQ_U64(rw_at_(&g).first_row, 10u);
    /* out of layout: what is said is there at once */
    c = g.says.c;
    c.area = lnv_rect(0.0f, 0.0f, 200.0f, 200.0f);
    c.at_row = 77.0;
    g.says.scrolls = 0u;
    LNV_CHECK_OK(lnv_scroll_area_set_content(g.ui, g.node, &c, NULL));
    LNV_CHECK_EQ_U64(rw_at_(&g).first_row, 77u);
    rw_frame_(&g);
    LNV_CHECK_EQ_U64(rw_at_(&g).first_row, 77u);
    LNV_CHECK_EQ_U64(g.says.scrolls, 0u);
    rw_close_(&g);
}

/* ==== Whole pixels, look, bar (§17.3 to §17.5) =============================================== */

static void test_rows_area_on_pixels(void)
{
    static const float scales[] = {1.0f, 1.25f, 1.5f, 1.75f, 2.0f};
    static RwRig_ g;
    size_t i;
    LNV_REQUIRE(rw_open_(&g));
    rw_make_(&g, g.plain, 200.0f, 200.0f, 20.0, 1000u);
    for (i = 0u; i < LNV_ARRAY_COUNT(scales); ++i) {
        const double scale = (double)scales[i];
        LnvRect v;
        g.scale = scales[i];
        /* what is inside of a border of 1 */
        g.says.c.area = lnv_rect(1.0f, 1.0f, 198.0f, 198.0f);
        rw_again_(&g);
        v = rw_at_(&g).view;
        LNV_CHECK(rw_whole_((double)v.x, scale) && rw_whole_((double)v.y, scale) && rw_whole_((double)(v.x + v.w), scale) &&
                  rw_whole_((double)(v.y + v.h), scale));
        /* a border of 1.5 pixels is drawn with 2, and one of 1.25 with 1: on both sides the view begins behind it */
        LNV_CHECK(fabs((double)v.x * scale - floor(scale + 0.5)) < 0.01);
        LNV_CHECK(fabs((200.0 - (double)(v.x + v.w)) * scale - floor(scale + 0.5)) < 0.01);
        LNV_CHECK(memcmp(&v, &g.says.view, sizeof(v)) == 0);
        LNV_CHECK(rw_sound_(&g, "in a border"));
        g.says.c.area = lnv_rect(10.3f, 20.7f, 100.9f, 100.1f);
        rw_again_(&g);
        v = rw_at_(&g).view;
        LNV_CHECK(rw_whole_((double)v.x, scale) && rw_whole_((double)v.y, scale) && rw_whole_((double)(v.x + v.w), scale) &&
                  rw_whole_((double)(v.y + v.h), scale));
        LNV_CHECK(fabs((double)v.x - 10.3) * scale <= 0.51 && fabs((double)(v.y + v.h) - 120.8) * scale <= 0.51);
        /* A widget that is as large as its content has nothing to scroll and no bars, though the view is up to a pixel smaller. */
        g.says.c.area = lnv_rect(1.0f, 1.0f, 198.0f, 198.0f);
        g.says.c.row_height = 0.0;
        g.says.c.width = g.says.c.height = 198.0;
        LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
        LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_AUTO));
        rw_again_(&g);
        LNV_CHECK(rw_at_(&g).max_x == 0.0 && rw_at_(&g).max_y == 0.0);
        LNV_CHECK((double)rw_at_(&g).view.w > 198.0 - 1.01 / scale);
        g.says.c.width += 1.5 / scale; /* and one that is larger has */
        rw_again_(&g);
        LNV_CHECK(rw_at_(&g).max_x >= 1.49 / scale);
        g.says.c.width = 198.0;
        g.says.c.height += 1.5 / scale;
        rw_again_(&g);
        LNV_CHECK(rw_at_(&g).max_y >= 1.49 / scale);
        LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_NEVER));
        g.says.c.row_height = 20.0;
        g.says.c.area = lnv_rect(10.0f, 20.0f, 0.2f, 0.0f); /* never less than nothing */
        rw_again_(&g);
        LNV_CHECK(rw_at_(&g).view.w >= 0.0f && rw_at_(&g).view.h >= 0.0f);
    }
    rw_close_(&g);
}

static LnvColor8 rw_token_(const RwRig_ *g, const char *name)
{
    LnvValue v;
    LNV_CHECK_OK(lnv_node_theme_token(g->ui, g->node, name, &v));
    return v.u.color;
}

static bool rw_same_(LnvColor8 a, LnvColor8 b)
{
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

static LnvColor8 rw_color_(const RwRig_ *g, LnvPropId prop)
{
    LnvValue v;
    LNV_CHECK_OK(lnv_node_get(g->ui, g->node, prop, &v));
    LNV_CHECK(v.type == LNV_VALUE_BRUSH);
    return v.u.brush.color;
}

/* It looks like a ListView without a rule of its own, and what a class says wins. */
static void test_rows_look(void)
{
    static LnvStyleSetter mine[1];
    static LnvStyleRule rule;
    static LnvWidgetCallbacks cb;
    static RwRig_ g;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LnvWidgetClassId id = 0u;
    LnvTheme *theme = NULL;
    LnvNode list = {0u};
    LnvValue a, b;
    LNV_REQUIRE(rw_open_(&g));
    LNV_CHECK_OK(lnv_theme_create_builtin(g.ctx, LNV_BUILTIN_THEME_LIGHT, NULL, &theme));
    LNV_CHECK_OK(lnv_ui_set_theme(g.ui, theme));
    lnv_theme_release(theme);
    g_rw_says = &g.says;
    LNV_CHECK_OK(lnv_node_create(g.ui, g.plain, &g.node));
    LNV_CHECK_OK(lnv_node_append(g.ui, lnv_ui_root(g.ui), g.node));
    LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_LIST_VIEW, &list));
    LNV_CHECK_OK(lnv_node_append(g.ui, lnv_ui_root(g.ui), list));
    rw_frame_(&g);
    {
        static const LnvPropId same[] = {LNV_PROP_BACKGROUND, LNV_PROP_BORDER_BRUSH, LNV_PROP_BORDER_THICKNESS, LNV_PROP_CORNER_RADIUS};
        size_t i;
        for (i = 0u; i < LNV_ARRAY_COUNT(same); ++i) {
            LNV_CHECK_OK(lnv_node_get(g.ui, g.node, same[i], &a));
            LNV_CHECK_OK(lnv_node_get(g.ui, list, same[i], &b));
            LNV_CHECK(lnv_uival_pub_equals_(&a, &b));
        }
    }
    LNV_CHECK(rw_same_(rw_color_(&g, LNV_PROP_BACKGROUND), rw_token_(&g, "color.surface")));
    LNV_CHECK(rw_same_(rw_color_(&g, LNV_PROP_BORDER_BRUSH), rw_token_(&g, "color.border")));
    LNV_CHECK_OK(lnv_node_focus(g.ui, g.node, LNV_FOCUS_PROGRAM));
    rw_settle_(&g);
    LNV_CHECK(rw_same_(rw_color_(&g, LNV_PROP_BORDER_BRUSH), rw_token_(&g, "color.focusRing")));
    /* a class with a rule of its own */
    cb = lnv_widget_callbacks_init();
    cb.init = rw_init_;
    mine[0].property = "background";
    mine[0].token = "color.accent";
    rule.setters = mine;
    rule.setter_count = 1u;
    d.name = "RwLook";
    d.base = "ScrollArea";
    d.callbacks = &cb;
    d.state_size = sizeof(RwState_);
    d.default_rules = &rule;
    d.default_rule_count = 1u;
    LNV_CHECK_OK(lnv_ui_register_widget(g.ui, &d, &id));
    LNV_CHECK_OK(lnv_node_create(g.ui, id, &g.node));
    LNV_CHECK_OK(lnv_node_append(g.ui, lnv_ui_root(g.ui), g.node));
    rw_frame_(&g);
    LNV_CHECK(rw_same_(rw_color_(&g, LNV_PROP_BACKGROUND), rw_token_(&g, "color.accent")));
    LNV_CHECK(rw_same_(rw_color_(&g, LNV_PROP_BORDER_BRUSH), rw_token_(&g, "color.border")));
    rw_close_(&g);
}

static void test_rows_bar_width(void)
{
    static RwRig_ g;
    LnvNode other = {0u};
    float w;
    LNV_REQUIRE(rw_open_(&g));
    rw_make_(&g, g.plain, 200.0f, 200.0f, 20.0, 1000u);
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_AUTO));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
    rw_again_(&g);
    w = lnv_scroll_area_bar_width(g.ui, g.node);
    LNV_CHECK(w > 0.0f && rw_at_(&g).view.w == 200.0f - w);
    g.says.c.row_count = 2u; /* there is none now, but there could be */
    rw_again_(&g);
    LNV_CHECK(lnv_scroll_area_bar_width(g.ui, g.node) == w && rw_at_(&g).view.w == 200.0f);
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_NEVER));
    LNV_CHECK(lnv_scroll_area_bar_width(g.ui, g.node) == 0.0f);
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_ALWAYS));
    LNV_CHECK(lnv_scroll_area_bar_width(g.ui, g.node) == w);
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_OVERLAY));
    LNV_CHECK(lnv_scroll_area_bar_width(g.ui, g.node) == 0.0f);
    LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_LIST_VIEW, &other));
    LNV_CHECK(lnv_scroll_area_bar_width(g.ui, other) == 0.0f);
    lnv_node_destroy(g.ui, other);
    LNV_CHECK(lnv_scroll_area_bar_width(g.ui, other) == 0.0f);
    LNV_CHECK(lnv_scroll_area_bar_width(NULL, g.node) == 0.0f);
    rw_close_(&g);
}

/* ==== Screen readers ========================================================================= */

static void rw_heard_(LnvUi *ui, const LnvSemanticEventV2 *events, uint32_t count, void *user)
{
    RwRig_ *g = (RwRig_ *)user;
    uint32_t i;
    LNV_UNUSED(ui);
    for (i = 0u; i < count; ++i) {
        const LnvSemanticEvent *e = &events[i].base;
        if (e->kind == LNV_SEM_EVENT_STRUCTURE_CHANGED && e->id.node.id == g->node.id) g->told++;
        if (e->kind == LNV_SEM_EVENT_FOCUS_CHANGED) g->focus = e->id;
        if (e->kind == LNV_SEM_EVENT_NODE_DESTROYED && e->id.sub_id != 0u && e->id.node.id == g->node.id) g->gone[g->gone_count++ % 8u] = e->id.sub_id;
    }
}

#define RW_MOST 64u

/* What a reader finds, compared with what the definition says: a part for each row that has a pixel in the view, in their order,
 * with the number, name, place and position of that row; after them the cell; the focus on the caret only while it is in view. */
static bool rw_reader_(RwRig_ *g, LnvWidgetClassId cls, const char *when)
{
    const LnvScrollState s = rw_at_(g);
    const LnvRect box = lnv_node_window_bounds(g->ui, g->node);
    const bool rows = cls != g->plain && s.row_height > 0.0, cell = (cls == g->cells || cls == g->kid) && g->says.cell;
    const uint64_t count = g->says.c.row_height > 0.0 ? g->says.c.row_count : 0u, caret = g->says.caret;
    const bool caret_seen = rows && caret != RW_NONE && lnv_scroll_row_in_view(&s, caret);
    const LnvSemanticId self = lnv_semantic_id_node(g->node), focus = lnv_ui_semantic_focused(g->ui);
    LnvSemanticId ids[RW_MOST];
    LnvSemanticInfo info = lnv_semantic_info_init();
    const uint32_t want = (rows ? s.rows_in_view : 0u) + (cell ? 1u : 0u);
    const uint32_t n = lnv_ui_semantic_children_ex(g->ui, self, ids, RW_MOST);
    uint32_t i, want_focus;
    bool ok = n == want && n <= RW_MOST && lnv_ui_semantic_children_ex(g->ui, self, NULL, 0u) == want;
    for (i = 0u; ok && rows && i < s.rows_in_view; ++i) {
        const uint64_t row = s.first_row + i;
        const LnvRect at = lnv_scroll_row_rect(&s, row);
        char name[64];
        (void)snprintf(name, sizeof(name), "row %llu", (unsigned long long)row);
        info = lnv_semantic_info_init();
        ok = lnv_semantic_id_equal(ids[i], lnv_semantic_id_virtual(g->node, (uint32_t)(row % 0x7FFFFFFFu) + 1u));
        ok = ok && lnv_ui_semantic_info(g->ui, ids[i], &info) == LNV_OK && strcmp(info.base.name, name) == 0;
        ok = ok && info.base.role == LNV_ROLE_LIST_ITEM && info.base.actions == (LNV_SEM_ACTION_SCROLL_INTO_VIEW | LNV_SEM_ACTION_SELECT);
        ok = ok && info.base.states == (row == caret ? LNV_SEM_STATE_SELECTED : 0u);
        ok = ok && info.pos_in_set == (row < UINT32_MAX ? (uint32_t)row + 1u : 0u) && info.row_index == info.pos_in_set;
        ok = ok && info.set_size == (count <= UINT32_MAX ? (uint32_t)count : 0u);
        ok = ok && fabsf(info.bounds_dip.x - (box.x + at.x)) < 0.01f && fabsf(info.bounds_dip.y - (box.y + at.y)) < 0.01f &&
             info.bounds_dip.w == at.w && info.bounds_dip.h == at.h;
        ok = ok && lnv_semantic_id_equal(lnv_ui_semantic_parent(g->ui, ids[i]), self);
        /* It is found where it is seen: in its middle, or in that of the part that is in view. */
        if (ok && s.view.w > 60.0f) {
            const float y0 = fmaxf(at.y, s.view.y), y1 = fminf(at.y + at.h, s.view.y + s.view.h);
            const float x = s.view.x + s.view.w - 5.0f, y = (y0 + y1) * 0.5f;
            ok = lnv_semantic_id_equal(lnv_ui_semantic_hit_test(g->ui, lnv_vec2(box.x + x, box.y + y)), ids[i]);
            if (g->says.left > 1.0f) ok = ok && lnv_semantic_id_equal(lnv_ui_semantic_hit_test(g->ui, lnv_vec2(box.x + 0.5f, box.y + y)), ids[i]);
        }
    }
    if (ok && cell) ok = lnv_semantic_id_equal(ids[n - 1u], lnv_semantic_id_virtual(g->node, RW_CELL));
    /* Rows that are not in view are not there. */
    if (ok && rows && s.first_row > 0u) {
        info = lnv_semantic_info_init();
        ok = lnv_ui_semantic_info(g->ui, lnv_semantic_id_virtual(g->node, lnv_scroll_row_id(s.first_row - 1u)), &info) == LNV_ERR_NOT_FOUND;
    }
    if (ok && rows && s.first_row + s.rows_in_view < count) {
        info = lnv_semantic_info_init();
        ok = lnv_ui_semantic_info(g->ui, lnv_semantic_id_virtual(g->node, lnv_scroll_row_id(s.first_row + s.rows_in_view)), &info) == LNV_ERR_NOT_FOUND;
    }
    want_focus = !caret_seen ? 0u : (cell ? RW_CELL : lnv_scroll_row_id(caret));
    ok = ok && focus.node.id == g->node.id && focus.sub_id == want_focus;
    if (!ok) {
        printf("%s: %u parts, not %u, at %u; first %llu, %u in view of %llu, caret %llu, focus %u, not %u\n", when, (unsigned)n, (unsigned)want,
               (unsigned)i, (unsigned long long)s.first_row, (unsigned)s.rows_in_view, (unsigned long long)count, (unsigned long long)caret,
               (unsigned)focus.sub_id, (unsigned)want_focus);
        LNV_CHECK(false);
    }
    return ok;
}

static void test_rows_reader(void)
{
    static RwRig_ g;
    LnvSemanticInfo info;
    LnvSemanticId id;
    LnvScrollState s;
    int k;
    for (k = 0; k < 3; ++k) {
        LnvWidgetClassId cls;
        LNV_REQUIRE(rw_open_(&g));
        cls = k == 0 ? g.plain : k == 1 ? g.rows : g.cells;
        g.says.left = 40.0f;
        g.says.cell = k == 2;
        g.says.caret = 100u;
        rw_make_(&g, cls, 200.0f, 195.0f, 20.0, 5000000000u);
        LNV_CHECK_OK(lnv_ui_set_semantic_observer_v2(g.ui, rw_heard_, &g));
        LNV_CHECK_OK(lnv_node_focus(g.ui, g.node, LNV_FOCUS_PROGRAM));
        rw_settle_(&g);
        LNV_CHECK(rw_reader_(&g, cls, "at first")); /* row 100 is out of view: the focus is on the widget */
        LNV_CHECK_EQ_U64(g.focus.sub_id, 0u);
        LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 1990.0, false));
        rw_settle_(&g);
        LNV_CHECK(rw_reader_(&g, cls, "the caret in view"));
        LNV_CHECK_EQ_U64(g.focus.sub_id, k == 0 ? 0u : k == 1 ? lnv_scroll_row_id(100u) : RW_CELL);
        if (k > 0) {
            /* the widget itself */
            info = lnv_semantic_info_init();
            LNV_CHECK_OK(lnv_ui_semantic_info(g.ui, lnv_semantic_id_node(g.node), &info));
            LNV_CHECK_EQ_U64(info.row_count, 0u); /* it does not fit */
            /* the UI scrolls to a row, the class does the rest */
            s = rw_at_(&g);
            id = lnv_semantic_id_virtual(g.node, lnv_scroll_row_id(s.first_row));
            LNV_CHECK(s.first_row == 99u && s.first_row_y < s.view.y);
            g.says.c.width = 500.0;
            g.says.c.at_x = 30.0;
            rw_again_(&g);
            LNV_CHECK_OK(lnv_ui_semantic_action_ex(g.ui, id, LNV_SEM_ACTION_SCROLL_INTO_VIEW, NULL));
            LNV_CHECK(rw_at_(&g).pos_y == 1980.0 && rw_at_(&g).pos_x == 30.0); /* at once, and not sideways */
            rw_settle_(&g);
            LNV_CHECK(rw_at_(&g).pos_y == 1980.0 && rw_at_(&g).pos_x == 30.0);
            { /* no more of them than there is room for, the first ones */
                LnvSemanticId ids[8];
                uint32_t room, i;
                const uint32_t all = rw_at_(&g).rows_in_view + (g.says.cell ? 1u : 0u);
                for (room = 0u; room <= 8u; room += 4u) {
                    memset(ids, 0xEE, sizeof(ids));
                    LNV_CHECK_EQ_U64(lnv_ui_semantic_children_ex(g.ui, lnv_semantic_id_node(g.node), ids, room), all);
                    for (i = 0u; i < 8u; ++i) LNV_CHECK_EQ_U64(ids[i].sub_id, i < room ? lnv_scroll_row_id(99u + i) : 0xEEEEEEEEu);
                }
            }
            LNV_CHECK_OK(lnv_ui_semantic_action_ex(g.ui, id, LNV_SEM_ACTION_SELECT, NULL));
            LNV_CHECK(g.says.acted_row == 99u && g.says.acted == LNV_SEM_ACTION_SELECT);
            LNV_CHECK_EQ_INT(lnv_ui_semantic_action_ex(g.ui, id, LNV_SEM_ACTION_CLICK, NULL), LNV_ERR_UNSUPPORTED);
            /* gone from the view */
            LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 9000.0, false));
            LNV_CHECK_EQ_INT(lnv_ui_semantic_action_ex(g.ui, id, LNV_SEM_ACTION_SELECT, NULL), LNV_ERR_NOT_FOUND);
            rw_settle_(&g);
            LNV_CHECK_EQ_U64(g.focus.sub_id, 0u);
            LNV_CHECK(rw_reader_(&g, cls, "the caret out of view"));
            /* rows beyond 2^32 have no position, and numbers come round again */
            LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 4294967290.0 * 20.0, false));
            rw_settle_(&g);
            LNV_CHECK(rw_reader_(&g, cls, "at 2^32"));
            LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, (double)(0x7FFFFFFFu - 4u) * 20.0, false));
            rw_settle_(&g);
            LNV_CHECK(rw_reader_(&g, cls, "where the numbers begin anew"));
            g.says.row_result = LNV_ERR_NOT_FOUND; /* what the class says counts */
            s = rw_at_(&g);
            info = lnv_semantic_info_init();
            LNV_CHECK_EQ_INT(lnv_ui_semantic_info(g.ui, lnv_semantic_id_virtual(g.node, lnv_scroll_row_id(s.first_row)), &info), LNV_ERR_NOT_FOUND);
            g.says.row_result = LNV_OK;
            /* few rows: below them is the widget */
            g.says.c.row_count = 3u;
            rw_again_(&g);
            rw_settle_(&g);
            LNV_CHECK(rw_reader_(&g, cls, "few"));
            id = lnv_ui_semantic_hit_test(g.ui, lnv_vec2(100.0f, 100.0f));
            LNV_CHECK(id.node.id == g.node.id && id.sub_id == 0u);
            info = lnv_semantic_info_init();
            LNV_CHECK_OK(lnv_ui_semantic_info(g.ui, lnv_semantic_id_node(g.node), &info));
            LNV_CHECK_EQ_U64(info.row_count, 3u);
            /* disabled */
            LNV_CHECK_OK(lnv_node_set_bool(g.ui, g.node, LNV_PROP_ENABLED, false));
            rw_frame_(&g);
            info = lnv_semantic_info_init();
            LNV_CHECK_OK(lnv_ui_semantic_info(g.ui, lnv_semantic_id_virtual(g.node, 1u), &info));
            LNV_CHECK((info.base.states & LNV_SEM_STATE_DISABLED) != 0u);
        }
        LNV_CHECK_OK(lnv_ui_set_semantic_observer_v2(g.ui, NULL, NULL));
        rw_close_(&g);
    }
}

/* The cell of the class is found before the row under it, and its actions are its own. */
static void test_rows_own_parts(void)
{
    static RwRig_ g;
    LnvSemanticId id;
    LnvSemanticInfo info = lnv_semantic_info_init();
    LNV_REQUIRE(rw_open_(&g));
    g.says.cell = true;
    g.says.caret = 3u;
    rw_make_(&g, g.cells, 200.0f, 200.0f, 20.0, 1000u);
    LNV_CHECK_OK(lnv_node_focus(g.ui, g.node, LNV_FOCUS_PROGRAM));
    rw_settle_(&g);
    id = lnv_ui_semantic_hit_test(g.ui, lnv_vec2(35.0f, 70.0f));
    LNV_CHECK(id.node.id == g.node.id && id.sub_id == RW_CELL);
    LNV_CHECK_OK(lnv_ui_semantic_info(g.ui, id, &info));
    LNV_CHECK(strcmp(info.base.name, "cell") == 0);
    LNV_CHECK_OK(lnv_ui_semantic_action_ex(g.ui, id, LNV_SEM_ACTION_CLICK, NULL));
    LNV_CHECK(g.says.acted == LNV_SEM_ACTION_CLICK && g.says.acted_row == RW_NONE);
    LNV_CHECK_EQ_INT(lnv_ui_semantic_action_ex(g.ui, id, LNV_SEM_ACTION_SCROLL_INTO_VIEW, NULL), LNV_ERR_UNSUPPORTED); /* nobody said so */
    id = lnv_ui_semantic_hit_test(g.ui, lnv_vec2(45.0f, 70.0f));
    LNV_CHECK_EQ_U64(id.sub_id, lnv_scroll_row_id(3u));
    /* out of view: `semantic_focused_sub_id` says the cell all the same, and nobody believes it */
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 500.0, false));
    LNV_CHECK_EQ_U64(lnv_ui_semantic_focused(g.ui).sub_id, 0u);
    /* no cell: the focus is on the row */
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 0.0, false));
    g.says.cell = false;
    LNV_CHECK_EQ_U64(lnv_ui_semantic_focused(g.ui).sub_id, lnv_scroll_row_id(3u));
    /* an editor over a row: a reader finds the editor, and beside it the rows */
    LNV_CHECK_OK(lnv_node_create(g.ui, LNV_WIDGET_TEXT_FIELD, &g.says.child));
    LNV_CHECK_OK(lnv_node_append(g.ui, g.node, g.says.child));
    rw_again_(&g);
    id = lnv_ui_semantic_hit_test(g.ui, lnv_vec2(100.0f, 50.0f));
    LNV_CHECK(id.node.id == g.says.child.id && id.sub_id == 0u);
    id = lnv_ui_semantic_hit_test(g.ui, lnv_vec2(100.0f, 90.0f));
    LNV_CHECK(id.node.id == g.node.id && id.sub_id == lnv_scroll_row_id(4u));
    LNV_CHECK_EQ_U64(lnv_ui_semantic_children_ex(g.ui, lnv_semantic_id_node(g.node), NULL, 0u), 11u);
    rw_close_(&g);
}

/* A reader hears that other rows are in view, whatever has brought them there, and nothing while nothing has changed. */
static void test_rows_reader_is_told(void)
{
    static RwRig_ g;
    uint32_t was;
    LNV_REQUIRE(rw_open_(&g));
    rw_make_(&g, g.rows, 200.0f, 200.0f, 20.0, 1000u);
    LNV_CHECK_OK(lnv_ui_set_semantic_observer_v2(g.ui, rw_heard_, &g));
    rw_settle_(&g);
    was = g.told;
    rw_again_(&g);
    rw_again_(&g);
    LNV_CHECK_EQ_U64(g.told, was);
    g.says.c.row_height = 25.0; /* 8 rows in place of 10 */
    rw_again_(&g);
    LNV_CHECK_EQ_U64(g.told, was + 1u);
    g.says.c.at_row = 500.0;
    rw_again_(&g);
    LNV_CHECK_EQ_U64(g.told, was + 2u);
    g.says.c.row_count = 2000u; /* nobody sees those */
    rw_again_(&g);
    LNV_CHECK_EQ_U64(g.told, was + 2u);
    g.says.c.row_count = 503u; /* the last ones of these are in view now */
    rw_again_(&g);
    LNV_CHECK_EQ_U64(g.told, was + 3u);
    g.says.c.row_count = 1000u;
    g.says.c.at_row = 500.0;
    rw_again_(&g);
    was = g.told;
    rw_size_(&g, 200.0f, 100.0f);
    rw_frame_(&g);
    LNV_CHECK_EQ_U64(g.told, was + 1u);
    /* a motion: only at its end */
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 100.0, true));
    rw_frame_(&g);
    rw_frame_(&g);
    rw_frame_(&g);
    LNV_CHECK_EQ_U64(g.told, was + 1u);
    rw_settle_(&g);
    LNV_CHECK_EQ_U64(g.told, was + 2u);
    rw_again_(&g); /* they are the same as when it came to rest */
    LNV_CHECK_EQ_U64(g.told, was + 2u);
    { /* each row goes with the widget */
        const LnvScrollState s = rw_at_(&g);
        uint32_t i;
        LNV_CHECK(s.first_row > 0u && s.rows_in_view > 0u && s.rows_in_view <= 8u);
        lnv_node_destroy(g.ui, g.node);
        rw_frame_(&g);
        LNV_CHECK_EQ_U64(g.gone_count, s.rows_in_view);
        for (i = 0u; i < s.rows_in_view; ++i) LNV_CHECK_EQ_U64(g.gone[i], lnv_scroll_row_id(s.first_row + i));
    }
    LNV_CHECK_OK(lnv_ui_set_semantic_observer_v2(g.ui, NULL, NULL));
    rw_close_(&g);
}

/* A row is where lnv_scroll_area_reveal_row was asked to put it, to the pixel, unless the content ends before that. */
static bool rw_shown_(const RwRig_ *g, uint64_t row, LnvListScrollAlign align, const char *when)
{
    const LnvScrollState s = rw_at_(g);
    const LnvRect at = lnv_scroll_row_rect(&s, row);
    const float px = 1.0f / g->scale;
    float above, below, off;
    LnvValue in;
    bool ok;
    LNV_CHECK_OK(lnv_node_get(g->ui, g->node, LNV_PROP_CONTENT_INSETS, &in));
    above = at.y - (s.view.y + in.u.thickness.top);
    below = s.view.y + s.view.h - in.u.thickness.bottom - (at.y + at.h);
    off = in.u.thickness.top + in.u.thickness.bottom > 0.0f ? px : 0.01f; /* insets need not be whole pixels */
    if (g->says.c.flags != 0u) off += 0.5f; /* what sticks to the end is there when it is half a DIP away */
    if (above + below < 0.0f) align = LNV_LIST_SCROLL_START; /* no room for all of it: its beginning */
    ok = above > -off && (below > -off || above + below < 0.0f);
    if (align == LNV_LIST_SCROLL_START) ok = ok && (above < off || s.pos_y == s.max_y);
    if (align == LNV_LIST_SCROLL_END) ok = ok && (below < off || s.pos_y == s.min_y);
    if (align == LNV_LIST_SCROLL_CENTER) ok = ok && (fabsf(above - below) < 2.0f * px || s.pos_y == s.min_y || s.pos_y == s.max_y);
    if (!ok) {
        printf("%s: row %llu, align %u: %g above it and %g below, position %g of %g to %g\n", when, (unsigned long long)row, (unsigned)align,
               (double)above, (double)below, s.pos_y, s.min_y, s.max_y);
        LNV_CHECK(false);
    }
    return ok;
}

static void test_rows_reveal(void)
{
    static const LnvListScrollAlign aligns[] = {LNV_LIST_SCROLL_NEAREST, LNV_LIST_SCROLL_START, LNV_LIST_SCROLL_CENTER, LNV_LIST_SCROLL_END};
    static const uint64_t rows[] = {68719476735u, 0u, 5u, 5000000000u, 5000000003u, 34359738367u, 68719476700u, 1u};
    static RwRig_ g;
    LnvScrollState s;
    size_t i, k;
    double x;
    LNV_REQUIRE(rw_open_(&g));
    g.scale = 1.5f;
    g.says.c.y = -77.0; /* the first row is not at 0 */
    rw_make_(&g, g.plain, 200.0f, 200.0f, 17.3, 68719476736u); /* 1 TB, 16 bytes in a row */
    g.says.c.width = 1000.0;
    rw_again_(&g);
    for (i = 0u; i < LNV_ARRAY_COUNT(rows); ++i) {
        for (k = 0u; k < LNV_ARRAY_COUNT(aligns); ++k) {
            LNV_CHECK_OK(lnv_scroll_area_reveal_row(g.ui, g.node, rows[i], NAN, 0.0, aligns[k], false));
            LNV_CHECK(rw_shown_(&g, rows[i], aligns[k], "reveal"));
        }
    }
    /* as far as needed, and not at all if it is in view */
    LNV_CHECK_OK(lnv_scroll_area_reveal_row(g.ui, g.node, 1000u, NAN, 0.0, LNV_LIST_SCROLL_START, false));
    s = rw_at_(&g);
    LNV_CHECK(s.first_row == 1000u && fabs(s.min_y * 1.5 + 115.0) < 1e-9);
    LNV_CHECK_OK(lnv_scroll_area_reveal_row(g.ui, g.node, 1003u, NAN, 0.0, LNV_LIST_SCROLL_NEAREST, false));
    LNV_CHECK(rw_at_(&g).pos_y == s.pos_y);
    /* beyond the last one is the last one */
    LNV_CHECK_OK(lnv_scroll_area_reveal_row(g.ui, g.node, UINT64_MAX, NAN, 0.0, LNV_LIST_SCROLL_NEAREST, false));
    s = rw_at_(&g);
    LNV_CHECK(s.pos_y == s.max_y && s.first_row + s.rows_in_view == 68719476736u);
    /* sideways only when asked, and then for a part of the row */
    LNV_CHECK_OK(lnv_scroll_area_reveal_row(g.ui, g.node, 7u, 600.0, 10.0, LNV_LIST_SCROLL_NEAREST, false));
    x = rw_at_(&g).pos_x;
    LNV_CHECK(x > 400.0 && x <= 600.0);
    LNV_CHECK(rw_shown_(&g, 7u, LNV_LIST_SCROLL_NEAREST, "both ways"));
    LNV_CHECK_OK(lnv_scroll_area_reveal_row(g.ui, g.node, 9000u, NAN, 0.0, LNV_LIST_SCROLL_CENTER, true));
    rw_settle_(&g);
    LNV_CHECK(rw_at_(&g).pos_x == x && rw_shown_(&g, 9000u, LNV_LIST_SCROLL_CENTER, "with a motion"));
    /* what cannot be */
    LNV_CHECK_EQ_INT(lnv_scroll_area_reveal_row(g.ui, g.node, 1u, 0.0, -1.0, LNV_LIST_SCROLL_NEAREST, false), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_reveal_row(g.ui, g.node, 1u, NAN, 0.0, LNV_LIST_SCROLL_END + 1u, false), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_reveal_row(g.ui, lnv_ui_root(g.ui), 1u, NAN, 0.0, LNV_LIST_SCROLL_NEAREST, false),
                     LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_scroll_area_reveal_row(NULL, g.node, 1u, NAN, 0.0, LNV_LIST_SCROLL_NEAREST, false), LNV_ERR_INVALID_ARGUMENT);
    s = rw_at_(&g);
    g.says.ask = true;
    rw_again_(&g);
    g.says.ask = false;
    LNV_CHECK_EQ_INT(g.says.asked, LNV_ERR_PRECONDITION);
    LNV_CHECK(rw_at_(&g).pos_y == s.pos_y);
    g.says.c.row_height = 0.0;
    g.says.c.height = 5000.0;
    rw_again_(&g);
    LNV_CHECK_EQ_INT(lnv_scroll_area_reveal_row(g.ui, g.node, 1u, NAN, 0.0, LNV_LIST_SCROLL_NEAREST, false), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(strstr(lnv_context_last_error(g.ctx), "rows") != NULL);
    lnv_node_destroy(g.ui, g.node);
    LNV_CHECK_EQ_INT(lnv_scroll_area_reveal_row(g.ui, g.node, 1u, NAN, 0.0, LNV_LIST_SCROLL_NEAREST, false), LNV_ERR_STALE_HANDLE);
    rw_close_(&g);
}

/* Before there are rows it is kept: "go to line n" can be said before the first layout, before there is a font, and before there is
 * something to show. */
static void test_rows_reveal_early(void)
{
    int how;
    for (how = 0; how < 8; ++how) {
        static RwRig_ g;
        LnvScrollState s;
        const bool late_height = (how & 1) != 0, late_count = (how & 2) != 0;
        LNV_REQUIRE(rw_open_(&g));
        g.scale = 1.25f;
        g.says.twice = (how & 4) != 0;
        g_rw_says = &g.says;
        LNV_CHECK_OK(lnv_node_create(g.ui, g.plain, &g.node));
        rw_size_(&g, 200.0f, 200.0f);
        LNV_CHECK_OK(lnv_scroll_area_reveal_row(g.ui, g.node, 500u, 300.0, 5.0, LNV_LIST_SCROLL_CENTER, true));
        LNV_CHECK_EQ_INT(lnv_scroll_area_reveal_row(g.ui, g.node, 5u, 300.0, -5.0, LNV_LIST_SCROLL_CENTER, true), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_scroll_area_reveal_row(g.ui, g.node, 5u, 300.0, 5.0, LNV_LIST_SCROLL_END + 1u, true), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_OK(lnv_node_append(g.ui, lnv_ui_root(g.ui), g.node));
        g.says.c.width = 1000.0;
        g.says.c.flags = LNV_SCROLL_STICK_BOTTOM; /* that is asked for wins */
        g.says.c.row_height = late_height ? 0.0 : 21.0;
        g.says.c.row_count = late_count ? 0u : 1000u;
        rw_frame_(&g);
        if (late_height || late_count) {
            LNV_CHECK_EQ_U64(rw_at_(&g).rows_in_view, 0u);
            LNV_CHECK_OK(lnv_scroll_area_reveal_row(g.ui, g.node, 600u, 400.0, 5.0, LNV_LIST_SCROLL_CENTER, false)); /* no, there */
            rw_again_(&g);
            g.says.c.row_height = 21.0;
            g.says.c.row_count = 1000u;
            rw_again_(&g);
        }
        LNV_CHECK(rw_shown_(&g, late_height || late_count ? 600u : 500u, LNV_LIST_SCROLL_CENTER, "early"));
        s = rw_at_(&g);
        LNV_CHECK(fabs(s.pos_x - ((late_height || late_count ? 400.0 : 300.0) - 97.5)) <= 0.81); /* 5 DIP in the middle of 200 */
        LNV_CHECK_EQ_U64(g.says.scrolls, 0u);
        /* once: from now on it stays where the user goes */
        rw_wheel_(&g, 2.0f);
        rw_frame_(&g);
        rw_settle_(&g);
        {
            const double there = rw_at_(&g).pos_y;
            LNV_CHECK(there < s.pos_y);
            rw_again_(&g);
            rw_again_(&g);
            LNV_CHECK(rw_at_(&g).pos_y == there);
        }
        LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, 0.0, 0.0, false));
        rw_again_(&g);
        rw_again_(&g);
        LNV_CHECK(rw_at_(&g).pos_y == 0.0 && rw_at_(&g).pos_x == 0.0);
        rw_close_(&g);
    }
    /* the last row is higher than the view: its beginning, not its end */
    for (how = 0; how < 2; ++how) {
        static RwRig_ g;
        LNV_REQUIRE(rw_open_(&g));
        g_rw_says = &g.says;
        LNV_CHECK_OK(lnv_node_create(g.ui, g.plain, &g.node));
        rw_size_(&g, 200.0f, 200.0f);
        g.says.c.row_height = 300.0;
        g.says.c.row_count = 7u;
        LNV_CHECK_OK(lnv_node_append(g.ui, lnv_ui_root(g.ui), g.node));
        if (how == 1) rw_frame_(&g);
        LNV_CHECK_OK(lnv_scroll_area_reveal_row(g.ui, g.node, UINT64_MAX, NAN, 0.0, LNV_LIST_SCROLL_NEAREST, false));
        rw_frame_(&g);
        LNV_CHECK(rw_at_(&g).first_row == 6u && rw_at_(&g).first_row_y == rw_at_(&g).view.y);
        rw_close_(&g);
    }
    /* what is said later counts */
    for (how = 0; how < 3; ++how) {
        static RwRig_ g;
        LNV_REQUIRE(rw_open_(&g));
        g_rw_says = &g.says;
        LNV_CHECK_OK(lnv_node_create(g.ui, g.plain, &g.node));
        rw_size_(&g, 200.0f, 200.0f);
        LNV_CHECK_OK(lnv_node_append(g.ui, lnv_ui_root(g.ui), g.node));
        if (how != 1) rw_frame_(&g); /* no rows yet */
        LNV_CHECK_OK(lnv_scroll_area_reveal_row(g.ui, g.node, 500u, NAN, 0.0, LNV_LIST_SCROLL_START, false));
        if (how < 2) LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, how == 0 ? 0.0 : 40.0, false));
        else g.says.c.at_row = 3.0;
        g.says.c.row_height = 20.0;
        g.says.c.row_count = 1000u;
        rw_again_(&g);
        /* `at_row` is what the class shows when nobody has asked for anything */
        LNV_CHECK_EQ_U64(rw_at_(&g).first_row, how == 0 ? 0u : how == 1 ? 2u : 500u);
        rw_close_(&g);
    }
    { /* without a row that anybody has asked for, the first layout counts */
        static RwRig_ g;
        LNV_REQUIRE(rw_open_(&g));
        g_rw_says = &g.says;
        LNV_CHECK_OK(lnv_node_create(g.ui, g.plain, &g.node));
        rw_size_(&g, 200.0f, 200.0f);
        LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 40.0, false));
        g.says.c.at_row = 30.0;
        g.says.c.row_height = 20.0;
        g.says.c.row_count = 1000u;
        LNV_CHECK_OK(lnv_node_append(g.ui, lnv_ui_root(g.ui), g.node));
        rw_frame_(&g);
        LNV_CHECK_EQ_U64(rw_at_(&g).first_row, 30u);
        rw_close_(&g);
    }
    /* and sideways, each for itself */
    for (how = 0; how < 3; ++how) {
        static RwRig_ g;
        LNV_REQUIRE(rw_open_(&g));
        g_rw_says = &g.says;
        g.says.c.width = 1000.0;
        LNV_CHECK_OK(lnv_node_create(g.ui, g.plain, &g.node));
        rw_size_(&g, 200.0f, 200.0f);
        LNV_CHECK_OK(lnv_node_append(g.ui, lnv_ui_root(g.ui), g.node));
        if (how != 0) rw_frame_(&g);
        if (how == 1) LNV_CHECK_OK(lnv_scroll_area_reveal_row(g.ui, g.node, 500u, 300.0, 5.0, LNV_LIST_SCROLL_START, false));
        LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, 60.0, NAN, false));
        if (how == 2) { /* the user goes elsewhere before that */
            LnvEvent ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = LNV_EVENT_POINTER_WHEEL;
            ev.timestamp_ns = g.t;
            ev.u.pointer.x = ev.u.pointer.y = 50.0f;
            ev.u.pointer.wheel_x = 20.0f;
            ev.u.pointer.wheel_unit_dip = 48.0f;
            LNV_CHECK_OK(lnv_ui_push_event(g.ui, &ev));
            rw_frame_(&g);
            rw_settle_(&g);
            LNV_CHECK(rw_at_(&g).pos_x != 60.0);
        }
        {
            const double x = how == 2 ? rw_at_(&g).pos_x : 60.0;
            if (how != 1) LNV_CHECK_OK(lnv_scroll_area_reveal_row(g.ui, g.node, 500u, NAN, 0.0, LNV_LIST_SCROLL_START, false));
            if (how == 0) { /* that is there before the rows are */
                rw_frame_(&g);
                LNV_CHECK(rw_at_(&g).pos_x == 60.0);
            }
            g.says.c.row_height = 20.0;
            g.says.c.row_count = 1000u;
            rw_again_(&g);
            LNV_CHECK(rw_at_(&g).pos_x == x && rw_at_(&g).first_row == 500u);
        }
        rw_close_(&g);
    }
}

/* The callbacks for rows are of no use without a ScrollArea. */
/* The rows come while an event is handled, outside of layout: the row is shown at once, and that was it. */
static void test_rows_reveal_in_a_handler(void)
{
    static RwRig_ g;
    LnvScrollContent c;
    int how;
    for (how = 0; how < 4; ++how) {
        LnvSemanticId top;
        LNV_REQUIRE(rw_open_(&g));
        rw_make_(&g, g.rows, 200.0f, 190.0f, 18.0, 0u); /* ten rows and a half */
        LNV_CHECK_OK(lnv_scroll_area_reveal_row(g.ui, g.node, 500u, 300.0, 5.0, LNV_LIST_SCROLL_END, false));
        g.says.c.row_count = 1000u;
        g.says.c.width = 1000.0;
        c = g.says.c;
        c.area = g.says.area;
        LNV_CHECK_OK(lnv_scroll_area_set_content(g.ui, g.node, &c, NULL));
        LNV_CHECK(rw_shown_(&g, 500u, LNV_LIST_SCROLL_END, "in a handler"));
        LNV_CHECK(rw_at_(&g).pos_x == 105.0);
        switch (how) {
        case 0: /* the class says it again, with a place: that is news */
            c.at_row = 7.0;
            c.at_x = 3.0;
            LNV_CHECK_OK(lnv_scroll_area_set_content(g.ui, g.node, &c, NULL));
            LNV_CHECK(rw_at_(&g).pos_y == 126.0 && rw_at_(&g).pos_x == 3.0);
            rw_frame_(&g);
            LNV_CHECK(rw_at_(&g).pos_y == 126.0 && rw_at_(&g).pos_x == 3.0);
            break;
        case 1: /* a screen reader scrolls before the next frame: the row that is cut off at the top comes in, 8 of its 18 */
            top = lnv_semantic_id_virtual(g.node, lnv_scroll_row_id(rw_at_(&g).first_row));
            LNV_CHECK(rw_at_(&g).pos_y == 501.0 * 18.0 - 190.0 && rw_at_(&g).first_row == 490u);
            LNV_CHECK_OK(lnv_ui_semantic_action_ex(g.ui, top, LNV_SEM_ACTION_SCROLL_INTO_VIEW, NULL));
            LNV_CHECK(rw_at_(&g).pos_y == 490.0 * 18.0);
            rw_frame_(&g);
            LNV_CHECK(rw_at_(&g).pos_y == 490.0 * 18.0);
            break;
        case 2: /* the wheel */
            LNV_CHECK_OK(lnv_node_set_bool(g.ui, g.node, LNV_PROP_SMOOTH_SCROLL, false));
            rw_wheel_(&g, 1.0f);
            rw_frame_(&g);
            LNV_CHECK(rw_at_(&g).pos_y < 501.0 * 18.0 - 190.0 - 40.0);
            break;
        default: /* nobody: it stays */
            rw_frame_(&g);
            LNV_CHECK(rw_shown_(&g, 500u, LNV_LIST_SCROLL_END, "and in the next frame"));
            LNV_CHECK(rw_at_(&g).pos_x == 105.0);
            break;
        }
        rw_close_(&g);
    }
    /* Said before the first layout, the size may be another one then: it is shown there, too. */
    LNV_REQUIRE(rw_open_(&g));
    g_rw_says = &g.says;
    g.says.c.row_height = 18.0;
    g.says.c.row_count = 1000u;
    g.says.c.flags = LNV_SCROLL_STICK_BOTTOM;
    LNV_CHECK_OK(lnv_node_create(g.ui, g.plain, &g.node));
    rw_size_(&g, 200.0f, 190.0f);
    LNV_CHECK_OK(lnv_node_append(g.ui, lnv_ui_root(g.ui), g.node));
    LNV_CHECK_OK(lnv_scroll_area_reveal_row(g.ui, g.node, 500u, NAN, 0.0, LNV_LIST_SCROLL_END, false));
    c = g.says.c;
    c.area = lnv_rect(0.0f, 0.0f, 50.0f, 50.0f);
    LNV_CHECK_OK(lnv_scroll_area_set_content(g.ui, g.node, &c, NULL));
    LNV_CHECK(rw_shown_(&g, 500u, LNV_LIST_SCROLL_END, "before the first layout"));
    rw_frame_(&g);
    LNV_CHECK(rw_shown_(&g, 500u, LNV_LIST_SCROLL_END, "in the first layout"));
    rw_close_(&g);
}

/* More rows than a double can tell apart, and a view that is higher than anybody can want. */
static void test_rows_no_end(void)
{
    static const uint64_t counts[] = {UINT64_MAX, UINT64_MAX - 5000u, 1ull << 63};
    static RwRig_ g;
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(counts); ++i) {
        LnvScrollState s;
        uint64_t row = 0u;
        LNV_REQUIRE(rw_open_(&g));
        rw_make_(&g, g.plain, 200.0f, 200.0f, 1.0, counts[i]);
        LNV_CHECK_OK(lnv_scroll_area_reveal_row(g.ui, g.node, UINT64_MAX, NAN, 0.0, LNV_LIST_SCROLL_END, false));
        s = rw_at_(&g);
        LNV_CHECK_EQ_U64(s.row_count, counts[i]);
        LNV_CHECK(s.first_row < counts[i] && counts[i] - s.first_row <= 8192u && s.rows_in_view <= 200u);
        (void)lnv_scroll_row_at(&s, 199.0f, &row);
        LNV_CHECK(row < counts[i]);
        LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 0.0, false));
        s = rw_at_(&g);
        LNV_CHECK(s.first_row == 0u && s.rows_in_view == 200u);
        g.says.c.area = lnv_rect(0.0f, 0.0f, 200.0f, 1e11f);
        rw_again_(&g);
        s = rw_at_(&g);
        LNV_CHECK(s.first_row == 0u && s.rows_in_view == 0x7FFFFFFFu); /* as many as there are numbers for parts */
        rw_close_(&g);
    }
}

/* What is right of the view is the scroll bar, and no row. */
static void test_rows_reader_and_the_bar(void)
{
    static RwRig_ g;
    LnvScrollState s;
    LnvSemanticId id;
    LNV_REQUIRE(rw_open_(&g));
    rw_make_(&g, g.rows, 200.0f, 200.0f, 20.0, 1000u);
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_VISIBILITY, LNV_PROP_SCROLL_BAR_VISIBILITY_AUTO));
    LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_STYLE, LNV_PROP_SCROLL_BAR_STYLE_CLASSIC));
    rw_again_(&g);
    s = rw_at_(&g);
    LNV_CHECK(s.view.w < 200.0f);
    id = lnv_ui_semantic_hit_test(g.ui, lnv_vec2(s.view.w - 1.0f, 70.0f));
    LNV_CHECK(lnv_semantic_id_equal(id, lnv_semantic_id_virtual(g.node, lnv_scroll_row_id(3u))));
    id = lnv_ui_semantic_hit_test(g.ui, lnv_vec2(s.view.w + 1.0f, 70.0f));
    LNV_CHECK(lnv_semantic_id_equal(id, lnv_semantic_id_node(g.node)));
    rw_close_(&g);
}

/* While the UI asks an application for something nothing changes, not even in the arrange of the widget itself. */
static void test_rows_read_only(void)
{
    static RwRig_ g;
    LNV_REQUIRE(rw_open_(&g));
    g.says.read_only = true;
    rw_make_(&g, g.plain, 200.0f, 200.0f, 20.0, 1000u);
    LNV_CHECK_EQ_U64(rw_at_(&g).row_count, 1000u);
    rw_close_(&g);
}

/* The widget destroys itself in semantic_row_action and leaves the rest to ScrollArea: there is nothing left to scroll. */
static void test_rows_gone_in_the_action(void)
{
    static RwRig_ g;
    LnvSemanticId id;
    LNV_REQUIRE(rw_open_(&g));
    rw_make_(&g, g.rows, 200.0f, 200.0f, 18.0, 1000u);
    LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, 905.0, false));
    id = lnv_semantic_id_virtual(g.node, lnv_scroll_row_id(rw_at_(&g).first_row));
    rw_frame_(&g);
    g.says.scrolls = 0u;
    g.says.destroy = true;
    LNV_CHECK_EQ_INT(lnv_ui_semantic_action_ex(g.ui, id, LNV_SEM_ACTION_SCROLL_INTO_VIEW, NULL), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_U64(g.says.acted, LNV_SEM_ACTION_SCROLL_INTO_VIEW);
    LNV_CHECK_EQ_U64(g.says.scrolls, 0u);
    rw_frame_(&g);
    rw_close_(&g);
}

static void test_rows_need_an_area(void)
{
    static LnvWidgetCallbacks cb;
    static RwRig_ g;
    LnvWidgetClassDesc d = lnv_widget_class_desc_default();
    LNV_REQUIRE(rw_open_(&g));
    cb = lnv_widget_callbacks_init();
    cb.semantic_row = rw_row_;
    d.name = "RwLost";
    d.callbacks = &cb;
    LNV_CHECK_EQ_INT(lnv_ui_register_widget(g.ui, &d, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(strstr(lnv_context_last_error(g.ctx), "ScrollArea") != NULL);
    d.base = "ListView";
    d.flags = LNV_WIDGET_CLASS_EXTENDS_BASE;
    LNV_CHECK_EQ_INT(lnv_ui_register_widget(g.ui, &d, NULL), LNV_ERR_INVALID_ARGUMENT);
    d.base = "ScrollArea";
    d.flags = 0u;
    LNV_CHECK_OK(lnv_ui_register_widget(g.ui, &d, NULL));
    /* the base may be there already: no reason to complain */
    (void)snprintf(g.says.name, sizeof(g.says.name), "%s", lnv_context_last_error(g.ctx));
    LNV_CHECK_EQ_INT(lnv_ui_register_widget_scroll_area(g.ui), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK(strncmp(lnv_context_last_error(g.ctx), g.says.name, sizeof(g.says.name) - 1u) == 0);
    rw_close_(&g);
}

/* ==== Anything =============================================================================== */

#ifndef RW_SEEDS
#define RW_SEEDS 30
#endif

static uint32_t g_rw_seed;

static uint32_t rw_rnd_(uint32_t below)
{
    g_rw_seed = g_rw_seed * 1664525u + 1013904223u;
    return (g_rw_seed >> 8) % below;
}

static uint32_t rw_list_(RwRig_ *g, uint32_t *out_ids)
{
    LnvSemanticId ids[RW_MOST];
    const uint32_t n = lnv_ui_semantic_children_ex(g->ui, lnv_semantic_id_node(g->node), ids, RW_MOST);
    uint32_t i;
    for (i = 0u; i < n && i < RW_MOST; ++i) out_ids[i] = ids[i].sub_id;
    return n;
}

/* Whatever happens in whatever order: rows and parts are as the definition says, the row at the top stays there when only the height
 * of the rows has changed, and a reader that listens has heard of every change of its parts. */
static void test_rows_anything(void)
{
    static const float scales[] = {1.0f, 1.25f, 1.5f, 1.75f, 2.0f};
    static RwRig_ g;
    int seed, step;
    for (seed = 1; seed <= RW_SEEDS; ++seed) {
        uint32_t ids[2][RW_MOST], n[2] = {0u, 0u}, told = 0u;
        LnvWidgetClassId cls;
        bool ok = true;
        g_rw_seed = (uint32_t)seed * 7919u;
        LNV_REQUIRE(rw_open_(&g));
        cls = rw_rnd_(4u) == 0u ? g.plain : rw_rnd_(3u) == 0u ? g.rows : rw_rnd_(2u) == 0u ? g.cells : g.kid;
        g.says.left = (float)(rw_rnd_(3u) * 20u);
        rw_make_(&g, cls, 200.0f, 200.0f, 20.0, 1000u);
        { /* not at the corner of the window */
            LnvValue v;
            memset(&v, 0, sizeof(v));
            v.type = LNV_VALUE_THICKNESS;
            v.u.thickness = lnv_thickness((float)(seed % 3) * 7.0f, (float)(seed % 4) * 5.0f, 0.0f, 0.0f);
            LNV_CHECK_OK(lnv_node_set(g.ui, g.node, LNV_PROP_MARGIN, &v));
        }
        LNV_CHECK_OK(lnv_ui_set_semantic_observer_v2(g.ui, rw_heard_, &g));
        LNV_CHECK_OK(lnv_node_focus(g.ui, g.node, LNV_FOCUS_PROGRAM));
        rw_settle_(&g);
        n[0] = rw_list_(&g, ids[0]);
        told = g.told;
        for (step = 0; step < 200 && ok; ++step) {
            LnvScrollState was = rw_at_(&g);
            bool same_row = false, shown = false;
            uint64_t to_row = 0u;
            LnvListScrollAlign align = LNV_LIST_SCROLL_NEAREST;
            LnvValue v;
            char when[64];
            const uint32_t what = rw_rnd_(18u);
            /* Not in the arguments of a call: each compiler has its own order there, and a seed would be another one for each. */
            const uint32_t place = rw_rnd_(30000u), some = rw_rnd_(300u), few = rw_rnd_(20u);
            const bool yes = rw_rnd_(2u) != 0u, both = rw_rnd_(2u) != 0u;
            memset(&v, 0, sizeof(v));
            switch (what) {
            case 0: rw_wheel_(&g, (float)rw_rnd_(9u) - 4.0f); break;
            case 1: LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, (double)place - 100.0, yes)); break;
            case 2: LNV_CHECK_OK(lnv_scroll_area_scroll_to(g.ui, g.node, NAN, both ? INFINITY : 0.0, yes)); break;
            case 3: case 4:
                rw_settle_(&g);
                was = rw_at_(&g);
                g.says.c.row_height = 12.0 + (double)rw_rnd_(400u) * 0.1;
                same_row = true;
                break;
            case 5:
                rw_settle_(&g);
                was = rw_at_(&g);
                g.scale = scales[rw_rnd_(5u)];
                same_row = true;
                break;
            case 6: g.says.c.row_count = rw_rnd_(4u) == 0u ? rw_rnd_(8u) : rw_rnd_(3u) == 0u ? 5000000000u : 1u + rw_rnd_(3000u); break;
            case 7: g.says.c.at_row = (double)rw_rnd_(3000u) * 0.5; break;
            case 8: g.says.c.at_y = (double)rw_rnd_(30000u); break;
            case 9: g.says.c.y = (double)rw_rnd_(4000u) * 0.25 - 500.0; break;
            case 10: rw_size_(&g, 100.0f + (float)(place % 200u), (float)some); break;
            case 11:
                v.type = LNV_VALUE_THICKNESS;
                v.u.thickness = lnv_thickness(0.0f, (float)(some % 50u), 0.0f, (float)few);
                LNV_CHECK_OK(lnv_node_set(g.ui, g.node, LNV_PROP_CONTENT_INSETS, &v));
                break;
            case 12: case 13:
                g.says.caret = rw_rnd_(4u) == 0u ? RW_NONE : was.first_row + (uint64_t)rw_rnd_(14u);
                g.says.cell = (cls == g.cells || cls == g.kid) && g.says.caret != RW_NONE && rw_rnd_(2u) != 0u;
                lnv_node_semantics_changed(g.ui, g.node, 0u, LNV_SEM_CHANGE_STRUCTURE); /* the cell */
                break;
            case 16: case 17:
                to_row = (uint64_t)(place % 3500u) + (was.row_count > 4000u && both ? was.row_count - 2000u : 0u);
                align = (LnvListScrollAlign)rw_rnd_(4u);
                LNV_CHECK_OK(lnv_scroll_area_reveal_row(g.ui, g.node, to_row, NAN, 0.0, align, yes));
                if (to_row >= was.row_count) to_row = was.row_count - 1u;
                shown = was.row_count > 0u && (double)was.view.h >= was.row_height;
                break;
            case 14: g.says.c.flags = rw_rnd_(2u) != 0u ? LNV_SCROLL_STICK_BOTTOM : 0u; break;
            default: LNV_CHECK_OK(lnv_node_set_enum(g.ui, g.node, LNV_PROP_SCROLL_BAR_STYLE, rw_rnd_(3u))); break;
            }
            if (g.says.caret != RW_NONE && g.says.caret >= g.says.c.row_count) {
                g.says.caret = RW_NONE;
                g.says.cell = false;
                lnv_node_semantics_changed(g.ui, g.node, 0u, LNV_SEM_CHANGE_STRUCTURE);
            }
            rw_again_(&g);
            if (rw_rnd_(3u) == 0u || same_row || shown) rw_settle_(&g);
            (void)snprintf(when, sizeof(when), "seed %d, step %d, what %u", seed, step, (unsigned)what);
            ok = rw_sound_(&g, when) && rw_reader_(&g, cls, when);
            if (ok && same_row && was.rows_in_view > 0u && (g.says.c.flags & LNV_SCROLL_STICK_BOTTOM) == 0u) {
                /* The row at the position, unless the content ends before that can be at the top. */
                const LnvScrollState now = rw_at_(&g);
                const double before = (was.pos_y - was.min_y) / was.row_height, after = (now.pos_y - now.min_y) / now.row_height;
                if (now.pos_y < now.max_y && fabs(before - after) > 0.01) {
                    printf("%s: row %.4f was at the top, and now it is %.4f\n", when, before, after);
                    LNV_CHECK(false);
                    ok = false;
                }
            }
            if (ok && shown) ok = rw_shown_(&g, to_row, align, when);
            /* when it is at rest, all has been told */
            if (ok && rw_rnd_(2u) == 0u) {
                rw_settle_(&g);
                n[1] = rw_list_(&g, ids[1]);
                if ((n[0] != n[1] || memcmp(ids[0], ids[1], n[1] * sizeof(uint32_t)) != 0) && g.told == told) {
                    printf("%s: other parts, and nobody has heard of it\n", when);
                    LNV_CHECK(false);
                    ok = false;
                }
                n[0] = n[1];
                memcpy(ids[0], ids[1], sizeof(ids[0]));
                told = g.told;
            }
        }
        LNV_CHECK_OK(lnv_ui_set_semantic_observer_v2(g.ui, NULL, NULL));
        rw_close_(&g);
        if (!ok) return;
    }
}

LNV_TEST_SUITE(ui_rows) = {
    {"ui.rows.whole_pixels", test_rows_whole_pixels},
    {"ui.rows.first_row_stays", test_rows_first_row_stays},
    {"ui.rows.ends_stay", test_rows_ends_stay},
    {"ui.rows.forget_the_oldest", test_rows_forget_the_oldest},
    {"ui.rows.other_pixels", test_rows_other_pixels},
    {"ui.rows.leave_the_end", test_rows_leave_the_end},
    {"ui.rows.far", test_rows_far},
    {"ui.rows.beyond_pixels", test_rows_beyond_pixels},
    {"ui.rows.motion", test_rows_motion},
    {"ui.rows.insets_and_pull", test_rows_insets_and_pull},
    {"ui.rows.row_at", test_rows_row_at},
    {"ui.rows.arguments", test_rows_arguments},
    {"ui.rows.row_height_limit", test_rows_row_height_limit},
    {"ui.rows.at", test_rows_at},
    {"ui.rows.at_and_motions", test_rows_at_and_motions},
    {"ui.rows.area_on_pixels", test_rows_area_on_pixels},
    {"ui.rows.look", test_rows_look},
    {"ui.rows.bar_width", test_rows_bar_width},
    {"ui.rows.reader", test_rows_reader},
    {"ui.rows.own_parts", test_rows_own_parts},
    {"ui.rows.reader_is_told", test_rows_reader_is_told},
    {"ui.rows.reveal", test_rows_reveal},
    {"ui.rows.reveal_early", test_rows_reveal_early},
    {"ui.rows.reveal_in_a_handler", test_rows_reveal_in_a_handler},
    {"ui.rows.no_end", test_rows_no_end},
    {"ui.rows.reader_and_the_bar", test_rows_reader_and_the_bar},
    {"ui.rows.read_only", test_rows_read_only},
    {"ui.rows.gone_in_the_action", test_rows_gone_in_the_action},
    {"ui.rows.need_an_area", test_rows_need_an_area},
    {"ui.rows.anything", test_rows_anything},
};
LNV_TEST_SUITE_COUNT(ui_rows);
