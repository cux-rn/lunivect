/*
 * PoC-7 native entry (T2-AND-02): GameActivity + Lunivect Vulkan swapchain lifecycle +
 * GameTextInput Chinese IME probe.
 * Experimental code only; never referenced or copied by src/ (AGENTS.md §2.8).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"
#include "lunivect/gpu.h"

#include <android/input.h>
#include <android/log.h>
#include <android/native_window.h>
#include <game-activity/native_app_glue/android_native_app_glue.h>
#include <jni.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#define LOG_TAG "LnvPoc7"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace {

constexpr int8_t kCmdImeShow = -1;
constexpr int8_t kCmdImeHide = -2;
constexpr int8_t kCmdImeClear = -3;
constexpr int8_t kCmdDumpStats = -4;

std::atomic<android_app *> g_active_app{nullptr};

struct PocState {
    android_app *app = nullptr;
    LnvTrackingAllocator trk{};
    LnvContext *ctx = nullptr;
    LnvLogSink sink{};
    LnvGpuDevice *dev = nullptr;
    LnvGpuSwapchain *sc = nullptr;
    uint32_t sc_w = 0;
    uint32_t sc_h = 0;
    bool resumed = false;
    bool ime_visible = false;
    bool need_first_frame_log = false;

    uint64_t total_frames = 0;
    uint64_t frames_since_init = 0;
    uint32_t sc_creates = 0;
    uint32_t sc_destroys = 0;
    uint32_t sc_resizes = 0;
    uint32_t sc_out_of_date = 0;
    uint32_t text_events = 0;
    uint32_t lnv_warnings = 0;
    uint32_t lnv_errors = 0;
    uint32_t render_errors = 0;
    uint32_t text_flash_frames = 0;
};

void on_lnv_log(void *user, const LnvLogRecord *rec)
{
    auto *st = static_cast<PocState *>(user);
    int prio = ANDROID_LOG_INFO;
    if (rec->level == LNV_LOG_WARN) {
        prio = ANDROID_LOG_WARN;
        if (st != nullptr) st->lnv_warnings++;
    } else if (rec->level >= LNV_LOG_ERROR) {
        prio = ANDROID_LOG_ERROR;
        if (st != nullptr) st->lnv_errors++;
    }
    __android_log_print(prio, LOG_TAG, "LNV_LOG [%s] %s",
                        rec->module != nullptr ? rec->module : "?",
                        rec->message != nullptr ? rec->message : "");
}

void dump_stats(const PocState &st, const char *reason)
{
    LnvAllocStats as{};
    lnv_tracking_allocator_stats(const_cast<LnvTrackingAllocator *>(&st.trk), &as);
    LOGI("STATS reason=%s frames=%llu since_init=%llu sc_w=%u sc_h=%u "
         "sc_creates=%u sc_destroys=%u sc_resizes=%u ood=%u text_events=%u "
         "lnv_warn=%u lnv_err=%u render_err=%u live_bytes=%llu",
         reason,
         static_cast<unsigned long long>(st.total_frames),
         static_cast<unsigned long long>(st.frames_since_init),
         st.sc_w, st.sc_h,
         st.sc_creates, st.sc_destroys, st.sc_resizes, st.sc_out_of_date, st.text_events,
         st.lnv_warnings, st.lnv_errors, st.render_errors,
         static_cast<unsigned long long>(as.live_bytes));
}

void destroy_swapchain(PocState *st)
{
    if (st->sc == nullptr) return;
    if (st->dev != nullptr) {
        LnvResult wr = lnv_gpu_wait_idle(st->dev);
        if (wr != LNV_OK) {
            st->render_errors++;
            LOGE("SWAPCHAIN_DESTROY wait_idle failed r=%d err=%s",
                 static_cast<int>(wr), lnv_context_last_error(st->ctx));
        }
    }
    lnv_gpu_swapchain_destroy(st->sc);
    st->sc = nullptr;
    st->sc_w = 0;
    st->sc_h = 0;
    st->sc_destroys++;
    LOGI("SWAPCHAIN_DESTROY #%u", st->sc_destroys);
}

void create_swapchain(PocState *st)
{
    if (st->dev == nullptr || st->app->window == nullptr) return;
    if (st->sc != nullptr) destroy_swapchain(st);

    const int32_t w = ANativeWindow_getWidth(st->app->window);
    const int32_t h = ANativeWindow_getHeight(st->app->window);
    if (w <= 0 || h <= 0) {
        LOGW("SWAPCHAIN_CREATE skipped invalid size %dx%d", w, h);
        return;
    }

    LnvGpuSwapchainDesc sd{};
    sd.size = static_cast<uint32_t>(sizeof(sd));
    sd.surface.kind = LNV_NATIVE_SURFACE_ANDROID;
    sd.surface.window = st->app->window;
    sd.width = static_cast<uint32_t>(w);
    sd.height = static_cast<uint32_t>(h);
    sd.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    sd.present_mode = LNV_GPU_PRESENT_FIFO;
    sd.debug_name = "poc7-android-sc";

    LnvResult r = lnv_gpu_swapchain_create(st->dev, &sd, &st->sc);
    if (r != LNV_OK) {
        st->render_errors++;
        LOGE("SWAPCHAIN_CREATE FAILED r=%d size=%dx%d err=%s",
             static_cast<int>(r), w, h, lnv_context_last_error(st->ctx));
        return;
    }
    st->sc_w = static_cast<uint32_t>(w);
    st->sc_h = static_cast<uint32_t>(h);
    st->sc_creates++;
    st->frames_since_init = 0;
    st->need_first_frame_log = true;
    LOGI("SWAPCHAIN_CREATE #%u %ux%u", st->sc_creates, st->sc_w, st->sc_h);
}

void sync_swapchain_size(PocState *st, const char *why, bool force_resize)
{
    if (st->sc == nullptr || st->app->window == nullptr) return;
    const int32_t w = ANativeWindow_getWidth(st->app->window);
    const int32_t h = ANativeWindow_getHeight(st->app->window);
    if (w <= 0 || h <= 0) return;
    if (!force_resize && static_cast<uint32_t>(w) == st->sc_w && static_cast<uint32_t>(h) == st->sc_h) {
        return;
    }
    const uint32_t old_w = st->sc_w;
    const uint32_t old_h = st->sc_h;
    (void)lnv_gpu_wait_idle(st->dev);
    LnvResult r = lnv_gpu_swapchain_resize(st->sc, static_cast<uint32_t>(w), static_cast<uint32_t>(h));
    if (r != LNV_OK) {
        st->render_errors++;
        LOGE("SWAPCHAIN_RESIZE FAILED why=%s %ux%u->%dx%d r=%d err=%s",
             why, old_w, old_h, w, h, static_cast<int>(r), lnv_context_last_error(st->ctx));
        return;
    }
    st->sc_w = static_cast<uint32_t>(w);
    st->sc_h = static_cast<uint32_t>(h);
    st->sc_resizes++;
    st->need_first_frame_log = true;
    LOGI("SWAPCHAIN_RESIZE #%u why=%s %ux%u->%ux%u", st->sc_resizes, why, old_w, old_h, st->sc_w, st->sc_h);
}

void request_ime(PocState *st, bool show, const char *source)
{
    if (st->app == nullptr || st->app->activity == nullptr) return;
    if (show) {
        GameActivity_setImeEditorInfo(st->app->activity, TYPE_CLASS_TEXT, IME_ACTION_DONE,
                                      IME_FLAG_NO_FULLSCREEN);
        GameActivity_showSoftInput(st->app->activity, GAMEACTIVITY_SHOW_SOFT_INPUT_IMPLICIT);
        LOGI("IME_REQUEST show source=%s", source);
    } else {
        GameActivity_hideSoftInput(st->app->activity, GAMEACTIVITY_HIDE_SOFT_INPUT_NOT_ALWAYS);
        LOGI("IME_REQUEST hide source=%s", source);
    }
}

void on_text_input_state(void *ctx, const GameTextInputState *state)
{
    auto *st = static_cast<PocState *>(ctx);
    st->text_events++;
    st->text_flash_frames = 15;

    const char *txt = (state != nullptr && state->text_UTF8 != nullptr) ? state->text_UTF8 : "";
    const int32_t len = (state != nullptr && state->text_length > 0) ? state->text_length : 0;

    // Encode raw UTF-8 bytes as hex (up to 96 bytes) so Chinese text is lossless in logs.
    char hex[96 * 2 + 4];
    int32_t n = len < 96 ? len : 96;
    for (int32_t i = 0; i < n; ++i) {
        std::snprintf(hex + i * 2, 3, "%02x", static_cast<unsigned char>(txt[i]));
    }
    hex[n * 2] = '\0';

    LOGI("TEXT_INPUT #%u len=%d sel=[%d,%d) comp=[%d,%d) text=\"%.*s\" hex=%s%s",
         st->text_events, len,
         state != nullptr ? state->selection.start : -1,
         state != nullptr ? state->selection.end : -1,
         state != nullptr ? state->composingRegion.start : -1,
         state != nullptr ? state->composingRegion.end : -1,
         len, txt, hex, len > 96 ? "..." : "");
}

void handle_app_cmd(android_app *app, int32_t cmd)
{
    auto *st = static_cast<PocState *>(app->userData);
    switch (cmd) {
    case APP_CMD_START:
        LOGI("CMD APP_CMD_START");
        break;
    case APP_CMD_RESUME:
        st->resumed = true;
        LOGI("CMD APP_CMD_RESUME");
        break;
    case APP_CMD_PAUSE:
        st->resumed = false;
        LOGI("CMD APP_CMD_PAUSE");
        break;
    case APP_CMD_STOP:
        LOGI("CMD APP_CMD_STOP");
        break;
    case APP_CMD_INIT_WINDOW:
        LOGI("CMD APP_CMD_INIT_WINDOW win=%p", static_cast<void *>(app->window));
        create_swapchain(st);
        break;
    case APP_CMD_TERM_WINDOW:
        LOGI("CMD APP_CMD_TERM_WINDOW");
        destroy_swapchain(st);
        break;
    case APP_CMD_WINDOW_RESIZED:
        LOGI("CMD APP_CMD_WINDOW_RESIZED");
        sync_swapchain_size(st, "WINDOW_RESIZED", false);
        break;
    case APP_CMD_CONFIG_CHANGED:
        LOGI("CMD APP_CMD_CONFIG_CHANGED orient=%d", AConfiguration_getOrientation(app->config));
        sync_swapchain_size(st, "CONFIG_CHANGED", false);
        break;
    case APP_CMD_CONTENT_RECT_CHANGED:
        LOGI("CMD APP_CMD_CONTENT_RECT_CHANGED rect=[%d,%d,%d,%d]",
             app->contentRect.left, app->contentRect.top, app->contentRect.right, app->contentRect.bottom);
        sync_swapchain_size(st, "CONTENT_RECT", false);
        break;
    case APP_CMD_WINDOW_INSETS_CHANGED: {
        ARect ime{};
        GameActivity_getWindowInsets(app->activity, GAMECOMMON_INSETS_TYPE_IME, &ime);
        LOGI("CMD APP_CMD_WINDOW_INSETS_CHANGED ime_insets=[%d,%d,%d,%d]",
             ime.left, ime.top, ime.right, ime.bottom);
        break;
    }
    case APP_CMD_SOFTWARE_KB_VIS_CHANGED:
        st->ime_visible = app->softwareKeyboardVisible;
        LOGI("CMD APP_CMD_SOFTWARE_KB_VIS_CHANGED visible=%d editorAction=%d",
             st->ime_visible ? 1 : 0, app->editorAction);
        break;
    case APP_CMD_EDITOR_ACTION:
        LOGI("CMD APP_CMD_EDITOR_ACTION action=%d", app->editorAction);
        break;
    case APP_CMD_GAINED_FOCUS:
        LOGI("CMD APP_CMD_GAINED_FOCUS");
        break;
    case APP_CMD_LOST_FOCUS:
        LOGI("CMD APP_CMD_LOST_FOCUS");
        break;
    case APP_CMD_DESTROY:
        LOGI("CMD APP_CMD_DESTROY");
        destroy_swapchain(st);
        break;
    case kCmdImeShow:
        request_ime(st, true, "broadcast");
        break;
    case kCmdImeHide:
        request_ime(st, false, "broadcast");
        break;
    case kCmdImeClear: {
        GameTextInputState empty{};
        empty.text_UTF8 = "";
        empty.text_length = 0;
        empty.selection = {0, 0};
        empty.composingRegion = {SPAN_UNDEFINED, SPAN_UNDEFINED};
        GameActivity_setTextInputState(app->activity, &empty);
        LOGI("IME_STATE_CLEARED");
        break;
    }
    case kCmdDumpStats:
        dump_stats(*st, "broadcast");
        break;
    default:
        break;
    }
}

void process_inputs(PocState *st)
{
    android_input_buffer *buf = android_app_swap_input_buffers(st->app);
    if (buf != nullptr) {
        for (uint64_t i = 0; i < buf->motionEventsCount; ++i) {
            const GameActivityMotionEvent &ev = buf->motionEvents[i];
            const int32_t action = ev.action & AMOTION_EVENT_ACTION_MASK;
            if (action == AMOTION_EVENT_ACTION_UP && ev.pointerCount > 0) {
                const float x = GameActivityPointerAxes_getX(&ev.pointers[0]);
                const float y = GameActivityPointerAxes_getY(&ev.pointers[0]);
                const float split = st->sc_h > 0 ? static_cast<float>(st->sc_h) * 0.6f : 800.0f;
                LOGI("TOUCH_UP x=%.1f y=%.1f split=%.1f", x, y, split);
                request_ime(st, y < split, "touch");
            }
        }
        android_app_clear_motion_events(buf);

        for (uint64_t i = 0; i < buf->keyEventsCount; ++i) {
            const GameActivityKeyEvent &ke = buf->keyEvents[i];
            LOGI("KEY_EVENT action=%d keyCode=%d unicode=0x%x", ke.action, ke.keyCode, ke.unicodeChar);
        }
        android_app_clear_key_events(buf);
    }

    if (st->app->textInputState != 0) {
        GameActivity_getTextInputState(st->app->activity, on_text_input_state, st);
        st->app->textInputState = 0;
    }
}

void render_frame(PocState *st)
{
    if (st->dev == nullptr || st->sc == nullptr || !st->resumed) return;

    // Catch size changes that occurred between callbacks.
    sync_swapchain_size(st, "POLL", false);
    if (st->sc == nullptr) return;

    LnvResult r = lnv_gpu_swapchain_wait(st->sc, 1000000000);
    if (r != LNV_OK && r != LNV_ERR_TIMEOUT) {
        st->render_errors++;
        LOGE("RENDER swapchain_wait r=%d err=%s", static_cast<int>(r), lnv_context_last_error(st->ctx));
        return;
    }

    r = lnv_gpu_begin_frame(st->dev, nullptr);
    if (r != LNV_OK) {
        st->render_errors++;
        LOGE("RENDER begin_frame r=%d err=%s", static_cast<int>(r), lnv_context_last_error(st->ctx));
        return;
    }

    LnvGpuTexture back{};
    r = lnv_gpu_swapchain_acquire(st->sc, &back);
    if (r == LNV_ERR_BUSY) {
        (void)lnv_gpu_end_frame(st->dev);
        return;
    }
    if (r != LNV_OK) {
        st->render_errors++;
        LOGE("RENDER acquire r=%d err=%s", static_cast<int>(r), lnv_context_last_error(st->ctx));
        (void)lnv_gpu_end_frame(st->dev);
        return;
    }

    LnvGpuCommandBuffer *cmd = nullptr;
    r = lnv_gpu_acquire_command_buffer(st->dev, &cmd);
    if (r != LNV_OK) {
        st->render_errors++;
        LOGE("RENDER acquire_cb r=%d", static_cast<int>(r));
        (void)lnv_gpu_end_frame(st->dev);
        return;
    }

    const float phase = static_cast<float>(st->total_frames % 180u) * (6.2831853f / 180.0f);
    const float wave = 0.5f + 0.5f * std::sin(phase);
    LnvGpuColorAttachment att{};
    att.texture = back;
    att.load = LNV_GPU_LOAD_CLEAR;
    att.store = LNV_GPU_STORE_STORE;
    if (st->text_flash_frames > 0) {
        st->text_flash_frames--;
        att.clear[0] = 0.85f;
        att.clear[1] = 0.65f;
        att.clear[2] = 0.15f;
    } else if (st->ime_visible) {
        att.clear[0] = 0.10f;
        att.clear[1] = 0.35f + 0.25f * wave;
        att.clear[2] = 0.30f;
    } else {
        att.clear[0] = 0.12f + 0.18f * wave;
        att.clear[1] = 0.18f;
        att.clear[2] = 0.38f + 0.25f * (1.0f - wave);
    }
    att.clear[3] = 1.0f;

    LnvGpuRenderPassDesc rp{};
    rp.color = &att;
    rp.color_count = 1;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_end_render_pass(cmd);

    r = lnv_gpu_submit(st->dev, cmd);
    if (r != LNV_OK) {
        st->render_errors++;
        LOGE("RENDER submit r=%d err=%s", static_cast<int>(r), lnv_context_last_error(st->ctx));
        (void)lnv_gpu_end_frame(st->dev);
        return;
    }

    r = lnv_gpu_swapchain_present(st->sc);
    if (r != LNV_OK) {
        st->render_errors++;
        LOGE("RENDER present r=%d err=%s", static_cast<int>(r), lnv_context_last_error(st->ctx));
    }

    r = lnv_gpu_end_frame(st->dev);
    if (r != LNV_OK) {
        st->render_errors++;
        LOGE("RENDER end_frame r=%d err=%s", static_cast<int>(r), lnv_context_last_error(st->ctx));
        return;
    }

    st->total_frames++;
    st->frames_since_init++;
    if (st->need_first_frame_log || (st->total_frames % 120u) == 0u) {
        st->need_first_frame_log = false;
        LOGI("FRAME_OK total=%llu since_init=%llu size=%ux%u sc_creates=%u sc_destroys=%u sc_resizes=%u errs=%u",
             static_cast<unsigned long long>(st->total_frames),
             static_cast<unsigned long long>(st->frames_since_init),
             st->sc_w, st->sc_h, st->sc_creates, st->sc_destroys, st->sc_resizes, st->render_errors);
    }
}

}  // namespace

extern "C" {

JNIEXPORT void JNICALL Java_dev_lunivect_poc7_MainActivity_nativeRequestIme(JNIEnv *, jobject, jboolean show)
{
    android_app *app = g_active_app.load(std::memory_order_acquire);
    if (app != nullptr) {
        android_app_write_cmd(app, show ? kCmdImeShow : kCmdImeHide);
    }
}

JNIEXPORT void JNICALL Java_dev_lunivect_poc7_MainActivity_nativeClearTextState(JNIEnv *, jobject)
{
    android_app *app = g_active_app.load(std::memory_order_acquire);
    if (app != nullptr) {
        android_app_write_cmd(app, kCmdImeClear);
    }
}

JNIEXPORT void JNICALL Java_dev_lunivect_poc7_MainActivity_nativeDumpStats(JNIEnv *, jobject)
{
    android_app *app = g_active_app.load(std::memory_order_acquire);
    if (app != nullptr) {
        android_app_write_cmd(app, kCmdDumpStats);
    }
}

void android_main(struct android_app *app)
{
    PocState st{};
    st.app = app;
    app->userData = &st;
    app->onAppCmd = handle_app_cmd;
    g_active_app.store(app, std::memory_order_release);

    LOGI("NATIVE_START android_main entered (NDK r30 + GameActivity 4.4.2)");

    if (lnv_tracking_allocator_init(&st.trk, nullptr) != LNV_OK) {
        LOGE("INIT tracking allocator failed");
        return;
    }

    st.sink.write = on_lnv_log;
    st.sink.user = &st;
    st.sink.min_level = LNV_LOG_INFO;

    LnvContextDesc cd{};
    cd.size = static_cast<uint32_t>(sizeof(cd));
    cd.allocator = &st.trk.iface;
    cd.log = &st.sink;
    if (lnv_context_create(&cd, &st.ctx) != LNV_OK) {
        LOGE("INIT lnv_context_create failed");
        lnv_tracking_allocator_destroy(&st.trk);
        return;
    }

    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    dd.backend = LNV_GPU_BACKEND_VULKAN;
    dd.flags = LNV_GPU_DEVICE_REQUIRE_HARDWARE;
    LnvResult r = lnv_gpu_device_create(st.ctx, &dd, &st.dev);
    if (r != LNV_OK) {
        LOGE("INIT lnv_gpu_device_create failed r=%d err=%s",
             static_cast<int>(r), lnv_context_last_error(st.ctx));
    } else {
        LnvGpuCaps caps{};
        lnv_gpu_device_caps(st.dev, &caps);
        LOGI("GPU_READY backend=vulkan device=\"%s\" driver=\"%s\" present_modes=0x%x",
             caps.device_name, caps.driver_version, caps.present_modes);
    }

    // If INIT_WINDOW already arrived before android_main started, create swapchain now.
    if (app->window != nullptr && st.sc == nullptr) {
        create_swapchain(&st);
    }

    while (!app->destroyRequested) {
        const int timeout_ms = (st.sc != nullptr && st.resumed) ? 0 : -1;
        int events = 0;
        android_poll_source *source = nullptr;
        int ident = ALooper_pollOnce(timeout_ms, nullptr, &events, reinterpret_cast<void **>(&source));
        while (ident >= 0) {
            if (source != nullptr) {
                source->process(app, source);
            }
            if (app->destroyRequested) break;
            ident = ALooper_pollOnce(0, nullptr, &events, reinterpret_cast<void **>(&source));
        }
        if (app->destroyRequested) break;
        process_inputs(&st);
        render_frame(&st);
    }

    g_active_app.store(nullptr, std::memory_order_release);
    destroy_swapchain(&st);
    dump_stats(st, "exit");
    if (st.dev != nullptr) {
        (void)lnv_gpu_wait_idle(st.dev);
        lnv_gpu_device_destroy(st.dev);
        st.dev = nullptr;
    }
    lnv_context_destroy(st.ctx);
    st.ctx = nullptr;

    LnvAllocStats final_as{};
    lnv_tracking_allocator_stats(&st.trk, &final_as);
    LOGI("NATIVE_EXIT clean live_bytes=%llu lnv_warn=%u lnv_err=%u render_err=%u",
         static_cast<unsigned long long>(final_as.live_bytes),
         st.lnv_warnings, st.lnv_errors, st.render_errors);
    lnv_tracking_allocator_destroy(&st.trk);
}

}  // extern "C"
