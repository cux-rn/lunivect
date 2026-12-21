/*
 * Lunivect Platform - Android AGDK GameActivity backend (T7-AND-01 Part 1, RFC-0025).
 * SPDX-License-Identifier: MIT
 *
 * Dual-thread model (RFC-0025 §3.1.1):
 *   - Java main thread delivers GameActivity callbacks into a mutex-protected bridge ring.
 *   - Dedicated native Lunivect thread owns LnvContext / LnvPlatform / LnvGpuDevice / LnvApp.
 *   - Mandatory synchronous handshakes (Java main thread waits on Lunivect thread):
 *       1. onNativeWindowDestroyed: waits indefinitely until swapchain destruction acks
 *          (or platform detaches), preventing ANativeWindow destruction under a live swapchain.
 *       2. onStop: waits up to 2,000 ms for WILL/DID_ENTER_BACKGROUND handling & GPU drain;
 *          on timeout logs LNV_LOG_WARN and returns so Android does not trigger ANR.
 *   - Deadlock prevention: Lunivect thread NEVER waits synchronously on the Java main thread.
 *   - Non-Android builds compile the bottom stub so platform_android.h links cleanly everywhere.
 */
#include "platform_internal.h"
#include "lunivect/platform_android.h"

#include <string.h>

#if defined(LNV_PLATFORM_HAS_ANDROID)

#include <android/configuration.h>
#include <android/input.h>
#include <android/keycodes.h>
#include <android/log.h>
#include <android/native_window.h>
#include <errno.h>
#include <game-activity/GameActivity.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define LNV_AND_LOG_TAG_ "LunivectPlatform"
#define LNV_AND_RING_CAP_ 2048u
#define LNV_AND_ONSTOP_TIMEOUT_MS_ 2000

typedef enum LnvAndMsgKind_ {
    LNV_AND_MSG_NONE_ = 0,
    LNV_AND_MSG_SURFACE_CREATED_,
    LNV_AND_MSG_SURFACE_RESIZED_,
    LNV_AND_MSG_SURFACE_REDRAW_,
    LNV_AND_MSG_SURFACE_DESTROYED_,
    LNV_AND_MSG_START_,
    LNV_AND_MSG_RESUME_,
    LNV_AND_MSG_PAUSE_,
    LNV_AND_MSG_STOP_,
    LNV_AND_MSG_FOCUS_,
    LNV_AND_MSG_CONFIG_,
    LNV_AND_MSG_TRIM_MEMORY_,
    LNV_AND_MSG_TERMINATING_,
    LNV_AND_MSG_POINTER_,
    LNV_AND_MSG_KEY_
} LnvAndMsgKind_;

typedef struct LnvAndMsg_ {
    LnvAndMsgKind_ kind;
    int64_t ts_ns;
    uint64_t sync_seq;
    int32_t a, b;
    float x, y, pressure;
    uint64_t pointer_id;
    LnvPointerType pointer_type;
    LnvEventType ptr_ev_type;
    uint32_t key_action;
    uint32_t key_code;
    uint32_t key_meta;
    uint32_t key_repeat;
    uint32_t key_unicode;
    bool flag;
} LnvAndMsg_;

typedef struct LnvAndroidBridge_ {
    GameActivity *activity;
    GameActivityCallbacks callbacks;
    pthread_mutex_t mu;
    pthread_cond_t ack_cond;
    bool ack_cond_monotonic;
    pthread_t thread;
    bool thread_started;

    void *saved_state;
    size_t saved_state_size;
    LnvAndroidMainFn_ main_fn;

    LnvPlatform *attached_platform;   /* guarded by mu */
    bool platform_attached;
    bool platform_detached;
    bool terminating;

    ANativeWindow *native_window;     /* guarded by mu; non-owning pointer from GameActivity */
    int32_t pixel_w;
    int32_t pixel_h;
    float density;
    bool backgrounded;
    bool focused;

    uint64_t surface_seq_issued;
    uint64_t surface_seq_acked;
    uint64_t bg_seq_issued;
    uint64_t bg_seq_acked;

    LnvAndMsg_ ring[LNV_AND_RING_CAP_];
    uint32_t head;
    uint32_t count;
} LnvAndroidBridge_;

typedef struct LnvAndroidState_ {
    LnvAndroidBridge_ *bridge;
    LnvPlatformWindow *window;
    ANativeWindow *cur_nw;
    int32_t pixel_w;
    int32_t pixel_h;
    float scale;
    bool backgrounded;
    bool has_surface_pending_ack;
    uint64_t pending_surface_seq;
    uint64_t delivered_surface_seq;
    bool has_bg_pending_ack;
    uint64_t pending_bg_seq;
    uint64_t delivered_bg_seq;
} LnvAndroidState_;

static _Thread_local GameActivity *t_lnv_android_activity_ = NULL;

static float lnv_and_read_density_(GameActivity *activity)
{
    AConfiguration *cfg;
    int32_t dpi;
    if (activity == NULL || activity->assetManager == NULL) return 1.0f;
    cfg = AConfiguration_new();
    if (cfg == NULL) return 1.0f;
    AConfiguration_fromAssetManager(cfg, activity->assetManager);
    dpi = AConfiguration_getDensity(cfg);
    AConfiguration_delete(cfg);
    if (dpi <= 0 || dpi == ACONFIGURATION_DENSITY_ANY || dpi == ACONFIGURATION_DENSITY_NONE ||
        dpi == ACONFIGURATION_DENSITY_DEFAULT) {
        return 1.0f;
    }
    return (float)dpi / 160.0f;
}

static void lnv_and_push_locked_(LnvAndroidBridge_ *br, const LnvAndMsg_ *msg)
{
    uint32_t idx;
    if (br->count == LNV_AND_RING_CAP_) {
        /* Drop oldest non-sync input event if overwhelmed; never block the Java UI thread. */
        uint32_t drop = 0u;
        bool found = false;
        while (drop < br->count) {
            uint32_t pos = (br->head + drop) % LNV_AND_RING_CAP_;
            if (br->ring[pos].kind == LNV_AND_MSG_POINTER_ &&
                br->ring[pos].ptr_ev_type == LNV_EVENT_POINTER_MOVE) {
                uint32_t k;
                for (k = drop; k + 1u < br->count; ++k) {
                    uint32_t dst = (br->head + k) % LNV_AND_RING_CAP_;
                    uint32_t src = (br->head + k + 1u) % LNV_AND_RING_CAP_;
                    br->ring[dst] = br->ring[src];
                }
                br->count--;
                found = true;
                break;
            }
            drop++;
        }
        if (!found) {
            /* Never evict a synchronous lifecycle barrier (sync_seq != 0) if any non-sync slot exists. */
            drop = 0u;
            while (drop < br->count) {
                uint32_t pos = (br->head + drop) % LNV_AND_RING_CAP_;
                if (br->ring[pos].sync_seq == 0ull) {
                    uint32_t k;
                    for (k = drop; k + 1u < br->count; ++k) {
                        uint32_t dst = (br->head + k) % LNV_AND_RING_CAP_;
                        uint32_t src = (br->head + k + 1u) % LNV_AND_RING_CAP_;
                        br->ring[dst] = br->ring[src];
                    }
                    br->count--;
                    found = true;
                    break;
                }
                drop++;
            }
        }
        if (!found) {
            br->head = (br->head + 1u) % LNV_AND_RING_CAP_;
            br->count--;
        }
    }
    idx = (br->head + br->count) % LNV_AND_RING_CAP_;
    br->ring[idx] = *msg;
    br->count++;
    if (br->attached_platform != NULL) {
        lnv_platform_signal_wake_(br->attached_platform);
    }
}

