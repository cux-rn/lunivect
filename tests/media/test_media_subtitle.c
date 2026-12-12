/*
 * Lunivect Media tests - SRT / WebVTT subtitle parser, zero-alloc query & player clock binding
 * (T4-MED-03, ADR-0017 OQ-2, RFC-0019 §4).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/media.h"
#if defined(LNV_HAS_UI)
#  include "lunivect/media_ui.h"
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool utf8_is_valid_(const char *s, size_t n)
{
    size_t i = 0u;
    while (i < n) {
        uint8_t b = (uint8_t)s[i];
        if (b < 0x80u) {
            i++;
        } else if ((b & 0xE0u) == 0xC0u) {
            if (i + 1u >= n || b < 0xC2u || ((uint8_t)s[i + 1u] & 0xC0u) != 0x80u) return false;
            i += 2u;
        } else if ((b & 0xF0u) == 0xE0u) {
            uint32_t cp;
            if (i + 2u >= n || ((uint8_t)s[i + 1u] & 0xC0u) != 0x80u || ((uint8_t)s[i + 2u] & 0xC0u) != 0x80u) {
                return false;
            }
            cp = ((uint32_t)(b & 0x0Fu) << 12) | ((uint32_t)((uint8_t)s[i + 1u] & 0x3Fu) << 6) |
                 (uint32_t)((uint8_t)s[i + 2u] & 0x3Fu);
            if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) return false;
            i += 3u;
        } else if ((b & 0xF8u) == 0xF0u) {
            uint32_t cp;
            if (i + 3u >= n || ((uint8_t)s[i + 1u] & 0xC0u) != 0x80u || ((uint8_t)s[i + 2u] & 0xC0u) != 0x80u ||
                ((uint8_t)s[i + 3u] & 0xC0u) != 0x80u) {
                return false;
            }
            cp = ((uint32_t)(b & 0x07u) << 18) | ((uint32_t)((uint8_t)s[i + 1u] & 0x3Fu) << 12) |
                 ((uint32_t)((uint8_t)s[i + 2u] & 0x3Fu) << 6) | (uint32_t)((uint8_t)s[i + 3u] & 0x3Fu);
            if (cp < 0x10000u || cp > 0x10FFFFu) return false;
            i += 4u;
        } else {
            return false;
        }
    }
    return true;
}

static void test_media_subtitle_srt_tags_entities_utf8(void)
{
    /* UTF-8 BOM + CRLF + nested allowlisted tags + unclosed tag + disallowed tags + SSA tag + entities + bad UTF-8 + CJK/RTL */
    static const uint8_t raw[] =
        "\xEF\xBB\xBF"
        "1\r\n"
        "00:00:01,500 --> 00:00:04,250\r\n"
        "{\\an8}<b>Hello <i>world</i></b> &amp; &lt;ok&gt; &nbsp;<script>alert(1)</script><font color=\"#FF8000\">Orange\r\n"
        "\r\n"
        "2\r\n"
        "00:00:05,000 --> 00:00:08,000\r\n"
        "<u>\xE4\xB8\xAD\xE6\x96\x87 \xD9\x85\xD8\xB1\xD8\xAD\xD8\xA8\xD8\xA7 \xFF\xFE</u><img src=x> <b\r\n";

    LnvContext *ctx = NULL;
    LnvMediaSubtitleTrack *tr = NULL;
    LnvMediaSubtitleTrackInfo info;
    LnvMediaSubtitleCue c0, c1;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_media_subtitle_open_memory(ctx, raw, sizeof(raw) - 1u, LNV_MEDIA_SUBTITLE_AUTO, &tr) == LNV_OK);
    LNV_REQUIRE(lnv_media_subtitle_info(tr, &info) == LNV_OK);
    LNV_CHECK_EQ_INT(info.format, LNV_MEDIA_SUBTITLE_SRT);
    LNV_CHECK_EQ_U64(info.cue_count, 2u);
    LNV_CHECK(info.duration_ns == 8000000000LL);
    LNV_CHECK(!info.truncated);

    LNV_REQUIRE(lnv_media_subtitle_cue_at(tr, 0u, &c0) == LNV_OK);
    LNV_CHECK(c0.start_ns == 1500000000LL);
    LNV_CHECK(c0.end_ns == 4250000000LL);
    LNV_CHECK(utf8_is_valid_(c0.utf8, c0.utf8_size));
    LNV_CHECK(strstr(c0.utf8, "<script>") == NULL);
    LNV_CHECK(strstr(c0.utf8, "\\an8") == NULL);
    /* Decoded text: "Hello world & <ok> \xC2\xA0alert(1)Orange" */
    LNV_CHECK(strcmp(c0.utf8, "Hello world & <ok> \xC2\xA0" "alert(1)Orange") == 0);
    LNV_CHECK_EQ_U64(c0.span_count, 3u);
    if (c0.span_count == 3u) {
        /* "Hello " -> BOLD */
        LNV_CHECK_EQ_U64(c0.spans[0].byte_offset, 0u);
        LNV_CHECK_EQ_U64(c0.spans[0].byte_len, 6u);
        LNV_CHECK_EQ_U64(c0.spans[0].flags, LNV_MEDIA_SUB_STYLE_BOLD);
        /* "world" -> BOLD | ITALIC */
        LNV_CHECK_EQ_U64(c0.spans[1].byte_offset, 6u);
        LNV_CHECK_EQ_U64(c0.spans[1].byte_len, 5u);
        LNV_CHECK_EQ_U64(c0.spans[1].flags, LNV_MEDIA_SUB_STYLE_BOLD | LNV_MEDIA_SUB_STYLE_ITALIC);
        /* "Orange" (unclosed <font> auto-closed at cue end) -> COLOR #FF8000 */
        LNV_CHECK_EQ_U64(c0.spans[2].byte_len, 6u);
        LNV_CHECK_EQ_U64(c0.spans[2].flags, LNV_MEDIA_SUB_STYLE_COLOR);
        LNV_CHECK_EQ_U64(c0.spans[2].color.r, 255u);
        LNV_CHECK_EQ_U64(c0.spans[2].color.g, 128u);
        LNV_CHECK_EQ_U64(c0.spans[2].color.b, 0u);
    }

    LNV_REQUIRE(lnv_media_subtitle_cue_at(tr, 1u, &c1) == LNV_OK);
    LNV_CHECK(utf8_is_valid_(c1.utf8, c1.utf8_size));
    /* Invalid \xFF\xFE replaced with two U+FFFD (\xEF\xBF\xBD) sequences, <img> and unclosed <b stripped. */
    LNV_CHECK(strstr(c1.utf8, "\xEF\xBF\xBD\xEF\xBF\xBD") != NULL);
    LNV_CHECK(strstr(c1.utf8, "<img") == NULL);
    LNV_CHECK(strstr(c1.utf8, "<b") == NULL);
    LNV_CHECK_EQ_U64(c1.span_count, 1u);
    if (c1.span_count == 1u) {
        LNV_CHECK_EQ_U64(c1.spans[0].flags, LNV_MEDIA_SUB_STYLE_UNDERLINE);
    }

    lnv_media_subtitle_destroy(tr);
    lnv_context_destroy(ctx);
}

