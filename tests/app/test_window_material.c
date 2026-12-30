/*
 * Lunivect App - tests: the material of a window and the theme (RFC-0054 section 4).
 * SPDX-License-Identifier: MIT
 *
 * material.theme opens no window: the host backend, with a function of its own in its table, and a UI without a device.
 * conformance.app.material makes a hidden window.
 */
#include "lnv_test.h"

#include "window_material.h"
#include "../platform/platform_internal.h"

#include <stdio.h>
#include <string.h>

typedef struct WtBackend_ {
    uint32_t calls;
    LnvWindowMaterial material;
    bool dark;
    uint32_t has;
    LnvResult result;
    const LnvPlatformBackendIface *real;
} WtBackend_;

static WtBackend_ wt_;

static void wt_caps_ex_(const LnvPlatform *p, LnvPlatformCapsEx *out)
{
    if (wt_.real->caps_ex != NULL) wt_.real->caps_ex(p, out);
    out->window_materials = wt_.has;
}

static LnvResult wt_set_(LnvPlatform *p, LnvPlatformWindow *w, LnvWindowMaterial material, bool dark)
{
    LNV_UNUSED(p);
    LNV_UNUSED(w);
    wt_.calls++;
    wt_.material = material;
    wt_.dark = dark;
    return wt_.result;
}

static void wt_mock_(LnvPlatform *p, LnvPlatformBackendIface *be, uint32_t has)
{
    memset(&wt_, 0, sizeof(wt_));
    wt_.real = p->be;
    wt_.has = has;
    *be = *p->be;
    be->caps_ex = wt_caps_ex_;
    be->window_set_material = wt_set_;
    p->be = be;
}

