/*
 * Lunivect Platform - strings in the order of a language (RFC-0042 section 7).
 * SPDX-License-Identifier: MIT
 *
 * @stability experimental
 */
#ifndef LUNIVECT_COLLATE_H
#define LUNIVECT_COLLATE_H

#include "lunivect/core/alloc.h"
#include "lunivect/platform.h"

LNV_EXTERN_C_BEGIN

typedef struct LnvCollator LnvCollator;

#define LNV_COLLATE_DIGITS_AS_TEXT 0x1u   /* "10" before "2"; without it numbers are ordered by their value (Windows: up to 19 digits) */
#define LNV_COLLATE_MAX_BYTES      1024u  /* the language decides by this much of a string; see lnv_collator_compare */

/** @stability experimental */
typedef struct LnvCollatorDesc {
    uint32_t size;                 /* = sizeof(LnvCollatorDesc) */
    uint32_t flags;                /* LNV_COLLATE_* */
    const char *language;          /* BCP 47: "zh-CN", "de". NULL: what the user has set in the system. Pass the language of
                                    * the user interface if it has its own */
    const LnvAllocator *allocator; /* NULL: lnv_default_allocator(). Must be usable from every thread that sorts */
    LnvPlatform *platform;         /* Android: needed, for access to Java. Not used elsewhere */
} LnvCollatorDesc;

/** Return a descriptor with `size` set and the rest 0 or NULL. @stability experimental */
LNV_INLINE LnvCollatorDesc lnv_collator_desc_default(void)
{
    LnvCollatorDesc d;
    d.size = (uint32_t)sizeof(d);
    d.flags = 0u;
    d.language = NULL;
    d.allocator = NULL;
    d.platform = NULL;
    return d;
}

/**
 * Prepare to order strings as people who read this language expect: Chinese (zh-CN) by pinyin, German with the umlauts
 * next to their letters. The order is that of the system. It differs between systems, between their versions and with what
 * the user has installed, so use it to show lists, and never store a result or rely on it in a file.
 * Where the system has no data for the language, the order is that of lnv_str_cmp_natural (Linux; see
 * lnv_collator_has_language), or the one the system has for all languages (Windows). After LNV_EVENT_LOCALE_CHANGED make
 * a new one if `language` was NULL.
 * @thread any-thread (Android: platform-thread)
 * @param desc NULL = defaults.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (also: `language` is not a language tag), LNV_ERR_OUT_OF_MEMORY,
 *         LNV_ERR_IO. Android also: LNV_ERR_WRONG_THREAD, LNV_ERR_PRECONDITION (`platform` is missing or not one of an
 *         activity).
 * @ownership Caller owns `*out_collator` (NULL after an error) and destroys it with lnv_collator_destroy. Copies `language`,
 *            borrows `platform` during the call. The allocator must outlive the collator.
 * @stability experimental
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_collator_create(const LnvCollatorDesc *desc, LnvCollator **out_collator);

/** Accepts NULL. No other thread may still use it. @thread any-thread @ownership Consumes `collator`. @return None. @stability experimental */
LNV_API void lnv_collator_destroy(LnvCollator *collator);

/**
 * False if the system has no data for the language and the order is that of lnv_str_cmp_natural. Windows, macOS, iOS and
 * Android do not tell: always true there.
 * @thread any-thread
 * @ownership Borrows `collator`.
 * @return See above; false for NULL.
 * @stability experimental
 */
LNV_API bool lnv_collator_has_language(const LnvCollator *collator);

/**
 * Compare two strings, for example to insert one into a sorted list. For a whole list use lnv_collator_sort, which is
 * several times as fast. Strings that the language counts as equal are ordered by lnv_str_cmp_natural, so 0 means
 * identical. Beyond LNV_COLLATE_MAX_BYTES only that function decides. Invalid UTF-8 is ordered in some way, always the same.
 * @thread any-thread; several threads may use one collator at the same time.
 * @ownership Borrows everything. Allocates for long strings; on macOS, iOS and Android always.
 * @return <0, 0 or >0. For a NULL collator, and when lnv_collator_sort would fail, the result of lnv_str_cmp_natural.
 * @stability experimental
 */
LNV_API int lnv_collator_compare(const LnvCollator *collator, LnvStr a, LnvStr b);

/**
 * Order a list. Blocks: 100 000 names take some 50 to 100 ms, so give long lists to a job.
 * @param out_order Room for `count`: out_order[0] is the index of the first string, and so on. May be NULL.
 * @param out_rank  Room for `count`: out_rank[i] is the place of items[i]; identical strings have the same. May be NULL, but
 *                  not both. Comparing two ranks is comparing the strings: use them in a LnvTableSortCmpFn, or when there
 *                  is a second column to sort by.
 * @thread any-thread; several threads may use one collator at the same time.
 * @ownership Borrows everything; writes the outputs. After an error they are untouched.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OVERFLOW, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_IO (the system refused a text).
 * @stability experimental
 */
LNV_API LnvResult lnv_collator_sort(const LnvCollator *collator, const LnvStr *items, uint32_t count,
                                    uint32_t *out_order, uint32_t *out_rank);

LNV_EXTERN_C_END

#endif /* LUNIVECT_COLLATE_H */