static void test_media_subtitle_webvtt_blocks_settings_and_colors(void)
{
    static const char vtt[] =
        "WEBVTT - Sample Track\n"
        "\n"
        "NOTE This comment block\n"
        "00:00:00.000 --> 00:00:10.000\n"
        "must not become a cue.\n"
        "\n"
        "STYLE\n"
        "::cue { color: lime; }\n"
        "\n"
        "REGION\n"
        "id:top\n"
        "\n"
        "cue-id-1\n"
        "00:02.000 --> 00:05.500 align:start line:15%\n"
        "<v Alice><c.yellow>Top</c> <00:03.000><c.cyan>Line</c>\n"
        "\n"
        "00:03.000 --> 00:06.000 align:end line:85.5%\n"
        "Right side\n";

    LnvContext *ctx = NULL;
    LnvMediaSubtitleTrack *tr = NULL;
    LnvMediaSubtitleTrackInfo info;
    LnvMediaSubtitleCue c0, c1;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_media_subtitle_open_memory(ctx, vtt, strlen(vtt), LNV_MEDIA_SUBTITLE_AUTO, &tr) == LNV_OK);
    LNV_REQUIRE(lnv_media_subtitle_info(tr, &info) == LNV_OK);
    LNV_CHECK_EQ_INT(info.format, LNV_MEDIA_SUBTITLE_WEBVTT);
    LNV_CHECK_EQ_U64(info.cue_count, 2u);

    LNV_REQUIRE(lnv_media_subtitle_cue_at(tr, 0u, &c0) == LNV_OK);
    LNV_CHECK(c0.start_ns == 2000000000LL);
    LNV_CHECK(c0.end_ns == 5500000000LL);
    LNV_CHECK_EQ_INT(c0.align, LNV_MEDIA_SUB_ALIGN_START);
    LNV_CHECK(fabsf(c0.line_percent - 15.0f) < 0.01f);
    LNV_CHECK(strcmp(c0.utf8, "Top Line") == 0);
    LNV_CHECK_EQ_U64(c0.span_count, 2u);
    if (c0.span_count == 2u) {
        LNV_CHECK_EQ_U64(c0.spans[0].color.r, 255u);
        LNV_CHECK_EQ_U64(c0.spans[0].color.g, 255u);
        LNV_CHECK_EQ_U64(c0.spans[0].color.b, 0u);
        LNV_CHECK_EQ_U64(c0.spans[1].color.r, 0u);
        LNV_CHECK_EQ_U64(c0.spans[1].color.g, 255u);
        LNV_CHECK_EQ_U64(c0.spans[1].color.b, 255u);
    }

    LNV_REQUIRE(lnv_media_subtitle_cue_at(tr, 1u, &c1) == LNV_OK);
    LNV_CHECK_EQ_INT(c1.align, LNV_MEDIA_SUB_ALIGN_END);
    LNV_CHECK(fabsf(c1.line_percent - 85.5f) < 0.01f);

    lnv_media_subtitle_destroy(tr);
    lnv_context_destroy(ctx);
}

