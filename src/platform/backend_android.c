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
#include "../core/android_java.h"
#include "android_parts.h"
#include "folders_internal.h"
#include "mobile_input.h"
#include "mobile_system.h"
#include "mobile_window.h"
#include "platform_internal.h"
#include "lunivect/platform_android.h"

#include <string.h>

static LnvResult lnv_and_validate_agdk_ops_(const LnvAndroidAgdkOps *ops)
{
    if (ops == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (ops->size < (uint32_t)sizeof(LnvAndroidAgdkOps)) return LNV_ERR_INVALID_ARGUMENT;
    if (ops->get_density_dpi == NULL ||
        ops->get_window_insets == NULL ||
        ops->is_soft_keyboard_visible == NULL ||
        ops->show_soft_input == NULL ||
        ops->hide_soft_input == NULL ||
        ops->set_ime_editor_info == NULL ||
        ops->set_text_input_state == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    return LNV_OK;
}

/* ==== Pure-C GameTextInput codec (testable on all hosts) ====================================== */

static bool lnv_and_is_utf8_cont_(unsigned char c)
{
    return (c & 0xC0u) == 0x80u;
}

static uint32_t lnv_and_decode_utf8_cp_(const unsigned char *s, size_t len, size_t *io_pos)
{
    size_t i = *io_pos;
    unsigned char b0;
    if (i >= len) return 0u;
    b0 = s[i];
    if (b0 < 0x80u) {
        *io_pos = i + 1u;
        return (uint32_t)b0;
    }
    if ((b0 & 0xE0u) == 0xC0u && i + 1u < len && lnv_and_is_utf8_cont_(s[i + 1u])) {
        *io_pos = i + 2u;
        return (((uint32_t)(b0 & 0x1Fu)) << 6) | (uint32_t)(s[i + 1u] & 0x3Fu);
    }
    if ((b0 & 0xF0u) == 0xE0u && i + 2u < len &&
        lnv_and_is_utf8_cont_(s[i + 1u]) && lnv_and_is_utf8_cont_(s[i + 2u])) {
        *io_pos = i + 3u;
        return (((uint32_t)(b0 & 0x0Fu)) << 12) |
               (((uint32_t)(s[i + 1u] & 0x3Fu)) << 6) |
               (uint32_t)(s[i + 2u] & 0x3Fu);
    }
    if ((b0 & 0xF8u) == 0xF0u && i + 3u < len &&
        lnv_and_is_utf8_cont_(s[i + 1u]) && lnv_and_is_utf8_cont_(s[i + 2u]) &&
        lnv_and_is_utf8_cont_(s[i + 3u])) {
        *io_pos = i + 4u;
        return (((uint32_t)(b0 & 0x07u)) << 18) |
               (((uint32_t)(s[i + 1u] & 0x3Fu)) << 12) |
               (((uint32_t)(s[i + 2u] & 0x3Fu)) << 6) |
               (uint32_t)(s[i + 3u] & 0x3Fu);
    }
    *io_pos = i + 1u;
    return 0xFFFDu;
}

static size_t lnv_and_encode_utf8_cp_(uint32_t cp, char *dst, size_t dst_pos, size_t dst_max)
{
    if (cp <= 0x7Fu) {
        if (dst_pos + 1u <= dst_max) dst[dst_pos] = (char)cp;
        return dst_pos + 1u;
    }
    if (cp <= 0x7FFu) {
        if (dst_pos + 2u <= dst_max) {
            dst[dst_pos] = (char)(0xC0u | (cp >> 6));
            dst[dst_pos + 1u] = (char)(0x80u | (cp & 0x3Fu));
        }
        return dst_pos + 2u;
    }
    if (cp <= 0xFFFFu) {
        if (dst_pos + 3u <= dst_max) {
            dst[dst_pos] = (char)(0xE0u | (cp >> 12));
            dst[dst_pos + 1u] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            dst[dst_pos + 2u] = (char)(0x80u | (cp & 0x3Fu));
        }
        return dst_pos + 3u;
    }
    if (cp <= 0x10FFFFu) {
        if (dst_pos + 4u <= dst_max) {
            dst[dst_pos] = (char)(0xF0u | (cp >> 18));
            dst[dst_pos + 1u] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
            dst[dst_pos + 2u] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
            dst[dst_pos + 3u] = (char)(0x80u | (cp & 0x3Fu));
        }
        return dst_pos + 4u;
    }
    return dst_pos;
}

/* Convert JNI Modified UTF-8 to standard NUL-free UTF-8 without silently truncating.
 * Returns false (leaving dst[0] = '\0' and *out_len = 0) if the decoded UTF-8 exceeds dst_cap - 1. */
bool lnv_and_mutf8_to_utf8_checked_(const char *src, size_t src_len, char *dst, size_t dst_cap,
                                    size_t *out_len)
{
    const unsigned char *s = (const unsigned char *)src;
    size_t i = 0u, o = 0u;
    size_t max_w = (dst != NULL && dst_cap > 0u) ? (dst_cap - 1u) : 0u;
    if (out_len != NULL) *out_len = 0u;
    if (dst != NULL && dst_cap > 0u) dst[0] = '\0';
    if (src == NULL || src_len == 0u) return true;
    if (dst == NULL || dst_cap == 0u) return false;

    while (i < src_len) {
        unsigned char b0 = s[i];
        uint32_t cp;
        size_t next_o;
        if (b0 == 0xC0u && i + 1u < src_len && s[i + 1u] == 0x80u) {
            cp = 0xFFFDu;
            i += 2u;
        } else if (b0 == 0xEDu && i + 5u < src_len &&
                   s[i + 1u] >= 0xA0u && s[i + 1u] <= 0xAFu && lnv_and_is_utf8_cont_(s[i + 2u]) &&
                   s[i + 3u] == 0xEDu &&
                   s[i + 4u] >= 0xB0u && s[i + 4u] <= 0xBFu && lnv_and_is_utf8_cont_(s[i + 5u])) {
            uint32_t hi = (((uint32_t)(b0 & 0x0Fu)) << 12) |
                          (((uint32_t)(s[i + 1u] & 0x3Fu)) << 6) |
                          (uint32_t)(s[i + 2u] & 0x3Fu);
            uint32_t lo = (((uint32_t)(s[i + 3u] & 0x0Fu)) << 12) |
                          (((uint32_t)(s[i + 4u] & 0x3Fu)) << 6) |
                          (uint32_t)(s[i + 5u] & 0x3Fu);
            cp = 0x10000u + (((hi - 0xD800u) << 10) | (lo - 0xDC00u));
            i += 6u;
        } else {
            cp = lnv_and_decode_utf8_cp_(s, src_len, &i);
            if (cp == 0u) cp = 0xFFFDu;
            if (cp >= 0xD800u && cp <= 0xDFFFu) cp = 0xFFFDu;
        }
        next_o = lnv_and_encode_utf8_cp_(cp, dst, o, max_w);
        if (next_o > max_w) {
            dst[0] = '\0';
            return false;
        }
        o = next_o;
    }
    dst[o] = '\0';
    if (out_len != NULL) *out_len = o;
    return true;
}

/* Convert JNI Modified UTF-8 (CESU-8 surrogate pairs + 0xC0 0x80 NUL) to standard NUL-free UTF-8. */
size_t lnv_and_mutf8_to_utf8_(const char *src, size_t src_len, char *dst, size_t dst_cap)
{
    const unsigned char *s = (const unsigned char *)src;
    size_t i = 0u, o = 0u;
    size_t max_w = (dst != NULL && dst_cap > 0u) ? (dst_cap - 1u) : 0u;
    if (dst != NULL && dst_cap > 0u) dst[0] = '\0';
    if (src == NULL || src_len == 0u || max_w == 0u) return 0u;

    while (i < src_len) {
        unsigned char b0 = s[i];
        uint32_t cp;
        size_t next_o;
        if (b0 == 0xC0u && i + 1u < src_len && s[i + 1u] == 0x80u) {
            /* Replace embedded MUTF-8 NUL with U+FFFD to preserve 1:1 UTF-16 unit indexing. */
            cp = 0xFFFDu;
            i += 2u;
        } else if (b0 == 0xEDu && i + 5u < src_len &&
                   s[i + 1u] >= 0xA0u && s[i + 1u] <= 0xAFu && lnv_and_is_utf8_cont_(s[i + 2u]) &&
                   s[i + 3u] == 0xEDu &&
                   s[i + 4u] >= 0xB0u && s[i + 4u] <= 0xBFu && lnv_and_is_utf8_cont_(s[i + 5u])) {
            uint32_t hi = (((uint32_t)(b0 & 0x0Fu)) << 12) |
                          (((uint32_t)(s[i + 1u] & 0x3Fu)) << 6) |
                          (uint32_t)(s[i + 2u] & 0x3Fu);
            uint32_t lo = (((uint32_t)(s[i + 3u] & 0x0Fu)) << 12) |
                          (((uint32_t)(s[i + 4u] & 0x3Fu)) << 6) |
                          (uint32_t)(s[i + 5u] & 0x3Fu);
            cp = 0x10000u + (((hi - 0xD800u) << 10) | (lo - 0xDC00u));
            i += 6u;
        } else {
            cp = lnv_and_decode_utf8_cp_(s, src_len, &i);
            if (cp == 0u) cp = 0xFFFDu;
            if (cp >= 0xD800u && cp <= 0xDFFFu) cp = 0xFFFDu;
        }
        next_o = lnv_and_encode_utf8_cp_(cp, dst, o, max_w);
        if (next_o > max_w) break; /* Stop cleanly at a codepoint boundary. */
        o = next_o;
    }
    dst[o] = '\0';
    return o;
}

/* Convert standard UTF-8 (incl. 4-byte supplementary codepoints) to JNI Modified UTF-8. */
size_t lnv_and_utf8_to_mutf8_(const char *src, size_t src_len, char *dst, size_t dst_cap)
{
    const unsigned char *s = (const unsigned char *)src;
    size_t i = 0u, o = 0u;
    size_t max_w = (dst != NULL && dst_cap > 0u) ? (dst_cap - 1u) : 0u;
    if (dst != NULL && dst_cap > 0u) dst[0] = '\0';
    if (src == NULL || src_len == 0u || max_w == 0u) return 0u;

    while (i < src_len) {
        uint32_t cp = lnv_and_decode_utf8_cp_(s, src_len, &i);
        if (cp == 0u) {
            if (o + 2u > max_w) break;
            dst[o++] = (char)0xC0u;
            dst[o++] = (char)0x80u;
        } else if (cp > 0xFFFFu && cp <= 0x10FFFFu) {
            uint32_t u = cp - 0x10000u;
            uint32_t hi = 0xD800u | (u >> 10);
            uint32_t lo = 0xDC00u | (u & 0x3FFu);
            if (o + 6u > max_w) break;
            o = lnv_and_encode_utf8_cp_(hi, dst, o, max_w);
            o = lnv_and_encode_utf8_cp_(lo, dst, o, max_w);
        } else {
            size_t next_o = lnv_and_encode_utf8_cp_(cp, dst, o, max_w);
            if (next_o > max_w) break;
            o = next_o;
        }
    }
    dst[o] = '\0';
    return o;
}

void lnv_and_compute_ime_editor_info_(uint32_t kind, uint32_t action, bool autocorrect,
                                      uint32_t *out_type, uint32_t *out_action_id,
                                      uint32_t *out_ime_options)
{
    /* Exact Android EditorInfo / GameTextInput bit values (gametextinput.h). */
    const uint32_t k_type_class_text = 0x00000001u;
    const uint32_t k_type_class_number = 0x00000002u;
    const uint32_t k_type_num_signed = 0x00001000u;
    const uint32_t k_type_num_decimal = 0x00002000u;
    const uint32_t k_type_text_uri = 0x00000010u;
    const uint32_t k_type_text_email = 0x00000020u;
    const uint32_t k_type_text_password = 0x00000080u;
    const uint32_t k_type_text_auto_correct = 0x00008000u;
    const uint32_t k_type_text_multi_line = 0x00020000u;
    const uint32_t k_type_text_no_suggestions = 0x00080000u;
    const uint32_t k_ime_mask_action = 0x000000FFu;
    const uint32_t k_ime_action_unspec = 0x00000000u;
    const uint32_t k_ime_action_go = 0x00000002u;
    const uint32_t k_ime_action_search = 0x00000003u;
    const uint32_t k_ime_action_send = 0x00000004u;
    const uint32_t k_ime_action_next = 0x00000005u;
    const uint32_t k_ime_action_done = 0x00000006u;
    const uint32_t k_ime_flag_no_extract_ui = 0x10000000u;

    uint32_t itype = k_type_class_text;
    uint32_t action_id = k_ime_action_unspec;
    uint32_t opts = k_ime_flag_no_extract_ui;

    switch (kind) {
    case LNV_TEXT_INPUT_EMAIL:     itype = k_type_class_text | k_type_text_email; break;
    case LNV_TEXT_INPUT_URL:       itype = k_type_class_text | k_type_text_uri; break;
    case LNV_TEXT_INPUT_NUMBER:    itype = k_type_class_number | k_type_num_signed; break;
    case LNV_TEXT_INPUT_DECIMAL:   itype = k_type_class_number | k_type_num_signed | k_type_num_decimal; break;
    case LNV_TEXT_INPUT_PASSWORD:  itype = k_type_class_text | k_type_text_password | k_type_text_no_suggestions; break;
    case LNV_TEXT_INPUT_SEARCH:    itype = k_type_class_text; action_id = k_ime_action_search; break;
    case LNV_TEXT_INPUT_MULTILINE: itype = k_type_class_text | k_type_text_multi_line; break;
    default: break;
    }
    if (kind != LNV_TEXT_INPUT_NUMBER && kind != LNV_TEXT_INPUT_DECIMAL &&
        kind != LNV_TEXT_INPUT_PASSWORD) {
        if (autocorrect) itype |= k_type_text_auto_correct;
        else itype |= k_type_text_no_suggestions;
    }
    switch (action) {
    case LNV_TEXT_ACTION_DONE:   action_id = k_ime_action_done; break;
    case LNV_TEXT_ACTION_NEXT:   action_id = k_ime_action_next; break;
    case LNV_TEXT_ACTION_SEARCH: action_id = k_ime_action_search; break;
    case LNV_TEXT_ACTION_SEND:   action_id = k_ime_action_send; break;
    case LNV_TEXT_ACTION_GO:     action_id = k_ime_action_go; break;
    default: break;
    }
    opts |= (action_id & k_ime_mask_action);
    if (out_type != NULL) *out_type = itype;
    if (out_action_id != NULL) *out_action_id = action_id;
    if (out_ime_options != NULL) *out_ime_options = opts;
}

/* API 33+ registers OnBackInvokedCallback via LnvBackHelper, which delivers LNV_BACK_COMMIT;
 * only API 26-32 (or failed callback registration) falls back to emitting COMMIT on KEYCODE_BACK up. */
bool lnv_and_should_emit_key_back_commit_(bool back_intercept, bool back_cb_registered, bool is_down)
{
    return back_intercept && !back_cb_registered && !is_down;
}

#if defined(LNV_PLATFORM_HAS_ANDROID)

#include <android/choreographer.h>
#include <android/configuration.h>
#include <android/input.h>
#include <android/keycodes.h>
#include <android/log.h>
#include <android/looper.h>
#include <android/native_window.h>
#include <dlfcn.h>
#include <errno.h>
#include <game-activity/GameActivity.h>
#include <jni.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/eventfd.h>
#include <time.h>
#include <unistd.h>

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
    LNV_AND_MSG_INSETS_,
    LNV_AND_MSG_TEXT_INPUT_,
    LNV_AND_MSG_TRIM_MEMORY_,
    LNV_AND_MSG_TERMINATING_,
    LNV_AND_MSG_POINTER_,
    LNV_AND_MSG_KEY_,
    LNV_AND_MSG_BACK_,
    LNV_AND_MSG_ACTION_,
    LNV_AND_MSG_REFRESH_,
    LNV_AND_MSG_SYSTEM_       /* lnv_and_post_: a is LnvAndTell_, b its value */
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
    char *ime_mutf8;        /* malloc-owned for LNV_AND_MSG_TEXT_INPUT_, and what LNV_AND_MSG_SYSTEM_ brings */
    uint32_t ime_mutf8_len;
    bool ime_truncated;     /* true when Java text exceeded LNV_AND_IME_MAX_MUTF8_BYTES_ */
    int32_t ime_sel_start;  /* UTF-16 code units from GameTextInput */
    int32_t ime_sel_end;
    int32_t ime_comp_start;
    int32_t ime_comp_end;
    uint64_t ime_seq;       /* the text of ours that the keyboard was working on */
    bool flag;
} LnvAndMsg_;

/* A text for the keyboard, on its way to Java's main thread. */
typedef struct LnvAndText_ {
    char *mutf8;            /* malloc-owned; NULL: nothing is on its way */
    int32_t len;
    int32_t sel_start, sel_end, comp_start, comp_end;
    uint64_t seq;
} LnvAndText_;

typedef struct LnvAndroidBridge_ {
    GameActivity *activity;
    LnvAndroidAgdkOps agdk_buf;
    const LnvAndroidAgdkOps *agdk;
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
    uint64_t bridge_id;
    bool back_intercept;
    bool back_cb_registered;   /* true iff API 33+ OnBackInvokedCallback is registered */

    /* The keyboard edits on the main thread and has the next text only when that thread takes it. What it says before is about the text
     * that it had, which may be another control's. So the main thread takes it here, and every edit says which text it is about. */
    ALooper *main_looper;
    int text_fd;                      /* eventfd: text_next is there */
    LnvAndText_ text_next;            /* guarded by mu */
    uint64_t text_given;              /* guarded by mu: how many there were; a platform that is made again goes on counting */
    uint64_t text_seq;                /* what the keyboard has; main thread only */
    AChoreographer *refresh_from;     /* it tells how fast the display is; NULL below API 30 */
    int64_t touch_ns;                 /* guarded by mu: of the last touch */

    LnvAndMsg_ ring[LNV_AND_RING_CAP_];
    uint32_t head;
    uint32_t count;
} LnvAndroidBridge_;

typedef struct LnvAndroidState_ {
    LnvAndroidBridge_ *bridge;
    LnvMobileShell_ shell;          /* the window, its size and focus: what iOS has too */
    ANativeWindow *cur_nw;
    bool app_owns_acks;             /* true when owned by LnvApp (disables pump fallback acks) */
    bool has_surface_pending_ack;
    uint64_t pending_surface_seq;
    uint64_t delivered_surface_seq;
    bool has_bg_pending_ack;
    uint64_t pending_bg_seq;
    uint64_t delivered_bg_seq;
    bool has_vibrator;              /* probed once via JNI at init for caps_ex.haptics */
    bool has_system;                /* the program contains LnvSystem */
    bool first_frame_pending;       /* release LnvFirstFrame on first presented frame (KI-2410) */
    LnvMobileText_ text;            /* what the soft keyboard works on */
    uint64_t text_seq;              /* the last one that it was given: LnvAndText_::seq */
    LnvMobilePast_ text_past;       /* the one before, which it may still be working on */
    uint32_t ime_last_type;
    uint32_t ime_last_action;
    uint32_t ime_last_opts;
    int64_t action_ns;                 /* see lnv_mobile_action_again_ */
    LnvMobileSettings_ settings;
    LnvMobilePace_ pace;               /* how fast the display is, and what it has been asked for */
    jclass back_helper_cls;         /* global ref resolved via Activity.getClassLoader() */
    jmethodID back_set_intercept;
    jmethodID back_move_to_back;
} LnvAndroidState_;

static _Thread_local GameActivity *t_lnv_android_activity_ = NULL;
static _Thread_local LnvAndroidAgdkOps t_lnv_android_agdk_ops_buf_;
static _Thread_local bool t_lnv_android_has_agdk_ops_ = false;
static _Thread_local bool t_lnv_android_agdk_override_ = false;
static void lnv_and_push_locked_(LnvAndroidBridge_ *br, const LnvAndMsg_ *msg);
static void lnv_and_refresh_locale_and_prefs_(LnvPlatform *p, LnvAndroidState_ *st, int64_t ts_ns);
static void lnv_and_read_display_(LnvPlatform *p, LnvAndroidState_ *st, int64_t ts_ns);
static pthread_mutex_t g_lnv_and_reg_mu_ = PTHREAD_MUTEX_INITIALIZER;
static LnvAndroidBridge_ *g_lnv_and_active_bridge_ = NULL;
static uint64_t g_lnv_and_next_bridge_id_ = 1ull;
static uint64_t g_lnv_and_active_bridge_id_ = 0ull;

static void JNICALL lnv_and_back_native_on_back_(
    JNIEnv *env, jclass cls, jlong bridge_id, jint phase, jint edge,
    jfloat progress, jfloat touch_x, jfloat touch_y)
{
    LnvAndroidBridge_ *br = NULL;
    LNV_UNUSED(env);
    LNV_UNUSED(cls);
    pthread_mutex_lock(&g_lnv_and_reg_mu_);
    if (g_lnv_and_active_bridge_ != NULL &&
        (uint64_t)bridge_id == g_lnv_and_active_bridge_id_) {
        LnvAndMsg_ m;
        br = g_lnv_and_active_bridge_;
        memset(&m, 0, sizeof(m));
        m.kind = LNV_AND_MSG_BACK_;
        m.ts_ns = lnv_time_now_ns();
        m.a = (int32_t)phase;
        m.b = (int32_t)edge;
        m.pressure = progress;
        m.x = touch_x;
        m.y = touch_y;
        pthread_mutex_lock(&br->mu);
        lnv_and_push_locked_(br, &m);
        pthread_mutex_unlock(&br->mu);
    }
    pthread_mutex_unlock(&g_lnv_and_reg_mu_);
}

static void JNICALL lnv_and_back_native_on_cb_state_(
    JNIEnv *env, jclass cls, jlong bridge_id, jboolean registered)
{
    LNV_UNUSED(env);
    LNV_UNUSED(cls);
    pthread_mutex_lock(&g_lnv_and_reg_mu_);
    if (g_lnv_and_active_bridge_ != NULL &&
        (uint64_t)bridge_id == g_lnv_and_active_bridge_id_) {
        LnvAndroidBridge_ *br = g_lnv_and_active_bridge_;
        pthread_mutex_lock(&br->mu);
        br->back_cb_registered = (registered != JNI_FALSE);
        pthread_mutex_unlock(&br->mu);
    }
    pthread_mutex_unlock(&g_lnv_and_reg_mu_);
}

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
                    free(br->ring[pos].ime_mutf8);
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
            free(br->ring[br->head].ime_mutf8);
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

void lnv_and_post_(uint64_t bridge, int32_t what, int32_t value, const void *text, size_t size)
{
    LnvAndMsg_ m;
    memset(&m, 0, sizeof(m));
    m.kind = LNV_AND_MSG_SYSTEM_;
    m.ts_ns = lnv_time_now_ns();
    m.a = what;
    m.b = value;
    if (size != 0u) {
        m.ime_mutf8 = size < UINT32_MAX ? (char *)malloc(size) : NULL;
        if (m.ime_mutf8 == NULL) return;
        memcpy(m.ime_mutf8, text, size);
        m.ime_mutf8_len = (uint32_t)size;
    }
    pthread_mutex_lock(&g_lnv_and_reg_mu_);
    if (g_lnv_and_active_bridge_ != NULL && g_lnv_and_active_bridge_id_ == bridge) {
        pthread_mutex_lock(&g_lnv_and_active_bridge_->mu);
        lnv_and_push_locked_(g_lnv_and_active_bridge_, &m);
        pthread_mutex_unlock(&g_lnv_and_active_bridge_->mu);
        m.ime_mutf8 = NULL;
    }
    pthread_mutex_unlock(&g_lnv_and_reg_mu_);
    free(m.ime_mutf8);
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
    int32_t (*get_dpi_fn)(void *) = NULL;
    int32_t dpi;
    float density;
    if (br == NULL) return;
    pthread_mutex_lock(&br->mu);
    if (br->agdk != NULL) get_dpi_fn = br->agdk->get_density_dpi;
    pthread_mutex_unlock(&br->mu);
    dpi = (get_dpi_fn != NULL) ? get_dpi_fn(activity) : 0;
    density = (dpi > 0 && dpi != ACONFIGURATION_DENSITY_ANY &&
               dpi != ACONFIGURATION_DENSITY_NONE && dpi != ACONFIGURATION_DENSITY_DEFAULT)
                  ? ((float)dpi / 160.0f)
                  : lnv_and_read_density_(activity);
    memset(&m, 0, sizeof(m));
    m.kind = LNV_AND_MSG_CONFIG_;
    m.ts_ns = lnv_time_now_ns();
    m.x = density;
    pthread_mutex_lock(&br->mu);
    br->density = density;
    if (br->native_window != NULL) {
        m.a = ANativeWindow_getWidth(br->native_window);
        m.b = ANativeWindow_getHeight(br->native_window);
        if (m.a > 0 && m.b > 0) {
            br->pixel_w = m.a;
            br->pixel_h = m.b;
        }
    }
    lnv_and_push_locked_(br, &m);
    pthread_mutex_unlock(&br->mu);
}

static void lnv_and_cb_insets_changed_(GameActivity *activity)
{
    LnvAndroidBridge_ *br = lnv_and_bridge_(activity);
    LnvAndMsg_ m;
    if (br == NULL) return;
    memset(&m, 0, sizeof(m));
    m.kind = LNV_AND_MSG_INSETS_;
    m.ts_ns = lnv_time_now_ns();
    pthread_mutex_lock(&br->mu);
    lnv_and_push_locked_(br, &m);
    pthread_mutex_unlock(&br->mu);
}

static void lnv_and_cb_text_input_(GameActivity *activity, const GameTextInputState *state)
{
    LnvAndroidBridge_ *br = lnv_and_bridge_(activity);
    LnvAndMsg_ m;
    uint32_t len;
    if (br == NULL || state == NULL) return;
    memset(&m, 0, sizeof(m));
    m.kind = LNV_AND_MSG_TEXT_INPUT_;
    m.ts_ns = lnv_time_now_ns();
    len = (state->text_length > 0) ? (uint32_t)state->text_length : 0u;
    if (len > LNV_AND_IME_MAX_MUTF8_BYTES_) {
        /* Never truncate and diff (causes silent tail deletion); ask native thread to reset IME. */
        m.ime_truncated = true;
    } else if (len > 0u && state->text_UTF8 != NULL) {
        m.ime_mutf8 = (char *)malloc((size_t)len + 1u);
        if (m.ime_mutf8 == NULL) return;
        memcpy(m.ime_mutf8, state->text_UTF8, len);
        m.ime_mutf8[len] = '\0';
        m.ime_mutf8_len = len;
    }
    m.ime_sel_start = state->selection.start;
    m.ime_sel_end = state->selection.end;
    m.ime_comp_start = state->composingRegion.start;
    m.ime_comp_end = state->composingRegion.end;
    m.ime_seq = br->text_seq;
    pthread_mutex_lock(&br->mu);
    lnv_and_push_locked_(br, &m);
    pthread_mutex_unlock(&br->mu);
}

/* On the main thread: the keyboard gets the text that waits. */
static int lnv_and_main_text_(int fd, int events, void *user)
{
    LnvAndroidBridge_ *br = (LnvAndroidBridge_ *)user;
    void (*set)(void *, const char *, int32_t, int32_t, int32_t, int32_t, int32_t);
    LnvAndText_ t;
    uint64_t n;
    LNV_UNUSED(events);
    if (read(fd, &n, sizeof(n)) != (ssize_t)sizeof(n)) return 1;      /* taken already */
    pthread_mutex_lock(&br->mu);
    t = br->text_next;
    memset(&br->text_next, 0, sizeof(br->text_next));
    set = br->agdk != NULL ? br->agdk->set_text_input_state : NULL;
    pthread_mutex_unlock(&br->mu);
    if (t.mutf8 == NULL) return 1;
    if (set != NULL) {
        br->text_seq = t.seq;         /* before the call: it can call back with the new text */
        set(br->activity, t.mutf8, t.len, t.sel_start, t.sel_end, t.comp_start, t.comp_end);
        lnv_and_typing_(br->activity->env);
    }
    free(t.mutf8);
    return 1;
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

/* Where one finger is, or was: `past` counts what came between two events, -1 is the event itself. The first two axes are always there. */
static void lnv_and_push_pointer_locked_(LnvAndroidBridge_ *br, const GameActivityMotionEvent *ev, uint32_t i, int past, LnvEventType type,
                                         int64_t now, int64_t *last)
{
    const GameActivityPointerAxes *const pa = &ev->pointers[i];
    const float *const axes = past < 0 ? pa->axisValues
        : ev->historicalAxisValues + ((size_t)past * ev->pointerCount + i) * GAME_ACTIVITY_POINTER_INFO_AXIS_COUNT;
    const float pressure = axes[AMOTION_EVENT_AXIS_PRESSURE];
    LnvAndMsg_ m;
    memset(&m, 0, sizeof(m));
    m.kind = LNV_AND_MSG_POINTER_;
    /* SystemClock.uptimeMillis is CLOCK_MONOTONIC, as is lnv_time_now_ns. */
    m.ts_ns = lnv_platform_event_time_(now, now, (past < 0 ? ev->eventTime : ev->historicalEventTimesMillis[past]) * LNV_NS_PER_MS, last);
    m.ptr_ev_type = type;
    m.pointer_type = lnv_and_ptr_type_(ev->source, pa->toolType);
    m.pointer_id = m.pointer_type == LNV_POINTER_MOUSE ? 0ull : (uint64_t)(uint32_t)pa->id + 1ull;
    m.x = axes[AMOTION_EVENT_AXIS_X];
    m.y = axes[AMOTION_EVENT_AXIS_Y];
    /* None at all: an entry of the application's own has not enabled the axis, or the glass cannot tell. */
    m.pressure = pressure == 0.0f && type != LNV_EVENT_POINTER_UP ? 1.0f : pressure;
    m.a = ev->metaState;
    lnv_and_push_locked_(br, &m);
}

static bool lnv_and_cb_touch_(GameActivity *activity, const GameActivityMotionEvent *ev)
{
    LnvAndroidBridge_ *br = lnv_and_bridge_(activity);
    const int64_t now = lnv_time_now_ns();
    int32_t action, ptr_idx;
    uint32_t i;
    int past;
    if (br == NULL || ev == NULL || ev->pointerCount == 0u) return false;
    action = ev->action & AMOTION_EVENT_ACTION_MASK;
    ptr_idx = (ev->action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;

    pthread_mutex_lock(&br->mu);
    switch (action) {
    case AMOTION_EVENT_ACTION_DOWN:
    case AMOTION_EVENT_ACTION_POINTER_DOWN:
    case AMOTION_EVENT_ACTION_UP:
    case AMOTION_EVENT_ACTION_POINTER_UP:
        if (ptr_idx >= 0 && (uint32_t)ptr_idx < ev->pointerCount) {
            const bool down = action == AMOTION_EVENT_ACTION_DOWN || action == AMOTION_EVENT_ACTION_POINTER_DOWN;
            lnv_and_push_pointer_locked_(br, ev, (uint32_t)ptr_idx, -1, down ? LNV_EVENT_POINTER_DOWN : LNV_EVENT_POINTER_UP, now,
                                         &br->touch_ns);
        }
        break;
    case AMOTION_EVENT_ACTION_MOVE:
        /* The glass is read more often than the display shows: all of it in one event, oldest first, every finger at each time. */
        for (past = 0; past < ev->historySize; ++past) {
            for (i = 0u; i < ev->pointerCount; ++i) {
                lnv_and_push_pointer_locked_(br, ev, i, past, LNV_EVENT_POINTER_MOVE, now, &br->touch_ns);
            }
        }
        for (i = 0u; i < ev->pointerCount; ++i) lnv_and_push_pointer_locked_(br, ev, i, -1, LNV_EVENT_POINTER_MOVE, now, &br->touch_ns);
        break;
    case AMOTION_EVENT_ACTION_CANCEL:
        for (i = 0u; i < ev->pointerCount; ++i) lnv_and_push_pointer_locked_(br, ev, i, -1, LNV_EVENT_POINTER_CANCEL, now, &br->touch_ns);
        break;
    default:
        break;
    }
    pthread_mutex_unlock(&br->mu);
    return true;
}

static bool lnv_and_should_consume_key_(LnvAndroidBridge_ *br, int32_t key_code)
{
    switch (key_code) {
    case AKEYCODE_VOLUME_UP:
    case AKEYCODE_VOLUME_DOWN:
    case AKEYCODE_VOLUME_MUTE:
    case AKEYCODE_POWER:
        return false;
    case AKEYCODE_BACK: {
        bool intercept = false;
        if (br != NULL) {
            pthread_mutex_lock(&br->mu);
            intercept = br->back_intercept;
            pthread_mutex_unlock(&br->mu);
        }
        return intercept;
    }
    default:
        return true;
    }
}

static bool lnv_and_cb_key_(GameActivity *activity, const GameActivityKeyEvent *ev, bool is_down)
{
    LnvAndroidBridge_ *br = lnv_and_bridge_(activity);
    LnvAndMsg_ m;
    if (br == NULL || ev == NULL || !lnv_and_should_consume_key_(br, ev->keyCode)) return false;
    memset(&m, 0, sizeof(m));
    if (ev->keyCode == AKEYCODE_BACK) {
        bool emit_commit = false;
        /* Consume KEYCODE_BACK whenever back_intercept is true; only emit COMMIT on ACTION_UP
         * when API 33+ OnBackInvokedCallback is not registered (API 26-32 or failed registration). */
        pthread_mutex_lock(&br->mu);
        emit_commit = lnv_and_should_emit_key_back_commit_(br->back_intercept,
                                                           br->back_cb_registered, is_down);
        if (emit_commit) {
            m.kind = LNV_AND_MSG_BACK_;
            /* GameActivity.java passes MotionEvent.getEventTime() in milliseconds (uptimeMillis),
             * not CLOCK_MONOTONIC nanoseconds; KeyEvent uses uptimeMillis*1e6 which still diverges
             * from CLOCK_MONOTONIC across deep sleep. Use lnv_time_now_ns() so deadlines like UI
             * long-press match ui->frame.time_ns. */
            m.ts_ns = lnv_time_now_ns();
            m.a = (int32_t)LNV_BACK_COMMIT;
            m.b = (int32_t)LNV_BACK_EDGE_NONE;
            lnv_and_push_locked_(br, &m);
        }
        pthread_mutex_unlock(&br->mu);
        return true;
    }
    m.kind = LNV_AND_MSG_KEY_;
    m.ts_ns = lnv_time_now_ns();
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

/* The button of the soft keyboard that is no new line, and Return on a hardware keyboard: neither comes as a key (KI-2263). */
static bool lnv_and_cb_action_(GameActivity *activity, int action)
{
    LnvAndroidBridge_ *br = lnv_and_bridge_(activity);
    LnvAndMsg_ m;
    LNV_UNUSED(action);
    if (br == NULL) return false;
    memset(&m, 0, sizeof(m));
    m.kind = LNV_AND_MSG_ACTION_;
    m.ts_ns = lnv_time_now_ns();
    pthread_mutex_lock(&br->mu);
    lnv_and_push_locked_(br, &m);
    pthread_mutex_unlock(&br->mu);
    return true;
}

/* ---- How fast the display is -------------------------------------------------------------------- */

/* These came with API 30 and 31, and the library is for 26 as well. */
typedef void (*LnvAndRefreshFn_)(int64_t period_ns, void *user);
typedef void (*LnvAndListenFn_)(AChoreographer *from, LnvAndRefreshFn_ fn, void *user);
typedef int32_t (*LnvAndAskRateFn_)(ANativeWindow *window, float hz, int8_t compatibility);
typedef int32_t (*LnvAndAskRateGentlyFn_)(ANativeWindow *window, float hz, int8_t compatibility, int8_t strategy);

/* On Java's main thread: at once with what it is now, and whenever it changes. */
static void lnv_and_cb_refresh_(int64_t period_ns, void *user)
{
    LnvAndroidBridge_ *br = (LnvAndroidBridge_ *)user;
    LnvAndMsg_ m;
    if (period_ns <= 0) return;
    memset(&m, 0, sizeof(m));
    m.kind = LNV_AND_MSG_REFRESH_;
    m.ts_ns = lnv_time_now_ns();
    m.x = (float)(1e9 / (double)period_ns);
    pthread_mutex_lock(&br->mu);
    lnv_and_push_locked_(br, &m);
    pthread_mutex_unlock(&br->mu);
}

static void lnv_and_listen_to_refresh_(LnvAndroidBridge_ *br, bool on)
{
    LnvAndListenFn_ listen;
    AChoreographer *const from = on ? AChoreographer_getInstance() : br->refresh_from;
    if (from == NULL) return;
    *(void **)(&listen) = dlsym(RTLD_DEFAULT, on ? "AChoreographer_registerRefreshRateCallback" : "AChoreographer_unregisterRefreshRateCallback");
    br->refresh_from = on && listen != NULL ? from : NULL;
    if (listen != NULL) listen(from, lnv_and_cb_refresh_, br);
}

/* Tell the system what st->pace has come to. */
static void lnv_and_ask_rate_(const LnvAndroidState_ *st)
{
    LnvAndAskRateFn_ ask;
    LnvAndAskRateGentlyFn_ gently;
    void *lib;
    if (st->cur_nw == NULL) return;
    /* RTLD_DEFAULT does not find these two: they are not in libandroid, which is all that the program is linked with. */
    lib = dlopen("libnativewindow.so", RTLD_NOW | RTLD_LOCAL);
    if (lib == NULL) return;
    *(void **)(&gently) = dlsym(lib, "ANativeWindow_setFrameRateWithChangeStrategy");
    *(void **)(&ask) = dlsym(lib, "ANativeWindow_setFrameRate");
    if (gently != NULL) (void)gently(st->cur_nw, st->pace.asked_hz, 0, 0);   /* any multiple will do, and never with a black picture between */
    else if (ask != NULL) (void)ask(st->cur_nw, st->pace.asked_hz, 0);
    (void)dlclose(lib);
}

/* On the main thread, when nobody else uses it any more. */
static void lnv_and_bridge_free_(LnvAndroidBridge_ *br)
{
    lnv_and_listen_to_refresh_(br, false);
    if (br->text_fd >= 0) {
        if (br->main_looper != NULL) (void)ALooper_removeFd(br->main_looper, br->text_fd);
        (void)close(br->text_fd);
    }
    if (br->main_looper != NULL) ALooper_release(br->main_looper);
    free(br->text_next.mutf8);
    while (br->count > 0u) {
        free(br->ring[br->head].ime_mutf8);
        br->head = (br->head + 1u) % LNV_AND_RING_CAP_;
        br->count--;
    }
    free(br->saved_state);
    pthread_cond_destroy(&br->ack_cond);
    pthread_mutex_destroy(&br->mu);
    free(br);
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
    pthread_mutex_lock(&g_lnv_and_reg_mu_);
    if (g_lnv_and_active_bridge_ == br) {
        g_lnv_and_active_bridge_ = NULL;
        g_lnv_and_active_bridge_id_ = 0ull;
    }
    pthread_mutex_unlock(&g_lnv_and_reg_mu_);
    pthread_mutex_lock(&br->mu);
    br->terminating = true;
    lnv_and_push_locked_(br, &m);
    pthread_cond_broadcast(&br->ack_cond);
    join = br->thread_started;
    pthread_mutex_unlock(&br->mu);

    if (join) (void)pthread_join(br->thread, NULL);
    activity->instance = NULL;
    lnv_and_bridge_free_(br);
}

static void *lnv_and_thread_main_(void *arg)
{
    LnvAndroidBridge_ *br = (LnvAndroidBridge_ *)arg;
    t_lnv_android_activity_ = br->activity;
    t_lnv_android_agdk_override_ = false;
    t_lnv_android_has_agdk_ops_ = false;
    memset(&t_lnv_android_agdk_ops_buf_, 0, sizeof(t_lnv_android_agdk_ops_buf_));
    if (br->main_fn != NULL) {
        br->main_fn(br->activity, br->saved_state, br->saved_state_size);
    }
    t_lnv_android_activity_ = NULL;
    t_lnv_android_agdk_override_ = false;
    t_lnv_android_has_agdk_ops_ = false;
    memset(&t_lnv_android_agdk_ops_buf_, 0, sizeof(t_lnv_android_agdk_ops_buf_));
    pthread_mutex_lock(&br->mu);
    br->platform_detached = true;
    br->platform_attached = false;
    br->attached_platform = NULL;
    pthread_cond_broadcast(&br->ack_cond);
    pthread_mutex_unlock(&br->mu);
    return NULL;
}

LnvResult lnv_platform_android_entry_start(void *game_activity,
                                           const void *saved_state,
                                           size_t saved_state_size,
                                           const LnvAndroidAgdkOps *ops,
                                           LnvAndroidMainFn_ main_fn)
{
    GameActivity *activity = (GameActivity *)game_activity;
    LnvAndroidBridge_ *br;
    pthread_condattr_t cattr;
    if (activity == NULL || main_fn == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (saved_state_size > 0u && saved_state == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (lnv_and_validate_agdk_ops_(ops) != LNV_OK) return LNV_ERR_INVALID_ARGUMENT;

    br = (LnvAndroidBridge_ *)calloc(1u, sizeof(LnvAndroidBridge_));
    if (br == NULL) return LNV_ERR_OUT_OF_MEMORY;
    br->activity = activity;
    memcpy(&br->agdk_buf, ops, sizeof(LnvAndroidAgdkOps));
    br->agdk_buf.size = (uint32_t)sizeof(LnvAndroidAgdkOps);
    br->agdk = &br->agdk_buf;
    br->main_fn = main_fn;
    br->density = lnv_and_read_density_(activity);
    pthread_mutex_init(&br->mu, NULL);
    pthread_condattr_init(&cattr);
    if (pthread_condattr_setclock(&cattr, CLOCK_MONOTONIC) == 0) {
        br->ack_cond_monotonic = true;
    }
    pthread_cond_init(&br->ack_cond, &cattr);
    pthread_condattr_destroy(&cattr);

    br->text_fd = eventfd(0u, EFD_NONBLOCK | EFD_CLOEXEC);
    br->main_looper = ALooper_forThread();
    if (br->main_looper != NULL) ALooper_acquire(br->main_looper);
    if (br->text_fd < 0 || br->main_looper == NULL ||
        ALooper_addFd(br->main_looper, br->text_fd, ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, lnv_and_main_text_, br) != 1) {
        __android_log_print(ANDROID_LOG_ERROR, LNV_AND_LOG_TAG_, "GameActivity_onCreate: no way to the main thread (errno=%d)", errno);
        lnv_and_bridge_free_(br);
        return LNV_ERR_IO;
    }

    if (saved_state != NULL && saved_state_size > 0u) {
        br->saved_state = malloc(saved_state_size);
        if (br->saved_state == NULL) {
            lnv_and_bridge_free_(br);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memcpy(br->saved_state, saved_state, saved_state_size);
        br->saved_state_size = saved_state_size;
    }

    GameActivityPointerAxes_enableAxis(AMOTION_EVENT_AXIS_PRESSURE);

    lnv_and_listen_to_refresh_(br, true);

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
    br->callbacks.onWindowInsetsChanged = lnv_and_cb_insets_changed_;
    br->callbacks.onTextInputEvent = lnv_and_cb_text_input_;
    br->callbacks.onTrimMemory = lnv_and_cb_trim_memory_;
    br->callbacks.onTouchEvent = lnv_and_cb_touch_;
    br->callbacks.onKeyDown = lnv_and_cb_key_down_;
    br->callbacks.onKeyUp = lnv_and_cb_key_up_;
    br->callbacks.onEditorAction = lnv_and_cb_action_;

    activity->instance = br;
    pthread_mutex_lock(&g_lnv_and_reg_mu_);
    br->bridge_id = g_lnv_and_next_bridge_id_++;
    g_lnv_and_active_bridge_ = br;
    g_lnv_and_active_bridge_id_ = br->bridge_id;
    pthread_mutex_unlock(&g_lnv_and_reg_mu_);
    if (activity->callbacks != NULL) {
        *activity->callbacks = br->callbacks;
    }
    if (pthread_create(&br->thread, NULL, lnv_and_thread_main_, br) == 0) {
        br->thread_started = true;
        return LNV_OK;
    }
    __android_log_print(ANDROID_LOG_ERROR, LNV_AND_LOG_TAG_, "Failed to spawn Lunivect Android thread");
    pthread_mutex_lock(&g_lnv_and_reg_mu_);
    if (g_lnv_and_active_bridge_ == br) {
        g_lnv_and_active_bridge_ = NULL;
        g_lnv_and_active_bridge_id_ = 0ull;
    }
    pthread_mutex_unlock(&g_lnv_and_reg_mu_);
    if (activity->callbacks != NULL) {
        memset(activity->callbacks, 0, sizeof(*activity->callbacks));
    }
    activity->instance = NULL;
    lnv_and_bridge_free_(br);
    return LNV_ERR_IO;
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

void lnv_platform_android_set_app_owns_acks_(LnvPlatform *p, bool app_owns)
{
    LnvAndroidState_ *st;
    if (p == NULL || p->kind != LNV_PLATFORM_BACKEND_ANDROID || p->be_state == NULL) return;
    st = (LnvAndroidState_ *)p->be_state;
    st->app_owns_acks = app_owns;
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
        st->has_surface_pending_ack = false;
        lnv_and_ack_locked_(st, st->pending_surface_seq, 0ull);
    } else if (event_type == LNV_EVENT_DID_ENTER_BACKGROUND && st->pending_bg_seq > st->delivered_bg_seq) {
        st->delivered_bg_seq = st->pending_bg_seq;
        st->has_bg_pending_ack = false;
        lnv_and_ack_locked_(st, 0ull, st->pending_bg_seq);
    }
    pthread_mutex_unlock(&st->bridge->mu);
}

static void lnv_and_update_insets_(LnvPlatform *p, LnvAndroidState_ *st, int64_t ts_ns, bool force_emit)
{
    GameActivity *act;
    int32_t sb[4] = {0, 0, 0, 0}, cut[4] = {0, 0, 0, 0}, ime[4] = {0, 0, 0, 0}, gest[4] = {0, 0, 0, 0};
    LnvMobileEdges_ e;
    LnvWindowInsets next;
    uint32_t i;
    if (st->shell.window == NULL || st->bridge == NULL || st->bridge->activity == NULL) return;
    if (st->bridge->agdk == NULL || st->bridge->agdk->get_window_insets == NULL) return;
    act = st->bridge->activity;
    st->bridge->agdk->get_window_insets(act, GAMECOMMON_INSETS_TYPE_SYSTEM_BARS, sb);
    st->bridge->agdk->get_window_insets(act, GAMECOMMON_INSETS_TYPE_DISPLAY_CUTOUT, cut);
    st->bridge->agdk->get_window_insets(act, GAMECOMMON_INSETS_TYPE_IME, ime);
    st->bridge->agdk->get_window_insets(act, GAMECOMMON_INSETS_TYPE_SYSTEM_GESTURES, gest);

    for (i = 0u; i < 4u; ++i) {
        e.bars[i] = (float)sb[i];
        e.cutout[i] = (float)cut[i];
        e.keyboard[i] = (float)ime[i];
        e.gestures[i] = (float)gest[i];
    }
    e.keyboard_visible = st->bridge->agdk->is_soft_keyboard_visible != NULL && st->bridge->agdk->is_soft_keyboard_visible(act);
    next = lnv_mobile_insets_of_(&e, st->shell.scale);
    lnv_mobile_insets_(p, &st->shell, &next, force_emit, ts_ns);
}

/* The keyboard gets the text, the selection and what is composed as they are here; what it was composing is over. */
static void lnv_and_push_text_(LnvAndroidState_ *st)
{
    const LnvMobileText_ *t = &st->text;
    LnvAndroidBridge_ *br = st->bridge;
    const size_t cap = (size_t)t->len * 3u + 1u;      /* 4 bytes become 6, a NUL 2, a byte that is no character the 3 of U+FFFD */
    const uint64_t one = 1u;
    LnvAndText_ next, before;
    if (!t->known || st->bridge == NULL || st->bridge->activity == NULL || st->bridge->agdk == NULL ||
        st->bridge->agdk->set_text_input_state == NULL) {
        return;
    }
    pthread_mutex_lock(&br->mu);
    st->text_seq = next.seq = ++br->text_given;       /* also without memory for it: what the keyboard says then is about an older one */
    pthread_mutex_unlock(&br->mu);
    next.mutf8 = (char *)malloc(cap);
    if (next.mutf8 == NULL) return;
    next.len = (int32_t)lnv_and_utf8_to_mutf8_(t->text, t->len, next.mutf8, cap);
    next.sel_start = lnv_mobile_utf8_to_utf16_(t->text, t->len, t->sel_start);
    next.sel_end = lnv_mobile_utf8_to_utf16_(t->text, t->len, t->sel_end);
    next.comp_start = t->comp_start >= 0 ? lnv_mobile_utf8_to_utf16_(t->text, t->len, (uint32_t)t->comp_start) : SPAN_UNDEFINED;
    next.comp_end = t->comp_start >= 0 ? lnv_mobile_utf8_to_utf16_(t->text, t->len, (uint32_t)t->comp_end) : SPAN_UNDEFINED;
    pthread_mutex_lock(&br->mu);
    before = br->text_next;                           /* the main thread has not come to it: nobody needs it any more */
    br->text_next = next;
    pthread_mutex_unlock(&br->mu);
    free(before.mutf8);
    (void)!write(br->text_fd, &one, sizeof(one));     /* fails only when it is full, and then it is readable, too */
}

/* The text that waits for the main thread waits no more. False: there is none; the keyboard has taken the last one. */
static bool lnv_and_take_back_text_(const LnvAndroidState_ *st)
{
    LnvAndroidBridge_ *br = st->bridge;
    char *mutf8;
    pthread_mutex_lock(&br->mu);
    mutf8 = br->text_next.mutf8;
    memset(&br->text_next, 0, sizeof(br->text_next));
    pthread_mutex_unlock(&br->mu);
    free(mutf8);
    return mutf8 != NULL;
}

static void lnv_and_handle_text_input_(LnvPlatform *p, LnvAndroidState_ *st, const LnvAndMsg_ *m)
{
    char now[LNV_MOBILE_TEXT_MAX_ + 1u];
    LnvMobileText_ *t;
    size_t len = 0u;
    bool stop_stale = false;
    int32_t comp_s = -1, comp_e = -1;
    uint32_t gone;

    if (st->shell.window == NULL || !lnv_platform_ime_accept_backend_event_(p, st->shell.window, m->ts_ns, &stop_stale)) {
        if (stop_stale && st->bridge != NULL && st->bridge->activity != NULL &&
            st->bridge->agdk != NULL && st->bridge->agdk->hide_soft_input != NULL) {
            st->bridge->agdk->hide_soft_input(st->bridge->activity, GAMEACTIVITY_HIDE_SOFT_INPUT_IMPLICIT_ONLY);
        }
        return;
    }
    t = lnv_mobile_text_about_(&st->text, st->text_seq, &st->text_past, m->ime_seq);
    if (t == NULL) return;                            /* about a text that is gone, which may have been another control's (KI-2259) */
    if (m->ime_truncated ||
        !lnv_and_mutf8_to_utf8_checked_(m->ime_mutf8 != NULL ? m->ime_mutf8 : "", m->ime_mutf8_len, now, sizeof(now), &len)) {
        /* More than there is room for. What is missing at the end would look deleted, so the keyboard gets back what it had. */
        LNV_LOG_WARNF(p->ctx, "platform",
                      "android_ime input overflow (mutf8_len=%u truncated=%d); resetting mirror",
                      m->ime_mutf8_len, m->ime_truncated ? 1 : 0);
        if (t == &st->text) lnv_and_push_text_(st);   /* else it has something else soon anyway */
        return;
    }
    if (m->ime_comp_start >= 0 && m->ime_comp_end >= m->ime_comp_start) {
        comp_s = (int32_t)lnv_mobile_utf16_to_utf8_(now, len, m->ime_comp_start);
        comp_e = (int32_t)lnv_mobile_utf16_to_utf8_(now, len, m->ime_comp_end);
    }
    gone = lnv_mobile_text_gone_(t, now, len);
    if (lnv_mobile_text_becomes_(p, st->shell.window->id, t, m->ts_ns, now, len,
                                 lnv_mobile_utf16_to_utf8_(now, len, m->ime_sel_start),
                                 lnv_mobile_utf16_to_utf8_(now, len, m->ime_sel_end), comp_s, comp_e)) {
        st->action_ns = 0;
        for (; gone != 0u; --gone) lnv_mobile_press_(p, st->shell.window->id, LNV_KEY_BACKSPACE, LNV_SCANCODE_BACKSPACE, 0u, m->ts_ns);
    }
}

/* Nothing, until somebody has asked (window_color.c). */
static void lnv_and_look_at_colors_(LnvPlatform *p, const LnvAndroidState_ *st)
{
    LnvPlatformWindow *w = st->shell.window;
    if (w != NULL && w->display_color_changed != NULL) w->display_color_changed(p, w);
}

static void lnv_and_drain_bridge_(LnvPlatform *p, LnvAndroidState_ *st)
{
    LnvAndroidBridge_ *br = st->bridge;
    if (br == NULL) return;
    lnv_mobile_retry_(p, &st->shell);
    for (;;) {
        LnvAndMsg_ m;
        ANativeWindow *nw_now = NULL;
        LnvNativeSurface surface;
        LnvEvent ev;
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
        ev.window_id = (st->shell.window != NULL) ? st->shell.window->id : 0u;
        ev.timestamp_ns = m.ts_ns;

        switch (m.kind) {
        case LNV_AND_MSG_REFRESH_:
            lnv_mobile_refresh_(p, &st->pace, m.x, m.ts_ns);
            break;
        case LNV_AND_MSG_SURFACE_CREATED_:
            st->cur_nw = nw_now;
            st->pace.asked_hz = 0.0f;           /* nothing has been asked for this one */
            lnv_mobile_set_metrics_(&st->shell, m.a, m.b, m.x);
            memset(&surface, 0, sizeof(surface));
            surface.kind = LNV_NATIVE_SURFACE_ANDROID;
            surface.window = nw_now;
            lnv_mobile_surface_created_(p, &st->shell, nw_now != NULL ? &surface : NULL, m.ts_ns);
            lnv_and_update_insets_(p, st, m.ts_ns, true);
            break;
        case LNV_AND_MSG_SURFACE_RESIZED_:
            lnv_mobile_set_metrics_(&st->shell, m.a, m.b, m.x);
            lnv_mobile_resized_(p, &st->shell, m.ts_ns);
            lnv_and_update_insets_(p, st, m.ts_ns, true);
            break;
        case LNV_AND_MSG_SURFACE_REDRAW_:
            lnv_mobile_exposed_(p, &st->shell, m.ts_ns);
            break;
        case LNV_AND_MSG_SURFACE_DESTROYED_:
            st->cur_nw = NULL;
            if (st->shell.window != NULL) {
                /* Before the event: Java waits until the application has had it, also when there was no memory for it yet. */
                st->pending_surface_seq = m.sync_seq;
                st->has_surface_pending_ack = true;
                (void)lnv_mobile_surface_destroyed_(p, &st->shell, m.ts_ns);
            } else {
                pthread_mutex_lock(&br->mu);
                lnv_and_ack_locked_(st, m.sync_seq, 0ull);
                pthread_mutex_unlock(&br->mu);
            }
            break;
        case LNV_AND_MSG_START_:
            lnv_mobile_foreground_soon_(p, &st->shell, m.ts_ns);
            break;
        case LNV_AND_MSG_RESUME_:
            lnv_mobile_foreground_(p, &st->shell, m.ts_ns);
            lnv_and_read_display_(p, st, m.ts_ns);
            lnv_and_refresh_locale_and_prefs_(p, st, m.ts_ns);
            lnv_mobile_focus_(p, &st->shell, true, m.ts_ns);
            break;
        case LNV_AND_MSG_PAUSE_:
            /* RFC-0025 §3.2: the focus only; onWindowFocusChanged says the same again. */
            lnv_mobile_focus_(p, &st->shell, false, m.ts_ns);
            break;
        case LNV_AND_MSG_STOP_:
            st->pending_bg_seq = m.sync_seq;
            st->has_bg_pending_ack = true;
            lnv_mobile_background_(p, &st->shell, m.ts_ns);
            break;
        case LNV_AND_MSG_FOCUS_:
            lnv_mobile_focus_(p, &st->shell, m.flag, m.ts_ns);
            break;
        case LNV_AND_MSG_CONFIG_:
            lnv_and_read_display_(p, st, m.ts_ns);
            lnv_and_refresh_locale_and_prefs_(p, st, m.ts_ns);
            lnv_mobile_configured_(p, &st->shell, m.a, m.b, m.x, m.ts_ns);
            lnv_and_update_insets_(p, st, m.ts_ns, false);
            lnv_and_look_at_colors_(p, st);          /* it may be on another display */
            break;
        case LNV_AND_MSG_INSETS_:
            lnv_and_update_insets_(p, st, m.ts_ns, false);
            break;
        case LNV_AND_MSG_TEXT_INPUT_:
            lnv_and_handle_text_input_(p, st, &m);
            free(m.ime_mutf8);
            break;
        case LNV_AND_MSG_SYSTEM_:
            if (m.a == LNV_AND_TELL_COLOR_) lnv_and_look_at_colors_(p, st);
            else lnv_and_told_(p, m.a, m.b, m.ime_mutf8, m.ime_mutf8_len, m.ts_ns);
            free(m.ime_mutf8);
            break;
        case LNV_AND_MSG_TRIM_MEMORY_: {
            LnvMemoryPressureLevel lvl = LNV_MEM_PRESSURE_MODERATE;
            if (m.a >= 15 && m.a < 20) lvl = LNV_MEM_PRESSURE_CRITICAL;      /* RUNNING_CRITICAL */
            else if (m.a >= 80) lvl = LNV_MEM_PRESSURE_CRITICAL;             /* COMPLETE */
            else if (m.a >= 10 && m.a < 15) lvl = LNV_MEM_PRESSURE_HIGH;     /* RUNNING_LOW */
            else if (m.a >= 60) lvl = LNV_MEM_PRESSURE_HIGH;                 /* MODERATE */
            lnv_mobile_low_memory_(p, lvl, m.ts_ns);
            break;
        }
        case LNV_AND_MSG_TERMINATING_:
            lnv_mobile_terminating_(p, m.ts_ns);
            break;
        case LNV_AND_MSG_POINTER_: {
            const float px_per_dip = st->shell.scale > 0.0f ? st->shell.scale : 1.0f;
            LnvMobilePointer_ at;
            memset(&at, 0, sizeof(at));
            at.type = m.ptr_ev_type;
            at.pointer_type = m.pointer_type;
            at.id = m.pointer_id;
            at.x = m.x / px_per_dip;
            at.y = m.y / px_per_dip;
            at.pressure = m.pressure;
            at.mods = lnv_and_meta_to_mods_((uint32_t)m.a);
            at.ns = m.ts_ns;
            lnv_mobile_pointer_(p, &st->shell, &at);
            break;
        }
        case LNV_AND_MSG_KEY_:
            if (st->shell.window != NULL) {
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
        case LNV_AND_MSG_ACTION_:
            if (st->shell.window != NULL && !lnv_mobile_action_again_(&st->action_ns, m.ts_ns)) {
                lnv_mobile_press_(p, st->shell.window->id, LNV_KEY_RETURN, LNV_SCANCODE_RETURN, 0u, m.ts_ns);
            }
            break;
        case LNV_AND_MSG_BACK_:
            if (st->shell.window != NULL) {
                float sc = st->shell.scale > 0.0f ? st->shell.scale : 1.0f;
                ev.type = LNV_EVENT_BACK_REQUESTED;
                ev.u.back.phase = (LnvBackPhase)m.a;
                ev.u.back.edge = (LnvBackEdge)m.b;
                ev.u.back.progress = isfinite(m.pressure) ? m.pressure : 0.0f;
                ev.u.back.touch_x = m.x / sc;
                ev.u.back.touch_y = m.y / sc;
                (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
            }
            break;
        default:
            break;
        }
    }
}

static JNIEnv *lnv_and_jni_attach_(JavaVM *vm, bool *out_attached);

static void lnv_and_destroy(LnvPlatform *p)
{
    LnvAndroidState_ *st = (LnvAndroidState_ *)p->be_state;
    if (st == NULL) return;
    if (st->first_frame_pending) {
        st->first_frame_pending = false;
        lnv_and_first_frame_done_(p);
    }
    if (st->has_system && st->bridge != NULL) lnv_and_system_end_(p, st->bridge->bridge_id);
    if (st->back_helper_cls != NULL && st->bridge != NULL && st->bridge->activity != NULL &&
        st->bridge->activity->vm != NULL) {
        bool attached = false;
        JNIEnv *env = lnv_and_jni_attach_(st->bridge->activity->vm, &attached);
        if (env != NULL) {
            (*env)->DeleteGlobalRef(env, st->back_helper_cls);
            if (attached) (*st->bridge->activity->vm)->DetachCurrentThread(st->bridge->activity->vm);
        }
        st->back_helper_cls = NULL;
    }
    if (st->bridge != NULL) {
        pthread_mutex_lock(&st->bridge->mu);
        st->bridge->attached_platform = NULL;
        st->bridge->platform_attached = false;
        st->bridge->platform_detached = true;
        pthread_cond_broadcast(&st->bridge->ack_cond);
        pthread_mutex_unlock(&st->bridge->mu);
    }
    lnv_mobile_settings_free_(&st->settings);
    lnv_free(p->allocator, st, sizeof(LnvAndroidState_), LNV_ALIGNOF(LnvAndroidState_));
    p->be_state = NULL;
}

static void lnv_and_caps(const LnvPlatform *p, LnvPlatformCaps *out)
{
    const LnvAndroidState_ *st = (const LnvAndroidState_ *)p->be_state;
    out->event_time = LNV_EVENT_TIME_OS;
    out->windows = true;
    out->clipboard = st != NULL && st->has_system;
    out->file_dialogs = st != NULL && st->has_system;
    out->cursors = false;
    out->text_input = (st != NULL && st->bridge != NULL && st->bridge->agdk != NULL);
    out->fullscreen = st != NULL && st->has_system;
}

static void lnv_and_caps_ex(const LnvPlatform *p, LnvPlatformCapsEx *out)
{
    const LnvAndroidState_ *st = (const LnvAndroidState_ *)p->be_state;
    out->multi_window = false;
    out->window_insets = (st != NULL && st->bridge != NULL && st->bridge->agdk != NULL);
    out->window_display_color = st != NULL && st->has_system;
    out->window_background = st != NULL && st->has_system;
    out->haptics = (st != NULL) ? st->has_vibrator : false;
    out->orientation = true;
    out->back_intercept = true;
    out->system_prefs = (st != NULL && st->bridge != NULL && st->bridge->activity != NULL);
}

static LnvResult lnv_and_window_get_insets(const LnvPlatform *p, const LnvPlatformWindow *w,
                                           LnvWindowInsets *out_insets)
{
    const LnvAndroidState_ *st = (const LnvAndroidState_ *)p->be_state;
    if (st == NULL || st->bridge == NULL) return LNV_ERR_PRECONDITION;
    if (st->bridge->agdk == NULL) return LNV_ERR_UNSUPPORTED;
    *out_insets = w->insets;
    return LNV_OK;
}

static LnvResult lnv_and_set_text_input_ex(LnvPlatform *p, LnvPlatformWindow *w,
                                           const LnvTextInputConfig *cfg)
{
    LnvAndroidState_ *st = (LnvAndroidState_ *)p->be_state;
    GameActivity *act;
    bool taken;
    LNV_UNUSED(w);
    if (st == NULL || st->bridge == NULL || st->bridge->activity == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_PRECONDITION, "lnv_platform_window_set_text_input_ex: no GameActivity");
    }
    if (st->bridge->agdk == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_set_text_input_ex: no AGDK callback table");
    }
    act = st->bridge->activity;
    if (!cfg->enabled) {
        lnv_mobile_text_close_(&st->text);
        lnv_mobile_past_forget_(&st->text_past);
        if (st->bridge->agdk != NULL && st->bridge->agdk->hide_soft_input != NULL) {
            st->bridge->agdk->hide_soft_input(act, GAMEACTIVITY_HIDE_SOFT_INPUT_IMPLICIT_ONLY);
        }
        return LNV_OK;
    }

    {
        uint32_t itype = 0u, action_id = 0u, opts = 0u;
        bool editor_info_changed;
        lnv_and_compute_ime_editor_info_((uint32_t)cfg->kind, (uint32_t)cfg->action,
                                         cfg->autocorrect, &itype, &action_id, &opts);
        editor_info_changed = !st->text.open || itype != st->ime_last_type ||
                              action_id != st->ime_last_action || opts != st->ime_last_opts;
        if (editor_info_changed &&
            st->bridge->agdk != NULL && st->bridge->agdk->set_ime_editor_info != NULL) {
            st->bridge->agdk->set_ime_editor_info(act, itype, action_id, opts);
        }
        st->ime_last_type = itype;
        st->ime_last_action = action_id;
        st->ime_last_opts = opts;

        /* Caret-only update on an active session with matching revision AND unchanged EditorInfo:
         * never call GameTextInput_setState or restartInput so composition is preserved (RFC-0025 §5.2). */
        if (!editor_info_changed && lnv_mobile_text_only_caret_(&st->text, cfg)) {
            LNV_LOG_DEBUGF(p->ctx, "platform",
                           "android_ime caret_only rev=%llu rect=(%.1f,%.1f,%.1f,%.1f)",
                           (unsigned long long)cfg->revision,
                           cfg->caret_dip.x, cfg->caret_dip.y, cfg->caret_dip.w, cfg->caret_dip.h);
            return LNV_OK;
        }
    }

    taken = lnv_mobile_text_has_(&st->text, cfg) || !lnv_and_take_back_text_(st);
    if (lnv_mobile_text_next_(&st->text, st->text_seq, taken, &st->text_past, cfg)) {
        LNV_LOG_DEBUGF(p->ctx, "platform",
                       "android_ime set_state rev=%llu len=%u sel=[%u,%u] rect=(%.1f,%.1f,%.1f,%.1f)",
                       (unsigned long long)st->text.revision, st->text.len, st->text.sel_start, st->text.sel_end,
                       cfg->caret_dip.x, cfg->caret_dip.y, cfg->caret_dip.w, cfg->caret_dip.h);
        lnv_and_push_text_(st);
    }
    if (!st->text.open) {
        st->text.open = true;
        if (st->bridge->agdk->show_soft_input != NULL) {
            st->bridge->agdk->show_soft_input(act, GAMEACTIVITY_SHOW_SOFT_INPUT_IMPLICIT);
        }
    }
    return LNV_OK;
}

static LnvResult lnv_and_set_text_input(LnvPlatform *p, LnvPlatformWindow *w, bool enabled, LnvRect caret)
{
    LnvTextInputConfig cfg = lnv_text_input_config_default();
    cfg.enabled = enabled;
    cfg.caret_dip = caret;
    return lnv_and_set_text_input_ex(p, w, &cfg);
}

static JNIEnv *lnv_and_jni_attach_(JavaVM *vm, bool *out_attached)
{
    JNIEnv *env = NULL;
    jint rc;
    *out_attached = false;
    if (vm == NULL) return NULL;
    rc = (*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6);
    if (rc == JNI_OK) return env;
    if (rc == JNI_EDETACHED && (*vm)->AttachCurrentThread(vm, &env, NULL) == JNI_OK) {
        *out_attached = true;
        return env;
    }
    return NULL;
}

static void lnv_and_jni_clear_exc_(JNIEnv *env)
{
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
    }
}

/* A float or an int that a method without arguments returns; 0 when anything goes wrong. */
static float lnv_and_jni_number_(JNIEnv *env, jobject of, const char *method, bool is_float)
{
    jclass cls = of != NULL ? (*env)->GetObjectClass(env, of) : NULL;
    jmethodID id = cls != NULL ? (*env)->GetMethodID(env, cls, method, is_float ? "()F" : "()I") : NULL;
    float v = 0.0f;
    if (id != NULL) v = is_float ? (*env)->CallFloatMethod(env, of, id) : (float)(*env)->CallIntMethod(env, of, id);
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        v = 0.0f;
    }
    if (cls != NULL) (*env)->DeleteLocalRef(env, cls);
    return v;
}

static jobject lnv_and_jni_object_(JNIEnv *env, jobject of, const char *method, const char *signature)
{
    jclass cls = of != NULL ? (*env)->GetObjectClass(env, of) : NULL;
    jmethodID id = cls != NULL ? (*env)->GetMethodID(env, cls, method, signature) : NULL;
    jobject v = id != NULL ? (*env)->CallObjectMethod(env, of, id) : NULL;
    if ((*env)->ExceptionCheck(env)) {
        (*env)->ExceptionClear(env);
        v = NULL;
    }
    if (cls != NULL) (*env)->DeleteLocalRef(env, cls);
    return v;
}

/* What the display does, and the fastest that it can do with as many pixels as it has now: another size is another mode, too. */
static void lnv_and_read_display_(LnvPlatform *p, LnvAndroidState_ *st, int64_t ts_ns)
{
    GameActivity *act = st->bridge->activity;
    bool attached = false;
    JNIEnv *env;
    jobject display, mode;
    jobjectArray modes;
    float w, h, best;
    jsize i, n;
    if (act == NULL || act->vm == NULL || act->javaGameActivity == NULL) return;
    env = lnv_and_jni_attach_(act->vm, &attached);
    if (env == NULL) return;
    if ((*env)->PushLocalFrame(env, 64) == 0) {
        display = lnv_and_jni_object_(env, lnv_and_jni_object_(env, act->javaGameActivity, "getWindowManager", "()Landroid/view/WindowManager;"),
                                      "getDefaultDisplay", "()Landroid/view/Display;");
        lnv_mobile_refresh_(p, &st->pace, lnv_and_jni_number_(env, display, "getRefreshRate", true), ts_ns);
        mode = lnv_and_jni_object_(env, display, "getMode", "()Landroid/view/Display$Mode;");
        w = lnv_and_jni_number_(env, mode, "getPhysicalWidth", false);
        h = lnv_and_jni_number_(env, mode, "getPhysicalHeight", false);
        best = lnv_and_jni_number_(env, mode, "getRefreshRate", true);
        modes = (jobjectArray)lnv_and_jni_object_(env, display, "getSupportedModes", "()[Landroid/view/Display$Mode;");
        n = modes != NULL ? (*env)->GetArrayLength(env, modes) : 0;
        for (i = 0; i < n; ++i) {
            jobject one = (*env)->GetObjectArrayElement(env, modes, i);
            if (lnv_and_jni_number_(env, one, "getPhysicalWidth", false) == w && lnv_and_jni_number_(env, one, "getPhysicalHeight", false) == h) {
                best = fmaxf(best, lnv_and_jni_number_(env, one, "getRefreshRate", true));
            }
            (*env)->DeleteLocalRef(env, one);
        }
        if (best >= 1.0f && best <= 1000.0f) st->pace.best_hz = best;
        (void)(*env)->PopLocalFrame(env, NULL);
    }
    lnv_and_jni_clear_exc_(env);
    if (attached) (*act->vm)->DetachCurrentThread(act->vm);
}

static void lnv_and_frame_drawn_(LnvPlatform *p, float limit)
{
    LnvAndroidState_ *st = (LnvAndroidState_ *)p->be_state;
    if (st == NULL) return;
    if (st->first_frame_pending) {
        st->first_frame_pending = false;
        lnv_and_first_frame_done_(p);
    }
    if (lnv_mobile_pace_frame_(&st->pace, limit, lnv_time_now_ns())) lnv_and_ask_rate_(st);
}

static bool lnv_and_probe_has_vibrator_(GameActivity *act)
{
    bool attached = false;
    bool has_vib_val = false;
    JNIEnv *env;
    jclass act_cls, vib_cls;
    jmethodID get_svc, has_vib;
    jstring svc_name;
    jobject vib;
    if (act == NULL || act->vm == NULL || act->javaGameActivity == NULL) return false;
    env = lnv_and_jni_attach_(act->vm, &attached);
    if (env == NULL) return false;
    act_cls = (*env)->GetObjectClass(env, act->javaGameActivity);
    svc_name = (*env)->NewStringUTF(env, "vibrator");
    get_svc = (act_cls != NULL) ? (*env)->GetMethodID(env, act_cls, "getSystemService",
                                                      "(Ljava/lang/String;)Ljava/lang/Object;") : NULL;
    vib = (get_svc != NULL && svc_name != NULL)
              ? (*env)->CallObjectMethod(env, act->javaGameActivity, get_svc, svc_name)
              : NULL;
    if ((*env)->ExceptionCheck(env)) { lnv_and_jni_clear_exc_(env); vib = NULL; }
    if (vib != NULL) {
        vib_cls = (*env)->GetObjectClass(env, vib);
        has_vib = (vib_cls != NULL) ? (*env)->GetMethodID(env, vib_cls, "hasVibrator", "()Z") : NULL;
        if (has_vib != NULL) {
            has_vib_val = ((*env)->CallBooleanMethod(env, vib, has_vib) != JNI_FALSE);
            if ((*env)->ExceptionCheck(env)) {
                lnv_and_jni_clear_exc_(env);
                has_vib_val = false;
            }
        }
        if (vib_cls != NULL) (*env)->DeleteLocalRef(env, vib_cls);
        (*env)->DeleteLocalRef(env, vib);
    }
    if (svc_name != NULL) (*env)->DeleteLocalRef(env, svc_name);
    if (act_cls != NULL) (*env)->DeleteLocalRef(env, act_cls);
    lnv_and_jni_clear_exc_(env);
    if (attached) (*act->vm)->DetachCurrentThread(act->vm);
    return has_vib_val;
}

static LnvResult lnv_and_set_preferred_orientation(LnvPlatform *p, LnvPlatformWindow *w,
                                                   LnvScreenOrientation orientation)
{
    LnvAndroidState_ *st = (LnvAndroidState_ *)p->be_state;
    GameActivity *act;
    bool attached = false;
    JNIEnv *env;
    jclass cls;
    jmethodID mid;
    jint j_ori = -1; /* SCREEN_ORIENTATION_UNSPECIFIED */
    LNV_UNUSED(w);
    if (st == NULL || st->bridge == NULL || st->bridge->activity == NULL) return LNV_ERR_PRECONDITION;
    act = st->bridge->activity;
    switch (orientation) {
    case LNV_ORIENTATION_UNSPECIFIED:      j_ori = -1; break;
    case LNV_ORIENTATION_PORTRAIT:         j_ori = 1;  break;
    case LNV_ORIENTATION_LANDSCAPE:        j_ori = 0;  break;
    case LNV_ORIENTATION_SENSOR_PORTRAIT:  j_ori = 7;  break;
    case LNV_ORIENTATION_SENSOR_LANDSCAPE: j_ori = 6;  break;
    default: return LNV_ERR_INVALID_ARGUMENT;
    }
    env = lnv_and_jni_attach_(act->vm, &attached);
    if (env == NULL) return lnv_platform_fail_(p, LNV_ERR_IO, "set_preferred_orientation: JNI attach failed");
    cls = (*env)->GetObjectClass(env, act->javaGameActivity);
    if (cls != NULL) {
        mid = (*env)->GetMethodID(env, cls, "setRequestedOrientation", "(I)V");
        if (mid != NULL) {
            (*env)->CallVoidMethod(env, act->javaGameActivity, mid, j_ori);
        }
        (*env)->DeleteLocalRef(env, cls);
    }
    if ((*env)->ExceptionCheck(env)) {
        lnv_and_jni_clear_exc_(env);
        if (attached) (*act->vm)->DetachCurrentThread(act->vm);
        return lnv_platform_fail_(p, LNV_ERR_IO, "set_preferred_orientation: Java exception");
    }
    if (attached) (*act->vm)->DetachCurrentThread(act->vm);
    return LNV_OK;
}

static LnvResult lnv_and_trigger_haptic(LnvPlatform *p, LnvPlatformWindow *w, LnvHapticKind kind)
{
    LnvAndroidState_ *st = (LnvAndroidState_ *)p->be_state;
    GameActivity *act;
    bool attached = false;
    JNIEnv *env;
    jclass act_cls, vib_cls, ve_cls;
    jmethodID get_svc, has_vib, create_one_shot, vibrate_eff;
    jstring svc_name;
    jobject vib, eff;
    jlong ms = 12;
    jint amp = 128;
    LnvResult res = LNV_ERR_UNSUPPORTED;
    LNV_UNUSED(w);
    if (st == NULL || st->bridge == NULL || st->bridge->activity == NULL) return LNV_ERR_PRECONDITION;
    if (!st->has_vibrator) return LNV_ERR_UNSUPPORTED;
    act = st->bridge->activity;
    switch (kind) {
    case LNV_HAPTIC_SELECTION: ms = 8;  amp = 80;  break;
    case LNV_HAPTIC_LIGHT:     ms = 12; amp = 100; break;
    case LNV_HAPTIC_MEDIUM:    ms = 20; amp = 170; break;
    case LNV_HAPTIC_HEAVY:     ms = 32; amp = 255; break;
    case LNV_HAPTIC_SUCCESS:   ms = 18; amp = 160; break;
    case LNV_HAPTIC_WARNING:   ms = 26; amp = 200; break;
    case LNV_HAPTIC_ERROR:     ms = 40; amp = 255; break;
    default: return LNV_ERR_INVALID_ARGUMENT;
    }
    env = lnv_and_jni_attach_(act->vm, &attached);
    if (env == NULL) return lnv_platform_fail_(p, LNV_ERR_IO, "trigger_haptic: JNI attach failed");
    act_cls = (*env)->GetObjectClass(env, act->javaGameActivity);
    svc_name = (*env)->NewStringUTF(env, "vibrator");
    get_svc = (act_cls != NULL) ? (*env)->GetMethodID(env, act_cls, "getSystemService",
                                                      "(Ljava/lang/String;)Ljava/lang/Object;") : NULL;
    vib = (get_svc != NULL && svc_name != NULL)
              ? (*env)->CallObjectMethod(env, act->javaGameActivity, get_svc, svc_name)
              : NULL;
    if ((*env)->ExceptionCheck(env)) { lnv_and_jni_clear_exc_(env); vib = NULL; }
    if (vib != NULL) {
        vib_cls = (*env)->GetObjectClass(env, vib);
        has_vib = (vib_cls != NULL) ? (*env)->GetMethodID(env, vib_cls, "hasVibrator", "()Z") : NULL;
        if (has_vib != NULL && (*env)->CallBooleanMethod(env, vib, has_vib)) {
            ve_cls = (*env)->FindClass(env, "android/os/VibrationEffect");
            if (ve_cls != NULL) {
                create_one_shot = (*env)->GetStaticMethodID(env, ve_cls, "createOneShot",
                                                            "(JI)Landroid/os/VibrationEffect;");
                vibrate_eff = (*env)->GetMethodID(env, vib_cls, "vibrate", "(Landroid/os/VibrationEffect;)V");
                if (create_one_shot != NULL && vibrate_eff != NULL) {
                    eff = (*env)->CallStaticObjectMethod(env, ve_cls, create_one_shot, ms, amp);
                    if (eff != NULL && !(*env)->ExceptionCheck(env)) {
                        (*env)->CallVoidMethod(env, vib, vibrate_eff, eff);
                        if (!(*env)->ExceptionCheck(env)) res = LNV_OK;
                        else lnv_and_jni_clear_exc_(env);
                        (*env)->DeleteLocalRef(env, eff);
                    } else {
                        lnv_and_jni_clear_exc_(env);
                    }
                }
                (*env)->DeleteLocalRef(env, ve_cls);
            }
        }
        if (vib_cls != NULL) (*env)->DeleteLocalRef(env, vib_cls);
        (*env)->DeleteLocalRef(env, vib);
    }
    if (svc_name != NULL) (*env)->DeleteLocalRef(env, svc_name);
    if (act_cls != NULL) (*env)->DeleteLocalRef(env, act_cls);
    lnv_and_jni_clear_exc_(env);
    if (attached) (*act->vm)->DetachCurrentThread(act->vm);
    return res;
}

static void lnv_and_pump(LnvPlatform *p, int64_t timeout_ns)
{
    LnvAndroidState_ *st = (LnvAndroidState_ *)p->be_state;
    if (st == NULL || st->bridge == NULL) return;
    lnv_and_drain_bridge_(p, st);
    if (!lnv_platform_queue_empty_(p)) return;

    /* For standalone LnvPlatform callers (no LnvApp), ack once the drained queue is completely empty. */
    if (!st->app_owns_acks && (st->has_surface_pending_ack || st->has_bg_pending_ack)) {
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
        const int64_t now_ns = lnv_time_now_ns();
        int64_t look_ns;
        if (lnv_mobile_pace_rest_(&st->pace, now_ns, &look_ns)) lnv_and_ask_rate_(st);
        if (look_ns != INT64_MAX && (timeout_ns < 0 || timeout_ns > look_ns - now_ns)) timeout_ns = look_ns - now_ns;
        if (lnv_mobile_owes_(&st->shell)) {
            const int64_t retry_ns = 10 * LNV_NS_PER_MS;
            if (timeout_ns < 0 || timeout_ns > retry_ns) timeout_ns = retry_ns;
        }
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
    LnvResult r;
    if (st == NULL || st->bridge == NULL) return LNV_ERR_PRECONDITION;
    r = lnv_mobile_can_open_(p, &st->shell, desc);
    if (r != LNV_OK) return r;
    pthread_mutex_lock(&st->bridge->mu);
    st->cur_nw = st->bridge->native_window;
    st->shell.pixel_w = st->bridge->pixel_w;
    st->shell.pixel_h = st->bridge->pixel_h;
    st->shell.scale = st->bridge->density > 0.0f ? st->bridge->density : 1.0f;
    pthread_mutex_unlock(&st->bridge->mu);

    lnv_mobile_attach_(p, &st->shell, w, lnv_time_now_ns());
    if (st->cur_nw != NULL) {
        w->surface.kind = LNV_NATIVE_SURFACE_ANDROID;
        w->surface.window = st->cur_nw;
    } else {
        memset(&w->surface, 0, sizeof(w->surface));
    }
    if (desc->background.a != 0u && st->has_system) {
        (void)lnv_and_window_set_background(p, w, desc->background);
    }
    return LNV_OK;
}

static LnvResult lnv_and_set_back_intercept(LnvPlatform *p, LnvPlatformWindow *w, bool intercept);

static void lnv_and_window_destroy(LnvPlatform *p, LnvPlatformWindow *w)
{
    LnvAndroidState_ *st = (LnvAndroidState_ *)p->be_state;
    if (st != NULL && st->shell.window == w) {
        (void)lnv_and_set_back_intercept(p, w, false);
        lnv_mobile_detach_(&st->shell);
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
    LnvAndroidState_ *st = (LnvAndroidState_ *)p->be_state;
    LNV_UNUSED(w);
    if (!show) return LNV_ERR_UNSUPPORTED; /* RFC-0025 §9: show=no-op OK, hide=UNSUPPORTED */
    if (st != NULL && st->first_frame_pending) {
        st->first_frame_pending = false;
        lnv_and_first_frame_done_(p);
    }
    return LNV_OK;
}

static bool lnv_and_load_back_helper_(JNIEnv *env, LnvAndroidState_ *st, GameActivity *act)
{
    jclass act_cls, loader_cls, local_cls;
    jmethodID get_loader, load_cls;
    jobject loader;
    jstring cls_name;
    static const JNINativeMethod k_back_methods[2] = {
        { "nativeOnBack", "(JIIFFF)V", (void *)(uintptr_t)lnv_and_back_native_on_back_ },
        { "nativeOnBackCallbackState", "(JZ)V", (void *)(uintptr_t)lnv_and_back_native_on_cb_state_ }
    };
    if (st->back_helper_cls != NULL) return true;
    /* Attached native pthreads only see the boot classloader in FindClass(); load app classes
     * via Activity.getClassLoader().loadClass(...) and cache a global ref. */
    act_cls = (*env)->GetObjectClass(env, act->javaGameActivity);
    if (act_cls == NULL || (*env)->ExceptionCheck(env)) {
        lnv_and_jni_clear_exc_(env);
        return false;
    }
    get_loader = (*env)->GetMethodID(env, act_cls, "getClassLoader", "()Ljava/lang/ClassLoader;");
    loader = (get_loader != NULL) ? (*env)->CallObjectMethod(env, act->javaGameActivity, get_loader) : NULL;
    (*env)->DeleteLocalRef(env, act_cls);
    if (loader == NULL || (*env)->ExceptionCheck(env)) {
        lnv_and_jni_clear_exc_(env);
        return false;
    }
    loader_cls = (*env)->GetObjectClass(env, loader);
    load_cls = (loader_cls != NULL) ? (*env)->GetMethodID(env, loader_cls, "loadClass",
                                                          "(Ljava/lang/String;)Ljava/lang/Class;")
                                    : NULL;
    cls_name = (*env)->NewStringUTF(env, "org.lunivect.platform.LnvBackHelper");
    local_cls = (load_cls != NULL && cls_name != NULL)
                    ? (jclass)(*env)->CallObjectMethod(env, loader, load_cls, cls_name)
                    : NULL;
    if (cls_name != NULL) (*env)->DeleteLocalRef(env, cls_name);
    if (loader_cls != NULL) (*env)->DeleteLocalRef(env, loader_cls);
    (*env)->DeleteLocalRef(env, loader);
    if (local_cls == NULL || (*env)->ExceptionCheck(env)) {
        lnv_and_jni_clear_exc_(env);
        __android_log_print(ANDROID_LOG_WARN, LNV_AND_LOG_TAG_,
                            "Failed to load org.lunivect.platform.LnvBackHelper via Activity ClassLoader");
        return false;
    }
    if ((*env)->RegisterNatives(env, local_cls, k_back_methods, 2) != 0 || (*env)->ExceptionCheck(env)) {
        lnv_and_jni_clear_exc_(env);
        __android_log_print(ANDROID_LOG_WARN, LNV_AND_LOG_TAG_,
                            "RegisterNatives failed for org.lunivect.platform.LnvBackHelper");
        (*env)->DeleteLocalRef(env, local_cls);
        return false;
    }
    st->back_helper_cls = (jclass)(*env)->NewGlobalRef(env, local_cls);
    (*env)->DeleteLocalRef(env, local_cls);
    if (st->back_helper_cls == NULL) return false;
    st->back_set_intercept = (*env)->GetStaticMethodID(env, st->back_helper_cls, "setIntercept",
                                                       "(Landroid/app/Activity;JZ)V");
    if ((*env)->ExceptionCheck(env)) { lnv_and_jni_clear_exc_(env); st->back_set_intercept = NULL; }
    st->back_move_to_back = (*env)->GetStaticMethodID(env, st->back_helper_cls, "moveTaskToBack",
                                                      "(Landroid/app/Activity;)V");
    if ((*env)->ExceptionCheck(env)) { lnv_and_jni_clear_exc_(env); st->back_move_to_back = NULL; }
    return true;
}

static LnvResult lnv_and_window_minimize(LnvPlatform *p, LnvPlatformWindow *w)
{
    LnvAndroidState_ *st = (LnvAndroidState_ *)p->be_state;
    GameActivity *act;
    bool attached = false;
    JNIEnv *env;
    LNV_UNUSED(w);
    if (st == NULL || st->bridge == NULL || st->bridge->activity == NULL) return LNV_ERR_PRECONDITION;
    act = st->bridge->activity;
    env = lnv_and_jni_attach_(act->vm, &attached);
    if (env == NULL) return lnv_platform_fail_(p, LNV_ERR_IO, "window_minimize: JNI attach failed");
    if (lnv_and_load_back_helper_(env, st, act) && st->back_move_to_back != NULL) {
        (*env)->CallStaticVoidMethod(env, st->back_helper_cls, st->back_move_to_back,
                                     act->javaGameActivity);
    } else {
        jclass act_cls = (*env)->GetObjectClass(env, act->javaGameActivity);
        if (act_cls != NULL) {
            jmethodID mid = (*env)->GetMethodID(env, act_cls, "moveTaskToBack", "(Z)Z");
            if (mid != NULL) {
                (void)(*env)->CallBooleanMethod(env, act->javaGameActivity, mid, JNI_TRUE);
            }
            (*env)->DeleteLocalRef(env, act_cls);
        }
    }
    lnv_and_jni_clear_exc_(env);
    if (attached) (*act->vm)->DetachCurrentThread(act->vm);
    return LNV_OK;
}

static LnvResult lnv_and_set_back_intercept(LnvPlatform *p, LnvPlatformWindow *w, bool intercept)
{
    LnvAndroidState_ *st = (LnvAndroidState_ *)p->be_state;
    GameActivity *act;
    bool attached = false;
    JNIEnv *env;
    uint64_t bid;
    LNV_UNUSED(w);
    if (st == NULL || st->bridge == NULL || st->bridge->activity == NULL) return LNV_ERR_PRECONDITION;
    act = st->bridge->activity;
    pthread_mutex_lock(&st->bridge->mu);
    st->bridge->back_intercept = intercept;
    bid = st->bridge->bridge_id;
    pthread_mutex_unlock(&st->bridge->mu);

    env = lnv_and_jni_attach_(act->vm, &attached);
    if (env == NULL) {
        pthread_mutex_lock(&st->bridge->mu);
        st->bridge->back_cb_registered = false;
        pthread_mutex_unlock(&st->bridge->mu);
        return LNV_OK; /* API 26-32 fallback already uses bridge->back_intercept */
    }
    if (lnv_and_load_back_helper_(env, st, act) && st->back_set_intercept != NULL) {
        LNV_LOG_DEBUGF(p->ctx, "platform", "android_back set_intercept=%d bid=%llu",
                       intercept ? 1 : 0, (unsigned long long)bid);
        (*env)->CallStaticVoidMethod(env, st->back_helper_cls, st->back_set_intercept,
                                     act->javaGameActivity, (jlong)bid,
                                     intercept ? JNI_TRUE : JNI_FALSE);
    } else {
        pthread_mutex_lock(&st->bridge->mu);
        st->bridge->back_cb_registered = false;
        pthread_mutex_unlock(&st->bridge->mu);
    }
    lnv_and_jni_clear_exc_(env);
    if (attached) (*act->vm)->DetachCurrentThread(act->vm);
    return LNV_OK;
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
    if (index != 0u || st == NULL) return LNV_ERR_INVALID_ARGUMENT;
    lnv_mobile_display_(&st->shell, "Android Primary", st->pace.now_hz > 0.0f ? st->pace.now_hz : 60.0f, out);
    return LNV_OK;
}

static LnvResult lnv_and_display_info_ex(LnvPlatform *p, uint32_t index, LnvDisplayInfoEx *out)
{
    LnvAndroidState_ *st = (LnvAndroidState_ *)p->be_state;
    if (index != 0u || st == NULL) return LNV_ERR_INVALID_ARGUMENT;
    lnv_mobile_display_ex_(&st->shell, st->pace.now_hz > 0.0f ? st->pace.now_hz : 60.0f, out);
    return LNV_OK;
}

static uint32_t lnv_and_window_display_id(const LnvPlatform *p, const LnvPlatformWindow *w)
{
    LNV_UNUSED(p); LNV_UNUSED(w);
    return 1u;
}

static LnvResult lnv_and_preferred_locales(LnvPlatform *p, LnvStrBuf *out_nul_separated, uint32_t *out_count)
{
    LnvAndroidState_ *st = (LnvAndroidState_ *)p->be_state;
    GameActivity *act;
    bool attached = false;
    JNIEnv *env;
    LnvResult r;
    if (out_count != NULL) *out_count = 0u;
    if (st == NULL || st->bridge == NULL || st->bridge->activity == NULL) return LNV_ERR_PRECONDITION;
    act = st->bridge->activity;
    if (act->vm == NULL) return LNV_ERR_UNSUPPORTED;
    env = lnv_and_jni_attach_(act->vm, &attached);
    if (env == NULL) return LNV_ERR_IO;
    r = lnv_locale_android_jni_(env, out_nul_separated, out_count);
    lnv_and_jni_clear_exc_(env);
    if (attached) (*act->vm)->DetachCurrentThread(act->vm);
    return r;
}

static LnvResult lnv_and_system_prefs(LnvPlatform *p, LnvSystemPrefs *out_prefs)
{
    LnvAndroidState_ *st = (LnvAndroidState_ *)p->be_state;
    GameActivity *act;
    bool attached = false;
    JNIEnv *env;
    LnvResult r;
    if (st == NULL || st->bridge == NULL || st->bridge->activity == NULL) return LNV_ERR_PRECONDITION;
    act = st->bridge->activity;
    if (act->vm == NULL || act->javaGameActivity == NULL) return LNV_OK;
    env = lnv_and_jni_attach_(act->vm, &attached);
    if (env == NULL) return LNV_ERR_IO;
    r = lnv_system_prefs_android_jni_(env, act->javaGameActivity, out_prefs);
    lnv_and_jni_clear_exc_(env);
    if (attached) (*act->vm)->DetachCurrentThread(act->vm);
    return r;
}

static LnvSystemTheme lnv_and_system_theme(LnvPlatform *p)
{
    LnvSystemPrefs prefs = lnv_system_prefs_default();
    if (lnv_and_system_prefs(p, &prefs) == LNV_OK) return prefs.theme;
    return LNV_THEME_UNKNOWN;
}

static void lnv_and_refresh_locale_and_prefs_(LnvPlatform *p, LnvAndroidState_ *st, int64_t ts_ns)
{
    LnvStrBuf names;
    uint32_t count = 0u;
    LnvSystemPrefs prefs = lnv_system_prefs_default();
    if (p == NULL || st == NULL) return;
    lnv_strbuf_init(&names, p->allocator);
    if (lnv_and_preferred_locales(p, &names, &count) == LNV_OK) lnv_mobile_locales_(p, &st->settings, &names, ts_ns);
    lnv_strbuf_destroy(&names);
    if (lnv_and_system_prefs(p, &prefs) == LNV_OK) {
        lnv_mobile_theme_(p, &st->shell, prefs.theme, ts_ns);
        lnv_mobile_prefs_(p, &st->settings, &prefs, ts_ns);
    }
}

static int64_t lnv_and_now_ns(const LnvPlatform *p)
{
    LNV_UNUSED(p);
    return lnv_time_now_ns();
}

/* There is no pointer to change; a mouse that is connected keeps the one of the system. */
static LnvResult lnv_and_window_set_cursor(LnvPlatform *p, LnvPlatformWindow *w, LnvSystemCursor cursor)
{
    LNV_UNUSED(p);
    LNV_UNUSED(w);
    LNV_UNUSED(cursor);
    return LNV_OK;
}

jobject lnv_and_activity_(LnvPlatform *p, uint64_t *out_bridge)
{
    const LnvAndroidState_ *st = (const LnvAndroidState_ *)p->be_state;
    if (st == NULL || st->bridge == NULL || st->bridge->activity == NULL) return NULL;
    if (out_bridge != NULL) *out_bridge = st->bridge->bridge_id;
    return st->bridge->activity->javaGameActivity;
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
    lnv_and_window_set_fullscreen,
    lnv_and_set_text_input,      /* window_set_text_input (GameTextInput) */
    lnv_and_window_set_cursor,
    lnv_and_clipboard_set_text,
    lnv_and_clipboard_get_text,
    lnv_and_show_file_dialog,
    lnv_and_display_count,
    lnv_and_display_info,
    lnv_and_system_theme,
    NULL,                        /* window_set_hit_test */
    lnv_and_open_url,
    lnv_and_window_minimize,     /* window_minimize (moveTaskToBack) */
    NULL,                        /* window_maximize */
    lnv_and_window_restore,
    lnv_and_window_is_maximized,
    NULL,                        /* window_set_a11y_get_object */
    lnv_and_caps_ex,             /* caps_ex (RFC-0025 §2.1) */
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
    lnv_and_clipboard_set_data,
    lnv_and_clipboard_get_data,
    lnv_and_clipboard_has_format,
    lnv_and_clipboard_list_formats,
    lnv_and_clipboard_clear,
    NULL,                        /* window_get_borders_dip */
    NULL,                        /* native_display */
    lnv_and_preferred_locales,   /* preferred_locales (RFC-0026 §6.1 / RFC-0025 Part 3) */
    lnv_and_system_prefs,        /* system_prefs (RFC-0026 §6.1 / RFC-0025 Part 3) */
    NULL, NULL, NULL, NULL, NULL,/* tray */
    NULL, NULL, NULL,            /* outgoing drag-and-drop */
    lnv_and_window_get_insets,
    lnv_and_set_text_input_ex,
    lnv_and_set_preferred_orientation,
    lnv_and_trigger_haptic,
    lnv_and_set_back_intercept,
    NULL, NULL, NULL,            /* app menu */
    NULL,                        /* window_raise: an application cannot come to the front by itself, as on iOS */
    lnv_and_set_keep_awake,
    NULL,                        /* window_set_click_through */
    NULL,                        /* window_set_opacity */
    lnv_and_window_set_background,
    NULL,                        /* window_set_material */
    NULL,                        /* window_display_color: in window_color.c */
    lnv_and_window_request_headroom,
    lnv_and_file_open,
    lnv_and_file_name,
    lnv_and_file_token,
    lnv_and_set_audio_session,
    true,                        /* display_color_live */
    lnv_and_frame_drawn_,
    true                         /* file_paths */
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
    st->first_frame_pending = true;
    st->has_vibrator = lnv_and_probe_has_vibrator_(act);
    pthread_mutex_lock(&br->mu);
    if (t_lnv_android_agdk_override_) {
        if (t_lnv_android_has_agdk_ops_) {
            br->agdk_buf = t_lnv_android_agdk_ops_buf_;
            br->agdk = &br->agdk_buf;
        } else {
            memset(&br->agdk_buf, 0, sizeof(br->agdk_buf));
            br->agdk = NULL;
        }
    }
    st->cur_nw = br->native_window;
    st->shell.os = "Android";
    st->shell.pixel_w = br->pixel_w;
    st->shell.pixel_h = br->pixel_h;
    st->shell.scale = br->density > 0.0f ? br->density : 1.0f;
    st->shell.backgrounded = br->backgrounded;
    br->attached_platform = p;
    br->platform_attached = true;
    br->platform_detached = false;
    pthread_mutex_unlock(&br->mu);

    p->be = &k_lnv_android_be_;
    p->be_state = st;
    lnv_mobile_settings_init_(&st->settings, p->allocator);
    lnv_and_read_display_(p, st, lnv_time_now_ns());
    lnv_and_refresh_locale_and_prefs_(p, st, lnv_time_now_ns());
    if (act->vm != NULL && act->javaGameActivity != NULL && lnv_android_set_java(act->vm, act->javaGameActivity) == LNV_OK) {
        st->has_system = lnv_and_system_begin_(p);
    }
    return LNV_OK;
}

LnvResult lnv_platform_android_attach_activity_ex(void *game_activity, const LnvAndroidAgdkOps *ops)
{
    if (ops != NULL && lnv_and_validate_agdk_ops_(ops) != LNV_OK) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    t_lnv_android_activity_ = (GameActivity *)game_activity;
    if (game_activity == NULL) {
        t_lnv_android_agdk_override_ = false;
        t_lnv_android_has_agdk_ops_ = false;
        memset(&t_lnv_android_agdk_ops_buf_, 0, sizeof(t_lnv_android_agdk_ops_buf_));
    } else {
        t_lnv_android_agdk_override_ = true;
        if (ops != NULL) {
            memset(&t_lnv_android_agdk_ops_buf_, 0, sizeof(t_lnv_android_agdk_ops_buf_));
            memcpy(&t_lnv_android_agdk_ops_buf_, ops, sizeof(LnvAndroidAgdkOps));
            t_lnv_android_agdk_ops_buf_.size = (uint32_t)sizeof(LnvAndroidAgdkOps);
            t_lnv_android_has_agdk_ops_ = true;
        } else {
            memset(&t_lnv_android_agdk_ops_buf_, 0, sizeof(t_lnv_android_agdk_ops_buf_));
            t_lnv_android_has_agdk_ops_ = false;
        }
    }
    return LNV_OK;
}

LnvResult lnv_platform_android_attach_activity(void *game_activity)
{
    return lnv_platform_android_attach_activity_ex(game_activity, NULL);
}

LnvResult lnv_android_cache_dir_(LnvPlatform *platform, LnvStrBuf *out)
{
    LnvAndroidState_ *st;
    GameActivity *act;
    bool attached = false;
    JNIEnv *env;
    jclass act_cls, file_cls;
    jmethodID get_dir, get_path;
    jobject dir;
    jstring text;
    LnvResult r = LNV_ERR_IO;
    if (lnv_context_check_thread(platform->ctx) != LNV_OK) return LNV_ERR_WRONG_THREAD;
    if (platform->kind != LNV_PLATFORM_BACKEND_ANDROID || platform->be_state == NULL) return LNV_ERR_PRECONDITION;
    st = (LnvAndroidState_ *)platform->be_state;
    if (st->bridge == NULL || st->bridge->activity == NULL) return LNV_ERR_PRECONDITION;
    act = st->bridge->activity;
    env = lnv_and_jni_attach_(act->vm, &attached);
    if (env == NULL) return LNV_ERR_IO;
    act_cls = (*env)->GetObjectClass(env, act->javaGameActivity);
    get_dir = act_cls != NULL ? (*env)->GetMethodID(env, act_cls, "getCacheDir", "()Ljava/io/File;") : NULL;
    dir = get_dir != NULL ? (*env)->CallObjectMethod(env, act->javaGameActivity, get_dir) : NULL;
    lnv_and_jni_clear_exc_(env);
    file_cls = dir != NULL ? (*env)->GetObjectClass(env, dir) : NULL;
    get_path = file_cls != NULL ? (*env)->GetMethodID(env, file_cls, "getAbsolutePath", "()Ljava/lang/String;") : NULL;
    text = get_path != NULL ? (jstring)(*env)->CallObjectMethod(env, dir, get_path) : NULL;
    lnv_and_jni_clear_exc_(env);
    if (text != NULL) {
        const char *const path = (*env)->GetStringUTFChars(env, text, NULL);
        r = path != NULL ? lnv_strbuf_append_cstr(out, path) : LNV_ERR_OUT_OF_MEMORY;
        if (path != NULL) (*env)->ReleaseStringUTFChars(env, text, path);
        (*env)->DeleteLocalRef(env, text);
    }
    if (file_cls != NULL) (*env)->DeleteLocalRef(env, file_cls);
    if (dir != NULL) (*env)->DeleteLocalRef(env, dir);
    if (act_cls != NULL) (*env)->DeleteLocalRef(env, act_cls);
    lnv_and_jni_clear_exc_(env);
    if (attached) (*act->vm)->DetachCurrentThread(act->vm);
    return r;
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

void *lnv_android_jni_enter_(LnvPlatform *p, void **out_activity, bool *out_attached)
{
    const LnvAndroidState_ *st = p->be == &k_lnv_android_be_ ? (const LnvAndroidState_ *)p->be_state : NULL;
    JNIEnv *env;
    if (st == NULL || st->bridge == NULL || st->bridge->activity == NULL) return NULL;
    env = lnv_and_jni_attach_(st->bridge->activity->vm, out_attached);
    if (env != NULL) *out_activity = st->bridge->activity->javaGameActivity;
    return env;
}

void lnv_android_jni_leave_(LnvPlatform *p, bool attached)
{
    const LnvAndroidState_ *st = (const LnvAndroidState_ *)p->be_state;
    JavaVM *vm = st->bridge->activity->vm;
    if (attached) (*vm)->DetachCurrentThread(vm);
}

#else /* !LNV_PLATFORM_HAS_ANDROID */

#if defined(__ANDROID__)
void *lnv_android_jni_enter_(LnvPlatform *p, void **out_activity, bool *out_attached)
{
    LNV_UNUSED(p);
    LNV_UNUSED(out_activity);
    LNV_UNUSED(out_attached);
    return NULL;
}

void lnv_android_jni_leave_(LnvPlatform *p, bool attached)
{
    LNV_UNUSED(p);
    LNV_UNUSED(attached);
}

/* Android without the AGDK (the single file of everything): no activity, so nothing of android_system.c is ever asked. */
jobject lnv_and_activity_(LnvPlatform *p, uint64_t *out_bridge)
{
    LNV_UNUSED(p);
    if (out_bridge != NULL) *out_bridge = 0u;
    return NULL;
}

void lnv_and_post_(uint64_t bridge, int32_t what, int32_t value, const void *text, size_t size)
{
    LNV_UNUSED(bridge);
    LNV_UNUSED(what);
    LNV_UNUSED(value);
    LNV_UNUSED(text);
    LNV_UNUSED(size);
}
#endif

void lnv_platform_android_set_app_owns_acks_(LnvPlatform *p, bool app_owns)
{
    LNV_UNUSED(p);
    LNV_UNUSED(app_owns);
}

void lnv_platform_android_ack_sync_(LnvPlatform *p, uint32_t event_type)
{
    LNV_UNUSED(p);
    LNV_UNUSED(event_type);
}

LnvResult lnv_platform_android_attach_activity_ex(void *game_activity, const LnvAndroidAgdkOps *ops)
{
    LNV_UNUSED(game_activity);
    if (ops != NULL && lnv_and_validate_agdk_ops_(ops) != LNV_OK) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    return LNV_ERR_UNSUPPORTED;
}

LnvResult lnv_platform_android_attach_activity(void *game_activity)
{
    return lnv_platform_android_attach_activity_ex(game_activity, NULL);
}

LnvResult lnv_platform_android_app_data_dir(LnvPlatform *platform, char *buf, size_t cap, size_t *out_len)
{
    LNV_UNUSED(platform);
    LNV_UNUSED(buf);
    LNV_UNUSED(cap);
    if (out_len != NULL) *out_len = 0u;
    return LNV_ERR_UNSUPPORTED;
}

#  if defined(LNV_PLATFORM_ANDROID)
LnvResult lnv_android_cache_dir_(LnvPlatform *platform, LnvStrBuf *out)
{
    LNV_UNUSED(platform);
    LNV_UNUSED(out);
    return LNV_ERR_UNSUPPORTED;
}
#  endif

LnvResult lnv_platform_android_entry_start(void *game_activity,
                                           const void *saved_state,
                                           size_t saved_state_size,
                                           const LnvAndroidAgdkOps *ops,
                                           void (*main_fn)(void *game_activity,
                                                           const void *saved_state,
                                                           size_t saved_state_size))
{
    LNV_UNUSED(game_activity);
    LNV_UNUSED(saved_state);
    LNV_UNUSED(saved_state_size);
    LNV_UNUSED(main_fn);
    if (lnv_and_validate_agdk_ops_(ops) != LNV_OK) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    return LNV_ERR_UNSUPPORTED;
}

#endif /* LNV_PLATFORM_HAS_ANDROID */
