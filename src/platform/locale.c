/*
 * Lunivect Platform - pure BCP-47 text-direction helper (RFC-0026 §6.1).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/platform.h"

/* RFC 5646 §2.1 limits language tags to 255 characters; tags are ASCII. */
#define LNV_LOCALE_TAG_MAX_BYTES_ 255u
#define LNV_LOCALE_MAX_SUBTAGS_   128u

typedef struct LnvLocaleSubtag_ {
    size_t start;
    size_t length;
} LnvLocaleSubtag_;

typedef struct LnvLocaleWord_ {
    const char *text;
    size_t length;
} LnvLocaleWord_;

#define LNV_LOCALE_WORD_(s) { (s), sizeof(s) - 1u }

static const LnvLocaleWord_ lnv_locale_rtl_languages_[] = {
    LNV_LOCALE_WORD_("ar"),
    LNV_LOCALE_WORD_("he"),
    LNV_LOCALE_WORD_("iw"),
    LNV_LOCALE_WORD_("fa"),
    LNV_LOCALE_WORD_("ur"),
    LNV_LOCALE_WORD_("ps"),
    LNV_LOCALE_WORD_("sd"),
    LNV_LOCALE_WORD_("ug"),
    LNV_LOCALE_WORD_("yi"),
    LNV_LOCALE_WORD_("ji"),
    LNV_LOCALE_WORD_("dv"),
    LNV_LOCALE_WORD_("ckb"),
    LNV_LOCALE_WORD_("syr"),
    LNV_LOCALE_WORD_("nqo"),
    LNV_LOCALE_WORD_("arc"),
    LNV_LOCALE_WORD_("ks")
};

/* Unicode 16.0 Bidi-class R/AL scripts plus Aran, per the owner review of RFC-0026. */
static const LnvLocaleWord_ lnv_locale_rtl_scripts_[] = {
    LNV_LOCALE_WORD_("Arab"),
    LNV_LOCALE_WORD_("Aran"),
    LNV_LOCALE_WORD_("Hebr"),
    LNV_LOCALE_WORD_("Syrc"),
    LNV_LOCALE_WORD_("Thaa"),
    LNV_LOCALE_WORD_("Nkoo"),
    LNV_LOCALE_WORD_("Adlm"),
    LNV_LOCALE_WORD_("Mand"),
    LNV_LOCALE_WORD_("Samr"),
    LNV_LOCALE_WORD_("Mend"),
    LNV_LOCALE_WORD_("Rohg"),
    LNV_LOCALE_WORD_("Yezi"),
    LNV_LOCALE_WORD_("Chrs"),
    LNV_LOCALE_WORD_("Sogd"),
    LNV_LOCALE_WORD_("Elym"),
    LNV_LOCALE_WORD_("Hatr"),
    LNV_LOCALE_WORD_("Armi"),
    LNV_LOCALE_WORD_("Phnx"),
    LNV_LOCALE_WORD_("Lydi"),
    LNV_LOCALE_WORD_("Avst"),
    LNV_LOCALE_WORD_("Khar"),
    LNV_LOCALE_WORD_("Orkh"),
    LNV_LOCALE_WORD_("Hung"),
    LNV_LOCALE_WORD_("Cprt"),
    LNV_LOCALE_WORD_("Gara"),
    LNV_LOCALE_WORD_("Mani"),
    LNV_LOCALE_WORD_("Merc"),
    LNV_LOCALE_WORD_("Mero"),
    LNV_LOCALE_WORD_("Narb"),
    LNV_LOCALE_WORD_("Nbat"),
    LNV_LOCALE_WORD_("Ougr"),
    LNV_LOCALE_WORD_("Palm"),
    LNV_LOCALE_WORD_("Phli"),
    LNV_LOCALE_WORD_("Phlp"),
    LNV_LOCALE_WORD_("Prti"),
    LNV_LOCALE_WORD_("Sarb"),
    LNV_LOCALE_WORD_("Sogo")
};

static uint8_t lnv_locale_ascii_lower_(uint8_t c)
{
    if (c >= (uint8_t)'A' && c <= (uint8_t)'Z') {
        return (uint8_t)(c + (uint8_t)('a' - 'A'));
    }
    return c;
}

static bool lnv_locale_is_alpha_(uint8_t c)
{
    return (c >= (uint8_t)'A' && c <= (uint8_t)'Z') || (c >= (uint8_t)'a' && c <= (uint8_t)'z');
}

static bool lnv_locale_is_digit_(uint8_t c)
{
    return c >= (uint8_t)'0' && c <= (uint8_t)'9';
}

static bool lnv_locale_is_alnum_(uint8_t c)
{
    return lnv_locale_is_alpha_(c) || lnv_locale_is_digit_(c);
}