static void test_media_subtitle_limits_and_truncation(void)
{
    LnvContext *ctx = NULL;
    LnvMediaSubtitleTrack *tr = NULL;
    LnvMediaSubtitleTrackInfo info;
    LnvMediaSubtitleCue cue;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);

    /* 1. > 4 MiB file rejected with LNV_ERR_LIMIT_EXCEEDED */
    {
        uint8_t dummy = 0u;
        LNV_CHECK_EQ_INT(
            lnv_media_subtitle_open_memory(ctx, &dummy, LNV_MEDIA_MAX_SUBTITLE_FILE_BYTES + 1u,
                                           LNV_MEDIA_SUBTITLE_SRT, &tr),
            LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(tr == NULL);
    }

    /* 2. Single cue > 4 KiB (with 3-byte CJK chars) truncated at valid UTF-8 codepoint boundary + flag */
    {
        size_t cap = 6000u;
        char *buf = (char *)malloc(cap);
        size_t p = 0u;
        int i;
        LNV_REQUIRE(buf != NULL);
        p += (size_t)snprintf(buf + p, cap - p, "1\n00:00:00,000 --> 00:00:02,000\n");
        for (i = 0; i < 1600; ++i) { /* 1600 * 3 = 4800 bytes > 4096 */
            memcpy(buf + p, "\xE4\xB8\xAD", 3u);
            p += 3u;
        }
        LNV_REQUIRE(lnv_media_subtitle_open_memory(ctx, buf, p, LNV_MEDIA_SUBTITLE_SRT, &tr) == LNV_OK);
        LNV_REQUIRE(lnv_media_subtitle_info(tr, &info) == LNV_OK);
        LNV_CHECK(info.truncated);
        LNV_CHECK((info.truncated_flags & LNV_MEDIA_SUB_TRUNC_CUE_BYTES) != 0u);
        LNV_REQUIRE(lnv_media_subtitle_cue_at(tr, 0u, &cue) == LNV_OK);
        LNV_CHECK(cue.utf8_size <= LNV_MEDIA_MAX_SUBTITLE_CUE_BYTES);
        LNV_CHECK(cue.utf8_size % 3u == 0u);
        LNV_CHECK(utf8_is_valid_(cue.utf8, cue.utf8_size));
        lnv_media_subtitle_destroy(tr);
        free(buf);
    }

    /* 3. > 16 nested tags + > 64 spans in one cue -> both truncation flags set */
    {
        size_t cap = 4096u;
        char *buf = (char *)malloc(cap);
        size_t p = 0u;
        int i;
        LNV_REQUIRE(buf != NULL);
        p += (size_t)snprintf(buf + p, cap - p, "1\n00:00:00,000 --> 00:00:05,000\n");
        for (i = 0; i < 20; ++i) p += (size_t)snprintf(buf + p, cap - p, "<b>");
        p += (size_t)snprintf(buf + p, cap - p, "Deep");
        for (i = 0; i < 20; ++i) p += (size_t)snprintf(buf + p, cap - p, "</b>");
        for (i = 0; i < 70; ++i) {
            p += (size_t)snprintf(buf + p, cap - p, "<i>x</i>y");
        }
        LNV_REQUIRE(lnv_media_subtitle_open_memory(ctx, buf, p, LNV_MEDIA_SUBTITLE_SRT, &tr) == LNV_OK);
        LNV_REQUIRE(lnv_media_subtitle_info(tr, &info) == LNV_OK);
        LNV_CHECK(info.truncated);
        LNV_CHECK((info.truncated_flags & LNV_MEDIA_SUB_TRUNC_TAG_DEPTH) != 0u);
        LNV_CHECK((info.truncated_flags & LNV_MEDIA_SUB_TRUNC_SPAN_COUNT) != 0u);
        LNV_REQUIRE(lnv_media_subtitle_cue_at(tr, 0u, &cue) == LNV_OK);
        LNV_CHECK_EQ_U64(cue.span_count, LNV_MEDIA_MAX_SUBTITLE_SPANS_PER_CUE);
        lnv_media_subtitle_destroy(tr);
        free(buf);
    }

    /* 4. > 65,536 cues -> capped at 65,536 with LNV_MEDIA_SUB_TRUNC_CUE_COUNT (fits inside 4 MiB) */
    {
        /* Each compact VTT cue "00:00.0-->00:00.1\nx\n\n" is 21 bytes; 65540 * 21 ~ 1.38 MiB < 4 MiB. */
        const uint32_t total = LNV_MEDIA_MAX_SUBTITLE_CUES + 10u;
        size_t cap = (size_t)total * 24u + 64u;
        char *buf = (char *)malloc(cap);
        size_t p = 0u;
        uint32_t i;
        LNV_REQUIRE(buf != NULL);
        p += (size_t)snprintf(buf + p, cap - p, "WEBVTT\n\n");
        for (i = 0u; i < total; ++i) {
            p += (size_t)snprintf(buf + p, cap - p, "00:00.0-->00:00.1\nx\n\n");
        }
        LNV_REQUIRE(p <= LNV_MEDIA_MAX_SUBTITLE_FILE_BYTES);
        LNV_REQUIRE(lnv_media_subtitle_open_memory(ctx, buf, p, LNV_MEDIA_SUBTITLE_WEBVTT, &tr) == LNV_OK);
        LNV_REQUIRE(lnv_media_subtitle_info(tr, &info) == LNV_OK);
        LNV_CHECK(info.truncated);
        LNV_CHECK((info.truncated_flags & LNV_MEDIA_SUB_TRUNC_CUE_COUNT) != 0u);
        LNV_CHECK_EQ_U64(info.cue_count, LNV_MEDIA_MAX_SUBTITLE_CUES);
        lnv_media_subtitle_destroy(tr);
        free(buf);
    }

    lnv_context_destroy(ctx);
}

