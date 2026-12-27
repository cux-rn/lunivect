/*
 * Fuzz target: the reader of user-dirs.dirs, lnv_user_dir_ (src/platform/folders.c, Linux only).
 * SPDX-License-Identifier: MIT
 *
 * Input: one byte that selects the home, then the text of the file. Invariants checked (abort on violation):
 *   - nothing behind the text is read (it is a block of its own; the sanitizer watches);
 *   - an answer is an absolute path without a line end; it is empty if the line says the home, and if there is none;
 *   - it is what a second reader finds, which goes through each line character by character. "$HOME" alone is the home, and a line
 *     without the closing quote does not count (KI-1234).
 */
#include "folders_internal.h"

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#if defined(LNV_PLATFORM_LINUX)

#define ENSURE(condition) do { if (!(condition)) abort(); } while (0)

typedef struct Second {
    const char *at, *end;       /* the rest of the line */
} Second;

static bool second_is(const Second *s, char c) { return s->at < s->end && *s->at == c; }

static bool second_word(Second *s, const char *word)
{
    for (; *word != '\0'; ++word, ++s->at) {
        if (!second_is(s, *word)) return false;
    }
    return true;
}

static void second_blanks(Second *s)
{
    while (second_is(s, ' ') || second_is(s, '\t')) ++s->at;
}

/* Length of what the last good line says, in `out`; 0 if there is none. `line`: room for as much again. */
static size_t second_reader(const char *text, size_t size, const char *home, char *out, char *line)
{
    const char *const last = text + size;
    const char *next = text;
    size_t found = 0u;
    while (next < last) {
        Second s;
        size_t n = 0u;
        s.at = next;
        while (next < last && *next != '\n') ++next;
        s.end = next;
        if (next < last) ++next;
        second_blanks(&s);
        if (!second_word(&s, "XDG_MUSIC_DIR")) continue;
        second_blanks(&s);
        if (!second_word(&s, "=")) continue;
        second_blanks(&s);
        if (!second_word(&s, "\"")) continue;
        if (second_is(&s, '$')) {
            if (!second_word(&s, "$HOME") || (!second_is(&s, '/') && !second_is(&s, '"'))) continue;
            n = strlen(home);
            memcpy(line, home, n);
        } else if (!second_is(&s, '/')) {
            continue;
        }
        while (s.at < s.end && *s.at != '"') {
            if (*s.at == '\\' && s.at + 1 < s.end) ++s.at;
            line[n++] = *s.at++;
        }
        if (!second_is(&s, '"')) continue;
        memcpy(out, line, n);
        found = n;
    }
    return found;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static const char *const homes[] = {"/home/u", "/", "/h/", "/a//"};
    const char *home;
    char *text, *expected;
    size_t n, len, home_len;
    LnvStrBuf out;
    LnvResult r;
    if (size == 0u) return 0;
    home = homes[data[0] % LNV_ARRAY_COUNT(homes)];
    ++data;
    --size;
    text = (char *)malloc(size > 0u ? size : 1u);
    expected = (char *)malloc(2u * (size + 20u));
    ENSURE(text != NULL && expected != NULL);
    if (size > 0u) memcpy(text, data, size);
    lnv_strbuf_init(&out, NULL);
    ENSURE(lnv_strbuf_append_cstr(&out, "before") == LNV_OK);
    r = lnv_user_dir_(lnv_str_make(text, size), "MUSIC", lnv_str_from_cstr(home), &out);
    n = second_reader(text, size, home, expected, expected + size + 20u);
    for (len = n; len > 0u && expected[len - 1u] == '/'; --len) {}
    for (home_len = strlen(home); home_len > 0u && home[home_len - 1u] == '/'; --home_len) {}
    if (n == 0u || (len == home_len && memcmp(expected, home, len) == 0)) {
        ENSURE(r == (n == 0u ? LNV_ERR_NOT_FOUND : LNV_OK) && out.len == 0u);
    } else {
        ENSURE(r == LNV_OK && out.len == n && memcmp(out.data, expected, n) == 0 && out.data[0] == '/' && memchr(out.data, '\n', n) == NULL);
    }
    lnv_strbuf_destroy(&out);
    free(text);
    free(expected);
    return 0;
}

#else

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    LNV_UNUSED(data);
    LNV_UNUSED(size);
    return 0;
}

#endif
