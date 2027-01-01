/*
 * Tests: what VoiceOver finds in a window on macOS (T7-A11Y-01, RFC-0059 §3, §7). In the process, without VoiceOver: the view is asked what
 * the system would ask it, and the notifications come here. The rules themselves are tested everywhere (ui.reader).
 * Manual reference counting (ADR-0012).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "a11y_bridge.h"
#include "a11y_macos_test.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_widgets.h"
#include "lunivect/ui_workbench.h"

#import <AppKit/AppKit.h>

#include <stdio.h>
#include <string.h>

/* A window and its view as SDL has them: classes of their own that say nothing about accessibility. */
@interface AxView : NSView
@end
@implementation AxView
@end
@interface AxWindow : NSWindow
@end
@implementation AxWindow
@end

/* ==== What the system hears =================================================================== */

#define AX_HEARD_ 64u

static struct {
    uint32_t count;
    id of[AX_HEARD_];
    NSString *what[AX_HEARD_];
    NSDictionary *with[AX_HEARD_];
} g_heard;

static void heard(id of, NSString *what, NSDictionary *with)
{
    if (g_heard.count >= AX_HEARD_) return;
    g_heard.of[g_heard.count] = [of retain];
    g_heard.what[g_heard.count] = [what retain];
    g_heard.with[g_heard.count] = [with retain];
    g_heard.count += 1u;
}

static void heard_clear(void)
{
    uint32_t i;
    for (i = 0u; i < g_heard.count; ++i) {
        [g_heard.of[i] release];
        [g_heard.what[i] release];
        [g_heard.with[i] release];
    }
    memset(&g_heard, 0, sizeof(g_heard));
}

/* How often it was said; `*out_at` (may be NULL): the last one. */
static uint32_t heard_times(NSString *what, uint32_t *out_at)
{
    uint32_t i, times = 0u;
    for (i = 0u; i < g_heard.count; ++i) {
        if (![g_heard.what[i] isEqualToString:what]) continue;
        if (out_at != NULL) *out_at = i;
        times += 1u;
    }
    return times;
}

/* ==== A window ================================================================================ */

typedef struct Ax {
    LnvTrackingAllocator own;            /* of the bridge, and of nothing else */
    LnvContext *ctx;
    LnvUi *ui;
    LnvNode page;                        /* holds what a test adds */
    NSWindow *window;
    NSView *view, *picture;              /* what has the keys, and the one on top that is drawn in */
    LnvA11yBridge_ *b;
    int64_t t;
    uint32_t kicks, backs, clicks;
} Ax;

static void ax_kick(void *user) { ((Ax *)user)->kicks += 1u; }
static bool ax_back(void *user)
{
    ((Ax *)user)->backs += 1u;
    return false;
}

static uint64_t ax_blocks(Ax *x)
{
    LnvAllocStats st;
    lnv_tracking_allocator_stats(&x->own, &st);
    return st.live_count;
}