/* Regression: a cue line with many "{\" and no closing '}' used to rescan to the end of the line for every
 * "{\" (O(N^2)); 256 KiB took seconds. The scan must stay linear. */
static void test_media_subtitle_unclosed_override_tags_linear(void)
{
    LnvContext *ctx = NULL;
    LnvMediaSubtitleTrack *tr = NULL;
    const char *head = "1\n00:00:00,000 --> 00:00:01,000\n";
    size_t head_len = strlen(head);
    size_t pairs = 128u * 1024u; /* 256 KiB of "{\" */
    size_t len = head_len + pairs * 2u + 1u;
    char *buf = (char *)malloc(len);
    size_t i;
    int64_t t0;
    int64_t elapsed;

    LNV_REQUIRE(buf != NULL);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    memcpy(buf, head, head_len);
    for (i = 0u; i < pairs; ++i) {
        buf[head_len + i * 2u] = '{';
        buf[head_len + i * 2u + 1u] = '\\';
    }
    buf[len - 1u] = '\n';

    t0 = lnv_time_now_ns();
    LNV_CHECK_OK(lnv_media_subtitle_open_memory(ctx, buf, len, LNV_MEDIA_SUBTITLE_SRT, &tr));
    elapsed = lnv_time_now_ns() - t0;
    LNV_CHECK(elapsed < 1000 * LNV_NS_PER_MS);

    lnv_media_subtitle_destroy(tr);
    lnv_context_destroy(ctx);
    free(buf);
}

