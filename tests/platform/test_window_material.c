/*
 * Lunivect Platform - tests: the material under a window (RFC-0054 section 4).
 * SPDX-License-Identifier: MIT
 *
 * Nothing here opens a window or asks the system for anything: the backend is the host one with a function of its own in its table,
 * and the calls to Windows go to a list. What it looks like is for a person to see, in examples/material-demo.
 */
#include "lnv_test.h"

#include "platform_internal.h"
#if defined(_WIN32) && defined(LNV_TEST_PLATFORM_SDL3)
#  include "window_material_win32.h"
#endif

#include <stdio.h>
#include <string.h>

/* ==== The public function ===================================================================== */

typedef struct WmBackend_ {
    uint32_t calls;
    LnvWindowMaterial material;
    bool dark;
    uint32_t has;               /* window_materials */
    LnvResult result;
} WmBackend_;

static WmBackend_ wm_;

static void wm_caps_ex_(const LnvPlatform *p, LnvPlatformCapsEx *out)
{
    LNV_UNUSED(p);
    out->window_materials = wm_.has;
}

static LnvResult wm_set_(LnvPlatform *p, LnvPlatformWindow *w, LnvWindowMaterial material, bool dark)
{
    LNV_UNUSED(p);
    LNV_UNUSED(w);
    wm_.calls++;
    wm_.material = material;
    wm_.dark = dark;
    return wm_.result;
}

static void test_material_window(void)
{
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL, *p2 = NULL;
    LnvPlatformWindow *w = NULL, *w2 = NULL;
    LnvPlatformBackendIface be;
    const LnvPlatformBackendIface *host;
    LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
    unsigned char raw[sizeof(LnvPlatformCapsEx)];
    const uint32_t old = (uint32_t)offsetof(LnvPlatformCapsEx, window_materials);

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK && lnv_platform_create(ctx, &pd, &p2) == LNV_OK);
    wd.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
    wd.host_surface.window = (void *)(uintptr_t)0x4001u;
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    wd.host_surface.window = (void *)(uintptr_t)0x4002u;
    LNV_REQUIRE(lnv_platform_window_create(p2, &wd, &w2) == LNV_OK);

    /* A backend that knows nothing of it, and a caller from before. */
    LNV_CHECK_OK(lnv_platform_caps_ex(p, &cx));
    LNV_CHECK_EQ_U64(cx.window_materials, 0u);
    memset(raw, 0xA5, sizeof(raw));
    ((LnvPlatformCapsEx *)(void *)raw)->size = old;
    LNV_CHECK_OK(lnv_platform_caps_ex(p, (LnvPlatformCapsEx *)(void *)raw));
    LNV_CHECK_EQ_U64(raw[old], 0xA5u);
    LNV_CHECK_OK(lnv_platform_window_set_material(p, w, LNV_WINDOW_MATERIAL_NONE, true));
    LNV_CHECK_EQ_INT(lnv_platform_window_set_material(p, w, LNV_WINDOW_MATERIAL_MAIN, true), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_material(p, w, LNV_WINDOW_MATERIAL_TRANSIENT + 1u, true), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_material(NULL, w, LNV_WINDOW_MATERIAL_NONE, true), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_material(p, NULL, LNV_WINDOW_MATERIAL_NONE, true), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_material(p, w2, LNV_WINDOW_MATERIAL_NONE, true), LNV_ERR_INVALID_ARGUMENT);

    memset(&wm_, 0, sizeof(wm_));
    host = p->be;
    be = *host;
    be.caps_ex = wm_caps_ex_;
    be.window_set_material = wm_set_;
    p->be = &be;
    /* The function alone is not enough: this system may be too old. */
    LNV_CHECK_EQ_INT(lnv_platform_window_set_material(p, w, LNV_WINDOW_MATERIAL_MAIN, true), LNV_ERR_UNSUPPORTED);
    wm_.has = (1u << LNV_WINDOW_MATERIAL_MAIN) | (1u << LNV_WINDOW_MATERIAL_TABBED);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_material(p, w, LNV_WINDOW_MATERIAL_TRANSIENT, true), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_material(p, w, LNV_WINDOW_MATERIAL_MAIN, true), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_U64(wm_.calls, 0u);

    w->flags |= LNV_PLATFORM_WINDOW_TRANSPARENT;   /* the host backend makes none */
    LNV_CHECK_OK(lnv_platform_window_set_material(p, w, LNV_WINDOW_MATERIAL_MAIN, true));
    LNV_CHECK_EQ_U64(wm_.calls, 1u);
    LNV_CHECK(wm_.material == LNV_WINDOW_MATERIAL_MAIN && wm_.dark);
    LNV_CHECK_OK(lnv_platform_window_set_material(p, w, LNV_WINDOW_MATERIAL_MAIN, true));
    LNV_CHECK_EQ_U64(wm_.calls, 1u);               /* nothing new */
    LNV_CHECK_OK(lnv_platform_window_set_material(p, w, LNV_WINDOW_MATERIAL_MAIN, false));
    LNV_CHECK_EQ_U64(wm_.calls, 2u);
    LNV_CHECK(!wm_.dark && !w->material_dark);
    LNV_CHECK_OK(lnv_platform_window_set_material(p, w, LNV_WINDOW_MATERIAL_TABBED, false));
    LNV_CHECK_EQ_U64(wm_.calls, 3u);

    /* The system refuses: the window still has what it had, and can be asked again. */
    wm_.result = LNV_ERR_IO;
    LNV_CHECK_EQ_INT(lnv_platform_window_set_material(p, w, LNV_WINDOW_MATERIAL_MAIN, true), LNV_ERR_IO);
    LNV_CHECK(w->material == LNV_WINDOW_MATERIAL_TABBED && !w->material_dark);
    wm_.result = LNV_OK;
    LNV_CHECK_OK(lnv_platform_window_set_material(p, w, LNV_WINDOW_MATERIAL_MAIN, true));
    LNV_CHECK_EQ_U64(wm_.calls, 5u);

    LNV_CHECK_OK(lnv_platform_window_set_material(p, w, LNV_WINDOW_MATERIAL_NONE, true));
    LNV_CHECK_EQ_U64(wm_.calls, 6u);
    LNV_CHECK_EQ_U64(wm_.material, LNV_WINDOW_MATERIAL_NONE);
    LNV_CHECK_OK(lnv_platform_window_set_material(p, w, LNV_WINDOW_MATERIAL_NONE, false));
    LNV_CHECK_EQ_U64(wm_.calls, 6u);

    p->be = host;
    lnv_platform_window_destroy(w2);
    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p2);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
}

