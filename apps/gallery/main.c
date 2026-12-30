/*
 * Lunivect Gallery v1 - Phase 2 reference showcase application (T2-GAL-01).
 * SPDX-License-Identifier: MIT
 *
 * Options:
 *   --software                         Use software GPU adapter (WARP / lavapipe)
 *   --frames N                         Render N iterations and exit cleanly
 *   --windows N                        Open N initial Gallery windows (1..16)
 *   --page <slug>                      Initial page (overview|buttons|selection|range|input|media|text|dpi_theme|extended|overlays|pro_widgets|workbench|motion|color)
 *   --theme <light|dark|hc>            Initial theme
 *   --density <compact|regular|comfy>  Initial density
 */
#include "gallery_pages.h"
#include "lunivect/app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GAL_MAX_WINDOWS 16u

typedef struct GalWinSlot {
    bool active;
    LnvWindow *win;
    LnvGalleryState gallery;
    char title[64];
} GalWinSlot;

typedef struct GalAppCtx {
    LnvContext *ctx;
    LnvApp *app;
    GalWinSlot slots[GAL_MAX_WINDOWS];
    uint32_t open_count;
    uint32_t next_id;
    LnvGalleryPageId initial_page;
    LnvBuiltinTheme theme;
    LnvDensity density;
    bool continuous;
    bool open_window_pending;
} GalAppCtx;

static void gal_app_on_theme_changed(void *user, LnvBuiltinTheme theme, LnvDensity density)
{
    GalAppCtx *ga = (GalAppCtx *)user;
    LnvBuiltinThemeOptions to = lnv_builtin_theme_options_default();
    LnvTheme *th = NULL;
    uint32_t i;
    if (ga == NULL) return;
    ga->theme = theme;
    ga->density = density;
    to.density = density;
    if (lnv_theme_create_builtin(ga->ctx, theme, &to, &th) == LNV_OK) {
        (void)lnv_app_set_theme(ga->app, th);
        lnv_theme_release(th);
    }
    for (i = 0u; i < GAL_MAX_WINDOWS; ++i) {
        if (ga->slots[i].active) {
            ga->slots[i].gallery.current_theme = theme;
            ga->slots[i].gallery.current_density = density;
        }
    }
}

static void gal_app_on_new_window(void *user)
{
    GalAppCtx *ga = (GalAppCtx *)user;
    if (ga != NULL && ga->app != NULL) {
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_USER;
        ev.u.user.code = 1;
        (void)lnv_platform_push_event(lnv_app_platform(ga->app), &ev);
    }
}

/* What the window has of its display, for the page of the colors. */
static void gal_app_color_state(void *user, const LnvGalleryState *st, char *out, size_t cap)
{
    static const char *const kinds[] = {"not known", "sRGB", "wide gamut", "HDR"};
    static const char *const spaces[] = {"sRGB", "Display P3", "linear scRGB, half floats"};
    const GalAppCtx *ga = (const GalAppCtx *)user;
    LnvWindowColorState s = lnv_window_color_state_init();
    char white[32] = "not known";
    uint32_t i;
    for (i = 0u; i < GAL_MAX_WINDOWS && &ga->slots[i].gallery != st; ++i) {}
    if (i == GAL_MAX_WINDOWS || ga->slots[i].win == NULL || lnv_window_color_state(ga->slots[i].win, &s) != LNV_OK) return;
    if (s.white_nits > 0.0f) (void)snprintf(white, sizeof(white), "%.0f cd/m2", (double)s.white_nits);
    (void)snprintf(out, cap, "Display: %s. The window uses: %s (%s).\nWhite: %s. Brightest: %.2f times white.",
                   kinds[s.display <= 3u ? s.display : 0u], kinds[s.active <= 3u ? s.active : 0u],
                   spaces[s.color_space <= 2u ? s.color_space : 0u], white, (double)s.headroom);
}