static bool ax_open_with(Ax *x, Class window, Class view)
{
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvA11yHost_ host;
    memset(x, 0, sizeof(*x));
    host.user = x;
    host.kick = ax_kick;
    host.back = ax_back;
    (void)[NSApplication sharedApplication];
    LNV_CHECK_OK(lnv_tracking_allocator_init(&x->own, NULL));
    if (lnv_context_create(NULL, &x->ctx) != LNV_OK || lnv_ui_create(x->ctx, &ud, &x->ui) != LNV_OK) {
        lnv_test_fail(__FILE__, __LINE__, "no UI");
        return false;
    }
    LNV_CHECK_OK(lnv_ui_register_builtin_widgets(x->ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));
    LNV_CHECK_OK(lnv_node_create(x->ui, LNV_WIDGET_COLUMN, &x->page));           /* in the root alone they would all lie on each other */
    LNV_CHECK_OK(lnv_node_append(x->ui, lnv_ui_root(x->ui), x->page));
    /* It is never shown. */
    x->window = [[window alloc] initWithContentRect:NSMakeRect(100.0, 100.0, 400.0, 600.0) styleMask:NSWindowStyleMaskTitled backing:NSBackingStoreBuffered defer:YES];
    x->window.releasedWhenClosed = NO;
    x->view = [[view alloc] initWithFrame:NSMakeRect(0.0, 0.0, 400.0, 600.0)];
    x->picture = [[NSView alloc] initWithFrame:NSMakeRect(0.0, 0.0, 400.0, 600.0)];
    x->window.contentView = x->view;
    [x->view addSubview:x->picture];
    x->b = lnv_a11y_bridge_create_(x->ui, &x->own.iface, x->picture, &host);
    lnv_a11y_mac_set_post_(heard);
    heard_clear();
    if (x->window == nil || x->b == NULL) lnv_test_fail(__FILE__, __LINE__, "no window, or no bridge");
    return x->window != nil && x->b != NULL;
}
static bool ax_open(Ax *x) { return ax_open_with(x, [AxWindow class], [AxView class]); }

static void ax_close(Ax *x)
{
    lnv_a11y_bridge_destroy_(x->b);
    LNV_CHECK_EQ_U64(ax_blocks(x), 0u);
    LNV_CHECK_EQ_U64(x->view.accessibilityChildren.count, 0u);
    LNV_CHECK_EQ_U64(x->view.subviews.count, 1u);
    lnv_ui_destroy(x->ui);
    lnv_context_destroy(x->ctx);
    [x->picture release];
    [x->view release];
    [x->window close];
    [x->window release];
    lnv_a11y_mac_set_post_(NULL);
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

/* What is said of it: a text by itself says it as its value. */
static NSString *ax_name(id e)
{
    NSString *label = [e accessibilityLabel];
    if (label.length == 0u && [[e accessibilityValue] isKindOfClass:[NSString class]]) label = [e accessibilityValue];
    return label;
}

/* The one that is read as that; nil: there is none. Lists are looked into. */
static id ax_find(NSArray *in, NSString *name)
{
    for (id e in in) {
        id found = ax_find([e accessibilityChildren], name);
        if (found != nil) return found;
        if ([ax_name(e) isEqualToString:name]) return e;
    }
    return nil;
}

static id ax_at(Ax *x, NSString *name)
{
    id e = ax_find(x->view.accessibilityChildren, name);
    if (e == nil) lnv_test_failf(__FILE__, __LINE__, "nothing is called \"%s\"", name.UTF8String);
    return e;
}

#define AX_IS_(e, role) [[(e) accessibilityRole] isEqualToString:(role)]

/* ==== The tests =============================================================================== */

/* While nobody asks there is only the bridge itself, whatever the window does; and other views of the same class are as they were. */
static void test_nobody_asks(void)
{
    @autoreleasepool {
        Ax x;
        LnvAllocStats st;
        AxView *other;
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
            LNV_CHECK_EQ_U64(x.view.accessibilityChildren.count, 5u);
        }
        LNV_CHECK(ax_blocks(&x) > 1u);
        other = [[AxView alloc] initWithFrame:NSMakeRect(0.0, 0.0, 10.0, 10.0)];
        LNV_CHECK_EQ_U64(other.accessibilityChildren.count, 0u);
        [other release];

        if (![NSWorkspace sharedWorkspace].voiceOverEnabled) {
            lnv_a11y_bridge_rest_(x.b);
            LNV_CHECK_EQ_U64(ax_blocks(&x), 1u);
            LNV_CHECK_EQ_U64(x.view.accessibilityChildren.count, 5u);       /* and it begins once more */
        }
        ax_close(&x);
    }
}