static void test_media_subtitle_query_zero_alloc_and_player_binding(void)
{
    /* Unsorted overlapping cues to verify start-sorting, prefix_max_end_ns pruning, [start, end) half-open
     * intervals, ZERO heap allocation on query, and LnvMediaPlayer master-clock integration. */
    static const char srt[] =
        "1\n"
        "00:00:05,000 --> 00:00:07,000\n"
        "Later\n"
        "\n"
        "2\n"
        "00:00:01,000 --> 00:00:06,000\n"
        "LongSpan\n"
        "\n"
        "3\n"
        "00:00:02,000 --> 00:00:04,000\n"
        "Inner\n";

    LnvTrackingAllocator ta;
    LnvAllocStats st0, st1;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvMediaSubtitleTrack *tr = NULL;
    LnvMediaSubtitleCue out[4];
    uint32_t cnt = 0u;

    lnv_tracking_allocator_init(&ta, lnv_default_allocator());
    cd.allocator = &ta.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_media_subtitle_open_memory(ctx, srt, strlen(srt), LNV_MEDIA_SUBTITLE_SRT, &tr) == LNV_OK);

    lnv_tracking_allocator_stats(&ta, &st0);
    /* Before first cue: 0 active */
    LNV_CHECK_EQ_INT(lnv_media_subtitle_query(tr, 999999999LL, out, 4u, &cnt), LNV_OK);
    LNV_CHECK_EQ_U64(cnt, 0u);
    /* Exact start_ns inclusive */
    LNV_CHECK_EQ_INT(lnv_media_subtitle_query(tr, 1000000000LL, out, 4u, &cnt), LNV_OK);
    LNV_CHECK_EQ_U64(cnt, 1u);
    LNV_CHECK(strcmp(out[0].utf8, "LongSpan") == 0);
    /* Overlap of LongSpan + Inner at 3.0s */
    LNV_CHECK_EQ_INT(lnv_media_subtitle_query(tr, 3000000000LL, out, 4u, &cnt), LNV_OK);
    LNV_CHECK_EQ_U64(cnt, 2u);
    LNV_CHECK(strcmp(out[0].utf8, "LongSpan") == 0);
    LNV_CHECK(strcmp(out[1].utf8, "Inner") == 0);
    /* Exact end_ns of Inner is exclusive; LongSpan still active */
    LNV_CHECK_EQ_INT(lnv_media_subtitle_query(tr, 4000000000LL, out, 4u, &cnt), LNV_OK);
    LNV_CHECK_EQ_U64(cnt, 1u);
    LNV_CHECK(strcmp(out[0].utf8, "LongSpan") == 0);
    /* Overlap of LongSpan + Later at 5.5s, testing max_cues truncation still reports full cnt */
    LNV_CHECK_EQ_INT(lnv_media_subtitle_query(tr, 5500000000LL, out, 1u, &cnt), LNV_OK);
    LNV_CHECK_EQ_U64(cnt, 2u);
    LNV_CHECK(strcmp(out[0].utf8, "LongSpan") == 0);
    /* After all cues: 0 active */
    LNV_CHECK_EQ_INT(lnv_media_subtitle_query(tr, 7000000000LL, out, 4u, &cnt), LNV_OK);
    LNV_CHECK_EQ_U64(cnt, 0u);
    /* Proof: 0 heap allocations during queries */
    lnv_tracking_allocator_stats(&ta, &st1);
    LNV_CHECK_EQ_U64(st1.total_count, st0.total_count);

    /* Wire into LnvMediaPlayer (manual deterministic clock with an in-memory 8-second silent WAV source) */
    {
        uint8_t wav[44 + 8 * 8000 * 2]; /* 8 s mono 8000 Hz PCM16 = 128 KB */
        const uint32_t data_sz = 8u * 8000u * 2u;
        const uint32_t riff_sz = 36u + data_sz;
        LnvMediaSource *src = NULL;
        LnvMediaPlayerDesc pd;
        LnvMediaPlayer *player = NULL;
        LnvMediaPosition pos;
        int64_t t_base;

        memset(wav, 0, sizeof(wav));
        memcpy(wav + 0, "RIFF", 4u);
        wav[4] = (uint8_t)(riff_sz & 0xFFu); wav[5] = (uint8_t)((riff_sz >> 8) & 0xFFu);
        wav[6] = (uint8_t)((riff_sz >> 16) & 0xFFu); wav[7] = (uint8_t)((riff_sz >> 24) & 0xFFu);
        memcpy(wav + 8, "WAVEfmt ", 8u);
        wav[16] = 16u; /* fmt chunk size */
        wav[20] = 1u;  /* PCM */
        wav[22] = 1u;  /* 1 channel */
        wav[24] = (uint8_t)(8000u & 0xFFu); wav[25] = (uint8_t)((8000u >> 8) & 0xFFu);
        wav[28] = (uint8_t)(16000u & 0xFFu); wav[29] = (uint8_t)((16000u >> 8) & 0xFFu);
        wav[32] = 2u;  /* block align */
        wav[34] = 16u; /* bits per sample */
        memcpy(wav + 36, "data", 4u);
        wav[40] = (uint8_t)(data_sz & 0xFFu); wav[41] = (uint8_t)((data_sz >> 8) & 0xFFu);
        wav[42] = (uint8_t)((data_sz >> 16) & 0xFFu); wav[43] = (uint8_t)((data_sz >> 24) & 0xFFu);

        LNV_REQUIRE(lnv_media_source_open_memory(ctx, wav, sizeof(wav), NULL, &src) == LNV_OK);
        memset(&pd, 0, sizeof(pd));
        pd.size = (uint32_t)sizeof(pd);
        pd.flags = LNV_MEDIA_PLAYER_MANUAL;
        LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
        LNV_REQUIRE(lnv_media_player_open(player, src) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_player_set_subtitle_track(player, tr), LNV_OK);

        /* Paused at 0 ns -> 0 active */
        LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
        t_base = pos.host_time_ns;
        LNV_CHECK_EQ_INT(lnv_media_player_active_subtitles(player, t_base, out, 4u, &cnt), LNV_OK);
        LNV_CHECK_EQ_U64(cnt, 0u);

        /* Play and evaluate active subtitles at t_base + 3.0s -> 2 active cues, 0 heap allocs */
        LNV_CHECK_EQ_INT(lnv_media_player_play(player), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
        t_base = pos.host_time_ns;
        lnv_tracking_allocator_stats(&ta, &st0);
        LNV_CHECK_EQ_INT(lnv_media_player_active_subtitles(player, t_base + 3000000000LL, out, 4u, &cnt), LNV_OK);
        lnv_tracking_allocator_stats(&ta, &st1);
        LNV_CHECK_EQ_U64(st1.total_count, st0.total_count);
        LNV_CHECK_EQ_U64(cnt, 2u);
        LNV_CHECK(strcmp(out[0].utf8, "LongSpan") == 0);
        LNV_CHECK(strcmp(out[1].utf8, "Inner") == 0);

        /* Clear subtitle track -> 0 active */
        LNV_CHECK_EQ_INT(lnv_media_player_set_subtitle_track(player, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_player_active_subtitles(player, t_base + 3000000000LL, out, 4u, &cnt), LNV_OK);
        LNV_CHECK_EQ_U64(cnt, 0u);

        lnv_media_player_destroy(player);
        lnv_media_source_destroy(src);
    }

    lnv_media_subtitle_destroy(tr);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&ta, &st1);
    LNV_CHECK_EQ_U64(st1.live_count, 0u);
    LNV_CHECK_EQ_U64(st1.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&ta);
}

