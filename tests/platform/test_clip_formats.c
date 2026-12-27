/*
 * Tests: HTML, files and bitmaps as Windows passes them between programs (src/platform/clip_formats.c, RFC-0040 §7.3). Every block
 * is in memory of exactly its size, so that AddressSanitizer sees a read behind it.
 * SPDX-License-Identifier: MIT
 */
#include "clip_formats.h"
#include "lnv_test.h"

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include "win32_formats.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ==== HTML ======================================================================================================== */

static LnvResult clip_html(const char *block, size_t size, LnvStrBuf *out)
{
    uint8_t *copy = (uint8_t *)malloc(size > 0u ? size : 1u);
    LnvResult r = LNV_ERR_OUT_OF_MEMORY;
    if (copy == NULL) return r;
    memcpy(copy, block, size);
    r = lnv_clip_html_decode_(copy, size, out);
    free(copy);
    return r;
}

static void clip_html_is_(const char *file, int line, const char *block, size_t size, LnvResult result, const char *expected)
{
    LnvStrBuf sb;
    LnvResult r;
    lnv_strbuf_init(&sb, NULL);
    r = clip_html(block, size, &sb);
    if (r != result) lnv_test_failf(file, line, "decode returned %d, not %d", (int)r, (int)result);
    else if (strcmp(lnv_strbuf_cstr(&sb), expected) != 0) lnv_test_failf(file, line, "got '%s', not '%s'", lnv_strbuf_cstr(&sb), expected);
    lnv_strbuf_destroy(&sb);
}
#define CLIP_HTML_IS(block, result, expected) clip_html_is_(__FILE__, __LINE__, block, strlen(block), result, expected)

/* A block with these four numbers before `body`; -2: leave the line out. The head is 97 bytes with all four lines. */
static const char *clip_html_block(char *buf, size_t cap, long html0, long html1, long frag0, long frag1, const char *body)
{
    static const char *const keys[4] = { "StartHTML", "EndHTML", "StartFragment", "EndFragment" };
    const long v[4] = { html0, html1, frag0, frag1 };
    size_t at;
    int i, n = snprintf(buf, cap, "Version:0.9\r\n");
    LNV_ASSERT(n > 0 && (size_t)n < cap);
    at = (size_t)n;
    for (i = 0; i < 4; ++i) {
        if (v[i] == -2) continue;
        n = snprintf(buf + at, cap - at, "%s:%08ld\r\n", keys[i], v[i]);
        if (n < 0 || (size_t)n >= cap - at) {
            LNV_ASSERT(false);
            return buf;
        }
        at += (size_t)n;
    }
    n = snprintf(buf + at, cap - at, "%s", body);
    LNV_ASSERT(n >= 0 && (size_t)n < cap - at);
    return buf;
}
#define CLIP_HEAD 97

static void test_clip_html_decode(void)
{
    /* What browsers write; `B` has the same length as what is between. */
    static const char page[] = "<html>\r\n<body>\r\n<!--StartFragment--><b>hi</b><!--EndFragment-->\r\n</body>\r\n</html>";
    static const char doc[] = "<html><head></head><body><p>a<!--StartFragment--><b>hi</b><!--EndFragment-->z</p></body></html>";
    char buf[1024];
    const long h = CLIP_HEAD, end = h + (long)sizeof(page) - 1, f0 = h + 36, f1 = f0 + 9;
    const long dend = h + (long)sizeof(doc) - 1, d0 = h + 49, d1 = d0 + 9;

    LNV_CHECK_EQ_INT(strlen(clip_html_block(buf, sizeof(buf), 0, 0, 0, 0, "")), CLIP_HEAD);
    /* An empty page around the fragment is no news. */
    CLIP_HTML_IS(clip_html_block(buf, sizeof(buf), h, end, f0, f1, page), LNV_OK, "<b>hi</b>");
    /* A real page comes whole, without the two comments. */
    CLIP_HTML_IS(clip_html_block(buf, sizeof(buf), h, dend, d0, d1, doc), LNV_OK,
                 "<html><head></head><body><p>a<b>hi</b>z</p></body></html>");
    /* Without the comments at these places there is nothing to take out. */
    CLIP_HTML_IS(clip_html_block(buf, sizeof(buf), h, dend, d0 + 3, d1, doc), LNV_OK, doc);
    CLIP_HTML_IS(clip_html_block(buf, sizeof(buf), h, dend, d0, d1 - 4, doc), LNV_OK, doc);
    /* "No context": only the fragment. The other way round only the page. */
    CLIP_HTML_IS(clip_html_block(buf, sizeof(buf), -1, -1, d0, d1, doc), LNV_OK, "<b>hi</b>");
    CLIP_HTML_IS("Version:1\nStartFragment:43\nEndFragment:45\nabcdef", LNV_OK, "bc");
    CLIP_HTML_IS(clip_html_block(buf, sizeof(buf), h, dend, -1, -1, doc), LNV_OK, doc);

    /* A page that does not reach around the fragment: the fragment counts. */
    CLIP_HTML_IS(clip_html_block(buf, sizeof(buf), d0 + 1, dend, d0, d1, doc), LNV_OK, "<b>hi</b>");
    CLIP_HTML_IS(clip_html_block(buf, sizeof(buf), h, d1 - 1, d0, d1, doc), LNV_OK, "<b>hi</b>");
    /* Numbers behind the end, before the document, or in the wrong order: never, not cut to size either. */
    CLIP_HTML_IS(clip_html_block(buf, sizeof(buf), h, dend + 1, d0, d1, doc), LNV_OK, "<b>hi</b>");
    CLIP_HTML_IS(clip_html_block(buf, sizeof(buf), h, dend, d0, dend + 1, doc), LNV_OK, doc);
    CLIP_HTML_IS(clip_html_block(buf, sizeof(buf), h, dend + 1, d0, dend + 1, doc), LNV_ERR_INVALID_DATA, "");
    CLIP_HTML_IS(clip_html_block(buf, sizeof(buf), h - 1, dend, h - 1, d1, doc), LNV_ERR_INVALID_DATA, "");
    CLIP_HTML_IS(clip_html_block(buf, sizeof(buf), dend, h, d1, d0, doc), LNV_ERR_INVALID_DATA, "");
    CLIP_HTML_IS(clip_html_block(buf, sizeof(buf), -1, -1, -1, -1, doc), LNV_ERR_INVALID_DATA, "");
    CLIP_HTML_IS(clip_html_block(buf, sizeof(buf), -2, -2, -2, -2, doc), LNV_ERR_INVALID_DATA, "");
    /* Nothing is something, too. */
    CLIP_HTML_IS(clip_html_block(buf, sizeof(buf), h, h, h, h, doc), LNV_OK, "");
    CLIP_HTML_IS(clip_html_block(buf, sizeof(buf), dend, dend, dend, dend, doc), LNV_OK, "");

    /* The head: any order of the keys, unknown keys, only \n, spaces around numbers; it ends where a line has no key. */
    CLIP_HTML_IS("Version:1.0\nEndFragment: 82 \nSourceURL:https://a.example/?q=1:2\nStartFragment:81\nxy", LNV_OK, "x");
    CLIP_HTML_IS("Version:1.0\nEndFragment:50\nStartFragment:49\nCSS\nab", LNV_OK, "b");
    CLIP_HTML_IS("StartHTML:26\nEndHTML:27\n\nabc", LNV_OK, "b");
    CLIP_HTML_IS("Version:1\n\nStartFragment:43\nEndFragment:44\nabc", LNV_ERR_INVALID_DATA, "");   /* that is text already */
    CLIP_HTML_IS("<b>no head</b>", LNV_ERR_INVALID_DATA, "");
    CLIP_HTML_IS("Version:0.9", LNV_ERR_INVALID_DATA, "");
    CLIP_HTML_IS("Version", LNV_ERR_INVALID_DATA, "");
    CLIP_HTML_IS("", LNV_ERR_INVALID_DATA, "");
    CLIP_HTML_IS("Version:1\nStartFragment:42\nEndFragment:51\nNote: abc", LNV_OK, "Note: abc");   /* text, though it looks like a head */
    /* Numbers that are none. */
    CLIP_HTML_IS("Version:1\nStartFragment:4x\nEndFragment:46\nabcdefg", LNV_ERR_INVALID_DATA, "");
    CLIP_HTML_IS("Version:1\nStartFragment:\nEndFragment:44\nabcdefg", LNV_ERR_INVALID_DATA, "");
    CLIP_HTML_IS("Version:1\nStartFragment:99999999999999999999999999\nEndFragment:99999999999999999999999999\nabc", LNV_ERR_INVALID_DATA, "");
    CLIP_HTML_IS("Version:1\nStartFragment:4294967356\nEndFragment:4294967357\nabcdefghijklmno", LNV_ERR_INVALID_DATA, "");
    CLIP_HTML_IS("Version:1\nStartFragment:0x2A\nEndFragment:0x2B\nabcdefghijklmno", LNV_ERR_INVALID_DATA, "");

    /* Text that is not UTF-8 is repaired, and it ends at the first NUL. */
    CLIP_HTML_IS("Version:1\nStartFragment:42\nEndFragment:46\na\xFFz\xC3", LNV_OK, "a\xEF\xBF\xBDz\xEF\xBF\xBD");
    clip_html_is_(__FILE__, __LINE__, "Version:1\nStartFragment:42\nEndFragment:46\nab\0c", 46u, LNV_OK, "ab");
}

