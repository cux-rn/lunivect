/*
 * Lunivect Platform - Unix transfer helpers shared by X11 and Wayland (RFC-0040 §6.3, §7.2, §10).
 * SPDX-License-Identifier: MIT
 *
 * Pure C with zero Xlib/Wayland dependencies so unit tests and fuzzers run on every platform.
 * All incoming payloads, type lists, and XDND messages are treated as untrusted input.
 */
#ifndef LUNIVECT_PLATFORM_TRANSFER_UNIX_H
#define LUNIVECT_PLATFORM_TRANSFER_UNIX_H

#include "../core/transfer_internal.h"
#include "platform_internal.h"

LNV_EXTERN_C_BEGIN

#define LNV_UNIX_IDLE_TIMEOUT_NS_          (5000LL * LNV_NS_PER_MS)
#define LNV_UNIX_TOTAL_TIMEOUT_NS_         (30000LL * LNV_NS_PER_MS)
#define LNV_UNIX_FLUSH_TIMEOUT_NS_         (2000LL * LNV_NS_PER_MS)
#define LNV_UNIX_DESTROY_FLUSH_TIMEOUT_NS_ (1000LL * LNV_NS_PER_MS)
#define LNV_UNIX_MAX_RAW_TYPES_            256u
#define LNV_UNIX_INCR_HINT_PREALLOC_CAP_   65536u
#define LNV_UNIX_DRIP_CHECK_CHUNKS_        256u
#define LNV_UNIX_DRIP_MIN_AVG_BYTES_       64u
#define LNV_UNIX_MAX_CHUNKS_               32768u

/* ---- Receive buffer with idle/total timeout, 64 MiB cap, and 1-byte drip protection ---------------- */

typedef struct LnvUnixRecvBuf_ {
    const LnvAllocator *alloc;
    uint8_t *data;
    size_t len;
    size_t cap;
    int64_t start_ns;
    int64_t last_activity_ns;
    int64_t idle_timeout_ns;
    int64_t total_timeout_ns;
    uint32_t chunk_count;
    bool incr_started;
} LnvUnixRecvBuf_;

void lnv_unix_recv_init_(LnvUnixRecvBuf_ *b, const LnvAllocator *alloc, int64_t now_ns,
                         int64_t idle_timeout_ns, int64_t total_timeout_ns);
void lnv_unix_recv_free_(LnvUnixRecvBuf_ *b);
/* Transfers ownership of the allocated buffer (aligned to 1) to caller and resets `b`. */
void lnv_unix_recv_take_(LnvUnixRecvBuf_ *b, uint8_t **out_data, size_t *out_len, size_t *out_cap);
bool lnv_unix_recv_expired_(const LnvUnixRecvBuf_ *b, int64_t now_ns);
/* Validates a peer's INCR size hint without pre-allocating more than LNV_UNIX_INCR_HINT_PREALLOC_CAP_. */
LnvResult lnv_unix_recv_incr_hint_(LnvUnixRecvBuf_ *b, uint64_t claimed_bytes, int64_t now_ns);
/* Appends one chunk, enforcing timeouts, 64 MiB limit, and anti-drip thresholds. Frees buffer on error. */
LnvResult lnv_unix_recv_append_(LnvUnixRecvBuf_ *b, const uint8_t *chunk, size_t len, int64_t now_ns);

/* ---- Type list canonicalization, ranking, wildcard matching, and text decoding --------------------- */

typedef enum LnvUnixTypeKind_ {
    LNV_UNIX_TYPE_BYTES_ = 0,
    LNV_UNIX_TYPE_TEXT_UTF8_ = 1,
    LNV_UNIX_TYPE_TEXT_LATIN1_ = 2
} LnvUnixTypeKind_;

typedef struct LnvUnixTypeEntry_ {
    uint64_t wire_id;                  /* X11 Atom (0 on Wayland / host tests) */
    LnvUnixTypeKind_ kind;
    uint8_t text_rank;                 /* 0=UTF8_STRING, 1=text/plain;charset=utf-8, 2=text/plain, 3=STRING, 4=TEXT, 255=non-text */
    char canon[LNV_TRANSFER_MAX_TYPE_LEN + 1u];
    char wire_name[LNV_TRANSFER_MAX_TYPE_LEN + 1u];
} LnvUnixTypeEntry_;

typedef struct LnvUnixTypeList_ {
    uint32_t count;
    LnvUnixTypeEntry_ items[LNV_TRANSFER_MAX_TYPES];
    const char *names[LNV_TRANSFER_MAX_TYPES];
} LnvUnixTypeList_;

bool lnv_unix_is_meta_target_(const char *name);
void lnv_unix_types_init_(LnvUnixTypeList_ *list);
/* Adds one wire target name (e.g. "UTF8_STRING", "Text/HTML"). When `collapse_plain_text` is true
 * (used for drops), all plain-text aliases collapse into a single "text/plain" entry keeping the best rank. */