/* ==== The calls to Windows ==================================================================== */

#if defined(_WIN32) && defined(LNV_TEST_PLATFORM_SDL3)

enum { WM_LOG = 16 };

typedef struct WmCall_ {
    uint32_t what;              /* the number of the attribute; 0: the frame */
    int32_t v[4];               /* its value, or left, right, top, bottom */
} WmCall_;

static struct {
    uint32_t build;
    uint32_t n;
    uint32_t fail;              /* this call, from 1; 0: none */
    WmCall_ log[WM_LOG];
} ws_;

static void *const ws_window_ = (void *)(uintptr_t)0x77u;

static int32_t ws_add_(void *hwnd, uint32_t what, int32_t a, int32_t b, int32_t c, int32_t d)
{
    LNV_CHECK(hwnd == ws_window_);
    if (ws_.n < (uint32_t)WM_LOG) {
        WmCall_ *l = &ws_.log[ws_.n];
        l->what = what;
        l->v[0] = a;
        l->v[1] = b;
        l->v[2] = c;
        l->v[3] = d;
    }
    ws_.n++;
    return ws_.n == ws_.fail ? (int32_t)0x80070057L : 0;
}

static uint32_t ws_build_(void) { return ws_.build; }
static int32_t ws_attribute_(void *hwnd, uint32_t attribute, uint32_t value) { return ws_add_(hwnd, attribute, (int32_t)value, 0, 0, 0); }
static int32_t ws_frame_(void *hwnd, int32_t l, int32_t r, int32_t t, int32_t b) { return ws_add_(hwnd, 0u, l, r, t, b); }

