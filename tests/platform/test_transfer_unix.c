/*
 * Unit tests for shared Unix transfer helpers and XDND v5 incoming state machine (RFC-0040 §6.3, §7.2, §10).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "transfer_unix.h"

#include <stdio.h>
#include <string.h>

static void test_recv_basic_and_timeouts(void)
{
    LnvTrackingAllocator tr;
    LnvUnixRecvBuf_ b;
    uint8_t *out = NULL;
    size_t len = 0u, cap = 0u;
    static const uint8_t c1[] = "hello ";
    static const uint8_t c2[] = "world";
    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, lnv_default_allocator()) == LNV_OK);

    lnv_unix_recv_init_(&b, &tr.iface, 1000LL, LNV_UNIX_IDLE_TIMEOUT_NS_, LNV_UNIX_TOTAL_TIMEOUT_NS_);
    LNV_CHECK(!lnv_unix_recv_expired_(&b, 1000LL + LNV_UNIX_IDLE_TIMEOUT_NS_ - 1LL));
    LNV_CHECK(lnv_unix_recv_expired_(&b, 1000LL + LNV_UNIX_IDLE_TIMEOUT_NS_));

    LNV_CHECK_OK(lnv_unix_recv_append_(&b, c1, 6u, 1000LL + 1000LL * LNV_NS_PER_MS));
    /* Activity refreshes idle deadline, so 4s later is still alive. */
    LNV_CHECK(!lnv_unix_recv_expired_(&b, 1000LL + 5000LL * LNV_NS_PER_MS));
    LNV_CHECK_OK(lnv_unix_recv_append_(&b, c2, 5u, 1000LL + 5500LL * LNV_NS_PER_MS));
    /* 5s of idle after last activity expires. */
    LNV_CHECK(lnv_unix_recv_expired_(&b, 1000LL + 10500LL * LNV_NS_PER_MS));
    LNV_CHECK_EQ_INT(lnv_unix_recv_append_(&b, c1, 1u, 1000LL + 10500LL * LNV_NS_PER_MS), LNV_ERR_TIMEOUT);
    lnv_unix_recv_free_(&b);

    /* Normal take transfers ownership cleanly. */
    lnv_unix_recv_init_(&b, &tr.iface, 0LL, LNV_UNIX_IDLE_TIMEOUT_NS_, LNV_UNIX_TOTAL_TIMEOUT_NS_);
    LNV_CHECK_OK(lnv_unix_recv_append_(&b, c1, 6u, 10LL));
    LNV_CHECK_OK(lnv_unix_recv_append_(&b, c2, 5u, 20LL));
    lnv_unix_recv_take_(&b, &out, &len, &cap);
    LNV_CHECK(out != NULL && len == 11u && cap >= 11u && memcmp(out, "hello world", 11u) == 0);
    lnv_free(&tr.iface, out, cap, 1u);
    lnv_unix_recv_free_(&b);

    /* Total timeout expires even with steady activity. */
    lnv_unix_recv_init_(&b, &tr.iface, 0LL, LNV_UNIX_IDLE_TIMEOUT_NS_, 10000LL * LNV_NS_PER_MS);
    {
        int64_t t;
        for (t = 1000LL * LNV_NS_PER_MS; t < 10000LL * LNV_NS_PER_MS; t += 1000LL * LNV_NS_PER_MS) {
            LNV_CHECK_OK(lnv_unix_recv_append_(&b, c1, 6u, t));
        }
        LNV_CHECK_EQ_INT(lnv_unix_recv_append_(&b, c1, 6u, 10000LL * LNV_NS_PER_MS), LNV_ERR_TIMEOUT);
    }
    lnv_unix_recv_free_(&b);

    LNV_CHECK_EQ_U64(lnv_tracking_allocator_report(&tr, NULL, NULL), 0u);
    lnv_tracking_allocator_destroy(&tr);
}

