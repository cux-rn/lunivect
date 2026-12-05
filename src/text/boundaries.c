/*
 * Lunivect Text - plain-text UAX #29 grapheme cluster and word boundaries (RFC-0008 §6).
 * SPDX-License-Identifier: MIT
 */
#include "text_internal.h"

#include <graphemebreak.h>
#include <linebreak.h>
#include <wordbreak.h>

#include <stdlib.h>
#include <string.h>

static LnvOnce g_unibreak_once = LNV_ONCE_INIT;

static void r_init_unibreak_cb(void *user)
{
    (void)user;
    init_linebreak();
    init_graphemebreak();
    init_wordbreak();
}

void lnv_text_init_unibreak_once_(void)
{
    lnv_once(&g_unibreak_once, r_init_unibreak_cb, NULL);
}

static size_t text_boundary_step(const char *text, size_t len, size_t offset, const char *lang,
                                 bool is_word, bool forward)
{
    char stack_buf[512];
    char *brks = stack_buf;
    char break_val = is_word ? (char)WORDBREAK_BREAK : (char)GRAPHEMEBREAK_BREAK;
    size_t res;

    if (text == NULL || len == 0u) return 0u;
    if (forward) {
        if (offset >= len) return len;
    } else {
        if (offset == 0u) return 0u;
        if (offset > len) offset = len;
        if (offset == 1u) return 0u;
    }

    lnv_text_init_unibreak_once_();

    if (len > sizeof(stack_buf)) {
        brks = (char *)malloc(len);
        if (brks == NULL) {
            /* Graceful OOM fallback: step one UTF-8 code point. */
            if (forward) {
                size_t p = offset;
                (void)lnv_utf8_decode(text, len, &p);
                return p;
            } else {
                size_t p = offset - 1u;
                while (p > 0u && (((uint8_t)text[p] & 0xC0u) == 0x80u)) --p;
                return p;
            }
        }
    }

    if (is_word) {
        set_wordbreaks_utf8((const utf8_t *)text, len, lang != NULL ? lang : "", brks);
    } else {
        set_graphemebreaks_utf8((const utf8_t *)text, len, "", brks);
    }

    if (forward) {
        size_t i;
        res = len;
        for (i = offset; i < len; ++i) {
            if (brks[i] == break_val) {
                res = i + 1u;
                break;
            }
        }
    } else {
        size_t i = offset - 1u;
        res = 0u;
        while (i > 0u) {
            --i;
            if (brks[i] == break_val) {
                res = i + 1u;
                break;
            }
        }
    }

    if (brks != stack_buf) free(brks);
    return res;
}

size_t lnv_text_next_grapheme(const char *text, size_t len, size_t offset)
{
    return text_boundary_step(text, len, offset, NULL, false, true);
}

size_t lnv_text_prev_grapheme(const char *text, size_t len, size_t offset)
{
    return text_boundary_step(text, len, offset, NULL, false, false);
}

size_t lnv_text_next_word(const char *text, size_t len, size_t offset, const char *lang)
{
    return text_boundary_step(text, len, offset, lang, true, true);
}

size_t lnv_text_prev_word(const char *text, size_t len, size_t offset, const char *lang)
{
    return text_boundary_step(text, len, offset, lang, true, false);
}
