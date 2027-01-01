/*
 * Lunivect App - tests: a menu model in the real menu bar of macOS (RFC-0028 section 2.4, KI-332): what the system has of it, its keys, its own
 * menus, a change while a menu is open, and no window at all.
 * SPDX-License-Identifier: MIT
 *
 * They press keys and take the front, so they only run with LNV_TEST_MOUSE=1: on a machine without a person.
 */
#include "lnv_test.h"
#include "app_internal.h"
#include "../platform/platform_internal.h"
#include "lunivect/core/time.h"
#include "lunivect/ui_pro.h"
#include "lunivect/ui_widgets.h"
#include "lunivect/ui_workbench.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../platform/mac_screen.h"

enum { MM_KEY_S = 1, MM_KEY_X = 7, MM_KEY_K = 40, MM_KEY_COMMAND = 55 };        /* of the American keyboard */

/* Two windows, each with a MenuBar and a text field. The commands belong to the first. */
typedef struct MmFx {
    LnvContext *ctx;
    LnvApp *app;
    LnvMenuModel *model;
    LnvWindow *w[2];
    LnvUi *ui[2];
    LnvNode field;
    LnvCommand save, wrap;
    uint32_t saves, keys;
    char saved[32];                      /* the text of the field when `save` ran */
    bool quit;
} MmFx;

static void mm_save(LnvUi *ui, LnvCommand cmd, void *user)
{
    MmFx *f = (MmFx *)user;
    LNV_UNUSED(cmd);
    f->saves += 1u;
    (void)snprintf(f->saved, sizeof(f->saved), "%s", lnv_node_get_string(ui, f->field, LNV_PROP_TEXT, NULL));
}

static void mm_key(LnvUi *ui, LnvCommand cmd, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    ((MmFx *)user)->keys += 1u;
}

static void mm_nothing(LnvUi *ui, LnvCommand cmd, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    LNV_UNUSED(user);
}

static LnvMenuModelItem mm_item(const char *command, uint32_t role, const char *label)
{
    LnvMenuModelItem i;
    memset(&i, 0, sizeof(i));
    i.kind = LNV_MENU_MODEL_COMMAND;
    i.command_name = command;
    i.role = role;
    i.label_utf8 = label;
    return i;
}

static LnvMenuModelItem mm_menu(const char *label, uint32_t role, const LnvMenuModelItem *items, uint32_t count)
{
    LnvMenuModelItem i;
    memset(&i, 0, sizeof(i));
    i.kind = LNV_MENU_MODEL_SUBMENU;
    i.role = role;
    i.label_utf8 = label;
    i.children = items;
    i.child_count = count;
    return i;
}

static LnvCommand mm_command(MmFx *f, const char *name, const char *label, char key, bool checkable, LnvCommandFn fn)
{
    LnvCommandDesc d = lnv_command_desc_default();
    LnvCommand c = {0u};
    d.name = name;
    d.label = label;
    d.execute = fn;
    d.user = f;
    d.checkable = checkable;
    if (key != '\0') {
        d.shortcut.key = (LnvKey)key;
        d.shortcut.mods = LNV_MOD_PRIMARY;
    }
    LNV_CHECK_OK(lnv_ui_command_create(f->ui[0], &d, &c));
    return c;
}

static void mm_run(MmFx *f, int ms)
{
    const int64_t end = lnv_time_now_ns() + (int64_t)ms * LNV_NS_PER_MS;
    while (lnv_time_now_ns() < end) {
        bool quit = false;
        @autoreleasepool {
            LNV_CHECK_OK(lnv_app_poll(f->app, &quit));
        }
        f->quit = f->quit || quit;
        lnv_sleep_ns(3 * LNV_NS_PER_MS);
    }
}

static NSWindow *mm_ns(const MmFx *f, int i)
{
    LnvNativeSurface s;
    if (f->w[i] == NULL || lnv_platform_window_native_surface(lnv_window_platform(f->w[i]), &s) != LNV_OK) return nil;
    return ((NSView *)s.window).window;
}