static LnvAndroidBridge_ *lnv_and_bridge_(GameActivity *activity)
{
    return (activity != NULL) ? (LnvAndroidBridge_ *)activity->instance : NULL;
}

static void lnv_and_cb_start_(GameActivity *activity)
{
    LnvAndroidBridge_ *br = lnv_and_bridge_(activity);
    LnvAndMsg_ m;
    if (br == NULL) return;
    memset(&m, 0, sizeof(m));
    m.kind = LNV_AND_MSG_START_;
    m.ts_ns = lnv_time_now_ns();
    pthread_mutex_lock(&br->mu);
    lnv_and_push_locked_(br, &m);
    pthread_mutex_unlock(&br->mu);
}

static void lnv_and_cb_resume_(GameActivity *activity)
{
    LnvAndroidBridge_ *br = lnv_and_bridge_(activity);
    LnvAndMsg_ m;
    if (br == NULL) return;
    memset(&m, 0, sizeof(m));
    m.kind = LNV_AND_MSG_RESUME_;
    m.ts_ns = lnv_time_now_ns();
    pthread_mutex_lock(&br->mu);
    br->backgrounded = false;
    lnv_and_push_locked_(br, &m);
    pthread_mutex_unlock(&br->mu);
}

static void lnv_and_cb_pause_(GameActivity *activity)
{
    /* RFC-0025 §3.2: Pause != Background; emits ONLY FOCUS_LOST and does not wait or detach surface. */
    LnvAndroidBridge_ *br = lnv_and_bridge_(activity);
    LnvAndMsg_ m;
    if (br == NULL) return;
    memset(&m, 0, sizeof(m));
    m.kind = LNV_AND_MSG_PAUSE_;
    m.ts_ns = lnv_time_now_ns();
    pthread_mutex_lock(&br->mu);
    br->focused = false;
    lnv_and_push_locked_(br, &m);
    pthread_mutex_unlock(&br->mu);
}

static void lnv_and_cb_stop_(GameActivity *activity)
{
    /* RFC-0025 §3.1.1: Java main thread waits up to 2,000 ms for background drain, then warns & returns. */
    LnvAndroidBridge_ *br = lnv_and_bridge_(activity);
    LnvAndMsg_ m;
    uint64_t seq;
    struct timespec ts;
    int rc = 0;
    if (br == NULL) return;
    memset(&m, 0, sizeof(m));
    m.kind = LNV_AND_MSG_STOP_;
    m.ts_ns = lnv_time_now_ns();

    pthread_mutex_lock(&br->mu);
    br->backgrounded = true;
    seq = ++br->bg_seq_issued;
    m.sync_seq = seq;
    lnv_and_push_locked_(br, &m);
    if (br->platform_attached && !br->platform_detached && !br->terminating) {
        clock_gettime(br->ack_cond_monotonic ? CLOCK_MONOTONIC : CLOCK_REALTIME, &ts);
        ts.tv_sec += LNV_AND_ONSTOP_TIMEOUT_MS_ / 1000;
        ts.tv_nsec += (long)(LNV_AND_ONSTOP_TIMEOUT_MS_ % 1000) * 1000000L;
        if (ts.tv_nsec >= 1000000000L) {
            ts.tv_sec += 1;
            ts.tv_nsec -= 1000000000L;
        }
        while (br->bg_seq_acked < seq && br->platform_attached && !br->platform_detached) {
            rc = pthread_cond_timedwait(&br->ack_cond, &br->mu, &ts);
            if (rc == ETIMEDOUT) break;
        }
        if (rc == ETIMEDOUT && br->bg_seq_acked < seq) {
            __android_log_print(ANDROID_LOG_WARN, LNV_AND_LOG_TAG_,
                                "onStop wait timed out after %d ms (seq=%llu, acked=%llu); releasing Java thread to avoid ANR",
                                LNV_AND_ONSTOP_TIMEOUT_MS_, (unsigned long long)seq,
                                (unsigned long long)br->bg_seq_acked);
        }
    }
    pthread_mutex_unlock(&br->mu);
}

static void lnv_and_cb_focus_(GameActivity *activity, bool has_focus)
{
    LnvAndroidBridge_ *br = lnv_and_bridge_(activity);
    LnvAndMsg_ m;
    if (br == NULL) return;
    memset(&m, 0, sizeof(m));
    m.kind = LNV_AND_MSG_FOCUS_;
    m.ts_ns = lnv_time_now_ns();
    m.flag = has_focus;
    pthread_mutex_lock(&br->mu);
    br->focused = has_focus;
    lnv_and_push_locked_(br, &m);
    pthread_mutex_unlock(&br->mu);
}

static void lnv_and_cb_window_created_(GameActivity *activity, ANativeWindow *nw)
{
    LnvAndroidBridge_ *br = lnv_and_bridge_(activity);
    LnvAndMsg_ m;
    int32_t w = (nw != NULL) ? ANativeWindow_getWidth(nw) : 0;
    int32_t h = (nw != NULL) ? ANativeWindow_getHeight(nw) : 0;
    float density = lnv_and_read_density_(activity);
    if (br == NULL || nw == NULL) return;
    memset(&m, 0, sizeof(m));
    m.kind = LNV_AND_MSG_SURFACE_CREATED_;
    m.ts_ns = lnv_time_now_ns();
    m.a = w;
    m.b = h;
    m.x = density;
    pthread_mutex_lock(&br->mu);
    br->native_window = nw;
    br->pixel_w = w;
    br->pixel_h = h;
    br->density = density;
    lnv_and_push_locked_(br, &m);
    pthread_mutex_unlock(&br->mu);
}

static void lnv_and_cb_window_resized_(GameActivity *activity, ANativeWindow *nw,
                                       int32_t new_w, int32_t new_h)
{
    LnvAndroidBridge_ *br = lnv_and_bridge_(activity);
    LnvAndMsg_ m;
    float density = lnv_and_read_density_(activity);
    LNV_UNUSED(nw);
    if (br == NULL) return;
    memset(&m, 0, sizeof(m));
    m.kind = LNV_AND_MSG_SURFACE_RESIZED_;
    m.ts_ns = lnv_time_now_ns();
    m.a = new_w;
    m.b = new_h;
    m.x = density;
    pthread_mutex_lock(&br->mu);
    br->pixel_w = new_w;
    br->pixel_h = new_h;
    br->density = density;
    lnv_and_push_locked_(br, &m);
    pthread_mutex_unlock(&br->mu);
}

static void lnv_and_cb_window_redraw_(GameActivity *activity, ANativeWindow *nw)
{
    LnvAndroidBridge_ *br = lnv_and_bridge_(activity);
    LnvAndMsg_ m;
    LNV_UNUSED(nw);
    if (br == NULL) return;
    memset(&m, 0, sizeof(m));
    m.kind = LNV_AND_MSG_SURFACE_REDRAW_;
    m.ts_ns = lnv_time_now_ns();
    pthread_mutex_lock(&br->mu);
    lnv_and_push_locked_(br, &m);
    pthread_mutex_unlock(&br->mu);
}