/* What has been written is read the same again, whatever it is. */
static void clip_html_again_(const char *file, int line, const char *html, const char *in_block)
{
    LnvStrBuf block, back;
    LnvClipHtml_ found;
    const size_t n = strlen(html);
    char *exact = (char *)malloc(n > 0u ? n : 1u);             /* nothing after the last letter can be read */
    LNV_ASSERT(exact != NULL);
    memcpy(exact, html, n);
    lnv_strbuf_init(&block, NULL);
    lnv_strbuf_init(&back, NULL);
    if (lnv_clip_html_encode_((const uint8_t *)exact, n, &block) != LNV_OK || block.len == 0u) {
        lnv_test_failf(file, line, "cannot write '%s'", html);
    } else {
        const char *end = strstr(block.data, "EndHTML:");
        if (end == NULL || strtoul(end + 8, NULL, 10) != block.len - 1u) lnv_test_failf(file, line, "EndHTML is not the end of '%s'", block.data);
        if (block.data[block.len - 1u] != '\0') lnv_test_failf(file, line, "there is no NUL at the end");
        if (strstr(block.data, in_block) == NULL) lnv_test_failf(file, line, "'%s' is not in '%s'", in_block, block.data);
        if (lnv_clip_html_find_((const uint8_t *)block.data, block.len, &found) != LNV_OK) lnv_test_failf(file, line, "cannot find it");
        if (clip_html(block.data, block.len, &back) != LNV_OK || strcmp(lnv_strbuf_cstr(&back), html) != 0) {
            lnv_test_failf(file, line, "'%s' came back as '%s'", html, lnv_strbuf_cstr(&back));
        }
    }
    lnv_strbuf_destroy(&back);
    lnv_strbuf_destroy(&block);
    free(exact);
}
#define CLIP_HTML_AGAIN(html, in_block) clip_html_again_(__FILE__, __LINE__, html, in_block)

static void test_clip_html_encode(void)
{
    LnvStrBuf sb;
    CLIP_HTML_AGAIN("<b>part</b>", "<html>\r\n<body>\r\n<!--StartFragment--><b>part</b><!--EndFragment-->\r\n</body>\r\n</html>");
    CLIP_HTML_AGAIN("", "<!--StartFragment--><!--EndFragment-->");
    CLIP_HTML_AGAIN("\xE4\xB8\xAD\xE6\x96\x87", "<!--StartFragment-->\xE4\xB8\xAD\xE6\x96\x87<!--EndFragment-->");
    CLIP_HTML_AGAIN("<html><BODY class=\"a>b\">x</BODY></html>", "<BODY class=\"a>b\"><!--StartFragment-->x<!--EndFragment--></BODY>");
    CLIP_HTML_AGAIN("<body title='\">'>x", "<body title='\">'><!--StartFragment-->x<!--EndFragment-->");
    CLIP_HTML_AGAIN("<html><body>x</body><!-- </body > --></html>", "<!--StartFragment-->x</body><!-- <!--EndFragment--></body > -->");
    CLIP_HTML_AGAIN("<body/>x", "<body/><!--StartFragment-->x");
    CLIP_HTML_AGAIN("<body\t>x</body\t>", "<body\t><!--StartFragment-->x<!--EndFragment--></body\t>");
    CLIP_HTML_AGAIN("<body\r>x</body\n>", "<body\r><!--StartFragment-->x<!--EndFragment--></body\n>");
    CLIP_HTML_AGAIN("<body\n>x</body\r>", "<body\n><!--StartFragment-->x<!--EndFragment--></body\r>");
    CLIP_HTML_AGAIN("<bodyguard>x</bodyguard>", "<!--StartFragment--><bodyguard>x</bodyguard><!--EndFragment-->");
    CLIP_HTML_AGAIN("<body", "<!--StartFragment--><body<!--EndFragment-->");
    CLIP_HTML_AGAIN("<body x", "<!--StartFragment--><body x<!--EndFragment-->");
    CLIP_HTML_AGAIN("Version:0.9\r\nStartHTML:0000000001\r\n<body>x</body>", "EndFragment:0000000167\r\nVersion:0.9\r\nStartHTML:");
    CLIP_HTML_AGAIN("Note: <body>x", "\r\nNote: <body><!--StartFragment-->x");
    CLIP_HTML_AGAIN("</body><body></body", "<body><!--StartFragment--></body<!--EndFragment-->");
    /* Looks like what we have put around it, or has the comments already. */
    CLIP_HTML_AGAIN("<html>\r\n<body>\r\nx\r\n</body>\r\n</html>", "<body><!--StartFragment-->\r\nx\r\n<!--EndFragment--></body>");
    CLIP_HTML_AGAIN("<html>\r\n<body>\r\n<!--StartFragment-->x<!--EndFragment-->\r\n</body>\r\n</html>", "\r\n<!--StartFragment-->x<!--EndFragment-->\r\n");
    CLIP_HTML_AGAIN("a<!--StartFragment-->b<!--EndFragment-->c", "<!--StartFragment-->a<!--StartFragment-->b<!--EndFragment-->c<!--EndFragment-->");

    /* It is put after what is there already, and an error takes nothing away from that. */
    lnv_strbuf_init(&sb, NULL);
    LNV_CHECK_OK(lnv_strbuf_append_cstr(&sb, "before"));
    LNV_CHECK_EQ_INT(lnv_clip_html_decode_((const uint8_t *)"nothing", 7u, &sb), LNV_ERR_INVALID_DATA);
    LNV_CHECK(strcmp(lnv_strbuf_cstr(&sb), "before") == 0);
    LNV_CHECK_OK(lnv_clip_html_encode_((const uint8_t *)"x", 1u, &sb));
    LNV_CHECK(sb.len > 6u && strncmp(sb.data, "beforeVersion:0.9\r\nStartHTML:0000000105\r\n", 41u) == 0);
    LNV_CHECK_EQ_INT(lnv_clip_html_encode_((const uint8_t *)"x", (size_t)LNV_TRANSFER_MAX_BYTES + 1u, &sb), LNV_ERR_LIMIT_EXCEEDED);
    lnv_strbuf_destroy(&sb);
}

