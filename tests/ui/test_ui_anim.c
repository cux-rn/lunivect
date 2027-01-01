/*
 * Lunivect UI tests - what a property shows when the handle of its animation is destroyed, sought or cancelled
 * (RFC-0011 §4.4, KI-2009).
 * SPDX-License-Identifier: MIT
 */
#include "ui_internal.h"
#include "lnv_test.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* ==== Fixture ================================================================================= */

enum { UA_NOTHING, UA_DESTROY, UA_DESTROY_NODE, UA_ANIMATE, UA_PLAY, UA_SEEK_RO, UA_FINISH_RO, UA_CANCEL_RO, UA_FINISH_CANCEL_RO };
enum { UA_IN_CHANGED, UA_IN_COMPLETE, UA_IN_CANCEL, UA_IN_MEASURE };

typedef struct AnimUi {
    LnvTrackingAllocator tracker;
    LnvContext *ctx;
    LnvUi *ui;
    LnvAnimDriver *driver;
    LnvNode node;       /* a "Probe", 100 x 60, opacity 1 */
    int64_t now;
    int completed, cancelled;
    /* of property_changed */
    int told;
    float told_opacity;
    int told_lists;     /* of the shadows or the filters */
    /* what a callback does, once, and which one */
    int act, act_in, act_after;
    int64_t seek_ns;
    int act_on_complete;
    LnvAnim victim;
} AnimUi;

static AnimUi *uat_f; /* for the callbacks of the widget */

static void uat_act(AnimUi *f, int in)
{
    const int act = f->act;
    LnvAnimDesc d;
    if (f->act_in != in || f->act_after-- > 0) return;
    f->act = UA_NOTHING;
    switch (act) {
    case UA_DESTROY: lnv_anim_destroy(f->driver, f->victim); break;
    case UA_DESTROY_NODE: lnv_node_destroy(f->ui, f->node); break;
    case UA_PLAY: LNV_CHECK_OK(lnv_anim_play(f->driver, f->victim)); break;
    case UA_SEEK_RO: LNV_CHECK_OK(lnv_anim_seek(f->driver, f->victim, f->seek_ns)); break;
    case UA_FINISH_RO: LNV_CHECK_OK(lnv_anim_finish(f->driver, f->victim)); break;
    case UA_CANCEL_RO: LNV_CHECK_OK(lnv_anim_cancel(f->driver, f->victim)); break;
    case UA_FINISH_CANCEL_RO:
        LNV_CHECK_OK(lnv_anim_finish(f->driver, f->victim));
        LNV_CHECK_OK(lnv_anim_cancel(f->driver, f->victim));
        break;
    case UA_ANIMATE:
        d = lnv_anim_desc_default();
        d.from = lnv_anim_value_f32(0.25f);
        d.to = lnv_anim_value_f32(0.25f);
        d.duration_ns = 1000000000LL;
        LNV_CHECK_OK(lnv_node_animate(f->ui, f->node, LNV_PROP_OPACITY, &d, NULL));
        break;
    default: break;
    }
}

static void uat_changed(const LnvWidgetSelf *self, LnvPropId prop)
{
    AnimUi *f = uat_f;
    if (f == NULL || self->node.id != f->node.id) return;
    if (prop == LNV_PROP_BOX_SHADOW || prop == LNV_PROP_FILTER) f->told_lists++;
    if (prop != LNV_PROP_OPACITY) return;
    f->told++;
    f->told_opacity = lnv_node_get_float(self->ui, self->node, prop);
    uat_act(f, UA_IN_CHANGED);
}

static LnvMeasureResult uat_measure(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvMeasureResult m;
    LNV_UNUSED(self);
    LNV_UNUSED(c);
    if (uat_f != NULL) uat_act(uat_f, UA_IN_MEASURE);
    m.size = lnv_vec2(10.0f, 10.0f);
    m.baseline = NAN;
    return m;
}

static bool uat_open(AnimUi *f)
{
    static LnvWidgetCallbacks cb;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvWidgetClassDesc wd;
    LnvWidgetClassId id = 0u;
    memset(f, 0, sizeof(*f));
    uat_f = NULL;
    lnv_tracking_allocator_init(&f->tracker, lnv_default_allocator());
    cd.allocator = &f->tracker.iface;
    cb = lnv_widget_callbacks_init();
    cb.property_changed = uat_changed;
    cb.measure = uat_measure;
    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.name = "Probe";
    wd.base = "Control";
    wd.callbacks = &cb;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK || lnv_ui_create(f->ctx, NULL, &f->ui) != LNV_OK ||
        lnv_ui_register_builtin_widgets(f->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC) != LNV_OK ||
        lnv_ui_register_widget(f->ui, &wd, &id) != LNV_OK || lnv_node_create(f->ui, id, &f->node) != LNV_OK ||
        lnv_node_append(f->ui, lnv_ui_root(f->ui), f->node) != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "fixture");
        return false;
    }
    f->driver = lnv_ui_anim_driver(f->ui);
    LNV_CHECK_OK(lnv_node_set_length(f->ui, f->node, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f->ui, f->node, LNV_PROP_HEIGHT, lnv_length_dp(60.0f)));
    uat_f = f;
    return true;
}

static void uat_close(AnimUi *f)
{
    LnvAllocStats st;
    uat_f = NULL;
    lnv_ui_destroy(f->ui);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(f->ctx), 0u);
    lnv_context_destroy(f->ctx);
    lnv_tracking_allocator_stats(&f->tracker, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&f->tracker);
}

static void uat_step(AnimUi *f, int64_t ms)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    f->now += ms * 1000000LL;
    fi.width = 400.0f;
    fi.height = 300.0f;
    fi.time_ns = f->now;
    LNV_CHECK_OK(lnv_ui_begin_frame(f->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(f->ui));
}

static void uat_on_complete(const LnvAnimCallbackInfo *info, void *user)
{
    AnimUi *f = (AnimUi *)user;
    LNV_UNUSED(info);
    f->completed++;
    if (f->act_on_complete == UA_PLAY) {
        f->act_on_complete = UA_NOTHING;
        LNV_CHECK_OK(lnv_anim_play(f->driver, f->victim));
    }
    uat_act(f, UA_IN_COMPLETE);
}

static void uat_on_cancel(const LnvAnimCallbackInfo *info, void *user)
{
    AnimUi *f = (AnimUi *)user;
    LNV_UNUSED(info);
    f->cancelled++;
    uat_act(f, UA_IN_CANCEL);
}

/* From 0.8 to 0.2 in 100 ms. */
static LnvAnimDesc uat_desc(AnimUi *f)
{
    LnvAnimDesc d = lnv_anim_desc_default();
    d.from = lnv_anim_value_f32(0.8f);
    d.to = lnv_anim_value_f32(0.2f);
    d.duration_ns = 100 * LNV_NS_PER_MS;
    d.on_complete = uat_on_complete;
    d.on_cancel = uat_on_cancel;
    d.user = f;
    return d;
}

static float uat_opacity(const AnimUi *f) { return lnv_node_get_float(f->ui, f->node, LNV_PROP_OPACITY); }

static void uat_shows(const AnimUi *f, float want, LnvValueSource source, int what, int line)
{
    if (fabsf(uat_opacity(f) - want) > 1e-4f) {
        lnv_test_failf(__FILE__, line, "case %d: the opacity is %g, not %g", what, (double)uat_opacity(f), (double)want);
    }
    if (lnv_node_value_source(f->ui, f->node, LNV_PROP_OPACITY) != source) {
        lnv_test_failf(__FILE__, line, "case %d: the value comes from %u", what,
                       (unsigned)lnv_node_value_source(f->ui, f->node, LNV_PROP_OPACITY));
    }
}
#define UAT_BASE(f, what) uat_shows((f), 1.0f, LNV_SOURCE_LOCAL, (what), __LINE__)
#define UAT_ANIM(f, want, what) uat_shows((f), (want), LNV_SOURCE_ANIMATION, (what), __LINE__)

typedef struct UatEvents {
    int count;
    float old_value, new_value;
} UatEvents;

static void uat_on_event(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    UatEvents *e = (UatEvents *)user;
    const LnvValueChangedEventArgs *a = (const LnvValueChangedEventArgs *)ev->args;
    LNV_UNUSED(ui);
    if (a->property != LNV_PROP_OPACITY) return;
    e->count++;
    e->old_value = a->old_value.u.f;
    e->new_value = a->new_value.u.f;
}

/* A theme that moves the opacity of a Probe in 100 ms to 0.5 when it is checked, and back to 1. */
static void uat_theme(AnimUi *f)
{
    LnvStyleSetter s[2];
    LnvStyleRule rules[2];
    LnvThemeDesc td = lnv_theme_desc_default();
    LnvTheme *th = NULL;
    memset(s, 0, sizeof(s));
    memset(rules, 0, sizeof(rules));
    s[0].property = s[1].property = "opacity";
    s[0].value = lnv_value_float(1.0f);
    s[1].value = lnv_value_float(0.5f);
    s[0].transition_ns = s[1].transition_ns = 100 * LNV_NS_PER_MS;
    s[0].transition_easing = s[1].transition_easing = lnv_easing_preset(LNV_EASE_LINEAR);
    rules[0].widget = rules[1].widget = "Probe";
    rules[1].states = LNV_STATE_CHECKED;
    rules[0].setters = &s[0];
    rules[1].setters = &s[1];
    rules[0].setter_count = rules[1].setter_count = 1u;
    td.rules = rules;
    td.rule_count = 2u;
    LNV_CHECK_OK(lnv_theme_create(f->ctx, &td, &th));
    LNV_CHECK_OK(lnv_ui_set_theme(f->ui, th));
    lnv_theme_release(th);
}

/* ==== The handle is destroyed ================================================================= */

