/*
 * Fuzz target: the list of types in `dropTypes` against the types of a drag (RFC-0040 §3.2, §14).
 * SPDX-License-Identifier: MIT
 *
 * Input: lines; the first is dropTypes, the second local_type, the others the types on offer. The answer is compared with
 * one that is written for being short.
 */
#include "../../src/ui/ui_drag_internal.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define FUZZ_TYPES_NONE (UINT32_MAX - 1u)

typedef struct FuzzTypesText {
    const char *s;
    size_t n;
} FuzzTypesText;

static LnvContext *g_fuzz_types_ctx;
static LnvUi *g_fuzz_types_ui;

static void fuzz_types_noop_log(void *user, const LnvLogRecord *record)
{
    (void)user;
    (void)record;
}

static const LnvLogSink g_fuzz_types_log = { (uint32_t)sizeof(LnvLogSink), fuzz_types_noop_log, NULL, LNV_LOG_OFF };

static FuzzTypesText fuzz_types_trim(FuzzTypesText t)
{
    while (t.n > 0u && t.s[0] == ' ') {
        t.s++;
        t.n--;
    }
    while (t.n > 0u && t.s[t.n - 1u] == ' ') t.n--;
    return t;
}

static char fuzz_types_lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

static bool fuzz_types_equal(FuzzTypesText a, FuzzTypesText b)
{
    size_t i;
    if (a.n != b.n) return false;
    for (i = 0u; i < a.n; ++i) {
        if (fuzz_types_lower(a.s[i]) != fuzz_types_lower(b.s[i])) return false;
    }
    return true;
}

/* What a type is compared as: a pattern without parameters does not look at those of the type. */
static FuzzTypesText fuzz_types_bare(FuzzTypesText pattern, FuzzTypesText t)
{
    size_t i;
    for (i = 0u; i < pattern.n; ++i) {
        if (pattern.s[i] == ';') return t;
    }
    for (i = 0u; i < t.n && t.s[i] != ';'; ++i) {}
    t.n = i;
    while (t.n > 0u && t.s[t.n - 1u] == ' ') t.n--;
    return t;
}

static bool fuzz_types_fits(FuzzTypesText want, FuzzTypesText have)
{
    if (want.n == 3u && memcmp(want.s, "*/*", 3u) == 0) return true;
    have = fuzz_types_bare(want, have);
    if (want.n > 1u && want.s[want.n - 1u] == '*' && want.s[want.n - 2u] == '/') {
        want.n--;
        if (have.n <= want.n) return false;
        have.n = want.n;
    }
    return fuzz_types_equal(want, have);
}

static FuzzTypesText fuzz_types_entry(const char *list, size_t *at)
{
    FuzzTypesText t;
    size_t end = *at;
    while (list[end] != '\0' && list[end] != ',') end++;
    t.s = list + *at;
    t.n = end - *at;
    *at = list[end] == ',' ? end + 1u : end;
    return fuzz_types_trim(t);
}

static uint32_t fuzz_types_expect(const char *list, const char *const *types, uint32_t count, const char *local)
{
    size_t at = 0u, len = strlen(list);
    uint32_t i;
    if (local != NULL) {
        while (at < len) {
            FuzzTypesText want = fuzz_types_entry(list, &at), have;
            have.s = local;
            have.n = strlen(local);
            if (want.n > 0u && fuzz_types_fits(want, have)) return LNV_UIDRAG_LOCAL_;
        }
    }
    at = 0u;
    while (at < len) {
        FuzzTypesText want = fuzz_types_entry(list, &at);
        for (i = 0u; i < count && want.n > 0u; ++i) {
            FuzzTypesText have;
            have.s = types[i];
            have.n = strlen(types[i]);
            if (fuzz_types_fits(want, have)) return i;
        }
    }
    return FUZZ_TYPES_NONE;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    static char text[8192];
    const char *lines[2u + LNV_TRANSFER_MAX_TYPES];
    uint32_t count = 0u, got = FUZZ_TYPES_NONE;
    const char *local;
    size_t i;
    LnvResult r;
    if (size >= sizeof(text)) return 0;
    if (g_fuzz_types_ui == NULL) {
        LnvContextDesc cd = lnv_context_desc_default();
        cd.log = &g_fuzz_types_log;
        if (lnv_context_create(&cd, &g_fuzz_types_ctx) != LNV_OK || lnv_ui_create(g_fuzz_types_ctx, NULL, &g_fuzz_types_ui) != LNV_OK) {
            abort();
        }
    }
    if (size > 0u) memcpy(text, data, size);
    text[size] = '\0';
    lines[count++] = text;
    for (i = 0u; i < size; ++i) {
        if (text[i] != '\n' && text[i] != '\0') continue;
        text[i] = '\0';
        if (count < sizeof(lines) / sizeof(lines[0])) lines[count++] = text + i + 1u;
    }
    /* The property is the only way in: it refuses what is too long, and the match gets nothing else. */
    r = lnv_node_set_string(g_fuzz_types_ui, lnv_ui_root(g_fuzz_types_ui), LNV_PROP_DROP_TYPES, lines[0]);
    if (r != LNV_OK) {
        if (r != LNV_ERR_INVALID_ARGUMENT && r != LNV_ERR_LIMIT_EXCEEDED) abort();
        return 0;
    }
    local = count > 1u && lines[1][0] != '\0' ? lines[1] : NULL;
    count = count > 2u ? count - 2u : 0u;
    if (!lnv_uidrag_match_(lines[0], strlen(lines[0]), lines + 2, count, UINT32_MAX, local, &got)) got = FUZZ_TYPES_NONE;
    if (got != fuzz_types_expect(lines[0], lines + 2, count, local)) abort();
    return 0;
}
