/*
 * Fuzz target: untrusted X11 XDND message streams, type lists, and INCR chunk streams (RFC-0040 §14).
 * SPDX-License-Identifier: MIT
 */
#include "../../src/platform/transfer_unix.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define FUZZ_XDND_CHECK(c) \
    do {                   \
        if (!(c)) abort(); \
    } while (0)

static uint32_t fuzz_rd_u32_(const uint8_t **p, const uint8_t *end)
{
    uint32_t v = 0u;
    size_t i;
    for (i = 0u; i < 4u && *p < end; ++i) {
        v |= (uint32_t)(**p) << (i * 8u);
        ++(*p);
    }
    return v;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    const LnvAllocator *alloc = lnv_default_allocator();
    const uint8_t *p = data;
    const uint8_t *end = data + (size > 16384u ? 16384u : size);
    const LnvXdndActionAtoms_ aa = { 100u, 101u, 102u, 103u, 104u };
    LnvXdndIn_ st;
    LnvUnixRecvBuf_ recv;
    int64_t now_ns = 0LL;

    lnv_xdnd_in_reset_(&st);
    lnv_unix_recv_init_(&recv, alloc, now_ns, LNV_UNIX_IDLE_TIMEOUT_NS_, LNV_UNIX_TOTAL_TIMEOUT_NS_);

    while (p < end) {
        uint8_t op = *p++ & 0x0Fu;
        now_ns += 25LL * LNV_NS_PER_MS;
        switch (op) {
        case 0u: { /* XdndEnter */
            int64_t l[5];
            uint64_t inline_atoms[3];
            uint32_t inline_count = 0u;
            bool need_list = false, replaced = false;
            uint64_t prev_target = 0u;
            uint64_t target = (uint64_t)(fuzz_rd_u32_(&p, end) & 3u);
            bool own = (fuzz_rd_u32_(&p, end) & 1u) != 0u;
            int k;
            for (k = 0; k < 5; ++k) l[k] = (int64_t)fuzz_rd_u32_(&p, end);
            if (lnv_xdnd_in_enter_(&st, target, l, own, &need_list, &replaced, &prev_target,
                                   inline_atoms, &inline_count)) {
                FUZZ_XDND_CHECK(st.phase == LNV_XDND_IN_OVER_);
                FUZZ_XDND_CHECK(inline_count <= 3u);
                FUZZ_XDND_CHECK(st.version >= 3u && st.version <= 5u);
            }
            break;
        }
        case 1u: { /* Set type list from untrusted strings */
            LnvUnixTypeList_ tl;
            uint32_t count = fuzz_rd_u32_(&p, end) & 127u;
            uint32_t i;
            bool collapse = (count & 1u) != 0u;
            lnv_unix_types_init_(&tl);
            for (i = 0u; i < count && p < end; ++i) {
                uint8_t slen = *p++;
                char buf[256];
                size_t avail = (size_t)(end - p);
                size_t n = slen < avail ? (size_t)slen : avail;
                if (n >= sizeof(buf)) n = sizeof(buf) - 1u;
                memcpy(buf, p, n);
                buf[n] = '\0';
                p += n;
                (void)lnv_unix_types_add_(&tl, (uint64_t)(i + 1u), buf, collapse);
            }
            FUZZ_XDND_CHECK(tl.count <= LNV_TRANSFER_MAX_TYPES);
            lnv_xdnd_in_set_types_(&st, &tl);
            break;
        }
        case 2u: { /* XdndActionList */
            uint64_t atoms[16];
            uint32_t n = fuzz_rd_u32_(&p, end) & 15u;
            uint32_t i;
            for (i = 0u; i < n; ++i) atoms[i] = 100u + (fuzz_rd_u32_(&p, end) % 7u);
            lnv_xdnd_in_set_action_list_(&st, atoms, n, &aa);
            break;
        }
        case 3u: { /* XdndPosition + reply */
            int64_t l[5];
            uint64_t target = (uint64_t)(fuzz_rd_u32_(&p, end) & 3u);
            LnvDragAction allowed = 0u, proposed = 0u;
            int32_t rx = 0, ry = 0;
            uint64_t ev_time = 0u;
            int k;
            for (k = 0; k < 5; ++k) l[k] = (int64_t)fuzz_rd_u32_(&p, end);
            if (lnv_xdnd_in_position_(&st, target, l, &aa, &allowed, &proposed, &rx, &ry, &ev_time)) {
                LnvDropReply rep;
                bool own_moves = false;
                uint64_t wire;
                if (!st.is_own_drag && st.has_files) {
                    FUZZ_XDND_CHECK((allowed & LNV_DRAG_ACTION_MOVE) == 0u);
                }
                rep.action = (LnvDragAction)(fuzz_rd_u32_(&p, end) & 7u);
                rep.type = fuzz_rd_u32_(&p, end) & 127u;
                wire = lnv_xdnd_in_apply_reply_(&st, allowed, rep, &aa, &own_moves);
                if (wire != 0u) {
                    FUZZ_XDND_CHECK(st.accepted && st.accepted_type < st.types.count);
                }
            }
            break;
        }
        case 4u: { /* XdndLeave */
            int64_t l[5];
            uint64_t target = (uint64_t)(fuzz_rd_u32_(&p, end) & 3u);
            int k;
            for (k = 0; k < 5; ++k) l[k] = (int64_t)fuzz_rd_u32_(&p, end);
            (void)lnv_xdnd_in_leave_(&st, target, l);
            break;
        }
        case 5u: { /* XdndDrop */
            int64_t l[5];
            uint64_t target = (uint64_t)(fuzz_rd_u32_(&p, end) & 3u);
            uint64_t ev_time = 0u;
            bool accepted = false;
            uint32_t tidx = 0u;
            int k;
            for (k = 0; k < 5; ++k) l[k] = (int64_t)fuzz_rd_u32_(&p, end);
            if (lnv_xdnd_in_drop_(&st, target, l, &ev_time, &accepted, &tidx)) {
                if (accepted) FUZZ_XDND_CHECK(st.phase == LNV_XDND_IN_FETCHING_ && tidx < st.types.count);
                else FUZZ_XDND_CHECK(st.phase == LNV_XDND_IN_IDLE_);
            }
            break;
        }
        case 6u: { /* Window closed or fetch finished */
            uint64_t target = (uint64_t)(fuzz_rd_u32_(&p, end) & 3u);
            if (target == 0u) lnv_xdnd_in_reset_(&st);
            else (void)lnv_xdnd_in_window_closed_(&st, target);
            break;
        }
        case 7u: { /* INCR size hint */
            uint64_t hint = ((uint64_t)fuzz_rd_u32_(&p, end) << 8) | (uint64_t)(fuzz_rd_u32_(&p, end) & 0xFFu);
            LnvResult r = lnv_unix_recv_incr_hint_(&recv, hint, now_ns);
            FUZZ_XDND_CHECK(recv.cap <= LNV_TRANSFER_MAX_BYTES);
            if (r != LNV_OK) {
                lnv_unix_recv_free_(&recv);
                lnv_unix_recv_init_(&recv, alloc, now_ns, LNV_UNIX_IDLE_TIMEOUT_NS_, LNV_UNIX_TOTAL_TIMEOUT_NS_);
            }
            break;
        }
        case 8u: { /* INCR chunk append */
            uint8_t clen = p < end ? *p++ : 0u;
            size_t avail = (size_t)(end - p);
            size_t n = clen < avail ? (size_t)clen : avail;
            LnvResult r = lnv_unix_recv_append_(&recv, p, n, now_ns);
            p += n;
            FUZZ_XDND_CHECK(recv.len <= LNV_TRANSFER_MAX_BYTES);
            if (r != LNV_OK) {
                lnv_unix_recv_free_(&recv);
                lnv_unix_recv_init_(&recv, alloc, now_ns, LNV_UNIX_IDLE_TIMEOUT_NS_, LNV_UNIX_TOTAL_TIMEOUT_NS_);
            }
            break;
        }
        case 9u: { /* Decode text (UTF-8 / Latin-1) */
            uint8_t kind = p < end ? (uint8_t)(*p++ & 1u) : 0u;
            uint8_t slen = p < end ? *p++ : 0u;
            size_t avail = (size_t)(end - p);
            size_t n = slen < avail ? (size_t)slen : avail;
            uint8_t *out = NULL;
            size_t olen = 0u, ocap = 0u;
            if (lnv_unix_decode_text_(alloc, kind == 0u ? LNV_UNIX_TYPE_TEXT_UTF8_ : LNV_UNIX_TYPE_TEXT_LATIN1_,
                                      p, n, &out, &olen, &ocap) == LNV_OK) {
                if (olen > 0u) {
                    FUZZ_XDND_CHECK(out != NULL && memchr(out, 0, olen) == NULL);
                    FUZZ_XDND_CHECK(lnv_utf8_validate((const char *)out, olen, NULL));
                    lnv_free(alloc, out, ocap, 1u);
                }
            }
            p += n;
            break;
        }
        default: { /* Time jump + expiry check */
            now_ns += (int64_t)(fuzz_rd_u32_(&p, end) & 4095u) * LNV_NS_PER_MS;
            if (lnv_unix_recv_expired_(&recv, now_ns)) {
                lnv_unix_recv_free_(&recv);
                lnv_unix_recv_init_(&recv, alloc, now_ns, LNV_UNIX_IDLE_TIMEOUT_NS_, LNV_UNIX_TOTAL_TIMEOUT_NS_);
            }
            break;
        }
        }
    }

    /* State machine must always return cleanly to IDLE. */
    lnv_xdnd_in_reset_(&st);
    FUZZ_XDND_CHECK(st.phase == LNV_XDND_IN_IDLE_);
    lnv_unix_recv_free_(&recv);
    return 0;
}