static void lnv_and_cb_window_destroyed_(GameActivity *activity, ANativeWindow *nw)
{
    /* RFC-0025 §3.1.1: wait unconditionally until swapchain destruction completes (or platform detaches). */
    LnvAndroidBridge_ *br = lnv_and_bridge_(activity);
    LnvAndMsg_ m;
    uint64_t seq;
    LNV_UNUSED(nw);
    if (br == NULL) return;
    memset(&m, 0, sizeof(m));
    m.kind = LNV_AND_MSG_SURFACE_DESTROYED_;
    m.ts_ns = lnv_time_now_ns();

    pthread_mutex_lock(&br->mu);
    br->native_window = NULL;
    seq = ++br->surface_seq_issued;
    m.sync_seq = seq;
    lnv_and_push_locked_(br, &m);
    if (br->platform_attached && !br->platform_detached) {
        while (br->surface_seq_acked < seq && br->platform_attached && !br->platform_detached) {
            pthread_cond_wait(&br->ack_cond, &br->mu);
        }
    }
    pthread_mutex_unlock(&br->mu);
}

static void lnv_and_cb_config_changed_(GameActivity *activity)
{
    LnvAndroidBridge_ *br = lnv_and_bridge_(activity);
    LnvAndMsg_ m;
    float density = lnv_and_read_density_(activity);
    if (br == NULL) return;
    memset(&m, 0, sizeof(m));
    m.kind = LNV_AND_MSG_CONFIG_;
    m.ts_ns = lnv_time_now_ns();
    m.x = density;
    pthread_mutex_lock(&br->mu);
    br->density = density;
    lnv_and_push_locked_(br, &m);
    pthread_mutex_unlock(&br->mu);
}

static void lnv_and_cb_trim_memory_(GameActivity *activity, int level)
{
    LnvAndroidBridge_ *br = lnv_and_bridge_(activity);
    LnvAndMsg_ m;
    if (br == NULL) return;
    memset(&m, 0, sizeof(m));
    m.kind = LNV_AND_MSG_TRIM_MEMORY_;
    m.ts_ns = lnv_time_now_ns();
    m.a = (int32_t)level;
    pthread_mutex_lock(&br->mu);
    lnv_and_push_locked_(br, &m);
    pthread_mutex_unlock(&br->mu);
}

static LnvPointerType lnv_and_ptr_type_(int32_t source, int32_t tool_type)
{
    if (tool_type == AMOTION_EVENT_TOOL_TYPE_STYLUS || tool_type == AMOTION_EVENT_TOOL_TYPE_ERASER) {
        return LNV_POINTER_PEN;
    }
    if ((source & AINPUT_SOURCE_MOUSE) == AINPUT_SOURCE_MOUSE || tool_type == AMOTION_EVENT_TOOL_TYPE_MOUSE) {
        return LNV_POINTER_MOUSE;
    }
    return LNV_POINTER_TOUCH;
}