/* Whatever the animation is at, the property has its own value again as soon as the handle is gone. */
static void test_destroy(void)
{
    static const float k_before[8] = {0.5f, 0.8f, 0.5f, 0.8f, 0.2f, 0.2f, 0.5f, 0.5f};
    int what;
    for (what = 0; what < 8; ++what) {
        AnimUi f;
        LnvAnimDesc d;
        LnvAnim h = {0u};
        UatEvents seen;
        int told;
        LNV_REQUIRE(uat_open(&f));
        d = uat_desc(&f);
        memset(&seen, 0, sizeof(seen));
        LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_OPACITY, 1.0f));
        uat_step(&f, 16);
        LNV_CHECK_OK(lnv_node_on(f.ui, f.node, LNV_UI_EVENT_PROPERTY_CHANGED, LNV_ROUTING_DIRECT, uat_on_event, &seen, NULL));
        if (what == 3) {
            d.delay_ns = 1000 * LNV_NS_PER_MS;
            d.fill_mode = LNV_ANIM_FILL_BACKWARDS;
        }
        if (what == 4) d.fill_mode = LNV_ANIM_FILL_FORWARDS;
        if (what == 5) d.fill_mode = LNV_ANIM_FILL_BOTH;
        if (what == 6) d.flags = LNV_ANIM_AUTO_DESTROY;
        if (what == 7) d.repeat_count = LNV_ANIM_REPEAT_INFINITE;
        LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &h));
        if (what != 1) uat_step(&f, 0);
        if (what == 4 || what == 5) uat_step(&f, 200);
        else if (what != 1) uat_step(&f, 50);
        if (what == 2) LNV_CHECK_OK(lnv_anim_pause(f.driver, h));
        UAT_ANIM(&f, k_before[what], what);
        LNV_CHECK_EQ_INT(f.completed, what == 4 || what == 5 ? 1 : 0);

        told = f.told;
        seen.count = 0;
        lnv_anim_destroy(f.driver, h);
        UAT_BASE(&f, what);
        LNV_CHECK_EQ_INT(f.told, told + 1);
        LNV_CHECK_NEAR(f.told_opacity, 1.0f, 0.0f);
        LNV_CHECK_EQ_INT(lnv_anim_state(f.driver, h), LNV_ANIM_STATE_INVALID);
        LNV_CHECK_EQ_U64(f.ui->active_anim_count, 0u);
        LNV_CHECK(lnv_ui_needs_frame(f.ui, NULL)); /* or the screen would keep the old picture */
        uat_step(&f, 16);
        UAT_BASE(&f, what);
        if (what == 1) {
            LNV_CHECK_EQ_INT(seen.count, 0); /* begun and gone within one frame: nobody has seen it */
        } else {
            LNV_CHECK_EQ_INT(seen.count, 1);
            LNV_CHECK_NEAR(seen.old_value, k_before[what], 1e-4f);
            LNV_CHECK_NEAR(seen.new_value, 1.0f, 0.0f);
        }
        LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));

        lnv_anim_destroy(f.driver, h); /* a handle of before: nothing */
        uat_step(&f, 2000);
        UAT_BASE(&f, what);
        LNV_CHECK_EQ_INT(f.cancelled, 0);
        LNV_CHECK_EQ_INT(f.completed, what == 4 || what == 5 ? 1 : 0);
        LNV_CHECK_EQ_INT(f.told, told + 1);

        /* and the property can be animated again, which the handle of before has nothing to do with */
        d = uat_desc(&f);
        LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, NULL));
        uat_step(&f, 0);
        lnv_anim_destroy(f.driver, h);
        uat_step(&f, 50);
        UAT_ANIM(&f, 0.5f, what);
        uat_step(&f, 100);
        UAT_BASE(&f, what);
        LNV_CHECK_EQ_U64(f.ui->anim_slots.count, 1u); /* it had the place of the first one */
        uat_close(&f);
    }
}

/* The layout knows a length by itself, a list belongs to the animation, and a node may have several animations. */
static void test_destroy_other_values(void)
{
    AnimUi f;
    LnvAnimDesc d;
    LnvAnim w = {0u}, o = {0u}, s = {0u}, gone = {0u};
    LnvUiShadow a, b;
    LnvValue v;
    LnvNode other = {0u};
    LNV_REQUIRE(uat_open(&f));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_OPACITY, 1.0f));
    memset(&a, 0, sizeof(a));
    a.blur = 4.0f;
    a.color = lnv_color8(0u, 0u, 0u, 255u);
    b = a;
    b.blur = 8.0f;
    v = lnv_value_shadows(&a, 1u);
    LNV_CHECK_OK(lnv_node_set(f.ui, f.node, LNV_PROP_BOX_SHADOW, &v));
    uat_step(&f, 16);
    d = uat_desc(&f);
    LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &o));
    v = lnv_value_shadows(&b, 1u);
    LNV_CHECK_OK(lnv_node_animate_to(f.ui, f.node, LNV_PROP_BOX_SHADOW, &v, 100 * LNV_NS_PER_MS, d.easing, &s));
    d.from = lnv_anim_value_f32(200.0f);
    d.to = lnv_anim_value_f32(300.0f);
    LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_WIDTH, &d, &w));
    uat_step(&f, 50);
    LNV_CHECK_NEAR(lnv_node_bounds(f.ui, f.node).w, 250.0f, 0.01f);

    LNV_CHECK_OK(lnv_node_get(f.ui, f.node, LNV_PROP_BOX_SHADOW, &v));
    LNV_CHECK(v.u.shadows.count == 1u && fabsf(v.u.shadows.items[0].blur - 6.0f) < 1e-3f);

    lnv_anim_destroy(f.driver, s); /* the one in the middle */
    LNV_CHECK_OK(lnv_node_get(f.ui, f.node, LNV_PROP_BOX_SHADOW, &v));
    LNV_CHECK(v.u.shadows.count == 1u && fabsf(v.u.shadows.items[0].blur - 4.0f) < 1e-6f);
    uat_step(&f, 0);
    LNV_CHECK_NEAR(lnv_node_bounds(f.ui, f.node).w, 250.0f, 0.01f);
    UAT_ANIM(&f, 0.5f, 0);

    lnv_anim_destroy(f.driver, w);
    uat_step(&f, 0);
    LNV_CHECK_NEAR(lnv_node_bounds(f.ui, f.node).w, 100.0f, 0.01f);
    UAT_ANIM(&f, 0.5f, 0);
    LNV_CHECK_EQ_U64(f.ui->active_anim_count, 1u);

    /* The node of an animation goes first; and an animation that is of no node at all. */
    LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &other));
    d = uat_desc(&f);
    LNV_CHECK_OK(lnv_node_animate(f.ui, other, LNV_PROP_OPACITY, &d, &gone));
    lnv_node_destroy(f.ui, other);
    lnv_anim_destroy(f.driver, gone);
    LNV_CHECK_OK(lnv_anim_create(f.driver, &d, &gone));
    lnv_anim_destroy(f.driver, gone);
    UAT_ANIM(&f, 0.5f, 0);
    uat_step(&f, 60);
    UAT_BASE(&f, 0);
    LNV_CHECK_EQ_INT(f.completed, 1);
    LNV_CHECK_EQ_INT(f.cancelled, 0);
    uat_close(&f);
}

/* A handle may be destroyed in any callback, that of its own animation as well. */
static void test_destroy_in_callbacks(void)
{
    int what;
    for (what = 0; what < 9; ++what) {
        AnimUi f;
        LnvAnimDesc d;
        LnvAnim h = {0u};
        LNV_REQUIRE(uat_open(&f));
        LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_OPACITY, 1.0f));
        uat_step(&f, 16);
        d = uat_desc(&f);
        if (what == 1 || what == 2 || what > 6) d.fill_mode = LNV_ANIM_FILL_FORWARDS;
        if (what == 3) d.duration_ns *= 10;
        LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &h));
        f.victim = h;
        uat_step(&f, 0);
        switch (what) {
        case 0: /* in property_changed, while it runs */
            f.act = UA_DESTROY;
            uat_step(&f, 50);
            UAT_BASE(&f, what);
            uat_step(&f, 100);
            LNV_CHECK_EQ_INT(f.completed, 0);
            break;
        case 1: /* in property_changed, of the last step: it does not complete any more */
            uat_step(&f, 50);
            f.act = UA_DESTROY;
            uat_step(&f, 100);
            LNV_CHECK_EQ_INT(f.completed, 0);
            break;
        case 2: /* in on_complete, although the end would stay */
            uat_step(&f, 50);
            f.act = UA_DESTROY;
            f.act_in = UA_IN_COMPLETE;
            uat_step(&f, 100);
            LNV_CHECK_EQ_INT(f.completed, 1);
            break;
        case 3: { /* in on_complete of another one */
            LnvNode n = {0u};
            LnvAnimDesc e = uat_desc(&f);
            LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_PANEL, &n));
            LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), n));
            LNV_CHECK_OK(lnv_node_animate(f.ui, n, LNV_PROP_OPACITY, &e, NULL));
            f.act = UA_DESTROY;
            f.act_in = UA_IN_COMPLETE;
            uat_step(&f, 50);
            UAT_ANIM(&f, 0.77f, what);
            uat_step(&f, 60);
            LNV_CHECK_EQ_INT(f.completed, 1);
            break;
        }
        case 7: /* in property_changed, which on_complete of the UI calls: that of the application does not come any more */
            LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &h));
            f.victim = h;
            uat_step(&f, 50);
            f.act = UA_DESTROY;
            f.act_after = 1;
            uat_step(&f, 100);
            LNV_CHECK_EQ_INT(f.completed, 0);
            break;
        case 8: /* in on_complete, and the driver would recycle it */
            d.flags = LNV_ANIM_AUTO_DESTROY;
            LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &h));
            f.victim = h;
            f.act = UA_DESTROY;
            f.act_in = UA_IN_COMPLETE;
            uat_step(&f, 100);
            LNV_CHECK_EQ_INT(f.completed, 1);
            break;
        case 4: /* property_changed, which it causes, destroys the node */
            uat_step(&f, 50);
            f.act = UA_DESTROY_NODE;
            lnv_anim_destroy(f.driver, h);
            LNV_CHECK(!lnv_node_is_valid(f.ui, f.node));
            LNV_CHECK_EQ_U64(f.ui->deferred_destroys.count, 0u);
            uat_step(&f, 16);
            uat_close(&f);
            continue;
        case 5: /* property_changed, which it causes, destroys it once more */
            uat_step(&f, 50);
            f.act = UA_DESTROY;
            lnv_anim_destroy(f.driver, h);
            break;
        default: /* property_changed, which it causes, starts the next one: that one stays */
            uat_step(&f, 50);
            f.act = UA_ANIMATE;
            lnv_anim_destroy(f.driver, h);
            UAT_ANIM(&f, 0.25f, what);
            uat_step(&f, 16);
            UAT_ANIM(&f, 0.25f, what);
            LNV_CHECK_EQ_U64(f.ui->active_anim_count, 1u);
            uat_close(&f);
            continue;
        }
        UAT_BASE(&f, what);
        uat_step(&f, 16);
        UAT_BASE(&f, what);
        LNV_CHECK_EQ_INT(f.cancelled, 0);
        LNV_CHECK_EQ_INT(f.act, UA_NOTHING);
        LNV_CHECK_EQ_INT(lnv_anim_state(f.driver, h), LNV_ANIM_STATE_INVALID);
        uat_close(&f);
    }
}

/* property_changed of the last step destroys the node: its other animations go with it. */
static void test_node_goes_in_the_last_step(void)
{
    int first;
    for (first = 0; first < 2; ++first) {
        AnimUi f;
        LnvAnimDesc d, e;
        LnvAnim h = {0u};
        LNV_REQUIRE(uat_open(&f));
        LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_OPACITY, 1.0f));
        uat_step(&f, 16);
        d = uat_desc(&f);
        e = uat_desc(&f);
        d.on_complete = NULL;
        e.duration_ns *= 10;
        e.fill_mode = LNV_ANIM_FILL_FORWARDS;
        if (first == 0) LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, NULL));
        LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_WIDTH, &e, &h));
        if (first == 1) LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, NULL));
        uat_step(&f, 0);
        f.act = UA_DESTROY_NODE;
        uat_step(&f, 100);
        LNV_CHECK(!lnv_node_is_valid(f.ui, f.node));
        LNV_CHECK_EQ_INT(lnv_anim_state(f.driver, h), LNV_ANIM_STATE_INVALID);
        LNV_CHECK_EQ_U64(f.ui->active_anim_count, 0u);
        uat_step(&f, 1000);
        LNV_CHECK_EQ_INT(f.completed + f.cancelled, 0);
        uat_close(&f);
    }
}