/* '@' and '#' are the numbers where "<b>x</b>" after the head begins and ends. NULL: this is no head. */
static void clip_html_head_is_(int line, const char *head, const char *expected)
{
    char buf[256];
    LnvStrBuf sb;
    const size_t n = strlen(head);
    size_t i, at = 0u, size;
    LnvResult r;
    size = n;
    for (i = 0u; i < n; ++i) size += head[i] == '@' || head[i] == '#' ? 7u : 0u;
    for (i = 0u; i < n; ++i) {
        if (head[i] == '@' || head[i] == '#') {
            (void)snprintf(buf + at, sizeof(buf) - at, "%08u", (unsigned)(head[i] == '@' ? size : size + 8u));
            at += 8u;
        } else {
            buf[at++] = head[i];
        }
    }
    (void)snprintf(buf + at, sizeof(buf) - at, "<b>x</b>");
    lnv_strbuf_init(&sb, NULL);
    r = clip_html(buf, size + 8u, &sb);
    if (r != (expected != NULL ? LNV_OK : LNV_ERR_INVALID_DATA) || strcmp(lnv_strbuf_cstr(&sb), expected != NULL ? expected : "") != 0) {
        lnv_test_failf(__FILE__, line, "result %d, '%s'", (int)r, lnv_strbuf_cstr(&sb));
    }
    lnv_strbuf_destroy(&sb);
}

static void test_clip_html_heads(void)
{
    static const char all[] = "<b>x</b>";
    clip_html_head_is_(__LINE__, "StartHTML:@\r\nEndHTML:#\r\n", all);
    clip_html_head_is_(__LINE__, "StartHTML:  @  \r\nEndHTML:#\r\n", all);
    clip_html_head_is_(__LINE__, "AZaz:1\r\nStartHTML:@\nEndHTML:#\n", all);
    clip_html_head_is_(__LINE__, "StartHTML:@\rEndHTML:#\r", all);
    clip_html_head_is_(__LINE__, "SourceURL:\r\nStartHTML:@\r\nEndHTML:#\r\n", all);
    clip_html_head_is_(__LINE__, "StartHTML:@\r\nEndHTML:#\r\nStartHTMX:1\r\nEndHTMX:2\r\n", all);
    clip_html_head_is_(__LINE__, "SourceURL:\nStartHTML:@\nEndHTML:#\n", all);
    clip_html_head_is_(__LINE__, "StartHTMX:@\r\nEndHTML:#\r\n", NULL);
    clip_html_head_is_(__LINE__, "StartHTML:@x\r\nEndHTML:#\r\n", NULL);
    clip_html_head_is_(__LINE__, "StartHTML:\r\nEndHTML:#\r\n", NULL);
    clip_html_head_is_(__LINE__, "StartHTML: \r\nEndHTML:#\r\n", NULL);
    clip_html_head_is_(__LINE__, ":1\r\nStartHTML:@\r\nEndHTML:#\r\n", NULL);
    clip_html_head_is_(__LINE__, "StartHTML @\r\nEndHTML:#\r\n", NULL);
    clip_html_head_is_(__LINE__, "StartHTML:4294967296\r\nEndHTML:#\r\n", NULL);
    clip_html_head_is_(__LINE__, "StartHTML:@\r\nEndHTML:4294967296\r\n", NULL);
    /* The memory ends in the middle of a line. */
    CLIP_HTML_IS("StartHTML", LNV_ERR_INVALID_DATA, "");
    CLIP_HTML_IS("StartHTML:", LNV_ERR_INVALID_DATA, "");
    CLIP_HTML_IS("StartHTML:  ", LNV_ERR_INVALID_DATA, "");
    CLIP_HTML_IS("StartHTML:5", LNV_ERR_INVALID_DATA, "");
    CLIP_HTML_IS("StartHTML:5  ", LNV_ERR_INVALID_DATA, "");
    CLIP_HTML_IS("StartHTML:5\r", LNV_ERR_INVALID_DATA, "");
}

