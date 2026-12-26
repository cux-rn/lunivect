/*
 * Lunivect Text - how many columns of a terminal a text takes (RFC-0043 §17.6).
 * SPDX-License-Identifier: MIT
 */
#include "text_internal.h"

#include <eastasianwidthdef.h>

/* Characters that nobody sees, and that do not combine: format controls and separators. */
static bool lnv_text_is_unseen_(uint32_t cp)
{
    return cp < 0x20u || (cp >= 0x7Fu && cp < 0xA0u) || cp == 0x61Cu || cp == 0x180Eu || (cp >= 0x200Bu && cp <= 0x200Fu) ||
           (cp >= 0x2028u && cp <= 0x202Eu) || (cp >= 0x2060u && cp <= 0x206Fu) || cp == 0xFEFFu || (cp >= 0xFFF0u && cp <= 0xFFFBu) ||
           (cp >= 0xE0000u && cp <= 0xE0FFFu);
}

/* Is `before`, `cp`, `after` one character? */
static bool lnv_text_joins_(const char *before, uint32_t cp, const char *after)
{
    char text[16];
    const size_t n = strlen(before), m = strlen(after);
    size_t len = n;
    memcpy(text, before, n);
    len += lnv_utf8_encode(cp, text + len);
    memcpy(text + len, after, m);
    len += m;
    return lnv_text_next_grapheme(text, len, 0u) == len;
}

/* The columns of a code point by itself, as wcwidth has them. */
static uint32_t lnv_text_code_width_(uint32_t cp)
{
    enum EastAsianWidthClass wide;
    if (lnv_text_is_unseen_(cp)) return 0u;
    if (cp < 0x300u) return 1u;
    wide = ub_get_char_eaw_class(cp);
    if (wide == EAW_W || wide == EAW_F) return (cp >= 0x302Au && cp <= 0x302Fu) || cp == 0x3099u || cp == 0x309Au ? 0u : 2u; /* marks */
    if ((cp >= 0x1160u && cp <= 0x11FFu) || (cp >= 0xD7B0u && cp <= 0xD7FFu)) return 0u; /* the rest of a syllable of Hangul */
    if (cp == 0xFF9Eu || cp == 0xFF9Fu || !lnv_text_joins_("a", cp, "")) return 1u; /* the two halfwidth voice marks have a cell */
    /* It combines. A mark that takes room, such as a vowel sign of Devanagari, does not belong to an emoji that goes on after it. */
    return lnv_text_joins_("\xE2\x9D\xA4", cp, "\xE2\x80\x8D\xE2\x9D\xA4") ? 0u : 1u;
}

/* The end of the character that begins at `at`. */
static size_t lnv_text_cluster_end_(const char *text, size_t len, size_t at)
{
    size_t most = 16u; /* a few characters are enough for nearly all; the time goes with the bytes that are looked at */
    if (len - at == 1u || (((uint8_t)text[at] | (uint8_t)text[at + 1u]) < 0x80u && text[at] != '\r')) return at + 1u;
    for (;;) {
        size_t n = len - at, end;
        if (n > most) {
            n = most;
            while (n > 1u && ((uint8_t)text[at + n] & 0xC0u) == 0x80u) --n;
        }
        end = lnv_text_next_grapheme(text + at, n, 0u);
        if (end < n || n == len - at || most >= 256u) return at + end; /* a character that is even longer is taken for two */
        most *= 16u;
    }
}

uint32_t lnv_text_cell_width(const char *text, size_t len)
{
    uint32_t columns = 0u;
    size_t at = 0u;
    if (text != NULL && len == SIZE_MAX) len = strlen(text);
    while (text != NULL && at < len) {
        const size_t end = lnv_text_cluster_end_(text, len, at);
        uint32_t before = 0u, first = 1u;
        while (at < end) {
            const uint32_t cp = lnv_utf8_decode(text, end, &at);
            if (cp >= 0x1F1E6u && cp <= 0x1F1FFu) {
                columns += before == 0u ? 2u : 0u; /* two letters are a flag */
            } else if (cp == 0xFE0Fu) {
                columns += first == 1u && before != 0u ? 1u : 0u; /* shown as an emoji, and those are wide */
                first = 2u;
            } else if (before == 0u || (before != 0x200Du && !(cp >= 0x1F3FBu && cp <= 0x1F3FFu))) {
                const uint32_t w = lnv_text_code_width_(cp);
                if (before == 0u) first = w;
                columns += w;
            }
            before = cp;
        }
    }
    return columns;
}