/* An animation that shows nothing yet goes without a word to the widget. */
static void test_destroy_while_waiting(void)
{
    int cancel;
    for (cancel = 0; cancel < 2; ++cancel) {
        AnimUi f;
        LnvAnimDesc d;
        LnvAnim h = {0u};
        int told;
        LNV_REQUIRE(uat_open(&f));
        LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_OPACITY, 1.0f));
        uat_step(&f, 16);
        d = uat_desc(&f);
        d.delay_ns = 100 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &h));
        uat_step(&f, 50);
        UAT_BASE(&f, cancel);
        told = f.told;
        if (cancel == 1) LNV_CHECK_OK(lnv_anim_cancel(f.driver, h));
        else lnv_anim_destroy(f.driver, h);
        LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
        LNV_CHECK_EQ_U64(f.ui->active_anim_count, 0u);
        uat_step(&f, 100);
        UAT_BASE(&f, cancel);
        LNV_CHECK_EQ_INT(f.told, told);
        LNV_CHECK_EQ_INT(f.cancelled, cancel);
        uat_close(&f);
    }
}

/* lnv_anim_finish goes to the end at once: nothing of what lies between is shown on the way. */
static void test_finish(void)
{
    int forwards;
    for (forwards = 0; forwards < 2; ++forwards) {
        AnimUi f;
        LnvAnimDesc d;
        LnvAnim h = {0u};
        int told;
        LNV_REQUIRE(uat_open(&f));
        LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_OPACITY, 1.0f));
        uat_step(&f, 16);
        d = uat_desc(&f);
        if (forwards == 1) d.fill_mode = LNV_ANIM_FILL_FORWARDS;
        LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &h));
        uat_step(&f, 0);
        uat_step(&f, 50);
        told = f.told;
        LNV_CHECK_OK(lnv_anim_finish(f.driver, h));
        LNV_CHECK_EQ_INT(f.completed, 1);
        if (forwards == 1) {
            UAT_ANIM(&f, 0.2f, forwards);
        } else {
            UAT_BASE(&f, forwards);
            LNV_CHECK_EQ_INT(f.told, told + 1);
        }
        lnv_anim_destroy(f.driver, h);
        UAT_BASE(&f, forwards);
        LNV_CHECK_EQ_INT(f.completed, 1);
        uat_close(&f);
    }
}

/* on_complete starts it once more, and the driver, which would have recycled it, does so after the second time. */
static void test_play_again_in_on_complete(void)
{
    AnimUi f;
    LnvAnimDesc d;
    LnvAnim h = {0u};
    LNV_REQUIRE(uat_open(&f));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_OPACITY, 1.0f));
    uat_step(&f, 16);
    d = uat_desc(&f);
    d.fill_mode = LNV_ANIM_FILL_FORWARDS;
    d.flags = LNV_ANIM_AUTO_DESTROY;
    LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &h));
    f.victim = h;
    f.act = UA_PLAY;
    f.act_in = UA_IN_COMPLETE;
    uat_step(&f, 100);
    LNV_CHECK_EQ_INT(f.completed, 1);
    LNV_CHECK_EQ_U64(f.ui->active_anim_count, 1u);
    uat_step(&f, 50);
    UAT_ANIM(&f, 0.5f, 1);
    uat_step(&f, 100);
    LNV_CHECK_EQ_INT(f.completed, 2);
    LNV_CHECK_EQ_INT(lnv_anim_state(f.driver, h), LNV_ANIM_STATE_INVALID);
    LNV_CHECK_EQ_U64(f.ui->active_anim_count, 0u);
    UAT_ANIM(&f, 0.2f, 2);
    lnv_anim_destroy(f.driver, h); /* there is no handle any more: the end stays until the next animation */
    UAT_ANIM(&f, 0.2f, 3);
    d.fill_mode = LNV_ANIM_FILL_NONE;
    LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, NULL));
    uat_step(&f, 100);
    UAT_BASE(&f, 4);
    uat_close(&f);
}

/* During layout nothing in the UI may change: the value goes in the next update, which is asked for. */
static void test_destroy_while_read_only(void)
{
    AnimUi f;
    LnvAnimDesc d;
    LnvAnim h = {0u};
    LnvValue sixty;
    int i;
    memset(&sixty, 0, sizeof(sixty));
    sixty.type = LNV_VALUE_LENGTH;
    sixty.u.length = lnv_length_dp(60.0f);
    for (i = 0; i < 2; ++i) {
        LNV_REQUIRE(uat_open(&f));
        LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_OPACITY, 1.0f));
        uat_step(&f, 16);
        d = uat_desc(&f);
        LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &h));
        LNV_CHECK_OK(lnv_node_animate_to(f.ui, f.node, LNV_PROP_HEIGHT, &sixty, 1000 * LNV_NS_PER_MS, d.easing, NULL));
        uat_step(&f, 0);
        f.victim = h;
        f.act = UA_DESTROY;
        f.act_in = UA_IN_MEASURE;
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.node, LNV_PROP_WIDTH, lnv_length_auto()));
        uat_step(&f, 50);
        LNV_CHECK_EQ_INT(f.act, UA_NOTHING); /* it was measured */
        LNV_CHECK_EQ_INT(lnv_anim_state(f.driver, h), LNV_ANIM_STATE_INVALID);
        UAT_ANIM(&f, 0.5f, i);
        LNV_CHECK(lnv_ui_needs_frame(f.ui, NULL));
        if (i == 0) {
            uat_step(&f, 0);
            UAT_BASE(&f, i);
            LNV_CHECK_EQ_INT(lnv_node_value_source(f.ui, f.node, LNV_PROP_HEIGHT), LNV_SOURCE_ANIMATION); /* the other one goes on */
            LNV_CHECK_EQ_U64(f.ui->active_anim_count, 1u);
        } /* else: and the UI goes before that */
        uat_close(&f);
    }
}

/* ==== The handle is sought ==================================================================== */

/* As if that much time had passed: what is over, or has not begun, shows nothing. */
static void test_seek(void)
{
    typedef struct Seek { LnvAnimFillMode fill; int64_t ms; float shown; } Seek; /* 0: its own value */
    /* 100 ms to wait, then 100 ms */
    static const Seek k_seek[] = {
        {LNV_ANIM_FILL_NONE, 150, 0.5f},      {LNV_ANIM_FILL_NONE, 200, 0.0f},      {LNV_ANIM_FILL_NONE, 900, 0.0f},
        {LNV_ANIM_FILL_NONE, 50, 0.0f},       {LNV_ANIM_FILL_NONE, 100, 0.8f},      {LNV_ANIM_FILL_FORWARDS, 200, 0.2f},
        {LNV_ANIM_FILL_FORWARDS, 900, 0.2f},  {LNV_ANIM_FILL_FORWARDS, 50, 0.0f},   {LNV_ANIM_FILL_BACKWARDS, 50, 0.8f},
        {LNV_ANIM_FILL_BACKWARDS, 900, 0.0f}, {LNV_ANIM_FILL_BOTH, 50, 0.8f},       {LNV_ANIM_FILL_BOTH, 900, 0.2f},
    };
    size_t i;
    int state;
    for (i = 0u; i < sizeof(k_seek) / sizeof(k_seek[0]); ++i) {
        for (state = 0; state < 3; ++state) { /* running, paused, not started */
            const int what = (int)i * 10 + state;
            AnimUi f;
            LnvAnimDesc d;
            LnvAnim h = {0u};
            LNV_REQUIRE(uat_open(&f));
            LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_OPACITY, 1.0f));
            uat_step(&f, 16);
            d = uat_desc(&f);
            d.delay_ns = 100 * LNV_NS_PER_MS;
            d.fill_mode = k_seek[i].fill;
            if (state == 2) d.flags = LNV_ANIM_START_PAUSED;
            LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &h));
            uat_step(&f, 0);
            uat_step(&f, 125);
            if (state == 2) UAT_BASE(&f, what);
            else UAT_ANIM(&f, 0.65f, what);
            if (state == 1) LNV_CHECK_OK(lnv_anim_pause(f.driver, h));

            LNV_CHECK_OK(lnv_anim_seek(f.driver, h, k_seek[i].ms * LNV_NS_PER_MS));
            if (k_seek[i].shown == 0.0f) UAT_BASE(&f, what);
            else UAT_ANIM(&f, k_seek[i].shown, what);
            LNV_CHECK(lnv_ui_needs_frame(f.ui, NULL) || state == 2);
            uat_step(&f, 0);
            if (k_seek[i].shown == 0.0f) UAT_BASE(&f, what);
            else UAT_ANIM(&f, k_seek[i].shown, what);
            LNV_CHECK_EQ_INT(f.completed, 0); /* as the module has it: only on_update */

            /* and back into the middle: it is the same animation still */
            LNV_CHECK_OK(lnv_anim_seek(f.driver, h, 150 * LNV_NS_PER_MS));
            UAT_ANIM(&f, 0.5f, what);
            if (state != 0) LNV_CHECK_OK(lnv_anim_resume(f.driver, h));
            uat_step(&f, 25);
            UAT_ANIM(&f, 0.35f, what);
            uat_step(&f, 100);
            if ((k_seek[i].fill & LNV_ANIM_FILL_FORWARDS) != 0u) UAT_ANIM(&f, 0.2f, what);
            else UAT_BASE(&f, what);
            LNV_CHECK_EQ_INT(f.completed, 1);
            lnv_anim_destroy(f.driver, h);
            UAT_BASE(&f, what);
            LNV_CHECK_EQ_INT(f.cancelled, 0);
            uat_close(&f);
        }
    }
}

/* It shows nothing while it waits again, and then what it begins with, although it has told that value once: with keyframes
 * that begin alike, nothing changes for a while after it. */