/* From one to the next. */
static void test_walk(void)
{
    @autoreleasepool {
        static const char *const names[] = {"News", "Hello", "Save", "Wi-Fi", "Volume", "Copying", "A cat", "Name", "Not now"};
        Ax x;
        LnvNode title, save, wifi, volume, name, off;
        NSArray *all;
        NSPoint at;
        LnvRect there;
        id e;
        uint32_t i;
        CGFloat y = 1.0e6;
        if (!ax_open(&x)) return;
        title = ax_add(&x, LNV_WIDGET_TEXT, x.page, "News");
        LNV_CHECK_OK(lnv_node_set_int(x.ui, title, LNV_PROP_ACCESSIBLE_HEADING, 2));
        (void)ax_add(&x, LNV_WIDGET_TEXT, x.page, "Hello");
        save = ax_add(&x, LNV_WIDGET_BUTTON, x.page, "Save");
        LNV_CHECK_OK(lnv_node_on(x.ui, save, LNV_UI_EVENT_CLICK, 0u, ax_clicked, &x, NULL));
        LNV_CHECK_OK(lnv_node_set_string(x.ui, save, LNV_PROP_ACCESSIBLE_DESCRIPTION, "To this Mac"));
        wifi = ax_add(&x, LNV_WIDGET_SWITCH, x.page, "Wi-Fi");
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

        all = x.view.accessibilityChildren;
        LNV_CHECK_EQ_U64(all.count, LNV_ARRAY_COUNT(names));
        for (i = 0u; i < LNV_ARRAY_COUNT(names) && i < all.count; ++i) {
            const NSRect box = [all[i] accessibilityFrame];
            if (![ax_name(all[i]) isEqualToString:[NSString stringWithUTF8String:names[i]]]) {
                lnv_test_failf(__FILE__, __LINE__, "number %u is \"%s\", not \"%s\"", (unsigned)i, ax_name(all[i]).UTF8String, names[i]);
            }
            LNV_CHECK([all[i] isAccessibilityElement] && [all[i] accessibilityParent] != nil && [all[i] accessibilityWindow] == x.window);
            LNV_CHECK(box.size.width == 200.0 && box.size.height == 40.0 && box.origin.y < y);         /* the screen begins at the bottom */
            y = box.origin.y;
        }
        LNV_CHECK(x.view.accessibilityChildren == all);                 /* the same answer until something has changed */

        e = ax_at(&x, @"News");
        LNV_CHECK(AX_IS_(e, @"AXHeading") && [[e accessibilityValue] isEqual:@2]);
        LNV_CHECK(AX_IS_(ax_at(&x, @"Hello"), NSAccessibilityStaticTextRole) && [ax_at(&x, @"Hello") accessibilityLabel] == nil);
        e = ax_at(&x, @"Save");
        LNV_CHECK(AX_IS_(e, NSAccessibilityButtonRole) && [[e accessibilityHelp] isEqualToString:@"To this Mac"]);
        LNV_CHECK([e isAccessibilitySelectorAllowed:@selector(accessibilityPerformPress)] && ![e isAccessibilitySelectorAllowed:@selector(accessibilityMinValue)]);
        LNV_CHECK([e accessibilityPerformPress] && x.clicks == 1u && x.kicks != 0u);
        LNV_CHECK(AX_IS_(ax_at(&x, @"A cat"), NSAccessibilityImageRole) && AX_IS_(ax_at(&x, @"Copying"), NSAccessibilityProgressIndicatorRole));

        e = ax_at(&x, @"Wi-Fi");
        LNV_CHECK(AX_IS_(e, NSAccessibilityCheckBoxRole) && [[e accessibilitySubrole] isEqualToString:NSAccessibilitySwitchSubrole]);
        LNV_CHECK([[e accessibilityValue] isEqual:@0] && [e accessibilityPerformPress] && [[e accessibilityValue] isEqual:@1]);
        LNV_CHECK(lnv_node_get_bool(x.ui, wifi, LNV_PROP_CHECKED));

        e = ax_at(&x, @"Volume");
        LNV_CHECK(AX_IS_(e, NSAccessibilitySliderRole) && [[e accessibilityValue] floatValue] == 0.5f && [[e accessibilityValueDescription] isEqualToString:@"50%"]);
        LNV_CHECK([[e accessibilityMinValue] isEqual:@0] && [[e accessibilityMaxValue] isEqual:@1]);
        LNV_CHECK([e accessibilityPerformIncrement] && [[e accessibilityValueDescription] isEqualToString:@"60%"] && x.clicks == 2u);
        [e setAccessibilityValue:@0.25];
        LNV_CHECK([[e accessibilityValueDescription] isEqualToString:@"25%"] && x.clicks == 3u);

        e = ax_at(&x, @"Name");
        LNV_CHECK(AX_IS_(e, NSAccessibilityTextFieldRole) && ![e isAccessibilityFocused] && [e accessibilityPerformPress] && [e isAccessibilityFocused]);
        LNV_CHECK(x.view.accessibilityFocusedUIElement == e);
        LNV_CHECK(x.window.accessibilityFocusedUIElement == e);         /* SDL gives the keys to a view of its own while somebody types */
        e = ax_at(&x, @"Not now");
        LNV_CHECK(![e isAccessibilityEnabled] && ![e accessibilityPerformPress]);

        there = lnv_node_window_bounds(x.ui, save);
        at = [x.window convertPointToScreen:NSMakePoint(there.x + 100.0f, 600.0f - (there.y + 20.0f))];
        LNV_CHECK([x.view accessibilityHitTest:at] == ax_at(&x, @"Save"));
        LNV_CHECK(![[x.view accessibilityHitTest:[x.window convertPointToScreen:NSMakePoint(390.0, 5.0)]] isKindOfClass:[NSAccessibilityElement class]]);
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

/* A list is one place with places in it, and each row stays the same object. */
static void test_list(void)
{
    @autoreleasepool {
        static AxModel m;
        Ax x;
        LnvListViewDelegate del = lnv_list_view_delegate_default();
        LnvNode list;
        NSArray *all;
        id group, second;
        uint32_t i;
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

        all = x.view.accessibilityChildren;
        LNV_REQUIRE(all.count == 3u);
        group = all[1];
        LNV_CHECK(AX_IS_(group, NSAccessibilityListRole) && [[group accessibilityLabel] isEqualToString:@"Songs"] && [group accessibilityChildren].count >= 5u);
        LNV_CHECK([group accessibilityFrame].size.height == 200.0);
        lnv_a11y_bridge_hold_(x.b);                                      /* asked during an update: where it was last */
        LNV_CHECK([group accessibilityFrame].size.height == 200.0 && [group accessibilityFrame].size.width == 200.0);
        ax_update(&x);
        second = ax_at(&x, @"row 2");
        LNV_CHECK([second accessibilityParent] == group && AX_IS_(second, NSAccessibilityStaticTextRole) && [second accessibilityIndex] == 1);
        LNV_CHECK_EQ_U64([group accessibilitySelectedChildren].count, 0u);
        [second setAccessibilitySelected:YES];
        ax_update(&x);
        LNV_CHECK([second isAccessibilitySelected] == ([group accessibilitySelectedChildren].count == 1u));
        LNV_CHECK(x.view.accessibilityChildren.count == 3u && ax_at(&x, @"row 2") == second);
        ax_close(&x);
    }
}

/* What is told, and of what. */
static void test_news(void)
{
    @autoreleasepool {
        Ax x;
        LnvNode first, second, bar, dialog = {0u}, slider[20];
        uint32_t at = 0u, i;
        if (!ax_open(&x)) return;
        first = ax_add(&x, LNV_WIDGET_BUTTON, x.page, "First");
        second = ax_add(&x, LNV_WIDGET_BUTTON, x.page, "Second");
        bar = ax_add(&x, LNV_WIDGET_PROGRESS_BAR, x.page, "Copying");
        ax_update(&x);
        (void)ax_at(&x, @"First");
        ax_update(&x);
        LNV_CHECK_EQ_U64(g_heard.count, 0u);

        LNV_CHECK_OK(lnv_node_focus(x.ui, second, LNV_FOCUS_TAB));
        ax_update(&x);
        LNV_CHECK(heard_times(NSAccessibilityFocusedUIElementChangedNotification, &at) == 1u && g_heard.of[at] == ax_at(&x, @"Second"));
        heard_clear();

        /* The system does not say where its cursor is, so each one that it knows is told about; a progress bar once in a second. */
        LNV_CHECK_OK(lnv_node_set_string(x.ui, first, LNV_PROP_TEXT, "First of all"));
        ax_update(&x);
        LNV_CHECK(heard_times(NSAccessibilityTitleChangedNotification, &at) == 1u && g_heard.of[at] == ax_at(&x, @"First of all"));
        heard_clear();
        for (i = 1u; i <= 30u; ++i) {
            LNV_CHECK_OK(lnv_node_set_float(x.ui, bar, LNV_PROP_VALUE, 0.01f * (float)i));
            ax_update(&x);
        }
        LNV_CHECK(heard_times(NSAccessibilityValueChangedNotification, &at) == 1u && g_heard.of[at] == ax_at(&x, @"Copying"));
        heard_clear();

        lnv_node_destroy(x.ui, first);
        ax_update(&x);
        LNV_CHECK(heard_times(NSAccessibilityLayoutChangedNotification, &at) == 1u && g_heard.of[at] == x.window);
        heard_clear();

        LNV_CHECK_OK(lnv_node_create(x.ui, LNV_WIDGET_DIALOG, &dialog));
        ax_add(&x, LNV_WIDGET_BUTTON, dialog, "Yes");
        LNV_CHECK_OK(lnv_dialog_open(x.ui, dialog, second));
        ax_update(&x);
        ax_update(&x);
        LNV_CHECK(heard_times(NSAccessibilityLayoutChangedNotification, NULL) != 0u);
        LNV_CHECK(ax_find(x.view.accessibilityChildren, @"Yes") != nil && ax_find(x.view.accessibilityChildren, @"Second") == nil);
        lnv_dialog_close(x.ui, dialog, 0);
        for (i = 0u; i < 60u; ++i) ax_update(&x);
        LNV_CHECK(ax_find(x.view.accessibilityChildren, @"Yes") == nil && ax_find(x.view.accessibilityChildren, @"Second") != nil);
        heard_clear();

        /* Of one node only the last one in a frame is told. */
        LNV_CHECK_OK(lnv_ui_semantic_announce(x.ui, lnv_semantic_id_node(second), LNV_LIVE_POLITE, "Saved"));
        LNV_CHECK_OK(lnv_ui_semantic_announce(x.ui, lnv_semantic_id_node(x.page), LNV_LIVE_ASSERTIVE, "No more room"));
        ax_update(&x);
        LNV_REQUIRE(heard_times(NSAccessibilityAnnouncementRequestedNotification, NULL) == 2u && g_heard.count == 2u);
        for (i = 0u; i < 2u; ++i) {
            LNV_CHECK([[g_heard.with[i] objectForKey:NSAccessibilityAnnouncementKey] isEqualToString:i == 0u ? @"Saved" : @"No more room"]);
            LNV_CHECK_EQ_INT([[g_heard.with[i] objectForKey:NSAccessibilityPriorityKey] integerValue], i == 0u ? NSAccessibilityPriorityMedium : NSAccessibilityPriorityHigh);
        }
        /* Twenty numbers move in every update, and the last one of them has the keys: it is told of, whatever else is not. */
        for (i = 0u; i < 20u; ++i) {
            slider[i] = ax_add(&x, LNV_WIDGET_SLIDER, x.page, i == 19u ? "Held" : "Moves");
            LNV_CHECK_OK(lnv_node_set_length(x.ui, slider[i], LNV_PROP_HEIGHT, lnv_length_dp(20.0f)));
        }
        LNV_CHECK_OK(lnv_node_focus(x.ui, slider[19], LNV_FOCUS_TAB));
        ax_update(&x);
        (void)ax_at(&x, @"Held");
        heard_clear();
        for (i = 0u; i < 20u; ++i) LNV_CHECK_OK(lnv_node_set_float(x.ui, slider[i], LNV_PROP_VALUE, 0.5f));
        ax_update(&x);
        LNV_CHECK_EQ_U64(heard_times(NSAccessibilityValueChangedNotification, NULL), 16u);
        for (i = 0u, at = 0u; i < g_heard.count; ++i) at += g_heard.of[i] == ax_at(&x, @"Held") ? 1u : 0u;
        LNV_CHECK_EQ_U64(at, 1u);
        ax_close(&x);
    }
}

/* The offsets of AppKit are units of UTF-16. */
static void test_text(void)
{
    @autoreleasepool {
        static const char TEXT[] = "a\xF0\x9F\x98\x80\xC3\xA9z\nsecond";       /* 1, 2, 1, 1 and 1 units, and 6 more */
        Ax x;
        LnvNode area, secret;
        id e;
        if (!ax_open(&x)) return;
        area = ax_add(&x, LNV_WIDGET_TEXT_AREA, x.page, "Note");
        LNV_CHECK_OK(lnv_node_set_length(x.ui, area, LNV_PROP_HEIGHT, lnv_length_dp(120.0f)));
        LNV_CHECK_OK(lnv_text_area_set_text(x.ui, area, TEXT, sizeof(TEXT) - 1u));
        secret = ax_add(&x, LNV_WIDGET_TEXT_FIELD, x.page, "Password");
        LNV_CHECK_OK(lnv_node_set_bool(x.ui, secret, LNV_PROP_PASSWORD, true));
        LNV_CHECK_OK(lnv_node_set_string(x.ui, secret, LNV_PROP_TEXT, "abc"));
        ax_update(&x);
        ax_update(&x);

        e = ax_at(&x, @"Note");
        LNV_CHECK(AX_IS_(e, NSAccessibilityTextAreaRole) && [[e accessibilityValue] isEqualToString:[NSString stringWithUTF8String:TEXT]]);
        LNV_CHECK_EQ_INT([e accessibilityNumberOfCharacters], 12);
        LNV_CHECK([[e accessibilityStringForRange:NSMakeRange(1u, 3u)] isEqualToString:[NSString stringWithUTF8String:"\xF0\x9F\x98\x80\xC3\xA9"]]);
        LNV_CHECK([[e accessibilityStringForRange:NSMakeRange(6u, 100u)] isEqualToString:@"second"]);
        LNV_CHECK_EQ_U64([e accessibilityStringForRange:NSMakeRange(100u, 100u)].length, 0u);
        LNV_CHECK([e accessibilityLineForIndex:0] == 0 && [e accessibilityLineForIndex:5] == 0 && [e accessibilityLineForIndex:6] == 1);
        LNV_CHECK_EQ_INT([e accessibilityLineForIndex:12], 1);
        LNV_CHECK(NSEqualRanges([e accessibilityRangeForLine:0], NSMakeRange(0u, 6u)) || NSEqualRanges([e accessibilityRangeForLine:0], NSMakeRange(0u, 5u)));
        LNV_CHECK_EQ_U64([e accessibilityRangeForLine:9].length, 0u);
        LNV_CHECK([e isAccessibilitySelectorAllowed:@selector(accessibilitySelectedTextRange)]);

        e = ax_at(&x, @"Password");
        LNV_CHECK([[e accessibilitySubrole] isEqualToString:NSAccessibilitySecureTextFieldSubrole] && ![[e accessibilityValue] isEqualToString:@"abc"]);
        LNV_CHECK(![e isAccessibilitySelectorAllowed:@selector(accessibilitySelectedTextRange)] && ![e isAccessibilitySelectorAllowed:@selector(accessibilityStringForRange:)]);
        ax_close(&x);
    }
}

/* The system may keep what it has got for as long as it likes. */
static void test_afterwards(void)
{
    @autoreleasepool {
        Ax x;
        LnvNode gone;
        NSArray *kept;
        if (!ax_open(&x)) return;
        gone = ax_add(&x, LNV_WIDGET_BUTTON, x.page, "Gone");
        (void)ax_add(&x, LNV_WIDGET_TEXT_FIELD, x.page, "Here");
        ax_update(&x);
        kept = [x.view.accessibilityChildren retain];
        LNV_REQUIRE(kept.count == 2u);
        LNV_CHECK([[kept[0] accessibilityLabel] isEqualToString:@"Gone"]);

        /* In the middle of an update it says what it said before. */
        lnv_a11y_bridge_hold_(x.b);
        LNV_CHECK(x.view.accessibilityChildren == kept && [[kept[0] accessibilityLabel] isEqualToString:@"Gone"] && ![kept[0] accessibilityPerformPress]);

        lnv_node_destroy(x.ui, gone);
        ax_update(&x);
        LNV_CHECK(![kept[0] isAccessibilityElement] && [kept[1] isAccessibilityElement] && x.view.accessibilityChildren.count == 1u);
        ax_close(&x);
        for (id e in kept) {
            LNV_CHECK(![e isAccessibilityElement] && ![e accessibilityPerformPress] && ![e accessibilityPerformCancel] && [e accessibilityParent] == nil);
            LNV_CHECK(NSIsEmptyRect([e accessibilityFrame]) && ![e accessibilityPerformIncrement] && [e accessibilityWindow] == nil);
            [e setAccessibilityFocused:YES];
            [e setAccessibilityValue:@"x"];
            (void)[e accessibilityLabel];
            (void)[e accessibilityValue];
            (void)[e accessibilityLineForIndex:3];
            LNV_CHECK(NSIsEmptyRect([e accessibilityFrameForRange:NSMakeRange(0u, 1u)]) && [e accessibilityRangeForPosition:NSZeroPoint].length == 0u);
            LNV_CHECK_EQ_U64([e accessibilityCustomActions].count, 0u);
        }
        [kept release];
    }
}

/* A window of somebody else whose view is a plain NSView: that class is not touched, and a view over it answers that lets the mouse through. */
static void test_plain_view(void)
{
    @autoreleasepool {
        Ax x;
        NSView *over, *other;
        if (!ax_open_with(&x, [NSWindow class], [NSView class])) return;
        (void)ax_add(&x, LNV_WIDGET_BUTTON, x.page, "Here");
        ax_update(&x);
        LNV_REQUIRE(x.view.subviews.count == 2u);
        over = x.view.subviews.lastObject;
        LNV_CHECK_EQ_U64(over.accessibilityChildren.count, 1u);
        LNV_CHECK([over hitTest:NSMakePoint(100.0, 580.0)] == nil && [x.view hitTest:NSMakePoint(100.0, 580.0)] != over);
        LNV_CHECK(NSEqualRects(over.frame, x.view.bounds));
        LNV_CHECK(ax_find(x.view.accessibilityChildren, @"Here") != nil);        /* whoever asks the window gets there */
        other = [[NSView alloc] initWithFrame:NSMakeRect(0.0, 0.0, 10.0, 10.0)];
        LNV_CHECK_EQ_U64(other.accessibilityChildren.count, 0u);
        [other release];
        ax_close(&x);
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
                for (id e in x.view.accessibilityChildren) {
                    (void)[e accessibilityLabel];
                    (void)[e accessibilityValue];
                }
                (void)x.view.accessibilityFocusedUIElement;
                ax_update(&x);
            }
            lnv_tracking_allocator_fail_after(&x.own, -1);
            ax_update(&x);
            LNV_CHECK(ax_at(&x, @"One") != nil && ax_at(&x, @"Two") != nil);
            ax_close(&x);
        }
    }
}

