/*
 * Tests: what VoiceOver finds in a window on iOS (T7-A11Y-01, RFC-0059 §3, §7). In the process, as there is no VoiceOver in a simulator:
 * the view is asked what the system would ask it, and the notifications come here. The rules themselves are tested everywhere (ui.reader).
 * Manual reference counting (ADR-0012).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "a11y_bridge.h"
#include "a11y_ios_test.h"
#include "lunivect/ui_widgets.h"
#include "lunivect/ui_workbench.h"

#import <UIKit/UIKit.h>

#include <stdio.h>
#include <string.h>

/* ==== What the system hears =================================================================== */

#define AX_HEARD_ 32u

static struct {
    uint32_t count;
    UIAccessibilityNotifications what[AX_HEARD_];
    id with[AX_HEARD_];
} g_heard;

static void heard(UIAccessibilityNotifications what, id with)
{
    if (g_heard.count >= AX_HEARD_) return;
    g_heard.what[g_heard.count] = what;
    g_heard.with[g_heard.count] = [with retain];
    g_heard.count += 1u;
}

static void heard_clear(void)
{
    uint32_t i;
    for (i = 0u; i < g_heard.count; ++i) [g_heard.with[i] release];
    memset(&g_heard, 0, sizeof(g_heard));
}

/* What came with the last one of this kind; `*out_times`: how many there were. */
static id heard_last(UIAccessibilityNotifications what, uint32_t *out_times)
{
    uint32_t i;
    id with = nil;
    *out_times = 0u;
    for (i = 0u; i < g_heard.count; ++i) {
        if (g_heard.what[i] != what) continue;
        with = g_heard.with[i];
        *out_times += 1u;
    }
    return with;
}

/* ==== A window ================================================================================ */

typedef struct Ax {
    LnvTrackingAllocator own;            /* of the bridge, and of nothing else */
    LnvContext *ctx;
    LnvUi *ui;
    LnvNode page;                        /* holds what a test adds */
    UIView *view;
    LnvA11yBridge_ *b;
    int64_t t;
    uint32_t kicks, backs, clicks;
    bool goes_back;
} Ax;

static void ax_kick(void *user) { ((Ax *)user)->kicks += 1u; }
static bool ax_back(void *user)
{
    ((Ax *)user)->backs += 1u;
    return ((Ax *)user)->goes_back;
}

static uint64_t ax_blocks(Ax *x)
{
    LnvAllocStats st;
    lnv_tracking_allocator_stats(&x->own, &st);
    return st.live_count;
}

static bool ax_open(Ax *x)
{
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvA11yHost_ host;
    memset(x, 0, sizeof(*x));
    host.user = x;
    host.kick = ax_kick;
    host.back = ax_back;
    LNV_CHECK_OK(lnv_tracking_allocator_init(&x->own, NULL));
    if (lnv_context_create(NULL, &x->ctx) != LNV_OK || lnv_ui_create(x->ctx, &ud, &x->ui) != LNV_OK) {
        lnv_test_fail(__FILE__, __LINE__, "no UI");
        return false;
    }
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(x->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED));
    LNV_CHECK_OK(lnv_node_create(x->ui, LNV_WIDGET_COLUMN, &x->page));           /* in the root alone they would all lie on each other */
    LNV_CHECK_OK(lnv_node_append(x->ui, lnv_ui_root(x->ui), x->page));
    /* The class of the view in a window of the platform; there is none here. */
    x->view = [[NSClassFromString(@"LnvIosView_") alloc] initWithFrame:CGRectMake(0.0, 0.0, 400.0, 600.0)];
    x->b = lnv_a11y_bridge_create_(x->ui, &x->own.iface, x->view, &host);
    lnv_a11y_ios_set_post_(heard);
    heard_clear();
    if (x->view == nil || x->b == NULL) lnv_test_fail(__FILE__, __LINE__, "no view, or no bridge");
    return x->view != nil && x->b != NULL;
}

static void ax_close(Ax *x)
{
    lnv_a11y_bridge_destroy_(x->b);
    LNV_CHECK_EQ_U64(ax_blocks(x), 0u);
    LNV_CHECK(x->view.accessibilityElements == nil && ![x->view accessibilityPerformEscape]);
    lnv_ui_destroy(x->ui);
    lnv_context_destroy(x->ctx);
    [x->view release];
    lnv_a11y_ios_set_post_(NULL);
    heard_clear();
    lnv_tracking_allocator_destroy(&x->own);
}