static void test_seek_back_into_the_delay(void)
{
    static const struct { int64_t ms; float shown; } k_steps[] = {
        {0, 0.0f}, {99, 0.0f}, {1, 0.5f}, {30, 0.5f}, {30, 0.5f}, {20, 0.7f}, {20, 0.0f} /* 0: its own value */
    };
    int from, paused;
    size_t i;
    for (from = 0; from <= 170; from += 34) {      /* where it has got to before that */
        for (paused = 0; paused < 2; ++paused) {
            AnimUi f;
            LnvAnimDesc d;
            LnvAnim h = {0u};
            LnvKeyframe k[3];
            LNV_REQUIRE(uat_open(&f));
            LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_OPACITY, 1.0f));
            uat_step(&f, 16);
            memset(k, 0, sizeof(k));
            k[1].time_norm = 0.6f;
            k[2].time_norm = 1.0f;
            k[0].value = k[1].value = lnv_anim_value_f32(0.5f);
            k[2].value = lnv_anim_value_f32(0.9f);
            k[0].easing = k[1].easing = k[2].easing = lnv_easing_preset(LNV_EASE_LINEAR);
            d = uat_desc(&f);
            d.keyframes = k;
            d.keyframe_count = 3u;
            d.delay_ns = 100 * LNV_NS_PER_MS;
            LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &h));
            uat_step(&f, 0);
            uat_step(&f, from);
            if (paused != 0) LNV_CHECK_OK(lnv_anim_pause(f.driver, h));
            LNV_CHECK_OK(lnv_anim_seek(f.driver, h, 0));
            if (paused != 0) LNV_CHECK_OK(lnv_anim_resume(f.driver, h));
            for (i = 0u; i < sizeof(k_steps) / sizeof(k_steps[0]); ++i) {
                uat_step(&f, k_steps[i].ms);
                if (k_steps[i].shown == 0.0f) UAT_BASE(&f, from * 10 + (int)i);
                else UAT_ANIM(&f, k_steps[i].shown, from * 10 + (int)i);
            }
            LNV_CHECK_EQ_INT(f.completed, 1);
            uat_close(&f);
        }
    }
}

/* After the end the property is free for the transitions of the theme, as it is when an animation has run to its end;
 * but not while one waits. */
static void test_seek_to_the_end_lets_transitions_in(void)
{
    int sought;
    for (sought = 0; sought < 3; ++sought) {
        AnimUi f;
        LnvAnimDesc d;
        LnvAnim h = {0u};
        LNV_REQUIRE(uat_open(&f));
        uat_theme(&f);
        uat_step(&f, 16);
        d = uat_desc(&f);
        if (sought == 2) d.delay_ns = 100 * LNV_NS_PER_MS;
        LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &h));
        uat_step(&f, 0);
        if (sought == 0) uat_step(&f, 100);
        if (sought == 1) LNV_CHECK_OK(lnv_anim_seek(f.driver, h, 100 * LNV_NS_PER_MS));
        LNV_CHECK_NEAR(uat_opacity(&f), 1.0f, 1e-6f);
        LNV_CHECK_OK(lnv_node_set_state(f.ui, f.node, LNV_STATE_CHECKED, true));
        uat_step(&f, 0);
        uat_step(&f, 50);
        if (sought == 2) {
            LNV_CHECK_NEAR(uat_opacity(&f), 0.5f, 1e-6f);
            LNV_CHECK_EQ_INT(lnv_anim_state(f.driver, h), LNV_ANIM_STATE_DELAYED);
            uat_close(&f);
            continue;
        }
        UAT_ANIM(&f, 0.75f, sought);
        uat_step(&f, 50);
        LNV_CHECK_NEAR(uat_opacity(&f), 0.5f, 1e-6f);
        uat_close(&f);
    }
}

/* ==== The handle plays once more (KI-2040) ==================================================== */

enum { UA_RUNS_OUT, UA_FINISH, UA_CANCEL, UA_HELD_CANCEL, UA_SEEK_END, UA_ENDS };

/* Ends the animation of 100 ms, which has just been started. */
static void uat_end(AnimUi *f, LnvAnim h, int how)
{
    uat_step(f, 0);
    uat_step(f, 50);
    switch (how) {
    case UA_RUNS_OUT: uat_step(f, 50); break;
    case UA_FINISH: LNV_CHECK_OK(lnv_anim_finish(f->driver, h)); break;
    case UA_CANCEL: LNV_CHECK_OK(lnv_anim_cancel(f->driver, h)); break;
    case UA_HELD_CANCEL:
        uat_step(f, 50);
        UAT_ANIM(f, 0.2f, how);
        LNV_CHECK_OK(lnv_anim_cancel(f->driver, h));
        break;
    default: LNV_CHECK_OK(lnv_anim_seek(f->driver, h, 100 * LNV_NS_PER_MS)); break;
    }
}

/* Whatever has ended it, an animation whose handle the application has moves the property again when it plays again. */
static void test_play_again(void)
{
    int end, again, i;
    for (end = 0; end < UA_ENDS; ++end) {
        for (again = 0; again < 2; ++again) {
            const int what = end * 10 + again;
            AnimUi f;
            LnvAnimDesc d;
            LnvAnim h = {0u}, other = {0u};
            LNV_REQUIRE(uat_open(&f));
            LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_OPACITY, 1.0f));
            uat_step(&f, 16);
            d = uat_desc(&f);
            if (end == UA_HELD_CANCEL) d.fill_mode = LNV_ANIM_FILL_FORWARDS;
            LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &h));
            uat_end(&f, h, end);
            UAT_BASE(&f, what);
            for (i = 0; i < 3; ++i) { /* again and again */
                const int completed = f.completed, cancelled = f.cancelled;
                if (end != UA_SEEK_END) LNV_CHECK_EQ_U64(f.ui->active_anim_count, 0u);
                uat_step(&f, 16);
                UAT_BASE(&f, what);
                LNV_CHECK(!lnv_ui_needs_frame(f.ui, NULL));
                if (again == 0) LNV_CHECK_OK(lnv_anim_play(f.driver, h));
                else LNV_CHECK_OK(lnv_anim_seek(f.driver, h, 0));
                UAT_ANIM(&f, 0.8f, what);
                LNV_CHECK_EQ_U64(f.ui->active_anim_count, 1u);
                uat_step(&f, 50);
                UAT_ANIM(&f, 0.5f, what);
                uat_step(&f, 50);
                LNV_CHECK_EQ_INT(f.completed, completed + 1);
                if (end == UA_HELD_CANCEL) {
                    UAT_ANIM(&f, 0.2f, what);
                    LNV_CHECK_OK(lnv_anim_cancel(f.driver, h));
                    LNV_CHECK_EQ_INT(f.cancelled, cancelled + 1);
                }
                UAT_BASE(&f, what);
                /* It is over: there is nothing to end once more. */
                LNV_CHECK_OK(lnv_anim_finish(f.driver, h));
                LNV_CHECK_OK(lnv_anim_finish(f.driver, h));
                UAT_BASE(&f, what);
                LNV_CHECK_OK(lnv_anim_cancel(f.driver, h));
                UAT_BASE(&f, what);
                LNV_CHECK_EQ_INT(f.completed, completed + 1);
                LNV_CHECK_EQ_INT(f.cancelled, cancelled + (end == UA_HELD_CANCEL ? 1 : 0));
            }
            if (end == UA_SEEK_END) LNV_CHECK_EQ_U64(f.ui->active_anim_count, 0u);

            /* Another one has the property from now on, and the handle of this one stays the application's. */
            LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &other));
            LNV_CHECK(lnv_anim_state(f.driver, h) != LNV_ANIM_STATE_INVALID);
            LNV_CHECK_EQ_U64(f.ui->active_anim_count, 1u);
            uat_step(&f, 50);
            LNV_CHECK_OK(lnv_anim_play(f.driver, h));
            LNV_CHECK_EQ_U64(f.ui->active_anim_count, 1u);
            UAT_ANIM(&f, 0.5f, what);
            uat_step(&f, 25);
            UAT_ANIM(&f, 0.35f, what);
            lnv_anim_destroy(f.driver, h);
            UAT_ANIM(&f, 0.35f, what);
            lnv_anim_destroy(f.driver, other);
            UAT_BASE(&f, what);
            LNV_CHECK_EQ_U64(f.ui->active_anim_count, 0u);
            uat_close(&f);
        }
    }
}

/* What is over goes with its handle, and the handle stays when the node goes. */
static void test_over_goes(void)
{
    int node, end, told;
    for (end = 0; end < UA_ENDS; ++end) {
        for (node = 0; node < (end == UA_SEEK_END ? 1 : 2); ++node) { /* that one is not over: it has not completed */
            AnimUi f;
            LnvAnimDesc d;
            LnvAnim h = {0u};
            size_t slots;
            int i;
            LNV_REQUIRE(uat_open(&f));
            LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_OPACITY, 1.0f));
            uat_step(&f, 16);
            d = uat_desc(&f);
            if (end == UA_HELD_CANCEL) d.fill_mode = LNV_ANIM_FILL_FORWARDS;
            LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &h));
            uat_end(&f, h, end);
            told = f.told;
            slots = f.ui->anim_slots.count;
            if (node == 0) {
                for (i = 0; i < 50; ++i) { /* the places are used again */
                    lnv_anim_destroy(f.driver, h);
                    LNV_CHECK_EQ_INT(f.told, told);
                    LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &h));
                    uat_end(&f, h, end);
                    told = f.told;
                }
                LNV_CHECK_EQ_U64(f.ui->anim_slots.count, slots);
                lnv_anim_destroy(f.driver, h);
            } else {
                lnv_node_destroy(f.ui, f.node);
                LNV_CHECK(lnv_anim_state(f.driver, h) != LNV_ANIM_STATE_INVALID);
                LNV_CHECK_OK(lnv_anim_play(f.driver, h)); /* there is nothing to move */
                uat_step(&f, 50);
                lnv_anim_destroy(f.driver, h);
            }
            uat_step(&f, 16);
            LNV_CHECK_EQ_U64(f.ui->active_anim_count, 0u);
            uat_close(&f);
        }
    }
}

/* What is over keeps no transition out, and none takes its place: when it plays again it is before the transition. */
static void test_play_again_and_transitions(void)
{
    int during;
    for (during = 0; during < 4; ++during) {
        AnimUi f;
        LnvAnimDesc d;
        LnvAnim h = {0u};
        LNV_REQUIRE(uat_open(&f));
        uat_theme(&f);
        uat_step(&f, 16);
        d = uat_desc(&f);
        LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &h));
        uat_end(&f, h, during < 2 ? UA_RUNS_OUT : UA_CANCEL);
        LNV_CHECK_OK(lnv_node_set_state(f.ui, f.node, LNV_STATE_CHECKED, true));
        uat_step(&f, 0);
        uat_step(&f, 50);
        UAT_ANIM(&f, 0.75f, during);
        if (during % 2 == 0) {
            uat_step(&f, 50);
            LNV_CHECK_NEAR(uat_opacity(&f), 0.5f, 1e-6f);
        }
        LNV_CHECK_OK(lnv_anim_play(f.driver, h));
        UAT_ANIM(&f, 0.8f, during);
        LNV_CHECK_EQ_U64(f.ui->active_anim_count, 1u);
        uat_step(&f, 50);
        UAT_ANIM(&f, 0.5f, during);
        LNV_CHECK_OK(lnv_node_set_state(f.ui, f.node, LNV_STATE_CHECKED, false)); /* it keeps a transition out */
        uat_step(&f, 25);
        UAT_ANIM(&f, 0.35f, during);
        uat_step(&f, 25);
        LNV_CHECK_NEAR(uat_opacity(&f), 1.0f, 1e-6f);
        LNV_CHECK_EQ_U64(f.ui->active_anim_count, 0u);
        lnv_anim_destroy(f.driver, h);
        uat_close(&f);
    }
}

