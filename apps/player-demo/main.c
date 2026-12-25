/*
 * Lunivect Player Demo - Phase 3 validation desktop application (T3-VAL-01).
 * SPDX-License-Identifier: MIT
 *
 * Options:
 *   --software       Use software GPU adapter (WARP / lavapipe)
 *   --offline        Use deterministic offline audio engine (for CI / headless smoke)
 *   --binary         Load compiled player.lnvlb instead of player.lnvl source
 *   --bitperfect     Start in BITPERFECT mode
 *   --frames N       Poll/render N frames and exit cleanly
 *   --theme <light|dark>
 */
#include "player_core.h"
#include "lunivect/app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct PlayerAppCtx {
    LnvApp        *app;
    LnvWindow     *win;
    LnvPlayerState player;
} PlayerAppCtx;

static bool on_app_event_(void *user, LnvApp *app, const LnvEvent *ev)
{
    PlayerAppCtx *pa = (PlayerAppCtx *)user;
    LNV_UNUSED(app);
    if (pa == NULL || ev == NULL) return false;
    if (ev->type == LNV_EVENT_WINDOW_CLOSE_REQUESTED) {
        lnv_app_quit(pa->app);
        return true;
    }
    return false;
}

int main(int argc, char **argv)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvAppDesc ad = lnv_app_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvPlayerOptions po;
    LnvContext *ctx = NULL;
    PlayerAppCtx pa;
    uint32_t max_frames = 0u;
    bool software = false;
    LnvResult r;
    int i;

    memset(&pa, 0, sizeof(pa));
    memset(&po, 0, sizeof(po));
    po.track_count = LNV_PLAYER_DEFAULT_TRACK_COUNT;
    po.theme = LNV_BUILTIN_THEME_DARK;

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--software") == 0) {
            software = true;
        } else if (strcmp(argv[i], "--offline") == 0) {
            po.offline_audio = true;
        } else if (strcmp(argv[i], "--binary") == 0) {
            po.use_binary = true;
        } else if (strcmp(argv[i], "--bitperfect") == 0) {
            po.start_bitperfect = true;
        } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            max_frames = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--theme") == 0 && i + 1 < argc) {
            const char *t = argv[++i];
            if (strcmp(t, "light") == 0) po.theme = LNV_BUILTIN_THEME_LIGHT;
            else po.theme = LNV_BUILTIN_THEME_DARK;
        }
    }

    r = lnv_context_create(&cd, &ctx);
    if (r != LNV_OK) {
        fprintf(stderr, "player-demo: lnv_context_create failed (%d)\n", (int)r);
        return 1;
    }

    if (software) gd.flags = LNV_GPU_DEVICE_SOFTWARE;
    ad.app_name = "Lunivect Player Demo";
    ad.gpu = &gd;
    ad.callbacks.user = &pa;
    ad.callbacks.event = on_app_event_;
    r = lnv_app_create(ctx, &ad, &pa.app);
    if (r != LNV_OK) {
        fprintf(stderr, "player-demo: lnv_app_create failed: %s\n", lnv_context_last_error(ctx));
        lnv_context_destroy(ctx);
        return 1;
    }

    r = lnv_app_enable_drag_drop(pa.app, 0u); /* tracks can be moved in the list */
    if (r != LNV_OK) fprintf(stderr, "player-demo: %s\n", lnv_context_last_error(ctx)); /* it plays all the same */

    wd.title = "Lunivect Player Demo (Phase 3 Validation)";
    wd.width = 1120;
    wd.height = 700;
    wd.flags = LNV_PLATFORM_WINDOW_RESIZABLE;
    wd.ui = true;
    wd.frame_mode = LNV_FRAME_CONTINUOUS;

    r = lnv_window_create(pa.app, &wd, &pa.win);
    if (r != LNV_OK) {
        fprintf(stderr, "player-demo: lnv_window_create failed: %s\n", lnv_context_last_error(ctx));
        lnv_app_destroy(pa.app);
        lnv_context_destroy(ctx);
        return 1;
    }

    r = lnv_player_init(ctx, lnv_window_ui(pa.win), &po, &pa.player);
    if (r != LNV_OK) {
        fprintf(stderr, "player-demo: lnv_player_init failed (%d): %s\n", (int)r, lnv_context_last_error(ctx));
        lnv_window_destroy(pa.win);
        lnv_app_destroy(pa.app);
        lnv_context_destroy(ctx);
        return 1;
    }

    if (max_frames > 0u) {
        uint32_t f;
        bool quit = false;
        for (f = 0u; f < max_frames && !quit; ++f) {
            lnv_player_tick(&pa.player);
            r = lnv_app_poll(pa.app, &quit);
            if (r != LNV_OK) break;
        }
    } else {
        bool quit = false;
        while (!quit) {
            lnv_player_tick(&pa.player);
            r = lnv_app_poll(pa.app, &quit);
            if (r != LNV_OK) break;
        }
    }

    lnv_player_destroy(&pa.player);
    lnv_window_destroy(pa.win);
    lnv_app_destroy(pa.app);
    lnv_context_destroy(ctx);
    return (r == LNV_OK) ? 0 : 1;
}
