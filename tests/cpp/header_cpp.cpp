// Public headers must be usable from C++17 with extern "C" linkage.
// SPDX-License-Identifier: MIT
#include <lunivect.h>
#if defined(LNV_HAS_GPU)
#  include <lunivect/backend/gpu.h>
#  include <lunivect/gpu_metal.h>
#endif
#if defined(LNV_HAS_MEDIA) && defined(LNV_HAS_UI)
#  include <lunivect/media_ui.h>
#endif

#include <cstdio>
#include <cstring>

int main()
{
    LnvContext *ctx = nullptr;
    LnvContextDesc desc = lnv_context_desc_default();
    if (lnv_context_create(&desc, &ctx) != LNV_OK) return 1;
    LnvVec v;
    lnv_vec_init(&v, lnv_context_allocator(ctx), sizeof(int), alignof(int));
    for (int i = 0; i < 10; ++i) {
        if (lnv_vec_push(&v, &i) != LNV_OK) return 2;
    }
    int ok = *LNV_VEC_AT(&v, int, 9) == 9;
    {
        LnvSystemCursor cur = LNV_CURSOR_POINTER;
        LnvWindowHit hit = LNV_WINDOW_HIT_MAXIMIZE;
        ok = ok && cur == 11u && hit == 3u;
    }
#if defined(LNV_HAS_GPU)
    {
        const LnvGpuFormatInfo *info = lnv_gpu_format_info(LNV_GPU_FORMAT_RGBA8_UNORM);
        LnvGpuDevice *dev = nullptr;
        ok = ok && info != nullptr && info->bytes_per_pixel == 4 && sizeof(LnvGpuCmd) <= 64;
        /* a real device where a backend is compiled in, otherwise an explicit error (never a fake device) */
        LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
#if defined(__ANDROID__)
        dd.flags = LNV_GPU_DEVICE_REQUIRE_HARDWARE;   /* Android has no software rasterizer (lavapipe) */
#elif defined(__APPLE__)
        dd.flags = 0;   /* Metal has no software device (RFC-0006) */
#else
        dd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
        LnvResult r = lnv_gpu_device_create(ctx, &dd, &dev);
        ok = ok && (r == LNV_OK ? dev != nullptr : (r == LNV_ERR_NOT_IMPLEMENTED && dev == nullptr));
        lnv_gpu_device_destroy(dev);
    }
#endif
    lnv_vec_destroy(&v);
#if defined(LNV_HAS_ANIMATION)
    {
        LnvEasing e = lnv_easing_preset(LNV_EASE_STANDARD);
        LnvAnimDriver *drv = nullptr;
        ok = ok && lnv_ease_validate(&e) == LNV_OK && lnv_ease_eval(&e, 0.5f) > 0.5f;
        ok = ok && lnv_anim_driver_create(ctx, nullptr, &drv) == LNV_OK && drv != nullptr;
        lnv_anim_driver_destroy(drv);
    }
#endif
#if defined(LNV_HAS_AUDIO)
    {
        LnvAudioEngineDesc aed = lnv_audio_engine_desc_default();
        LnvAudioEngine *aeng = nullptr;
        uint32_t dev_cnt = 0;
        aed.flags = LNV_AUDIO_ENGINE_OFFLINE;
        ok = ok && lnv_audio_engine_create(ctx, &aed, &aeng) == LNV_OK && aeng != nullptr;
        ok = ok && lnv_audio_engine_list_devices(aeng, nullptr, 0, &dev_cnt) == LNV_OK && dev_cnt >= 1u;
        lnv_audio_engine_destroy(aeng);
    }
#endif
#if defined(LNV_HAS_MEDIA)
    {
        uint32_t cap_cnt = 0;
        ok = ok && lnv_media_audio_caps(ctx, nullptr, 0, &cap_cnt) == LNV_OK && cap_cnt >= 5u;
    }
#endif
#if defined(LNV_HAS_UI)
    {
        LnvUi *ui = nullptr;
        LnvUiDesc ud = lnv_ui_desc_default();
        ok = ok && lnv_ui_create(ctx, &ud, &ui) == LNV_OK && ui != nullptr;
        ok = ok && lnv_node_is_valid(ui, lnv_ui_root(ui));
        ok = ok && lnv_node_set_float(ui, lnv_ui_root(ui), LNV_PROP_OPACITY, 0.75f) == LNV_OK;
        ok = ok && lnv_node_get_float(ui, lnv_ui_root(ui), LNV_PROP_OPACITY) > 0.7f;
        lnv_ui_destroy(ui);
    }
#endif
#if defined(LNV_HAS_LAYOUT)
    {
        static const char k_doc[] = "--! lnvl 1\n{ Column; id = \"root\"; { Text; text = \"Hello\"; }; }\n";
        LnvLayoutLoadDesc ld = lnv_layout_load_desc_default();
        LnvLayoutDoc *doc = nullptr;
        LnvLayoutDiagList *diags = nullptr;
        ok = ok && lnv_layout_load_text(ctx, k_doc, std::strlen(k_doc), &ld, &doc, &diags) == LNV_OK;
        ok = ok && doc != nullptr && lnv_layout_doc_kind(doc) == LNV_LAYOUT_DOC_UI;
        lnv_layout_diag_list_destroy(diags);
        lnv_layout_doc_release(doc);
    }
#endif
    lnv_context_destroy(ctx);
    std::printf("%s\n", lnv_build_info());
    return ok ? 0 : 3;
}