/* on_complete or on_cancel plays it once more: the property follows, also if the driver would have recycled the animation. */
static void test_play_again_recycled(void)
{
    int recycled, cancel, i;
    for (cancel = 0; cancel < 2; ++cancel)
    for (recycled = 0; recycled < 2; ++recycled) {
        AnimUi f;
        LnvAnimDesc d;
        LnvAnim h = {0u};
        LNV_REQUIRE(uat_open(&f));
        LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_OPACITY, 1.0f));
        uat_step(&f, 16);
        d = uat_desc(&f);
        if (recycled == 1) d.flags = LNV_ANIM_AUTO_DESTROY;
        LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &h));
        f.victim = h;
        f.act = UA_PLAY;
        f.act_in = cancel == 1 ? UA_IN_CANCEL : UA_IN_COMPLETE;
        uat_step(&f, 0);
        if (cancel == 1) LNV_CHECK_OK(lnv_anim_cancel(f.driver, h));
        else uat_step(&f, 100);
        LNV_CHECK_EQ_INT(cancel == 1 ? f.cancelled : f.completed, 1);
        UAT_ANIM(&f, 0.8f, recycled);
        uat_step(&f, 50);
        UAT_ANIM(&f, 0.5f, recycled);
        uat_step(&f, 50);
        UAT_BASE(&f, recycled);
        LNV_CHECK_EQ_INT(f.completed + f.cancelled, 2);
        LNV_CHECK_EQ_U64(f.ui->active_anim_count, 0u);
        LNV_CHECK_EQ_INT(lnv_anim_state(f.driver, h), recycled == 1 ? LNV_ANIM_STATE_INVALID : LNV_ANIM_STATE_FINISHED);
        lnv_anim_destroy(f.driver, h);
        d.flags = LNV_ANIM_AUTO_DESTROY;
        for (i = 0; i < 40; ++i) { /* its place is used again */
            LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, i % 2 == 0 ? LNV_PROP_OPACITY : LNV_PROP_WIDTH, &d, &h));
            if (cancel == 1) LNV_CHECK_OK(lnv_anim_cancel(f.driver, h));
            else LNV_CHECK_OK(lnv_anim_finish(f.driver, h));
            LNV_CHECK_EQ_U64(lnv_ui_get_node_(f.ui, f.node)->first_anim_slot, LNV_UI_ANIM_SLOT_NONE);
        }
        uat_close(&f);
    }
}

/* lnv_anim_play begins with the delay again: until that is over the property has its own value, or the first one with
 * BACKWARDS, and the widget is told. */
static void test_play_again_waits(void)
{
    static const int64_t k_at[] = {50, 130, 200, 260}; /* in the delay, moving, at the end, and after it */
    int fill, seek;
    size_t i;
    for (seek = 0; seek < 2; ++seek)
    for (fill = 0; fill < 4; ++fill) {
        for (i = 0u; i < sizeof(k_at) / sizeof(k_at[0]); ++i) {
            const int what = seek * 100 + fill * 10 + (int)i;
            const bool before = (fill & LNV_ANIM_FILL_BACKWARDS) != 0;
            AnimUi f;
            LnvAnimDesc d;
            LnvAnim h = {0u};
            LNV_REQUIRE(uat_open(&f));
            LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_OPACITY, 1.0f));
            uat_step(&f, 16);
            d = uat_desc(&f);
            d.delay_ns = 100 * LNV_NS_PER_MS;
            d.fill_mode = (LnvAnimFillMode)fill;
            LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &h));
            uat_step(&f, 0);
            uat_step(&f, k_at[i]);
            LNV_CHECK_OK(seek == 1 ? lnv_anim_seek(f.driver, h, 0) : lnv_anim_play(f.driver, h));
            LNV_CHECK_EQ_U64(f.ui->active_anim_count, 1u);
            if (before) UAT_ANIM(&f, 0.8f, what);
            else UAT_BASE(&f, what);
            if (f.told > 0) LNV_CHECK_NEAR(f.told_opacity, uat_opacity(&f), 1e-4f);
            uat_step(&f, 60);
            if (before) UAT_ANIM(&f, 0.8f, what);
            else UAT_BASE(&f, what);
            uat_step(&f, 90);
            UAT_ANIM(&f, 0.5f, what);
            lnv_anim_destroy(f.driver, h);
            UAT_BASE(&f, what);
            uat_close(&f);
        }
    }
}

/* During layout nothing in the UI may change: lnv_anim_play takes the value away in the next update. */
static void test_play_while_read_only(void)
{
    AnimUi f;
    LnvAnimDesc d;
    LnvAnim h = {0u};
    int told;
    LNV_REQUIRE(uat_open(&f));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_OPACITY, 1.0f));
    uat_step(&f, 16);
    d = uat_desc(&f);
    d.delay_ns = 100 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &h));
    uat_step(&f, 0);
    f.victim = h;
    f.act = UA_PLAY;
    f.act_in = UA_IN_MEASURE;
    LNV_CHECK_OK(lnv_node_set_length(f.ui, f.node, LNV_PROP_WIDTH, lnv_length_auto()));
    uat_step(&f, 150);
    LNV_CHECK_EQ_INT(f.act, UA_NOTHING);
    UAT_ANIM(&f, 0.5f, 0);
    told = f.told;
    LNV_CHECK(lnv_ui_needs_frame(f.ui, NULL));
    uat_step(&f, 10);
    UAT_BASE(&f, 1);
    LNV_CHECK_EQ_INT(f.told, told + 1);
    LNV_CHECK_EQ_U64(f.ui->active_anim_count, 1u);
    uat_step(&f, 140);
    UAT_ANIM(&f, 0.5f, 2);

    uat_step(&f, 50);
    LNV_CHECK_EQ_INT(f.completed, 1);
    f.act = UA_PLAY;
    LNV_CHECK_OK(lnv_node_set_length(f.ui, f.node, LNV_PROP_WIDTH, lnv_length_dp(50.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, f.node, LNV_PROP_WIDTH, lnv_length_auto()));
    uat_step(&f, 10);
    LNV_CHECK_EQ_INT(f.act, UA_NOTHING);
    LNV_CHECK_EQ_U64(f.ui->active_anim_count, 1u);
    LNV_CHECK_OK(lnv_anim_cancel(f.driver, h)); /* it was waiting */
    LNV_CHECK_EQ_INT(f.cancelled, 1);

    /* One that shows its first value while it waits goes there at once, and not by the value without it. */
    d.fill_mode = LNV_ANIM_FILL_BACKWARDS;
    LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &h));
    uat_step(&f, 0);
    uat_step(&f, 150);
    UAT_ANIM(&f, 0.5f, 3);
    f.victim = h;
    f.act = UA_PLAY;
    LNV_CHECK_OK(lnv_node_set_length(f.ui, f.node, LNV_PROP_WIDTH, lnv_length_dp(50.0f)));
    LNV_CHECK_OK(lnv_node_set_length(f.ui, f.node, LNV_PROP_WIDTH, lnv_length_auto()));
    uat_step(&f, 0);
    LNV_CHECK_EQ_INT(f.act, UA_NOTHING);
    told = f.told;
    uat_step(&f, 10);
    UAT_ANIM(&f, 0.8f, 4);
    LNV_CHECK_EQ_INT(f.told, told + 1);
    uat_close(&f);
}

/* ==== The widget is told what an animation changes when it begins (KI-2049) =================== */

static void test_told_of_the_start(void)
{
    AnimUi f;
    LnvAnimDesc d;
    LnvAnim h = {0u};
    LnvValue v = lnv_value_float(0.4f);
    int told;
    LNV_REQUIRE(uat_open(&f));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_OPACITY, 1.0f));
    uat_step(&f, 16);
    d = uat_desc(&f);

    /* Paused before its first step: the value is there from the start. */
    LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &h));
    LNV_CHECK_OK(lnv_anim_pause(f.driver, h));
    uat_step(&f, 50);
    UAT_ANIM(&f, 0.8f, 0);
    LNV_CHECK_NEAR(f.told_opacity, 0.8f, 1e-6f);
    LNV_CHECK_OK(lnv_anim_resume(f.driver, h));
    uat_step(&f, 50);
    UAT_ANIM(&f, 0.5f, 1);
    LNV_CHECK_NEAR(f.told_opacity, 0.5f, 1e-6f);

    /* One that waits takes the place of one that shows a value. */
    d.delay_ns = 100 * LNV_NS_PER_MS;
    LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, NULL));
    UAT_BASE(&f, 2);
    LNV_CHECK_NEAR(f.told_opacity, 1.0f, 1e-6f);

    /* Nothing to tell: it goes on from where the property is. */
    told = f.told;
    LNV_CHECK_OK(lnv_node_animate_to(f.ui, f.node, LNV_PROP_OPACITY, &v, 100 * LNV_NS_PER_MS, d.easing, NULL));
    UAT_ANIM(&f, 1.0f, 3);
    LNV_CHECK_EQ_INT(f.told, told);

    /* The node goes while it is told. */
    f.act = UA_DESTROY_NODE;
    f.act_in = UA_IN_CHANGED;
    d.delay_ns = 0;
    LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, NULL));
    LNV_CHECK_EQ_INT(f.act, UA_NOTHING);
    LNV_CHECK(!lnv_node_is_valid(f.ui, f.node));
    LNV_CHECK_EQ_U64(f.ui->active_anim_count, 0u);
    LNV_CHECK_EQ_U64(f.ui->deferred_destroys.count, 0u);
    uat_step(&f, 16);
    uat_close(&f);

    LNV_REQUIRE(uat_open(&f));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_OPACITY, 1.0f));
    uat_step(&f, 16);
    d = uat_desc(&f);
    LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &h));
    uat_end(&f, h, UA_RUNS_OUT);
    f.act = UA_DESTROY_NODE;
    f.act_in = UA_IN_CHANGED;
    LNV_CHECK_OK(lnv_anim_play(f.driver, h));
    LNV_CHECK_EQ_INT(f.act, UA_NOTHING);
    LNV_CHECK(!lnv_node_is_valid(f.ui, f.node));
    LNV_CHECK_EQ_U64(f.ui->deferred_destroys.count, 0u);
    uat_step(&f, 16);
    uat_close(&f);
}

static uint32_t uat_list_count(const AnimUi *f, LnvPropId prop)
{
    LnvValue v;
    LNV_CHECK_OK(lnv_node_get(f->ui, f->node, prop, &v));
    return prop == LNV_PROP_FILTER ? v.u.filters.count : v.u.shadows.count;
}

