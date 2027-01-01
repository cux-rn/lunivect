/*
 * Lunivect Platform - Unix transfer helpers shared by X11 and Wayland (RFC-0040 §6.3, §7.2, §10).
 * SPDX-License-Identifier: MIT
 */
#include "transfer_unix.h"

#include <string.h>

/* ==== Receive buffer ========================================================================= */

void lnv_unix_recv_init_(LnvUnixRecvBuf_ *b, const LnvAllocator *alloc, int64_t now_ns,
                         int64_t idle_timeout_ns, int64_t total_timeout_ns)
{
    memset(b, 0, sizeof(*b));
    b->alloc = alloc != NULL ? alloc : lnv_default_allocator();
    b->start_ns = now_ns;
    b->last_activity_ns = now_ns;
    b->idle_timeout_ns = idle_timeout_ns;
    b->total_timeout_ns = total_timeout_ns;
}

void lnv_unix_recv_free_(LnvUnixRecvBuf_ *b)
{
    if (b == NULL) return;
    if (b->data != NULL && b->cap > 0u) {
        lnv_free(b->alloc, b->data, b->cap, 1u);
    }
    b->data = NULL;
    b->len = 0u;
    b->cap = 0u;
}

void lnv_unix_recv_take_(LnvUnixRecvBuf_ *b, uint8_t **out_data, size_t *out_len, size_t *out_cap)
{
    *out_data = b->data;
    *out_len = b->len;
    if (out_cap != NULL) *out_cap = b->cap;
    b->data = NULL;
    b->len = 0u;
    b->cap = 0u;
}

bool lnv_unix_recv_expired_(const LnvUnixRecvBuf_ *b, int64_t now_ns)
{
    if (b == NULL) return true;
    if (b->idle_timeout_ns > 0 && now_ns >= b->last_activity_ns &&
        (now_ns - b->last_activity_ns) >= b->idle_timeout_ns) {
        return true;
    }
    if (b->total_timeout_ns > 0 && now_ns >= b->start_ns &&
        (now_ns - b->start_ns) >= b->total_timeout_ns) {
        return true;
    }
    return false;
}