static void test_material_theme(void)
{
    const uint32_t all = (1u << LNV_WINDOW_MATERIAL_MAIN) | (1u << LNV_WINDOW_MATERIAL_TABBED) | (1u << LNV_WINDOW_MATERIAL_TRANSIENT);
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    LnvUiDesc ud = lnv_ui_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvPlatformBackendIface be;
    LnvTheme *light = NULL, *dark = NULL, *contrast = NULL;
    LnvUi *ui = NULL;
    LnvAppMaterial_ m;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    wd.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
    wd.host_surface.window = (void *)(uintptr_t)0x5001u;
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    LNV_REQUIRE(lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_LIGHT, NULL, &light) == LNV_OK);
    LNV_REQUIRE(lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_DARK, NULL, &dark) == LNV_OK);
    LNV_REQUIRE(lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_HIGH_CONTRAST, NULL, &contrast) == LNV_OK);
    LNV_REQUIRE(lnv_ui_create(ctx, &ud, &ui) == LNV_OK);
    wt_mock_(p, &be, all);
    w->flags |= LNV_PLATFORM_WINDOW_TRANSPARENT;

    /* An ordinary window: nothing is asked, whatever it wants. */
    memset(&m, 0, sizeof(m));
    m.want = LNV_WINDOW_MATERIAL_MAIN;
    lnv_app_material_sync_(&m, p, w, ui, light, false);
    LNV_CHECK_EQ_U64(wt_.calls, 0u);
    LNV_CHECK(m.now == LNV_WINDOW_MATERIAL_NONE && !lnv_ui_window_ground(ui));

    /* Light and dark come from the theme, not from the system; a frame without a change asks for nothing. */
    m.can = true;
    lnv_app_material_sync_(&m, p, w, ui, light, true);
    LNV_CHECK_EQ_U64(wt_.calls, 1u);
    LNV_CHECK(wt_.material == LNV_WINDOW_MATERIAL_MAIN && !wt_.dark && m.now == LNV_WINDOW_MATERIAL_MAIN && lnv_ui_window_ground(ui));
    lnv_app_material_sync_(&m, p, w, ui, light, true);
    LNV_CHECK_EQ_U64(wt_.calls, 1u);
    lnv_app_material_sync_(&m, p, w, ui, dark, false);
    LNV_CHECK_EQ_U64(wt_.calls, 2u);
    LNV_CHECK(wt_.material == LNV_WINDOW_MATERIAL_MAIN && wt_.dark);
    m.want = LNV_WINDOW_MATERIAL_TABBED;
    lnv_app_material_sync_(&m, p, w, ui, dark, false);
    LNV_CHECK_EQ_U64(wt_.calls, 3u);
    LNV_CHECK(wt_.material == LNV_WINDOW_MATERIAL_TABBED && m.now == LNV_WINDOW_MATERIAL_TABBED);

    /* High contrast: an opaque ground until there is another theme. */
    lnv_app_material_sync_(&m, p, w, ui, contrast, false);
    LNV_CHECK_EQ_U64(wt_.calls, 4u);
    LNV_CHECK(wt_.material == LNV_WINDOW_MATERIAL_NONE && m.now == LNV_WINDOW_MATERIAL_NONE && !lnv_ui_window_ground(ui));
    lnv_app_material_sync_(&m, p, w, ui, contrast, false);
    LNV_CHECK_EQ_U64(wt_.calls, 4u);
    lnv_app_material_sync_(&m, p, w, ui, light, false);
    LNV_CHECK_EQ_U64(wt_.calls, 5u);
    LNV_CHECK(m.now == LNV_WINDOW_MATERIAL_TABBED && lnv_ui_window_ground(ui));

    /* None is a choice too. */
    m.want = LNV_WINDOW_MATERIAL_NONE;
    lnv_app_material_sync_(&m, p, w, ui, light, false);
    LNV_CHECK(m.now == LNV_WINDOW_MATERIAL_NONE && !lnv_ui_window_ground(ui));
    LNV_CHECK_EQ_U64(wt_.calls, 6u);

    /* Refused: the window goes on with an opaque ground, and is not asked every frame. */
    m.want = LNV_WINDOW_MATERIAL_TRANSIENT;
    wt_.result = LNV_ERR_IO;
    lnv_app_material_sync_(&m, p, w, ui, light, false);
    LNV_CHECK_EQ_U64(wt_.calls, 7u);
    LNV_CHECK(m.now == LNV_WINDOW_MATERIAL_NONE && !lnv_ui_window_ground(ui));
    lnv_app_material_sync_(&m, p, w, ui, dark, false);
    LNV_CHECK_EQ_U64(wt_.calls, 7u);
    wt_.result = LNV_OK;
    m.want = LNV_WINDOW_MATERIAL_MAIN;
    lnv_app_material_sync_(&m, p, w, ui, light, false);
    LNV_CHECK_EQ_U64(wt_.calls, 8u);

    /* Without a UI: the application draws everything, also with high contrast, and the system says what is light. */
    lnv_app_material_sync_(&m, p, w, NULL, contrast, false);
    LNV_CHECK(m.now == LNV_WINDOW_MATERIAL_MAIN && wt_.dark);
    lnv_app_material_sync_(&m, p, w, NULL, NULL, false);
    LNV_CHECK(m.now == LNV_WINDOW_MATERIAL_MAIN && !wt_.dark);
    lnv_app_material_sync_(&m, p, w, NULL, NULL, true);
    LNV_CHECK(m.now == LNV_WINDOW_MATERIAL_MAIN && wt_.dark);

    p->be = wt_.real;
    lnv_ui_destroy(ui);
    lnv_theme_release(contrast);
    lnv_theme_release(dark);
    lnv_theme_release(light);
    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
}