static void test_recv_untrusted_incr_and_drip(void)
{
    LnvTrackingAllocator tr;
    LnvUnixRecvBuf_ b;
    uint32_t i;
    uint8_t one = 0x41u;
    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, lnv_default_allocator()) == LNV_OK);

    /* Claimed INCR size > 64 MiB is rejected immediately without allocating. */
    lnv_unix_recv_init_(&b, &tr.iface, 0LL, LNV_UNIX_IDLE_TIMEOUT_NS_, LNV_UNIX_TOTAL_TIMEOUT_NS_);
    LNV_CHECK_EQ_INT(lnv_unix_recv_incr_hint_(&b, (uint64_t)LNV_TRANSFER_MAX_BYTES + 1u, 10LL), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(b.data == NULL && b.cap == 0u);

    /* Claimed INCR size of 64 MiB must NOT pre-allocate 64 MiB up front (capped at 64 KiB). */
    lnv_unix_recv_init_(&b, &tr.iface, 0LL, LNV_UNIX_IDLE_TIMEOUT_NS_, LNV_UNIX_TOTAL_TIMEOUT_NS_);
    LNV_CHECK_OK(lnv_unix_recv_incr_hint_(&b, (uint64_t)LNV_TRANSFER_MAX_BYTES, 10LL));
    LNV_CHECK(b.incr_started && b.cap <= LNV_UNIX_INCR_HINT_PREALLOC_CAP_);
    lnv_unix_recv_free_(&b);

    /* 1-byte-at-a-time drip attack aborts with LNV_ERR_TIMEOUT at the drip threshold. */
    lnv_unix_recv_init_(&b, &tr.iface, 0LL, LNV_UNIX_IDLE_TIMEOUT_NS_, LNV_UNIX_TOTAL_TIMEOUT_NS_);
    {
        LnvResult last = LNV_OK;
        for (i = 0u; i < LNV_UNIX_DRIP_CHECK_CHUNKS_ + 16u; ++i) {
            last = lnv_unix_recv_append_(&b, &one, 1u, (int64_t)i * LNV_NS_PER_MS);
            if (last != LNV_OK) break;
        }
        LNV_CHECK_EQ_INT(last, LNV_ERR_TIMEOUT);
        LNV_CHECK(b.data == NULL && b.len == 0u);
    }
    lnv_unix_recv_free_(&b);

    /* Exceeding 64 MiB in chunks returns LNV_ERR_LIMIT_EXCEEDED and releases memory. */
    lnv_unix_recv_init_(&b, &tr.iface, 0LL, LNV_UNIX_IDLE_TIMEOUT_NS_, LNV_UNIX_TOTAL_TIMEOUT_NS_);
    {
        static uint8_t block[64u * 1024u];
        LnvResult last = LNV_OK;
        memset(block, 0x5Au, sizeof(block));
        for (i = 0u; i < 1025u; ++i) {
            last = lnv_unix_recv_append_(&b, block, sizeof(block), (int64_t)i);
            if (last != LNV_OK) break;
        }
        LNV_CHECK_EQ_INT(last, LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(b.data == NULL && b.len == 0u);
    }
    lnv_unix_recv_free_(&b);

    LNV_CHECK_EQ_U64(lnv_tracking_allocator_report(&tr, NULL, NULL), 0u);
    lnv_tracking_allocator_destroy(&tr);
}

static void test_types_ranking_wildcards_and_decode(void)
{
    LnvTrackingAllocator tr;
    LnvUnixTypeList_ list;
    const LnvUnixTypeEntry_ *e;
    uint32_t i;
    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, lnv_default_allocator()) == LNV_OK);

    /* Meta targets are rejected. */
    LNV_CHECK(lnv_unix_is_meta_target_("TARGETS"));
    LNV_CHECK(lnv_unix_is_meta_target_("SAVE_TARGETS"));
    LNV_CHECK(lnv_unix_is_meta_target_("MULTIPLE"));
    LNV_CHECK(lnv_unix_is_meta_target_("TIMESTAMP"));
    LNV_CHECK(!lnv_unix_is_meta_target_("UTF8_STRING"));
    LNV_CHECK(!lnv_unix_is_meta_target_("text/plain"));

    /* Clipboard mode keeps text/plain;charset=utf-8 and text/plain distinct, ranks UTF8_STRING best. */
    lnv_unix_types_init_(&list);
    LNV_CHECK(!lnv_unix_types_add_(&list, 1u, "TARGETS", false));
    LNV_CHECK(lnv_unix_types_add_(&list, 10u, "STRING", false));
    LNV_CHECK(lnv_unix_types_add_(&list, 11u, "text/plain; charset=utf-8", false));
    LNV_CHECK(lnv_unix_types_add_(&list, 12u, "UTF8_STRING", false));
    LNV_CHECK(lnv_unix_types_add_(&list, 13u, "Text/HTML", false));
    LNV_CHECK(lnv_unix_types_add_(&list, 14u, "image/png", false));
    /* Duplicate canonical entry is ignored. */
    LNV_CHECK(!lnv_unix_types_add_(&list, 15u, "text/html", false));

    e = lnv_unix_types_best_text_(&list);
    LNV_REQUIRE(e != NULL);
    LNV_CHECK_EQ_U64(e->wire_id, 12u);
    LNV_CHECK_EQ_INT(e->kind, LNV_UNIX_TYPE_TEXT_UTF8_);

    e = lnv_unix_types_find_(&list, "text/html");
    LNV_REQUIRE(e != NULL);
    LNV_CHECK_EQ_U64(e->wire_id, 13u);

    e = lnv_unix_types_find_(&list, "image/*");
    LNV_REQUIRE(e != NULL);
    LNV_CHECK_EQ_U64(e->wire_id, 14u);

    e = lnv_unix_types_find_(&list, "*/*");
    LNV_REQUIRE(e != NULL);
    LNV_CHECK_EQ_U64(e->wire_id, 12u); /* UTF8_STRING replaced STRING in slot 0 */

    /* Drop mode collapses all plain-text aliases into one "text/plain" slot with best rank. */
    lnv_unix_types_init_(&list);
    LNV_CHECK(lnv_unix_types_add_(&list, 20u, "STRING", true));
    LNV_CHECK(lnv_unix_types_add_(&list, 21u, "text/plain;charset=utf-8", true));
    LNV_CHECK(lnv_unix_types_add_(&list, 22u, "UTF8_STRING", true));
    LNV_CHECK_EQ_U64(list.count, 1u);
    LNV_CHECK_EQ_U64(list.items[0].wire_id, 22u);
    LNV_CHECK(strcmp(list.items[0].canon, "text/plain") == 0);

    /* Cap at LNV_TRANSFER_MAX_TYPES (64). */
    lnv_unix_types_init_(&list);
    for (i = 0u; i < LNV_TRANSFER_MAX_TYPES + 20u; ++i) {
        char mime[48];
        (void)snprintf(mime, sizeof(mime), "application/x-t-%u", (unsigned)i);
        (void)lnv_unix_types_add_(&list, (uint64_t)(100u + i), mime, false);
    }
    LNV_CHECK_EQ_U64(list.count, LNV_TRANSFER_MAX_TYPES);

    /* Text decoding: NUL truncation, Latin-1 -> UTF-8, invalid UTF-8 -> U+FFFD. */
    {
        uint8_t *out = NULL;
        size_t len = 0u, cap = 0u;
        const uint8_t latin1[] = {'c', 'a', 'f', 0xE9u, 0x00u, 'X'};
        const uint8_t bad_utf8[] = {'a', 0xFFu, 'b', 0x00u, 'c'};
        LNV_CHECK_OK(lnv_unix_decode_text_(&tr.iface, LNV_UNIX_TYPE_TEXT_LATIN1_, latin1, sizeof(latin1), &out, &len, &cap));
        LNV_CHECK(cap > len && out[len] == 0u); /* the events of a drop take it as a C string */
        LNV_CHECK(out != NULL && len == 5u && memcmp(out, "caf\xC3\xA9", 5u) == 0);
        lnv_free(&tr.iface, out, cap, 1u);

        LNV_CHECK_OK(lnv_unix_decode_text_(&tr.iface, LNV_UNIX_TYPE_TEXT_UTF8_, bad_utf8, sizeof(bad_utf8), &out, &len, &cap));
        LNV_CHECK(cap > len && out[len] == 0u);
        LNV_CHECK(out != NULL && len == 5u && memcmp(out, "a\xEF\xBF\xBD" "b", 5u) == 0);
        lnv_free(&tr.iface, out, cap, 1u);
    }

    LNV_CHECK_EQ_U64(lnv_tracking_allocator_report(&tr, NULL, NULL), 0u);
    lnv_tracking_allocator_destroy(&tr);
}