typedef struct SubMemFs_ {
    const uint8_t *data;
    size_t         size;
    size_t         pos;
    uint64_t       reported_size;
} SubMemFs_;

static LnvResult sub_memfs_open_(void *user, const char *path, LnvFile **out_file)
{
    SubMemFs_ *m = (SubMemFs_ *)user;
    (void)path;
    m->pos = 0u;
    *out_file = (LnvFile *)m;
    return LNV_OK;
}
static LnvResult sub_memfs_read_(void *user, LnvFile *file, void *buf, size_t size, size_t *out_read)
{
    SubMemFs_ *m = (SubMemFs_ *)user;
    size_t rem = m->size - m->pos;
    size_t n = size < rem ? size : rem;
    (void)file;
    if (n > 0u) memcpy(buf, m->data + m->pos, n);
    m->pos += n;
    *out_read = n;
    return LNV_OK;
}
static LnvResult sub_memfs_size_(void *user, LnvFile *file, uint64_t *out_size)
{
    SubMemFs_ *m = (SubMemFs_ *)user;
    (void)file;
    *out_size = m->reported_size;
    return LNV_OK;
}
static void sub_memfs_close_(void *user, LnvFile *file)
{
    (void)user;
    (void)file;
}

static void test_media_subtitle_open_fs(void)
{
    static const char vtt[] = "WEBVTT\n\n00:00.500 --> 00:02.000\nFrom VFS\n";
    SubMemFs_ mfs;
    LnvFileSystem fs;
    LnvContext *ctx = NULL;
    LnvMediaSubtitleTrack *tr = NULL;
    LnvMediaSubtitleCue c;

    memset(&mfs, 0, sizeof(mfs));
    mfs.data = (const uint8_t *)vtt;
    mfs.size = strlen(vtt);
    mfs.reported_size = (uint64_t)mfs.size;

    memset(&fs, 0, sizeof(fs));
    fs.user = &mfs;
    fs.open_read = sub_memfs_open_;
    fs.read = sub_memfs_read_;
    fs.size = sub_memfs_size_;
    fs.close = sub_memfs_close_;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_media_subtitle_open_fs(ctx, &fs, "demo.vtt", LNV_MEDIA_SUBTITLE_AUTO, &tr) == LNV_OK);
    LNV_REQUIRE(lnv_media_subtitle_cue_at(tr, 0u, &c) == LNV_OK);
    LNV_CHECK(strcmp(c.utf8, "From VFS") == 0);
    lnv_media_subtitle_destroy(tr);
    tr = NULL;

    /* > 4 MiB reported file size rejected immediately */
    mfs.reported_size = (uint64_t)LNV_MEDIA_MAX_SUBTITLE_FILE_BYTES + 1ULL;
    LNV_CHECK_EQ_INT(lnv_media_subtitle_open_fs(ctx, &fs, "huge.vtt", LNV_MEDIA_SUBTITLE_AUTO, &tr),
                     LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(tr == NULL);

    lnv_context_destroy(ctx);
}