#if defined(LNV_TEST_APP_SDL3)
/* A whole window of App, hidden. On a system without materials it is an ordinary one, and that is not an error. */
static void test_material_app(void)
{
    LnvAppDesc ad = lnv_app_desc_default();
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
    LnvContext *ctx = NULL;
    LnvApp *app = NULL;
    LnvWindow *win = NULL, *plain = NULL;
    LnvPlatform *p;
    LnvPlatformBackendIface be;
    LnvTheme *contrast = NULL;
    bool quit = false, can;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    ad.app_name = "conformance.app.material";
    if (lnv_app_create(ctx, &ad, &app) != LNV_OK) {
        printf("  skipping material: %s\n", lnv_context_last_error(ctx));
        lnv_context_destroy(ctx);
        return;
    }
    p = lnv_app_platform(app);
    LNV_CHECK_OK(lnv_platform_caps_ex(p, &cx));
    can = lnv_app_material_can_(p, lnv_app_device(app), LNV_WINDOW_MATERIAL_MAIN);
    LNV_CHECK(!can || cx.window_transparent);
    wt_mock_(p, &be, cx.window_materials);

    wd.width = 320;
    wd.height = 240;
    wd.ui = true;
    wd.flags = LNV_PLATFORM_WINDOW_HIDDEN | LNV_PLATFORM_WINDOW_RESIZABLE;
    wd.material = LNV_WINDOW_MATERIAL_TRANSIENT + 1u;
    LNV_CHECK_EQ_INT(lnv_window_create(app, &wd, &win), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(win == NULL);
    wd.material = LNV_WINDOW_MATERIAL_MAIN;
    LNV_REQUIRE(lnv_window_create(app, &wd, &win) == LNV_OK);
    LNV_CHECK_EQ_U64(lnv_window_material(win), can ? LNV_WINDOW_MATERIAL_MAIN : LNV_WINDOW_MATERIAL_NONE);
    LNV_CHECK(((lnv_window_platform(win)->flags & LNV_PLATFORM_WINDOW_TRANSPARENT) != 0u) == can);
    LNV_CHECK(lnv_ui_window_ground(lnv_window_ui(win)) == can);
    LNV_CHECK_EQ_INT(lnv_window_set_material(win, LNV_WINDOW_MATERIAL_TABBED), can ? LNV_OK : LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_window_set_material(win, 9u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_window_set_material(win, LNV_WINDOW_MATERIAL_NONE));
    LNV_CHECK_EQ_INT(lnv_window_set_material(NULL, LNV_WINDOW_MATERIAL_NONE), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_U64(lnv_window_material(NULL), LNV_WINDOW_MATERIAL_NONE);

    /* Without a material the window is what it always was. */
    wd.material = LNV_WINDOW_MATERIAL_NONE;
    LNV_REQUIRE(lnv_window_create(app, &wd, &plain) == LNV_OK);
    LNV_CHECK((lnv_window_platform(plain)->flags & LNV_PLATFORM_WINDOW_TRANSPARENT) == 0u);
    LNV_CHECK_EQ_INT(lnv_window_set_material(plain, LNV_WINDOW_MATERIAL_MAIN), LNV_ERR_PRECONDITION);
    LNV_CHECK_OK(lnv_window_set_material(plain, LNV_WINDOW_MATERIAL_NONE));
    lnv_window_destroy(plain);
    lnv_window_destroy(win);

    /* Under high contrast it is opaque from the start. */
    LNV_REQUIRE(lnv_theme_create_builtin(ctx, LNV_BUILTIN_THEME_HIGH_CONTRAST, NULL, &contrast) == LNV_OK);
    LNV_CHECK_OK(lnv_app_set_theme(app, contrast));
    wd.material = LNV_WINDOW_MATERIAL_MAIN;
    LNV_REQUIRE(lnv_window_create(app, &wd, &win) == LNV_OK);
    LNV_CHECK_EQ_U64(lnv_window_material(win), LNV_WINDOW_MATERIAL_NONE);
    LNV_CHECK(!lnv_ui_window_ground(lnv_window_ui(win)));
    LNV_CHECK_OK(lnv_app_poll(app, &quit));
    lnv_window_destroy(win);
    lnv_theme_release(contrast);

    p->be = wt_.real;
    lnv_app_destroy(app);
    lnv_context_destroy(ctx);
}
#endif

LNV_TEST_SUITE(app_material) = {
    {"material.theme", test_material_theme},
#if defined(LNV_TEST_APP_SDL3)
    {"conformance.app.material", test_material_app},
#endif
};
LNV_TEST_SUITE_COUNT(app_material);
