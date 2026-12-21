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
} FailAlloc_;

static void *fa_alloc_(void *u, size_t sz, size_t al)
{
    FailAlloc_ *f = (FailAlloc_ *)u;
    if (f->fail_next) {
        f->fail_next = false;
        return NULL;
    }
    if (f->countdown == 0) {
        f->countdown = -1;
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
        return NULL;
    }
    if (f->countdown == 0) {
        f->countdown = -1;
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

    fa_state.base = lnv_default_allocator();
    fa_state.fail_next = false;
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

    /* Highlight cache state convergence. */
    LNV_CHECK_OK(lnv_code_hl_cache_init(&hlc, lnv_default_allocator()));
    LNV_CHECK_OK(lnv_code_hl_cache_resize(&hlc, 4u));
    LNV_CHECK(!lnv_code_hl_cache_commit(&hlc, 0u, 1u));
    LNV_CHECK(!lnv_code_hl_cache_commit(&hlc, 1u, 2u));
    LNV_CHECK(!lnv_code_hl_cache_commit(&hlc, 2u, 3u));
    LNV_CHECK(!lnv_code_hl_cache_commit(&hlc, 3u, 4u));
    /* Edit line 1 (1 -> 2 lines): old lines 2,3 shift to 3,4 keeping prior out_state! */
    LNV_CHECK_OK(lnv_code_hl_cache_apply_edit(&hlc, 1u, 4u, 5u));
    LNV_CHECK(!lnv_code_hl_cache_commit(&hlc, 1u, 99u)); /* invalidated line */
    LNV_CHECK(!lnv_code_hl_cache_commit(&hlc, 2u, 2u));  /* newly inserted line */
    LNV_CHECK(lnv_code_hl_cache_commit(&hlc, 3u, 3u));   /* converged with old line 2! */
    lnv_code_hl_cache_destroy(&hlc);

    lnv_code_buf_destroy(&buf);
}

LNV_TEST_SUITE(code_buf) = {
    {"ext.code_buf.lf_crlf_utf8_and_limits", test_code_buf_lf_crlf_utf8_and_limits},
    {"ext.code_buf.randomized_oracle_and_chunks", test_code_buf_randomized_oracle_and_chunks},
    {"ext.code_buf.oom_find_decor_and_highlight_cache",
     test_code_buf_oom_find_decor_and_highlight_cache},
};
LNV_TEST_SUITE_COUNT(code_buf);