static bool lnv_and_cb_touch_(GameActivity *activity, const GameActivityMotionEvent *ev)
{
    LnvAndroidBridge_ *br = lnv_and_bridge_(activity);
    int32_t action, ptr_idx;
    uint32_t i;
    if (br == NULL || ev == NULL || ev->pointerCount == 0u) return false;
    action = ev->action & AMOTION_EVENT_ACTION_MASK;
    ptr_idx = (ev->action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;

    pthread_mutex_lock(&br->mu);
    if (action == AMOTION_EVENT_ACTION_DOWN || action == AMOTION_EVENT_ACTION_POINTER_DOWN ||
        action == AMOTION_EVENT_ACTION_UP || action == AMOTION_EVENT_ACTION_POINTER_UP) {
        if (ptr_idx >= 0 && (uint32_t)ptr_idx < ev->pointerCount) {
            const GameActivityPointerAxes *pa = &ev->pointers[ptr_idx];
            LnvAndMsg_ m;
            float pr = pa->axisValues[AMOTION_EVENT_AXIS_PRESSURE];
            if (!isfinite(pr)) pr = 1.0f;
            if (pr < 0.0f) pr = 0.0f;
            if (pr > 1.0f) pr = 1.0f;
            memset(&m, 0, sizeof(m));
            m.kind = LNV_AND_MSG_POINTER_;
            m.ts_ns = ev->eventTime > 0 ? ev->eventTime : lnv_time_now_ns();
            m.ptr_ev_type = (action == AMOTION_EVENT_ACTION_DOWN || action == AMOTION_EVENT_ACTION_POINTER_DOWN)
                ? LNV_EVENT_POINTER_DOWN
                : LNV_EVENT_POINTER_UP;
            m.pointer_type = lnv_and_ptr_type_(ev->source, pa->toolType);
            m.pointer_id = (m.pointer_type == LNV_POINTER_MOUSE) ? 0ull : (uint64_t)(uint32_t)pa->id + 1ull;
            m.x = pa->axisValues[AMOTION_EVENT_AXIS_X];
            m.y = pa->axisValues[AMOTION_EVENT_AXIS_Y];
            m.pressure = pr;
            m.a = ev->metaState;
            lnv_and_push_locked_(br, &m);
        }
    } else if (action == AMOTION_EVENT_ACTION_MOVE || action == AMOTION_EVENT_ACTION_CANCEL) {
        LnvEventType t = (action == AMOTION_EVENT_ACTION_MOVE) ? LNV_EVENT_POINTER_MOVE : LNV_EVENT_POINTER_CANCEL;
        for (i = 0u; i < ev->pointerCount; ++i) {
            const GameActivityPointerAxes *pa = &ev->pointers[i];
            LnvAndMsg_ m;
            float pr = pa->axisValues[AMOTION_EVENT_AXIS_PRESSURE];
            if (!isfinite(pr)) pr = 1.0f;
            if (pr < 0.0f) pr = 0.0f;
            if (pr > 1.0f) pr = 1.0f;
            memset(&m, 0, sizeof(m));
            m.kind = LNV_AND_MSG_POINTER_;
            m.ts_ns = ev->eventTime > 0 ? ev->eventTime : lnv_time_now_ns();
            m.ptr_ev_type = t;
            m.pointer_type = lnv_and_ptr_type_(ev->source, pa->toolType);
            m.pointer_id = (m.pointer_type == LNV_POINTER_MOUSE) ? 0ull : (uint64_t)(uint32_t)pa->id + 1ull;
            m.x = pa->axisValues[AMOTION_EVENT_AXIS_X];
            m.y = pa->axisValues[AMOTION_EVENT_AXIS_Y];
            m.pressure = pr;
            m.a = ev->metaState;
            lnv_and_push_locked_(br, &m);
        }
    }
    pthread_mutex_unlock(&br->mu);
    return true;
}

static bool lnv_and_should_consume_key_(int32_t key_code)
{
    switch (key_code) {
    case AKEYCODE_VOLUME_UP:
    case AKEYCODE_VOLUME_DOWN:
    case AKEYCODE_VOLUME_MUTE:
    case AKEYCODE_POWER:
    case AKEYCODE_BACK: /* Handled by system until Part 2 predictive-back interception. */
        return false;
    default:
        return true;
    }
}

static bool lnv_and_cb_key_(GameActivity *activity, const GameActivityKeyEvent *ev, bool is_down)
{
    LnvAndroidBridge_ *br = lnv_and_bridge_(activity);
    LnvAndMsg_ m;
    if (br == NULL || ev == NULL || !lnv_and_should_consume_key_(ev->keyCode)) return false;
    memset(&m, 0, sizeof(m));
    m.kind = LNV_AND_MSG_KEY_;
    m.ts_ns = ev->eventTime > 0 ? ev->eventTime : lnv_time_now_ns();
    m.key_action = is_down ? 1u : 0u;
    m.key_code = (uint32_t)ev->keyCode;
    m.key_meta = (uint32_t)ev->metaState;
    m.key_repeat = (uint32_t)(ev->repeatCount > 0 ? ev->repeatCount : 0);
    m.key_unicode = (uint32_t)(ev->unicodeChar > 0 ? ev->unicodeChar : 0);
    pthread_mutex_lock(&br->mu);
    lnv_and_push_locked_(br, &m);
    pthread_mutex_unlock(&br->mu);
    return true;
}

static bool lnv_and_cb_key_down_(GameActivity *activity, const GameActivityKeyEvent *ev)
{
    return lnv_and_cb_key_(activity, ev, true);
}

static bool lnv_and_cb_key_up_(GameActivity *activity, const GameActivityKeyEvent *ev)
{
    return lnv_and_cb_key_(activity, ev, false);
}

static void lnv_and_cb_destroy_(GameActivity *activity)
{
    LnvAndroidBridge_ *br = lnv_and_bridge_(activity);
    LnvAndMsg_ m;
    bool join = false;
    if (br == NULL) return;
    memset(&m, 0, sizeof(m));
    m.kind = LNV_AND_MSG_TERMINATING_;
    m.ts_ns = lnv_time_now_ns();
    pthread_mutex_lock(&br->mu);
    br->terminating = true;
    lnv_and_push_locked_(br, &m);
    pthread_cond_broadcast(&br->ack_cond);
    join = br->thread_started;
    pthread_mutex_unlock(&br->mu);

    if (join) (void)pthread_join(br->thread, NULL);
    activity->instance = NULL;
    free(br->saved_state);
    pthread_cond_destroy(&br->ack_cond);
    pthread_mutex_destroy(&br->mu);
    free(br);
}

static void *lnv_and_thread_main_(void *arg)
{
    LnvAndroidBridge_ *br = (LnvAndroidBridge_ *)arg;
    t_lnv_android_activity_ = br->activity;
    if (br->main_fn != NULL) {
        br->main_fn(br->activity, br->saved_state, br->saved_state_size);
    }
    t_lnv_android_activity_ = NULL;
    pthread_mutex_lock(&br->mu);
    br->platform_detached = true;
    br->platform_attached = false;
    br->attached_platform = NULL;
    pthread_cond_broadcast(&br->ack_cond);
    pthread_mutex_unlock(&br->mu);
    return NULL;
}

void lnv_android_entry_on_create_(void *game_activity, void *saved_state, size_t saved_state_size,
                                  LnvAndroidMainFn_ main_fn)
{
    GameActivity *activity = (GameActivity *)game_activity;
    LnvAndroidBridge_ *br;
    pthread_condattr_t cattr;
    if (activity == NULL || main_fn == NULL) return;

    br = (LnvAndroidBridge_ *)calloc(1u, sizeof(LnvAndroidBridge_));
    if (br == NULL) return;
    br->activity = activity;
    br->main_fn = main_fn;
    br->density = lnv_and_read_density_(activity);
    pthread_mutex_init(&br->mu, NULL);
    pthread_condattr_init(&cattr);
    if (pthread_condattr_setclock(&cattr, CLOCK_MONOTONIC) == 0) {
        br->ack_cond_monotonic = true;
    }
    pthread_cond_init(&br->ack_cond, &cattr);
    pthread_condattr_destroy(&cattr);

    if (saved_state != NULL && saved_state_size > 0u) {
        br->saved_state = malloc(saved_state_size);
        if (br->saved_state != NULL) {
            memcpy(br->saved_state, saved_state, saved_state_size);
            br->saved_state_size = saved_state_size;
        }
    }

    GameActivityPointerAxes_enableAxis(AMOTION_EVENT_AXIS_PRESSURE);

    br->callbacks.onStart = lnv_and_cb_start_;
    br->callbacks.onResume = lnv_and_cb_resume_;
    br->callbacks.onPause = lnv_and_cb_pause_;
    br->callbacks.onStop = lnv_and_cb_stop_;
    br->callbacks.onDestroy = lnv_and_cb_destroy_;
    br->callbacks.onWindowFocusChanged = lnv_and_cb_focus_;
    br->callbacks.onNativeWindowCreated = lnv_and_cb_window_created_;
    br->callbacks.onNativeWindowResized = lnv_and_cb_window_resized_;
    br->callbacks.onNativeWindowRedrawNeeded = lnv_and_cb_window_redraw_;
    br->callbacks.onNativeWindowDestroyed = lnv_and_cb_window_destroyed_;
    br->callbacks.onConfigurationChanged = lnv_and_cb_config_changed_;
    br->callbacks.onTrimMemory = lnv_and_cb_trim_memory_;
    br->callbacks.onTouchEvent = lnv_and_cb_touch_;
    br->callbacks.onKeyDown = lnv_and_cb_key_down_;
    br->callbacks.onKeyUp = lnv_and_cb_key_up_;

    activity->instance = br;
    if (activity->callbacks != NULL) {
        *activity->callbacks = br->callbacks;
    }
    if (pthread_create(&br->thread, NULL, lnv_and_thread_main_, br) == 0) {
        br->thread_started = true;
    } else {
        __android_log_print(ANDROID_LOG_ERROR, LNV_AND_LOG_TAG_, "Failed to spawn Lunivect Android thread");
    }
}

static LnvKeyMods lnv_and_meta_to_mods_(uint32_t meta)
{
    LnvKeyMods mods = 0u;
    if ((meta & AMETA_SHIFT_ON) != 0u) mods |= LNV_MOD_SHIFT;
    if ((meta & AMETA_CTRL_ON) != 0u) mods |= LNV_MOD_CTRL;
    if ((meta & AMETA_ALT_ON) != 0u) mods |= LNV_MOD_ALT;
    if ((meta & AMETA_META_ON) != 0u) mods |= LNV_MOD_SUPER;
    if ((meta & AMETA_CAPS_LOCK_ON) != 0u) mods |= LNV_MOD_CAPS;
    if ((meta & AMETA_NUM_LOCK_ON) != 0u) mods |= LNV_MOD_NUM;
    return mods;
}

static void lnv_and_map_key_(uint32_t keycode, LnvKey *out_key, uint32_t *out_sc)
{
    if (keycode >= (uint32_t)AKEYCODE_A && keycode <= (uint32_t)AKEYCODE_Z) {
        uint32_t off = keycode - (uint32_t)AKEYCODE_A;
        *out_key = (LnvKey)('a' + off);
        *out_sc = LNV_SCANCODE_A + off;
        return;
    }
    if (keycode >= (uint32_t)AKEYCODE_1 && keycode <= (uint32_t)AKEYCODE_9) {
        uint32_t off = keycode - (uint32_t)AKEYCODE_1;
        *out_key = (LnvKey)('1' + off);
        *out_sc = 30u + off;
        return;
    }
    if (keycode == (uint32_t)AKEYCODE_0) {
        *out_key = (LnvKey)'0';
        *out_sc = 39u;
        return;
    }
    if (keycode >= (uint32_t)AKEYCODE_F1 && keycode <= (uint32_t)AKEYCODE_F12) {
        uint32_t sc = LNV_SCANCODE_F1 + (keycode - (uint32_t)AKEYCODE_F1);
        *out_key = LNV_KEY_FROM_SCANCODE(sc);
        *out_sc = sc;
        return;
    }
    switch ((int32_t)keycode) {
    case AKEYCODE_ENTER:       *out_key = LNV_KEY_RETURN;    *out_sc = LNV_SCANCODE_RETURN; return;
    case AKEYCODE_DEL:         *out_key = LNV_KEY_BACKSPACE; *out_sc = LNV_SCANCODE_BACKSPACE; return;
    case AKEYCODE_FORWARD_DEL: *out_key = LNV_KEY_DELETE;    *out_sc = LNV_SCANCODE_DELETE; return;
    case AKEYCODE_TAB:         *out_key = LNV_KEY_TAB;       *out_sc = LNV_SCANCODE_TAB; return;
    case AKEYCODE_SPACE:       *out_key = LNV_KEY_SPACE;     *out_sc = LNV_SCANCODE_SPACE; return;
    case AKEYCODE_ESCAPE:      *out_key = LNV_KEY_ESCAPE;    *out_sc = LNV_SCANCODE_ESCAPE; return;
    case AKEYCODE_DPAD_UP:     *out_key = LNV_KEY_UP;        *out_sc = LNV_SCANCODE_UP; return;
    case AKEYCODE_DPAD_DOWN:   *out_key = LNV_KEY_DOWN;      *out_sc = LNV_SCANCODE_DOWN; return;
    case AKEYCODE_DPAD_LEFT:   *out_key = LNV_KEY_LEFT;      *out_sc = LNV_SCANCODE_LEFT; return;
    case AKEYCODE_DPAD_RIGHT:  *out_key = LNV_KEY_RIGHT;     *out_sc = LNV_SCANCODE_RIGHT; return;
    case AKEYCODE_MOVE_HOME:   *out_key = LNV_KEY_HOME;      *out_sc = LNV_SCANCODE_HOME; return;
    case AKEYCODE_MOVE_END:    *out_key = LNV_KEY_END;       *out_sc = LNV_SCANCODE_END; return;
    case AKEYCODE_PAGE_UP:     *out_key = LNV_KEY_PAGEUP;    *out_sc = LNV_SCANCODE_PAGEUP; return;
    case AKEYCODE_PAGE_DOWN:   *out_key = LNV_KEY_PAGEDOWN;  *out_sc = LNV_SCANCODE_PAGEDOWN; return;
    case AKEYCODE_INSERT:      *out_key = LNV_KEY_INSERT;    *out_sc = LNV_SCANCODE_INSERT; return;
    case AKEYCODE_SHIFT_LEFT:  *out_key = LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_LSHIFT); *out_sc = LNV_SCANCODE_LSHIFT; return;
    case AKEYCODE_SHIFT_RIGHT: *out_key = LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_RSHIFT); *out_sc = LNV_SCANCODE_RSHIFT; return;
    case AKEYCODE_CTRL_LEFT:   *out_key = LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_LCTRL);  *out_sc = LNV_SCANCODE_LCTRL; return;
    case AKEYCODE_CTRL_RIGHT:  *out_key = LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_RCTRL);  *out_sc = LNV_SCANCODE_RCTRL; return;
    case AKEYCODE_ALT_LEFT:    *out_key = LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_LALT);   *out_sc = LNV_SCANCODE_LALT; return;
    case AKEYCODE_ALT_RIGHT:   *out_key = LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_RALT);   *out_sc = LNV_SCANCODE_RALT; return;
    case AKEYCODE_META_LEFT:   *out_key = LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_LSUPER); *out_sc = LNV_SCANCODE_LSUPER; return;
    case AKEYCODE_META_RIGHT:  *out_key = LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_RSUPER); *out_sc = LNV_SCANCODE_RSUPER; return;
    default:                   *out_key = LNV_KEY_UNKNOWN;   *out_sc = 0u; return;
    }
}

