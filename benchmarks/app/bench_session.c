/*
 * See bench_session.h.
 * SPDX-License-Identifier: MIT
 */
#include "bench_session.h"
#include "bench_render2d_filters.h"

/* The ones that RFC-0029 §10.1 has numbers for, and those next to them; each kind after the same without the effect. */
#define BS_EFFECTS \
    "full_plain,full_blur_3,full_blur_6,full_blur_12,full_blur_24,full_blur_64,cards_plain,cards_shadow_8,cards_shadow_24,onelayer_plain," \
    "onelayer_shadow_8,onelayer_shadow_24,page_plain," \
    "page_bar_20,page_panes_20,page_glass_bar,page_glass_8,page_glass_1x8,full_bloom_8,full_bloom_24,full_bloom_64"

/* On the thread of the application, with nothing to wait for any more. */
static void bs_finish(LnvUi *ui, void *user)
{
    BsRun *run = (BsRun *)user;
    LNV_UNUSED(ui);
    if (run->thread != NULL) lnv_thread_join(run->thread);
    run->thread = NULL;
    run->done(run->user, run->good);
}

static void bs_effects(void *user)
{
    BsRun *run = (BsRun *)user;
    const char *argv[9] = {"", "--backend", NULL, "--frames", "60", "--warmup", "20", "--scene", BS_EFFECTS};
    argv[2] = lnv_gpu_backend_name(lnv_gpu_device_backend(lnv_app_device(run->app)));
    if (bench_render2d_filters(9, argv, run->line, run->user) != 0) run->good = false;
    (void)lnv_ui_post(lnv_window_ui(run->win), bs_finish, run);
}

static void bs_frames_done(void *user)
{
    BsRun *run = (BsRun *)user;
    run->good = fp_result == LNV_OK;
    if (run->what.effects && run->good) {
        if (lnv_thread_create(NULL, bs_effects, run, "effects", &run->thread) == LNV_OK) return;
        run->good = false;
    }
    bs_finish(NULL, run);
}

LnvResult bs_start(BsRun *run, const char *arguments)
{
    FwRun *f = &run->frames;
    const LnvResult r = bs_read(arguments, &run->what);
    if (r != LNV_OK) return r;
    f->ctx = run->ctx;
    f->app = run->app;
    f->win = run->win;
    f->line = run->line;
    f->warmth = run->warmth;
    f->scene = run->what.scene;
    f->seconds = run->what.seconds;
    f->heat_s = run->what.heat_s;
    f->done = bs_frames_done;
    f->done_user = run;
    f->user = run->user;
    return fw_start(f);
}

void bs_end(BsRun *run)
{
    if (run->thread != NULL) lnv_thread_join(run->thread);
    run->thread = NULL;
    fw_end(&run->frames);
}