static bool mm_open(MmFx *f)
{
    LnvAppDesc ad = lnv_app_desc_default();
    LnvMenuModelItem file[3], view[2], tops[4];
    const char *mouse = getenv("LNV_TEST_MOUSE");
    int i;
    memset(f, 0, sizeof(*f));
    if (mouse == NULL || mouse[0] != '1') {
        printf("  not run: it takes the keyboard (LNV_TEST_MOUSE=1)\n");
        return false;
    }
    LNV_CHECK_OK(lnv_context_create(NULL, &f->ctx));
    ad.app_name = "Lunivect menus";
    if (lnv_app_create(f->ctx, &ad, &f->app) != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "%s", lnv_context_last_error(f->ctx));
        lnv_context_destroy(f->ctx);
        return false;
    }
    for (i = 1; i >= 0; --i) {
        LnvWindowDesc d = lnv_window_desc_default();
        LnvNode col = {0u}, bar = {0u}, field = {0u};
        d.title = i == 0 ? "paper one" : "paper two";
        d.width = 320;
        d.height = 200;
        d.frame_mode = LNV_FRAME_ON_DEMAND;
        d.ui = true;
        LNV_CHECK_OK(lnv_window_create(f->app, &d, &f->w[i]));
        if (f->w[i] == NULL) return true;
        f->ui[i] = lnv_window_ui(f->w[i]);
        LNV_CHECK_OK(lnv_ui_register_builtin_widgets(f->ui[i], LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED | LNV_WIDGETS_PRO));
        LNV_CHECK_OK(lnv_node_create(f->ui[i], LNV_WIDGET_COLUMN, &col));
        LNV_CHECK_OK(lnv_node_append(f->ui[i], lnv_ui_root(f->ui[i]), col));
        LNV_CHECK_OK(lnv_node_create(f->ui[i], LNV_WIDGET_MENU_BAR, &bar));
        LNV_CHECK_OK(lnv_node_append(f->ui[i], col, bar));
        LNV_CHECK_OK(lnv_node_create(f->ui[i], LNV_WIDGET_TEXT_FIELD, &field));
        LNV_CHECK_OK(lnv_node_append(f->ui[i], col, field));
        if (i == 0) f->field = field;
    }
    f->save = mm_command(f, "file.save", "&Save", 's', false, mm_save);
    f->wrap = mm_command(f, "view.wrap", "&Wrap Lines", '\0', true, mm_nothing);
    (void)mm_command(f, "x.key", "Key", 'k', false, mm_key);           /* in no menu */
    file[0] = mm_item("file.save", 0u, NULL);
    file[1] = mm_item("file.close", LNV_APP_MENU_ROLE_CLOSE_WINDOW, NULL);
    file[2] = mm_item("app.quit", LNV_APP_MENU_ROLE_QUIT, NULL);
    view[0] = mm_item("view.wrap", 0u, NULL);
    view[1] = mm_item(NULL, LNV_APP_MENU_ROLE_TOGGLE_FULLSCREEN, "Full Screen");
    tops[0] = mm_menu("&File", 0u, file, 3u);
    tops[1] = mm_menu("&View", 0u, view, 2u);
    tops[2] = mm_menu("&Window", LNV_APP_MENU_ROLE_WINDOW_MENU, NULL, 0u);
    tops[3] = mm_menu("&Help", LNV_APP_MENU_ROLE_HELP_MENU, NULL, 0u);
    LNV_CHECK_OK(lnv_menu_model_create(f->ctx, tops, 4u, &f->model));
    LNV_CHECK_OK(lnv_app_set_menu_model(f->app, f->model));
    mm_run(f, 500);
    [NSApp activateIgnoringOtherApps:YES];
    [mm_ns(f, 0) makeKeyAndOrderFront:nil];
    mm_run(f, 700);
    return true;
}

static void mm_close(MmFx *f)
{
    int i;
    for (i = 0; i < 2; ++i) {
        if (f->w[i] != NULL) lnv_window_destroy(f->w[i]);
    }
    lnv_app_destroy(f->app);
    lnv_menu_model_destroy(f->model);
    lnv_context_destroy(f->ctx);
}

static NSMenuItem *mm_find(NSMenu *menu, NSString *title)
{
    for (NSMenuItem *i in menu.itemArray) {
        NSMenuItem *in;
        if ([i.title isEqualToString:title]) return i;
        in = i.submenu != nil ? mm_find(i.submenu, title) : nil;
        if (in != nil) return in;
    }
    return nil;
}

static NSMenuItem *mm_at(NSString *title) { return mm_find([NSApp mainMenu], title); }

static void mm_choose(NSMenuItem *i)
{
    LNV_CHECK(i != nil && i.isEnabled);
    if (i != nil) [i.menu performActionForItemAtIndex:[i.menu indexOfItem:i]];
}

static void mm_post(CGKeyCode key, bool down, CGEventFlags flags)
{
    CGEventRef e = CGEventCreateKeyboardEvent(NULL, key, down);
    CGEventSetFlags(e, flags);
    CGEventPost(kCGHIDEventTap, e);
    CFRelease(e);
}

/* SDL only knows of a Command key that goes down and up itself. */
static void mm_press(CGKeyCode key, CGEventFlags flags)
{
    if (flags != 0u) mm_post(MM_KEY_COMMAND, true, flags);
    mm_post(key, true, flags);
    mm_post(key, false, flags);
    if (flags != 0u) mm_post(MM_KEY_COMMAND, false, 0u);
}