/* The same for lists, which begin with as many entries as the end needs, or jump there. */
static void test_told_of_the_start_of_lists(void)
{
    AnimUi f;
    LnvAnim h = {0u};
    LnvUiShadow a;
    LnvFilterOp blur, other;
    LnvValue v;
    const LnvEasing linear = lnv_easing_preset(LNV_EASE_LINEAR);
    int told;
    LNV_REQUIRE(uat_open(&f));
    uat_step(&f, 16);
    memset(&a, 0, sizeof(a));
    a.blur = 4.0f;
    a.color = lnv_color8(0u, 0u, 0u, 255u);
    v = lnv_value_shadows(&a, 1u);

    LNV_CHECK_OK(lnv_node_animate_to(f.ui, f.node, LNV_PROP_BOX_SHADOW, &v, 100 * LNV_NS_PER_MS, linear, &h));
    LNV_CHECK_EQ_U64(uat_list_count(&f, LNV_PROP_BOX_SHADOW), 1u); /* and there was none */
    LNV_CHECK_EQ_INT(f.told_lists, 1);
    lnv_anim_destroy(f.driver, h);
    LNV_CHECK_EQ_U64(uat_list_count(&f, LNV_PROP_BOX_SHADOW), 0u);
    LNV_CHECK_EQ_INT(f.told_lists, 2);

    LNV_CHECK_OK(lnv_node_set(f.ui, f.node, LNV_PROP_BOX_SHADOW, &v));
    a.blur = 8.0f;
    told = f.told_lists;
    LNV_CHECK_OK(lnv_node_animate_to(f.ui, f.node, LNV_PROP_BOX_SHADOW, &v, 100 * LNV_NS_PER_MS, linear, NULL));
    LNV_CHECK_EQ_INT(f.told_lists, told); /* it goes on from where it is */
    uat_step(&f, 50);
    LNV_CHECK(f.told_lists > told);

    blur = lnv_filter_blur(4.0f);
    other = lnv_filter_drop_shadow(lnv_vec2(1.0f, 1.0f), 2.0f, lnv_color8(0u, 0u, 0u, 255u));
    v = lnv_value_filters(&blur, 1u);
    LNV_CHECK_OK(lnv_node_set(f.ui, f.node, LNV_PROP_FILTER, &v));
    v = lnv_value_filters(&other, 1u);
    told = f.told_lists;
    LNV_CHECK_OK(lnv_node_animate_to(f.ui, f.node, LNV_PROP_FILTER, &v, 100 * LNV_NS_PER_MS, linear, &h));
    LNV_CHECK_EQ_INT(f.told_lists, told + 1); /* there is nothing in between: it is there at once */
    LNV_CHECK_OK(lnv_node_get(f.ui, f.node, LNV_PROP_FILTER, &v));
    LNV_CHECK(v.u.filters.count == 1u && v.u.filters.items[0].kind == other.kind);
    LNV_CHECK_OK(lnv_node_animate_to(f.ui, f.node, LNV_PROP_FILTER, &v, 100 * LNV_NS_PER_MS, linear, NULL));
    LNV_CHECK_EQ_INT(f.told_lists, told + 1); /* and again: the same */
    uat_close(&f);
}

/* ==== Events of values that a handler changes meanwhile (KI-2049) ============================= */

enum { UAT_CHAIN = 100 }; /* enough for some to meet in the table of the queue */

typedef struct UatChain {
    LnvNode node[UAT_CHAIN];
    float seen[UAT_CHAIN];  /* what the events have said so far */
    int events[UAT_CHAIN];
    int hits;               /* how many times a handler still changes the others */
    float next;
} UatChain;

static void uat_on_chain(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    UatChain *c = (UatChain *)user;
    const LnvValueChangedEventArgs *a = (const LnvValueChangedEventArgs *)ev->args;
    uint32_t i, k;
    for (i = 0u; i < UAT_CHAIN - 1u && ev->target.id != c->node[i].id; ++i) {}
    if (a->property != LNV_PROP_OPACITY) return;
    c->events[i]++;
    if (fabsf(a->old_value.u.f - c->seen[i]) > 1e-6f) {
        lnv_test_failf(__FILE__, __LINE__, "node %u: from %g, but the last event said %g", i, (double)a->old_value.u.f, (double)c->seen[i]);
    }
    c->seen[i] = a->new_value.u.f;
    LNV_CHECK_NEAR(lnv_node_get_float(ui, ev->target, LNV_PROP_OPACITY), c->seen[i], 1e-6f);
    if (c->hits > 0 && (i == 0u || i == UAT_CHAIN / 2u)) { /* the events of some of them wait, those of others have been */
        c->hits--;
        for (k = 1u; k < UAT_CHAIN; ++k) {
            if (k == 2u) continue;
            LNV_CHECK_OK(lnv_node_set_float(ui, c->node[k], LNV_PROP_OPACITY, c->next));
            LNV_CHECK_OK(lnv_node_set_float(ui, c->node[k], LNV_PROP_OPACITY, c->next * 0.5f));
        }
        LNV_CHECK_OK(lnv_node_set_float(ui, c->node[2], LNV_PROP_OPACITY, 0.9f)); /* it is as it was before */
        c->next *= 0.5f;
    }
}

/* Every event goes on from where the one before it ended, and the last one says what there is now. */
static void test_events_of_values_in_between(void)
{
    AnimUi f;
    UatChain c;
    uint32_t i;
    int round;
    memset(&c, 0, sizeof(c));
    LNV_REQUIRE(uat_open(&f));
    uat_step(&f, 16);
    for (i = 0u; i < UAT_CHAIN; ++i) {
        LNV_CHECK_OK(lnv_node_create(f.ui, LNV_WIDGET_STACK, &c.node[i]));
        LNV_CHECK_OK(lnv_node_append(f.ui, lnv_ui_root(f.ui), c.node[i]));
        LNV_CHECK_OK(lnv_node_set_float(f.ui, c.node[i], LNV_PROP_OPACITY, 0.9f));
        c.seen[i] = 0.9f;
        LNV_CHECK_OK(lnv_node_on(f.ui, c.node[i], LNV_UI_EVENT_PROPERTY_CHANGED, 0u, uat_on_chain, &c, NULL));
    }
    uat_step(&f, 16);
    for (round = 0; round < 2; ++round) {
        const int before = c.events[UAT_CHAIN - 1];
        c.hits = 2;
        c.next = round == 0 ? 0.6f : 0.5f;
        for (i = 0u; i < UAT_CHAIN; ++i) LNV_CHECK_OK(lnv_node_set_float(f.ui, c.node[i], LNV_PROP_OPACITY, 0.8f - 0.1f * (float)round));
        uat_step(&f, 16);
        LNV_CHECK_EQ_INT(c.hits, 0);
        for (i = 0u; i < 4u && lnv_ui_needs_frame(f.ui, NULL); ++i) uat_step(&f, 16);
        for (i = 0u; i < UAT_CHAIN; ++i) LNV_CHECK_NEAR(c.seen[i], lnv_node_get_float(f.ui, c.node[i], LNV_PROP_OPACITY), 1e-6f);
        LNV_CHECK_EQ_INT(c.events[0], round + 1);
        LNV_CHECK_EQ_INT(c.events[UAT_CHAIN - 1], before + 1); /* it was changed five times before its event */
        LNV_CHECK_EQ_INT(c.events[2], 0); /* it has never been anything else when it was asked */
    }
    uat_close(&f);
}

/* Without motion an animation is over as soon as it is played, and shows from the start on what it does then. */
static void test_play_without_motion(void)
{
    int what, k;
    for (what = 0; what < 8; ++what) {
        const bool holds = (what & 1) != 0, reduced = (what & 2) != 0, inside = (what & 4) != 0;
        AnimUi f;
        LnvAnimDesc d;
        LnvAnim h = {0u};
        LNV_REQUIRE(uat_open(&f));
        LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_OPACITY, 1.0f));
        uat_step(&f, 16);
        d = uat_desc(&f);
        if (holds) d.fill_mode = LNV_ANIM_FILL_FORWARDS;
        if (reduced) lnv_anim_driver_set_reduced_motion(f.driver, true);
        else d.duration_ns = 0;
        LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &h));
        f.victim = h;
        for (k = 0; k < 4; ++k) {
            if (inside) {
                f.act = UA_PLAY;
                f.act_in = UA_IN_COMPLETE;
            }
            uat_step(&f, 16);
            LNV_CHECK_EQ_INT(f.completed, k + 1);
            if (!inside) LNV_CHECK_OK(lnv_anim_play(f.driver, h));
            if (holds) UAT_ANIM(&f, 0.2f, what);
            else UAT_BASE(&f, what);
            LNV_CHECK_NEAR(f.told_opacity, uat_opacity(&f), 1e-4f); /* and the widget has heard of nothing else */
        }
        uat_close(&f);
    }
}

/* An animation that is over goes on when it gets another end, and tells when it is there, although that may be the value that
 * it has had all the time. */
static void test_retarget_what_is_over(void)
{
    int what;
    for (what = 0; what < 12; ++what) {
        const bool holds = (what & 1) != 0, cancelled = (what & 2) != 0;
        const float to = what < 4 ? 0.2f : (what < 8 ? 0.6f : 0.5f);
        AnimUi f;
        LnvAnimDesc d;
        LnvAnim h = {0u};
        LnvAnimValue v = lnv_anim_value_f32(to);
        float from = 0.2f;
        LNV_REQUIRE(uat_open(&f));
        LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_OPACITY, 1.0f));
        uat_step(&f, 16);
        d = uat_desc(&f);
        if (holds) d.fill_mode = LNV_ANIM_FILL_FORWARDS;
        LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &h));
        uat_step(&f, 0);
        uat_step(&f, 50);
        if (cancelled) {
            LNV_CHECK_OK(lnv_anim_cancel(f.driver, h));
            from = 0.5f;
        } else {
            uat_step(&f, 50);
        }
        if (!holds || cancelled) UAT_BASE(&f, what);
        LNV_CHECK_EQ_INT(f.completed, cancelled ? 0 : 1);
        LNV_CHECK_OK(lnv_anim_retarget(f.driver, h, &v, 0));
        UAT_ANIM(&f, from, what); /* from where it was */
        LNV_CHECK_EQ_U64(f.ui->active_anim_count, 1u);
        uat_step(&f, 50);
        UAT_ANIM(&f, 0.5f * (from + to), what);
        uat_step(&f, 50);
        LNV_CHECK_EQ_INT(f.completed, cancelled ? 1 : 2);
        LNV_CHECK_EQ_INT(f.cancelled, cancelled ? 1 : 0);
        if (holds) UAT_ANIM(&f, to, what);
        else UAT_BASE(&f, what);
        uat_close(&f);
    }
}

/* Paused, waiting or running it keeps showing what it showed, and nobody is told anything. */
static void test_retarget_what_runs(void)
{
    AnimUi f;
    LnvAnimDesc d;
    LnvAnim h = {0u};
    LnvAnimValue v = lnv_anim_value_f32(0.9f);
    int told;
    LNV_REQUIRE(uat_open(&f));
    LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_OPACITY, 1.0f));
    uat_step(&f, 16);
    d = uat_desc(&f);
    LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &h));
    uat_step(&f, 0);
    uat_step(&f, 50);
    told = f.told;
    LNV_CHECK_OK(lnv_anim_retarget(f.driver, h, &v, 0));
    UAT_ANIM(&f, 0.5f, 0);
    LNV_CHECK_OK(lnv_anim_pause(f.driver, h));
    LNV_CHECK_OK(lnv_anim_retarget(f.driver, h, &v, 0));
    UAT_ANIM(&f, 0.5f, 1);
    LNV_CHECK_EQ_INT(f.told, told);
    uat_close(&f);
}

