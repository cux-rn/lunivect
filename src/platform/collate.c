/*
 * Lunivect Platform - strings in the order of a language (RFC-0042 section 7).
 * SPDX-License-Identifier: MIT
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1 /* locale_t, strxfrm_l */
#endif
#include "platform_internal.h"
#include "collate_internal.h"

#include "lunivect/core/overflow.h"

#include <string.h>

/* ==== Text ============================================================================== */

LnvStr lnv_collate_cut_(LnvStr s)
{
    if (s.len > LNV_COLLATE_MAX_BYTES) {
        size_t n = LNV_COLLATE_MAX_BYTES;
        while (n > LNV_COLLATE_MAX_BYTES - 3u && ((unsigned char)s.ptr[n] & 0xC0u) == 0x80u) --n;
        s.len = n;
    }
    return s;
}

uint32_t lnv_collate_utf16_(LnvStr s, uint16_t *out)
{
    size_t at = 0u;
    uint32_t n = 0u;
    while (at < s.len) {
        const uint32_t cp = lnv_utf8_decode(s.ptr, s.len, &at);
        if (cp >= 0x10000u) {
            out[n++] = (uint16_t)(0xD800u + ((cp - 0x10000u) >> 10));
            out[n++] = (uint16_t)(0xDC00u + ((cp - 0x10000u) & 0x3FFu));
        } else {
            out[n++] = (uint16_t)cp;
        }
    }
    return n;
}

size_t lnv_collate_spell_numbers_(LnvStr s, uint32_t flags, char *out)
{
    size_t i = 0u, n = 0u;
    while (i < s.len) {
        const char c = s.ptr[i];
        size_t begin, count, left;
        if (c < '0' || c > '9' || (flags & LNV_COLLATE_DIGITS_AS_TEXT) != 0u) {
            out[n++] = c != '\0' ? c : '\x01';
            ++i;
            continue;
        }
        while (i < s.len && s.ptr[i] == '0') ++i;
        for (begin = i; i < s.len && s.ptr[i] >= '0' && s.ptr[i] <= '9';) ++i;
        if (i == begin) --begin;                         /* nothing but zeros: keep one */
        count = i - begin;
        for (left = count; left > 8u; left -= 8u) out[n++] = '9';
        out[n++] = (char)('0' + left);
        memcpy(out + n, s.ptr + begin, count);
        n += count;
    }
    out[n] = '\0';
    return n;
}

/* ==== The systems ======================================================================= */

/*
 * coll_open_ and coll_close_: what the system needs for one language. coll_enter_ and coll_leave_: around the work of a thread.
 * coll_key_: as lnv_collate_android_key_. Apple has none, but strings of its own, and a function that compares two of them.
 */
#if defined(LNV_PLATFORM_WINDOWS)

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>

static LnvResult coll_key_(const LnvCollator *c, void *env, LnvStr s, char *out, size_t cap, size_t *out_len)
{
    const DWORD flags = LCMAP_SORTKEY | ((c->flags & LNV_COLLATE_DIGITS_AS_TEXT) != 0u ? 0u : (DWORD)SORT_DIGITSASNUMBERS);
    uint16_t text[LNV_COLLATE_MAX_BYTES];
    const int units = (int)lnv_collate_utf16_(s, text);
    int n = 0;
    LNV_UNUSED(env);
    *out_len = 0u;
    if (units == 0) return LNV_OK;                       /* Windows does not take it */
    if (cap > 0u) {
        n = LCMapStringEx((const WCHAR *)c->name, flags, (const WCHAR *)text, units, (WCHAR *)(void *)out, cap < 0x40000000u ? (int)cap : 0x40000000, NULL, NULL, 0);
        if (n == 0 && GetLastError() != ERROR_INSUFFICIENT_BUFFER) return LNV_ERR_IO;
    }
    if (n == 0) {
        n = LCMapStringEx((const WCHAR *)c->name, flags, (const WCHAR *)text, units, NULL, 0, NULL, NULL, 0);
        *out_len = (size_t)(n > 0 ? n : 0);
        return n > 0 ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_IO;
    }
    *out_len = (size_t)n;
    return LNV_OK;
}