static void test_xdnd_state_machine_and_forgeries(void)
{
    LnvXdndIn_ st;
    LnvXdndActionAtoms_ aa = { 100u, 101u, 102u, 103u, 104u };
    LnvUnixTypeList_ types;
    int64_t l[5];
    uint64_t inline_atoms[3];
    uint32_t inline_count = 0u;
    bool need_list = false, replaced = false, own_moves = false, accepted = false;
    uint64_t prev_target = 0u, ev_time = 0u, wire_act = 0u;
    LnvDragAction allowed = 0u, proposed = 0u;
    int32_t rx = 0, ry = 0;
    uint32_t tidx = 0u;
    LnvDropReply rep;

    lnv_xdnd_in_reset_(&st);

    /* Reject version < 3 or source == 0. */
    memset(l, 0, sizeof(l));
    l[0] = 500;
    l[1] = (2LL << 24);
    LNV_CHECK(!lnv_xdnd_in_enter_(&st, 10u, l, false, &need_list, &replaced, &prev_target, inline_atoms, &inline_count));
    l[0] = 0;
    l[1] = (5LL << 24);
    LNV_CHECK(!lnv_xdnd_in_enter_(&st, 10u, l, false, &need_list, &replaced, &prev_target, inline_atoms, &inline_count));

    /* Valid Enter with 2 inline atoms + file type. */
    l[0] = 500;
    l[1] = (5LL << 24);
    l[2] = 200;
    l[3] = 201;
    l[4] = 0;
    LNV_CHECK(lnv_xdnd_in_enter_(&st, 10u, l, false, &need_list, &replaced, &prev_target, inline_atoms, &inline_count));
    LNV_CHECK(!need_list && !replaced && inline_count == 2u && inline_atoms[0] == 200u && inline_atoms[1] == 201u);

    lnv_unix_types_init_(&types);
    LNV_CHECK(lnv_unix_types_add_(&types, 200u, "text/uri-list", true));
    LNV_CHECK(lnv_unix_types_add_(&types, 201u, "UTF8_STRING", true));
    lnv_xdnd_in_set_types_(&st, &types);
    LNV_CHECK(st.has_files);

    /* Action list with COPY|MOVE|LINK -> external file drag strips MOVE! */
    {
        uint64_t act_list[3] = { aa.copy, aa.move, aa.link };
        lnv_xdnd_in_set_action_list_(&st, act_list, 3u, &aa);
    }

    /* Forged Position from wrong source or wrong target is rejected. */
    l[0] = 999;
    l[2] = (int64_t)(((uint64_t)(uint16_t)(int16_t)-10 << 16) | (uint64_t)(uint16_t)(int16_t)25);
    l[3] = 42;
    l[4] = (int64_t)aa.move;
    LNV_CHECK(!lnv_xdnd_in_position_(&st, 10u, l, &aa, &allowed, &proposed, &rx, &ry, &ev_time));
    l[0] = 500;
    LNV_CHECK(!lnv_xdnd_in_position_(&st, 11u, l, &aa, &allowed, &proposed, &rx, &ry, &ev_time));

    /* Real Position unpacks signed negative root_x and strips MOVE on external files. */
    LNV_CHECK(lnv_xdnd_in_position_(&st, 10u, l, &aa, &allowed, &proposed, &rx, &ry, &ev_time));
    LNV_CHECK_EQ_INT(rx, -10);
    LNV_CHECK_EQ_INT(ry, 25);
    LNV_CHECK_EQ_U64(ev_time, 42u);
    LNV_CHECK_EQ_U64(allowed, (uint64_t)(LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_LINK));
    LNV_CHECK_EQ_U64(proposed, (uint64_t)LNV_DRAG_ACTION_COPY);

    /* A source that says nothing but MOVE: the files can still be copied. */
    lnv_xdnd_in_set_action_list_(&st, NULL, 0u, &aa);
    LNV_CHECK(lnv_xdnd_in_position_(&st, 10u, l, &aa, &allowed, &proposed, &rx, &ry, &ev_time));
    LNV_CHECK_EQ_U64(allowed, (uint64_t)LNV_DRAG_ACTION_COPY);
    LNV_CHECK_EQ_U64(proposed, (uint64_t)LNV_DRAG_ACTION_COPY);

    /* Handler attempting MOVE on external files is clamped to NONE. */
    rep.action = LNV_DRAG_ACTION_MOVE;
    rep.type = 0u;
    wire_act = lnv_xdnd_in_apply_reply_(&st, allowed, rep, &aa, &own_moves);
    LNV_CHECK_EQ_U64(wire_act, 0u);
    LNV_CHECK(!st.accepted && !own_moves);

    /* Handler accepting COPY succeeds. */
    rep.action = LNV_DRAG_ACTION_COPY;
    rep.type = 0u;
    wire_act = lnv_xdnd_in_apply_reply_(&st, allowed, rep, &aa, &own_moves);
    LNV_CHECK_EQ_U64(wire_act, aa.copy);
    LNV_CHECK(st.accepted && st.accepted_action == LNV_DRAG_ACTION_COPY);

    /* Drop transitions to FETCHING. */
    memset(l, 0, sizeof(l));
    l[0] = 500;
    l[2] = 77;
    LNV_CHECK(lnv_xdnd_in_drop_(&st, 10u, l, &ev_time, &accepted, &tidx));
    LNV_CHECK(accepted && tidx == 0u && ev_time == 77u && st.phase == LNV_XDND_IN_FETCHING_);

    /* GNOME/XWayland spurious XdndLeave during FETCHING is ignored. */
    LNV_CHECK(!lnv_xdnd_in_leave_(&st, 10u, l));
    LNV_CHECK_EQ_INT(st.phase, LNV_XDND_IN_FETCHING_);

    /* Window closed mid-fetch returns to IDLE. */
    LNV_CHECK(lnv_xdnd_in_window_closed_(&st, 10u));
    LNV_CHECK_EQ_INT(st.phase, LNV_XDND_IN_IDLE_);
}

LNV_TEST_SUITE(transfer_unix) = {
    { "platform.transfer_unix.recv_basic_and_timeouts", test_recv_basic_and_timeouts },
    { "platform.transfer_unix.recv_untrusted_incr_and_drip", test_recv_untrusted_incr_and_drip },
    { "platform.transfer_unix.types_ranking_wildcards_and_decode", test_types_ranking_wildcards_and_decode },
    { "platform.transfer_unix.xdnd_state_machine_and_forgeries", test_xdnd_state_machine_and_forgeries },
};
LNV_TEST_SUITE_COUNT(transfer_unix);