typedef struct UatJoin {
    int count, wrong;
    LnvPropId prop;
    float last;
} UatJoin;

/* Opacity as it is, of shadows the blur of the first one. */
static float uat_number(const LnvValue *v)
{
    if (v->type != LNV_VALUE_SHADOWS) return v->u.f;
    return v->u.shadows.count > 0u ? v->u.shadows.items[0].blur : 0.0f;
}

static void uat_on_join(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    UatJoin *j = (UatJoin *)user;
    const LnvValueChangedEventArgs *a = (const LnvValueChangedEventArgs *)ev->args;
    LNV_UNUSED(ui);
    if (a->property != j->prop) return;
    j->count++;
    if (fabsf(uat_number(&a->old_value) - j->last) > 1e-4f) j->wrong++;
    j->last = uat_number(&a->new_value);
}

static LnvValue uat_value(LnvPropId prop, LnvUiShadow *sh, float number)
{
    if (prop == LNV_PROP_OPACITY) return lnv_value_float(number);
    memset(sh, 0, sizeof(*sh));
    sh->blur = number;
    sh->color = lnv_color8(0, 0, 0, 255);
    return lnv_value_shadows(sh, 1u);
}

/* An animation without a duration, or without motion, takes the place of one that shows something: the property has its own
 * value at once, the widget is told once if that is another one, and the events end with it. */
static void test_animate_to_without_motion(void)
{
    static const LnvPropId props[] = {LNV_PROP_OPACITY, LNV_PROP_BOX_SHADOW};
    int what;
    for (what = 0; what < 8; ++what) {
        const LnvPropId prop = props[what & 1];
        const bool reduced = (what & 2) != 0, same = (what & 4) != 0;
        const float base = 0.75f, mid = same ? base : 0.5f;
        AnimUi f;
        LnvUiShadow sh;
        LnvValue v;
        LnvAnim h = {0u};
        UatJoin join;
        int *told;
        int before;
        LNV_REQUIRE(uat_open(&f));
        told = prop == LNV_PROP_OPACITY ? &f.told : &f.told_lists;
        v = uat_value(prop, &sh, base);
        LNV_CHECK_OK(lnv_node_set(f.ui, f.node, prop, &v));
        uat_step(&f, 16);
        memset(&join, 0, sizeof(join));
        join.prop = prop;
        join.last = base;
        LNV_CHECK_OK(lnv_node_on(f.ui, f.node, LNV_UI_EVENT_PROPERTY_CHANGED, 0u, uat_on_join, &join, NULL));
        v = uat_value(prop, &sh, 2.0f * mid - base);
        LNV_CHECK_OK(lnv_node_animate_to(f.ui, f.node, prop, &v, 100 * LNV_NS_PER_MS, lnv_easing_preset(LNV_EASE_LINEAR), &h));
        uat_step(&f, 0);
        uat_step(&f, 50);
        LNV_CHECK_OK(lnv_node_get(f.ui, f.node, prop, &v));
        LNV_CHECK_NEAR(uat_number(&v), mid, 1e-4f);
        LNV_CHECK_NEAR(join.last, mid, 1e-4f);
        before = *told;
        if (reduced) lnv_anim_driver_set_reduced_motion(f.driver, true);
        v = uat_value(prop, &sh, 0.25f);
        LNV_CHECK_OK(lnv_node_animate_to(f.ui, f.node, prop, &v, reduced ? 100 * LNV_NS_PER_MS : 0, lnv_easing_preset(LNV_EASE_LINEAR), NULL));
        LNV_CHECK_EQ_INT(*told, before + (same ? 0 : 1));
        LNV_CHECK_OK(lnv_node_get(f.ui, f.node, prop, &v));
        LNV_CHECK_NEAR(uat_number(&v), base, 1e-4f);
        before = *told;
        uat_step(&f, 16);
        uat_step(&f, 16);
        LNV_CHECK_EQ_INT(*told, before);
        LNV_CHECK_NEAR(join.last, base, 1e-4f);
        LNV_CHECK_EQ_INT(join.wrong, 0);
        if (lnv_test_current_failed()) printf("  case %d\n", what);
        uat_close(&f);
    }
}

typedef struct UatReentryLeak_ {
    LnvAnimDriver *driver;
    int mode;
    LnvAnim last_anim;
} UatReentryLeak_;

static void uat_reentry_leak_complete_(const LnvAnimCallbackInfo *info, void *user)
{
    UatReentryLeak_ *ctx = (UatReentryLeak_ *)user;
    ctx->last_anim = info->anim;
    if (ctx->mode == 0) {
        LNV_CHECK_OK(lnv_anim_cancel(ctx->driver, info->anim));
    } else if (ctx->mode == 1 || ctx->mode == 3) {
        LNV_CHECK_OK(lnv_anim_seek(ctx->driver, info->anim, 100 * LNV_NS_PER_MS));
    } else {
        LNV_CHECK_OK(lnv_anim_finish(ctx->driver, info->anim));
    }
}

/* KI-1260: Cancelling, seeking to end, or finishing an AUTO_DESTROY animation inside on_complete
 * must neither leak the UI slot nor leave an unowned AnimRec_ alive in LnvAnimDriver. */
static void test_recycled_callback_reentry_no_leak(void)
{
    int mode;
    for (mode = 0; mode < 4; ++mode) {
        AnimUi f;
        UatReentryLeak_ ctx;
        LnvAnimDesc d;
        LnvAllocStats warm, end_st;
        size_t warm_slots = 0u;
        int i;
        LNV_REQUIRE(uat_open(&f));
        LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_OPACITY, 1.0f));
        uat_step(&f, 16);
        memset(&warm, 0, sizeof(warm));
        memset(&ctx, 0, sizeof(ctx));
        ctx.driver = f.driver;
        ctx.mode = mode;

        for (i = 0; i < 80; ++i) {
            d = lnv_anim_desc_default();
            d.from = lnv_anim_value_f32(0.8f);
            d.to = lnv_anim_value_f32(0.2f);
            d.duration_ns = 100 * LNV_NS_PER_MS;
            d.easing = lnv_easing_preset(LNV_EASE_LINEAR);
            d.fill_mode = mode == 3 ? LNV_ANIM_FILL_FORWARDS : LNV_ANIM_FILL_NONE;
            d.flags = LNV_ANIM_AUTO_DESTROY;
            d.on_complete = uat_reentry_leak_complete_;
            d.user = &ctx;
            ctx.last_anim.id = 0u;
            LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, NULL));
            uat_step(&f, 0);
            uat_step(&f, 100);
            LNV_CHECK(ctx.last_anim.id != 0u);
            LNV_CHECK_EQ_INT(lnv_anim_state(f.driver, ctx.last_anim), LNV_ANIM_STATE_INVALID);
            if (mode == 3) {
                LNV_CHECK_NEAR(lnv_node_get_float(f.ui, f.node, LNV_PROP_OPACITY), 0.2f, 1e-4f);
            } else {
                LNV_CHECK_EQ_U64(lnv_ui_get_node_(f.ui, f.node)->first_anim_slot, LNV_UI_ANIM_SLOT_NONE);
            }
            if (i == 4) {
                warm_slots = f.ui->anim_slots.count;
                lnv_tracking_allocator_stats(&f.tracker, &warm);
            }
        }
        lnv_tracking_allocator_stats(&f.tracker, &end_st);
        LNV_CHECK_EQ_U64(f.ui->anim_slots.count, warm_slots);
        LNV_CHECK_EQ_U64(end_st.live_bytes, warm.live_bytes);
        uat_close(&f);
    }
}

/* KI-1261: (1) Replacing a completed FILL_FORWARDS animation keeps the caller's handle valid and
 * decrements active_anim_count on completion; (2) a completed handleless FILL_FORWARDS animation still
 * counts as an explicit animation so style transitions cannot overwrite its held end value. */
static void test_fill_forwards_replace_and_transitions(void)
{
    /* 1. Completed FILL_FORWARDS with handle: replacing it keeps handle valid in FINISHED state. */
    {
        AnimUi f;
        LnvAnimDesc d;
        LnvAnim a1 = {0u}, a2 = {0u};
        LNV_REQUIRE(uat_open(&f));
        LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_OPACITY, 1.0f));
        uat_step(&f, 16);
        d = uat_desc(&f);
        d.from = lnv_anim_value_f32(0.8f);
        d.to = lnv_anim_value_f32(0.3f);
        d.fill_mode = LNV_ANIM_FILL_FORWARDS;
        LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &a1));
        uat_step(&f, 0);
        uat_step(&f, 100);
        LNV_CHECK_EQ_INT(lnv_anim_state(f.driver, a1), LNV_ANIM_STATE_FINISHED);
        LNV_CHECK_EQ_U64(f.ui->active_anim_count, 0u);
        LNV_CHECK_NEAR(lnv_node_get_float(f.ui, f.node, LNV_PROP_OPACITY), 0.3f, 1e-4f);

        d.from = lnv_anim_value_f32(0.9f);
        d.to = lnv_anim_value_f32(0.4f);
        d.fill_mode = LNV_ANIM_FILL_NONE;
        LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &a2));
        LNV_CHECK_EQ_INT(lnv_anim_state(f.driver, a1), LNV_ANIM_STATE_FINISHED);
        LNV_CHECK_EQ_U64(f.ui->active_anim_count, 1u);
        uat_step(&f, 0);
        uat_step(&f, 50);
        LNV_CHECK_NEAR(lnv_node_get_float(f.ui, f.node, LNV_PROP_OPACITY), 0.65f, 1e-4f);
        lnv_anim_destroy(f.driver, a1);
        lnv_anim_destroy(f.driver, a2);
        LNV_CHECK_EQ_U64(f.ui->active_anim_count, 0u);
        uat_close(&f);
    }

    /* 2. Completed handleless FILL_FORWARDS: style transitions must not clobber the held value. */
    {
        AnimUi f;
        LnvAnimDesc d;
        LNV_REQUIRE(uat_open(&f));
        uat_theme(&f);
        uat_step(&f, 16);
        d = uat_desc(&f);
        d.from = lnv_anim_value_f32(0.8f);
        d.to = lnv_anim_value_f32(0.3f);
        d.fill_mode = LNV_ANIM_FILL_FORWARDS;
        LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, NULL));
        uat_step(&f, 0);
        uat_step(&f, 100);
        LNV_CHECK_EQ_U64(f.ui->active_anim_count, 0u);
        LNV_CHECK_NEAR(lnv_node_get_float(f.ui, f.node, LNV_PROP_OPACITY), 0.3f, 1e-4f);

        LNV_CHECK_OK(lnv_node_set_state(f.ui, f.node, LNV_STATE_CHECKED, true));
        uat_step(&f, 0);
        uat_step(&f, 50);
        LNV_CHECK_NEAR(lnv_node_get_float(f.ui, f.node, LNV_PROP_OPACITY), 0.3f, 1e-4f);
        uat_step(&f, 50);
        LNV_CHECK_NEAR(lnv_node_get_float(f.ui, f.node, LNV_PROP_OPACITY), 0.3f, 1e-4f);

        /* Explicit animation still replaces the held value. */
        d.from = lnv_anim_value_f32(0.9f);
        d.to = lnv_anim_value_f32(0.7f);
        d.fill_mode = LNV_ANIM_FILL_NONE;
        LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, NULL));
        uat_step(&f, 0);
        uat_step(&f, 100);
        LNV_CHECK_NEAR(lnv_node_get_float(f.ui, f.node, LNV_PROP_OPACITY), 0.5f, 1e-4f);
        LNV_CHECK_EQ_U64(f.ui->active_anim_count, 0u);
        uat_close(&f);
    }
}