static LnvResult coll_open_(LnvCollator *c, const LnvCollatorDesc *desc)
{
    char key[64];
    size_t i = 0u;
    if (desc->language == NULL) {
        if (GetUserDefaultLocaleName((WCHAR *)c->name, (int)LNV_ARRAY_COUNT(c->name)) == 0) return LNV_ERR_IO;
    } else {
        for (; desc->language[i] != '\0'; ++i) {
            if (i + 1u >= LNV_ARRAY_COUNT(c->name)) return LNV_ERR_INVALID_ARGUMENT;
            c->name[i] = (uint16_t)(unsigned char)desc->language[i];
        }
        c->name[i] = 0u;
    }
    c->has_language = true;
    return coll_key_(c, NULL, LNV_STR("a"), key, sizeof(key), &i) == LNV_OK ? LNV_OK
         : GetLastError() == ERROR_INVALID_PARAMETER ? LNV_ERR_INVALID_ARGUMENT : LNV_ERR_IO;
}

static void coll_close_(LnvCollator *c) { LNV_UNUSED(c); }
static bool coll_enter_(const LnvCollator *c, void **out_env, bool *out_attached) { LNV_UNUSED(c); LNV_UNUSED(out_env); LNV_UNUSED(out_attached); return true; }
static void coll_leave_(const LnvCollator *c, bool attached) { LNV_UNUSED(c); LNV_UNUSED(attached); }

#elif defined(LNV_PLATFORM_APPLE)

#include <CoreFoundation/CoreFoundation.h>

static LnvResult coll_open_(LnvCollator *c, const LnvCollatorDesc *desc)
{
    if (desc->language == NULL) {
        c->locale = CFLocaleCopyCurrent();
    } else {
        CFStringRef tag = CFStringCreateWithCString(kCFAllocatorDefault, desc->language, kCFStringEncodingASCII);
        CFStringRef id = tag != NULL ? CFLocaleCreateCanonicalLocaleIdentifierFromString(kCFAllocatorDefault, tag) : NULL;
        if (id != NULL) c->locale = CFLocaleCreate(kCFAllocatorDefault, id);
        if (id != NULL) CFRelease(id);
        if (tag != NULL) CFRelease(tag);
    }
    c->has_language = true;
    return c->locale != NULL ? LNV_OK : LNV_ERR_OUT_OF_MEMORY;   /* nothing else can go wrong: the tag is checked */
}

static void coll_close_(LnvCollator *c)
{
    if (c->locale != NULL) CFRelease(c->locale);
}

/* NULL: no memory. */
static CFStringRef coll_string_(LnvStr s)
{
    uint16_t text[LNV_COLLATE_MAX_BYTES];
    const uint32_t units = lnv_collate_utf16_(s, text);
    return CFStringCreateWithCharacters(kCFAllocatorDefault, (const UniChar *)text, (CFIndex)units);
}

static int coll_strings_(const LnvCollator *c, CFStringRef a, CFStringRef b)
{
    const CFStringCompareFlags flags = (CFStringCompareFlags)(kCFCompareLocalized | ((c->flags & LNV_COLLATE_DIGITS_AS_TEXT) != 0u ? 0 : kCFCompareNumerically));
    return (int)CFStringCompareWithOptionsAndLocale(a, b, CFRangeMake(0, CFStringGetLength(a)), flags, (CFLocaleRef)c->locale);
}

#elif defined(__ANDROID__)

/* Through Java: see collate_android.c. */
static LnvResult coll_open_(LnvCollator *c, const LnvCollatorDesc *desc) { return lnv_collate_android_open_(c, desc); }
static void coll_close_(LnvCollator *c) { lnv_collate_android_close_(c); }

static bool coll_enter_(const LnvCollator *c, void **out_env, bool *out_attached)
{
    *out_env = lnv_collate_android_enter_(c, out_attached);
    return *out_env != NULL;
}