static bool lnv_locale_tag_length_(const char *tag, size_t *out_length)
{
    size_t i;

    if (tag == NULL) {
        return false;
    }
    for (i = 0u; i <= (size_t)LNV_LOCALE_TAG_MAX_BYTES_; ++i) {
        if (tag[i] == '\0') {
            *out_length = i;
            return true;
        }
    }
    return false;
}

static bool lnv_locale_split_subtags_(const char *tag, size_t length,
                                      LnvLocaleSubtag_ *subtags, size_t *out_count)
{
    size_t count = 0u;
    size_t start = 0u;
    size_t i;

    for (i = 0u; i <= length; ++i) {
        if (i < length && tag[i] != '-' && tag[i] != '_') {
            if (!lnv_locale_is_alnum_((uint8_t)tag[i])) {
                return false;
            }
            continue;
        }
        if (i == start || count >= (size_t)LNV_LOCALE_MAX_SUBTAGS_) {
            return false;
        }
        subtags[count].start = start;
        subtags[count].length = i - start;
        if (subtags[count].length > 8u) {
            return false;
        }
        ++count;
        start = i + 1u;
    }
    *out_count = count;
    return count != 0u;
}

static bool lnv_locale_subtag_is_alpha_(const char *tag, const LnvLocaleSubtag_ *subtag)
{
    size_t i;
    for (i = 0u; i < subtag->length; ++i) {
        if (!lnv_locale_is_alpha_((uint8_t)tag[subtag->start + i])) {
            return false;
        }
    }
    return true;
}

static bool lnv_locale_subtag_is_digits_(const char *tag, const LnvLocaleSubtag_ *subtag)
{
    size_t i;
    for (i = 0u; i < subtag->length; ++i) {
        if (!lnv_locale_is_digit_((uint8_t)tag[subtag->start + i])) {
            return false;
        }
    }
    return true;
}

static bool lnv_locale_subtag_equals_(const char *tag, const LnvLocaleSubtag_ *subtag,
                                      const char *word, size_t word_length)
{
    size_t i;

    if (subtag->length != word_length) {
        return false;
    }
    for (i = 0u; i < word_length; ++i) {
        uint8_t actual = lnv_locale_ascii_lower_((uint8_t)tag[subtag->start + i]);
        uint8_t expected = lnv_locale_ascii_lower_((uint8_t)word[i]);
        if (actual != expected) {
            return false;
        }
    }
    return true;
}

static bool lnv_locale_subtag_in_words_(const char *tag, const LnvLocaleSubtag_ *subtag,
                                        const LnvLocaleWord_ *words, size_t word_count)
{
    size_t i;
    for (i = 0u; i < word_count; ++i) {
        if (lnv_locale_subtag_equals_(tag, subtag, words[i].text, words[i].length)) {
            return true;
        }
    }
    return false;
}

static bool lnv_locale_subtag_is_region_(const char *tag, const LnvLocaleSubtag_ *subtag)
{
    return (subtag->length == 2u && lnv_locale_subtag_is_alpha_(tag, subtag)) ||
           (subtag->length == 3u && lnv_locale_subtag_is_digits_(tag, subtag));
}

static bool lnv_locale_subtag_is_variant_(const char *tag, const LnvLocaleSubtag_ *subtag)
{
    if (subtag->length >= 5u && subtag->length <= 8u) {
        return true;
    }
    return subtag->length == 4u &&
           lnv_locale_is_digit_((uint8_t)tag[subtag->start]);
}

static bool lnv_locale_subtag_is_private_use_(const char *tag, const LnvLocaleSubtag_ *subtag)
{
    return lnv_locale_subtag_equals_(tag, subtag, "x", 1u);
}

/* Return the duplicate-detection slot for a BCP-47 extension singleton (excluding x). */
static size_t lnv_locale_singleton_slot_(const char *tag, const LnvLocaleSubtag_ *subtag)
{
    uint8_t c;

    if (subtag->length != 1u) {
        return 36u;
    }
    c = lnv_locale_ascii_lower_((uint8_t)tag[subtag->start]);
    if (c >= (uint8_t)'0' && c <= (uint8_t)'9') {
        return (size_t)(c - (uint8_t)'0');
    }
    if (c >= (uint8_t)'a' && c <= (uint8_t)'w') {
        return 10u + (size_t)(c - (uint8_t)'a');
    }
    if (c >= (uint8_t)'y' && c <= (uint8_t)'z') {
        return 33u + (size_t)(c - (uint8_t)'y');
    }
    return 36u;
}