/* Parts of the shell around the fragment, and places where nothing is before or after them. */
static void test_clip_html_shells(void)
{
    char buf[512];
    LnvClipHtml_ h;
    LnvStrBuf sb;
    const char *block;
    /* The page is only the fragment; the comments are outside of it. */
    block = clip_html_block(buf, sizeof(buf), CLIP_HEAD + 20, CLIP_HEAD + 21, CLIP_HEAD + 20, CLIP_HEAD + 21, "<!--StartFragment-->x<!--EndFragment-->");
    CLIP_HTML_IS(block, LNV_OK, "x");
    /* Only one of them is inside. */
    block = clip_html_block(buf, sizeof(buf), CLIP_HEAD, CLIP_HEAD + 21, CLIP_HEAD + 20, CLIP_HEAD + 21, "<!--StartFragment-->x<!--EndFragment-->");
    CLIP_HTML_IS(block, LNV_OK, "<!--StartFragment-->x");
    block = clip_html_block(buf, sizeof(buf), CLIP_HEAD + 20, CLIP_HEAD + 39, CLIP_HEAD + 20, CLIP_HEAD + 21, "<!--StartFragment-->x<!--EndFragment-->");
    CLIP_HTML_IS(block, LNV_OK, "x<!--EndFragment-->");
    /* Another one at the same place. */
    block = clip_html_block(buf, sizeof(buf), CLIP_HEAD, CLIP_HEAD + 39, CLIP_HEAD + 20, CLIP_HEAD + 21, "<!--StopFragment -->x<!--EndFragment-->");
    CLIP_HTML_IS(block, LNV_OK, "<!--StopFragment -->x<!--EndFragment-->");
    block = clip_html_block(buf, sizeof(buf), CLIP_HEAD, CLIP_HEAD + 39, CLIP_HEAD + 20, CLIP_HEAD + 21, "<!--StartFragment-->x<!--Endfragment-->");
    CLIP_HTML_IS(block, LNV_OK, "<!--StartFragment-->x<!--Endfragment-->");
    /* Nothing is before or after the two of them. */
    block = clip_html_block(buf, sizeof(buf), CLIP_HEAD, CLIP_HEAD + 39, CLIP_HEAD + 20, CLIP_HEAD + 21, "<!--StartFragment-->x<!--EndFragment-->");
    CLIP_HTML_IS(block, LNV_OK, "x");
    /* An empty page before it (16 bytes), but not after it (21), and the other way round (19 and 18), and on both sides. */
    block = clip_html_block(buf, sizeof(buf), CLIP_HEAD, CLIP_HEAD + 16 + 39 + 21, CLIP_HEAD + 36, CLIP_HEAD + 37,
                            "<html>\r\n<body>\r\n<!--StartFragment-->x<!--EndFragment--><p>\r\n</body>\r\n</html>");
    CLIP_HTML_IS(block, LNV_OK, "<html>\r\n<body>\r\nx<p>\r\n</body>\r\n</html>");
    block = clip_html_block(buf, sizeof(buf), CLIP_HEAD, CLIP_HEAD + 19 + 39 + 18, CLIP_HEAD + 39, CLIP_HEAD + 40,
                            "<html>\r\n<body>\r\n<p><!--StartFragment-->x<!--EndFragment-->\r\n</body>\r\n</html>");
    CLIP_HTML_IS(block, LNV_OK, "<html>\r\n<body>\r\n<p>x\r\n</body>\r\n</html>");
    block = clip_html_block(buf, sizeof(buf), CLIP_HEAD, CLIP_HEAD + 16 + 39 + 18, CLIP_HEAD + 36, CLIP_HEAD + 37,
                            "<html>\r\n<body>\r\n<!--StartFragment-->x<!--EndFragment-->\r\n</body>\r\n</html>");
    CLIP_HTML_IS(block, LNV_OK, "x");
    /* It ends at the first NUL, also when that is not in the last part. */
    lnv_strbuf_init(&sb, NULL);
    (void)clip_html_block(buf, sizeof(buf), CLIP_HEAD, CLIP_HEAD + 3 + 39 + 1, CLIP_HEAD + 23, CLIP_HEAD + 24, "a?b<!--StartFragment-->x<!--EndFragment-->c");
    buf[CLIP_HEAD + 1] = '\0';
    LNV_CHECK_OK(clip_html(buf, CLIP_HEAD + 43u, &sb));
    LNV_CHECK(sb.len == 1u && sb.data[0] == 'a');
    lnv_strbuf_destroy(&sb);
    /* What was in the answer before does not matter. */
    memset(&h, 0xFF, sizeof(h));
    block = clip_html_block(buf, sizeof(buf), CLIP_HEAD, CLIP_HEAD + 3, -1, -1, "<b>");
    LNV_CHECK_OK(lnv_clip_html_find_((const uint8_t *)block, strlen(block), &h));
    LNV_CHECK(h.at[0] == CLIP_HEAD && h.len[0] == 3u && h.len[1] == 0u && h.len[2] == 0u);
    /* A tag that is cut off at the end of the memory. */
    CLIP_HTML_AGAIN("<bod", "<!--StartFragment--><bod<!--EndFragment-->");
    CLIP_HTML_AGAIN("<body>x</bod", "<body><!--StartFragment-->x</bod<!--EndFragment-->");
}

static void test_clip_formats_without_memory(void)
{
    static const char page[] = "<html><body>x</body></html>";
    static const char part[] = "This is only a part of a page, and longer than the first memory that a string gets. "
                               "It has to grow for that, when there is something in it already. "
                               "One hundred and twenty-eight bytes would not be enough for that, so here are some more of them.";
    LnvTrackingAllocator tr;
    LnvAllocStats st;
    uint32_t round;
    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, lnv_default_allocator()) == LNV_OK);
    for (round = 0u; round < 3u; ++round) {
        const char *html = round == 0u ? page : part;
        LnvStrBuf block, sb;
        LnvResult r = LNV_ERR_OUT_OF_MEMORY;
        int n;
        lnv_strbuf_init(&block, NULL);
        LNV_CHECK_OK(lnv_clip_html_encode_((const uint8_t *)html, strlen(html), &block));
        for (n = 0; n < 16 && r != LNV_OK; ++n) {
            lnv_strbuf_init(&sb, &tr.iface);
            if (n > 0) LNV_CHECK_OK(lnv_strbuf_append_cstr(&sb, "before"));
            lnv_tracking_allocator_fail_after(&tr, n > 0 ? n - 1 : 0);
            r = round < 2u ? lnv_clip_html_encode_((const uint8_t *)html, strlen(html), &sb)
                           : lnv_clip_html_decode_((const uint8_t *)block.data, block.len, &sb);
            lnv_tracking_allocator_fail_after(&tr, -1);
            LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
            if (r != LNV_OK) LNV_CHECK(n > 0 ? sb.len == 6u && strcmp(sb.data, "before") == 0 : sb.data == NULL);   /* as it was */
            lnv_strbuf_destroy(&sb);
        }
        LNV_CHECK(r == LNV_OK && n >= 3);
        lnv_strbuf_destroy(&block);
    }
    {
        /* DROPFILES: 20 bytes, then the names. */
        uint8_t drop[40];
        LnvTransferFiles_ f;
        memset(drop, 0, sizeof(drop));
        drop[0] = 20u;
        memcpy(drop + 20u, "C:\\a\0D:\\b\0", 10u);
        memset(&f, 0xFF, sizeof(f));
        lnv_tracking_allocator_fail_after(&tr, 0);
        LNV_CHECK_EQ_INT(lnv_clip_files_decode_(&tr.iface, drop, sizeof(drop), &f), LNV_ERR_OUT_OF_MEMORY);
        lnv_tracking_allocator_fail_after(&tr, -1);
        LNV_CHECK(f.paths == NULL && f.count == 0u && f.block == NULL && f.block_size == 0u && f.skipped == 0u);
        memset(&f, 0xFF, sizeof(f));
        LNV_CHECK_EQ_INT(lnv_clip_files_decode_(&tr.iface, drop, 19u, &f), LNV_ERR_INVALID_DATA);
        LNV_CHECK(f.paths == NULL && f.count == 0u && f.block == NULL);
        LNV_CHECK_OK(lnv_clip_files_decode_(&tr.iface, drop, sizeof(drop), &f));
        LNV_CHECK(f.count == 2u && strcmp(f.paths[1], "D:\\b") == 0);
        lnv_transfer_files_free_(&tr.iface, &f);
    }
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