static void ws_expect_(int line, const WmCall_ *calls, uint32_t count)
{
    uint32_t i;
    bool same = ws_.n == count;
    for (i = 0u; same && i < count; ++i) same = memcmp(&ws_.log[i], &calls[i], sizeof(calls[i])) == 0;
    if (!same) {
        printf("  line %d: %u calls, not %u\n", line, (unsigned)ws_.n, (unsigned)count);
        for (i = 0u; i < ws_.n && i < (uint32_t)WM_LOG; ++i) {
            printf("    %u: %d %d %d %d\n", (unsigned)ws_.log[i].what, (int)ws_.log[i].v[0], (int)ws_.log[i].v[1], (int)ws_.log[i].v[2],
                   (int)ws_.log[i].v[3]);
        }
    }
    LNV_CHECK(same);
    ws_.n = 0u;
}

/* The numbers are those of dwmapi.h: 20 dark, 33 corners, 38 material; 1 none, 2 Mica, 3 Acrylic, 4 Mica Alt. */
#define WS_EXPECT_(...) \
    do { \
        static const WmCall_ calls_[] = {__VA_ARGS__}; \
        ws_expect_(__LINE__, calls_, (uint32_t)LNV_ARRAY_COUNT(calls_)); \
    } while (0)

static void test_material_win32(void)
{
    static const LnvWin32MaterialSystem_ sys = {ws_build_, ws_attribute_, ws_frame_};
    const uint32_t all = (1u << LNV_WINDOW_MATERIAL_MAIN) | (1u << LNV_WINDOW_MATERIAL_TABBED) | (1u << LNV_WINDOW_MATERIAL_TRANSIENT);
    memset(&ws_, 0, sizeof(ws_));
    lnv_win32_material_use_for_test_(&sys);

    LNV_CHECK_EQ_U64(lnv_win32_materials_(), 0u);   /* the system does not say what it is */
    ws_.build = 19045u;
    LNV_CHECK_EQ_U64(lnv_win32_materials_(), 0u);
    ws_.build = 22000u;                             /* the first Windows 11 has Mica only by a number that nobody documents */
    LNV_CHECK_EQ_U64(lnv_win32_materials_(), 0u);
    ws_.build = 22621u;
    LNV_CHECK_EQ_U64(lnv_win32_materials_(), all);
    ws_.build = 26300u;
    LNV_CHECK_EQ_U64(lnv_win32_materials_(), all);
    LNV_CHECK_EQ_U64(ws_.n, 0u);

    /* The frame of the system: under the whole window, and back. Between two materials the frame stays. */
    LNV_CHECK(lnv_win32_material_set_(ws_window_, LNV_WIN32_MATERIAL_FRAME_SYSTEM_, 0u, LNV_WINDOW_MATERIAL_MAIN, true) >= 0);
    WS_EXPECT_({38u, {2, 0, 0, 0}}, {0u, {-1, -1, -1, -1}}, {20u, {1, 0, 0, 0}});
    LNV_CHECK(lnv_win32_material_set_(ws_window_, LNV_WIN32_MATERIAL_FRAME_SYSTEM_, LNV_WINDOW_MATERIAL_MAIN, LNV_WINDOW_MATERIAL_TABBED, true) >= 0);
    WS_EXPECT_({38u, {4, 0, 0, 0}}, {20u, {1, 0, 0, 0}});
    LNV_CHECK(lnv_win32_material_set_(ws_window_, LNV_WIN32_MATERIAL_FRAME_SYSTEM_, LNV_WINDOW_MATERIAL_TABBED, LNV_WINDOW_MATERIAL_TRANSIENT, false) >= 0);
    WS_EXPECT_({38u, {3, 0, 0, 0}}, {20u, {0, 0, 0, 0}});
    LNV_CHECK(lnv_win32_material_set_(ws_window_, LNV_WIN32_MATERIAL_FRAME_SYSTEM_, LNV_WINDOW_MATERIAL_TRANSIENT, LNV_WINDOW_MATERIAL_TRANSIENT, true) >= 0);
    WS_EXPECT_({20u, {1, 0, 0, 0}});
    LNV_CHECK(lnv_win32_material_set_(ws_window_, LNV_WIN32_MATERIAL_FRAME_SYSTEM_, LNV_WINDOW_MATERIAL_TRANSIENT, LNV_WINDOW_MATERIAL_NONE, true) >= 0);
    WS_EXPECT_({38u, {1, 0, 0, 0}}, {0u, {0, 0, 0, 0}}, {20u, {1, 0, 0, 0}});

    /* A title bar of the application: the system must not draw its buttons under it, so nothing at the top; the shadow stays. */
    LNV_CHECK(lnv_win32_material_set_(ws_window_, LNV_WIN32_MATERIAL_FRAME_OWN_, 0u, LNV_WINDOW_MATERIAL_MAIN, false) >= 0);
    WS_EXPECT_({38u, {2, 0, 0, 0}}, {0u, {0, 0, 0, 1}}, {20u, {0, 0, 0, 0}});
    LNV_CHECK(lnv_win32_material_set_(ws_window_, LNV_WIN32_MATERIAL_FRAME_OWN_, LNV_WINDOW_MATERIAL_MAIN, 0u, false) >= 0);
    WS_EXPECT_({38u, {1, 0, 0, 0}}, {0u, {0, 0, 0, 1}}, {20u, {0, 0, 0, 0}});

    /* No frame at all: only then the corners have to be asked for. */
    LNV_CHECK(lnv_win32_material_set_(ws_window_, LNV_WIN32_MATERIAL_FRAME_BARE_, 0u, LNV_WINDOW_MATERIAL_TRANSIENT, true) >= 0);
    WS_EXPECT_({38u, {3, 0, 0, 0}}, {0u, {0, 0, 0, 1}}, {33u, {2, 0, 0, 0}}, {20u, {1, 0, 0, 0}});
    LNV_CHECK(lnv_win32_material_set_(ws_window_, LNV_WIN32_MATERIAL_FRAME_BARE_, LNV_WINDOW_MATERIAL_TRANSIENT, 0u, true) >= 0);
    WS_EXPECT_({38u, {1, 0, 0, 0}}, {0u, {0, 0, 0, 0}}, {33u, {0, 0, 0, 0}}, {20u, {1, 0, 0, 0}});

    /* The system refuses the material, or the frame: then the one before is put back. Neither corners nor the shade are worth an error. */
    ws_.fail = 1u;
    LNV_CHECK(lnv_win32_material_set_(ws_window_, LNV_WIN32_MATERIAL_FRAME_SYSTEM_, LNV_WINDOW_MATERIAL_MAIN, LNV_WINDOW_MATERIAL_TABBED, true) < 0);
    WS_EXPECT_({38u, {4, 0, 0, 0}});
    ws_.fail = 2u;
    LNV_CHECK(lnv_win32_material_set_(ws_window_, LNV_WIN32_MATERIAL_FRAME_SYSTEM_, 0u, LNV_WINDOW_MATERIAL_MAIN, true) < 0);
    WS_EXPECT_({38u, {2, 0, 0, 0}}, {0u, {-1, -1, -1, -1}}, {38u, {1, 0, 0, 0}});
    ws_.fail = 3u;
    LNV_CHECK(lnv_win32_material_set_(ws_window_, LNV_WIN32_MATERIAL_FRAME_BARE_, 0u, LNV_WINDOW_MATERIAL_MAIN, true) >= 0);
    WS_EXPECT_({38u, {2, 0, 0, 0}}, {0u, {0, 0, 0, 1}}, {33u, {2, 0, 0, 0}}, {20u, {1, 0, 0, 0}});
    ws_.fail = 4u;
    LNV_CHECK(lnv_win32_material_set_(ws_window_, LNV_WIN32_MATERIAL_FRAME_BARE_, 0u, LNV_WINDOW_MATERIAL_MAIN, true) >= 0);
    ws_.n = 0u;
    ws_.fail = 0u;

    lnv_win32_material_shade_(ws_window_, true);
    WS_EXPECT_({20u, {1, 0, 0, 0}});
    lnv_win32_material_use_for_test_(NULL);
}

#endif

LNV_TEST_SUITE(window_material) = {
    {"material.window", test_material_window},
#if defined(_WIN32) && defined(LNV_TEST_PLATFORM_SDL3)
    {"material.win32", test_material_win32},
#endif
};
LNV_TEST_SUITE_COUNT(window_material);
