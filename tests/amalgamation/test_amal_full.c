/*
 * Smoke test for the `full` amalgamated distribution (T4S-SDK-01, ADR-0018 §4.1).
 * SPDX-License-Identifier: MIT
 *
 * Includes ONLY the generated amalgamated `lunivect.h` and exercises all 11 1.0 stable
 * modules (Core, Image, Platform, GPU, Render2D, Text, Animation, UI, Layout, App, Audio)
 * in a headless environment with LnvTrackingAllocator verifying zero memory leaks.
 */

#include <stdio.h>
#include <string.h>

#include "lunivect.h"

#define CHECK(expr)                                                                         \
    do {                                                                                    \
        LnvResult r_ = (expr);                                                              \
        if (r_ != LNV_OK) {                                                                 \
            fprintf(stderr, "amal.full.smoke FAIL at %s:%d: %s -> %s (%d)\n",               \
                    __FILE__, __LINE__, #expr, lnv_result_name(r_), (int)r_);               \
            return 1;                                                                       \
        }                                                                                   \
    } while (0)

int main(void)
{
    LnvTrackingAllocator tracker;
    CHECK(lnv_tracking_allocator_init(&tracker, NULL));

    double val = 0.0;
    size_t consumed = 0;
    CHECK(lnv_parse_f64("3.125", 5u, &val, &consumed));
    if (val != 3.125 || consumed != 5u) {
        fprintf(stderr, "amal.full.smoke FAIL: lnv_parse_f64 -> %g (%zu)\n", val, consumed);
        return 1;
    }

    LnvContextDesc ctx_desc = lnv_context_desc_default();
    ctx_desc.allocator = &tracker.iface;
    LnvContext *ctx = NULL;
    CHECK(lnv_context_create(&ctx_desc, &ctx));

    /* Platform (host backend) */
    LnvPlatformDesc plat_desc = lnv_platform_desc_default();
    plat_desc.backend = LNV_PLATFORM_BACKEND_HOST;
    LnvPlatform *plat = NULL;
    CHECK(lnv_platform_create(ctx, &plat_desc, &plat));

    /* Image (probing invalid bytes verifies Wuffs linkage cleanly) */
    static const uint8_t k_not_img[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    LnvImageInfo img_info;
    LnvResult ir = lnv_image_info(ctx, k_not_img, sizeof(k_not_img), &img_info);
    if (ir == LNV_OK) {
        fprintf(stderr, "amal.full.smoke FAIL: expected bogus image info to fail\n");
        return 1;
    }

    /* GPU + Render2D (best-effort headless creation) */
    LnvGpuDeviceDesc gpu_desc = lnv_gpu_device_desc_default();
    gpu_desc.backend = LNV_GPU_BACKEND_AUTO;
    LnvGpuDevice *gpu = NULL;
    LnvRender2D *r2d = NULL;
    if (lnv_gpu_device_create(ctx, &gpu_desc, &gpu) == LNV_OK) {
        LnvRender2DDesc r2d_desc;
        memset(&r2d_desc, 0, sizeof(r2d_desc));
        r2d_desc.size = (uint32_t)sizeof(r2d_desc);
        CHECK(lnv_render2d_create(gpu, &r2d_desc, &r2d));
    }

    /* Text + Animation + UI + Layout */
    LnvTextEngineDesc text_desc;
    memset(&text_desc, 0, sizeof(text_desc));
    text_desc.size = (uint32_t)sizeof(text_desc);
    LnvTextEngine *text = NULL;
    CHECK(lnv_text_engine_create(ctx, &text_desc, &text));

    LnvAnimDriverDesc anim_desc;
    memset(&anim_desc, 0, sizeof(anim_desc));
    anim_desc.size = (uint32_t)sizeof(anim_desc);
    LnvAnimDriver *anim = NULL;
    CHECK(lnv_anim_driver_create(ctx, &anim_desc, &anim));

    LnvUiDesc ui_desc = lnv_ui_desc_default();
    ui_desc.render2d = r2d;
    ui_desc.text = text;
    LnvUi *ui = NULL;
    CHECK(lnv_ui_create(ctx, &ui_desc, &ui));

    static const char k_lnvl[] = "--! lnvl 1\n{ Column; { Text; text = \"amal-full\"; }; }\n";
    LnvLayoutLoadDesc load_desc = lnv_layout_load_desc_default();
    LnvLayoutDoc *doc = NULL;
    LnvLayoutDiagList *diags = NULL;
    CHECK(lnv_layout_load_text(ctx, k_lnvl, sizeof(k_lnvl) - 1u, &load_desc, &doc, &diags));
    if (diags != NULL) {
        lnv_layout_diag_list_destroy(diags);
    }
    lnv_layout_doc_release(doc);

    /* Audio (offline output + SpeexDSP/KISS FFT/miniaudio linkage) */
    LnvAudioEngineDesc aud_desc = lnv_audio_engine_desc_default();
    aud_desc.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LnvAudioEngine *aud = NULL;
    CHECK(lnv_audio_engine_create(ctx, &aud_desc, &aud));
    LnvAudioOutputDesc out_desc = lnv_audio_output_desc_default();
    out_desc.spec.format = LNV_AUDIO_FMT_F32;
    out_desc.spec.sample_rate = 48000u;
    out_desc.spec.channels = 2u;
    LnvAudioOutput *aout = NULL;
    CHECK(lnv_audio_output_open(aud, &out_desc, &aout));
    float pcm[128];
    CHECK(lnv_audio_output_render_offline(aout, pcm, 64u));
    lnv_audio_output_close(aout);
    lnv_audio_engine_destroy(aud);

    /* App default descriptor sanity */
    LnvAppDesc app_desc = lnv_app_desc_default();
    if (app_desc.size != (uint32_t)sizeof(LnvAppDesc)) {
        fprintf(stderr, "amal.full.smoke FAIL: LnvAppDesc size mismatch\n");
        return 1;
    }

    /* Inspect default options + precondition before layout */
    {
        LnvInspectSnapshotOpts iopts = lnv_inspect_snapshot_opts_default();
        LnvStrBuf isb;
        LnvNode none = {0u};
        lnv_strbuf_init(&isb, lnv_context_allocator(ctx));
        if (iopts.size != (uint32_t)sizeof(LnvInspectSnapshotOpts) ||
            lnv_inspect_snapshot(ui, LNV_VIEWPORT_MAIN, none, &iopts, &isb) != LNV_ERR_PRECONDITION) {
            lnv_strbuf_destroy(&isb);
            fprintf(stderr, "amal.full.smoke FAIL: inspect precondition check\n");
            return 1;
        }
        lnv_strbuf_destroy(&isb);
    }

    lnv_ui_destroy(ui);
    lnv_anim_driver_destroy(anim);
    lnv_text_engine_destroy(text);
    if (r2d != NULL) {
        lnv_render2d_destroy(r2d);
    }
    if (gpu != NULL) {
        lnv_gpu_device_destroy(gpu);
    }
    lnv_platform_destroy(plat);
    lnv_context_destroy(ctx);

    LnvAllocStats stats;
    lnv_tracking_allocator_stats(&tracker, &stats);
    lnv_tracking_allocator_destroy(&tracker);
    if (stats.live_count != 0u || stats.live_bytes != 0u) {
        fprintf(stderr, "amal.full.smoke FAIL: leaked %llu allocs (%llu bytes)\n",
                (unsigned long long)stats.live_count, (unsigned long long)stats.live_bytes);
        return 1;
    }

    printf("amal.full.smoke PASS: 11 stable modules verified, gpu=%s, live_bytes=0\n",
           gpu != NULL ? "yes" : "headless");
    return 0;
}