static void mm_titles(NSMenu *menu, char *out, size_t cap)
{
    out[0] = '\0';
    for (NSMenuItem *i in menu.itemArray) (void)lnv_test_addf(out, cap, strlen(out), "%s%s", out[0] != '\0' ? "|" : "", i.title.UTF8String);
}

/* What the system has of the model, and what a change of it costs. */
static void test_menu_macos_system(void)
{
    MmFx f;
    char titles[256];
    NSMenu *before;
    NSMenuItem *save, *wrap;
    if (!mm_open(&f)) return;
    mm_titles([NSApp mainMenu], titles, sizeof(titles));
    printf("  menus: %s\n", titles);
    LNV_CHECK(strstr(titles, "|File|View|Window|Help") != NULL);
    save = mm_at(@"Save");
    wrap = mm_at(@"Wrap Lines");
    LNV_CHECK(save != nil && save.isEnabled && [save.keyEquivalent isEqualToString:@"s"] &&
              save.keyEquivalentModifierMask == NSEventModifierFlagCommand);
    LNV_CHECK(wrap != nil && wrap.state == NSControlStateValueOff);

    /* A state is the same menu, and another name is another one. */
    before = [NSApp mainMenu];
    lnv_ui_command_set_enabled(f.ui[0], f.save, false);
    LNV_CHECK_OK(lnv_ui_command_set_checked(f.ui[0], f.wrap, true));
    mm_run(&f, 100);
    LNV_CHECK([NSApp mainMenu] == before && mm_at(@"Save") == save && !save.isEnabled);
    LNV_CHECK(mm_at(@"Wrap Lines") == wrap && wrap.state == NSControlStateValueOn);
    lnv_ui_command_set_enabled(f.ui[0], f.save, true);
    LNV_CHECK_OK(lnv_ui_command_set_label(f.ui[0], f.save, "Save &Copy"));
    mm_run(&f, 100);
    LNV_CHECK(mm_at(@"Save") == nil && mm_at(@"Save Copy").isEnabled);

    /* The menus that the system fills by itself. */
    mm_titles([NSApp windowsMenu], titles, sizeof(titles));
    printf("  window menu: %s\n", titles);
    LNV_CHECK([NSApp windowsMenu] != nil && [NSApp windowsMenu] == mm_at(@"Window").submenu);
    LNV_CHECK(strstr(titles, "paper one") != NULL && strstr(titles, "paper two") != NULL);
    LNV_CHECK([NSApp helpMenu] != nil && [NSApp helpMenu] == mm_at(@"Help").submenu);
    {
        NSMenu *fresh = [[NSMenu alloc] initWithTitle:@"Services"], *old = [[NSApp servicesMenu] retain];
        bool taken;
        [NSApp setServicesMenu:fresh];
        taken = [NSApp servicesMenu] == fresh;
        [NSApp setServicesMenu:old];
        printf("  a fresh menu for the services is %s, and the old one %s\n", taken ? "taken" : "not taken", [NSApp servicesMenu] == old ? "back" : "not back");
        [fresh release];
        [old release];
    }
    mm_titles([NSApp mainMenu].itemArray.firstObject.submenu, titles, sizeof(titles));
    printf("  application menu: %s; services %p, in the menu %p\n", titles, (const void *)[NSApp servicesMenu], (const void *)mm_at(@"Services").submenu);
    LNV_CHECK([NSApp servicesMenu] != nil && mm_at(@"Services").submenu == [NSApp servicesMenu]);

    /* In the other window there are no such commands. */
    [mm_ns(&f, 1) makeKeyAndOrderFront:nil];
    mm_run(&f, 300);
    LNV_CHECK(mm_at(@"Save Copy") == nil && !mm_at(@"file.save").isEnabled);

    mm_choose(mm_at(@"Full Screen"));
    mm_run(&f, 3000);
    LNV_CHECK((mm_ns(&f, 1).styleMask & NSWindowStyleMaskFullScreen) != 0u);
    mm_choose(mm_at(@"Full Screen"));
    mm_run(&f, 3000);
    LNV_CHECK((mm_ns(&f, 1).styleMask & NSWindowStyleMaskFullScreen) == 0u);
    mm_close(&f);
}

