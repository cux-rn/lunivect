/*
 * Lunivect Ext - unit & oracle tests for CodeEditor piece-tree buffer (RFC-0023 §12.2, T5-EXT-01).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "code_editor_buf.h"

#include <stdlib.h>
#include <string.h>

static uint64_t rng_next_(uint64_t *s)
{
    uint64_t x = *s;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *s = x;
    return x * UINT64_C(0x2545F4914F6CDD1D);
}

typedef struct FailAlloc_ {
    const LnvAllocator *base;
    bool fail_next;
    int countdown;
    uint32_t fail_realloc_count;
    size_t last_fail_bytes;
} FailAlloc_;

static void *fa_alloc_(void *u, size_t sz, size_t al)
{
    FailAlloc_ *f = (FailAlloc_ *)u;
    if (f->fail_next) {
        f->fail_next = false;
        f->last_fail_bytes = sz;
        return NULL;
    }
    if (f->countdown == 0) {
        f->countdown = -1;
        f->last_fail_bytes = sz;
        return NULL;
    }
    if (f->countdown > 0) f->countdown -= 1;
    return f->base->alloc(f->base->user, sz, al);
}

static void *fa_realloc_(void *u, void *p, size_t osz, size_t nsz, size_t al)
{
    FailAlloc_ *f = (FailAlloc_ *)u;
    if (f->fail_next) {
        f->fail_next = false;
        f->fail_realloc_count += 1u;
        f->last_fail_bytes = nsz;
        return NULL;
    }
    if (f->countdown == 0) {
        f->countdown = -1;
        f->fail_realloc_count += 1u;
        f->last_fail_bytes = nsz;
        return NULL;
    }
    if (f->countdown > 0) f->countdown -= 1;
    return f->base->realloc(f->base->user, p, osz, nsz, al);
}

static void fa_free_(void *u, void *p, size_t sz, size_t al)
{
    FailAlloc_ *f = (FailAlloc_ *)u;
    f->base->free(f->base->user, p, sz, al);
}

static void check_oracle_eq_(const LnvCodeBuf *buf, const char *ref, size_t ref_len)
{
    char *got = NULL;
    size_t got_len = 0u;
    uint32_t expected_lines = 1u;
    uint32_t li = 0u;
    size_t i, line_start = 0u;

    LNV_CHECK_OK(lnv_code_buf_verify(buf));
    LNV_CHECK_EQ_U64(lnv_code_buf_byte_length(buf), (uint64_t)ref_len);

    got = (char *)malloc(ref_len + 1u);
    LNV_REQUIRE(got != NULL);
    LNV_CHECK_OK(lnv_code_buf_get_range(buf, 0u, (uint64_t)ref_len, got, ref_len + 1u, &got_len));
    LNV_CHECK_EQ_U64((uint64_t)got_len, (uint64_t)ref_len);
    if (ref_len > 0u) {
        LNV_CHECK(memcmp(got, ref, ref_len) == 0);
    }
    LNV_CHECK_EQ_INT(got[ref_len], '\0');

    for (i = 0u; i < ref_len; ++i) {
        if (ref[i] == '\n') expected_lines += 1u;
    }
    LNV_CHECK_EQ_U64(lnv_code_buf_line_count(buf), expected_lines);

    for (i = 0u; i <= ref_len; ++i) {
        uint32_t actual_line = 0u;
        if (i == ref_len || ref[i] == '\n') {
            uint64_t s = 0u, e = 0u;
            size_t want_len = (i < ref_len ? (i + 1u) : ref_len) - line_start;
            LNV_CHECK_OK(lnv_code_buf_line_range(buf, li, &s, &e));
            LNV_CHECK_EQ_U64(s, (uint64_t)line_start);
            LNV_CHECK_EQ_U64(e, (uint64_t)(line_start + want_len));
            LNV_CHECK_OK(lnv_code_buf_offset_to_line(buf, s, &actual_line));
            LNV_CHECK_EQ_U64(actual_line, li);
            if (want_len > 0u) {
                LNV_CHECK_OK(lnv_code_buf_offset_to_line(buf, e - 1u, &actual_line));
                LNV_CHECK_EQ_U64(actual_line, li);
            }
            li += 1u;
            line_start = i + 1u;
        }
    }
    free(got);
}

static void test_code_buf_lf_crlf_utf8_and_limits(void)
{
    LnvTrackingAllocator ta;
    LnvAllocStats st;
    LnvCodeBuf buf;
    const char *mixed = "alpha\r\nbeta\n\xE4\xB8\xAD\xE6\x96\x87\r\nend";
    size_t mixed_len = strlen(mixed);
    char small[4];
    size_t need = 0u;
    uint64_t s = 0u, e = 0u;
    uint32_t line = 0u;
    const char bad_utf8[] = {'a', (char)0xFFu, 'b'};
    char *big_lines = NULL;

    LNV_REQUIRE(lnv_tracking_allocator_init(&ta, lnv_default_allocator()) == LNV_OK);
    LNV_REQUIRE(lnv_code_buf_init(&buf, &ta.iface) == LNV_OK);

    /* Empty document has 1 line, 0 bytes. */
    check_oracle_eq_(&buf, "", 0u);
    LNV_CHECK_EQ_INT(lnv_code_buf_line_start(&buf, 1u, &s), LNV_ERR_NOT_FOUND);

    /* Preserve mixed LF and CRLF verbatim; CRLF counts as one line break. */
    LNV_CHECK_OK(lnv_code_buf_set_text(&buf, mixed, mixed_len));
    check_oracle_eq_(&buf, mixed, mixed_len);
    LNV_CHECK_EQ_U64(lnv_code_buf_line_count(&buf), 4u);

    /* Small buffer returns LNV_ERR_LIMIT_EXCEEDED and reports exact required bytes. */
    LNV_CHECK_EQ_INT(lnv_code_buf_get_line(&buf, 0u, small, sizeof(small), &need),
                     LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_U64((uint64_t)need, 7u); /* "alpha\r\n" */
    {
        char linebuf[16];
        LNV_CHECK_OK(lnv_code_buf_get_line(&buf, 0u, linebuf, sizeof(linebuf), &need));
        LNV_CHECK_EQ_U64((uint64_t)need, 7u);
        LNV_CHECK(memcmp(linebuf, "alpha\r\n", 8u) == 0);
        LNV_CHECK_OK(lnv_code_buf_get_line(&buf, 2u, linebuf, sizeof(linebuf), &need));
        LNV_CHECK_EQ_U64((uint64_t)need, 8u); /* 中文\r\n */
        LNV_CHECK(memcmp(linebuf, "\xE4\xB8\xAD\xE6\x96\x87\r\n", 9u) == 0);
    }

    /* Split CRLF across pieces explicitly: inserting between \r and \n updates line count cleanly. */
    LNV_CHECK_OK(lnv_code_buf_replace_range(&buf, 6u, 6u, "X", 1u));
    LNV_CHECK_EQ_U64(lnv_code_buf_line_count(&buf), 4u);
    LNV_CHECK_OK(lnv_code_buf_replace_range(&buf, 6u, 7u, "", 0u));
    check_oracle_eq_(&buf, mixed, mixed_len);

    /* Reject mid-codepoint offsets and invalid UTF-8 without modifying buffer. */
    LNV_CHECK_OK(lnv_code_buf_line_range(&buf, 2u, &s, &e));
    LNV_CHECK_EQ_INT(lnv_code_buf_replace_range(&buf, s + 1u, s + 1u, "z", 1u),
                     LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_code_buf_replace_range(&buf, s, s + 1u, "z", 1u),
                     LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_code_buf_set_text(&buf, bad_utf8, sizeof(bad_utf8)),
                     LNV_ERR_INVALID_DATA);
    LNV_CHECK_EQ_INT(lnv_code_buf_replace_range(&buf, 0u, 0u, bad_utf8, sizeof(bad_utf8)),
                     LNV_ERR_INVALID_DATA);
    check_oracle_eq_(&buf, mixed, mixed_len);

    /* Reject 1,000,000 '\n' (1,000,001 lines > MAX_LINES). */
    big_lines = (char *)malloc(LNV_CODE_BUF_MAX_LINES);
    LNV_REQUIRE(big_lines != NULL);
    memset(big_lines, '\n', LNV_CODE_BUF_MAX_LINES);
    LNV_CHECK_EQ_INT(lnv_code_buf_set_text(&buf, big_lines, LNV_CODE_BUF_MAX_LINES),
                     LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(lnv_code_buf_offset_to_line(&buf, mixed_len + 1u, &line),
                     LNV_ERR_INVALID_ARGUMENT);
    free(big_lines);
    check_oracle_eq_(&buf, mixed, mixed_len);

    lnv_code_buf_destroy(&buf);
    lnv_tracking_allocator_stats(&ta, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&ta);
}

static void test_code_buf_randomized_oracle_and_chunks(void)
{
    static const char *const k_frags[] = {
        "abc", "\n", "\r\n", "hello world\n", "fn main() {}\r\n",
        "\xC3\xA9", "\xE4\xB8\xAD", "\xF0\x9F\x98\x80\n", "", "    ",
    };
    LnvTrackingAllocator ta;
    LnvAllocStats st;
    LnvCodeBuf buf;
    char *ref = NULL;
    size_t ref_len = 0u, ref_cap = 16384u;
    uint64_t rng = UINT64_C(0x123456789ABCDEF1);
    uint32_t step;

    LNV_REQUIRE(lnv_tracking_allocator_init(&ta, lnv_default_allocator()) == LNV_OK);
    LNV_REQUIRE(lnv_code_buf_init(&buf, &ta.iface) == LNV_OK);
    ref = (char *)malloc(ref_cap);
    LNV_REQUIRE(ref != NULL);

    /* Start with > 3 chunks (14 KiB) to exercise midpoint chunk builder and cross-piece splits. */
    while (ref_len < 14000u) {
        const char *line = "line_data_0123456789abcdef\r\n";
        size_t l = strlen(line);
        memcpy(ref + ref_len, line, l);
        ref_len += l;
    }
    LNV_CHECK_OK(lnv_code_buf_set_text(&buf, ref, ref_len));
    check_oracle_eq_(&buf, ref, ref_len);

    for (step = 0u; step < 300u; ++step) {
        uint64_t r = rng_next_(&rng);
        size_t a = (ref_len > 0u) ? (size_t)(r % (ref_len + 1u)) : 0u;
        size_t b = (ref_len > 0u) ? (size_t)((r >> 16) % (ref_len + 1u)) : 0u;
        const char *ins = k_frags[(r >> 32) % (sizeof(k_frags) / sizeof(k_frags[0]))];
        size_t ins_len = strlen(ins);
        size_t tmp;
        if (a > b) {
            tmp = a;
            a = b;
            b = tmp;
        }
        /* Snap offsets to UTF-8 codepoint boundaries in reference buffer. */
        while (a < ref_len && ((uint8_t)ref[a] & 0xC0u) == 0x80u) a += 1u;
        while (b < ref_len && ((uint8_t)ref[b] & 0xC0u) == 0x80u) b += 1u;
        if (a > b) b = a;

        if (ref_len - (b - a) + ins_len >= ref_cap) {
            size_t new_cap = ref_cap * 2u;
            char *nr = (char *)realloc(ref, new_cap);
            LNV_REQUIRE(nr != NULL);
            ref = nr;
            ref_cap = new_cap;
        }
        LNV_CHECK_OK(lnv_code_buf_replace_range(&buf, (uint64_t)a, (uint64_t)b, ins, ins_len));
        memmove(ref + a + ins_len, ref + b, ref_len - b);
        if (ins_len > 0u) memcpy(ref + a, ins, ins_len);
        ref_len = ref_len - (b - a) + ins_len;

        if ((step % 10u) == 0u || step == 299u) {
            check_oracle_eq_(&buf, ref, ref_len);
        }
    }

    free(ref);
    lnv_code_buf_destroy(&buf);
    lnv_tracking_allocator_stats(&ta, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&ta);
}

static void test_code_buf_oom_find_decor_and_highlight_cache(void)
{
    FailAlloc_ fa_state;
    LnvAllocator fa;
    LnvCodeBuf buf;
    const char *doc = "Foo foo_bar FOO baz\nsecond Foo line";
    uint64_t s = 0u, e = 0u;
    bool found = false;
    LnvCodeBufDecor decors[4];
    uint32_t count;
    LnvCodeHighlightCache hlc;

    memset(&fa_state, 0, sizeof(fa_state));
    fa_state.base = lnv_default_allocator();
    fa_state.countdown = -1;
    fa = lnv_allocator_init();
    fa.alloc = fa_alloc_;
    fa.realloc = fa_realloc_;
    fa.free = fa_free_;
    fa.user = &fa_state;

    LNV_REQUIRE(lnv_code_buf_init(&buf, &fa) == LNV_OK);
    LNV_CHECK_OK(lnv_code_buf_set_text(&buf, doc, strlen(doc)));

    /* OOM on set_text leaves prior content completely intact. */
    fa_state.fail_next = true;
    LNV_CHECK_EQ_INT(lnv_code_buf_set_text(&buf, "replacement", 11u), LNV_ERR_OUT_OF_MEMORY);
    check_oracle_eq_(&buf, doc, strlen(doc));

    /* Find: case-sensitive, whole-word, case-insensitive, wrap. */
    LNV_CHECK_OK(lnv_code_buf_find_next(&buf, "Foo", 3u, 0u,
                                        LNV_CODE_BUF_FIND_CASE_SENSITIVE | LNV_CODE_BUF_FIND_WHOLE_WORD,
                                        false, &s, &e, &found));
    LNV_CHECK(found);
    LNV_CHECK_EQ_U64(s, 0u);
    LNV_CHECK_EQ_U64(e, 3u);

    /* From byte 1 without wrap skips foo_bar and FOO, matches line 2 Foo. */
    LNV_CHECK_OK(lnv_code_buf_find_next(&buf, "Foo", 3u, 1u,
                                        LNV_CODE_BUF_FIND_CASE_SENSITIVE | LNV_CODE_BUF_FIND_WHOLE_WORD,
                                        false, &s, &e, &found));
    LNV_CHECK(found);
    LNV_CHECK_EQ_U64(s, 27u);

    /* Case-insensitive whole-word from byte 1 hits FOO (12..15). */
    LNV_CHECK_OK(lnv_code_buf_find_next(&buf, "foo", 3u, 1u, LNV_CODE_BUF_FIND_WHOLE_WORD,
                                        false, &s, &e, &found));
    LNV_CHECK(found);
    LNV_CHECK_EQ_U64(s, 12u);
    LNV_CHECK_EQ_U64(e, 15u);

    /* Wrap from end lands at byte 0. */
    LNV_CHECK_OK(lnv_code_buf_find_next(&buf, "Foo", 3u, 30u,
                                        LNV_CODE_BUF_FIND_CASE_SENSITIVE, true, &s, &e, &found));
    LNV_CHECK(found);
    LNV_CHECK_EQ_U64(s, 0u);

    /* Decoration shifting: before, deleted, partial-right, after. */
    memset(decors, 0, sizeof(decors));
    decors[0].start_byte = 0u;  decors[0].len_bytes = 3u;  /* strictly before [5, 10) */
    decors[1].start_byte = 6u;  decors[1].len_bytes = 2u;  /* inside [5, 10) -> dropped */
    decors[2].start_byte = 8u;  decors[2].len_bytes = 5u;  /* overlaps tail -> [7, 10) */
    decors[3].start_byte = 15u; decors[3].len_bytes = 4u;  /* after -> shifted -3 to [12, 16) */
    count = lnv_code_decor_shift(decors, 4u, 5u, 5u, 2u, 32u);
    LNV_CHECK_EQ_U64(count, 3u);
    LNV_CHECK_EQ_U64(decors[0].start_byte, 0u);  LNV_CHECK_EQ_U64(decors[0].len_bytes, 3u);
    LNV_CHECK_EQ_U64(decors[1].start_byte, 7u);  LNV_CHECK_EQ_U64(decors[1].len_bytes, 3u);
    LNV_CHECK_EQ_U64(decors[2].start_byte, 12u); LNV_CHECK_EQ_U64(decors[2].len_bytes, 4u);

    /* Decoration shifting: unsigned overflow safety (ds = 2^63, delta = -1). */
    {
        LnvCodeBufDecor hi = { (1ULL << 63), 4u, 0u, 0u, 0u };
        uint32_t hn = lnv_code_decor_shift(&hi, 1u, 0u, 1u, 0u, UINT64_MAX);
        LNV_CHECK_EQ_U64(hn, 1u);
        LNV_CHECK_EQ_U64(hi.start_byte, (1ULL << 63) - 1u);
        LNV_CHECK_EQ_U64(hi.len_bytes, 4u);
    }

    /* Highlight cache state convergence: grow, same-count multi-line replace, shrink, mismatch. */
    LNV_CHECK_OK(lnv_code_hl_cache_init(&hlc, lnv_default_allocator()));
    LNV_CHECK_OK(lnv_code_hl_cache_resize(&hlc, 4u));
    LNV_CHECK(!lnv_code_hl_cache_commit(&hlc, 0u, 1u));
    LNV_CHECK(!lnv_code_hl_cache_commit(&hlc, 1u, 2u));
    LNV_CHECK(!lnv_code_hl_cache_commit(&hlc, 2u, 3u));
    LNV_CHECK(!lnv_code_hl_cache_commit(&hlc, 3u, 4u));
    /* Mismatched old_line_count MUST fail with INVALID_ARGUMENT. */
    LNV_CHECK_EQ_INT(lnv_code_hl_cache_apply_edit(&hlc, 1u, 1u, 2u, 99u, 100u),
                     LNV_ERR_INVALID_ARGUMENT);
    /* Grow: edit line 1 (1 -> 2 lines): old lines 2,3 shift to 3,4 keeping prior out_state. */
    LNV_CHECK_OK(lnv_code_hl_cache_apply_edit(&hlc, 1u, 1u, 2u, 4u, 5u));
    LNV_CHECK(!lnv_code_hl_cache_commit(&hlc, 1u, 2u));  /* invalidated line */
    LNV_CHECK(!lnv_code_hl_cache_commit(&hlc, 2u, 2u));  /* newly inserted line */
    LNV_CHECK(lnv_code_hl_cache_commit(&hlc, 3u, 3u));   /* converged with old line 2! */
    LNV_CHECK(lnv_code_hl_cache_commit(&hlc, 4u, 4u));   /* converged with old line 3! */
    /* Same-count multi-line replace: lines 1..3 (3 -> 3): ALL 3 MUST be invalidated. */
    LNV_CHECK_OK(lnv_code_hl_cache_apply_edit(&hlc, 1u, 3u, 3u, 5u, 5u));
    LNV_CHECK(!lnv_code_hl_cache_commit(&hlc, 1u, 2u));
    LNV_CHECK(!lnv_code_hl_cache_commit(&hlc, 2u, 2u));
    LNV_CHECK(!lnv_code_hl_cache_commit(&hlc, 3u, 3u));
    LNV_CHECK(lnv_code_hl_cache_commit(&hlc, 4u, 4u));   /* tail untouched & converges */
    /* Shrink: lines 1..3 (3 -> 2): both post-edit lines invalidated, tail shifts to 3. */
    LNV_CHECK_OK(lnv_code_hl_cache_apply_edit(&hlc, 1u, 3u, 2u, 5u, 4u));
    LNV_CHECK(!lnv_code_hl_cache_commit(&hlc, 1u, 2u));
    LNV_CHECK(!lnv_code_hl_cache_commit(&hlc, 2u, 2u));
    LNV_CHECK(lnv_code_hl_cache_commit(&hlc, 3u, 4u));   /* old line 4 shifted to 3 */
    lnv_code_hl_cache_destroy(&hlc);

    lnv_code_buf_destroy(&buf);
}

static void test_code_buf_large_insert_compaction_oom_and_find_limits(void)
{
    FailAlloc_ fa_state;
    LnvAllocator fa;
    LnvCodeBuf buf;
    size_t big_len = 12000u; /* > 4 KiB default chunk size */
    char *big = (char *)malloc(big_len);
    char *got = (char *)malloc(big_len + 64u);
    size_t got_len = 0u, i;
    uint64_t fs = 0u, fe = 0u;
    bool found = false;
    char *bad_huge;
    char *kmp_doc;
    char kmp_needle[LNV_CODE_BUF_MAX_FIND_NEEDLE];
    char too_long[LNV_CODE_BUF_MAX_FIND_NEEDLE + 1u];

    LNV_REQUIRE(big != NULL && got != NULL);
    for (i = 0u; i < big_len; ++i) {
        big[i] = (i % 97u == 96u) ? '\n' : (char)('a' + (i % 26u));
    }
    /* Put a UTF-8 3-byte codepoint crossing the 4096-byte chunk boundary. */
    big[4095] = (char)0xE4u;
    big[4096] = (char)0xB8u;
    big[4097] = (char)0xADu;

    memset(&fa_state, 0, sizeof(fa_state));
    fa_state.base = lnv_default_allocator();
    fa_state.countdown = -1;
    fa = lnv_allocator_init();
    fa.alloc = fa_alloc_;
    fa.realloc = fa_realloc_;
    fa.free = fa_free_;
    fa.user = &fa_state;

    LNV_REQUIRE(lnv_code_buf_init(&buf, &fa) == LNV_OK);
    LNV_CHECK_OK(lnv_code_buf_set_text(&buf, "start\nend", 9u));

    /* 1) Multi-chunk >4 KiB insert and cross-chunk UTF-8 find. */
    LNV_CHECK_OK(lnv_code_buf_replace_range(&buf, 6u, 6u, big, big_len));
    LNV_CHECK_OK(lnv_code_buf_verify(&buf));
    LNV_CHECK_OK(lnv_code_buf_get_range(&buf, 6u, 6u + big_len, got, big_len + 64u, &got_len));
    LNV_CHECK_EQ_U64(got_len, big_len);
    LNV_CHECK(memcmp(got, big, big_len) == 0);
    LNV_CHECK_OK(lnv_code_buf_find_next(&buf, "\xE4\xB8\xAD", 3u, 0u,
                                        LNV_CODE_BUF_FIND_CASE_SENSITIVE, false, &fs, &fe, &found));
    LNV_CHECK(found);
    LNV_CHECK_EQ_U64(fs, 6u + 4095u);
    LNV_CHECK_EQ_U64(fe, 6u + 4098u);

    /* 2) replace_range OOM rollback: fail on add_buf, then deterministically fail on node-pool growth. */
    {
        uint64_t pre_len = lnv_code_buf_byte_length(&buf);
        char *snap_before = (char *)malloc((size_t)pre_len + 1u);
        size_t snap_got = 0u;
        uint32_t old_node_cap;
        uint32_t split_guard;

        LNV_REQUIRE(snap_before != NULL);
        LNV_CHECK_OK(lnv_code_buf_get_range(&buf, 0u, pre_len, snap_before, (size_t)pre_len + 1u, &snap_got));
        LNV_CHECK_EQ_U64((uint64_t)snap_got, pre_len);

        /* 2a) Fail on add_buf growth -> exact text unchanged. */
        fa_state.countdown = 0;
        LNV_CHECK_EQ_INT(lnv_code_buf_replace_range(&buf, 0u, 5u, big, 8192u), LNV_ERR_OUT_OF_MEMORY);
        fa_state.countdown = -1;
        check_oracle_eq_(&buf, snap_before, (size_t)pre_len);
        free(snap_before);

        /* 2b) Fill node pool cleanly so free_head == 0 and tail_free < 5 (1-byte insert reserves chunks + 4 = 5 nodes)
         *     with add_buf headroom so add_buf does not reallocate. */
        for (split_guard = 0u; split_guard < 512u; ++split_guard) {
            uint64_t tail_free = (buf.node_cap > buf.node_used) ? (buf.node_cap - buf.node_used) : 0u;
            if (buf.free_head == 0u && tail_free < 5u && (buf.add_cap - buf.add_len) >= 4u) {
                break;
            }
            /* Split inside the large ASCII segment (offset grows cleanly away from UTF-8 bytes at 4095). */
            LNV_CHECK_OK(lnv_code_buf_replace_range(&buf, 10u + (uint64_t)(split_guard * 2u),
                                                    10u + (uint64_t)(split_guard * 2u), "Z", 1u));
        }
        LNV_REQUIRE(buf.free_head == 0u);
        LNV_REQUIRE(buf.node_cap > buf.node_used && (buf.node_cap - buf.node_used) < 5u);
        LNV_REQUIRE((buf.add_cap - buf.add_len) >= 4u);

        old_node_cap = buf.node_cap;
        pre_len = lnv_code_buf_byte_length(&buf);
        snap_before = (char *)malloc((size_t)pre_len + 1u);
        LNV_REQUIRE(snap_before != NULL);
        LNV_CHECK_OK(lnv_code_buf_get_range(&buf, 0u, pre_len, snap_before, (size_t)pre_len + 1u, &snap_got));
        LNV_CHECK_EQ_U64((uint64_t)snap_got, pre_len);

        /* Next 1-byte mid-piece insert reserves 5 nodes (no add_buf growth) -> MUST fail node-pool realloc. */
        fa_state.fail_realloc_count = 0u;
        fa_state.last_fail_bytes = 0u;
        fa_state.fail_next = true;
        LNV_CHECK_EQ_INT(lnv_code_buf_replace_range(&buf, 2000u, 2000u, "Q", 1u), LNV_ERR_OUT_OF_MEMORY);
        fa_state.fail_next = false;
        LNV_CHECK_EQ_U64(fa_state.fail_realloc_count, 1u);
        LNV_CHECK_EQ_U64(fa_state.last_fail_bytes, (size_t)(old_node_cap * 2u) * sizeof(LnvCodeBufNode_));
        LNV_CHECK_EQ_U64(buf.node_cap, old_node_cap);
        check_oracle_eq_(&buf, snap_before, (size_t)pre_len);
        free(snap_before);
    }

    /* 3) Oversized invalid UTF-8 checks size limit BEFORE UTF-8 validation. */
    bad_huge = (char *)malloc((size_t)LNV_CODE_BUF_MAX_BYTES + 16u);
    LNV_REQUIRE(bad_huge != NULL);
    memset(bad_huge, 0xFF, (size_t)LNV_CODE_BUF_MAX_BYTES + 16u);
    LNV_CHECK_EQ_INT(lnv_code_buf_replace_range(&buf, 0u, 0u, bad_huge,
                                                (size_t)LNV_CODE_BUF_MAX_BYTES + 16u),
                     LNV_ERR_LIMIT_EXCEEDED);
    free(bad_huge);

    /* 4) Needle length cap and linear-time KMP on worst-case repetitive input. */
    memset(too_long, 'a', sizeof(too_long));
    LNV_CHECK_EQ_INT(lnv_code_buf_find_next(&buf, too_long, sizeof(too_long), 0u,
                                            LNV_CODE_BUF_FIND_CASE_SENSITIVE, false,
                                            &fs, &fe, &found),
                     LNV_ERR_LIMIT_EXCEEDED);
    kmp_doc = (char *)malloc(65536u);
    LNV_REQUIRE(kmp_doc != NULL);
    memset(kmp_doc, 'a', 65536u);
    memset(kmp_needle, 'a', sizeof(kmp_needle) - 1u);
    kmp_needle[sizeof(kmp_needle) - 1u] = 'b';
    LNV_CHECK_OK(lnv_code_buf_set_text(&buf, kmp_doc, 65536u));
    LNV_CHECK_OK(lnv_code_buf_find_next(&buf, kmp_needle, sizeof(kmp_needle), 0u,
                                        LNV_CODE_BUF_FIND_CASE_SENSITIVE, false,
                                        &fs, &fe, &found));
    LNV_CHECK(!found);
    /* Wrap match crossing from_byte. */
    LNV_CHECK_OK(lnv_code_buf_set_text(&buf, "xxabxx", 6u));
    LNV_CHECK_OK(lnv_code_buf_find_next(&buf, "ab", 2u, 3u,
                                        LNV_CODE_BUF_FIND_CASE_SENSITIVE, true,
                                        &fs, &fe, &found));
    LNV_CHECK(found);
    LNV_CHECK_EQ_U64(fs, 2u);
    LNV_CHECK_EQ_U64(fe, 4u);
    free(kmp_doc);

    /* 5) Compaction trigger: push add_len past LNV_CODE_BUF_COMPACT_MIN_ADD and > 2 * total. */
    {
        size_t chunk_sz = 1u * 1024u * 1024u;
        char *churn = (char *)malloc(chunk_sz);
        size_t iter;
        LNV_REQUIRE(churn != NULL);
        memset(churn, 'q', chunk_sz);
        LNV_CHECK_OK(lnv_code_buf_set_text(&buf, "seed", 4u));
        for (iter = 0u; iter < (LNV_CODE_BUF_COMPACT_MIN_ADD / chunk_sz) + 2u; ++iter) {
            LNV_CHECK_OK(lnv_code_buf_replace_range(&buf, 0u, lnv_code_buf_byte_length(&buf),
                                                    churn, chunk_sz));
            if (buf.add_len == 0u) break;
        }
        LNV_CHECK_EQ_U64(buf.add_len, 0u); /* compaction actually ran */
        LNV_CHECK_OK(lnv_code_buf_verify(&buf));
        LNV_CHECK_EQ_U64(lnv_code_buf_byte_length(&buf), (uint64_t)chunk_sz);
        free(churn);
    }

    lnv_code_buf_destroy(&buf);
    free(got);
    free(big);
}

LNV_TEST_SUITE(code_buf) = {
    {"ext.code_buf.lf_crlf_utf8_and_limits", test_code_buf_lf_crlf_utf8_and_limits},
    {"ext.code_buf.randomized_oracle_and_chunks", test_code_buf_randomized_oracle_and_chunks},
    {"ext.code_buf.oom_find_decor_and_highlight_cache",
     test_code_buf_oom_find_decor_and_highlight_cache},
    {"ext.code_buf.large_insert_compaction_oom_and_find_limits",
     test_code_buf_large_insert_compaction_oom_and_find_limits},
};
LNV_TEST_SUITE_COUNT(code_buf);
