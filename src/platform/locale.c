/*
 * Lunivect Platform - pure BCP-47 locale text-direction helper (RFC-0026 §6.1).
 * SPDX-License-Identifier: MIT
 *
 * Clean-room implementation: zero heap allocation, zero global locale / ctype calls, bounded scan.
 * Known RTL script set: Unicode 16.0 letters with Bidi_Class R or AL, plus Aran (37 scripts).
 */
#include "lunivect/platform.h"

#include <string.h>

static bool lnv_loc_is_alpha_(unsigned char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static bool lnv_loc_is_digit_(unsigned char c)
{
    return c >= '0' && c <= '9';
}

static unsigned char lnv_loc_lower_(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') ? (unsigned char)(c - 'A' + 'a') : c;
}

static bool lnv_loc_is_sep_(unsigned char c)
{
    return c == '-' || c == '_';
}

/* 37 sorted ISO 15924 RTL script codes (lowercase): 22 from RFC-0026 §6.1 + 15 added (2026-12-21). */
static const char k_rtl_scripts_[37][5] = {
    "adlm", "arab", "aran", "armi", "avst", "chrs", "cprt", "elym", "gara", "hatr",
    "hebr", "hung", "khar", "lydi", "mand", "mani", "mend", "merc", "mero", "narb",
    "nbat", "nkoo", "orkh", "ougr", "palm", "phli", "phlp", "phnx", "prti", "rohg",
    "samr", "sarb", "sogd", "sogo", "syrc", "thaa", "yezi",
};

/* 16 sorted primary language subtags whose default writing direction is RTL (RFC-0026 §6.1). */
static const char *const k_rtl_languages_[16] = {
    "ar", "arc", "ckb", "dv", "fa", "he", "iw", "ji",
    "ks", "nqo", "ps", "sd", "syr", "ug", "ur", "yi",
};

static bool lnv_loc_script_is_rtl_(const char s[4])
{
    size_t lo = 0u;
    size_t hi = sizeof(k_rtl_scripts_) / sizeof(k_rtl_scripts_[0]);
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        int cmp = memcmp(s, k_rtl_scripts_[mid], 4u);
        if (cmp == 0) return true;
        if (cmp < 0) hi = mid;
        else lo = mid + 1u;
    }
    return false;
}

static bool lnv_loc_language_is_rtl_(const char *lang, size_t len)
{
    size_t lo = 0u;
    size_t hi = sizeof(k_rtl_languages_) / sizeof(k_rtl_languages_[0]);
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        int cmp = strcmp(lang, k_rtl_languages_[mid]);
        if (cmp == 0) return strlen(k_rtl_languages_[mid]) == len;
        if (cmp < 0) hi = mid;
        else lo = mid + 1u;
    }
    return false;
}

LnvLocaleTextDirection lnv_locale_text_direction(const char *bcp47)
{
    char primary[9];
    size_t primary_len = 0u;
    char script[4];
    bool has_script = false;
    bool has_region = false;
    bool has_variant = false;
    uint32_t extlang_count = 0u;
    size_t pos = 0u;
    uint32_t sub_idx = 0u;

    if (bcp47 == NULL || bcp47[0] == '\0') return LNV_LOCALE_DIRECTION_LTR;

    /* Bounded single-pass scan over subtags (never reads past LNV_LOCALE_TAG_MAX_LEN bytes). */
    while (pos <= (size_t)LNV_LOCALE_TAG_MAX_LEN) {
        size_t start = pos;
        size_t len = 0u;
        bool all_alpha = true;
        bool all_digit = true;
        unsigned char c;

        while (pos < (size_t)LNV_LOCALE_TAG_MAX_LEN) {
            c = (unsigned char)bcp47[pos];
            if (c == '\0' || lnv_loc_is_sep_(c)) break;
            if (!lnv_loc_is_alpha_(c) && !lnv_loc_is_digit_(c)) {
                return LNV_LOCALE_DIRECTION_LTR;
            }
            if (!lnv_loc_is_alpha_(c)) all_alpha = false;
            if (!lnv_loc_is_digit_(c)) all_digit = false;
            pos++;
            len++;
        }
        if (pos >= (size_t)LNV_LOCALE_TAG_MAX_LEN) {
            return LNV_LOCALE_DIRECTION_LTR;
        }
        if (len == 0u || len > 8u) return LNV_LOCALE_DIRECTION_LTR;

        if (sub_idx == 0u) {
            size_t k;
            if (len < 2u || !all_alpha) return LNV_LOCALE_DIRECTION_LTR;
            for (k = 0u; k < len; ++k) primary[k] = (char)lnv_loc_lower_((unsigned char)bcp47[start + k]);
            primary[len] = '\0';
            primary_len = len;
        } else if (len == 1u) {
            /* Singleton extension / private-use introducer (e.g. -u-, -t-, -x-): stop here. */
            if (pos + 1u >= (size_t)LNV_LOCALE_TAG_MAX_LEN ||
                bcp47[pos] == '\0' || bcp47[pos + 1u] == '\0') {
                return LNV_LOCALE_DIRECTION_LTR;
            }
            break;
        } else if (len == 4u && all_alpha) {
            size_t k;
            if (has_script || has_region || has_variant) return LNV_LOCALE_DIRECTION_LTR;
            for (k = 0u; k < 4u; ++k) script[k] = (char)lnv_loc_lower_((unsigned char)bcp47[start + k]);
            has_script = true;
        } else if ((len == 3u && all_alpha) && !has_script && !has_region && !has_variant) {
            extlang_count++;
            if (extlang_count > 3u) return LNV_LOCALE_DIRECTION_LTR;
        } else if (((len == 2u && all_alpha) || (len == 3u && all_digit)) && !has_region && !has_variant) {
            has_region = true;
        } else if (len >= 5u || (len == 4u && lnv_loc_is_digit_((unsigned char)bcp47[start]))) {
            has_variant = true;
        } else {
            return LNV_LOCALE_DIRECTION_LTR;
        }

        sub_idx++;
        c = (unsigned char)bcp47[pos];
        if (c == '\0') break;
        if (!lnv_loc_is_sep_(c)) return LNV_LOCALE_DIRECTION_LTR;
        pos++;
        if (pos >= (size_t)LNV_LOCALE_TAG_MAX_LEN || bcp47[pos] == '\0') {
            return LNV_LOCALE_DIRECTION_LTR;
        }
    }

    if (has_script) {
        return lnv_loc_script_is_rtl_(script) ? LNV_LOCALE_DIRECTION_RTL : LNV_LOCALE_DIRECTION_LTR;
    }
    return lnv_loc_language_is_rtl_(primary, primary_len) ? LNV_LOCALE_DIRECTION_RTL : LNV_LOCALE_DIRECTION_LTR;
}