/* Each key does one thing once, and after those before it. */
static void test_menu_macos_keys(void)
{
    MmFx f;
    if (!mm_open(&f)) return;
    LNV_CHECK_OK(lnv_node_focus(f.ui[0], f.field, LNV_FOCUS_PROGRAM));
    mm_run(&f, 300);
    mm_press(MM_KEY_X, 0u);
    mm_press(MM_KEY_S, kCGEventFlagMaskCommand);
    mm_run(&f, 700);
    LNV_CHECK_EQ_U64(f.saves, 1u);
    if (strcmp(f.saved, "x") != 0) lnv_test_failf(__FILE__, __LINE__, "\"%s\" was saved, not \"x\"", f.saved);
    /* All of it at once: the letter is still in the queue of the window when the menu has the key. */
    lnv_sleep_ns(50 * LNV_NS_PER_MS);
    mm_press(MM_KEY_X, 0u);
    mm_press(MM_KEY_S, kCGEventFlagMaskCommand);
    lnv_sleep_ns(200 * LNV_NS_PER_MS);
    mm_run(&f, 700);
    LNV_CHECK_EQ_U64(f.saves, 2u);
    if (strcmp(f.saved, "xx") != 0) lnv_test_failf(__FILE__, __LINE__, "\"%s\" was saved, not \"xx\"", f.saved);
    mm_press(MM_KEY_K, kCGEventFlagMaskCommand);
    mm_run(&f, 500);
    LNV_CHECK_EQ_U64(f.keys, 1u);
    lnv_ui_command_set_enabled(f.ui[0], f.save, false);
    mm_run(&f, 100);
    mm_press(MM_KEY_S, kCGEventFlagMaskCommand);
    mm_run(&f, 500);
    LNV_CHECK_EQ_U64(f.saves, 2u);
    mm_close(&f);
}

/* The model changes while a menu is open, and that menu is another one when it is shut. */
static void test_menu_macos_while_open(void)
{
    MmFx f;
    MmFx *const fx = &f;                       /* the block would have a copy of `f` */
    __block int steps = 0;
    NSMenu *menu;
    NSTimer *timer;
    if (!mm_open(&f)) return;
    menu = [mm_at(@"File").submenu retain];
    timer = [NSTimer timerWithTimeInterval:0.3 repeats:YES block:^(NSTimer *t) {
        LNV_UNUSED(t);
        steps += 1;
        if (steps == 1) {
            LNV_CHECK_OK(lnv_ui_command_set_label(fx->ui[0], fx->save, "Save Now"));
            LNV_CHECK_OK(lnv_app_poll(fx->app, NULL));
            LNV_CHECK(mm_find(menu, @"Save") != nil);      /* what the user looks at stays */
        } else if (steps == 2) {
            lnv_menu_model_destroy(fx->model);
            fx->model = NULL;
            LNV_CHECK_OK(lnv_app_poll(fx->app, NULL));
        } else {
            [menu cancelTracking];
        }
    }];
    [[NSRunLoop currentRunLoop] addTimer:timer forMode:NSRunLoopCommonModes];
    LNV_CHECK(menu != nil);
    (void)[menu popUpMenuPositioningItem:nil atLocation:NSMakePoint(300, 300) inView:nil];
    [timer invalidate];
    LNV_CHECK(steps >= 3);
    mm_run(&f, 200);
    LNV_CHECK(mm_at(@"Save") == nil && mm_at(@"Save Now") == nil && [NSApp mainMenu] != nil);
    [menu release];
    mm_close(&f);
}

/* Without a window in front, and without any. */
static void test_menu_macos_no_window(void)
{
    MmFx f;
    if (!mm_open(&f)) return;
    [mm_ns(&f, 0) miniaturize:nil];
    [mm_ns(&f, 1) miniaturize:nil];
    mm_run(&f, 2000);
    LNV_CHECK(mm_ns(&f, 0).isMiniaturized && mm_ns(&f, 1).isMiniaturized);
    mm_choose(mm_at(@"Save"));
    mm_run(&f, 200);
    LNV_CHECK_EQ_U64(f.saves, 1u);
    lnv_window_destroy(f.w[0]);
    lnv_window_destroy(f.w[1]);
    f.w[0] = f.w[1] = NULL;
    LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
    LNV_CHECK(mm_at(@"Save") == nil && mm_at(@"file.save") != nil && !mm_at(@"file.save").isEnabled);
    LNV_CHECK(!f.quit);
    mm_choose(mm_at(@"Quit Lunivect menus") != nil ? mm_at(@"Quit Lunivect menus") : mm_at(@"Quit"));
    mm_run(&f, 200);
    LNV_CHECK(f.quit);
    mm_close(&f);
}

LNV_TEST_SUITE(app_menu_macos) = {
    {"conformance.app.macos_menu.system", test_menu_macos_system},
    {"conformance.app.macos_menu.keys", test_menu_macos_keys},
    {"conformance.app.macos_menu.while_open", test_menu_macos_while_open},
    {"conformance.app.macos_menu.no_window", test_menu_macos_no_window},
};
LNV_TEST_SUITE_COUNT(app_menu_macos);