static void test_clip_html_limits(void)
{
    /* 22.5 MiB of bytes that each become three, and a 3-part HTML document whose raw parts exceed 64 MiB together.
     * Both must return LNV_ERR_LIMIT_EXCEEDED before any allocation in `out` (KI-1228). */
    const size_t n = 22u * 1024u * 1024u + 512u * 1024u;
    const size_t part = 25u * 1024u * 1024u;
    const size_t open_len = 20u, close_len = 18u;
    const size_t three_body = 3u * part + open_len + close_len;
    char head[128];
    char *block = (char *)malloc(n + 64u);
    char *three;
    LnvTrackingAllocator tr;
    LnvAllocStats st;
    LnvStrBuf sb;
    int len = snprintf(head, sizeof(head), "Version:1\nStartFragment:%08u\nEndFragment:%08u\n", 54u, (unsigned)(54u + n));
    LNV_REQUIRE(block != NULL);
    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, lnv_default_allocator()) == LNV_OK);
    lnv_tracking_allocator_fail_after(&tr, 0);
    lnv_strbuf_init(&sb, &tr.iface);
    LNV_CHECK_EQ_INT(len, 54);
    memcpy(block, head, 54u);
    memset(block + 54u, 0xFF, n);
    LNV_CHECK_EQ_INT(lnv_clip_html_decode_((const uint8_t *)block, 54u + n, &sb), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(sb.len, 0);
    free(block);

    three = (char *)malloc(128u + three_body);
    LNV_REQUIRE(three != NULL);
    len = snprintf(head, sizeof(head),
                   "Version:0.9\r\nStartHTML:%010u\r\nEndHTML:%010u\r\nStartFragment:%010u\r\nEndFragment:%010u\r\n",
                   105u, (unsigned)(105u + three_body), (unsigned)(105u + part + open_len),
                   (unsigned)(105u + 2u * part + open_len));
    LNV_CHECK_EQ_INT(len, 105);
    memcpy(three, head, 105u);
    memset(three + 105u, 'a', part);
    memcpy(three + 105u + part, "<!--StartFragment-->", open_len);
    memset(three + 105u + part + open_len, 'b', part);
    memcpy(three + 105u + 2u * part + open_len, "<!--EndFragment-->", close_len);
    memset(three + 105u + 2u * part + open_len + close_len, 'c', part);
    LNV_CHECK_EQ_INT(lnv_clip_html_decode_((const uint8_t *)three, 105u + three_body, &sb), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(sb.len, 0);
#if defined(_WIN32)
    {
        HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, n);
        LnvW32Bytes_ out;
        LNV_REQUIRE(hg != NULL);
        memset(GlobalLock(hg), 0xFF, n);
        GlobalUnlock(hg);
        LNV_CHECK_EQ_INT(lnv_w32_decode_(lnv_clip_conv_(), LNV_W32_UTF8_, &tr.iface, hg, SIZE_MAX, &out, NULL, NULL), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(out.data == NULL && out.size == 0u);
        GlobalFree(hg);
    }
#endif
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_U64(st.total_count, 0u);
    free(three);
    lnv_strbuf_destroy(&sb);
    lnv_tracking_allocator_destroy(&tr);
}

/* ==== Files ======================================================================================================= */

typedef struct ClipFiles {
    uint8_t *data;
    size_t size, cap;
} ClipFiles;

static void clip_files_begin(ClipFiles *b, uint32_t first, bool wide, size_t cap)
{
    b->cap = cap;
    b->size = 20u;
    b->data = (uint8_t *)calloc(1u, cap);
    LNV_ASSERT(b->data != NULL && cap >= 20u);
    b->data[0] = (uint8_t)first;
    b->data[1] = (uint8_t)(first >> 8);
    b->data[2] = (uint8_t)(first >> 16);
    b->data[3] = (uint8_t)(first >> 24);
    b->data[16] = wide ? 1u : 0u;
}

static void clip_files_unit(ClipFiles *b, bool wide, uint16_t unit)
{
    LNV_ASSERT(b->size + 2u <= b->cap);
    b->data[b->size++] = (uint8_t)unit;
    if (wide) b->data[b->size++] = (uint8_t)(unit >> 8);
}

/* '|' ends a string. */
static void clip_files_text(ClipFiles *b, bool wide, const char *text)
{
    for (; *text != '\0'; ++text) clip_files_unit(b, wide, *text == '|' ? 0u : (uint16_t)(uint8_t)*text);
}

static LnvResult clip_files_read(ClipFiles *b, LnvTransferFiles_ *out)
{
    uint8_t *copy = (uint8_t *)malloc(b->size);
    LnvResult r;
    LNV_ASSERT(copy != NULL);
    memcpy(copy, b->data, b->size);
    r = lnv_clip_files_decode_(lnv_default_allocator(), copy, b->size, out);
    free(copy);
    free(b->data);
    b->data = NULL;
    return r;
}

static void clip_files_are_(const char *file, int line, bool wide, const char *text, const char *expected, uint32_t skipped)
{
    ClipFiles b;
    LnvTransferFiles_ f;
    LnvStrBuf sb;
    uint32_t i;
    LnvResult r;
    clip_files_begin(&b, 20u, wide, 65536u);
    clip_files_text(&b, wide, text);
    r = clip_files_read(&b, &f);
    lnv_strbuf_init(&sb, NULL);
    for (i = 0u; i < f.count; ++i) {
        (void)lnv_strbuf_append_cstr(&sb, f.paths[i]);
        (void)lnv_strbuf_append_cstr(&sb, "|");
    }
    if (r != LNV_OK || strcmp(lnv_strbuf_cstr(&sb), expected) != 0 || f.skipped != skipped) {
        lnv_test_failf(file, line, "result %d, '%s' (skipped %u), not '%s' (%u)", (int)r, lnv_strbuf_cstr(&sb), (unsigned)f.skipped, expected,
                       (unsigned)skipped);
    }
    lnv_strbuf_destroy(&sb);
    lnv_transfer_files_free_(lnv_default_allocator(), &f);
}
#define CLIP_FILES_ARE(text, expected, skipped)                                   \
    do {                                                                          \
        clip_files_are_(__FILE__, __LINE__, true, text, expected, skipped);       \
        clip_files_are_(__FILE__, __LINE__, false, text, expected, skipped);      \
    } while (0)

static void test_clip_files_decode(void)
{
    ClipFiles b;
    LnvTransferFiles_ f;
    uint32_t i;

    CLIP_FILES_ARE("C:\\a.txt||", "C:\\a.txt|", 0u);
    CLIP_FILES_ARE("C:\\a.txt|d:/b c|\\\\nas\\share\\x||", "C:\\a.txt|d:/b c|\\\\nas\\share\\x|", 0u);
    CLIP_FILES_ARE("|", "", 0u);
    CLIP_FILES_ARE("", "", 0u);
    CLIP_FILES_ARE("||C:\\a|", "", 0u);                                  /* the list has ended before that */
    CLIP_FILES_ARE("C:\\a|", "C:\\a|", 0u);                              /* only the empty string at the end is missing */
    CLIP_FILES_ARE("C:\\a|C:\\b.tx", "C:\\a|", 1u);                      /* cut off: that could be another file */
    CLIP_FILES_ARE("C:\\b.tx", "", 1u);
    /* No whole path, or a way around the checks of Windows. */
    CLIP_FILES_ARE("a.txt|C:a.txt|C:|\\a|/a|C:\\ok||", "C:\\ok|", 5u);
    CLIP_FILES_ARE("\\\\?\\C:\\a|\\\\.\\PhysicalDrive0|\\\\.\\pipe\\x|\\\\srv|\\\\\\x\\y|\\\\s\\|\\\\s\\x|C:\\ok||", "\\\\s\\x|C:\\ok|", 6u);
    CLIP_FILES_ARE("\\\\./PhysicalDrive0\\x|\\\\.\\C:\\a|\\\\?/C:\\a|\\\\../s\\x|\\\\./|C:\\ok||", "C:\\ok|", 5u);
    CLIP_FILES_ARE("\\\\/./C:\\a|\\\\/?/C:\\a|C:\\ok||", "C:\\ok|", 2u);
    CLIP_FILES_ARE("C:\\a\nb|C:\\a\x7F|1:\\a|::\\a||", "", 4u);
    /* Another program that listens, not a file. */
    CLIP_FILES_ARE("\\\\localhost\\pipe\\x|\\\\s\\PIPE|\\\\s\\\\Pipe/x|\\\\s/pipe\\x|\\\\s\\MailSlot\\x||", "", 5u);
    CLIP_FILES_ARE("\\\\s\\IPC$\\x|\\\\;LanmanRedirector\\s\\pipe\\x|\\\\;Any\\s\\x\\y||", "", 3u);
    CLIP_FILES_ARE("\\\\s\\pipes\\x|\\\\s\\pip|\\\\s\\x\\pipe|\\\\pipe\\x||", "\\\\s\\pipes\\x|\\\\s\\pip|\\\\s\\x\\pipe|\\\\pipe\\x|", 0u);
    /* A stream of a file, and what no file is called. */
    CLIP_FILES_ARE("C:\\a.txt:x|C:\\a::$DATA|\\\\s\\x\\a:b|C:\\a?|C:\\*|C:\\\"a|C:\\<|C:\\>|C:\\ok||", "C:\\ok|", 8u);
    CLIP_FILES_ARE("@:\\a|[:\\a|`:\\a|{:\\a|CX\\a|C:a||", "", 6u);
    CLIP_FILES_ARE("A:\\a|Z:\\|a:/|z:\\a||", "A:\\a|Z:\\|a:/|z:\\a|", 0u);
#if !defined(_WIN32)
    clip_files_are_(__FILE__, __LINE__, false, "C:\\\xE4|C:\\b||", "C:\\b|", 1u);   /* in which code page? */
#endif

    /* Names: a pair of surrogates is one character; half a pair is no Unicode. */
    clip_files_begin(&b, 20u, true, 256u);
    clip_files_text(&b, true, "C:\\");
    clip_files_unit(&b, true, 0x4E2Du);
    clip_files_unit(&b, true, 0xD83Du);
    clip_files_unit(&b, true, 0xDE00u);
    clip_files_text(&b, true, "|C:\\");
    clip_files_unit(&b, true, 0xD83Du);
    clip_files_text(&b, true, "x|C:\\");
    clip_files_unit(&b, true, 0xDE00u);
    clip_files_text(&b, true, "|C:\\z||");
    LNV_CHECK_OK(clip_files_read(&b, &f));
    LNV_REQUIRE(f.count == 2u && f.skipped == 2u);
    LNV_CHECK(strcmp(f.paths[0], "C:\\\xE4\xB8\xAD\xF0\x9F\x98\x80") == 0 && strcmp(f.paths[1], "C:\\z") == 0);
    lnv_transfer_files_free_(lnv_default_allocator(), &f);

    /* The offset: into the head, behind the end, at the end, and further back than usual. */
    for (i = 0u; i < 5u; ++i) {
        static const uint32_t first[5] = { 19u, 0u, 25u, 0xFFFFFFF0u, 24u };
        clip_files_begin(&b, first[i], true, 64u);
        b.size = 24u;
        LNV_CHECK_EQ_INT(clip_files_read(&b, &f), i == 4u ? LNV_OK : LNV_ERR_INVALID_DATA);
        LNV_CHECK(f.count == 0u && f.paths == NULL && f.block == NULL && f.skipped == 0u);
    }
    clip_files_begin(&b, 30u, true, 256u);
    b.size = 30u;
    clip_files_text(&b, true, "C:\\far||");
    LNV_CHECK_OK(clip_files_read(&b, &f));
    LNV_CHECK(f.count == 1u && strcmp(f.paths[0], "C:\\far") == 0);
    lnv_transfer_files_free_(lnv_default_allocator(), &f);
    clip_files_begin(&b, 20u, true, 64u);
    b.size = 19u;
    LNV_CHECK_EQ_INT(clip_files_read(&b, &f), LNV_ERR_INVALID_DATA);
    /* An odd byte at the end is not half a character. */
    clip_files_begin(&b, 20u, true, 64u);
    clip_files_text(&b, true, "C:\\a||");
    b.size -= 1u;
    LNV_CHECK_OK(clip_files_read(&b, &f));
    LNV_CHECK(f.count == 1u && f.skipped == 0u);
    lnv_transfer_files_free_(lnv_default_allocator(), &f);
}

static void test_clip_files_limits(void)
{
    ClipFiles b;
    LnvTransferFiles_ f;
    uint32_t i, k, extra;
    /* The longest name, and one more. */
    for (k = 0u; k < 4u; ++k) {
        const bool wide = k < 2u;
        extra = k % 2u;
        clip_files_begin(&b, 20u, wide, 32768u);
        clip_files_text(&b, wide, "C:\\");
        for (i = 3u; i < LNV_TRANSFER_MAX_PATH_BYTES_ + extra; ++i) clip_files_unit(&b, wide, 'n');
        clip_files_text(&b, wide, "||");
        LNV_CHECK_OK(clip_files_read(&b, &f));
        LNV_CHECK(f.count == 1u - extra && f.skipped == extra);
        lnv_transfer_files_free_(lnv_default_allocator(), &f);
    }
    /* As many files as there can be, and one more. */
    for (extra = 0u; extra < 2u; ++extra) {
        clip_files_begin(&b, 20u, false, 65536u * 5u + 64u);
        for (i = 0u; i < LNV_TRANSFER_MAX_FILES + extra; ++i) clip_files_text(&b, false, "C:\\a|");
        clip_files_text(&b, false, "|");
        LNV_CHECK_EQ_INT(clip_files_read(&b, &f), extra == 0u ? LNV_OK : LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(f.count, extra == 0u ? (int)LNV_TRANSFER_MAX_FILES : 0);
        lnv_transfer_files_free_(lnv_default_allocator(), &f);
    }
    /* 16 MiB of names. */
    clip_files_begin(&b, 20u, false, 17u * 1024u * 1024u);
    for (i = 0u; i < 4096u + 1u; ++i) {
        size_t from = b.size;
        clip_files_text(&b, false, "C:\\");
        memset(b.data + b.size, 'n', LNV_TRANSFER_MAX_PATH_BYTES_ - 4u);
        b.size = from + LNV_TRANSFER_MAX_PATH_BYTES_ - 1u;
        clip_files_text(&b, false, "|");
    }
    LNV_CHECK_EQ_INT(clip_files_read(&b, &f), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(f.block == NULL);
    /* A block of more than 64 MiB, although only the beginning of it is a list. */
    clip_files_begin(&b, 20u, true, (size_t)LNV_TRANSFER_MAX_BYTES + 1u);
    clip_files_text(&b, true, "C:\\a||");
    b.size = (size_t)LNV_TRANSFER_MAX_BYTES + 1u;
    LNV_CHECK_EQ_INT(clip_files_read(&b, &f), LNV_ERR_LIMIT_EXCEEDED);
}

static void test_clip_files_encode(void)
{
    static const char *const paths[3] = { "C:\\a b.txt", "d:/dir/\xE4\xB8\xAD\xF0\x9F\x98\x80", "\\\\nas\\s\\x" };
    static const char *const want[3] = { "C:\\a b.txt", "d:\\dir\\\xE4\xB8\xAD\xF0\x9F\x98\x80", "\\\\nas\\s\\x" };
    static const char *const bad[1] = { "C:\\\xFF" };
    static const char *const real[1] = { "C:\\\xEF\xBF\xBD" };
    static const char *const first[1] = { "C:\\\xF0\x90\x80\x80" };   /* U+10000, the first one with two units */
    uint8_t two_units[34];
    static const char *const none[1] = { "" };
    LnvTransferFiles_ f;
    uint8_t *block;
    size_t need = 0u, wrote = 0u, cap;
    uint32_t i;
    LNV_CHECK_OK(lnv_clip_files_encode_(paths, 3u, NULL, 0u, &need));
    LNV_CHECK_EQ_INT(need, 20u + 2u * (11u + 11u + 10u + 1u));
    for (cap = 0u; cap < need; ++cap) {
        block = (uint8_t *)malloc(cap > 0u ? cap : 1u);
        LNV_REQUIRE(block != NULL);
        LNV_CHECK_EQ_INT(lnv_clip_files_encode_(paths, 3u, block, cap, &wrote), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(wrote, 0);
        free(block);
    }
    block = (uint8_t *)malloc(need);
    LNV_REQUIRE(block != NULL);
    memset(block, 0xCC, need);
    LNV_CHECK_OK(lnv_clip_files_encode_(paths, 3u, block, need, &wrote));
    LNV_CHECK_EQ_INT(wrote, need);
    for (i = 0u; i < 20u; ++i) LNV_CHECK_EQ_INT(block[i], i == 0u ? 20 : i == 16u ? 1 : 0);
    LNV_CHECK_OK(lnv_clip_files_decode_(lnv_default_allocator(), block, need, &f));
    LNV_CHECK(f.count == 3u && f.skipped == 0u);
    for (i = 0u; i < f.count; ++i) LNV_CHECK(strcmp(f.paths[i], want[i]) == 0);
    lnv_transfer_files_free_(lnv_default_allocator(), &f);
    free(block);
    LNV_CHECK_EQ_INT(lnv_clip_files_encode_(bad, 1u, NULL, 0u, &need), LNV_ERR_INVALID_DATA);
    LNV_CHECK_OK(lnv_clip_files_encode_(real, 1u, NULL, 0u, &need));
    LNV_CHECK_OK(lnv_clip_files_encode_(first, 1u, two_units, sizeof(two_units), &need));
    LNV_CHECK(need == 34u && two_units[26] == 0x00u && two_units[27] == 0xD8u && two_units[28] == 0x00u && two_units[29] == 0xDCu);
    LNV_CHECK_EQ_INT(lnv_clip_files_encode_(none, 1u, NULL, 0u, &need), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_clip_files_encode_(NULL, 0u, NULL, 0u, &need));
    LNV_CHECK_EQ_INT(need, 22);
}

/* ==== Bitmaps ===================================================================================================== */

static void clip_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

typedef struct ClipDibCase {
    uint32_t head, bits, compression, used;
    size_t size;       /* of the block */
    size_t prefix;     /* 0: wrong */
} ClipDibCase;

static void test_clip_bitmaps(void)
{
    static const ClipDibCase cases[] = {
        { 40u, 32u, 0u, 0u, 40u, 40u },          { 40u, 24u, 0u, 0u, 100u, 40u },     { 40u, 1u, 0u, 0u, 48u, 48u },
        { 40u, 1u, 0u, 0u, 47u, 0u },            { 40u, 8u, 0u, 0u, 1064u, 1064u },   { 40u, 8u, 0u, 0u, 1063u, 0u },
        { 40u, 8u, 1u, 3u, 60u, 52u },           { 40u, 4u, 2u, 0u, 104u, 104u },     { 40u, 2u, 0u, 0u, 56u, 56u },
        { 40u, 32u, 0u, 5u, 60u, 60u },          { 40u, 32u, 0u, 5u, 59u, 0u },       { 40u, 32u, 3u, 0u, 52u, 52u },
        { 40u, 32u, 3u, 0u, 51u, 0u },           { 40u, 32u, 6u, 0u, 56u, 56u },      { 40u, 32u, 6u, 0u, 55u, 0u },
        { 51u, 32u, 3u, 0u, 80u, 0u },           { 52u, 32u, 3u, 0u, 80u, 52u },      { 55u, 32u, 6u, 0u, 80u, 0u },
        { 56u, 32u, 6u, 0u, 80u, 56u },          { 124u, 32u, 3u, 0u, 124u, 124u },   { 124u, 32u, 3u, 1u, 127u, 0u },
        { 39u, 32u, 0u, 0u, 80u, 0u },           { 81u, 32u, 0u, 0u, 80u, 0u },       { 0xFFFFFFFFu, 32u, 0u, 0u, 80u, 0u },
        { 40u, 3u, 0u, 0u, 80u, 0u },            { 40u, 32u, 7u, 0u, 80u, 0u },       { 40u, 32u, 4u, 0u, 80u, 40u },
        { 40u, 32u, 5u, 1u, 80u, 44u },          { 40u, 32u, 0u, 0xFFFFFFFFu, 80u, 0u }, { 40u, 8u, 0u, 0x40000000u, 80u, 0u },
        { 40u, 32u, 0u, 0u, 39u, 0u },
    };
    size_t i;
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const ClipDibCase *c = &cases[i];
        uint8_t *bmp = (uint8_t *)calloc(1u, c->size + 14u);
        uint8_t head[40];
        uint32_t got_head = 0u;
        size_t prefix = 0u, pixels = 0u;
        const char *why = NULL;
        LnvResult r;
        LNV_REQUIRE(bmp != NULL);
        memset(head, 0, sizeof(head));
        clip_u32(head, c->head);
        clip_u32(head + 12u, 1u | (c->bits << 16));
        clip_u32(head + 16u, c->compression);
        clip_u32(head + 32u, c->used);
        memcpy(bmp + 14u, head, c->size < 40u ? c->size : 40u);
        r = lnv_clip_dib_prefix_(bmp + 14u, c->size, &got_head, &prefix, &why);
        if (r != (c->prefix > 0u ? LNV_OK : LNV_ERR_INVALID_DATA) || prefix != c->prefix || (r == LNV_OK && got_head != c->head) || why == NULL ||
            (r != LNV_OK && why[0] == '\0')) {
            lnv_test_failf(__FILE__, __LINE__, "case %u: result %d, prefix %u, '%s'", (unsigned)i, (int)r, (unsigned)prefix, why != NULL ? why : "-");
        }
        /* The same as a file: the pixels begin after that, and inside. */
        bmp[0] = 'B';
        bmp[1] = 'M';
        if (c->prefix > 0u) {
            clip_u32(bmp + 10u, (uint32_t)(14u + c->prefix));
            got_head = 0u;
            prefix = 0u;
            LNV_CHECK_OK(lnv_clip_bmp_inspect_(bmp, c->size + 14u, &got_head, &prefix, &pixels, NULL));
            LNV_CHECK(pixels == 14u + c->prefix && got_head == c->head && prefix == c->prefix);
            clip_u32(bmp + 10u, (uint32_t)(13u + c->prefix));
            LNV_CHECK_EQ_INT(lnv_clip_bmp_inspect_(bmp, c->size + 14u, NULL, NULL, NULL, NULL), LNV_ERR_INVALID_DATA);
            clip_u32(bmp + 10u, (uint32_t)(c->size + 14u));
            LNV_CHECK_OK(lnv_clip_bmp_inspect_(bmp, c->size + 14u, NULL, NULL, NULL, NULL));
            clip_u32(bmp + 10u, (uint32_t)(c->size + 15u));
            LNV_CHECK_EQ_INT(lnv_clip_bmp_inspect_(bmp, c->size + 14u, NULL, NULL, NULL, &why), LNV_ERR_INVALID_DATA);
            LNV_CHECK(why[0] != '\0');
            bmp[1] = 'N';
        } else {
            clip_u32(bmp + 10u, (uint32_t)(c->size + 14u));    /* that is not what is wrong */
        }
        LNV_CHECK_EQ_INT(lnv_clip_bmp_inspect_(bmp, c->size + 14u, NULL, NULL, NULL, NULL), LNV_ERR_INVALID_DATA);
        free(bmp);
    }
    LNV_CHECK_EQ_INT(lnv_clip_bmp_inspect_(NULL, 0u, NULL, NULL, NULL, NULL), LNV_ERR_INVALID_DATA);
    /* So little that not even the head can be read, or nothing at all. */
    {
        uint8_t *few = (uint8_t *)malloc(13u);
        const char *why = NULL;
        LNV_REQUIRE(few != NULL);
        memcpy(few, "BM12345678901", 13u);
        LNV_CHECK_EQ_INT(lnv_clip_dib_prefix_(few, 13u, NULL, NULL, &why), LNV_ERR_INVALID_DATA);
        LNV_CHECK(why != NULL && why[0] != '\0');
        why = NULL;
        LNV_CHECK_EQ_INT(lnv_clip_bmp_inspect_(few, 13u, NULL, NULL, NULL, &why), LNV_ERR_INVALID_DATA);
        LNV_CHECK(why != NULL && why[0] != '\0');
        LNV_CHECK_EQ_INT(lnv_clip_dib_prefix_(NULL, 100u, NULL, NULL, NULL), LNV_ERR_INVALID_DATA);
        LNV_CHECK_EQ_INT(lnv_clip_bmp_inspect_(NULL, 100u, NULL, NULL, NULL, NULL), LNV_ERR_INVALID_DATA);
        free(few);
    }
    /* Right but for the two letters at the beginning. */
    {
        uint8_t bmp[54];
        memset(bmp, 0, sizeof(bmp));
        bmp[0] = 'B';
        bmp[1] = 'M';
        bmp[10] = 54u;
        bmp[14] = 40u;
        bmp[28] = 16u;
        LNV_CHECK_OK(lnv_clip_bmp_inspect_(bmp, sizeof(bmp), NULL, NULL, NULL, NULL));   /* 16 bits, and no pixels */
        bmp[0] = 'b';
        LNV_CHECK_EQ_INT(lnv_clip_bmp_inspect_(bmp, sizeof(bmp), NULL, NULL, NULL, NULL), LNV_ERR_INVALID_DATA);
        bmp[0] = 'B';
        bmp[1] = 'm';
        LNV_CHECK_EQ_INT(lnv_clip_bmp_inspect_(bmp, sizeof(bmp), NULL, NULL, NULL, NULL), LNV_ERR_INVALID_DATA);
    }
#if defined(_WIN32)
    /* KI-1237: 0-byte or NULL HGLOBAL must return LNV_ERR_INVALID_DATA for structured formats, while text/bytes stay empty LNV_OK. */
    {
        static const LnvW32Kind_ structured[4] = { LNV_W32_DIB_, LNV_W32_DIBV5_, LNV_W32_HTML_, LNV_W32_FILES_ };
        static const LnvW32Kind_ plain[4] = { LNV_W32_TEXT_, LNV_W32_ANSI_, LNV_W32_UTF8_, LNV_W32_BYTES_ };
        HGLOBAL empty = GlobalAlloc(GMEM_MOVEABLE, 0u);
        size_t k, src;
        LNV_REQUIRE(empty != NULL);
        for (src = 0u; src < 2u; ++src) {
            HGLOBAL hg = src == 0u ? empty : NULL;
            for (k = 0u; k < 4u; ++k) {
                LnvW32Bytes_ out;
                LnvTransferFiles_ files;
                const char *why = NULL;
                LNV_CHECK_EQ_INT(lnv_w32_decode_(lnv_clip_conv_(), structured[k], lnv_default_allocator(), hg, SIZE_MAX,
                                                 &out, &files, &why),
                                 LNV_ERR_INVALID_DATA);
                LNV_CHECK(out.data == NULL && out.size == 0u && files.count == 0u && why != NULL && why[0] != '\0');
            }
            for (k = 0u; k < 4u; ++k) {
                LnvW32Bytes_ out;
                LNV_CHECK_OK(lnv_w32_decode_(lnv_clip_conv_(), plain[k], lnv_default_allocator(), hg, SIZE_MAX, &out, NULL, NULL));
                LNV_CHECK(out.data == NULL && out.size == 0u);
            }
        }
        GlobalFree(empty);
    }
#endif
}

LNV_TEST_SUITE(clip_formats) = {
    { "platform.host.clip_html_decode", test_clip_html_decode },
    { "platform.host.clip_html_encode", test_clip_html_encode },
    { "platform.host.clip_html_heads", test_clip_html_heads },
    { "platform.host.clip_html_shells", test_clip_html_shells },
    { "platform.host.clip_html_limits", test_clip_html_limits },
    { "platform.host.clip_formats_without_memory", test_clip_formats_without_memory },
    { "platform.host.clip_files_decode", test_clip_files_decode },
    { "platform.host.clip_files_limits", test_clip_files_limits },
    { "platform.host.clip_files_encode", test_clip_files_encode },
    { "platform.host.clip_bitmaps", test_clip_bitmaps },
};
LNV_TEST_SUITE_COUNT(clip_formats);