static bool gal_app_on_frame(void *user, LnvApp *app, const LnvAppFrame *fr)
{
    GalAppCtx *ga = (GalAppCtx *)user;
    uint32_t i;
    LNV_UNUSED(app);
    for (i = 0u; i < GAL_MAX_WINDOWS; ++i) {
        if (ga->slots[i].active && ga->slots[i].win == fr->window) lnv_gallery_update_color_state(&ga->slots[i].gallery);
    }
    return false;
}

static bool gal_app_open_window(GalAppCtx *ga, LnvGalleryPageId page)
{
    uint32_t idx;
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvGalleryOptions go;
    LnvWindow *win = NULL;
    LnvResult r;

    for (idx = 0u; idx < GAL_MAX_WINDOWS; ++idx) {
        if (!ga->slots[idx].active) break;
    }
    if (idx >= GAL_MAX_WINDOWS) return false;

    ga->next_id++;
    (void)snprintf(ga->slots[idx].title, sizeof(ga->slots[idx].title), "Lunivect Gallery #%u", ga->next_id);

    wd.title = ga->slots[idx].title;
    wd.width = 960;
    wd.height = 640;
    wd.flags = LNV_PLATFORM_WINDOW_RESIZABLE | LNV_PLATFORM_WINDOW_CUSTOM_CHROME;
    wd.ui = true;
    wd.color = lnv_window_color_auto();
    wd.frame_mode = ga->continuous ? LNV_FRAME_CONTINUOUS : LNV_FRAME_ON_DEMAND;
    r = lnv_window_create(ga->app, &wd, &win);
    if (r != LNV_OK) {
        fprintf(stderr, "gallery: lnv_window_create failed: %s\n", lnv_context_last_error(ga->ctx));
        return false;
    }

    memset(&go, 0, sizeof(go));
    go.include_chrome = true;
    go.show_new_window_button = true;
    go.window_title = ga->slots[idx].title;
    go.initial_page = page;
    go.initial_theme = ga->theme;
    go.initial_density = ga->density;
    go.on_theme_changed = gal_app_on_theme_changed;
    go.on_new_window = gal_app_on_new_window;
    go.color_state = gal_app_color_state;
    go.callback_user = ga;
    go.device = lnv_app_device(ga->app);

    ga->slots[idx].win = win;
    r = lnv_gallery_init(ga->ctx, lnv_window_ui(win), lnv_app_render2d(ga->app), &go, &ga->slots[idx].gallery);
    if (r != LNV_OK) {
        ga->slots[idx].win = NULL;
        lnv_window_destroy(win);
        return false;
    }
    ga->slots[idx].active = true;
    ga->open_count++;
    return true;
}

static void gal_app_close_slot(GalAppCtx *ga, uint32_t idx)
{
    if (idx >= GAL_MAX_WINDOWS || !ga->slots[idx].active) return;
    lnv_gallery_fini(&ga->slots[idx].gallery);
    if (ga->slots[idx].win != NULL) {
        lnv_window_destroy(ga->slots[idx].win);
        ga->slots[idx].win = NULL;
    }
    ga->slots[idx].active = false;
    if (ga->open_count > 0u) ga->open_count--;
}

static bool gal_app_on_event(void *user, LnvApp *app, const LnvEvent *ev)
{
    GalAppCtx *ga = (GalAppCtx *)user;
    uint32_t i;
    LNV_UNUSED(app);
    if (ga == NULL || ev == NULL) return false;
    if (ev->type == LNV_EVENT_USER && ev->u.user.code == 1) {
        (void)gal_app_open_window(ga, ga->initial_page);
        return true;
    }
    if (ev->type == LNV_EVENT_WINDOW_CLOSE_REQUESTED && ev->window_id != 0u) {
        for (i = 0u; i < GAL_MAX_WINDOWS; ++i) {
            if (ga->slots[i].active && lnv_window_id(ga->slots[i].win) == ev->window_id) {
                gal_app_close_slot(ga, i);
                if (ga->open_count == 0u) lnv_app_quit(ga->app);
                return true;
            }
        }
    }
    return false;
}