static void lnv_and_ack_locked_(LnvAndroidState_ *st, uint64_t surf_seq, uint64_t bg_seq)
{
    LnvAndroidBridge_ *br = st->bridge;
    bool sig = false;
    if (br == NULL) return;
    if (surf_seq > br->surface_seq_acked) {
        br->surface_seq_acked = surf_seq;
        sig = true;
    }
    if (bg_seq > br->bg_seq_acked) {
        br->bg_seq_acked = bg_seq;
        sig = true;
    }
    if (sig) pthread_cond_broadcast(&br->ack_cond);
}

void lnv_platform_android_ack_sync_(LnvPlatform *p, uint32_t event_type)
{
    LnvAndroidState_ *st;
    if (p == NULL || p->kind != LNV_PLATFORM_BACKEND_ANDROID || p->be_state == NULL) return;
    st = (LnvAndroidState_ *)p->be_state;
    if (st->bridge == NULL) return;
    pthread_mutex_lock(&st->bridge->mu);
    if (event_type == LNV_EVENT_SURFACE_DESTROYED && st->pending_surface_seq > st->delivered_surface_seq) {
        st->delivered_surface_seq = st->pending_surface_seq;
        lnv_and_ack_locked_(st, st->pending_surface_seq, 0ull);
    } else if (event_type == LNV_EVENT_DID_ENTER_BACKGROUND && st->pending_bg_seq > st->delivered_bg_seq) {
        st->delivered_bg_seq = st->pending_bg_seq;
        lnv_and_ack_locked_(st, 0ull, st->pending_bg_seq);
    }
    pthread_mutex_unlock(&st->bridge->mu);
}

static void lnv_and_apply_window_metrics_(LnvAndroidState_ *st, int32_t pw, int32_t ph, float scale)
{
    if (scale > 0.0f && isfinite(scale)) st->scale = scale;
    if (pw > 0 && ph > 0) {
        st->pixel_w = pw;
        st->pixel_h = ph;
    }
    if (st->window != NULL) {
        st->window->scale = st->scale;
        st->window->pixel_width = st->pixel_w;
        st->window->pixel_height = st->pixel_h;
        st->window->width = (st->scale > 0.0f) ? (int32_t)((float)st->pixel_w / st->scale + 0.5f) : st->pixel_w;
        st->window->height = (st->scale > 0.0f) ? (int32_t)((float)st->pixel_h / st->scale + 0.5f) : st->pixel_h;
    }
}

