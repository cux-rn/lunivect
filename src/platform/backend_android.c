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
#include "folders_internal.h"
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

/* ==== Pure-C GameTextInput codec & mirror diff helpers (testable on all hosts) ================= */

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

uint32_t lnv_and_utf16_to_utf8_offset_(const char *utf8, size_t utf8_len, int32_t utf16_idx)
{
    const unsigned char *s = (const unsigned char *)utf8;
    size_t i = 0u;
    int32_t u16 = 0;
    if (utf8 == NULL || utf8_len == 0u || utf16_idx <= 0) return 0u;
    while (i < utf8_len && u16 < utf16_idx) {
        size_t prev = i;
        uint32_t cp = lnv_and_decode_utf8_cp_(s, utf8_len, &i);
        int32_t units = (cp > 0xFFFFu) ? 2 : 1;
        if (u16 + units > utf16_idx) return (uint32_t)prev; /* Never split a surrogate pair. */
        u16 += units;
    }
    return (uint32_t)i;
}

int32_t lnv_and_utf8_to_utf16_offset_(const char *utf8, size_t utf8_len, uint32_t utf8_off)
{
    const unsigned char *s = (const unsigned char *)utf8;
    size_t limit = (utf8_off < utf8_len) ? (size_t)utf8_off : utf8_len;
    size_t i = 0u;
    int32_t u16 = 0;
    if (utf8 == NULL || limit == 0u) return 0;
    while (i < limit) {
        uint32_t cp = lnv_and_decode_utf8_cp_(s, limit, &i);
        u16 += (cp > 0xFFFFu) ? 2 : 1;
    }
    return u16;
}

void lnv_and_diff_mirror_(const char *old_utf8, size_t old_len,
                          const char *new_utf8, size_t new_len,
                          uint32_t *out_replace_start, uint32_t *out_replace_end,
                          const char **out_ins_ptr, size_t *out_ins_len)
{
    const unsigned char *o = (const unsigned char *)(old_utf8 != NULL ? old_utf8 : "");
    const unsigned char *n = (const unsigned char *)(new_utf8 != NULL ? new_utf8 : "");
    size_t min_len = old_len < new_len ? old_len : new_len;
    size_t pre = 0u;
    size_t suf = 0u;
    size_t max_suf;

    while (pre < min_len && o[pre] == n[pre]) pre++;
    while (pre > 0u && pre < old_len && lnv_and_is_utf8_cont_(o[pre])) pre--;
    while (pre > 0u && pre < new_len && lnv_and_is_utf8_cont_(n[pre])) pre--;

    max_suf = min_len - pre;
    while (suf < max_suf && o[old_len - 1u - suf] == n[new_len - 1u - suf]) suf++;
    while (suf > 0u && lnv_and_is_utf8_cont_(o[old_len - suf])) suf--;
    while (suf > 0u && lnv_and_is_utf8_cont_(n[new_len - suf])) suf--;

    *out_replace_start = (uint32_t)pre;
    *out_replace_end = (uint32_t)(old_len - suf);
    *out_ins_ptr = (new_utf8 != NULL) ? (new_utf8 + pre) : "";
    *out_ins_len = new_len - pre - suf;
}