int main(int argc, char **argv)
{
    GalAppCtx ga;
    LnvAppDesc ad = lnv_app_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    uint32_t max_frames = 0u;
    uint32_t init_windows = 1u;
    bool software = false;
    int i;
    uint32_t w;
    LnvResult r;

    memset(&ga, 0, sizeof(ga));
    ga.initial_page = LNV_GAL_PAGE_OVERVIEW;
    ga.theme = LNV_BUILTIN_THEME_LIGHT;
    ga.density = LNV_DENSITY_REGULAR;

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--software") == 0) {
            software = true;
        } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            max_frames = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--windows") == 0 && i + 1 < argc) {
            init_windows = (uint32_t)strtoul(argv[++i], NULL, 10);
            if (init_windows < 1u) init_windows = 1u;
            if (init_windows > GAL_MAX_WINDOWS) init_windows = GAL_MAX_WINDOWS;
        } else if (strcmp(argv[i], "--page") == 0 && i + 1 < argc) {
            LnvGalleryPageId pid;
            if (lnv_gallery_parse_page(argv[++i], &pid)) ga.initial_page = pid;
        } else if (strcmp(argv[i], "--theme") == 0 && i + 1 < argc) {
            const char *t = argv[++i];
            if (strcmp(t, "dark") == 0) ga.theme = LNV_BUILTIN_THEME_DARK;
            else if (strcmp(t, "hc") == 0) ga.theme = LNV_BUILTIN_THEME_HIGH_CONTRAST;
            else ga.theme = LNV_BUILTIN_THEME_LIGHT;
        } else if (strcmp(argv[i], "--density") == 0 && i + 1 < argc) {
            const char *d = argv[++i];
            if (strcmp(d, "compact") == 0) ga.density = LNV_DENSITY_COMPACT;
            else if (strcmp(d, "comfy") == 0 || strcmp(d, "comfortable") == 0) ga.density = LNV_DENSITY_COMFORTABLE;
            else ga.density = LNV_DENSITY_REGULAR;
        }
    }
    ga.continuous = (max_frames > 0u);

    r = lnv_context_create(NULL, &ga.ctx);
    if (r != LNV_OK) return 1;

    if (software) gd.flags = LNV_GPU_DEVICE_SOFTWARE;
    ad.app_name = "Lunivect Gallery";
    ad.gpu = &gd;
    ad.callbacks.user = &ga;
    ad.callbacks.event = gal_app_on_event;
    ad.callbacks.frame = gal_app_on_frame;
    r = lnv_app_create(ga.ctx, &ad, &ga.app);
    if (r != LNV_OK) {
        fprintf(stderr, "gallery: lnv_app_create failed: %s\n", lnv_context_last_error(ga.ctx));
        lnv_context_destroy(ga.ctx);
        return 1;
    }

    (void)lnv_app_set_date_language(ga.app, NULL); /* dates as the user has them; without it, ISO 8601 */
    for (w = 0u; w < init_windows; ++w) {
        LnvGalleryPageId page = (w == 0u) ? ga.initial_page : (LnvGalleryPageId)(w % (uint32_t)LNV_GAL_PAGE_COUNT);
        if (!gal_app_open_window(&ga, page)) break;
    }
    if (ga.open_count == 0u) {
        lnv_app_destroy(ga.app);
        lnv_context_destroy(ga.ctx);
        return 1;
    }

    if (max_frames > 0u) {
        uint32_t f;
        bool quit = false;
        for (f = 0u; f < max_frames && !quit; ++f) {
            if (lnv_app_poll(ga.app, &quit) != LNV_OK) break;
        }
    } else {
        (void)lnv_app_run(ga.app);
    }

    for (w = 0u; w < GAL_MAX_WINDOWS; ++w) {
        gal_app_close_slot(&ga, w);
    }
    lnv_app_destroy(ga.app);
    lnv_context_destroy(ga.ctx);
    return 0;
}