static bool lnv_locale_subtags_equal_(const char *tag,
                                      const LnvLocaleSubtag_ *a,
                                      const LnvLocaleSubtag_ *b)
{
    size_t i;

    if (a->length != b->length) {
        return false;
    }
    for (i = 0u; i < a->length; ++i) {
        uint8_t ca = lnv_locale_ascii_lower_((uint8_t)tag[a->start + i]);
        uint8_t cb = lnv_locale_ascii_lower_((uint8_t)tag[b->start + i]);
        if (ca != cb) {
            return false;
        }
    }
    return true;
}

static bool lnv_locale_parse_tag_(const char *tag, size_t length,
                                  LnvLocaleSubtag_ *subtags,
                                  size_t *out_language_index, size_t *out_script_index)
{
    bool seen_singletons[36] = { false };
    size_t count;
    size_t index;
    size_t language_length;
    size_t extlang_count = 0u;
    size_t variant_start;
    size_t i;

    if (!lnv_locale_split_subtags_(tag, length, subtags, &count)) {
        return false;
    }
    *out_script_index = SIZE_MAX;
    *out_language_index = SIZE_MAX;

    /* A private-use-only tag is well-formed but has no language/script direction. */
    if (lnv_locale_subtag_is_private_use_(tag, &subtags[0])) {
        return count >= 2u;
    }

    language_length = subtags[0].length;
    if (!lnv_locale_subtag_is_alpha_(tag, &subtags[0]) ||
        !((language_length >= 2u && language_length <= 3u) ||
          (language_length == 4u) ||
          (language_length >= 5u && language_length <= 8u))) {
        return false;
    }
    *out_language_index = 0u;
    index = 1u;

    /* RFC 5646 permits up to three extlang subtags after a 2- or 3-letter language. */
    if (language_length <= 3u) {
        while (index < count && extlang_count < 3u && subtags[index].length == 3u &&
               lnv_locale_subtag_is_alpha_(tag, &subtags[index])) {
            ++index;
            ++extlang_count;
        }
    }

    /* A script is recognized only in the BCP-47 script position. */
    if (index < count && subtags[index].length == 4u &&
        lnv_locale_subtag_is_alpha_(tag, &subtags[index])) {
        *out_script_index = index;
        ++index;
    }

    if (index < count && lnv_locale_subtag_is_region_(tag, &subtags[index])) {
        ++index;
    }

    variant_start = index;
    while (index < count && lnv_locale_subtag_is_variant_(tag, &subtags[index])) {
        for (i = variant_start; i < index; ++i) {
            if (lnv_locale_subtags_equal_(tag, &subtags[i], &subtags[index])) {
                return false;
            }
        }
        ++index;
    }

    /* Extension subtags are validated but never considered as script subtags. */
    while (index < count && lnv_locale_singleton_slot_(tag, &subtags[index]) < 36u) {
        size_t slot = lnv_locale_singleton_slot_(tag, &subtags[index]);
        size_t extension_value_start;

        if (seen_singletons[slot]) {
            return false;
        }
        seen_singletons[slot] = true;
        ++index;
        extension_value_start = index;
        while (index < count && subtags[index].length >= 2u && subtags[index].length <= 8u) {
            ++index;
        }
        if (index == extension_value_start) {
            return false;
        }
    }

    if (index < count && lnv_locale_subtag_is_private_use_(tag, &subtags[index])) {
        ++index;
        if (index == count) {
            return false;
        }
        index = count; /* All remaining 1..8 character subtags are private-use payload. */
    }

    return index == count;
}

LnvLocaleTextDirection lnv_locale_text_direction(const char *bcp47)
{
    LnvLocaleSubtag_ subtags[LNV_LOCALE_MAX_SUBTAGS_];
    size_t length;
    size_t language_index;
    size_t script_index;

    if (!lnv_locale_tag_length_(bcp47, &length) ||
        !lnv_locale_parse_tag_(bcp47, length, subtags, &language_index, &script_index)) {
        return LNV_LOCALE_DIRECTION_LTR;
    }
    if (language_index == SIZE_MAX) {
        return LNV_LOCALE_DIRECTION_LTR;
    }
    if (script_index != SIZE_MAX) {
        return lnv_locale_subtag_in_words_(bcp47, &subtags[script_index],
                                           lnv_locale_rtl_scripts_,
                                           sizeof(lnv_locale_rtl_scripts_) /
                                               sizeof(lnv_locale_rtl_scripts_[0]))
                   ? LNV_LOCALE_DIRECTION_RTL
                   : LNV_LOCALE_DIRECTION_LTR;
    }
    return lnv_locale_subtag_in_words_(bcp47, &subtags[language_index],
                                       lnv_locale_rtl_languages_,
                                       sizeof(lnv_locale_rtl_languages_) /
                                           sizeof(lnv_locale_rtl_languages_[0]))
               ? LNV_LOCALE_DIRECTION_RTL
               : LNV_LOCALE_DIRECTION_LTR;
}

#undef LNV_LOCALE_WORD_
