/*
 * Lunivect Platform - pure BCP-47 locale text-direction & native locale normalization (RFC-0026 §6.1, KI-297).
 * SPDX-License-Identifier: MIT
 *
 * Clean-room implementation: zero global locale / ctype calls, bounded scans, C17/C++17 clean.
 * Known RTL script set: Unicode 16.0 letters with Bidi_Class R or AL, plus Aran (37 scripts).
 */
#include "platform_internal.h"

#include <string.h>

#if defined(__ANDROID__)
#  include <android/api-level.h>
#  include <jni.h>
#endif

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

static unsigned char lnv_loc_upper_(unsigned char c)
{
    return (c >= 'a' && c <= 'z') ? (unsigned char)(c - 'a' + 'A') : c;
}

static bool lnv_loc_is_sep_(unsigned char c)
{
    return c == '-' || c == '_';
}

static bool lnv_loc_is_space_(unsigned char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static bool lnv_loc_ascii_ieq_both_(const char *a, const char *b, size_t n)
{
    size_t i;
    for (i = 0u; i < n; ++i) {
        if (lnv_loc_lower_((unsigned char)a[i]) != lnv_loc_lower_((unsigned char)b[i])) return false;
    }
    return true;
}

static bool lnv_loc_ascii_ieq_n_(const char *s, size_t n, const char *lit_lower)
{
    size_t i;
    for (i = 0u; i < n; ++i) {
        if (lit_lower[i] == '\0') return false;
        if (lnv_loc_lower_((unsigned char)s[i]) != (unsigned char)lit_lower[i]) return false;
    }
    return lit_lower[n] == '\0';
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
    while (pos < (size_t)LNV_LOCALE_TAG_MAX_LEN) {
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

/* ==== Native BCP-47 locale normalization (KI-297) ============================================= */

static bool lnv_loc_is_c_or_posix_base_(const char *s, size_t len)
{
    return (len == 1u && s[0] == 'C') || (len == 5u && memcmp(s, "POSIX", 5u) == 0);
}

static bool lnv_loc_is_c_or_posix_(const char *s)
{
    size_t len = 0u;
    if (s == NULL || s[0] == '\0') return false;
    while (len < (size_t)LNV_LOCALE_TAG_MAX_LEN && s[len] != '\0' && s[len] != '.' && s[len] != '@') {
        len++;
    }
    return lnv_loc_is_c_or_posix_base_(s, len);
}

static bool lnv_loc_normalize_tag_(const char *raw, bool preserve_case,
                                   char out[LNV_LOCALE_TAG_MAX_LEN], size_t *out_len)
{
    size_t i = 0u;
    size_t pos = 0u;
    uint32_t sub_idx = 0u;
    bool in_extension = false;
    if (raw == NULL || raw[0] == '\0') return false;
    while (raw[i] != '\0') {
        size_t start = pos;
        size_t slen = 0u;
        bool all_alpha = true;
        while (raw[i] != '\0' && !lnv_loc_is_sep_((unsigned char)raw[i])) {
            unsigned char c = (unsigned char)raw[i++];
            bool alpha = lnv_loc_is_alpha_(c);
            bool digit = lnv_loc_is_digit_(c);
            if (!alpha && !digit) return false;
            if (!alpha) all_alpha = false;
            if (pos + 1u >= (size_t)LNV_LOCALE_TAG_MAX_LEN) return false;
            out[pos++] = (char)(preserve_case ? c : lnv_loc_lower_(c));
            slen++;
        }
        if (slen == 0u || slen > 8u) return false;
        if (sub_idx == 0u && (slen < 2u || !all_alpha)) return false;
        if (!in_extension && sub_idx >= 1u && slen == 1u) {
            in_extension = true;
        } else if (!preserve_case && !in_extension) {
            if (sub_idx >= 1u && slen == 4u && all_alpha) {
                out[start] = (char)lnv_loc_upper_((unsigned char)out[start]);
            } else if (sub_idx >= 1u && slen == 2u && all_alpha) {
                out[start] = (char)lnv_loc_upper_((unsigned char)out[start]);
                out[start + 1u] = (char)lnv_loc_upper_((unsigned char)out[start + 1u]);
            }
        }
        sub_idx++;
        if (raw[i] != '\0') {
            i++;
            if (raw[i] == '\0' || pos + 1u >= (size_t)LNV_LOCALE_TAG_MAX_LEN) return false;
            out[pos++] = '-';
        }
    }
    out[pos] = '\0';
    *out_len = pos;
    return true;
}

bool lnv_locale_tag_ok_(const char *tag)
{
    char out[LNV_LOCALE_TAG_MAX_LEN];
    size_t n = 0u;
    return tag != NULL && strchr(tag, '_') == NULL && lnv_loc_normalize_tag_(tag, true, out, &n);
}

bool lnv_locale_posix_to_bcp47_(const char *posix, char out[LNV_LOCALE_TAG_MAX_LEN], size_t *out_len)
{
    size_t i = 0u;
    size_t base_len = 0u;
    const char *mod = NULL;
    size_t mod_len = 0u;
    const char *mod_script = NULL;
    char base[LNV_LOCALE_TAG_MAX_LEN];
    size_t pos = 0u;
    size_t bi = 0u;
    uint32_t sub_idx = 0u;
    bool has_script_at_1 = false;

    if (out_len != NULL) *out_len = 0u;
    if (posix == NULL || posix[0] == '\0') return false;

    /* Split ll_CC[.charset][@modifier] with strict upper bound. */
    while (i < (size_t)LNV_LOCALE_TAG_MAX_LEN && posix[i] != '\0' && posix[i] != '.' && posix[i] != '@') {
        base[base_len++] = posix[i++];
    }
    if (i >= (size_t)LNV_LOCALE_TAG_MAX_LEN) return false;
    base[base_len] = '\0';
    if (base_len == 0u || lnv_loc_is_c_or_posix_base_(base, base_len)) return false;

    /* Skip optional .charset */
    if (posix[i] == '.') {
        i++;
        while (i < (size_t)LNV_LOCALE_TAG_MAX_LEN && posix[i] != '\0' && posix[i] != '@') {
            i++;
        }
        if (i >= (size_t)LNV_LOCALE_TAG_MAX_LEN) return false;
    }
    /* Read optional @modifier */
    if (posix[i] == '@') {
        i++;
        mod = posix + i;
        while (i < (size_t)LNV_LOCALE_TAG_MAX_LEN && posix[i] != '\0') {
            i++;
            mod_len++;
        }
        if (i >= (size_t)LNV_LOCALE_TAG_MAX_LEN) return false;
        if (lnv_loc_ascii_ieq_n_(mod, mod_len, "latin")) mod_script = "Latn";
        else if (lnv_loc_ascii_ieq_n_(mod, mod_len, "cyrillic")) mod_script = "Cyrl";
        else if (lnv_loc_ascii_ieq_n_(mod, mod_len, "devanagari")) mod_script = "Deva";
    }

    /* Check if subtag #1 is already a 4-letter ISO 15924 script so modifier won't duplicate it. */
    {
        size_t s = 0u;
        while (s < base_len && !lnv_loc_is_sep_((unsigned char)base[s])) s++;
        if (s < base_len) {
            size_t s1_start = s + 1u;
            size_t s1 = s1_start;
            bool all_a = true;
            while (s1 < base_len && !lnv_loc_is_sep_((unsigned char)base[s1])) {
                if (!lnv_loc_is_alpha_((unsigned char)base[s1])) all_a = false;
                s1++;
            }
            if (s1 - s1_start == 4u && all_a) has_script_at_1 = true;
        }
    }

    while (bi < base_len) {
        size_t start = pos;
        size_t slen = 0u;
        bool all_alpha = true;
        while (bi < base_len && !lnv_loc_is_sep_((unsigned char)base[bi])) {
            unsigned char c = (unsigned char)base[bi++];
            bool alpha = lnv_loc_is_alpha_(c);
            bool digit = lnv_loc_is_digit_(c);
            if (!alpha && !digit) return false;
            if (!alpha) all_alpha = false;
            if (pos + 1u >= (size_t)LNV_LOCALE_TAG_MAX_LEN) return false;
            out[pos++] = (char)lnv_loc_lower_(c);
            slen++;
        }
        if (slen == 0u || slen > 8u) return false;
        if (sub_idx == 0u && (slen < 2u || !all_alpha)) return false;
        if (sub_idx >= 1u && slen == 4u && all_alpha) {
            out[start] = (char)lnv_loc_upper_((unsigned char)out[start]);
        } else if (sub_idx >= 1u && slen == 2u && all_alpha) {
            out[start] = (char)lnv_loc_upper_((unsigned char)out[start]);
            out[start + 1u] = (char)lnv_loc_upper_((unsigned char)out[start + 1u]);
        }
        if (sub_idx == 0u && mod_script != NULL && !has_script_at_1) {
            /* Delay script insertion until after any 3-letter extlang subtag (RFC 5646 §2.1). */
            bool next_is_extlang = false;
            if (bi < base_len) {
                size_t nb = bi + 1u, ne = nb;
                bool all_a = true;
                while (ne < base_len && !lnv_loc_is_sep_((unsigned char)base[ne])) {
                    if (!lnv_loc_is_alpha_((unsigned char)base[ne])) all_a = false;
                    ne++;
                }
                if (ne - nb == 3u && all_a) next_is_extlang = true;
            }
            if (!next_is_extlang) {
                if (pos + 6u >= (size_t)LNV_LOCALE_TAG_MAX_LEN) return false;
                out[pos++] = '-';
                memcpy(out + pos, mod_script, 4u);
                pos += 4u;
                has_script_at_1 = true;
            }
        } else if (sub_idx == 1u && slen == 3u && all_alpha && mod_script != NULL && !has_script_at_1) {
            if (pos + 6u >= (size_t)LNV_LOCALE_TAG_MAX_LEN) return false;
            out[pos++] = '-';
            memcpy(out + pos, mod_script, 4u);
            pos += 4u;
            has_script_at_1 = true;
        }
        sub_idx++;
        if (bi < base_len) {
            bi++;
            if (bi >= base_len || pos + 1u >= (size_t)LNV_LOCALE_TAG_MAX_LEN) return false;
            out[pos++] = '-';
        }
    }
    out[pos] = '\0';
    if (out_len != NULL) *out_len = pos;
    return pos > 0u;
}

/* ==== Names of glibc locales ============================================================ */

bool lnv_locale_posix_base_(const char *language, const char *user, char *out, size_t cap)
{
    /* Languages whose name is not also that of their usual country. */
    static const char usual[] =
        "ar EG\0be BY\0bn BD\0bs BA\0ca ES\0cs CZ\0cy GB\0da DK\0el GR\0en US\0et EE\0eu ES\0fa IR\0ga IE\0gl ES\0he IL\0hi IN\0hy AM\0ja JP\0"
        "ka GE\0kk KZ\0km KH\0ko KR\0ms MY\0nb NO\0nn NO\0pt BR\0sl SI\0sq AL\0sr RS\0sv SE\0ta IN\0uk UA\0ur PK\0vi VN\0zh CN\0";
    char lang[4] = "", script[5] = "", region[4] = "";
    const char *s = language;
    size_t part, i;
    for (part = 0u; *s != '\0'; ++part) {
        size_t n = 0u;
        while (s[n] != '\0' && s[n] != '-' && s[n] != '_') ++n;
        if (part == 0u && (n < 2u || n > 3u)) return false;
        if (part == 0u) {
            memcpy(lang, s, n);
        } else if (n == 1u) {
            break;                                       /* an extension */
        } else if (n == 4u && region[0] == '\0' && script[0] == '\0' && !(s[0] >= '0' && s[0] <= '9')) {
            memcpy(script, s, n);
        } else if ((n == 2u || (n == 3u && s[0] >= '0' && s[0] <= '9')) && region[0] == '\0') {
            memcpy(region, s, n);
        }
        s += n;
        if (*s != '\0') ++s;
    }
    for (i = 0u; lang[i] != '\0'; ++i) lang[i] = (char)(lang[i] | 0x20);
    for (i = 0u; script[i] != '\0'; ++i) script[i] = (char)(i == 0u ? script[i] & ~0x20 : script[i] | 0x20);
    for (i = 0u; region[i] != '\0'; ++i) region[i] = (char)(region[i] >= 'a' && region[i] <= 'z' ? region[i] - ('a' - 'A') : region[i]);
    if (i == 0u && strcmp(script, "Hant") == 0) memcpy(region, "TW", 3u);
    if (region[0] == '\0' && script[0] == '\0' && user != NULL && strncmp(user, lang, strlen(lang)) == 0 && user[strlen(lang)] == '_') {
        const char *r = user + strlen(lang) + 1u;      /* the user's own region */
        for (i = 0u; i < 3u && r[i] != '\0' && r[i] != '.' && r[i] != '@'; ++i) region[i] = r[i];
        region[i] = '\0';
    }
    for (s = usual; region[0] == '\0' && *s != '\0'; s += 6) {
        if (memcmp(s, lang, 2u) == 0 && lang[2] == '\0') memcpy(region, s + 3, 3u);
    }
    if (region[0] == '\0') {
        for (i = 0u; i < 2u; ++i) region[i] = (char)(lang[i] - ('a' - 'A'));
        region[2] = '\0';
    }
    {
        const char *const modifier = strcmp(script, "Latn") == 0 && strcmp(lang, "sr") == 0 ? "@latin" : "";
        const size_t a = strlen(lang), b = strlen(region), c = strlen(modifier);
        if (a + 1u + b + c + 1u > cap) return false;
        memcpy(out, lang, a);
        out[a] = '_';
        memcpy(out + a + 1u, region, b);
        memcpy(out + a + 1u + b, modifier, c + 1u);
    }
    return true;
}

bool lnv_locale_posix_name_(const char *language, const char *user, char *out, size_t cap)
{
    char base[48];
    const char *modifier;
    size_t n, m;
    if (language != NULL) {
        if (!lnv_locale_posix_base_(language, user, base, sizeof(base))) return false;
    } else {
        n = user != NULL ? strlen(user) : 0u;
        if (n == 0u || n >= sizeof(base) || lnv_loc_is_c_or_posix_(user)) return false;
        memcpy(base, user, n + 1u);
    }
    /* Always the one with UTF-8: "de_DE" alone is Latin-1. */
    n = strcspn(base, ".@");
    modifier = strchr(base, '@');
    m = modifier != NULL ? strlen(modifier) : 0u;
    if (n + 6u + m >= cap) return false;
    memcpy(out, base, n);
    memcpy(out + n, ".UTF-8", 7u);
    if (modifier != NULL) memcpy(out + n + 6u, modifier, m + 1u);
    return true;
}

LnvResult lnv_locale_append_unique_bcp47_(LnvStrBuf *out_nul_separated, size_t orig_len,
                                          size_t *io_appended, uint32_t *io_count,
                                          const char *raw_tag, bool preserve_case)
{
    char norm[LNV_LOCALE_TAG_MAX_LEN];
    size_t nlen = 0u, need = 0u, next_bytes = 0u, pos;
    if (*io_count >= LNV_LOCALE_MAX_TAGS) return LNV_OK;
    if (!lnv_loc_normalize_tag_(raw_tag, preserve_case, norm, &nlen)) return LNV_OK;
    if (lnv_add_overflow_size(nlen, 1u, &need) ||
        lnv_add_overflow_size(*io_appended, need, &next_bytes) ||
        next_bytes > (size_t)LNV_LOCALE_MAX_BYTES) {
        return LNV_OK;
    }
    pos = orig_len;
    while (pos < out_nul_separated->len) {
        const char *existing = out_nul_separated->data + pos;
        size_t avail = out_nul_separated->len - pos;
        size_t elen = 0u;
        while (elen < avail && existing[elen] != '\0') elen++;
        if (elen == nlen && lnv_loc_ascii_ieq_both_(existing, norm, nlen)) return LNV_OK;
        pos += elen + (elen < avail ? 1u : 0u);
    }
    if (lnv_strbuf_append(out_nul_separated, lnv_str_make(norm, need)) != LNV_OK) {
        return LNV_ERR_OUT_OF_MEMORY;
    }
    *io_appended = next_bytes;
    (*io_count)++;
    return LNV_OK;
}

LnvResult lnv_locale_from_posix_env_(const char *env_language, const char *env_lc_all,
                                     const char *env_lc_messages, const char *env_lang,
                                     LnvStrBuf *out_nul_separated, uint32_t *out_count,
                                     bool *out_explicit_posix_c)
{
    const char *eff = NULL;
    size_t orig_len = out_nul_separated->len;
    size_t appended = 0u;
    uint32_t count = 0u;
    char norm[LNV_LOCALE_TAG_MAX_LEN];
    size_t nlen = 0u;

    if (out_count != NULL) *out_count = 0u;
    if (out_explicit_posix_c != NULL) *out_explicit_posix_c = false;

    if (env_lc_all != NULL && env_lc_all[0] != '\0') eff = env_lc_all;
    else if (env_lc_messages != NULL && env_lc_messages[0] != '\0') eff = env_lc_messages;
    else if (env_lang != NULL && env_lang[0] != '\0') eff = env_lang;

    if (eff == NULL || lnv_loc_is_c_or_posix_(eff)) {
        if (out_explicit_posix_c != NULL) *out_explicit_posix_c = true;
        return LNV_OK;
    }

    if (eff != NULL && env_language != NULL && env_language[0] != '\0') {
        size_t i = 0u;
        while (env_language[i] != '\0') {
            char tok[LNV_LOCALE_TAG_MAX_LEN];
            size_t tlen = 0u;
            bool too_long = false;
            while (env_language[i] != '\0' && env_language[i] != ':') {
                if (tlen + 1u < sizeof(tok)) tok[tlen++] = env_language[i];
                else too_long = true;
                i++;
            }
            if (env_language[i] == ':') i++;
            if (!too_long && tlen > 0u) {
                tok[tlen] = '\0';
                if (lnv_locale_posix_to_bcp47_(tok, norm, &nlen)) {
                    LnvResult r = lnv_locale_append_unique_bcp47_(out_nul_separated, orig_len,
                                                                  &appended, &count, norm, true);
                    if (r != LNV_OK) return r;
                }
            }
        }
    }

    if (eff != NULL && lnv_locale_posix_to_bcp47_(eff, norm, &nlen)) {
        LnvResult r = lnv_locale_append_unique_bcp47_(out_nul_separated, orig_len,
                                                      &appended, &count, norm, true);
        if (r != LNV_OK) return r;
    }

    if (out_count != NULL) *out_count = count;
    return LNV_OK;
}

LnvResult lnv_locale_from_win32_multisz_(const uint16_t *wbuf, size_t wlen,
                                         LnvStrBuf *out_nul_separated, uint32_t *out_count)
{
    size_t orig_len = out_nul_separated->len;
    size_t appended = 0u;
    uint32_t count = 0u;
    size_t pos = 0u;
    if (out_count != NULL) *out_count = 0u;
    if (wbuf == NULL || wlen == 0u) return LNV_OK;
    while (pos < wlen && wbuf[pos] != 0u) {
        char tag[LNV_LOCALE_TAG_MAX_LEN];
        size_t tlen = 0u;
        bool valid = true;
        while (pos < wlen && wbuf[pos] != 0u) {
            uint16_t wc = wbuf[pos++];
            if (wc >= 0x80u || tlen + 1u >= sizeof(tag)) {
                valid = false;
            } else {
                tag[tlen++] = (char)wc;
            }
        }
        if (pos < wlen) pos++;
        if (valid && tlen > 0u) {
            LnvResult r;
            tag[tlen] = '\0';
            r = lnv_locale_append_unique_bcp47_(out_nul_separated, orig_len, &appended, &count, tag, false);
            if (r != LNV_OK) return r;
        }
    }
    if (out_count != NULL) *out_count = count;
    return LNV_OK;
}

LnvResult lnv_locale_from_bcp47_csv_(const char *csv, LnvStrBuf *out_nul_separated,
                                     uint32_t *out_count, bool preserve_case)
{
    size_t orig_len = out_nul_separated->len;
    size_t appended = 0u;
    uint32_t count = 0u;
    size_t i = 0u;
    if (out_count != NULL) *out_count = 0u;
    if (csv == NULL) return LNV_OK;
    while (csv[i] != '\0') {
        char tok[LNV_LOCALE_TAG_MAX_LEN];
        size_t tlen = 0u;
        bool too_long = false;
        while (lnv_loc_is_space_((unsigned char)csv[i])) i++;
        if (csv[i] == '\0') break;
        while (csv[i] != '\0' && csv[i] != ',') {
            if (tlen + 1u < sizeof(tok)) tok[tlen++] = csv[i];
            else too_long = true;
            i++;
        }
        if (csv[i] == ',') i++;
        while (tlen > 0u && lnv_loc_is_space_((unsigned char)tok[tlen - 1u])) tlen--;
        if (!too_long && tlen > 0u) {
            LnvResult r;
            tok[tlen] = '\0';
            r = lnv_locale_append_unique_bcp47_(out_nul_separated, orig_len, &appended, &count, tok, preserve_case);
            if (r != LNV_OK) return r;
        }
    }
    if (out_count != NULL) *out_count = count;
    return LNV_OK;
}

#if defined(__ANDROID__)
#  if defined(__cplusplus)
#    define LNV_JNI_CALL_(env, fn, ...) (env)->fn(__VA_ARGS__)
#    define LNV_JNI_CALL0_(env, fn) (env)->fn()
#  else
#    define LNV_JNI_CALL_(env, fn, ...) (*(env))->fn((env), __VA_ARGS__)
#    define LNV_JNI_CALL0_(env, fn) (*(env))->fn((env))
#  endif
LnvResult lnv_locale_android_jni_(void *jni_env, LnvStrBuf *out_nul_separated, uint32_t *out_count)
{
    JNIEnv *env = (JNIEnv *)jni_env;
    jstring jtags = NULL;
    LnvResult r = LNV_ERR_UNSUPPORTED;
    if (out_count != NULL) *out_count = 0u;
    if (env == NULL) return LNV_ERR_INVALID_ARGUMENT;

    if (android_get_device_api_level() >= 24) {
        jclass cls = LNV_JNI_CALL_(env, FindClass, "android/os/LocaleList");
        if (cls != NULL && !LNV_JNI_CALL0_(env, ExceptionCheck)) {
            jmethodID m_def = LNV_JNI_CALL_(env, GetStaticMethodID, cls, "getDefault", "()Landroid/os/LocaleList;");
            jmethodID m_tags = LNV_JNI_CALL_(env, GetMethodID, cls, "toLanguageTags", "()Ljava/lang/String;");
            if (m_def != NULL && m_tags != NULL && !LNV_JNI_CALL0_(env, ExceptionCheck)) {
                jobject list_obj = LNV_JNI_CALL_(env, CallStaticObjectMethod, cls, m_def);
                if (list_obj != NULL && !LNV_JNI_CALL0_(env, ExceptionCheck)) {
                    jtags = (jstring)LNV_JNI_CALL_(env, CallObjectMethod, list_obj, m_tags);
                    if (LNV_JNI_CALL0_(env, ExceptionCheck)) {
                        LNV_JNI_CALL0_(env, ExceptionClear);
                        if (jtags != NULL) { LNV_JNI_CALL_(env, DeleteLocalRef, jtags); jtags = NULL; }
                    }
                    LNV_JNI_CALL_(env, DeleteLocalRef, list_obj);
                } else if (LNV_JNI_CALL0_(env, ExceptionCheck)) {
                    LNV_JNI_CALL0_(env, ExceptionClear);
                }
            } else if (LNV_JNI_CALL0_(env, ExceptionCheck)) {
                LNV_JNI_CALL0_(env, ExceptionClear);
            }
            LNV_JNI_CALL_(env, DeleteLocalRef, cls);
        } else if (LNV_JNI_CALL0_(env, ExceptionCheck)) {
            LNV_JNI_CALL0_(env, ExceptionClear);
        }
    }

    if (jtags == NULL) {
        jclass cls = LNV_JNI_CALL_(env, FindClass, "java/util/Locale");
        if (cls != NULL && !LNV_JNI_CALL0_(env, ExceptionCheck)) {
            jmethodID m_def = LNV_JNI_CALL_(env, GetStaticMethodID, cls, "getDefault", "()Ljava/util/Locale;");
            jmethodID m_tag = LNV_JNI_CALL_(env, GetMethodID, cls, "toLanguageTag", "()Ljava/lang/String;");
            if (m_def != NULL && m_tag != NULL && !LNV_JNI_CALL0_(env, ExceptionCheck)) {
                jobject loc_obj = LNV_JNI_CALL_(env, CallStaticObjectMethod, cls, m_def);
                if (loc_obj != NULL && !LNV_JNI_CALL0_(env, ExceptionCheck)) {
                    jtags = (jstring)LNV_JNI_CALL_(env, CallObjectMethod, loc_obj, m_tag);
                    if (LNV_JNI_CALL0_(env, ExceptionCheck)) {
                        LNV_JNI_CALL0_(env, ExceptionClear);
                        if (jtags != NULL) { LNV_JNI_CALL_(env, DeleteLocalRef, jtags); jtags = NULL; }
                    }
                    LNV_JNI_CALL_(env, DeleteLocalRef, loc_obj);
                } else if (LNV_JNI_CALL0_(env, ExceptionCheck)) {
                    LNV_JNI_CALL0_(env, ExceptionClear);
                }
            } else if (LNV_JNI_CALL0_(env, ExceptionCheck)) {
                LNV_JNI_CALL0_(env, ExceptionClear);
            }
            LNV_JNI_CALL_(env, DeleteLocalRef, cls);
        } else if (LNV_JNI_CALL0_(env, ExceptionCheck)) {
            LNV_JNI_CALL0_(env, ExceptionClear);
        }
    }

    if (jtags != NULL) {
        const char *utf = LNV_JNI_CALL_(env, GetStringUTFChars, jtags, NULL);
        if (utf != NULL) {
            r = lnv_locale_from_bcp47_csv_(utf, out_nul_separated, out_count, true);
            LNV_JNI_CALL_(env, ReleaseStringUTFChars, jtags, utf);
        }
        LNV_JNI_CALL_(env, DeleteLocalRef, jtags);
    }
    return r;
}
#  undef LNV_JNI_CALL_
#  undef LNV_JNI_CALL0_
#endif /* __ANDROID__ */