static void coll_leave_(const LnvCollator *c, bool attached) { lnv_collate_android_leave_(c, attached); }

static LnvResult coll_key_(const LnvCollator *c, void *env, LnvStr s, char *out, size_t cap, size_t *out_len)
{
    return lnv_collate_android_key_(c, env, s, out, cap, out_len);
}

#else

#include <locale.h>
#include <stdlib.h>

static LnvResult coll_open_(LnvCollator *c, const LnvCollatorDesc *desc)
{
    const char *user = getenv("LC_ALL");
    char name[64];
    locale_t locale;
    if (user == NULL || user[0] == '\0') user = getenv("LC_COLLATE");
    if (user == NULL || user[0] == '\0') user = getenv("LANG");
    if (!lnv_locale_posix_name_(desc->language, user, name, sizeof(name))) return LNV_OK;   /* no language */
    locale = newlocale(LC_COLLATE_MASK | LC_CTYPE_MASK, name, (locale_t)0);
    if (locale == (locale_t)0) return LNV_OK;
    c->locale = (void *)locale;
    c->has_language = true;
    return LNV_OK;
}

static void coll_close_(LnvCollator *c)
{
    if (c->locale != NULL) freelocale((locale_t)c->locale);
}

static bool coll_enter_(const LnvCollator *c, void **out_env, bool *out_attached) { LNV_UNUSED(c); LNV_UNUSED(out_env); LNV_UNUSED(out_attached); return true; }
static void coll_leave_(const LnvCollator *c, bool attached) { LNV_UNUSED(c); LNV_UNUSED(attached); }

static LnvCollateStrxfrmFn_ g_coll_strxfrm_for_test_ = NULL;

void lnv_collate_set_strxfrm_for_test_(LnvCollateStrxfrmFn_ fn)
{
    g_coll_strxfrm_for_test_ = fn;
}

static LnvResult coll_key_(const LnvCollator *c, void *env, LnvStr s, char *out, size_t cap, size_t *out_len)
{
    size_t i, n = 0u;
    LNV_UNUSED(env);
    if (c->locale != NULL) {
        char text[LNV_COLLATE_SPELLED_MAX_];
        (void)lnv_collate_spell_numbers_(s, c->flags, text);
        n = g_coll_strxfrm_for_test_ != NULL
                ? g_coll_strxfrm_for_test_(cap > 0u ? out : NULL, text, cap, c->locale)
                : strxfrm_l(cap > 0u ? out : NULL, text, cap, (locale_t)c->locale);
        if (n == (size_t)-1) {
            *out_len = 0u;
            return LNV_ERR_IO;
        }
        *out_len = n;
        return n < cap ? LNV_OK : LNV_ERR_LIMIT_EXCEEDED;
    }
    /* No language: all keys are the same, and lnv_str_cmp_natural decides; it always has numbers by their value. */
    if ((c->flags & LNV_COLLATE_DIGITS_AS_TEXT) != 0u) n = s.len;
    *out_len = n;
    if (n > cap) return LNV_ERR_LIMIT_EXCEEDED;
    for (i = 0u; i < n; ++i) out[i] = (char)(s.ptr[i] >= 'A' && s.ptr[i] <= 'Z' ? s.ptr[i] + ('a' - 'A') : s.ptr[i]);
    return LNV_OK;
}

#endif

/* ==== Two strings ======================================================================= */

#if defined(LNV_PLATFORM_APPLE)

static int coll_compare_(const LnvCollator *c, LnvStr a, LnvStr b)
{
    CFStringRef x = coll_string_(a), y = coll_string_(b);
    const int r = x != NULL && y != NULL ? coll_strings_(c, x, y) : 0;
    if (x != NULL) CFRelease(x);
    if (y != NULL) CFRelease(y);
    return r;
}

#else

typedef struct CollKey_ {
    char room[512];  /* not "small": Windows defines that word */
    char *data;      /* `room`, or a block of `cap` bytes */
    size_t len, cap;
} CollKey_;

