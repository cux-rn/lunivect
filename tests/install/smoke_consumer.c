/*
 * Out-of-tree installed SDK consumer smoke test (T4S-SDK-01, ADR-0018, KI-024).
 * SPDX-License-Identifier: MIT
 *
 * Links against an installed Lunivect prefix via find_package(Lunivect CONFIG REQUIRED) in
 * either static module mode (exercising transitive closure over SDL3-static, FreeType,
 * HarfBuzz, SheenBidi, libunibreak, volk, VMA, libogg/opus/vorbis, dav1d, Fontconfig, Threads)
 * or shared library mode (Lunivect::Lunivect). Runs completely headless (no display needed).
 */

#include <stdio.h>
#include <string.h>

#include <lunivect.h>

#include "smoke_pictures.h"     /* made by the svgc of the installed package */

#define CHECK(expr)                                                                         \
    do {                                                                                    \
        LnvResult r_ = (expr);                                                              \
        if (r_ != LNV_OK) {                                                                 \
            fprintf(stderr, "install smoke FAIL at %s:%d: %s -> %s (%d)\n",                 \
                    __FILE__, __LINE__, #expr, lnv_result_name(r_), (int)r_);               \
            return 1;                                                                       \
        }                                                                                   \
    } while (0)

int main(void)
{
    /* 1. Core + tracking allocator + locale-independent float parser */
    LnvTrackingAllocator tracker;
    CHECK(lnv_tracking_allocator_init(&tracker, NULL));

    double parsed = 0.0;
    size_t consumed = 0;
    CHECK(lnv_parse_f64("42.5", 4u, &parsed, &consumed));
    if (parsed != 42.5 || consumed != 4u) {
        fprintf(stderr, "install smoke FAIL: lnv_parse_f64 returned %g (%zu)\n", parsed, consumed);
        return 1;
    }

    LnvContextDesc ctx_desc = lnv_context_desc_default();
    ctx_desc.allocator = &tracker.iface;
    LnvContext *ctx = NULL;
    CHECK(lnv_context_create(&ctx_desc, &ctx));

    LnvDrawing *dot = NULL;
    CHECK(smoke_dot(ctx, &dot));
    if (!lnv_drawing_uses_current_color(dot)) {
        fprintf(stderr, "install smoke FAIL: the picture of lnv_add_svg is another one\n");
        return 1;
    }
    lnv_drawing_release(dot);

    /* 2. Platform (host backend runs headless; static link still pulls in SDL3::SDL3-static) */
    LnvPlatformDesc plat_desc = lnv_platform_desc_default();
    plat_desc.backend = LNV_PLATFORM_BACKEND_HOST;
    LnvPlatform *plat = NULL;
    CHECK(lnv_platform_create(ctx, &plat_desc, &plat));
    LnvPlatformCaps pcaps;
    lnv_platform_caps(plat, &pcaps);

    /* 3. GPU + Render2D (exercise GPU device/Render2D symbols; allow headless fallback if no GPU) */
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

    /* 4. Text engine (links FreeType, HarfBuzz, SheenBidi, libunibreak, Fontconfig/DWrite) */
    LnvTextEngineDesc text_desc;
    memset(&text_desc, 0, sizeof(text_desc));
    text_desc.size = (uint32_t)sizeof(text_desc);
    LnvTextEngine *text = NULL;
    CHECK(lnv_text_engine_create(ctx, &text_desc, &text));

    /* 5. Animation driver */
    LnvAnimDriverDesc anim_desc;
    memset(&anim_desc, 0, sizeof(anim_desc));
    anim_desc.size = (uint32_t)sizeof(anim_desc);
    LnvAnimDriver *anim = NULL;
    CHECK(lnv_anim_driver_create(ctx, &anim_desc, &anim));

    /* 6. UI + Layout runtime (loads a minimal .lnvl document) */
    LnvUiDesc ui_desc = lnv_ui_desc_default();
    ui_desc.render2d = r2d;
    ui_desc.text = text;
    LnvUi *ui = NULL;
    CHECK(lnv_ui_create(ctx, &ui_desc, &ui));

    static const char k_lnvl[] = "--! lnvl 1\n{ Column; { Text; text = \"hello\"; }; }\n";
    LnvLayoutLoadDesc load_desc = lnv_layout_load_desc_default();
    LnvLayoutDoc *doc = NULL;
    LnvLayoutDiagList *diags = NULL;
    CHECK(lnv_layout_load_text(ctx, k_lnvl, sizeof(k_lnvl) - 1u, &load_desc, &doc, &diags));
    if (diags != NULL) {
        lnv_layout_diag_list_destroy(diags);
    }
    lnv_layout_doc_release(doc);

    /* 7. Audio engine (offline mode; links miniaudio, SpeexDSP, KISS FFT, Signalsmith Stretch) */
    LnvAudioEngineDesc aud_desc = lnv_audio_engine_desc_default();
    LnvAudioEngine *aud = NULL;
    CHECK(lnv_audio_engine_create(ctx, &aud_desc, &aud));
    lnv_audio_engine_destroy(aud);

    /* 8. Media (links dr_libs, libogg, libopus, libvorbis, dav1d; bogus input fails cleanly) */
    static const uint8_t k_bogus[16] = {0};
    LnvMediaSourceDesc src_desc;
    memset(&src_desc, 0, sizeof(src_desc));
    src_desc.size = (uint32_t)sizeof(src_desc);
    LnvMediaSource *src = NULL;
    LnvResult mr = lnv_media_source_open_memory(ctx, k_bogus, sizeof(k_bogus), &src_desc, &src);
    if (mr == LNV_OK) {
        LnvMediaAudioDecoder *adec = NULL;
        LnvMediaAudioDecoderDesc adec_desc;
        memset(&adec_desc, 0, sizeof(adec_desc));
        adec_desc.size = (uint32_t)sizeof(adec_desc);
        if (lnv_media_audio_decoder_create(src, &adec_desc, &adec) == LNV_OK) {
            lnv_media_audio_decoder_destroy(adec);
        }

        LnvMediaVideoDecoder *vdec = NULL;
        LnvMediaVideoDecoderDesc vdec_desc = lnv_media_video_decoder_desc_default();
        if (lnv_media_video_decoder_create(src, &vdec_desc, &vdec) == LNV_OK) {
            lnv_media_video_decoder_destroy(vdec);
        }
        lnv_media_source_destroy(src);
    } else if (mr != LNV_ERR_INVALID_DATA && mr != LNV_ERR_UNSUPPORTED) {
        fprintf(stderr, "install smoke FAIL: unexpected media error %s (%d)\n",
                lnv_result_name(mr), (int)mr);
        return 1;
    }

    /* 9. Game2D loop + App default descriptor */
    LnvG2dLoop loop;
    LnvG2dLoopDesc loop_desc;
    memset(&loop_desc, 0, sizeof(loop_desc));
    loop_desc.size = (uint32_t)sizeof(loop_desc);
    loop_desc.fixed_dt_ns = 16666667;
    CHECK(lnv_g2d_loop_init(&loop, &loop_desc));

    LnvAppDesc app_desc = lnv_app_desc_default();
    if (app_desc.size != (uint32_t)sizeof(LnvAppDesc)) {
        fprintf(stderr, "install smoke FAIL: LnvAppDesc size mismatch\n");
        return 1;
    }

    /* Tear down in reverse dependency order and check zero memory leaks. */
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
        fprintf(stderr, "install smoke FAIL: leaked %llu allocs (%llu bytes)\n",
                (unsigned long long)stats.live_count, (unsigned long long)stats.live_bytes);
        return 1;
    }

#if defined(LNV_SMOKE_SHARED)
    const char *mode = "shared (Lunivect::Lunivect)";
#else
    const char *mode = "static (module targets + lunivect-deps closure)";
#endif
    printf("install smoke PASS [%s]: platform=%s, gpu=%s, live_bytes=0\n",
           mode, pcaps.backend_name, gpu != NULL ? "yes" : "headless");
    return 0;
}