#if defined(LNV_HAS_UI)
static void test_media_subtitle_media_ui_bridge(void)
{
    static const char vtt[] =
        "WEBVTT\n\n"
        "00:00.500 --> 00:05.000 align:center\n"
        "<b>Sync</b> <i>Bridge</i>\n";
    LnvTrackingAllocator ta;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvMediaSubtitleTrack *tr = NULL;
    LnvMediaSource *src = NULL;
    LnvMediaPlayerDesc pd;
    LnvMediaPlayer *player = NULL;
    LnvUi *ui = NULL;
    LnvNode root, vv;
    LnvMediaPosition pos;
    LnvAllocStats st0, st1;
    uint8_t wav[44 + 6 * 8000 * 2];
    const uint32_t data_sz = 6u * 8000u * 2u;
    const uint32_t riff_sz = 36u + data_sz;

    memset(wav, 0, sizeof(wav));
    memcpy(wav + 0, "RIFF", 4u);
    wav[4] = (uint8_t)(riff_sz & 0xFFu); wav[5] = (uint8_t)((riff_sz >> 8) & 0xFFu);
    wav[6] = (uint8_t)((riff_sz >> 16) & 0xFFu); wav[7] = (uint8_t)((riff_sz >> 24) & 0xFFu);
    memcpy(wav + 8, "WAVEfmt ", 8u);
    wav[16] = 16u; wav[20] = 1u; wav[22] = 1u;
    wav[24] = (uint8_t)(8000u & 0xFFu); wav[25] = (uint8_t)((8000u >> 8) & 0xFFu);
    wav[28] = (uint8_t)(16000u & 0xFFu); wav[29] = (uint8_t)((16000u >> 8) & 0xFFu);
    wav[32] = 2u; wav[34] = 16u;
    memcpy(wav + 36, "data", 4u);
    wav[40] = (uint8_t)(data_sz & 0xFFu); wav[41] = (uint8_t)((data_sz >> 8) & 0xFFu);
    wav[42] = (uint8_t)((data_sz >> 16) & 0xFFu); wav[43] = (uint8_t)((data_sz >> 24) & 0xFFu);

    LNV_REQUIRE(lnv_tracking_allocator_init(&ta, lnv_default_allocator()) == LNV_OK);
    cd.allocator = &ta.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_media_subtitle_open_memory(ctx, vtt, strlen(vtt), LNV_MEDIA_SUBTITLE_AUTO, &tr) == LNV_OK);
    LNV_REQUIRE(lnv_media_source_open_memory(ctx, wav, sizeof(wav), NULL, &src) == LNV_OK);

    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_open(player, src) == LNV_OK);
    LNV_CHECK_OK(lnv_media_player_set_subtitle_track(player, tr));
    LNV_CHECK_OK(lnv_media_player_play(player));

    LNV_REQUIRE(lnv_ui_create(ctx, NULL, &ui) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_EXTENDED) == LNV_OK);
    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_VIDEO_VIEW, &vv) == LNV_OK);
    LNV_CHECK_OK(lnv_node_append(ui, root, vv));

    LNV_CHECK_OK(lnv_media_player_position(player, &pos));
    /* First sync at +1.0s copies active subtitle cue into VideoView. */
    LNV_CHECK_OK(lnv_media_player_sync_video_view(player, ui, vv, pos.host_time_ns + 1000000000LL));

    /* Repeated steady-state sync at +2.0s (same frame + byte-identical cue) -> 0 heap allocations. */
    lnv_tracking_allocator_stats(&ta, &st0);
    LNV_CHECK_OK(lnv_media_player_sync_video_view(player, ui, vv, pos.host_time_ns + 2000000000LL));
    LNV_CHECK_OK(lnv_media_player_sync_video_view(player, ui, vv, pos.host_time_ns + 2500000000LL));
    lnv_tracking_allocator_stats(&ta, &st1);
    LNV_CHECK_EQ_U64(st1.total_count, st0.total_count);

    lnv_ui_destroy(ui);
    lnv_media_player_destroy(player);
    lnv_media_source_destroy(src);
    lnv_media_subtitle_destroy(tr);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&ta, &st1);
    LNV_CHECK_EQ_U64(st1.live_count, 0u);
    LNV_CHECK_EQ_U64(st1.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&ta);
}
#endif

LNV_TEST_SUITE(media_subtitle) = {
    {"media.subtitle.srt_tags_entities_utf8", test_media_subtitle_srt_tags_entities_utf8},
    {"media.subtitle.webvtt_blocks_settings_and_colors", test_media_subtitle_webvtt_blocks_settings_and_colors},
    {"media.subtitle.limits_and_truncation", test_media_subtitle_limits_and_truncation},
    {"media.subtitle.unclosed_override_tags_linear", test_media_subtitle_unclosed_override_tags_linear},
    {"media.subtitle.query_zero_alloc_and_player_binding", test_media_subtitle_query_zero_alloc_and_player_binding},
    {"media.subtitle.open_fs", test_media_subtitle_open_fs},
#if defined(LNV_HAS_UI)
    {"media.subtitle.media_ui_bridge", test_media_subtitle_media_ui_bridge},
#endif
};
LNV_TEST_SUITE_COUNT(media_subtitle);