static bool coll_key_make_(const LnvCollator *c, void *env, LnvStr s, CollKey_ *k)
{
    LnvResult r = coll_key_(c, env, s, k->room, sizeof(k->room), &k->len);
    if (r == LNV_ERR_LIMIT_EXCEEDED) {
        size_t cap;
        char *block;
        if (lnv_add_overflow_size(k->len, 1u, &cap)) return false;
        block = (char *)lnv_alloc(c->allocator, cap, 1u);
        if (block == NULL) return false;
        k->data = block;
        k->cap = cap;
        r = coll_key_(c, env, s, block, cap, &k->len);
    }
    return r == LNV_OK;
}

static int coll_keys_(const char *a, size_t a_len, const char *b, size_t b_len)
{
    const size_t n = a_len < b_len ? a_len : b_len;
    const int r = n > 0u ? memcmp(a, b, n) : 0;
    return r != 0 ? r : (a_len > b_len) - (a_len < b_len);
}

static int coll_compare_(const LnvCollator *c, LnvStr a, LnvStr b)
{
    CollKey_ x, y;
    void *env = NULL;
    bool attached = false;
    int r = 0;
    x.data = x.room;
    y.data = y.room;
    x.len = x.cap = y.len = y.cap = 0u;
    if (!coll_enter_(c, &env, &attached)) return 0;
    if (coll_key_make_(c, env, a, &x) && coll_key_make_(c, env, b, &y)) r = coll_keys_(x.data, x.len, y.data, y.len);
    if (x.cap > 0u) lnv_free(c->allocator, x.data, x.cap, 1u);
    if (y.cap > 0u) lnv_free(c->allocator, y.data, y.cap, 1u);
    coll_leave_(c, attached);
    return r;
}

#endif

int lnv_collator_compare(const LnvCollator *collator, LnvStr a, LnvStr b)
{
    const int r = collator != NULL && !lnv_str_eq(a, b) ? coll_compare_(collator, lnv_collate_cut_(a), lnv_collate_cut_(b)) : 0;
    return r != 0 ? r : lnv_str_cmp_natural(a, b);
}

/* ==== A list ============================================================================ */

/* Bytes of the key of a short name, so that most lists get along with one block: some 22 on Windows, 35 with glibc. */
#if defined(LNV_PLATFORM_WINDOWS)
#  define COLL_KEY_USUAL_ 24u
#else
#  define COLL_KEY_USUAL_ 48u
#endif

typedef struct CollEntry_ {
    uint64_t head;                   /* the first 8 bytes of the key as a number: most strings differ there */
    uint32_t index;
} CollEntry_;

typedef struct CollList_ {
    const LnvCollator *c;
    const LnvStr *items;
#if defined(LNV_PLATFORM_APPLE)
    CFStringRef *strings;
#else
    char *keys;                      /* behind each other */
    size_t used, cap;
    size_t *at;                      /* where the key of a string begins; one more than strings */
#endif
} CollList_;

static int coll_entries_(const CollList_ *l, const CollEntry_ *a, const CollEntry_ *b)
{
    int r;
#if defined(LNV_PLATFORM_APPLE)
    r = coll_strings_(l->c, l->strings[a->index], l->strings[b->index]);
#else
    const size_t x = l->at[a->index], y = l->at[b->index];
    if (a->head != b->head) return a->head < b->head ? -1 : 1;
    r = coll_keys_(l->keys + x, l->at[a->index + 1u] - x, l->keys + y, l->at[b->index + 1u] - y);
#endif
    return r != 0 ? r : lnv_str_cmp_natural(l->items[a->index], l->items[b->index]);
}