bool lnv_and_ime_mirror_diff_checked_(const char *old_utf8, size_t old_len,
                                      const char *new_mutf8, size_t new_mutf8_len,
                                      bool input_truncated,
                                      char *out_new_utf8, size_t new_utf8_cap,
                                      size_t *out_new_len,
                                      uint32_t *out_replace_start, uint32_t *out_replace_end,
                                      const char **out_ins_ptr, size_t *out_ins_len)
{
    size_t new_len = 0u;
    if (out_new_len != NULL) *out_new_len = 0u;
    if (out_replace_start != NULL) *out_replace_start = 0u;
    if (out_replace_end != NULL) *out_replace_end = 0u;
    if (out_ins_ptr != NULL) *out_ins_ptr = "";
    if (out_ins_len != NULL) *out_ins_len = 0u;
    if (input_truncated) return false;
    if (!lnv_and_mutf8_to_utf8_checked_(new_mutf8 != NULL ? new_mutf8 : "", new_mutf8_len,
                                        out_new_utf8, new_utf8_cap, &new_len)) {
        return false;
    }
    if (out_new_len != NULL) *out_new_len = new_len;
    lnv_and_diff_mirror_(old_utf8, old_len, out_new_utf8, new_len,
                         out_replace_start, out_replace_end, out_ins_ptr, out_ins_len);
    return true;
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

#include <android/configuration.h>
#include <android/input.h>
#include <android/keycodes.h>
#include <android/log.h>
#include <android/native_window.h>
#include <errno.h>
#include <game-activity/GameActivity.h>
#include <jni.h>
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
    LNV_AND_MSG_INSETS_,
    LNV_AND_MSG_TEXT_INPUT_,
    LNV_AND_MSG_TRIM_MEMORY_,
    LNV_AND_MSG_TERMINATING_,
    LNV_AND_MSG_POINTER_,
    LNV_AND_MSG_KEY_,
    LNV_AND_MSG_BACK_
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
    char *ime_mutf8;        /* malloc-owned for LNV_AND_MSG_TEXT_INPUT_ */
    uint32_t ime_mutf8_len;
    bool ime_truncated;     /* true when Java text exceeded LNV_AND_IME_MAX_MUTF8_BYTES_ */
    int32_t ime_sel_start;  /* UTF-16 code units from GameTextInput */
    int32_t ime_sel_end;
    int32_t ime_comp_start;
    int32_t ime_comp_end;
    bool flag;
} LnvAndMsg_;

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
    bool app_owns_acks;             /* true when owned by LnvApp (disables pump fallback acks) */
    bool has_surface_pending_ack;
    uint64_t pending_surface_seq;
    uint64_t delivered_surface_seq;
    bool requeue_surface_destroyed;
    uint32_t requeue_surface_wid;
    int64_t requeue_surface_ts;
    bool requeue_surface_logged;
    bool has_bg_pending_ack;
    uint64_t pending_bg_seq;
    uint64_t delivered_bg_seq;
    bool requeue_will_bg;
    bool requeue_did_bg;
    int64_t requeue_bg_ts;
    bool requeue_bg_logged;
    bool window_focused_state;      /* deduplicates onResume/onPause vs onWindowFocusChanged */
    bool has_vibrator;              /* probed once via JNI at init for caps_ex.haptics */
    bool insets_emitted;            /* avoids duplicate initial INSETS_CHANGED events */
    bool ime_active;
    bool ime_has_state;
    bool ime_mirror_mode;           /* true iff session opened via set_text_input_ex with mirror_utf8 != NULL */
    LnvRect ime_caret_dip;
    uint32_t ime_last_type;
    uint32_t ime_last_action;
    uint32_t ime_last_opts;
    uint32_t ime_sel_start;
    uint32_t ime_sel_end;
    int32_t ime_comp_start;
    int32_t ime_comp_end;
    uint64_t ime_revision;
    char ime_mirror[LNV_AND_IME_RECV_MAX_BYTES_ + 1u];
    uint32_t ime_mirror_len;
    bool ime_had_composition;
    LnvSystemPrefs last_prefs;
    bool has_last_prefs;
    LnvStrBuf last_locales;
    bool has_last_locales;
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
    pthread_mutex_lock(&br->mu);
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
            /* GameActivity.java passes MotionEvent.getEventTime() in milliseconds (uptimeMillis),
             * not CLOCK_MONOTONIC nanoseconds; KeyEvent uses uptimeMillis*1e6 which still diverges
             * from CLOCK_MONOTONIC across deep sleep. Use lnv_time_now_ns() so deadlines like UI
             * long-press match ui->frame.time_ns. */
            m.ts_ns = lnv_time_now_ns();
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
            /* GameActivity.java passes MotionEvent.getEventTime() in milliseconds (uptimeMillis),
             * not CLOCK_MONOTONIC nanoseconds; KeyEvent uses uptimeMillis*1e6 which still diverges
             * from CLOCK_MONOTONIC across deep sleep. Use lnv_time_now_ns() so deadlines like UI
             * long-press match ui->frame.time_ns. */
            m.ts_ns = lnv_time_now_ns();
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
    while (br->count > 0u) {
        free(br->ring[br->head].ime_mutf8);
        br->ring[br->head].ime_mutf8 = NULL;
        br->head = (br->head + 1u) % LNV_AND_RING_CAP_;
        br->count--;
    }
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

    if (saved_state != NULL && saved_state_size > 0u) {
        br->saved_state = malloc(saved_state_size);
        if (br->saved_state == NULL) {
            pthread_cond_destroy(&br->ack_cond);
            pthread_mutex_destroy(&br->mu);
            free(br);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memcpy(br->saved_state, saved_state, saved_state_size);
        br->saved_state_size = saved_state_size;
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
    br->callbacks.onWindowInsetsChanged = lnv_and_cb_insets_changed_;
    br->callbacks.onTextInputEvent = lnv_and_cb_text_input_;
    br->callbacks.onTrimMemory = lnv_and_cb_trim_memory_;
    br->callbacks.onTouchEvent = lnv_and_cb_touch_;
    br->callbacks.onKeyDown = lnv_and_cb_key_down_;
    br->callbacks.onKeyUp = lnv_and_cb_key_up_;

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
    free(br->saved_state);
    pthread_cond_destroy(&br->ack_cond);
    pthread_mutex_destroy(&br->mu);
    free(br);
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

static void lnv_and_emit_focus_(LnvPlatform *p, LnvAndroidState_ *st, uint32_t wid, int64_t ts_ns, bool focused)
{
    LnvEvent ev;
    if (st->window == NULL || st->window_focused_state == focused) return;
    st->window_focused_state = focused;
    memset(&ev, 0, sizeof(ev));
    ev.window_id = wid;
    ev.timestamp_ns = ts_ns;
    ev.type = focused ? LNV_EVENT_WINDOW_FOCUS_GAINED : LNV_EVENT_WINDOW_FOCUS_LOST;
    (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
}

static float lnv_and_px_to_dip_(int32_t px, float scale)
{
    float v;
    if (px <= 0) return 0.0f;
    v = (float)px / (scale > 0.0f ? scale : 1.0f);
    return (isfinite(v) && v > 0.0f) ? v : 0.0f;
}

static void lnv_and_update_insets_(LnvPlatform *p, LnvAndroidState_ *st, int64_t ts_ns, bool force_emit)
{
    GameActivity *act;
    int32_t sb[4] = {0, 0, 0, 0}, cut[4] = {0, 0, 0, 0}, ime[4] = {0, 0, 0, 0}, gest[4] = {0, 0, 0, 0};
    LnvWindowInsets next;
    float sc;
    bool changed;
    if (st->window == NULL || st->bridge == NULL || st->bridge->activity == NULL) return;
    if (st->bridge->agdk == NULL || st->bridge->agdk->get_window_insets == NULL) return;
    act = st->bridge->activity;
    st->bridge->agdk->get_window_insets(act, GAMECOMMON_INSETS_TYPE_SYSTEM_BARS, sb);
    st->bridge->agdk->get_window_insets(act, GAMECOMMON_INSETS_TYPE_DISPLAY_CUTOUT, cut);
    st->bridge->agdk->get_window_insets(act, GAMECOMMON_INSETS_TYPE_IME, ime);
    st->bridge->agdk->get_window_insets(act, GAMECOMMON_INSETS_TYPE_SYSTEM_GESTURES, gest);

    sc = st->scale > 0.0f ? st->scale : 1.0f;
    next = lnv_window_insets_default();
    next.safe_left = lnv_and_px_to_dip_(sb[0] > cut[0] ? sb[0] : cut[0], sc);
    next.safe_top = lnv_and_px_to_dip_(sb[1] > cut[1] ? sb[1] : cut[1], sc);
    next.safe_right = lnv_and_px_to_dip_(sb[2] > cut[2] ? sb[2] : cut[2], sc);
    next.safe_bottom = lnv_and_px_to_dip_(sb[3] > cut[3] ? sb[3] : cut[3], sc);
    next.ime_left = lnv_and_px_to_dip_(ime[0], sc);
    next.ime_top = lnv_and_px_to_dip_(ime[1], sc);
    next.ime_right = lnv_and_px_to_dip_(ime[2], sc);
    next.ime_bottom = lnv_and_px_to_dip_(ime[3], sc);
    next.gesture_left = lnv_and_px_to_dip_(gest[0], sc);
    next.gesture_right = lnv_and_px_to_dip_(gest[2], sc);
    next.gesture_bottom = lnv_and_px_to_dip_(gest[3], sc);
    next.ime_visible = (st->bridge->agdk != NULL && st->bridge->agdk->is_soft_keyboard_visible != NULL &&
                        st->bridge->agdk->is_soft_keyboard_visible(act)) ||
                       next.ime_bottom > 0.0f || next.ime_top > 0.0f ||
                       next.ime_left > 0.0f || next.ime_right > 0.0f;

    changed = (memcmp(&st->window->insets, &next, sizeof(next)) != 0);
    st->window->insets = next;
    if (changed || (force_emit && !st->insets_emitted)) {
        LnvEvent ev;
        st->insets_emitted = true;
        memset(&ev, 0, sizeof(ev));
        ev.window_id = st->window->id;
        ev.timestamp_ns = ts_ns;
        ev.type = LNV_EVENT_INSETS_CHANGED;
        (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
    }
}

static void lnv_and_reset_ime_to_mirror_(LnvAndroidState_ *st)
{
    char mutf8[LNV_AND_IME_MAX_MUTF8_BYTES_ + 1u];
    size_t mlen;
    int32_t sel_s, sel_e, comp_s, comp_e;
    if (st == NULL || !st->ime_has_state || st->bridge == NULL ||
        st->bridge->activity == NULL || st->bridge->agdk == NULL ||
        st->bridge->agdk->set_text_input_state == NULL) {
        return;
    }
    mlen = lnv_and_utf8_to_mutf8_(st->ime_mirror, st->ime_mirror_len, mutf8, sizeof(mutf8));
    sel_s = lnv_and_utf8_to_utf16_offset_(st->ime_mirror, st->ime_mirror_len, st->ime_sel_start);
    sel_e = lnv_and_utf8_to_utf16_offset_(st->ime_mirror, st->ime_mirror_len, st->ime_sel_end);
    if (st->ime_comp_start >= 0 && st->ime_comp_end >= st->ime_comp_start) {
        comp_s = lnv_and_utf8_to_utf16_offset_(st->ime_mirror, st->ime_mirror_len, (uint32_t)st->ime_comp_start);
        comp_e = lnv_and_utf8_to_utf16_offset_(st->ime_mirror, st->ime_mirror_len, (uint32_t)st->ime_comp_end);
    } else {
        comp_s = SPAN_UNDEFINED;
        comp_e = SPAN_UNDEFINED;
    }
    st->bridge->agdk->set_text_input_state(st->bridge->activity, mutf8, (int32_t)mlen,
                                           sel_s, sel_e, comp_s, comp_e);
}

static void lnv_and_handle_text_input_(LnvPlatform *p, LnvAndroidState_ *st, const LnvAndMsg_ *m)
{
    char new_utf8[LNV_AND_IME_RECV_MAX_BYTES_ + 1u];
    size_t new_len = 0u;
    bool stop_stale = false;
    uint32_t sel_s, sel_e, rep_s = 0u, rep_e = 0u;
    int32_t comp_s = -1, comp_e = -1;
    const char *ins_ptr = "";
    size_t ins_len = 0u;
    char ins_buf[LNV_AND_IME_RECV_MAX_BYTES_ + 1u];
    LnvEvent ev;

    if (st->window == NULL || !lnv_platform_ime_accept_backend_event_(p, st->window, m->ts_ns, &stop_stale)) {
        if (stop_stale && st->bridge != NULL && st->bridge->activity != NULL &&
            st->bridge->agdk != NULL && st->bridge->agdk->hide_soft_input != NULL) {
            st->bridge->agdk->hide_soft_input(st->bridge->activity, GAMEACTIVITY_HIDE_SOFT_INPUT_IMPLICIT_ONLY);
        }
        return;
    }
    if (!lnv_and_ime_mirror_diff_checked_(st->ime_mirror, st->ime_mirror_len,
                                          m->ime_mutf8 != NULL ? m->ime_mutf8 : "", m->ime_mutf8_len,
                                          m->ime_truncated,
                                          new_utf8, sizeof(new_utf8), &new_len,
                                          &rep_s, &rep_e, &ins_ptr, &ins_len) ||
        ins_len > LNV_AND_IME_RECV_MAX_BYTES_) {
        /* Input exceeded receive capacity: discard without diffing and restore Java mirror. */
        LNV_LOG_WARNF(p->ctx, "platform",
                      "android_ime input overflow (mutf8_len=%u truncated=%d); resetting mirror",
                      m->ime_mutf8_len, m->ime_truncated ? 1 : 0);
        lnv_and_reset_ime_to_mirror_(st);
        return;
    }
    sel_s = lnv_and_utf16_to_utf8_offset_(new_utf8, new_len, m->ime_sel_start);
    sel_e = lnv_and_utf16_to_utf8_offset_(new_utf8, new_len, m->ime_sel_end);
    if (sel_s > sel_e) {
        uint32_t t = sel_s; sel_s = sel_e; sel_e = t;
    }
    if (m->ime_comp_start >= 0 && m->ime_comp_end >= m->ime_comp_start) {
        comp_s = (int32_t)lnv_and_utf16_to_utf8_offset_(new_utf8, new_len, m->ime_comp_start);
        comp_e = (int32_t)lnv_and_utf16_to_utf8_offset_(new_utf8, new_len, m->ime_comp_end);
    }
    if (st->ime_has_state && rep_s == rep_e && ins_len == 0u &&
        sel_s == st->ime_sel_start && sel_e == st->ime_sel_end &&
        comp_s == st->ime_comp_start && comp_e == st->ime_comp_end) {
        return;
    }
    if (ins_len > 0u) memcpy(ins_buf, ins_ptr, ins_len);
    ins_buf[ins_len] = '\0';

    /* Apply edit to platform-side mirror keeping the same revision (RFC-0025 §5.2). */
    memcpy(st->ime_mirror, new_utf8, new_len + 1u);
    st->ime_mirror_len = (uint32_t)new_len;
    st->ime_has_state = true;
    st->ime_sel_start = sel_s;
    st->ime_sel_end = sel_e;
    st->ime_comp_start = comp_s;
    st->ime_comp_end = comp_e;

    if (st->ime_mirror_mode) {
        /* Mirror session (set_text_input_ex with mirror_utf8 != NULL): emit ONLY TEXT_REPLACE (RFC-0025 §5.2). */
        memset(&ev, 0, sizeof(ev));
        ev.window_id = st->window->id;
        ev.timestamp_ns = m->ts_ns;
        ev.type = LNV_EVENT_TEXT_REPLACE;
        ev.u.text_replace.revision = st->ime_revision;
        ev.u.text_replace.replace_start = rep_s;
        ev.u.text_replace.replace_end = rep_e;
        ev.u.text_replace.selection_start = sel_s;
        ev.u.text_replace.selection_end = sel_e;
        ev.u.text_replace.composing_start = comp_s;
        ev.u.text_replace.composing_end = comp_e;
        {
            const char *str = ins_buf;
            (void)lnv_platform_queue_event_(p, &ev, &str, 1u);
        }
    } else if (comp_s >= 0 && comp_e > comp_s) {
        /* Legacy session (set_text_input or no mirror): emit ONLY TEXT_EDITING / TEXT_INPUT. */
        size_t clen = (size_t)(comp_e - comp_s);
        char cbuf[LNV_AND_IME_RECV_MAX_BYTES_ + 1u];
        const char *cstr = cbuf;
        if (clen > LNV_AND_IME_RECV_MAX_BYTES_) clen = LNV_AND_IME_RECV_MAX_BYTES_;
        memcpy(cbuf, new_utf8 + comp_s, clen);
        cbuf[clen] = '\0';
        memset(&ev, 0, sizeof(ev));
        ev.window_id = st->window->id;
        ev.timestamp_ns = m->ts_ns;
        ev.type = LNV_EVENT_TEXT_EDITING;
        ev.u.editing.cursor = (int32_t)clen;
        ev.u.editing.selection_length = 0;
        (void)lnv_platform_queue_event_(p, &ev, &cstr, 1u);
        st->ime_had_composition = true;
    } else {
        if (st->ime_had_composition) {
            const char *empty = "";
            memset(&ev, 0, sizeof(ev));
            ev.window_id = st->window->id;
            ev.timestamp_ns = m->ts_ns;
            ev.type = LNV_EVENT_TEXT_EDITING;
            ev.u.editing.cursor = 0;
            ev.u.editing.selection_length = 0;
            (void)lnv_platform_queue_event_(p, &ev, &empty, 1u);
            st->ime_had_composition = false;
        }
        if (ins_len > 0u) {
            const char *istr = ins_buf;
            memset(&ev, 0, sizeof(ev));
            ev.window_id = st->window->id;
            ev.timestamp_ns = m->ts_ns;
            ev.type = LNV_EVENT_TEXT_INPUT;
            (void)lnv_platform_queue_event_(p, &ev, &istr, 1u);
        }
    }
}

static void lnv_and_retry_pending_sync_events_(LnvPlatform *p, LnvAndroidState_ *st)
{
    LnvEvent ev;
    if (st->requeue_surface_destroyed) {
        if (st->window == NULL) {
            st->requeue_surface_destroyed = false;
            st->requeue_surface_logged = false;
            if (st->has_surface_pending_ack) {
                pthread_mutex_lock(&st->bridge->mu);
                lnv_and_ack_locked_(st, st->pending_surface_seq, 0ull);
                st->has_surface_pending_ack = false;
                pthread_mutex_unlock(&st->bridge->mu);
            }
        } else {
            memset(&ev, 0, sizeof(ev));
            ev.window_id = st->requeue_surface_wid;
            ev.timestamp_ns = st->requeue_surface_ts;
            ev.type = LNV_EVENT_SURFACE_DESTROYED;
            if (lnv_platform_queue_event_(p, &ev, NULL, 0u) == LNV_OK) {
                st->requeue_surface_destroyed = false;
                st->requeue_surface_logged = false;
            }
        }
    }
    if (st->requeue_will_bg) {
        memset(&ev, 0, sizeof(ev));
        ev.window_id = 0u;
        ev.timestamp_ns = st->requeue_bg_ts;
        ev.type = LNV_EVENT_WILL_ENTER_BACKGROUND;
        if (lnv_platform_queue_event_(p, &ev, NULL, 0u) == LNV_OK) {
            st->requeue_will_bg = false;
        }
    }
    if (!st->requeue_will_bg && st->requeue_did_bg) {
        memset(&ev, 0, sizeof(ev));
        ev.window_id = 0u;
        ev.timestamp_ns = st->requeue_bg_ts;
        ev.type = LNV_EVENT_DID_ENTER_BACKGROUND;
        if (lnv_platform_queue_event_(p, &ev, NULL, 0u) == LNV_OK) {
            st->requeue_did_bg = false;
            st->requeue_bg_logged = false;
        }
    }
}

static void lnv_and_drain_bridge_(LnvPlatform *p, LnvAndroidState_ *st)
{
    LnvAndroidBridge_ *br = st->bridge;
    if (br == NULL) return;
    lnv_and_retry_pending_sync_events_(p, st);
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
                lnv_and_update_insets_(p, st, m.ts_ns, true);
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
                lnv_and_update_insets_(p, st, m.ts_ns, true);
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
                if (lnv_platform_queue_event_(p, &ev, NULL, 0u) != LNV_OK) {
                    /* Retain pending event for retry so app-owned acks are never dropped under OOM. */
                    st->requeue_surface_destroyed = true;
                    st->requeue_surface_wid = wid;
                    st->requeue_surface_ts = m.ts_ns;
                    if (!st->requeue_surface_logged) {
                        st->requeue_surface_logged = true;
                        LNV_LOG_ERRORF(p->ctx, "platform",
                                       "android: failed to queue SURFACE_DESTROYED; retrying before ack");
                    }
                } else {
                    st->requeue_surface_destroyed = false;
                    st->requeue_surface_logged = false;
                }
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
            lnv_and_refresh_locale_and_prefs_(p, st, m.ts_ns);
            lnv_and_emit_focus_(p, st, wid, m.ts_ns, true);
            break;
        case LNV_AND_MSG_PAUSE_:
            /* RFC-0025 §3.2: Pause emits ONLY FOCUS_LOST (deduplicated against onWindowFocusChanged). */
            lnv_and_emit_focus_(p, st, wid, m.ts_ns, false);
            break;
        case LNV_AND_MSG_STOP_:
            st->backgrounded = true;
            st->pending_bg_seq = m.sync_seq;
            st->has_bg_pending_ack = true;
            st->requeue_bg_ts = m.ts_ns;
            ev.window_id = 0u;
            ev.type = LNV_EVENT_WILL_ENTER_BACKGROUND;
            if (lnv_platform_queue_event_(p, &ev, NULL, 0u) != LNV_OK) {
                st->requeue_will_bg = true;
                st->requeue_did_bg = true;
                if (!st->requeue_bg_logged) {
                    st->requeue_bg_logged = true;
                    LNV_LOG_ERRORF(p->ctx, "platform",
                                   "android: failed to queue WILL_ENTER_BACKGROUND; retrying before ack");
                }
            } else {
                st->requeue_will_bg = false;
                ev.type = LNV_EVENT_DID_ENTER_BACKGROUND;
                if (lnv_platform_queue_event_(p, &ev, NULL, 0u) != LNV_OK) {
                    st->requeue_did_bg = true;
                    if (!st->requeue_bg_logged) {
                        st->requeue_bg_logged = true;
                        LNV_LOG_ERRORF(p->ctx, "platform",
                                       "android: failed to queue DID_ENTER_BACKGROUND; retrying before ack");
                    }
                } else {
                    st->requeue_did_bg = false;
                    st->requeue_bg_logged = false;
                }
            }
            break;
        case LNV_AND_MSG_FOCUS_:
            lnv_and_emit_focus_(p, st, wid, m.ts_ns, m.flag);
            break;
        case LNV_AND_MSG_CONFIG_: {
            bool scale_chg = (m.x > 0.0f && isfinite(m.x) && fabsf(m.x - st->scale) > 0.001f);
            bool size_chg = (m.a > 0 && m.b > 0 && (m.a != st->pixel_w || m.b != st->pixel_h));
            lnv_and_refresh_locale_and_prefs_(p, st, m.ts_ns);
            if (scale_chg || size_chg) {
                lnv_and_apply_window_metrics_(st, size_chg ? m.a : st->pixel_w,
                                              size_chg ? m.b : st->pixel_h,
                                              scale_chg ? m.x : st->scale);
                if (st->window != NULL) {
                    ev.u.window.scale = st->scale;
                    ev.u.window.width = st->window->width;
                    ev.u.window.height = st->window->height;
                    ev.u.window.pixel_width = st->window->pixel_width;
                    ev.u.window.pixel_height = st->window->pixel_height;
                    if (scale_chg) {
                        ev.type = LNV_EVENT_WINDOW_SCALE_CHANGED;
                        (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
                    }
                    if (size_chg) {
                        ev.type = LNV_EVENT_WINDOW_RESIZED;
                        (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
                    }
                }
            }
            lnv_and_update_insets_(p, st, m.ts_ns, false);
            break;
        }
        case LNV_AND_MSG_INSETS_:
            lnv_and_update_insets_(p, st, m.ts_ns, false);
            break;
        case LNV_AND_MSG_TEXT_INPUT_:
            lnv_and_handle_text_input_(p, st, &m);
            free(m.ime_mutf8);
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
        case LNV_AND_MSG_BACK_:
            if (st->window != NULL) {
                float sc = st->scale > 0.0f ? st->scale : 1.0f;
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
    lnv_strbuf_destroy(&st->last_locales);
    lnv_free(p->allocator, st, sizeof(LnvAndroidState_), LNV_ALIGNOF(LnvAndroidState_));
    p->be_state = NULL;
}

static void lnv_and_caps(const LnvPlatform *p, LnvPlatformCaps *out)
{
    const LnvAndroidState_ *st = (const LnvAndroidState_ *)p->be_state;
    out->event_time = LNV_EVENT_TIME_OS;
    out->windows = true;
    out->clipboard = false;
    out->file_dialogs = false;
    out->cursors = false;
    out->text_input = (st != NULL && st->bridge != NULL && st->bridge->agdk != NULL);
    out->fullscreen = false;
}

static void lnv_and_caps_ex(const LnvPlatform *p, LnvPlatformCapsEx *out)
{
    const LnvAndroidState_ *st = (const LnvAndroidState_ *)p->be_state;
    out->multi_window = false;
    out->window_insets = (st != NULL && st->bridge != NULL && st->bridge->agdk != NULL);
    out->haptics = (st != NULL) ? st->has_vibrator : false;
    out->orientation = true;
    out->back_intercept = true;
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
        st->ime_active = false;
        st->ime_has_state = false;
        st->ime_mirror_mode = false;
        st->ime_mirror_len = 0u;
        st->ime_mirror[0] = '\0';
        st->ime_had_composition = false;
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
        editor_info_changed = !st->ime_active || itype != st->ime_last_type ||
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
        if (st->ime_active && !editor_info_changed && cfg->revision == st->ime_revision &&
            (cfg->mirror_utf8 == NULL || st->ime_mirror_mode)) {
            st->ime_caret_dip = cfg->caret_dip;
            LNV_LOG_DEBUGF(p->ctx, "platform",
                           "android_ime caret_only rev=%llu rect=(%.1f,%.1f,%.1f,%.1f)",
                           (unsigned long long)cfg->revision,
                           cfg->caret_dip.x, cfg->caret_dip.y, cfg->caret_dip.w, cfg->caret_dip.h);
            return LNV_OK;
        }
    }

    st->ime_caret_dip = cfg->caret_dip;
    st->ime_mirror_mode = (cfg->mirror_utf8 != NULL);

    {
        bool need_push = !st->ime_active || cfg->revision != st->ime_revision ||
                         cfg->mirror_len != st->ime_mirror_len ||
                         (cfg->mirror_len > 0u &&
                          memcmp(cfg->mirror_utf8, st->ime_mirror, cfg->mirror_len) != 0);
        if (need_push) {
            char mutf8[LNV_AND_IME_MAX_MUTF8_BYTES_ + 1u];
            size_t mlen = 0u;
            const char *src = (cfg->mirror_utf8 != NULL && cfg->mirror_len > 0u) ? cfg->mirror_utf8 : "";
            GameTextInputState gs;
            memset(&gs, 0, sizeof(gs));
            mlen = lnv_and_utf8_to_mutf8_(src, cfg->mirror_len, mutf8, sizeof(mutf8));
            gs.text_UTF8 = mutf8;
            gs.text_length = (int32_t)mlen;
            gs.selection.start = lnv_and_utf8_to_utf16_offset_(src, cfg->mirror_len, cfg->selection_start);
            gs.selection.end = lnv_and_utf8_to_utf16_offset_(src, cfg->mirror_len, cfg->selection_end);
            if (cfg->composing_start >= 0 && cfg->composing_end >= cfg->composing_start) {
                gs.composingRegion.start = lnv_and_utf8_to_utf16_offset_(src, cfg->mirror_len, (uint32_t)cfg->composing_start);
                gs.composingRegion.end = lnv_and_utf8_to_utf16_offset_(src, cfg->mirror_len, (uint32_t)cfg->composing_end);
            } else {
                gs.composingRegion.start = SPAN_UNDEFINED;
                gs.composingRegion.end = SPAN_UNDEFINED;
            }
            if (cfg->mirror_len > 0u) memcpy(st->ime_mirror, src, cfg->mirror_len);
            st->ime_mirror[cfg->mirror_len] = '\0';
            st->ime_mirror_len = cfg->mirror_len;
            st->ime_revision = cfg->revision;
            st->ime_has_state = true;
            st->ime_sel_start = cfg->selection_start <= cfg->mirror_len ? cfg->selection_start : cfg->mirror_len;
            st->ime_sel_end = cfg->selection_end <= cfg->mirror_len ? cfg->selection_end : cfg->mirror_len;
            if (st->ime_sel_start > st->ime_sel_end) {
                uint32_t t = st->ime_sel_start;
                st->ime_sel_start = st->ime_sel_end;
                st->ime_sel_end = t;
            }
            if (cfg->composing_start >= 0 && cfg->composing_end >= cfg->composing_start) {
                uint32_t cs = (uint32_t)cfg->composing_start;
                uint32_t ce = (uint32_t)cfg->composing_end;
                st->ime_comp_start = (int32_t)(cs <= cfg->mirror_len ? cs : cfg->mirror_len);
                st->ime_comp_end = (int32_t)(ce <= cfg->mirror_len ? ce : cfg->mirror_len);
            } else {
                st->ime_comp_start = -1;
                st->ime_comp_end = -1;
            }
            if (st->bridge->agdk != NULL && st->bridge->agdk->set_text_input_state != NULL) {
                LNV_LOG_DEBUGF(p->ctx, "platform",
                               "android_ime set_state rev=%llu len=%u sel=[%u,%u] rect=(%.1f,%.1f,%.1f,%.1f)",
                               (unsigned long long)cfg->revision, cfg->mirror_len,
                               st->ime_sel_start, st->ime_sel_end,
                               cfg->caret_dip.x, cfg->caret_dip.y, cfg->caret_dip.w, cfg->caret_dip.h);
                st->bridge->agdk->set_text_input_state(act, gs.text_UTF8, gs.text_length,
                                                       gs.selection.start, gs.selection.end,
                                                       gs.composingRegion.start, gs.composingRegion.end);
            }
        }
        if (!st->ime_active) {
            st->ime_active = true;
            if (st->bridge->agdk != NULL && st->bridge->agdk->show_soft_input != NULL) {
                st->bridge->agdk->show_soft_input(act, GAMEACTIVITY_SHOW_SOFT_INPUT_IMPLICIT);
            }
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
        if (st->requeue_surface_destroyed || st->requeue_will_bg || st->requeue_did_bg) {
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
    if (st == NULL || st->bridge == NULL) return LNV_ERR_PRECONDITION;
    if (desc != NULL &&
        (desc->flags & (LNV_PLATFORM_WINDOW_TRANSPARENT | LNV_PLATFORM_WINDOW_NO_ACTIVATE)) != 0u) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_create: TRANSPARENT and NO_ACTIVATE are unsupported on Android");
    }
    /* RFC-0025 §4.1: single native window on mobile; ignore desktop-only fields on first window. */
    if (st->window != NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_create: Android supports only one native window");
    }
    st->window = w;
    st->insets_emitted = false;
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

static LnvResult lnv_and_set_back_intercept(LnvPlatform *p, LnvPlatformWindow *w, bool intercept);

static void lnv_and_window_destroy(LnvPlatform *p, LnvPlatformWindow *w)
{
    LnvAndroidState_ *st = (LnvAndroidState_ *)p->be_state;
    if (st != NULL && st->window == w) {
        (void)lnv_and_set_back_intercept(p, w, false);
        st->window = NULL;
        st->insets_emitted = false;
        if (st->bridge != NULL) {
            st->requeue_surface_destroyed = false;
            st->requeue_surface_logged = false;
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
    LnvStrBuf cur_loc;
    uint32_t loc_count = 0u;
    LnvSystemPrefs cur_prefs;
    if (p == NULL || st == NULL) return;

    lnv_strbuf_init(&cur_loc, p->allocator);
    if (lnv_and_preferred_locales(p, &cur_loc, &loc_count) == LNV_OK) {
        bool loc_changed = false;
        if (st->has_last_locales) {
            if (cur_loc.len != st->last_locales.len ||
                (cur_loc.len > 0u && memcmp(cur_loc.data, st->last_locales.data, cur_loc.len) != 0)) {
                loc_changed = true;
            }
        }
        lnv_strbuf_destroy(&st->last_locales);
        st->last_locales = cur_loc;
        memset(&cur_loc, 0, sizeof(cur_loc));
        if (loc_changed) {
            LnvEvent ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = LNV_EVENT_LOCALE_CHANGED;
            ev.window_id = 0u;
            ev.timestamp_ns = ts_ns;
            (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
        }
        st->has_last_locales = true;
    } else {
        lnv_strbuf_destroy(&cur_loc);
    }

    cur_prefs = lnv_system_prefs_default();
    if (lnv_and_system_prefs(p, &cur_prefs) == LNV_OK) {
        if (st->has_last_prefs && cur_prefs.theme != st->last_prefs.theme) {
            LnvEvent ev;
            memset(&ev, 0, sizeof(ev));
            ev.type = LNV_EVENT_THEME_CHANGED;
            ev.window_id = 0u;
            ev.timestamp_ns = ts_ns;
            (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
        }
        lnv_system_prefs_emit_if_changed_(p, &st->last_prefs, &st->has_last_prefs, &cur_prefs);
    }
}

static int64_t lnv_and_now_ns(const LnvPlatform *p)
{
    LNV_UNUSED(p);
    return lnv_time_now_ns();
}

static LnvResult lnv_and_window_raise(LnvPlatform *p, LnvPlatformWindow *w, const char *activation_token)
{
    LNV_UNUSED(w);
    LNV_UNUSED(activation_token);
    return lnv_platform_fail_(p, LNV_ERR_NOT_IMPLEMENTED,
                              "lnv_platform_window_raise: not yet implemented on Android (KI-1098)");
}

static LnvResult lnv_and_set_keep_awake(LnvPlatform *p, LnvKeepAwake kind)
{
    LNV_UNUSED(kind);
    return lnv_platform_fail_(p, LNV_ERR_NOT_IMPLEMENTED,
                              "lnv_platform_set_keep_awake: FLAG_KEEP_SCREEN_ON / WakeLock not yet implemented on Android (KI-1098)");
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
    NULL,                        /* window_set_fullscreen */
    lnv_and_set_text_input,      /* window_set_text_input (GameTextInput) */
    NULL,                        /* window_set_cursor */
    NULL,                        /* clipboard_set_text: Part 3+ */
    NULL,                        /* clipboard_get_text */
    NULL,                        /* show_file_dialog: SAF in later part */
    lnv_and_display_count,
    lnv_and_display_info,
    lnv_and_system_theme,
    NULL,                        /* window_set_hit_test */
    NULL,                        /* open_url */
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
    NULL, NULL, NULL, NULL, NULL,/* MIME clipboard */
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
    lnv_and_window_raise,
    lnv_and_set_keep_awake,
    NULL,                        /* window_set_click_through */
    NULL,                        /* window_set_opacity */
    NULL,                        /* window_set_background */
    NULL,                        /* window_set_material */
    NULL,                        /* window_display_color */
    NULL                         /* window_request_headroom */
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
    lnv_strbuf_init(&st->last_locales, p->allocator);
    lnv_and_refresh_locale_and_prefs_(p, st, lnv_time_now_ns());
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