bool lnv_unix_types_add_(LnvUnixTypeList_ *list, uint64_t wire_id, const char *wire_name,
                         bool collapse_plain_text);
bool lnv_unix_mime_matches_wildcard_(const char *canon, const char *want_canon);
/* Finds exact canonical match, plain-text alias fallback (lowest text_rank), or wildcard match ("image/", "*"). */
const LnvUnixTypeEntry_ *lnv_unix_types_find_(const LnvUnixTypeList_ *list, const char *want_canon);
/* Finds the highest-ranked plain text entry (UTF8_STRING > text/plain;charset=utf-8 > text/plain > STRING > TEXT). */
const LnvUnixTypeEntry_ *lnv_unix_types_best_text_(const LnvUnixTypeList_ *list);
/* Decodes untrusted text bytes: stops at first NUL, transcodes Latin-1 (STRING) to UTF-8, sanitizes invalid UTF-8.
 * A zero byte follows the `*out_len` bytes, so that the result is a C string as well; `*out_cap` counts it. */
LnvResult lnv_unix_decode_text_(const LnvAllocator *alloc, LnvUnixTypeKind_ kind,
                                const uint8_t *raw, size_t raw_len,
                                uint8_t **out_data, size_t *out_len, size_t *out_cap);

/* ---- Pure-C XDND v5 incoming drag state machine (unit-tested and fuzzed everywhere) ---------------- */

typedef enum LnvXdndInPhase_ {
    LNV_XDND_IN_IDLE_ = 0,
    LNV_XDND_IN_OVER_ = 1,
    LNV_XDND_IN_FETCHING_ = 2
} LnvXdndInPhase_;

typedef struct LnvXdndActionAtoms_ {
    uint64_t copy;
    uint64_t move;
    uint64_t link;
    uint64_t ask;
    uint64_t priv;
} LnvXdndActionAtoms_;

typedef struct LnvXdndIn_ {
    LnvXdndInPhase_ phase;
    uint64_t source_win;
    uint64_t target_win;
    uint32_t version;
    bool has_action_list;
    LnvDragAction action_list_mask;
    bool has_files;
    bool is_own_drag;
    bool accepted;
    LnvDragAction accepted_action;
    uint32_t accepted_type;
    int32_t last_root_x;
    int32_t last_root_y;
    uint64_t last_time;
    LnvUnixTypeList_ types;
} LnvXdndIn_;

void lnv_xdnd_in_reset_(LnvXdndIn_ *st);
/* Processes XdndEnter. Returns false if malformed or rejected (e.g., busy fetching another drop). */
bool lnv_xdnd_in_enter_(LnvXdndIn_ *st, uint64_t target_win, const int64_t l[5], bool is_own_drag,
                        bool *out_need_type_list, bool *out_replaced_prev, uint64_t *out_prev_target,
                        uint64_t inline_atoms[3], uint32_t *out_inline_count);
void lnv_xdnd_in_set_types_(LnvXdndIn_ *st, const LnvUnixTypeList_ *types);
void lnv_xdnd_in_set_action_list_(LnvXdndIn_ *st, const uint64_t *atoms, uint32_t count,
                                  const LnvXdndActionAtoms_ *aa);
/* Processes XdndPosition. Rejects forged source/target messages; strips MOVE on external file drags. */
bool lnv_xdnd_in_position_(LnvXdndIn_ *st, uint64_t target_win, const int64_t l[5],
                           const LnvXdndActionAtoms_ *aa,
                           LnvDragAction *out_allowed, LnvDragAction *out_proposed,
                           int32_t *out_root_x, int32_t *out_root_y, uint64_t *out_time);
/* Validates handler reply and returns the XDND wire action atom (0 = rejected). */
uint64_t lnv_xdnd_in_apply_reply_(LnvXdndIn_ *st, LnvDragAction allowed, LnvDropReply reply,
                                  const LnvXdndActionAtoms_ *aa, bool *out_own_moves);
/* Processes XdndLeave. Ignores forged messages and spurious GNOME/XWayland Leave during FETCHING. */
bool lnv_xdnd_in_leave_(LnvXdndIn_ *st, uint64_t target_win, const int64_t l[5]);
/* Processes XdndDrop. Transitions OVER -> FETCHING if accepted, or OVER -> IDLE if rejected. */
bool lnv_xdnd_in_drop_(LnvXdndIn_ *st, uint64_t target_win, const int64_t l[5],
                       uint64_t *out_time, bool *out_accepted, uint32_t *out_type_idx);
/* Resets to IDLE if `target_win` is destroyed while active. */
bool lnv_xdnd_in_window_closed_(LnvXdndIn_ *st, uint64_t target_win);

LNV_EXTERN_C_END

#endif /* LUNIVECT_PLATFORM_TRANSFER_UNIX_H */