/* Merges runs of 1, 2, 4... entries; the first of two equal ones stays first. Returns the one of the two arrays that has the result. */
static CollEntry_ *coll_sort_(const CollList_ *l, CollEntry_ *from, CollEntry_ *to, size_t count)
{
    size_t run;
    for (run = 1u; run < count; run *= 2u) {
        CollEntry_ *const swap = from;
        size_t begin = 0u;
        while (begin < count) {
            const size_t middle = count - begin > run ? begin + run : count;
            const size_t end = count - middle > run ? middle + run : count;
            size_t a = begin, b = middle, n = begin;
            while (a < middle && b < end) to[n++] = coll_entries_(l, &from[a], &from[b]) <= 0 ? from[a++] : from[b++];
            while (a < middle) to[n++] = from[a++];
            while (b < end) to[n++] = from[b++];
            begin = end;
        }
        from = to;
        to = swap;
    }
    return from;
}

#if defined(LNV_PLATFORM_APPLE)

static LnvResult coll_list_open_(CollList_ *l, CollEntry_ *entries, uint32_t count)
{
    uint32_t i;
    l->strings = (CFStringRef *)lnv_alloc_array(l->c->allocator, count, sizeof(CFStringRef), sizeof(void *));
    if (l->strings == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(l->strings, 0, count * sizeof(CFStringRef));
    for (i = 0u; i < count; ++i) {
        l->strings[i] = coll_string_(lnv_collate_cut_(l->items[i]));
        if (l->strings[i] == NULL) return LNV_ERR_OUT_OF_MEMORY;
        entries[i].head = 0u;
        entries[i].index = i;
    }
    return LNV_OK;
}

static void coll_list_close_(CollList_ *l, uint32_t count)
{
    uint32_t i;
    if (l->strings == NULL) return;
    for (i = 0u; i < count; ++i) {
        if (l->strings[i] != NULL) CFRelease(l->strings[i]);
    }
    lnv_free(l->c->allocator, (void *)l->strings, count * sizeof(CFStringRef), sizeof(void *));
}

#else

static LnvResult coll_list_grow_(CollList_ *l, size_t more)
{
    size_t cap;
    char *keys;
    if (lnv_add_overflow_size(l->used, more, &cap)) return LNV_ERR_OVERFLOW;
    if (cap < l->cap + l->cap / 2u) cap = l->cap + l->cap / 2u;
    keys = (char *)lnv_realloc(l->c->allocator, l->keys, l->cap, cap, 1u);
    if (keys == NULL) return LNV_ERR_OUT_OF_MEMORY;
    l->keys = keys;
    l->cap = cap;
    return LNV_OK;
}

static LnvResult coll_list_keys_(CollList_ *l, void *env, CollEntry_ *entries, uint32_t count)
{
    uint32_t i, k;
    for (i = 0u; i < count; ++i) {
        const LnvStr s = lnv_collate_cut_(l->items[i]);
        uint64_t head = 0u;
        size_t len;
        LnvResult r = coll_key_(l->c, env, s, l->keys + l->used, l->cap - l->used, &len);
        if (r == LNV_ERR_LIMIT_EXCEEDED) {
            size_t need;
            if (lnv_add_overflow_size(len, 1u, &need)) return LNV_ERR_OVERFLOW;
            r = coll_list_grow_(l, need);
            if (r == LNV_OK) r = coll_key_(l->c, env, s, l->keys + l->used, l->cap - l->used, &len);
        }
        if (r != LNV_OK) return r;
        for (k = 0u; k < 8u; ++k) head = head << 8 | (k < len ? (unsigned char)l->keys[l->used + k] : 0u);
        entries[i].head = head;
        entries[i].index = i;
        l->at[i] = l->used;
        l->used += len;
    }
    l->at[count] = l->used;
    return LNV_OK;
}

static LnvResult coll_list_open_(CollList_ *l, CollEntry_ *entries, uint32_t count)
{
    void *env = NULL;
    bool attached = false;
    LnvResult r;
    size_t first;
    if (lnv_mul_overflow_size(count, COLL_KEY_USUAL_, &first) || first > SIZE_MAX / 2u) return LNV_ERR_OVERFLOW;
    l->at = (size_t *)lnv_alloc_array(l->c->allocator, (size_t)count + 1u, sizeof(size_t), sizeof(size_t));
    if (l->at == NULL) return LNV_ERR_OUT_OF_MEMORY;
    r = coll_list_grow_(l, first);
    if (r != LNV_OK) return r;
    if (!coll_enter_(l->c, &env, &attached)) return LNV_ERR_IO;
    r = coll_list_keys_(l, env, entries, count);
    coll_leave_(l->c, attached);
    return r;
}

static void coll_list_close_(CollList_ *l, uint32_t count)
{
    lnv_free(l->c->allocator, l->keys, l->cap, 1u);
    lnv_free(l->c->allocator, l->at, ((size_t)count + 1u) * sizeof(size_t), sizeof(size_t));
}

#endif

LnvResult lnv_collator_sort(const LnvCollator *collator, const LnvStr *items, uint32_t count, uint32_t *out_order, uint32_t *out_rank)
{
    CollList_ l;
    CollEntry_ *entries, *sorted;
    size_t bytes;
    uint32_t i;
    LnvResult r;
    LNV_VERIFY_ARG(collator != NULL && (items != NULL || count == 0u) && (out_order != NULL || out_rank != NULL));
    for (i = 0u; i < count; ++i) LNV_VERIFY_ARG(items[i].ptr != NULL || items[i].len == 0u);
    if (count == 0u) return LNV_OK;
    if (lnv_mul_overflow_size(count, 2u * sizeof(CollEntry_), &bytes)) return LNV_ERR_OVERFLOW;
    entries = (CollEntry_ *)lnv_alloc(collator->allocator, bytes, sizeof(uint64_t));
    if (entries == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(&l, 0, sizeof(l));
    l.c = collator;
    l.items = items;
    r = coll_list_open_(&l, entries, count);
    if (r == LNV_OK) {
        sorted = coll_sort_(&l, entries, entries + count, count);
        for (i = 0u; i < count; ++i) {
            const uint32_t at = sorted[i].index;
            if (out_order != NULL) out_order[i] = at;
            if (out_rank != NULL) out_rank[at] = i > 0u && lnv_str_eq(items[at], items[sorted[i - 1u].index]) ? out_rank[sorted[i - 1u].index] : i;
        }
    }
    coll_list_close_(&l, count);
    lnv_free(collator->allocator, entries, bytes, sizeof(uint64_t));
    return r;
}

/* ==== API =============================================================================== */

LnvResult lnv_collator_create(const LnvCollatorDesc *desc, LnvCollator **out_collator)
{
    const LnvCollatorDesc defaults = lnv_collator_desc_default();
    const LnvAllocator *allocator;
    LnvCollator *c;
    LnvResult r;
    LNV_VERIFY_ARG(out_collator != NULL);
    *out_collator = NULL;
    if (desc == NULL) desc = &defaults;
    LNV_VERIFY_ARG(LNV_DESC_HAS(desc, LnvCollatorDesc, platform) && (desc->flags & ~LNV_COLLATE_DIGITS_AS_TEXT) == 0u);
    LNV_VERIFY_ARG(desc->language == NULL || lnv_locale_tag_ok_(desc->language));
    allocator = desc->allocator != NULL ? desc->allocator : lnv_default_allocator();
    c = (LnvCollator *)lnv_alloc(allocator, sizeof(*c), sizeof(void *));
    if (c == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(c, 0, sizeof(*c));
    c->allocator = allocator;
    c->flags = desc->flags;
    r = coll_open_(c, desc);
    if (r != LNV_OK) {
        lnv_collator_destroy(c);
        return r;
    }
    *out_collator = c;
    return LNV_OK;
}

void lnv_collator_destroy(LnvCollator *collator)
{
    if (collator == NULL) return;
    coll_close_(collator);
    lnv_free(collator->allocator, collator, sizeof(*collator), sizeof(void *));
}

bool lnv_collator_has_language(const LnvCollator *collator)
{
    return collator != NULL && collator->has_language;
}