LnvResult lnv_unix_recv_incr_hint_(LnvUnixRecvBuf_ *b, uint64_t claimed_bytes, int64_t now_ns)
{
    if (b == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (lnv_unix_recv_expired_(b, now_ns)) {
        lnv_unix_recv_free_(b);
        return LNV_ERR_TIMEOUT;
    }
    if (claimed_bytes > (uint64_t)LNV_TRANSFER_MAX_BYTES) {
        lnv_unix_recv_free_(b);
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    b->incr_started = true;
    b->last_activity_ns = now_ns;
    /* Cap initial pre-allocation so a hostile peer claiming 64 MiB cannot force a 64 MiB commit
     * before sending actual payload bytes. */
    if (claimed_bytes > 0u && b->cap == 0u) {
        const size_t pre = claimed_bytes > (uint64_t)LNV_UNIX_INCR_HINT_PREALLOC_CAP_
                               ? (size_t)LNV_UNIX_INCR_HINT_PREALLOC_CAP_
                               : (size_t)claimed_bytes;
        uint8_t *mem = (uint8_t *)lnv_alloc(b->alloc, pre, 1u);
        if (mem == NULL) return LNV_ERR_OUT_OF_MEMORY;
        b->data = mem;
        b->cap = pre;
    }
    return LNV_OK;
}

LnvResult lnv_unix_recv_append_(LnvUnixRecvBuf_ *b, const uint8_t *chunk, size_t len, int64_t now_ns)
{
    size_t new_len = 0u;
    if (b == NULL || (len > 0u && chunk == NULL)) return LNV_ERR_INVALID_ARGUMENT;
    if (lnv_unix_recv_expired_(b, now_ns)) {
        lnv_unix_recv_free_(b);
        return LNV_ERR_TIMEOUT;
    }
    b->chunk_count++;
    if (lnv_add_overflow_size(b->len, len, &new_len) || new_len > (size_t)LNV_TRANSFER_MAX_BYTES) {
        lnv_unix_recv_free_(b);
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    /* Reject 1-byte-at-a-time drip attacks and unbounded micro-chunk floods. */
    if (b->chunk_count > LNV_UNIX_MAX_CHUNKS_ ||
        (b->chunk_count >= LNV_UNIX_DRIP_CHECK_CHUNKS_ &&
         new_len < (size_t)b->chunk_count * (size_t)LNV_UNIX_DRIP_MIN_AVG_BYTES_)) {
        lnv_unix_recv_free_(b);
        return LNV_ERR_TIMEOUT;
    }
    if (len == 0u) return LNV_OK;
    if (new_len > b->cap) {
        size_t next = b->cap > 0u ? b->cap : 4096u;
        uint8_t *grown;
        while (next < new_len) {
            if (next >= (size_t)LNV_TRANSFER_MAX_BYTES / 2u) {
                next = (size_t)LNV_TRANSFER_MAX_BYTES;
                break;
            }
            next *= 2u;
        }
        grown = (uint8_t *)lnv_alloc(b->alloc, next, 1u);
        if (grown == NULL) {
            lnv_unix_recv_free_(b);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        if (b->data != NULL) {
            if (b->len > 0u) memcpy(grown, b->data, b->len);
            lnv_free(b->alloc, b->data, b->cap, 1u);
        }
        b->data = grown;
        b->cap = next;
    }
    memcpy(b->data + b->len, chunk, len);
    b->len = new_len;
    b->last_activity_ns = now_ns;
    return LNV_OK;
}

/* ==== Type list, wildcards, and text decoding ================================================ */

bool lnv_unix_is_meta_target_(const char *name)
{
    static const char *const meta[] = {
        "TARGETS", "MULTIPLE", "TIMESTAMP", "SAVE_TARGETS",
        "DELETE", "INSERT_SELECTION", "INSERT_PROPERTY", "INCR", "ATOM_PAIR"
    };
    size_t i;
    if (name == NULL || name[0] == '\0') return true;
    for (i = 0u; i < LNV_ARRAY_COUNT(meta); ++i) {
        if (strcmp(name, meta[i]) == 0) return true;
    }
    return false;
}

void lnv_unix_types_init_(LnvUnixTypeList_ *list)
{
    memset(list, 0, sizeof(*list));
}

static bool lnv_unix_parse_wire_type_(const char *wire_name, bool collapse_plain_text,
                                      char out_canon[LNV_TRANSFER_MAX_TYPE_LEN + 1u],
                                      LnvUnixTypeKind_ *out_kind, uint8_t *out_rank)
{
    size_t wlen;
    if (wire_name == NULL || wire_name[0] == '\0' || lnv_unix_is_meta_target_(wire_name)) return false;
    wlen = strlen(wire_name);
    if (wlen > LNV_TRANSFER_MAX_TYPE_LEN) return false;
    if (strcmp(wire_name, "UTF8_STRING") == 0) {
        memcpy(out_canon, "text/plain", 11u);
        *out_kind = LNV_UNIX_TYPE_TEXT_UTF8_;
        *out_rank = 0u;
        return true;
    }
    if (strcmp(wire_name, "STRING") == 0) {
        memcpy(out_canon, "text/plain", 11u);
        *out_kind = LNV_UNIX_TYPE_TEXT_LATIN1_;
        *out_rank = 3u;
        return true;
    }
    if (strcmp(wire_name, "TEXT") == 0) {
        memcpy(out_canon, "text/plain", 11u);
        *out_kind = LNV_UNIX_TYPE_TEXT_UTF8_;
        *out_rank = 4u;
        return true;
    }
    if (!lnv_transfer_mime_canonicalize_(wire_name, out_canon, NULL)) return false;
    if (strcmp(out_canon, "text/plain") == 0) {
        *out_kind = LNV_UNIX_TYPE_TEXT_UTF8_;
        *out_rank = 2u;
    } else if (lnv_platform_mime_is_plain_utf8_(out_canon)) {
        *out_kind = LNV_UNIX_TYPE_TEXT_UTF8_;
        *out_rank = 1u;
        if (collapse_plain_text) memcpy(out_canon, "text/plain", 11u);
    } else {
        *out_kind = LNV_UNIX_TYPE_BYTES_;
        *out_rank = 255u;
    }
    return true;
}

bool lnv_unix_types_add_(LnvUnixTypeList_ *list, uint64_t wire_id, const char *wire_name,
                         bool collapse_plain_text)
{
    char canon[LNV_TRANSFER_MAX_TYPE_LEN + 1u];
    LnvUnixTypeKind_ kind = LNV_UNIX_TYPE_BYTES_;
    uint8_t rank = 255u;
    uint32_t i;
    size_t wlen;
    if (list == NULL || !lnv_unix_parse_wire_type_(wire_name, collapse_plain_text, canon, &kind, &rank)) {
        return false;
    }
    wlen = strlen(wire_name);
    for (i = 0u; i < list->count; ++i) {
        if (strcmp(list->items[i].canon, canon) == 0) {
            if (rank < list->items[i].text_rank) {
                list->items[i].wire_id = wire_id;
                list->items[i].kind = kind;
                list->items[i].text_rank = rank;
                memcpy(list->items[i].wire_name, wire_name, wlen + 1u);
                return true;
            }
            return false;
        }
    }
    if (list->count >= LNV_TRANSFER_MAX_TYPES) return false;
    i = list->count++;
    list->items[i].wire_id = wire_id;
    list->items[i].kind = kind;
    list->items[i].text_rank = rank;
    memcpy(list->items[i].canon, canon, strlen(canon) + 1u);
    memcpy(list->items[i].wire_name, wire_name, wlen + 1u);
    list->names[i] = list->items[i].canon;
    return true;
}

bool lnv_unix_mime_matches_wildcard_(const char *canon, const char *want_canon)
{
    size_t wlen;
    if (canon == NULL || want_canon == NULL) return false;
    wlen = strlen(want_canon);
    if (wlen == 3u && memcmp(want_canon, "*/*", 3u) == 0) return canon[0] != '\0';
    if (wlen >= 2u && want_canon[wlen - 1u] == '*' && want_canon[wlen - 2u] == '/') {
        const size_t prefix = wlen - 1u;
        return strncmp(canon, want_canon, prefix) == 0 && canon[prefix] != '\0';
    }
    if (strcmp(canon, want_canon) == 0) return true;
    return lnv_platform_mime_is_plain_utf8_(canon) && lnv_platform_mime_is_plain_utf8_(want_canon);
}

const LnvUnixTypeEntry_ *lnv_unix_types_best_text_(const LnvUnixTypeList_ *list)
{
    const LnvUnixTypeEntry_ *best = NULL;
    uint32_t i;
    if (list == NULL) return NULL;
    for (i = 0u; i < list->count; ++i) {
        if (list->items[i].text_rank == 255u) continue;
        if (best == NULL || list->items[i].text_rank < best->text_rank) {
            best = &list->items[i];
        }
    }
    return best;
}

const LnvUnixTypeEntry_ *lnv_unix_types_find_(const LnvUnixTypeList_ *list, const char *want_canon)
{
    size_t wlen;
    uint32_t i;
    if (list == NULL || want_canon == NULL || want_canon[0] == '\0') return NULL;
    wlen = strlen(want_canon);
    if (wlen >= 2u && want_canon[wlen - 1u] == '*' && want_canon[wlen - 2u] == '/') {
        for (i = 0u; i < list->count; ++i) {
            if (lnv_unix_mime_matches_wildcard_(list->items[i].canon, want_canon)) {
                return &list->items[i];
            }
        }
        return NULL;
    }
    for (i = 0u; i < list->count; ++i) {
        if (strcmp(list->items[i].canon, want_canon) == 0) return &list->items[i];
    }
    if (lnv_platform_mime_is_plain_utf8_(want_canon)) {
        return lnv_unix_types_best_text_(list);
    }
    return NULL;
}

LnvResult lnv_unix_decode_text_(const LnvAllocator *alloc, LnvUnixTypeKind_ kind,
                                const uint8_t *raw, size_t raw_len,
                                uint8_t **out_data, size_t *out_len, size_t *out_cap)
{
    const LnvAllocator *a = alloc != NULL ? alloc : lnv_default_allocator();
    const uint8_t *nul;
    size_t n;
    *out_data = NULL;
    *out_len = 0u;
    if (out_cap != NULL) *out_cap = 0u;
    if (raw == NULL || raw_len == 0u) return LNV_OK;
    nul = (const uint8_t *)memchr(raw, 0, raw_len);
    n = nul != NULL ? (size_t)(nul - raw) : raw_len;
    if (n == 0u) return LNV_OK;

    if (kind == LNV_UNIX_TYPE_TEXT_LATIN1_) {
        size_t need = 0u, i, pos = 0u;
        uint8_t *buf;
        for (i = 0u; i < n; ++i) {
            const size_t add = raw[i] < 0x80u ? 1u : 2u;
            if (lnv_add_overflow_size(need, add, &need) || need > (size_t)LNV_TRANSFER_MAX_BYTES) {
                return LNV_ERR_LIMIT_EXCEEDED;
            }
        }
        buf = (uint8_t *)lnv_alloc(a, need + 1u, 1u);
        if (buf == NULL) return LNV_ERR_OUT_OF_MEMORY;
        for (i = 0u; i < n; ++i) {
            if (raw[i] < 0x80u) {
                buf[pos++] = raw[i];
            } else {
                buf[pos++] = (uint8_t)(0xC0u | (raw[i] >> 6));
                buf[pos++] = (uint8_t)(0x80u | (raw[i] & 0x3Fu));
            }
        }
        buf[pos] = 0u;
        *out_data = buf;
        *out_len = need;
        if (out_cap != NULL) *out_cap = need + 1u;
        return LNV_OK;
    }

    if (lnv_utf8_validate((const char *)raw, n, NULL)) {
        uint8_t *buf;
        if (n > (size_t)LNV_TRANSFER_MAX_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
        buf = (uint8_t *)lnv_alloc(a, n + 1u, 1u);
        if (buf == NULL) return LNV_ERR_OUT_OF_MEMORY;
        memcpy(buf, raw, n);
        buf[n] = 0u;
        *out_data = buf;
        *out_len = n;
        if (out_cap != NULL) *out_cap = n + 1u;
        return LNV_OK;
    }

    {
        size_t need = 0u;
        LnvStrBuf sb;
        LnvResult r;
        uint8_t *buf;
        if (!lnv_transfer_utf8_sanitized_fits_(raw, n, (size_t)LNV_TRANSFER_MAX_BYTES, &need)) {
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        lnv_strbuf_init(&sb, a);
        r = lnv_utf8_sanitize((const char *)raw, n, &sb);
        if (r != LNV_OK) {
            lnv_strbuf_destroy(&sb);
            return r;
        }
        if (sb.len == 0u) {
            lnv_strbuf_destroy(&sb);
            return LNV_OK;
        }
        if (sb.len > (size_t)LNV_TRANSFER_MAX_BYTES) {
            lnv_strbuf_destroy(&sb);
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        buf = (uint8_t *)lnv_alloc(a, sb.len + 1u, 1u);
        if (buf == NULL) {
            lnv_strbuf_destroy(&sb);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memcpy(buf, sb.data, sb.len);
        buf[sb.len] = 0u;
        *out_data = buf;
        *out_len = sb.len;
        if (out_cap != NULL) *out_cap = sb.len + 1u;
        lnv_strbuf_destroy(&sb);
        return LNV_OK;
    }
}

/* ==== XDND v5 incoming protocol state machine ================================================ */

void lnv_xdnd_in_reset_(LnvXdndIn_ *st)
{
    if (st != NULL) memset(st, 0, sizeof(*st));
}

bool lnv_xdnd_in_enter_(LnvXdndIn_ *st, uint64_t target_win, const int64_t l[5], bool is_own_drag,
                        bool *out_need_type_list, bool *out_replaced_prev, uint64_t *out_prev_target,
                        uint64_t inline_atoms[3], uint32_t *out_inline_count)
{
    uint64_t source;
    uint32_t ver;
    bool has_list;
    uint32_t ic = 0u;
    int k;
    *out_need_type_list = false;
    *out_replaced_prev = false;
    *out_prev_target = 0u;
    *out_inline_count = 0u;
    if (st == NULL || target_win == 0u || l == NULL) return false;
    /* Refuse a new drag while fetching the payload of an accepted drop (mirrors drop_in_win32 busy). */
    if (st->phase == LNV_XDND_IN_FETCHING_) return false;
    source = (uint64_t)(uint32_t)l[0];
    ver = (uint32_t)(((uint64_t)l[1] >> 24) & 0xFFu);
    if (source == 0u || ver < 3u) return false;
    if (ver > 5u) ver = 5u;
    has_list = (((uint64_t)l[1]) & 1u) != 0u;

    if (st->phase == LNV_XDND_IN_OVER_) {
        *out_replaced_prev = true;
        *out_prev_target = st->target_win;
    }
    lnv_xdnd_in_reset_(st);
    st->phase = LNV_XDND_IN_OVER_;
    st->source_win = source;
    st->target_win = target_win;
    st->version = ver;
    st->is_own_drag = is_own_drag;
    *out_need_type_list = has_list;
    if (!has_list) {
        for (k = 2; k <= 4; ++k) {
            const uint64_t a = (uint64_t)(uint32_t)l[k];
            if (a != 0u) inline_atoms[ic++] = a;
        }
        *out_inline_count = ic;
    }
    return true;
}

void lnv_xdnd_in_set_types_(LnvXdndIn_ *st, const LnvUnixTypeList_ *types)
{
    uint32_t i;
    if (st == NULL) return;
    lnv_unix_types_init_(&st->types);
    if (types != NULL) {
        const uint32_t n = types->count <= LNV_TRANSFER_MAX_TYPES ? types->count : LNV_TRANSFER_MAX_TYPES;
        st->types.count = n;
        for (i = 0u; i < n; ++i) {
            st->types.items[i] = types->items[i];
            st->types.names[i] = st->types.items[i].canon;
        }
    }
    st->has_files = lnv_unix_types_find_(&st->types, "text/uri-list") != NULL;
}

static LnvDragAction lnv_xdnd_atom_to_action_(uint64_t atom, const LnvXdndActionAtoms_ *aa)
{
    if (atom == 0u || aa == NULL) return LNV_DRAG_ACTION_NONE;
    if (atom == aa->copy) return LNV_DRAG_ACTION_COPY;
    if (atom == aa->move) return LNV_DRAG_ACTION_MOVE;
    if (atom == aa->link) return LNV_DRAG_ACTION_LINK;
    return LNV_DRAG_ACTION_NONE;
}

static uint64_t lnv_xdnd_action_to_atom_(LnvDragAction action, const LnvXdndActionAtoms_ *aa)
{
    if (aa == NULL) return 0u;
    if (action == LNV_DRAG_ACTION_COPY) return aa->copy;
    if (action == LNV_DRAG_ACTION_MOVE) return aa->move;
    if (action == LNV_DRAG_ACTION_LINK) return aa->link;
    return 0u;
}

void lnv_xdnd_in_set_action_list_(LnvXdndIn_ *st, const uint64_t *atoms, uint32_t count,
                                  const LnvXdndActionAtoms_ *aa)
{
    uint32_t i, cap;
    LnvDragAction mask = LNV_DRAG_ACTION_NONE;
    if (st == NULL || aa == NULL) return;
    st->has_action_list = false;
    st->action_list_mask = LNV_DRAG_ACTION_NONE;
    if (atoms == NULL || count == 0u) return;
    cap = count > LNV_UNIX_MAX_RAW_TYPES_ ? LNV_UNIX_MAX_RAW_TYPES_ : count;
    for (i = 0u; i < cap; ++i) {
        mask |= lnv_xdnd_atom_to_action_(atoms[i], aa);
    }
    if (mask != LNV_DRAG_ACTION_NONE) {
        st->has_action_list = true;
        st->action_list_mask = mask;
    }
}

bool lnv_xdnd_in_position_(LnvXdndIn_ *st, uint64_t target_win, const int64_t l[5],
                           const LnvXdndActionAtoms_ *aa,
                           LnvDragAction *out_allowed, LnvDragAction *out_proposed,
                           int32_t *out_root_x, int32_t *out_root_y, uint64_t *out_time)
{
    uint64_t source, req_atom, ev_time;
    int32_t rx, ry;
    LnvDragAction req, allowed, proposed;
    if (st == NULL || l == NULL || aa == NULL) return false;
    if (st->phase != LNV_XDND_IN_OVER_) return false;
    source = (uint64_t)(uint32_t)l[0];
    if (source != st->source_win || target_win != st->target_win) return false;

    rx = (int32_t)(int16_t)(((uint64_t)l[2] >> 16) & 0xFFFFu);
    ry = (int32_t)(int16_t)((uint64_t)l[2] & 0xFFFFu);
    ev_time = (uint64_t)(uint32_t)l[3];
    req_atom = (uint64_t)(uint32_t)l[4];
    req = lnv_xdnd_atom_to_action_(req_atom, aa);

    if (st->has_action_list) {
        allowed = st->action_list_mask | req;
        proposed = req;
    } else if (aa->ask != 0u && req_atom == aa->ask) {
        allowed = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE | LNV_DRAG_ACTION_LINK;
        proposed = LNV_DRAG_ACTION_NONE;
    } else if (req != LNV_DRAG_ACTION_NONE) {
        allowed = req;
        proposed = req;
    } else {
        allowed = LNV_DRAG_ACTION_COPY;
        proposed = LNV_DRAG_ACTION_COPY;
    }

    /* RFC-0040 §6.3: on X11, MOVE tells an external file manager to delete the source file after
     * XdndFinished, before the app finishes copying from the received paths. Never allow MOVE for
     * external file drags: COPY takes its place, which every source has to support. */
    if (!st->is_own_drag && st->has_files && (allowed & LNV_DRAG_ACTION_MOVE) != 0u) {
        allowed = (allowed & ~(LnvDragAction)LNV_DRAG_ACTION_MOVE) | LNV_DRAG_ACTION_COPY;
        if (proposed == LNV_DRAG_ACTION_MOVE) proposed = LNV_DRAG_ACTION_COPY;
    }

    st->last_root_x = rx;
    st->last_root_y = ry;
    st->last_time = ev_time;
    *out_allowed = allowed;
    *out_proposed = proposed;
    *out_root_x = rx;
    *out_root_y = ry;
    *out_time = ev_time;
    return true;
}

uint64_t lnv_xdnd_in_apply_reply_(LnvXdndIn_ *st, LnvDragAction allowed, LnvDropReply reply,
                                  const LnvXdndActionAtoms_ *aa, bool *out_own_moves)
{
    LnvDragAction eff_allowed = allowed;
    LnvDragAction action = reply.action;
    LnvDragAction wire_action;
    *out_own_moves = false;
    if (st == NULL || aa == NULL) return 0u;
    if (st->is_own_drag && action == LNV_DRAG_ACTION_MOVE) {
        eff_allowed |= LNV_DRAG_ACTION_MOVE;
    }
    if (action == LNV_DRAG_ACTION_NONE ||
        (action & eff_allowed) != action ||
        (action & (action - 1u)) != 0u ||
        reply.type >= st->types.count) {
        st->accepted = false;
        st->accepted_action = LNV_DRAG_ACTION_NONE;
        st->accepted_type = 0u;
        return 0u;
    }
    st->accepted = true;
    st->accepted_action = action;
    st->accepted_type = reply.type;
    if ((action & ~allowed) != 0u) {
        *out_own_moves = true;
        wire_action = allowed != 0u ? (allowed & (0u - allowed)) : LNV_DRAG_ACTION_COPY;
    } else {
        wire_action = action;
    }
    return lnv_xdnd_action_to_atom_(wire_action, aa);
}

bool lnv_xdnd_in_leave_(LnvXdndIn_ *st, uint64_t target_win, const int64_t l[5])
{
    uint64_t source;
    if (st == NULL || l == NULL || st->phase == LNV_XDND_IN_IDLE_) return false;
    source = (uint64_t)(uint32_t)l[0];
    if (source != st->source_win || target_win != st->target_win) return false;
    /* GNOME/XWayland may emit a spurious XdndLeave immediately after XdndDrop; ignore while
     * XdndSelection is still being fetched. */
    if (st->phase == LNV_XDND_IN_FETCHING_) return false;
    lnv_xdnd_in_reset_(st);
    return true;
}

bool lnv_xdnd_in_drop_(LnvXdndIn_ *st, uint64_t target_win, const int64_t l[5],
                       uint64_t *out_time, bool *out_accepted, uint32_t *out_type_idx)
{
    uint64_t source;
    *out_time = 0u;
    *out_accepted = false;
    *out_type_idx = 0u;
    if (st == NULL || l == NULL || st->phase != LNV_XDND_IN_OVER_) return false;
    source = (uint64_t)(uint32_t)l[0];
    if (source != st->source_win || target_win != st->target_win) return false;
    *out_time = (uint64_t)(uint32_t)l[2];
    if (st->accepted && st->accepted_type < st->types.count) {
        *out_accepted = true;
        *out_type_idx = st->accepted_type;
        st->phase = LNV_XDND_IN_FETCHING_;
    } else {
        lnv_xdnd_in_reset_(st);
    }
    return true;
}

bool lnv_xdnd_in_window_closed_(LnvXdndIn_ *st, uint64_t target_win)
{
    if (st == NULL || st->phase == LNV_XDND_IN_IDLE_ || st->target_win != target_win) return false;
    lnv_xdnd_in_reset_(st);
    return true;
}
