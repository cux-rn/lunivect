/*
 * Lunivect Platform - internal: strings in the order of a language (RFC-0042 section 7).
 * SPDX-License-Identifier: MIT
 * Not installed. The functions on text are pure and unit-tested on every system.
 *
 * The systems have two ways: a function that compares, and one that makes a key, whose bytes are then compared. They do not
 * agree for every string, neither those of Windows nor those of glibc, so everything here uses the keys. Only Apple has none.
 */
#ifndef LUNIVECT_SRC_PLATFORM_COLLATE_INTERNAL_H
#define LUNIVECT_SRC_PLATFORM_COLLATE_INTERNAL_H

#include "lunivect/collate.h"
#include "lunivect/core/text.h"

LNV_EXTERN_C_BEGIN

/* Room for the longest text of lnv_collate_spell_numbers_: a digit before every other byte. */
#define LNV_COLLATE_SPELLED_MAX_ (LNV_COLLATE_MAX_BYTES + LNV_COLLATE_MAX_BYTES / 2u + 1u)

struct LnvCollator {
    const LnvAllocator *allocator;
    uint32_t flags;
    bool has_language;
#if defined(LNV_PLATFORM_WINDOWS)
    uint16_t name[85];       /* LOCALE_NAME_MAX_LENGTH */
#elif defined(LNV_PLATFORM_APPLE)
    const void *locale;      /* CFLocaleRef */
#else
    void *locale;            /* locale_t, or a global reference to an android.icu.text.Collator */
#endif
#if defined(__ANDROID__)
    void *vm;                /* JavaVM */
    void *get_key, *to_bytes;   /* jmethodID */
#endif
};

/* The first LNV_COLLATE_MAX_BYTES of `s`, less if that is in the middle of a character. */
LnvStr lnv_collate_cut_(LnvStr s);

/* `s` in UTF-16, with U+FFFD for what is not UTF-8. `out` has room for LNV_COLLATE_MAX_BYTES units, `s` is cut. */
uint32_t lnv_collate_utf16_(LnvStr s, uint16_t *out);

/*
 * Copy `s` (cut) with the count of its digits before each number, so that a byte by byte comparison orders numbers by their
 * value: "2" becomes "12" and "10" becomes "210". Zeros in front go away. Beyond 8 digits, a 9 stands for 8 more of them. A NUL
 * becomes 0x01. With LNV_COLLATE_DIGITS_AS_TEXT in `flags` only the last. `out` has LNV_COLLATE_SPELLED_MAX_ bytes and gets a NUL.
 */
size_t lnv_collate_spell_numbers_(LnvStr s, uint32_t flags, char *out);

/*
 * The parts that each system has. A key goes to `out`; `*out_len` is its length also if that is more than `cap`, and then
 * the result is LNV_ERR_LIMIT_EXCEEDED. Any number of threads may ask for keys at the same time.
 */
#if defined(__ANDROID__)
LnvResult lnv_collate_android_open_(LnvCollator *c, const LnvCollatorDesc *desc);
void lnv_collate_android_close_(LnvCollator *c);
/* Connects this thread with Java if it is not yet; `*out_attached` says whether to undo that. NULL: failed. */
void *lnv_collate_android_enter_(const LnvCollator *c, bool *out_attached);
void lnv_collate_android_leave_(const LnvCollator *c, bool attached);
LnvResult lnv_collate_android_key_(const LnvCollator *c, void *jni_env, LnvStr s, char *out, size_t cap, size_t *out_len);
#elif !defined(LNV_PLATFORM_WINDOWS) && !defined(LNV_PLATFORM_APPLE)
typedef size_t (*LnvCollateStrxfrmFn_)(char *dst, const char *src, size_t n, void *locale);
void lnv_collate_set_strxfrm_for_test_(LnvCollateStrxfrmFn_ fn);
#endif

LNV_EXTERN_C_END

#endif /* LUNIVECT_SRC_PLATFORM_COLLATE_INTERNAL_H */