static void lnv_and_drain_bridge_(LnvPlatform *p, LnvAndroidState_ *st)
{
    LnvAndroidBridge_ *br = st->bridge;
    for (;;) {
        LnvAndMsg_ m;
        ANativeWindow *nw_now = NULL;
        LnvEvent ev;
        uint32_t wid = (st->window != NULL) ? st->window->id : 0u;
        pthread_mutex_lock(&br->mu);
        if (br->count == 0u) {
            pthread_mutex_unlock(&br->mu);
            break;
        }
        m = br->ring[br->head];
        br->head = (br->head + 1u) % LNV_AND_RING_CAP_;
        br->count--;
        nw_now = br->native_window;
        pthread_mutex_unlock(&br->mu);

        memset(&ev, 0, sizeof(ev));
        ev.window_id = wid;
        ev.timestamp_ns = m.ts_ns;

        switch (m.kind) {
        case LNV_AND_MSG_SURFACE_CREATED_:
            st->cur_nw = nw_now;
            lnv_and_apply_window_metrics_(st, m.a, m.b, m.x);
            if (st->window != NULL) {
                if (nw_now != NULL) {
                    st->window->surface.kind = LNV_NATIVE_SURFACE_ANDROID;
                    st->window->surface.window = nw_now;
                }
                ev.type = LNV_EVENT_SURFACE_CREATED;
                (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
                ev.type = LNV_EVENT_WINDOW_RESIZED;
                ev.u.window.width = st->window->width;
                ev.u.window.height = st->window->height;
                ev.u.window.pixel_width = st->window->pixel_width;
                ev.u.window.pixel_height = st->window->pixel_height;
                ev.u.window.scale = st->window->scale;
                (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
            }
            break;
        case LNV_AND_MSG_SURFACE_RESIZED_:
            lnv_and_apply_window_metrics_(st, m.a, m.b, m.x);
            if (st->window != NULL) {
                ev.type = LNV_EVENT_WINDOW_RESIZED;
                ev.u.window.width = st->window->width;
                ev.u.window.height = st->window->height;
                ev.u.window.pixel_width = st->window->pixel_width;
                ev.u.window.pixel_height = st->window->pixel_height;
                ev.u.window.scale = st->window->scale;
                (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
            }
            break;
        case LNV_AND_MSG_SURFACE_REDRAW_:
            if (st->window != NULL) {
                ev.type = LNV_EVENT_WINDOW_EXPOSED;
                (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
            }
            break;
        case LNV_AND_MSG_SURFACE_DESTROYED_:
            st->cur_nw = NULL;
            if (st->window != NULL) {
                memset(&st->window->surface, 0, sizeof(st->window->surface));
                st->pending_surface_seq = m.sync_seq;
                st->has_surface_pending_ack = true;
                ev.type = LNV_EVENT_SURFACE_DESTROYED;
                (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
            } else {
                pthread_mutex_lock(&br->mu);
                lnv_and_ack_locked_(st, m.sync_seq, 0ull);
                pthread_mutex_unlock(&br->mu);
            }
            break;
        case LNV_AND_MSG_START_:
            if (st->backgrounded) {
                ev.window_id = 0u;
                ev.type = LNV_EVENT_WILL_ENTER_FOREGROUND;
                (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
            }
            break;
        case LNV_AND_MSG_RESUME_:
            if (st->backgrounded) {
                st->backgrounded = false;
                ev.window_id = 0u;
                ev.type = LNV_EVENT_DID_ENTER_FOREGROUND;
                (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
            }
            if (st->window != NULL) {
                ev.window_id = st->window->id;
                ev.type = LNV_EVENT_WINDOW_FOCUS_GAINED;
                (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
            }
            break;
        case LNV_AND_MSG_PAUSE_:
            /* RFC-0025 §3.2: Pause emits ONLY FOCUS_LOST. */
            if (st->window != NULL) {
                ev.window_id = st->window->id;
                ev.type = LNV_EVENT_WINDOW_FOCUS_LOST;
                (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
            }
            break;
        case LNV_AND_MSG_STOP_:
            st->backgrounded = true;
            st->pending_bg_seq = m.sync_seq;
            st->has_bg_pending_ack = true;
            ev.window_id = 0u;
            ev.type = LNV_EVENT_WILL_ENTER_BACKGROUND;
            (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
            ev.type = LNV_EVENT_DID_ENTER_BACKGROUND;
            (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
            break;
        case LNV_AND_MSG_FOCUS_:
            if (st->window != NULL) {
                ev.type = m.flag ? LNV_EVENT_WINDOW_FOCUS_GAINED : LNV_EVENT_WINDOW_FOCUS_LOST;
                (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
            }
            break;
        case LNV_AND_MSG_CONFIG_:
            if (m.x > 0.0f && isfinite(m.x) && fabsf(m.x - st->scale) > 0.001f) {
                lnv_and_apply_window_metrics_(st, st->pixel_w, st->pixel_h, m.x);
                if (st->window != NULL) {
                    ev.type = LNV_EVENT_WINDOW_SCALE_CHANGED;
                    ev.u.window.scale = st->scale;
                    ev.u.window.width = st->window->width;
                    ev.u.window.height = st->window->height;
                    ev.u.window.pixel_width = st->window->pixel_width;
                    ev.u.window.pixel_height = st->window->pixel_height;
                    (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
                }
            }
            break;
        case LNV_AND_MSG_TRIM_MEMORY_: {
            LnvMemoryPressureLevel lvl = LNV_MEM_PRESSURE_MODERATE;
            if (m.a >= 15 && m.a < 20) lvl = LNV_MEM_PRESSURE_CRITICAL;      /* RUNNING_CRITICAL */
            else if (m.a >= 80) lvl = LNV_MEM_PRESSURE_CRITICAL;             /* COMPLETE */
            else if (m.a >= 10 && m.a < 15) lvl = LNV_MEM_PRESSURE_HIGH;     /* RUNNING_LOW */
            else if (m.a >= 60) lvl = LNV_MEM_PRESSURE_HIGH;                 /* MODERATE */
            ev.window_id = 0u;
            ev.type = LNV_EVENT_LOW_MEMORY;
            ev.u.low_memory.level = lvl;
            (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
            break;
        }
        case LNV_AND_MSG_TERMINATING_:
            ev.window_id = 0u;
            ev.type = LNV_EVENT_TERMINATING;
            (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
            break;
        case LNV_AND_MSG_POINTER_:
            if (st->window != NULL) {
                float sc = st->scale > 0.0f ? st->scale : 1.0f;
                ev.type = m.ptr_ev_type;
                ev.u.pointer.pointer_type = m.pointer_type;
                ev.u.pointer.pointer_id = m.pointer_id;
                ev.u.pointer.x = m.x / sc;
                ev.u.pointer.y = m.y / sc;
                ev.u.pointer.pressure = m.pressure;
                ev.u.pointer.mods = lnv_and_meta_to_mods_((uint32_t)m.a);
                if (m.ptr_ev_type == LNV_EVENT_POINTER_DOWN) {
                    ev.u.pointer.button = LNV_BUTTON_LEFT;
                    ev.u.pointer.buttons = LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
                    ev.u.pointer.clicks = 1u;
                } else if (m.ptr_ev_type == LNV_EVENT_POINTER_UP) {
                    ev.u.pointer.button = LNV_BUTTON_LEFT;
                    ev.u.pointer.buttons = 0u;
                    ev.u.pointer.clicks = 1u;
                } else if (m.ptr_ev_type == LNV_EVENT_POINTER_MOVE) {
                    ev.u.pointer.buttons = LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
                }
                (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
            }
            break;
        case LNV_AND_MSG_KEY_:
            if (st->window != NULL) {
                LnvKey key = LNV_KEY_UNKNOWN;
                uint32_t sc = 0u;
                lnv_and_map_key_(m.key_code, &key, &sc);
                ev.type = m.key_action != 0u ? LNV_EVENT_KEY_DOWN : LNV_EVENT_KEY_UP;
                ev.u.key.key = key;
                ev.u.key.scancode = sc;
                ev.u.key.mods = lnv_and_meta_to_mods_(m.key_meta);
                ev.u.key.repeat = m.key_repeat > 0u;
                (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
            }
            break;
        default:
            break;
        }
    }
}

static void lnv_and_destroy(LnvPlatform *p)
{
    LnvAndroidState_ *st = (LnvAndroidState_ *)p->be_state;
    if (st == NULL) return;
    if (st->bridge != NULL) {
        pthread_mutex_lock(&st->bridge->mu);
        st->bridge->attached_platform = NULL;
        st->bridge->platform_attached = false;
        st->bridge->platform_detached = true;
        pthread_cond_broadcast(&st->bridge->ack_cond);
        pthread_mutex_unlock(&st->bridge->mu);
    }
    lnv_free(p->allocator, st, sizeof(LnvAndroidState_), LNV_ALIGNOF(LnvAndroidState_));
    p->be_state = NULL;
}

static void lnv_and_caps(const LnvPlatform *p, LnvPlatformCaps *out)
{
    LNV_UNUSED(p);
    out->event_time = LNV_EVENT_TIME_OS;
    out->windows = true;
    out->clipboard = false;
    out->file_dialogs = false;
    out->cursors = false;
    out->text_input = false;
    out->fullscreen = false;
}

static void lnv_and_pump(LnvPlatform *p, int64_t timeout_ns)
{
    LnvAndroidState_ *st = (LnvAndroidState_ *)p->be_state;
    if (st == NULL || st->bridge == NULL) return;
    lnv_and_drain_bridge_(p, st);
    if (!lnv_platform_queue_empty_(p)) return;

    /* For standalone LnvPlatform callers (no LnvApp), ack once the drained queue is completely empty. */
    if (st->has_surface_pending_ack || st->has_bg_pending_ack) {
        pthread_mutex_lock(&st->bridge->mu);
        if (st->has_surface_pending_ack) {
            lnv_and_ack_locked_(st, st->pending_surface_seq, 0ull);
            st->has_surface_pending_ack = false;
        }
        if (st->has_bg_pending_ack) {
            lnv_and_ack_locked_(st, 0ull, st->pending_bg_seq);
            st->has_bg_pending_ack = false;
        }
        pthread_mutex_unlock(&st->bridge->mu);
    }
    if (timeout_ns != 0) {
        lnv_platform_wait_wake_(p, timeout_ns);
        lnv_and_drain_bridge_(p, st);
    }
}

static void lnv_and_wake(LnvPlatform *p)
{
    lnv_platform_signal_wake_(p);
}

static LnvResult lnv_and_window_create(LnvPlatform *p, LnvPlatformWindow *w, const LnvPlatformWindowDesc *desc)
{
    LnvAndroidState_ *st = (LnvAndroidState_ *)p->be_state;
    LNV_UNUSED(desc);
    if (st == NULL || st->bridge == NULL) return LNV_ERR_PRECONDITION;
    /* RFC-0025 §4.1: single native window on mobile; ignore desktop-only fields on first window. */
    if (st->window != NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_create: Android supports only one native window");
    }
    st->window = w;
    pthread_mutex_lock(&st->bridge->mu);
    st->cur_nw = st->bridge->native_window;
    st->pixel_w = st->bridge->pixel_w;
    st->pixel_h = st->bridge->pixel_h;
    st->scale = st->bridge->density > 0.0f ? st->bridge->density : 1.0f;
    pthread_mutex_unlock(&st->bridge->mu);

    lnv_and_apply_window_metrics_(st, st->pixel_w, st->pixel_h, st->scale);
    if (st->cur_nw != NULL) {
        w->surface.kind = LNV_NATIVE_SURFACE_ANDROID;
        w->surface.window = st->cur_nw;
    } else {
        memset(&w->surface, 0, sizeof(w->surface));
    }
    return LNV_OK;
}

static void lnv_and_window_destroy(LnvPlatform *p, LnvPlatformWindow *w)
{
    LnvAndroidState_ *st = (LnvAndroidState_ *)p->be_state;
    if (st != NULL && st->window == w) {
        st->window = NULL;
        if (st->bridge != NULL) {
            pthread_mutex_lock(&st->bridge->mu);
            if (st->has_surface_pending_ack) {
                lnv_and_ack_locked_(st, st->pending_surface_seq, 0ull);
                st->has_surface_pending_ack = false;
            }
            pthread_mutex_unlock(&st->bridge->mu);
        }
    }
}

static LnvResult lnv_and_noop_ok_str(LnvPlatform *p, LnvPlatformWindow *w, const char *s)
{
    LNV_UNUSED(p); LNV_UNUSED(w); LNV_UNUSED(s);
    return LNV_OK;
}

static LnvResult lnv_and_window_show(LnvPlatform *p, LnvPlatformWindow *w, bool show)
{
    LNV_UNUSED(p); LNV_UNUSED(w);
    return show ? LNV_OK : LNV_ERR_UNSUPPORTED; /* RFC-0025 §9: show=no-op OK, hide=UNSUPPORTED */
}

static LnvResult lnv_and_window_restore(LnvPlatform *p, LnvPlatformWindow *w)
{
    LNV_UNUSED(p); LNV_UNUSED(w);
    return LNV_OK;
}

static bool lnv_and_window_is_maximized(const LnvPlatform *p, const LnvPlatformWindow *w)
{
    LNV_UNUSED(p); LNV_UNUSED(w);
    return false;
}

static uint32_t lnv_and_display_count(LnvPlatform *p)
{
    LNV_UNUSED(p);
    return 1u;
}

static LnvResult lnv_and_display_info(LnvPlatform *p, uint32_t index, LnvDisplayInfo *out)
{
    LnvAndroidState_ *st = (LnvAndroidState_ *)p->be_state;
    float sc;
    float w_dip, h_dip;
    if (index != 0u || st == NULL) return LNV_ERR_INVALID_ARGUMENT;
    sc = st->scale > 0.0f ? st->scale : 1.0f;
    w_dip = (float)st->pixel_w / sc;
    h_dip = (float)st->pixel_h / sc;
    out->id = 1u;
    (void)snprintf(out->name, sizeof(out->name), "Android Primary");
    out->bounds = lnv_rect(0.0f, 0.0f, w_dip, h_dip);
    out->usable_bounds = out->bounds;
    out->content_scale = sc;
    out->refresh_rate = 60.0f;
    return LNV_OK;
}

static LnvResult lnv_and_display_info_ex(LnvPlatform *p, uint32_t index, LnvDisplayInfoEx *out)
{
    LnvAndroidState_ *st = (LnvAndroidState_ *)p->be_state;
    float sc;
    if (index != 0u || st == NULL) return LNV_ERR_INVALID_ARGUMENT;
    sc = st->scale > 0.0f ? st->scale : 1.0f;
    out->id = 1u;
    out->desktop_x = 0;
    out->desktop_y = 0;
    out->desktop_w = st->pixel_w;
    out->desktop_h = st->pixel_h;
    out->pixel_w = st->pixel_w;
    out->pixel_h = st->pixel_h;
    out->usable_x = 0;
    out->usable_y = 0;
    out->usable_w = st->pixel_w;
    out->usable_h = st->pixel_h;
    out->content_scale = sc;
    out->coord_scale = sc;
    out->refresh_rate = 60.0f;
    out->primary = true;
    return LNV_OK;
}

static uint32_t lnv_and_window_display_id(const LnvPlatform *p, const LnvPlatformWindow *w)
{
    LNV_UNUSED(p); LNV_UNUSED(w);
    return 1u;
}

static LnvSystemTheme lnv_and_system_theme(LnvPlatform *p)
{
    LNV_UNUSED(p);
    return LNV_THEME_UNKNOWN;
}

static int64_t lnv_and_now_ns(const LnvPlatform *p)
{
    LNV_UNUSED(p);
    return lnv_time_now_ns();
}

static const LnvPlatformBackendIface k_lnv_android_be_ = {
    "android",
    lnv_and_destroy,
    lnv_and_caps,
    lnv_and_pump,
    lnv_and_wake,
    lnv_and_window_create,
    lnv_and_window_destroy,
    lnv_and_noop_ok_str,         /* window_set_title */
    NULL,                        /* window_set_size: UNSUPPORTED */
    lnv_and_window_show,
    NULL,                        /* window_set_fullscreen: Part 2 */
    NULL,                        /* window_set_text_input: Part 2 (GameTextInput) */
    NULL,                        /* window_set_cursor: no-op OK in platform.c when NULL? wait: UNSUPPORTED */
    NULL,                        /* clipboard_set_text: Part 2+ */
    NULL,                        /* clipboard_get_text */
    NULL,                        /* show_file_dialog: SAF in later part */
    lnv_and_display_count,
    lnv_and_display_info,
    lnv_and_system_theme,
    NULL,                        /* window_set_hit_test */
    NULL,                        /* open_url */
    NULL,                        /* window_minimize: Part 2 */
    NULL,                        /* window_maximize */
    lnv_and_window_restore,
    lnv_and_window_is_maximized,
    NULL,                        /* window_set_a11y_get_object */
    NULL,                        /* caps_ex: defaults false (updated after #349-#352 merge) */
    NULL,                        /* window_get_position */
    NULL,                        /* window_set_position */
    NULL,                        /* window_set_min_size */
    NULL,                        /* window_set_max_size */
    NULL,                        /* window_set_icon */
    NULL,                        /* window_set_always_on_top */
    NULL,                        /* window_is_always_on_top */
    NULL,                        /* window_set_parent */
    NULL,                        /* window_set_modal */
    lnv_and_window_display_id,
    NULL,                        /* window_coord_frame */
    lnv_and_display_info_ex,
    NULL,                        /* window_update_text_input_area */
    lnv_and_now_ns,
    NULL, NULL, NULL, NULL, NULL,/* MIME clipboard */
    NULL,                        /* window_get_borders_dip */
    NULL,                        /* native_display */
    NULL,                        /* preferred_locales: Part 3 (lnv_locale_android_jni_) */
    NULL,                        /* system_prefs: Part 3 (lnv_system_prefs_android_jni_) */
    NULL, NULL, NULL, NULL, NULL,/* tray */
    NULL, NULL, NULL,            /* outgoing drag-and-drop */
    NULL, NULL, NULL             /* app menu */
};

LnvResult lnv_platform_android_init_(LnvPlatform *p, const LnvPlatformDesc *desc)
{
    GameActivity *act = t_lnv_android_activity_;
    LnvAndroidBridge_ *br;
    LnvAndroidState_ *st;
    LNV_UNUSED(desc);
    if (act == NULL || act->instance == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_PRECONDITION,
                                  "lnv_platform_create: no GameActivity attached on this thread");
    }
    br = (LnvAndroidBridge_ *)act->instance;
    st = (LnvAndroidState_ *)lnv_alloc(p->allocator, sizeof(LnvAndroidState_), LNV_ALIGNOF(LnvAndroidState_));
    if (st == NULL) return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_create: out of memory");
    memset(st, 0, sizeof(*st));
    st->bridge = br;
    pthread_mutex_lock(&br->mu);
    st->cur_nw = br->native_window;
    st->pixel_w = br->pixel_w;
    st->pixel_h = br->pixel_h;
    st->scale = br->density > 0.0f ? br->density : 1.0f;
    st->backgrounded = br->backgrounded;
    br->attached_platform = p;
    br->platform_attached = true;
    br->platform_detached = false;
    pthread_mutex_unlock(&br->mu);

    p->be = &k_lnv_android_be_;
    p->be_state = st;
    return LNV_OK;
}

LnvResult lnv_platform_android_attach_activity(void *game_activity)
{
    t_lnv_android_activity_ = (GameActivity *)game_activity;
    return LNV_OK;
}

LnvResult lnv_platform_android_app_data_dir(LnvPlatform *platform, char *buf, size_t cap, size_t *out_len)
{
    LnvAndroidState_ *st;
    const char *dir;
    size_t len;
    if (platform == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (lnv_context_check_thread(platform->ctx) != LNV_OK) {
        return LNV_ERR_WRONG_THREAD;
    }
    if (platform->kind != LNV_PLATFORM_BACKEND_ANDROID || platform->be_state == NULL) {
        return LNV_ERR_PRECONDITION;
    }
    st = (LnvAndroidState_ *)platform->be_state;
    if (st->bridge == NULL || st->bridge->activity == NULL || st->bridge->activity->internalDataPath == NULL) {
        return LNV_ERR_PRECONDITION;
    }
    dir = st->bridge->activity->internalDataPath;
    len = strlen(dir) + 1u;
    if (out_len != NULL) *out_len = len;
    if (buf == NULL || cap < len) return LNV_ERR_LIMIT_EXCEEDED;
    memcpy(buf, dir, len);
    return LNV_OK;
}

#else /* !LNV_PLATFORM_HAS_ANDROID */

void lnv_platform_android_ack_sync_(LnvPlatform *p, uint32_t event_type)
{
    LNV_UNUSED(p);
    LNV_UNUSED(event_type);
}

LnvResult lnv_platform_android_attach_activity(void *game_activity)
{
    LNV_UNUSED(game_activity);
    return LNV_ERR_UNSUPPORTED;
}

LnvResult lnv_platform_android_app_data_dir(LnvPlatform *platform, char *buf, size_t cap, size_t *out_len)
{
    LNV_UNUSED(platform);
    LNV_UNUSED(buf);
    LNV_UNUSED(cap);
    if (out_len != NULL) *out_len = 0u;
    return LNV_ERR_UNSUPPORTED;
}

#endif /* LNV_PLATFORM_HAS_ANDROID */