/* KI-2066: seek, finish, and cancel during layout/draw must defer UI property/slot mutations and
 * property_changed to the next update (lnv_uianim_run_late_) while still firing user callbacks synchronously. */
static void test_seek_finish_cancel_while_read_only(void)
{
    /* 1. seek while read-only (paused animation so next step's clock alone would not re-emit). */
    {
        AnimUi f;
        LnvAnimDesc d;
        LnvAnim h = {0u};
        int told;
        LNV_REQUIRE(uat_open(&f));
        LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_OPACITY, 1.0f));
        uat_step(&f, 16);
        d = uat_desc(&f);
        LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &h));
        uat_step(&f, 0);
        uat_step(&f, 50);
        LNV_CHECK_OK(lnv_anim_pause(f.driver, h));
        UAT_ANIM(&f, 0.5f, 1);

        told = f.told;
        f.victim = h;
        f.seek_ns = 80 * LNV_NS_PER_MS;
        f.act = UA_SEEK_RO;
        f.act_in = UA_IN_MEASURE;
        LNV_CHECK_OK(lnv_node_set_length(f.ui, f.node, LNV_PROP_WIDTH, lnv_length_auto()));
        uat_step(&f, 0);
        LNV_CHECK_EQ_INT(f.act, UA_NOTHING);
        UAT_ANIM(&f, 0.5f, 2); /* unchanged during layout */
        LNV_CHECK_EQ_INT(f.told, told);
        LNV_CHECK(lnv_ui_needs_frame(f.ui, NULL));

        uat_step(&f, 0);
        UAT_ANIM(&f, 0.32f, 3);
        LNV_CHECK_EQ_INT(f.told, told + 1);
        uat_close(&f);
    }

    /* 2. finish while read-only: FILL_NONE, FILL_FORWARDS + AUTO_DESTROY, and finish-then-cancel. */
    {
        int mode;
        for (mode = 0; mode < 4; ++mode) {
            AnimUi f;
            LnvAnimDesc d;
            LnvAnim h = {0u};
            int told;
            LNV_REQUIRE(uat_open(&f));
            LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_OPACITY, 1.0f));
            uat_step(&f, 16);
            d = uat_desc(&f);
            if (mode == 1) {
                d.fill_mode = LNV_ANIM_FILL_FORWARDS;
                d.flags |= LNV_ANIM_AUTO_DESTROY;
            } else if (mode == 2) {
                d.fill_mode = LNV_ANIM_FILL_BOTH;
                d.delay_ns = 100 * LNV_NS_PER_MS;
                d.flags |= LNV_ANIM_AUTO_DESTROY;
            } else if (mode == 3) {
                d.fill_mode = LNV_ANIM_FILL_FORWARDS;
            }
            LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &h));
            uat_step(&f, 0);
            uat_step(&f, mode == 2 ? 150 : 50);
            UAT_ANIM(&f, 0.5f, 10 + mode);

            told = f.told;
            f.victim = h;
            f.act = (mode == 3) ? UA_FINISH_CANCEL_RO : UA_FINISH_RO;
            f.act_in = UA_IN_MEASURE;
            if (mode == 2) {
                /* on_complete restarts the AUTO_DESTROY animation via lnv_anim_play. */
                f.act_on_complete = UA_PLAY;
            }
            LNV_CHECK_OK(lnv_node_set_length(f.ui, f.node, LNV_PROP_WIDTH, lnv_length_auto()));
            uat_step(&f, 0);
            LNV_CHECK_EQ_INT(f.act, UA_NOTHING);
            LNV_CHECK_EQ_INT(f.completed, 1);
            if (mode == 3) LNV_CHECK_EQ_INT(f.cancelled, 1);
            UAT_ANIM(&f, 0.5f, 20 + mode); /* unchanged during layout */
            LNV_CHECK_EQ_INT(f.told, told);
            LNV_CHECK(lnv_ui_needs_frame(f.ui, NULL));
            if (mode == 1) LNV_CHECK_EQ_INT(lnv_anim_state(f.driver, h), LNV_ANIM_STATE_INVALID);

            uat_step(&f, 10);
            if (mode == 0 || mode == 3) {
                UAT_BASE(&f, 30 + mode);
                LNV_CHECK_EQ_U64(f.ui->active_anim_count, 0u);
                LNV_CHECK_EQ_INT(f.told, told + 1);
            } else if (mode == 1) {
                UAT_ANIM(&f, 0.2f, 31);
                LNV_CHECK_EQ_U64(f.ui->active_anim_count, 0u);
                LNV_CHECK_EQ_INT(f.told, told + 1);
            } else {
                UAT_ANIM(&f, 0.8f, 32); /* restarted BACKWARDS animation during delay */
                LNV_CHECK_EQ_U64(f.ui->active_anim_count, 1u);
                LNV_CHECK_EQ_INT(f.told, told + 1);
                LNV_CHECK_OK(lnv_anim_cancel(f.driver, h));
            }
            uat_close(&f);
        }
    }

    /* 3. cancel while read-only: running + AUTO_DESTROY, holding FILL_FORWARDS, and destroy UI before next update. */
    {
        int mode;
        for (mode = 0; mode < 3; ++mode) {
            AnimUi f;
            LnvAnimDesc d;
            LnvAnim h = {0u};
            int told;
            LNV_REQUIRE(uat_open(&f));
            LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_OPACITY, 1.0f));
            uat_step(&f, 16);
            d = uat_desc(&f);
            if (mode == 0 || mode == 2) d.flags |= LNV_ANIM_AUTO_DESTROY;
            if (mode == 1) d.fill_mode = LNV_ANIM_FILL_FORWARDS;
            LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &h));
            uat_step(&f, 0);
            uat_step(&f, mode == 1 ? 100 : 50);
            UAT_ANIM(&f, mode == 1 ? 0.2f : 0.5f, 40 + mode);

            told = f.told;
            f.victim = h;
            f.act = UA_CANCEL_RO;
            f.act_in = UA_IN_MEASURE;
            LNV_CHECK_OK(lnv_node_set_length(f.ui, f.node, LNV_PROP_WIDTH, lnv_length_auto()));
            uat_step(&f, 0);
            LNV_CHECK_EQ_INT(f.act, UA_NOTHING);
            LNV_CHECK_EQ_INT(f.cancelled, 1);
            UAT_ANIM(&f, mode == 1 ? 0.2f : 0.5f, 50 + mode); /* unchanged during layout */
            LNV_CHECK_EQ_INT(f.told, told);
            LNV_CHECK(lnv_ui_needs_frame(f.ui, NULL));

            if (mode != 2) {
                uat_step(&f, 0);
                UAT_BASE(&f, 60 + mode);
                LNV_CHECK_EQ_INT(f.told, told + 1);
                LNV_CHECK_EQ_U64(f.ui->active_anim_count, 0u);
            }
            uat_close(&f);
        }
    }

    /* 4. Synchronous cancel after read-only finish (draw phase) must supersede pending HOLD. */
    {
        AnimUi f;
        LnvAnimDesc d;
        LnvAnim h = {0u};
        int told;
        LNV_REQUIRE(uat_open(&f));
        LNV_CHECK_OK(lnv_node_set_float(f.ui, f.node, LNV_PROP_OPACITY, 1.0f));
        uat_step(&f, 16);
        d = uat_desc(&f);
        d.fill_mode = LNV_ANIM_FILL_FORWARDS;
        LNV_CHECK_OK(lnv_node_animate(f.ui, f.node, LNV_PROP_OPACITY, &d, &h));
        uat_step(&f, 0);
        uat_step(&f, 50);
        UAT_ANIM(&f, 0.5f, 70);

        told = f.told;
        f.ui->in_draw = true;
        LNV_CHECK_OK(lnv_anim_finish(f.driver, h));
        f.ui->in_draw = false;
        LNV_CHECK_EQ_INT(f.completed, 1);
        UAT_ANIM(&f, 0.5f, 71);
        LNV_CHECK_EQ_INT(f.told, told);

        /* Cancel synchronously before the next update; next update must NOT resurrect the pending HOLD. */
        LNV_CHECK_OK(lnv_anim_cancel(f.driver, h));
        LNV_CHECK_EQ_INT(f.cancelled, 1);
        UAT_BASE(&f, 72);
        uat_step(&f, 0);
        UAT_BASE(&f, 73);
        uat_close(&f);
    }
}

LNV_TEST_SUITE(ui_anim) = {
    {"ui.anim.destroy", test_destroy},
    {"ui.anim.destroy_other_values", test_destroy_other_values},
    {"ui.anim.destroy_in_callbacks", test_destroy_in_callbacks},
    {"ui.anim.node_goes_in_the_last_step", test_node_goes_in_the_last_step},
    {"ui.anim.destroy_while_waiting", test_destroy_while_waiting},
    {"ui.anim.finish", test_finish},
    {"ui.anim.play_again_in_on_complete", test_play_again_in_on_complete},
    {"ui.anim.destroy_while_read_only", test_destroy_while_read_only},
    {"ui.anim.seek", test_seek},
    {"ui.anim.seek_back_into_the_delay", test_seek_back_into_the_delay},
    {"ui.anim.seek_to_the_end_lets_transitions_in", test_seek_to_the_end_lets_transitions_in},
    {"ui.anim.play_again", test_play_again},
    {"ui.anim.over_goes", test_over_goes},
    {"ui.anim.play_again_and_transitions", test_play_again_and_transitions},
    {"ui.anim.play_again_recycled", test_play_again_recycled},
    {"ui.anim.play_again_waits", test_play_again_waits},
    {"ui.anim.play_while_read_only", test_play_while_read_only},
    {"ui.anim.play_without_motion", test_play_without_motion},
    {"ui.anim.retarget_what_is_over", test_retarget_what_is_over},
    {"ui.anim.retarget_what_runs", test_retarget_what_runs},
    {"ui.anim.animate_to_without_motion", test_animate_to_without_motion},
    {"ui.anim.told_of_the_start", test_told_of_the_start},
    {"ui.anim.told_of_the_start_of_lists", test_told_of_the_start_of_lists},
    {"ui.anim.events_of_values_in_between", test_events_of_values_in_between},
    {"ui.anim.recycled_callback_reentry_no_leak", test_recycled_callback_reentry_no_leak},
    {"ui.anim.fill_forwards_replace_and_transitions", test_fill_forwards_replace_and_transitions},
    {"ui.anim.seek_finish_cancel_while_read_only", test_seek_finish_cancel_while_read_only},
};
LNV_TEST_SUITE_COUNT(ui_anim);