static void ax_update(Ax *x)
{
    LnvUiFrameInfo fi = lnv_ui_frame_info_default();
    x->t += LNV_NS_PER_SEC / 60;
    fi.width = 400.0f;
    fi.height = 600.0f;
    fi.time_ns = x->t;
    lnv_a11y_bridge_hold_(x->b);
    LNV_CHECK_OK(lnv_ui_begin_frame(x->ui, &fi));
    LNV_CHECK_OK(lnv_ui_update(x->ui));
    lnv_a11y_bridge_update_(x->b, x->t, 1.0f);
}

static LnvNode ax_add(Ax *x, LnvWidgetClassId id, LnvNode parent, const char *name)
{
    LnvNode n = {0u};
    const bool text = id == LNV_WIDGET_TEXT || id == LNV_WIDGET_BUTTON;
    LNV_CHECK_OK(lnv_node_create(x->ui, id, &n));
    if (name != NULL) LNV_CHECK_OK(lnv_node_set_string(x->ui, n, text ? LNV_PROP_TEXT : LNV_PROP_ACCESSIBLE_NAME, name));
    LNV_CHECK_OK(lnv_node_set_length(x->ui, n, LNV_PROP_WIDTH, lnv_length_dp(200.0f)));
    LNV_CHECK_OK(lnv_node_set_length(x->ui, n, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_append(x->ui, parent, n));
    return n;
}

static void ax_clicked(LnvUi *ui, LnvUiEvent *e, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(e);
    ((Ax *)user)->clicks += 1u;
}

/* The one that is read as that; nil: there is none. Lists are looked into. */
static id ax_find(NSArray *in, const char *name)
{
    for (id e in in) {
        if (![e isAccessibilityElement]) {
            id found = ax_find([e accessibilityElements], name);
            if (found != nil) return found;
        } else if ([[e accessibilityLabel] isEqualToString:[NSString stringWithUTF8String:name]]) {
            return e;
        }
    }
    return nil;
}

static id ax_at(Ax *x, const char *name)
{
    id e = ax_find(x->view.accessibilityElements, name);
    if (e == nil) lnv_test_failf(__FILE__, __LINE__, "nothing is called \"%s\"", name);
    return e;
}

#define AX_HAS_(e, trait) (([(e) accessibilityTraits] & (trait)) != 0u)

/* ==== The tests =============================================================================== */

/* While nobody asks there is only the bridge itself, whatever the window does; and when nobody listens any more it is so again. */
static void test_nobody_asks(void)
{
    @autoreleasepool {
        Ax x;
        LnvAllocStats st;
        uint32_t i;
        if (!ax_open(&x)) return;
        for (i = 0u; i < 5u; ++i) {
            ax_add(&x, LNV_WIDGET_BUTTON, x.page, "Go");
            ax_update(&x);
        }
        lnv_tracking_allocator_stats(&x.own, &st);
        LNV_CHECK(st.live_count == 1u && st.total_count == 1u);
        LNV_CHECK_EQ_U64(g_heard.count, 0u);

        @autoreleasepool {
            LNV_CHECK_EQ_U64(x.view.accessibilityElements.count, 5u);
        }
        LNV_CHECK(ax_blocks(&x) > 1u);
        LNV_CHECK(!UIAccessibilityIsVoiceOverRunning());
        lnv_a11y_bridge_rest_(x.b);
        LNV_CHECK_EQ_U64(ax_blocks(&x), 1u);
        ax_add(&x, LNV_WIDGET_BUTTON, x.page, "Go");
        ax_update(&x);
        LNV_CHECK_EQ_U64(g_heard.count, 0u);
        LNV_CHECK_EQ_U64(x.view.accessibilityElements.count, 6u);       /* and it begins once more */
        ax_close(&x);
    }
}

/* From one to the next, as a swipe does it. */
static void test_walk(void)
{
    @autoreleasepool {
        static const char *const names[] = {"News", "Save", "Wi-Fi", "All songs", "Volume", "Copying", "A cat", "Name", "Not now"};
        Ax x;
        LnvNode title, save, wifi, volume, name, off;
        NSArray *all;
        NSString *was;
        id e;
        uint32_t i;
        CGFloat y = -1.0;
        if (!ax_open(&x)) return;
        title = ax_add(&x, LNV_WIDGET_TEXT, x.page, "News");
        LNV_CHECK_OK(lnv_node_set_int(x.ui, title, LNV_PROP_ACCESSIBLE_HEADING, 1));
        save = ax_add(&x, LNV_WIDGET_BUTTON, x.page, "Save");
        LNV_CHECK_OK(lnv_node_on(x.ui, save, LNV_UI_EVENT_CLICK, 0u, ax_clicked, &x, NULL));
        LNV_CHECK_OK(lnv_node_set_string(x.ui, save, LNV_PROP_ACCESSIBLE_DESCRIPTION, "To this phone"));
        wifi = ax_add(&x, LNV_WIDGET_SWITCH, x.page, "Wi-Fi");
        LNV_CHECK_OK(lnv_node_set_bool(x.ui, ax_add(&x, LNV_WIDGET_CHECK_BOX, x.page, "All songs"), LNV_PROP_INDETERMINATE, true));
        volume = ax_add(&x, LNV_WIDGET_SLIDER, x.page, "Volume");
        LNV_CHECK_OK(lnv_node_set_float(x.ui, volume, LNV_PROP_MAX, 1.0f));
        LNV_CHECK_OK(lnv_node_set_float(x.ui, volume, LNV_PROP_VALUE, 0.5f));
        LNV_CHECK_OK(lnv_node_on(x.ui, volume, LNV_UI_EVENT_CHANGE, 0u, ax_clicked, &x, NULL));
        (void)ax_add(&x, LNV_WIDGET_PROGRESS_BAR, x.page, "Copying");
        (void)ax_add(&x, LNV_WIDGET_IMAGE, x.page, "A cat");
        name = ax_add(&x, LNV_WIDGET_TEXT_FIELD, x.page, NULL);
        LNV_CHECK_OK(lnv_node_set_string(x.ui, name, LNV_PROP_PLACEHOLDER, "Name"));
        off = ax_add(&x, LNV_WIDGET_BUTTON, x.page, "Not now");
        LNV_CHECK_OK(lnv_node_set_bool(x.ui, off, LNV_PROP_ENABLED, false));
        ax_update(&x);

        all = x.view.accessibilityElements;
        LNV_CHECK_EQ_U64(all.count, LNV_ARRAY_COUNT(names));
        for (i = 0u; i < LNV_ARRAY_COUNT(names) && i < all.count; ++i) {
            const CGRect box = [all[i] accessibilityFrame];
            if (![[all[i] accessibilityLabel] isEqualToString:[NSString stringWithUTF8String:names[i]]]) {
                lnv_test_failf(__FILE__, __LINE__, "number %u is \"%s\", not \"%s\"", (unsigned)i, [all[i] accessibilityLabel].UTF8String, names[i]);
            }
            LNV_CHECK([all[i] isAccessibilityElement] && [all[i] accessibilityContainer] == x.view);
            LNV_CHECK(box.size.width == 200.0 && box.size.height == 40.0 && box.origin.y > y);
            y = box.origin.y;
        }
        LNV_CHECK(x.view.accessibilityElements == all);                 /* the same answer until something has changed */

        e = ax_at(&x, "News");
        LNV_CHECK(AX_HAS_(e, UIAccessibilityTraitHeader) && AX_HAS_(e, UIAccessibilityTraitStaticText) && !AX_HAS_(e, UIAccessibilityTraitButton));
        e = ax_at(&x, "Save");
        LNV_CHECK(AX_HAS_(e, UIAccessibilityTraitButton) && [[e accessibilityHint] isEqualToString:@"To this phone"]);
        LNV_CHECK([e accessibilityActivate] && x.clicks == 1u && x.kicks != 0u);
        LNV_CHECK(AX_HAS_(ax_at(&x, "A cat"), UIAccessibilityTraitImage));
        LNV_CHECK(AX_HAS_(ax_at(&x, "Copying"), UIAccessibilityTraitUpdatesFrequently));

        LNV_CHECK([[ax_at(&x, "All songs") accessibilityValue] isEqualToString:@"Partly checked"]);
        e = ax_at(&x, "Wi-Fi");
        if (@available(iOS 17.0, *)) {
            LNV_CHECK(AX_HAS_(e, UIAccessibilityTraitToggleButton) && [[e accessibilityValue] isEqualToString:@"0"]);
            LNV_CHECK([e accessibilityActivate] && [[e accessibilityValue] isEqualToString:@"1"]);
        } else {
            LNV_CHECK(!AX_HAS_(e, UIAccessibilityTraitSelected) && [e accessibilityActivate] && AX_HAS_(e, UIAccessibilityTraitSelected));
        }
        LNV_CHECK(lnv_node_get_bool(x.ui, wifi, LNV_PROP_CHECKED));

        e = ax_at(&x, "Volume");
        was = [[[e accessibilityValue] copy] autorelease];
        LNV_CHECK(AX_HAS_(e, UIAccessibilityTraitAdjustable) && [was isEqualToString:@"50%"]);
        [e accessibilityIncrement];
        LNV_CHECK([[e accessibilityValue] isEqualToString:@"60%"] && x.clicks == 2u);      /* and the application has been told */
        [e accessibilityDecrement];
        LNV_CHECK([[e accessibilityValue] isEqualToString:was]);

        /* The keyboard comes with a tap, which is what the system does if nobody has done anything. */
        LNV_CHECK(![ax_at(&x, "Name") accessibilityActivate]);
        e = ax_at(&x, "Not now");
        LNV_CHECK(AX_HAS_(e, UIAccessibilityTraitNotEnabled) && ![e accessibilityActivate]);
        if (@available(iOS 18.0, *)) {
            const LnvRect at = lnv_node_window_bounds(x.ui, save);
            LNV_CHECK([x.view accessibilityHitTest:CGPointMake(at.x + 100.0f, at.y + 20.0f) withEvent:nil] == ax_at(&x, "Save"));
            LNV_CHECK([x.view accessibilityHitTest:CGPointMake(390.0, 590.0) withEvent:nil] == nil);
        }
        ax_close(&x);
    }
}

typedef struct AxModel {
    LnvListModel base;
    uint32_t count;
} AxModel;

static uint32_t am_count(const LnvListModel *m) { return ((const AxModel *)m)->count; }
static uint64_t am_key(const LnvListModel *m, uint32_t i) { LNV_UNUSED(m); return (uint64_t)i + 1u; }
static uint32_t am_index(const LnvListModel *m, uint64_t key) { return key >= 1u && key <= am_count(m) ? (uint32_t)key - 1u : LNV_LIST_NO_INDEX; }
static LnvResult am_subscribe(LnvListModel *m, LnvListModelChangedFn fn, void *user, uint64_t *token)
{
    LNV_UNUSED(m);
    LNV_UNUSED(fn);
    LNV_UNUSED(user);
    *token = 1u;
    return LNV_OK;
}
static void am_unsubscribe(LnvListModel *m, uint64_t token) { LNV_UNUSED(m); LNV_UNUSED(token); }
static const LnvListModelVtbl k_am = {sizeof(LnvListModelVtbl), am_count, am_key, NULL, am_index, am_subscribe, am_unsubscribe};

static LnvResult al_create(LnvUi *ui, uint32_t type, void *user, LnvNode *out)
{
    LNV_UNUSED(type);
    LNV_UNUSED(user);
    return lnv_node_create(ui, LNV_WIDGET_TEXT, out);
}
static void al_bind(LnvUi *ui, LnvNode row, const LnvListModel *m, uint32_t index, void *user)
{
    char text[32];
    LNV_UNUSED(m);
    LNV_UNUSED(user);
    (void)snprintf(text, sizeof(text), "row %u", (unsigned)index + 1u);
    LNV_CHECK_OK(lnv_node_set_string(ui, row, LNV_PROP_TEXT, text));
}

/* A list is one place with places in it. Its rows come as the cursor gets there, and each one stays the same object. */
static void test_list(void)
{
    @autoreleasepool {
        static AxModel m;
        Ax x;
        LnvListViewDelegate del = lnv_list_view_delegate_default();
        LnvNode list;
        NSArray *all;
        id group, second, page;
        uint32_t i, times;
        if (!ax_open(&x)) return;
        m.base.vtbl = &k_am;
        m.count = 50u;
        del.create_item = al_create;
        del.bind_item = al_bind;
        ax_add(&x, LNV_WIDGET_BUTTON, x.page, "Before");
        list = ax_add(&x, LNV_WIDGET_LIST_VIEW, x.page, "Songs");
        LNV_CHECK_OK(lnv_node_set_length(x.ui, list, LNV_PROP_HEIGHT, lnv_length_dp(200.0f)));
        LNV_CHECK_OK(lnv_node_set_float(x.ui, list, LNV_PROP_ITEM_EXTENT, 40.0f));
        LNV_CHECK_OK(lnv_list_view_set_delegate(x.ui, list, &del));
        LNV_CHECK_OK(lnv_list_view_set_model(x.ui, list, &m.base));
        ax_add(&x, LNV_WIDGET_BUTTON, x.page, "After");
        for (i = 0u; i < 3u; ++i) ax_update(&x);

        all = x.view.accessibilityElements;
        LNV_REQUIRE(all.count == 3u);
        group = all[1];
        LNV_CHECK(![group isAccessibilityElement] && [group accessibilityContainerType] == UIAccessibilityContainerTypeList);
        LNV_CHECK([[group accessibilityLabel] isEqualToString:@"Songs"] && [group accessibilityElements].count >= 5u);
        LNV_CHECK([group accessibilityFrame].size.height == 200.0);
        lnv_a11y_bridge_hold_(x.b);                                      /* asked during an update: where it was last */
        LNV_CHECK([group accessibilityFrame].size.height == 200.0 && [group accessibilityFrame].size.width == 200.0);
        ax_update(&x);
        second = ax_at(&x, "row 2");
        LNV_CHECK([second accessibilityContainer] == group && [[second accessibilityValue] isEqualToString:@"2 of 50"]);

        LNV_CHECK(![second accessibilityScroll:UIAccessibilityScrollDirectionUp]);
        LNV_CHECK(![second accessibilityScroll:UIAccessibilityScrollDirectionLeft] && ![second accessibilityScroll:UIAccessibilityScrollDirectionRight]);
        LNV_CHECK_EQ_U64(g_heard.count, 0u);
        LNV_CHECK([second accessibilityScroll:UIAccessibilityScrollDirectionDown]);
        page = heard_last(UIAccessibilityPageScrolledNotification, &times);
        LNV_CHECK(times == 1u && [page isKindOfClass:[NSString class]] && [page hasPrefix:@"2 of "]);
        for (i = 0u; i < 60u; ++i) ax_update(&x);
        LNV_CHECK([group accessibilityScroll:UIAccessibilityScrollDirectionPrevious]);
        for (i = 0u; i < 60u; ++i) ax_update(&x);
        LNV_CHECK(ax_at(&x, "row 1") != nil && [x.view.accessibilityElements objectAtIndex:1u] == group);

        /* The cursor goes down: before it is at the last row there is another one. */
        for (i = 1u; i <= 20u; ++i) {
            char name[32];
            uint32_t tries;
            id row = nil;
            (void)snprintf(name, sizeof(name), "row %u", (unsigned)i);
            for (tries = 0u; tries < 40u && row == nil; ++tries) {
                row = ax_find(x.view.accessibilityElements, name);
                if (row == nil) ax_update(&x);
            }
            if (row == nil) {
                lnv_test_failf(__FILE__, __LINE__, "%s never comes", name);
                break;
            }
            [row accessibilityElementDidBecomeFocused];
            ax_update(&x);
            LNV_CHECK(ax_find(x.view.accessibilityElements, name) == row);
        }
        LNV_CHECK(![second isAccessibilityElement] || ![[second accessibilityLabel] isEqualToString:@"row 20"]);      /* the node of row 2 is another one now */
        ax_close(&x);
    }
}

/* What is told, and where the cursor goes with it. */
static void test_news(void)
{
    @autoreleasepool {
        Ax x;
        LnvNode first, second, dialog = {0u};
        NSAttributedString *say;
        id to;
        uint32_t times, i;
        if (!ax_open(&x)) return;
        first = ax_add(&x, LNV_WIDGET_BUTTON, x.page, "First");
        second = ax_add(&x, LNV_WIDGET_BUTTON, x.page, "Second");
        ax_update(&x);
        [ax_at(&x, "First") accessibilityElementDidBecomeFocused];
        ax_update(&x);
        LNV_CHECK_EQ_U64(g_heard.count, 0u);

        /* A name that is another one is not told: the element would be read from the beginning again. */
        LNV_CHECK_OK(lnv_node_set_string(x.ui, first, LNV_PROP_TEXT, "First of all"));
        ax_update(&x);
        LNV_CHECK_EQ_U64(g_heard.count, 0u);
        LNV_CHECK(ax_at(&x, "First of all") != nil);

        /* What the cursor is on is gone: the next one takes its place. */
        lnv_node_destroy(x.ui, first);
        ax_update(&x);
        to = heard_last(UIAccessibilityLayoutChangedNotification, &times);
        LNV_CHECK(times == 1u && g_heard.count == 1u && to != nil && to == ax_at(&x, "Second"));
        heard_clear();

        LNV_CHECK_OK(lnv_node_create(x.ui, LNV_WIDGET_DIALOG, &dialog));
        ax_add(&x, LNV_WIDGET_BUTTON, dialog, "Yes");
        LNV_CHECK_OK(lnv_dialog_open(x.ui, dialog, second));
        ax_update(&x);
        ax_update(&x);
        to = heard_last(UIAccessibilityScreenChangedNotification, &times);
        LNV_CHECK(times == 1u && to != nil && ax_find(x.view.accessibilityElements, "Yes") != nil && ax_find(x.view.accessibilityElements, "Second") == nil);
        heard_clear();
        lnv_dialog_close(x.ui, dialog, 0);
        for (i = 0u; i < 60u; ++i) ax_update(&x);
        to = heard_last(UIAccessibilityScreenChangedNotification, &times);
        LNV_CHECK(times == 1u && to != nil && to == ax_at(&x, "Second"));   /* back to where it was */
        heard_clear();

        /* Of one node only the last one in a frame is told. */
        LNV_CHECK_OK(lnv_ui_semantic_announce(x.ui, lnv_semantic_id_node(second), LNV_LIVE_POLITE, "Saved"));
        LNV_CHECK_OK(lnv_ui_semantic_announce(x.ui, lnv_semantic_id_node(x.page), LNV_LIVE_ASSERTIVE, "No more room"));
        ax_update(&x);
        LNV_REQUIRE(g_heard.count == 2u && g_heard.what[0] == UIAccessibilityAnnouncementNotification && g_heard.what[1] == g_heard.what[0]);
        for (i = 0u; i < 2u; ++i) {
            say = (NSAttributedString *)g_heard.with[i];
            LNV_CHECK([say.string isEqualToString:i == 0u ? @"Saved" : @"No more room"]);
            LNV_CHECK_EQ_INT([[say attribute:UIAccessibilitySpeechAttributeQueueAnnouncement atIndex:0u effectiveRange:NULL] boolValue], i == 0u);
        }

        /* Two fingers draw a Z. */
        LNV_CHECK(![x.view accessibilityPerformEscape] && x.backs == 1u);
        x.goes_back = true;
        LNV_CHECK([ax_at(&x, "Second") accessibilityPerformEscape] && x.backs == 2u);
        ax_close(&x);
    }
}

/* The program goes from one field to the next while the keyboard is there: one thing is told, and it is the view that UIKit edits in. */
static UIView *g_typing;
static UIView *typing_in(void) { return g_typing; }

static void test_typing(void)
{
    @autoreleasepool {
        Ax x;
        LnvNode a, b, made;
        id to;
        uint32_t times;
        if (!ax_open(&x)) return;
        a = ax_add(&x, LNV_WIDGET_TEXT_FIELD, x.page, "Street");
        b = ax_add(&x, LNV_WIDGET_TEXT_FIELD, x.page, "Town");
        ax_update(&x);
        LNV_CHECK(ax_at(&x, "Street") != nil);
        g_typing = [[UIView alloc] initWithFrame:CGRectMake(0.0, 0.0, 1.0, 1.0)];
        lnv_a11y_ios_set_typing_(typing_in);
        LNV_CHECK_OK(lnv_node_focus(x.ui, a, LNV_FOCUS_POINTER));
        ax_update(&x);
        to = heard_last(UIAccessibilityLayoutChangedNotification, &times);
        LNV_CHECK(times == 1u && g_heard.count == 1u && to == g_typing && ax_at(&x, "Street") == g_typing);
        heard_clear();

        LNV_CHECK_OK(lnv_node_focus(x.ui, b, LNV_FOCUS_PROGRAM));
        ax_update(&x);
        to = heard_last(UIAccessibilityLayoutChangedNotification, &times);
        LNV_CHECK(times == 1u && g_heard.count == 1u && to == g_typing);
        LNV_CHECK(ax_at(&x, "Town") == g_typing && ax_at(&x, "Street") != nil && ax_at(&x, "Street") != g_typing);
        heard_clear();

        /* One that the same update has made. */
        made = ax_add(&x, LNV_WIDGET_TEXT_FIELD, x.page, "Country");
        LNV_CHECK_OK(lnv_node_focus(x.ui, made, LNV_FOCUS_PROGRAM));
        ax_update(&x);
        to = heard_last(UIAccessibilityLayoutChangedNotification, &times);
        LNV_CHECK(times == 1u && g_heard.count == 1u && to == g_typing && ax_at(&x, "Country") == g_typing);
        heard_clear();
        ax_update(&x);
        LNV_CHECK_EQ_U64(g_heard.count, 0u);
        ax_close(&x);
        lnv_a11y_ios_set_typing_(NULL);
        [g_typing release];
        g_typing = nil;
    }
}

/* The system may keep what it has got for as long as it likes. */
static void test_afterwards(void)
{
    @autoreleasepool {
        Ax x;
        LnvNode gone;
        NSArray *kept;
        id e;
        if (!ax_open(&x)) return;
        gone = ax_add(&x, LNV_WIDGET_BUTTON, x.page, "Gone");
        (void)ax_add(&x, LNV_WIDGET_BUTTON, x.page, "Here");
        ax_update(&x);
        kept = [x.view.accessibilityElements retain];
        LNV_REQUIRE(kept.count == 2u);
        LNV_CHECK([[kept[0] accessibilityLabel] isEqualToString:@"Gone"]);

        /* In the middle of an update it says what it said before. */
        lnv_a11y_bridge_hold_(x.b);
        LNV_CHECK(x.view.accessibilityElements == kept && [[kept[0] accessibilityLabel] isEqualToString:@"Gone"] && ![kept[0] accessibilityActivate]);

        lnv_node_destroy(x.ui, gone);
        ax_update(&x);
        LNV_CHECK(![kept[0] isAccessibilityElement] && [kept[1] isAccessibilityElement] && x.view.accessibilityElements.count == 1u);
        ax_close(&x);
        for (e in kept) {
            LNV_CHECK(![e isAccessibilityElement] && ![e accessibilityActivate] && ![e accessibilityPerformEscape]);
            LNV_CHECK(![e accessibilityScroll:UIAccessibilityScrollDirectionDown] && CGRectIsEmpty([e accessibilityFrame]));
            [e accessibilityIncrement];
            [e accessibilityElementDidBecomeFocused];
            (void)[e accessibilityLabel];
            (void)[e accessibilityValue];
            LNV_CHECK_EQ_U64([e accessibilityCustomActions].count, 0u);
        }
        [kept release];
    }
}

/* Without memory there may be less, and nothing worse. */
static void test_no_memory(void)
{
    int64_t left;
    for (left = 0; left < 40; ++left) {
        @autoreleasepool {
            Ax x;
            if (!ax_open(&x)) return;
            (void)ax_add(&x, LNV_WIDGET_BUTTON, x.page, "One");
            (void)ax_add(&x, LNV_WIDGET_TEXT_FIELD, x.page, "Two");
            ax_update(&x);
            lnv_tracking_allocator_fail_after(&x.own, left);
            @autoreleasepool {
                for (id e in x.view.accessibilityElements) {
                    (void)[e accessibilityLabel];
                    (void)[e accessibilityValue];
                    [e accessibilityElementDidBecomeFocused];
                }
                ax_update(&x);
            }
            lnv_tracking_allocator_fail_after(&x.own, -1);
            ax_update(&x);
            LNV_CHECK(ax_at(&x, "One") != nil && ax_at(&x, "Two") != nil);
            ax_close(&x);
        }
    }
}

/* KI-351: unchecked checkable toolbar button and menu item expose UIAccessibilityTraitToggleButton on iOS 17+. */
static void ax_ios_ki351_toggle_cmd(LnvUi *ui, LnvCommand cmd, void *user)
{
    bool *on = (bool *)user;
    if (on != NULL) {
        *on = !(*on);
        (void)lnv_ui_command_set_checked(ui, cmd, *on);
    }
}

static void test_checkable_button_and_menu_item(void)
{
    @autoreleasepool {
        Ax x;
        LnvNode tb, menu, mi_chk;
        LnvCommand c_save = {0u}, c_wrap = {0u};
        LnvCommandDesc cd;
        LnvToolBarItemDesc tbi[2];
        bool wrap_on = false;
        id e;
        if (!ax_open(&x)) return;
        LNV_CHECK_OK(lnv_ui_register_builtin_widgets(x.ui, LNV_WIDGETS_PRO));

        cd = lnv_command_desc_default();
        cd.name = "ios.save";
        cd.label = "Save";
        cd.execute = ax_ios_ki351_toggle_cmd;
        LNV_CHECK_OK(lnv_ui_command_create(x.ui, &cd, &c_save));
        cd = lnv_command_desc_default();
        cd.name = "ios.wrap";
        cd.label = "Word Wrap";
        cd.checkable = true;
        cd.checked = false;
        cd.execute = ax_ios_ki351_toggle_cmd;
        cd.user = &wrap_on;
        LNV_CHECK_OK(lnv_ui_command_create(x.ui, &cd, &c_wrap));

        LNV_CHECK_OK(lnv_node_create(x.ui, LNV_WIDGET_TOOL_BAR, &tb));
        LNV_CHECK_OK(lnv_node_append(x.ui, x.page, tb));
        tbi[0] = lnv_tool_bar_item_desc_default();
        tbi[0].kind = LNV_TOOLBAR_ITEM_COMMAND;
        tbi[0].command_name = "ios.save";
        tbi[1] = lnv_tool_bar_item_desc_default();
        tbi[1].kind = LNV_TOOLBAR_ITEM_COMMAND;
        tbi[1].command_name = "ios.wrap";
        LNV_CHECK_OK(lnv_tool_bar_set_items(x.ui, tb, tbi, 2u));
        ax_update(&x);

        e = ax_at(&x, "Save");
        if (@available(iOS 17.0, *)) LNV_CHECK(!AX_HAS_(e, UIAccessibilityTraitToggleButton));
        e = ax_at(&x, "Word Wrap");
        if (@available(iOS 17.0, *)) {
            LNV_CHECK(AX_HAS_(e, UIAccessibilityTraitToggleButton) && [[e accessibilityValue] isEqualToString:@"0"]);
            LNV_CHECK([e accessibilityActivate] && wrap_on && [[e accessibilityValue] isEqualToString:@"1"]);
        }

        LNV_CHECK_OK(lnv_node_create(x.ui, LNV_WIDGET_MENU, &menu));
        LNV_CHECK_OK(lnv_node_create(x.ui, LNV_WIDGET_MENU_ITEM, &mi_chk));
        LNV_CHECK_OK(lnv_node_set_string(x.ui, mi_chk, LNV_PROP_TEXT, "Show Grid"));
        LNV_CHECK_OK(lnv_node_set_bool(x.ui, mi_chk, LNV_PROP_CHECKABLE, true));
        LNV_CHECK_OK(lnv_node_append(x.ui, menu, mi_chk));
        LNV_CHECK_OK(lnv_menu_open(x.ui, menu, tb, LNV_POPUP_BELOW, lnv_vec2(0.0f, 0.0f)));
        ax_update(&x);
        e = ax_at(&x, "Show Grid");
        if (@available(iOS 17.0, *)) {
            LNV_CHECK(AX_HAS_(e, UIAccessibilityTraitToggleButton) && [[e accessibilityValue] isEqualToString:@"0"]);
        }
        lnv_menu_close(x.ui, menu);
        lnv_node_destroy(x.ui, menu);
        ax_close(&x);
    }
}

LNV_TEST_SUITE(a11y_ios) = {
    {"a11y.ios.nobody_asks", test_nobody_asks},
    {"a11y.ios.walk", test_walk},
    {"a11y.ios.list", test_list},
    {"a11y.ios.news", test_news},
    {"a11y.ios.typing", test_typing},
    {"a11y.ios.afterwards", test_afterwards},
    {"a11y.ios.no_memory", test_no_memory},
    {"a11y.ios.checkable_button_and_menu_item", test_checkable_button_and_menu_item},
};
LNV_TEST_SUITE_COUNT(a11y_ios);