/* KI-351: unchecked checkable toolbar button exposes AXCheckBox + AXToggle + value 0 -> 1 on macOS. */
static void ax_ki351_toggle_cmd(LnvUi *ui, LnvCommand cmd, void *user)
{
    bool *on = (bool *)user;
    if (on != NULL) {
        *on = !(*on);
        (void)lnv_ui_command_set_checked(ui, cmd, *on);
    }
}

static void test_checkable_button(void)
{
    @autoreleasepool {
        Ax x;
        LnvNode tb;
        LnvCommand c_save = {0u}, c_wrap = {0u};
        LnvCommandDesc cd;
        LnvToolBarItemDesc tbi[2];
        bool wrap_on = false;
        id e_save, e_wrap;
        if (!ax_open(&x)) return;

        cd = lnv_command_desc_default();
        cd.name = "mac.save";
        cd.label = "Save";
        cd.execute = ax_ki351_toggle_cmd;
        LNV_CHECK_OK(lnv_ui_command_create(x.ui, &cd, &c_save));
        cd = lnv_command_desc_default();
        cd.name = "mac.wrap";
        cd.label = "Word Wrap";
        cd.checkable = true;
        cd.checked = false;
        cd.execute = ax_ki351_toggle_cmd;
        cd.user = &wrap_on;
        LNV_CHECK_OK(lnv_ui_command_create(x.ui, &cd, &c_wrap));

        LNV_CHECK_OK(lnv_node_create(x.ui, LNV_WIDGET_TOOL_BAR, &tb));
        LNV_CHECK_OK(lnv_node_append(x.ui, x.page, tb));
        tbi[0] = lnv_tool_bar_item_desc_default();
        tbi[0].kind = LNV_TOOLBAR_ITEM_COMMAND;
        tbi[0].command_name = "mac.save";
        tbi[1] = lnv_tool_bar_item_desc_default();
        tbi[1].kind = LNV_TOOLBAR_ITEM_COMMAND;
        tbi[1].command_name = "mac.wrap";
        LNV_CHECK_OK(lnv_tool_bar_set_items(x.ui, tb, tbi, 2u));
        ax_update(&x);

        e_save = ax_at(&x, @"Save");
        LNV_CHECK(AX_IS_(e_save, NSAccessibilityButtonRole) && [e_save accessibilitySubrole] == nil);

        e_wrap = ax_at(&x, @"Word Wrap");
        LNV_CHECK(AX_IS_(e_wrap, NSAccessibilityCheckBoxRole));
        LNV_CHECK([[e_wrap accessibilitySubrole] isEqualToString:NSAccessibilityToggleSubrole]);
        LNV_CHECK([[e_wrap accessibilityValue] isEqual:@0]);
        LNV_CHECK([e_wrap accessibilityPerformPress]);
        LNV_CHECK(wrap_on && [[e_wrap accessibilityValue] isEqual:@1]);
        ax_close(&x);
    }
}

LNV_TEST_SUITE(a11y_macos) = {
    {"a11y.macos.nobody_asks", test_nobody_asks},
    {"a11y.macos.walk", test_walk},
    {"a11y.macos.list", test_list},
    {"a11y.macos.news", test_news},
    {"a11y.macos.text", test_text},
    {"a11y.macos.afterwards", test_afterwards},
    {"a11y.macos.plain_view", test_plain_view},
    {"a11y.macos.no_memory", test_no_memory},
    {"a11y.macos.checkable_button", test_checkable_button},
};
LNV_TEST_SUITE_COUNT(a11y_macos);
