/*
 * Lunivect Text - Android platform backend: AFontMatcher / ASystemFontIterator (API 29+),
 * bounded /system/etc/fonts.xml fallback (API 26-28 & fallback), and NDK libicu.so ubrk_*
 * SA-script dictionary line breaking (API 31+) per Accepted RFC-0025 §10.1 item 5.
 * Pure C17 (also compiles cleanly as C++17); no direct link against API 29+/31+ symbols.
 * SPDX-License-Identifier: MIT
 */
#if defined(__ANDROID__) || defined(LNV_TEXT_ANDROID_HELPERS_TEST)

#include "text_internal.h"

#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Portable ASCII, BCP-47, and safe-filename helpers --------------------------------------- */

static int and_ascii_icmp_(const char *a, const char *b)
{
    if (a == NULL) a = "";
    if (b == NULL) b = "";
    while (*a != '\0' && *b != '\0') {
        unsigned char ca = (unsigned char)tolower((unsigned char)*a++);
        unsigned char cb = (unsigned char)tolower((unsigned char)*b++);
        if (ca != cb) return (int)ca - (int)cb;
    }
    return (int)(unsigned char)tolower((unsigned char)*a) - (int)(unsigned char)tolower((unsigned char)*b);
}

static int and_ascii_nicmp_(const char *a, const char *b, size_t n)
{
    size_t i;
    if (a == NULL) a = "";
    if (b == NULL) b = "";
    for (i = 0u; i < n; ++i) {
        unsigned char ca = (unsigned char)tolower((unsigned char)a[i]);
        unsigned char cb = (unsigned char)tolower((unsigned char)b[i]);
        if (ca != cb) return (int)ca - (int)cb;
        if (ca == '\0') return 0;
    }
    return 0;
}

static void and_copy_str_(char *dst, size_t cap, const char *src, size_t len)
{
    size_t n;
    if (dst == NULL || cap == 0u) return;
    if (src == NULL || len == 0u) {
        dst[0] = '\0';
        return;
    }
    n = len < cap - 1u ? len : cap - 1u;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static bool and_is_xml_ws_(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static bool and_is_name_start_(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == ':';
}

static bool and_is_name_char_(char c)
{
    return and_is_name_start_(c) || (c >= '0' && c <= '9') || c == '-' || c == '.';
}

static bool and_ascii_contains_ci_(const char *hay, const char *needle)
{
    size_t nlen;
    const char *p;
    if (hay == NULL || needle == NULL || needle[0] == '\0') return false;
    nlen = strlen(needle);
    for (p = hay; *p != '\0'; ++p) {
        if (and_ascii_nicmp_(p, needle, nlen) == 0) return true;
    }
    return false;
}

bool lnv_and_fonts_is_safe_filename_(const char *name)
{
    size_t len, i;
    if (name == NULL || name[0] == '\0') return false;
    len = strlen(name);
    if (len >= LNV_AND_FONTS_FILE_MAX) return false;
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return false;
    if (and_is_xml_ws_(name[0]) || and_is_xml_ws_(name[len - 1u])) return false;

    for (i = 0u; i < len; ++i) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20u || c == 0x7Fu) return false;
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' ||
            c == '"' || c == '<' || c == '>' || c == '|') {
            return false;
        }
        if (c == '.' && i + 1u < len && name[i + 1u] == '.') return false;
    }
    return true;
}

/* ---- BCP-47 locale normalization & matching (preserves zh-Hans / zh-Hant / ja / ko) ---------- */

typedef struct AndBcp47_ {
    char lang[16];
    char script[16];
    char region[16];
    bool is_und;
} AndBcp47_;

static void and_parse_bcp47_(const char *tag, size_t len, AndBcp47_ *out)
{
    size_t pos = 0u;
    uint32_t sub_idx = 0u;
    memset(out, 0, sizeof(*out));
    if (tag == NULL || len == 0u) return;

    while (pos < len) {
        size_t s0, slen, k;
        char sub[16];
        while (pos < len && (tag[pos] == '-' || tag[pos] == '_')) pos++;
        if (pos >= len) break;
        s0 = pos;
        while (pos < len && tag[pos] != '-' && tag[pos] != '_') pos++;
        slen = pos - s0;
        if (slen == 0u) continue;
        if (slen >= sizeof(sub)) slen = sizeof(sub) - 1u;
        for (k = 0u; k < slen; ++k) {
            sub[k] = (char)tolower((unsigned char)tag[s0 + k]);
        }
        sub[slen] = '\0';

        if (sub_idx == 0u) {
            and_copy_str_(out->lang, sizeof(out->lang), sub, slen);
            out->is_und = (strcmp(sub, "und") == 0);
        } else if (slen == 1u) {
            /* BCP-47 singleton extension/private-use introducer (-u-, -t-, -x-): stop before its subtags. */
            break;
        } else if (slen == 4u && out->script[0] == '\0' &&
                   sub[0] >= 'a' && sub[0] <= 'z' && sub[1] >= 'a' && sub[1] <= 'z' &&
                   sub[2] >= 'a' && sub[2] <= 'z' && sub[3] >= 'a' && sub[3] <= 'z') {
            and_copy_str_(out->script, sizeof(out->script), sub, slen);
        } else if (((slen == 2u && sub[0] >= 'a' && sub[0] <= 'z' && sub[1] >= 'a' && sub[1] <= 'z') ||
                    (slen == 3u && sub[0] >= '0' && sub[0] <= '9' && sub[1] >= '0' && sub[1] <= '9' &&
                     sub[2] >= '0' && sub[2] <= '9')) &&
                   out->region[0] == '\0') {
            and_copy_str_(out->region, sizeof(out->region), sub, slen);
        }
        sub_idx++;
    }

    /* Infer script from standard region tags when explicit script is omitted. */
    if (out->script[0] == '\0' && strcmp(out->lang, "zh") == 0) {
        if (strcmp(out->region, "cn") == 0 || strcmp(out->region, "sg") == 0) {
            and_copy_str_(out->script, sizeof(out->script), "hans", 4u);
        } else if (strcmp(out->region, "tw") == 0 || strcmp(out->region, "hk") == 0 ||
                   strcmp(out->region, "mo") == 0) {
            and_copy_str_(out->script, sizeof(out->script), "hant", 4u);
        }
    }

    /* Canonicalize Android `und-<Script>` fallback tags to primary language + script. */
    if (out->is_und && out->script[0] != '\0') {
        static const struct {
            const char *script;
            const char *lang;
        } k_und_map[] = {
            {"jpan", "ja"}, {"kore", "ko"}, {"thai", "th"}, {"laoo", "lo"},
            {"khmr", "km"}, {"mymr", "my"}, {"arab", "ar"}, {"hebr", "he"},
            {"deva", "hi"}, {"beng", "bn"}, {"taml", "ta"}, {"telu", "te"},
            {"hans", "zh"}, {"hant", "zh"}, {"bopo", "zh"},
        };
        size_t i;
        for (i = 0u; i < sizeof(k_und_map) / sizeof(k_und_map[0]); ++i) {
            if (strcmp(out->script, k_und_map[i].script) == 0) {
                and_copy_str_(out->lang, sizeof(out->lang), k_und_map[i].lang, strlen(k_und_map[i].lang));
                if (strcmp(out->script, "bopo") == 0) {
                    and_copy_str_(out->script, sizeof(out->script), "hant", 4u);
                }
                break;
            }
        }
    }
    if (strcmp(out->lang, "zh") == 0 && strcmp(out->script, "bopo") == 0) {
        and_copy_str_(out->script, sizeof(out->script), "hant", 4u);
    }
}

static int and_score_one_lang_(const char *cand_raw, size_t cand_len, const char *want_raw, size_t want_len,
                               const AndBcp47_ *want)
{
    AndBcp47_ cand;
    size_t i;
    bool exact_raw = false;

    if (cand_len == 0u || want_len == 0u) return 0;
    if (cand_len == want_len) {
        exact_raw = true;
        for (i = 0u; i < cand_len; ++i) {
            char ca = (cand_raw[i] == '_') ? '-' : (char)tolower((unsigned char)cand_raw[i]);
            char cb = (want_raw[i] == '_') ? '-' : (char)tolower((unsigned char)want_raw[i]);
            if (ca != cb) {
                exact_raw = false;
                break;
            }
        }
        if (exact_raw) return 100;
    }

    and_parse_bcp47_(cand_raw, cand_len, &cand);
    if (cand.lang[0] == '\0' || want->lang[0] == '\0') return 0;

    /* Special emoji pseudo-tag `und-Zsye`. */
    if (strcmp(want->script, "zsye") == 0 && strcmp(cand.script, "zsye") == 0) {
        return 100;
    }
    if (strcmp(cand.script, "zsye") == 0 || strcmp(want->script, "zsye") == 0) {
        return 0;
    }

    /* Primary language must match (note und-Jpan -> ja, und-Kore -> ko, etc.). */
    if (strcmp(cand.lang, want->lang) != 0) return 0;

    /* Explicit script conflict (e.g., zh-Hans vs zh-Hant) strictly fails. */
    if (want->script[0] != '\0' && cand.script[0] != '\0' &&
        strcmp(want->script, cand.script) != 0) {
        return 0;
    }

    if (want->script[0] != '\0' && cand.script[0] != '\0') {
        if (want->region[0] != '\0' && cand.region[0] != '\0') {
            return strcmp(want->region, cand.region) == 0 ? 100 : 85;
        }
        if (want->region[0] != '\0' && cand.region[0] == '\0') {
            return 95;
        }
        return 90;
    }

    if (want->region[0] != '\0' && cand.region[0] != '\0' && strcmp(want->region, cand.region) == 0) {
        return 85;
    }
    /* One side specifies zh-Hans/zh-Hant and the other is bare `zh`: weak fallback only. */
    if (strcmp(want->lang, "zh") == 0 && (want->script[0] != '\0' || cand.script[0] != '\0')) {
        return 40;
    }
    return 80;
}

bool lnv_and_fonts_lang_matches_(const char *family_langs, const char *want_lang, int *out_score)
{
    AndBcp47_ want;
    size_t want_len;
    const char *p;
    int best = 0;

    if (out_score != NULL) *out_score = 0;
    if (family_langs == NULL || family_langs[0] == '\0' || want_lang == NULL || want_lang[0] == '\0') {
        return false;
    }

    want_len = strlen(want_lang);
    and_parse_bcp47_(want_lang, want_len, &want);

    p = family_langs;
    while (*p != '\0') {
        const char *tok;
        size_t tlen;
        int sc;
        while (*p != '\0' && (*p == ',' || and_is_xml_ws_(*p))) p++;
        if (*p == '\0') break;
        tok = p;
        while (*p != '\0' && *p != ',' && !and_is_xml_ws_(*p)) p++;
        tlen = (size_t)(p - tok);
        sc = and_score_one_lang_(tok, tlen, want_lang, want_len, &want);
        if (sc > best) best = sc;
    }

    if (out_score != NULL) *out_score = best;
    return best > 0;
}

/* ---- Bounded /system/etc/fonts.xml parser (<= 512 KiB, zero external deps) ------------------- */

static void *and_grow_array_(const LnvAllocator *alloc, void *ptr, uint32_t *cap, uint32_t need,
                             uint32_t max_cap, size_t elem_size, size_t elem_align)
{
    uint32_t new_cap;
    size_t old_bytes = 0u, new_bytes = 0u;
    void *new_ptr;

    if (need <= *cap) return ptr;
    if (need > max_cap) return NULL;
    new_cap = (*cap == 0u) ? 16u : *cap * 2u;
    if (new_cap < need || new_cap > max_cap) new_cap = need;
    if (new_cap > max_cap) return NULL;
    if (lnv_mul_overflow_size((size_t)(*cap), elem_size, &old_bytes)) return NULL;
    if (lnv_mul_overflow_size((size_t)new_cap, elem_size, &new_bytes)) return NULL;

    new_ptr = lnv_alloc(alloc, new_bytes, elem_align);
    if (new_ptr == NULL) return NULL;
    if (ptr != NULL && old_bytes > 0u) {
        memcpy(new_ptr, ptr, old_bytes);
        lnv_free(alloc, ptr, old_bytes, elem_align);
    }
    *cap = new_cap;
    return new_ptr;
}

void lnv_and_fonts_table_destroy_(LnvAndFontsTable_ *tbl)
{
    size_t bytes = 0u;
    if (tbl == NULL) return;
    if (tbl->alloc != NULL) {
        if (tbl->families != NULL && !lnv_mul_overflow_size((size_t)tbl->family_cap, sizeof(LnvAndFontFamily_), &bytes)) {
            lnv_free(tbl->alloc, tbl->families, bytes, LNV_TEXT_ALIGNOF(LnvAndFontFamily_));
        }
        if (tbl->fonts != NULL && !lnv_mul_overflow_size((size_t)tbl->font_cap, sizeof(LnvAndFontEntry_), &bytes)) {
            lnv_free(tbl->alloc, tbl->fonts, bytes, LNV_TEXT_ALIGNOF(LnvAndFontEntry_));
        }
        if (tbl->aliases != NULL && !lnv_mul_overflow_size((size_t)tbl->alias_cap, sizeof(LnvAndFontAlias_), &bytes)) {
            lnv_free(tbl->alloc, tbl->aliases, bytes, LNV_TEXT_ALIGNOF(LnvAndFontAlias_));
        }
    }
    memset(tbl, 0, sizeof(*tbl));
}

static bool and_xml_append_utf8_(char *dst, size_t cap, size_t *io_len, uint32_t cp, bool strict_cap)
{
    char enc[4];
    size_t n;
    if (cp == 0u || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) return false;
    n = lnv_utf8_encode(cp, enc);
    if (n == 0u) return false;
    if (*io_len + n >= cap) {
        return !strict_cap;
    }
    memcpy(dst + *io_len, enc, n);
    *io_len += n;
    dst[*io_len] = '\0';
    return true;
}

static bool and_xml_decode_entity_(const char *xml, size_t xml_len, size_t *io_pos, uint32_t *out_cp)
{
    size_t p = *io_pos;
    size_t end;
    size_t len;
    char ent[13];

    if (p >= xml_len || xml[p] != '&') return false;
    p++;
    end = p;
    while (end < xml_len && xml[end] != ';' && end - p < 12u) end++;
    if (end >= xml_len || xml[end] != ';') return false;
    len = end - p;
    if (len == 0u || len > 12u) return false;
    memcpy(ent, xml + p, len);
    ent[len] = '\0';

    if (len == 3u && memcmp(ent, "amp", 3u) == 0) {
        *out_cp = '&';
    } else if (len == 2u && memcmp(ent, "lt", 2u) == 0) {
        *out_cp = '<';
    } else if (len == 2u && memcmp(ent, "gt", 2u) == 0) {
        *out_cp = '>';
    } else if (len == 4u && memcmp(ent, "quot", 4u) == 0) {
        *out_cp = '"';
    } else if (len == 4u && memcmp(ent, "apos", 4u) == 0) {
        *out_cp = '\'';
    } else if (ent[0] == '#') {
        uint32_t val = 0u;
        size_t i;
        if (len >= 3u && (ent[1] == 'x' || ent[1] == 'X')) {
            for (i = 2u; i < len; ++i) {
                char c = ent[i];
                uint32_t d;
                if (c >= '0' && c <= '9') d = (uint32_t)(c - '0');
                else if (c >= 'a' && c <= 'f') d = 10u + (uint32_t)(c - 'a');
                else if (c >= 'A' && c <= 'F') d = 10u + (uint32_t)(c - 'A');
                else return false;
                if (val > (0x10FFFFu >> 4)) return false;
                val = (val << 4) | d;
            }
        } else if (len >= 2u) {
            for (i = 1u; i < len; ++i) {
                char c = ent[i];
                if (c < '0' || c > '9') return false;
                if (val > 0x10FFFFu / 10u) return false;
                val = val * 10u + (uint32_t)(c - '0');
            }
        } else {
            return false;
        }
        if (val == 0u || val > 0x10FFFFu || (val >= 0xD800u && val <= 0xDFFFu)) return false;
        *out_cp = val;
    } else {
        return false;
    }

    *io_pos = end + 1u;
    return true;
}

static bool and_parse_u32_range_(const char *s, uint32_t min_v, uint32_t max_v, uint32_t *out_v)
{
    uint32_t v = 0u;
    size_t i;
    if (s == NULL || s[0] == '\0') return false;
    for (i = 0u; s[i] != '\0'; ++i) {
        uint32_t d;
        if (s[i] < '0' || s[i] > '9') return false;
        d = (uint32_t)(s[i] - '0');
        if (v > (max_v - d) / 10u) return false;
        v = v * 10u + d;
    }
    if (v < min_v || v > max_v) return false;
    *out_v = v;
    return true;
}

static void and_trim_ascii_ws_(char *s)
{
    size_t len, start = 0u;
    if (s == NULL) return;
    len = strlen(s);
    while (start < len && and_is_xml_ws_(s[start])) start++;
    while (len > start && and_is_xml_ws_(s[len - 1u])) len--;
    if (start > 0u && len > start) {
        memmove(s, s + start, len - start);
    }
    s[len - start] = '\0';
}

typedef enum AndXmlTagKind_ {
    AND_TAG_OTHER_ = 0,
    AND_TAG_FAMILYSET_,
    AND_TAG_FAMILY_,
    AND_TAG_FONT_,
    AND_TAG_ALIAS_,
} AndXmlTagKind_;

static AndXmlTagKind_ and_classify_tag_(const char *name)
{
    if (strcmp(name, "familyset") == 0) return AND_TAG_FAMILYSET_;
    if (strcmp(name, "family") == 0) return AND_TAG_FAMILY_;
    if (strcmp(name, "font") == 0) return AND_TAG_FONT_;
    if (strcmp(name, "alias") == 0) return AND_TAG_ALIAS_;
    return AND_TAG_OTHER_;
}

LnvResult lnv_and_fonts_xml_parse_(const LnvAllocator *alloc, const char *xml, size_t xml_len,
                                   LnvAndFontsTable_ *out_tbl)
{
    enum {
        MAX_TAG_NAME = 32,
        MAX_ATTR_NAME = 64,
        MAX_ATTR_VAL = 512
    };
    char stack[LNV_AND_FONTS_MAX_DEPTH][MAX_TAG_NAME];
    uint32_t depth = 0u;
    bool seen_root = false;
    bool closed_root = false;
    bool in_family = false;
    uint32_t family_depth = 0u;
    uint32_t cur_family_idx = 0u;
    bool in_font = false;
    uint32_t font_depth = 0u;
    LnvAndFontEntry_ cur_font;
    char font_text[LNV_AND_FONTS_FILE_MAX + 64u];
    size_t font_text_len = 0u;
    size_t pos = 0u;

    if (out_tbl == NULL) return LNV_ERR_INVALID_ARGUMENT;
    memset(out_tbl, 0, sizeof(*out_tbl));
    if (alloc == NULL) return LNV_ERR_INVALID_ARGUMENT;
    out_tbl->alloc = alloc;

    if (xml == NULL || xml_len == 0u || xml_len > LNV_AND_FONTS_XML_MAX_BYTES) {
        return LNV_ERR_INVALID_DATA;
    }
    if (memchr(xml, '\0', xml_len) != NULL) {
        return LNV_ERR_INVALID_DATA;
    }

    /* Skip optional UTF-8 BOM. */
    if (xml_len >= 3u && (unsigned char)xml[0] == 0xEFu &&
        (unsigned char)xml[1] == 0xBBu && (unsigned char)xml[2] == 0xBFu) {
        pos = 3u;
    }

    memset(&cur_font, 0, sizeof(cur_font));
    font_text[0] = '\0';

    while (pos < xml_len) {
        if (xml[pos] != '<') {
            if (in_font && depth == font_depth) {
                if (xml[pos] == '&') {
                    uint32_t cp = 0u;
                    if (!and_xml_decode_entity_(xml, xml_len, &pos, &cp) ||
                        !and_xml_append_utf8_(font_text, sizeof(font_text), &font_text_len, cp, true)) {
                        goto fail;
                    }
                } else {
                    unsigned char ch = (unsigned char)xml[pos++];
                    if (ch < 0x20u && !and_is_xml_ws_((char)ch)) goto fail;
                    if (font_text_len + 1u >= sizeof(font_text)) goto fail;
                    font_text[font_text_len++] = (char)ch;
                    font_text[font_text_len] = '\0';
                }
            } else {
                if (!and_is_xml_ws_(xml[pos]) && !seen_root) goto fail;
                if (!and_is_xml_ws_(xml[pos]) && closed_root) goto fail;
                if (xml[pos] == '&') {
                    uint32_t cp = 0u;
                    if (!and_xml_decode_entity_(xml, xml_len, &pos, &cp)) goto fail;
                } else {
                    pos++;
                }
            }
            continue;
        }

        /* Comment <!-- ... --> */
        if (pos + 4u <= xml_len && memcmp(xml + pos, "<!--", 4u) == 0) {
            size_t cend = pos + 4u;
            bool found = false;
            while (cend + 3u <= xml_len) {
                if (memcmp(xml + cend, "-->", 3u) == 0) {
                    pos = cend + 3u;
                    found = true;
                    break;
                }
                cend++;
            }
            if (!found) goto fail;
            continue;
        }

        /* XML declaration / processing instruction <? ... ?> */
        if (pos + 2u <= xml_len && xml[pos + 1u] == '?') {
            size_t pend = pos + 2u;
            bool found = false;
            while (pend + 2u <= xml_len) {
                if (xml[pend] == '?' && xml[pend + 1u] == '>') {
                    pos = pend + 2u;
                    found = true;
                    break;
                }
                pend++;
            }
            if (!found) goto fail;
            continue;
        }

        /* Reject DOCTYPE / CDATA / unexpected markup declarations. */
        if (pos + 2u <= xml_len && xml[pos + 1u] == '!') {
            goto fail;
        }

        /* Closing tag </name> */
        if (pos + 2u <= xml_len && xml[pos + 1u] == '/') {
            char close_name[MAX_TAG_NAME];
            size_t nlen = 0u;
            pos += 2u;
            if (pos >= xml_len || !and_is_name_start_(xml[pos])) goto fail;
            while (pos < xml_len && and_is_name_char_(xml[pos])) {
                if (nlen + 1u >= sizeof(close_name)) goto fail;
                close_name[nlen++] = xml[pos++];
            }
            close_name[nlen] = '\0';
            while (pos < xml_len && and_is_xml_ws_(xml[pos])) pos++;
            if (pos >= xml_len || xml[pos] != '>') goto fail;
            pos++;

            if (depth == 0u || strcmp(stack[depth - 1u], close_name) != 0) goto fail;

            if (in_font && depth == font_depth) {
                and_trim_ascii_ws_(font_text);
                if (!lnv_and_fonts_is_safe_filename_(font_text)) goto fail;
                and_copy_str_(cur_font.filename, sizeof(cur_font.filename), font_text, strlen(font_text));
                {
                    LnvAndFontEntry_ *na = (LnvAndFontEntry_ *)and_grow_array_(
                        alloc, out_tbl->fonts, &out_tbl->font_cap, out_tbl->font_count + 1u,
                        LNV_AND_FONTS_MAX_FONTS, sizeof(LnvAndFontEntry_), LNV_TEXT_ALIGNOF(LnvAndFontEntry_));
                    if (na == NULL) goto fail;
                    out_tbl->fonts = na;
                }
                out_tbl->fonts[out_tbl->font_count++] = cur_font;
                out_tbl->families[cur_family_idx].font_count++;
                in_font = false;
                font_depth = 0u;
                font_text_len = 0u;
                font_text[0] = '\0';
            } else if (in_family && depth == family_depth) {
                in_family = false;
                family_depth = 0u;
            } else if (depth == 1u && strcmp(close_name, "familyset") == 0) {
                closed_root = true;
            }
            depth--;
            continue;
        }

        /* Opening or self-closing tag <name attr="val" ... [/)> */
        {
            char tag_name[MAX_TAG_NAME];
            size_t nlen = 0u;
            bool self_close = false;
            AndXmlTagKind_ kind;
            char attr_name_buf[LNV_AND_FONTS_NAME_MAX];
            char attr_lang_buf[LNV_AND_FONTS_LANG_MAX];
            char attr_to_buf[LNV_AND_FONTS_NAME_MAX];
            char attr_fb_buf[LNV_AND_FONTS_NAME_MAX];
            char attr_style_buf[32];
            char attr_weight_buf[16];
            char attr_index_buf[16];
            bool has_name = false, has_to = false, has_weight = false, has_index = false, has_style = false;
            bool has_lang = false, has_fb = false;

            pos++; /* skip '<' */
            if (pos >= xml_len || !and_is_name_start_(xml[pos])) goto fail;
            while (pos < xml_len && and_is_name_char_(xml[pos])) {
                if (nlen + 1u >= sizeof(tag_name)) goto fail;
                tag_name[nlen++] = xml[pos++];
            }
            tag_name[nlen] = '\0';
            kind = and_classify_tag_(tag_name);

            if (closed_root) goto fail;
            if (!seen_root) {
                if (kind != AND_TAG_FAMILYSET_) goto fail;
                seen_root = true;
            } else if (depth == 0u) {
                goto fail;
            }

            attr_name_buf[0] = '\0';
            attr_lang_buf[0] = '\0';
            attr_to_buf[0] = '\0';
            attr_fb_buf[0] = '\0';
            attr_style_buf[0] = '\0';
            attr_weight_buf[0] = '\0';
            attr_index_buf[0] = '\0';

            for (;;) {
                char aname[MAX_ATTR_NAME];
                char aval[MAX_ATTR_VAL];
                size_t anlen = 0u, avlen = 0u;
                char quote;
                bool saw_ws = false;

                while (pos < xml_len && and_is_xml_ws_(xml[pos])) {
                    saw_ws = true;
                    pos++;
                }
                if (pos >= xml_len) goto fail;
                if (xml[pos] == '>') {
                    pos++;
                    break;
                }
                if (xml[pos] == '/') {
                    if (pos + 1u >= xml_len || xml[pos + 1u] != '>') goto fail;
                    self_close = true;
                    pos += 2u;
                    break;
                }
                if (!saw_ws || !and_is_name_start_(xml[pos])) goto fail;
                while (pos < xml_len && and_is_name_char_(xml[pos])) {
                    if (anlen + 1u >= sizeof(aname)) goto fail;
                    aname[anlen++] = xml[pos++];
                }
                aname[anlen] = '\0';
                while (pos < xml_len && and_is_xml_ws_(xml[pos])) pos++;
                if (pos >= xml_len || xml[pos] != '=') goto fail;
                pos++;
                while (pos < xml_len && and_is_xml_ws_(xml[pos])) pos++;
                if (pos >= xml_len || (xml[pos] != '"' && xml[pos] != '\'')) goto fail;
                quote = xml[pos++];

                while (pos < xml_len && xml[pos] != quote) {
                    if (xml[pos] == '<') goto fail;
                    if (xml[pos] == '&') {
                        uint32_t cp = 0u;
                        if (!and_xml_decode_entity_(xml, xml_len, &pos, &cp) ||
                            !and_xml_append_utf8_(aval, sizeof(aval), &avlen, cp, false)) {
                            goto fail;
                        }
                    } else {
                        unsigned char ch = (unsigned char)xml[pos++];
                        if (ch < 0x20u && !and_is_xml_ws_((char)ch)) goto fail;
                        if (avlen + 1u < sizeof(aval)) {
                            aval[avlen++] = (char)ch;
                            aval[avlen] = '\0';
                        }
                    }
                }
                if (pos >= xml_len || xml[pos] != quote) goto fail;
                aval[avlen] = '\0';
                pos++;

                if (strcmp(aname, "name") == 0) {
                    and_copy_str_(attr_name_buf, sizeof(attr_name_buf), aval, avlen);
                    has_name = true;
                } else if (strcmp(aname, "lang") == 0) {
                    and_copy_str_(attr_lang_buf, sizeof(attr_lang_buf), aval, avlen);
                    has_lang = true;
                } else if (strcmp(aname, "to") == 0) {
                    and_copy_str_(attr_to_buf, sizeof(attr_to_buf), aval, avlen);
                    has_to = true;
                } else if (strcmp(aname, "fallbackFor") == 0) {
                    and_copy_str_(attr_fb_buf, sizeof(attr_fb_buf), aval, avlen);
                    has_fb = true;
                } else if (strcmp(aname, "style") == 0) {
                    and_copy_str_(attr_style_buf, sizeof(attr_style_buf), aval, avlen);
                    has_style = true;
                } else if (strcmp(aname, "weight") == 0) {
                    and_copy_str_(attr_weight_buf, sizeof(attr_weight_buf), aval, avlen);
                    has_weight = true;
                } else if (strcmp(aname, "index") == 0) {
                    and_copy_str_(attr_index_buf, sizeof(attr_index_buf), aval, avlen);
                    has_index = true;
                }
            }

            if (kind == AND_TAG_ALIAS_) {
                uint32_t w = 0u;
                LnvAndFontAlias_ al;
                if (depth != 1u || !has_name || attr_name_buf[0] == '\0' || !has_to || attr_to_buf[0] == '\0') {
                    goto fail;
                }
                if (has_weight && !and_parse_u32_range_(attr_weight_buf, 1u, 1000u, &w)) {
                    goto fail;
                }
                memset(&al, 0, sizeof(al));
                and_copy_str_(al.name, sizeof(al.name), attr_name_buf, strlen(attr_name_buf));
                and_copy_str_(al.to, sizeof(al.to), attr_to_buf, strlen(attr_to_buf));
                al.weight = (uint16_t)w;
                {
                    LnvAndFontAlias_ *na = (LnvAndFontAlias_ *)and_grow_array_(
                        alloc, out_tbl->aliases, &out_tbl->alias_cap, out_tbl->alias_count + 1u,
                        LNV_AND_FONTS_MAX_ALIASES, sizeof(LnvAndFontAlias_), LNV_TEXT_ALIGNOF(LnvAndFontAlias_));
                    if (na == NULL) goto fail;
                    out_tbl->aliases = na;
                }
                out_tbl->aliases[out_tbl->alias_count++] = al;
            } else if (kind == AND_TAG_FAMILY_) {
                LnvAndFontFamily_ fam;
                if (depth != 1u || in_family) goto fail;
                if (!self_close) {
                    memset(&fam, 0, sizeof(fam));
                    if (has_name) {
                        and_copy_str_(fam.name, sizeof(fam.name), attr_name_buf, strlen(attr_name_buf));
                    }
                    if (has_lang) {
                        and_copy_str_(fam.lang, sizeof(fam.lang), attr_lang_buf, strlen(attr_lang_buf));
                        if (and_ascii_contains_ci_(fam.lang, "zsye")) {
                            fam.is_emoji = true;
                        }
                    }
                    fam.is_fallback = (fam.name[0] == '\0');
                    fam.first_font = out_tbl->font_count;
                    fam.font_count = 0u;
                    {
                        LnvAndFontFamily_ *na = (LnvAndFontFamily_ *)and_grow_array_(
                            alloc, out_tbl->families, &out_tbl->family_cap, out_tbl->family_count + 1u,
                            LNV_AND_FONTS_MAX_FAMILIES, sizeof(LnvAndFontFamily_),
                            LNV_TEXT_ALIGNOF(LnvAndFontFamily_));
                        if (na == NULL) goto fail;
                        out_tbl->families = na;
                    }
                    cur_family_idx = out_tbl->family_count++;
                    out_tbl->families[cur_family_idx] = fam;
                    in_family = true;
                    family_depth = depth + 1u;
                }
            } else if (kind == AND_TAG_FONT_) {
                uint32_t w = 400u, idx = 0u;
                bool is_ital = false;
                if (!in_family || in_font || self_close) goto fail;
                if (has_weight && !and_parse_u32_range_(attr_weight_buf, 1u, 1000u, &w)) goto fail;
                if (has_index && !and_parse_u32_range_(attr_index_buf, 0u, 65535u, &idx)) goto fail;
                if (has_style) {
                    if (strcmp(attr_style_buf, "normal") == 0) {
                        is_ital = false;
                    } else if (strcmp(attr_style_buf, "italic") == 0 || strcmp(attr_style_buf, "oblique") == 0) {
                        is_ital = true;
                    } else {
                        goto fail;
                    }
                }
                memset(&cur_font, 0, sizeof(cur_font));
                cur_font.weight = (uint16_t)w;
                cur_font.face_index = (uint16_t)idx;
                cur_font.italic = is_ital;
                if (has_fb && attr_fb_buf[0] != '\0') {
                    and_copy_str_(cur_font.fallback_for, sizeof(cur_font.fallback_for),
                                  attr_fb_buf, strlen(attr_fb_buf));
                    cur_font.has_fallback_for = true;
                }
                font_text_len = 0u;
                font_text[0] = '\0';
                in_font = true;
                font_depth = depth + 1u;
            }

            if (!self_close) {
                if (depth >= LNV_AND_FONTS_MAX_DEPTH) goto fail;
                and_copy_str_(stack[depth], sizeof(stack[depth]), tag_name, nlen);
                depth++;
            } else if (depth == 0u && kind == AND_TAG_FAMILYSET_) {
                closed_root = true;
            }
        }
    }

    if (!seen_root || !closed_root || depth != 0u || in_family || in_font) {
        goto fail;
    }
    return LNV_OK;

fail:
    lnv_and_fonts_table_destroy_(out_tbl);
    return LNV_ERR_INVALID_DATA;
}

/* ---- fonts.xml family, alias, weight/style, and fallback matching ---------------------------- */

static uint32_t and_weight_dist_(uint16_t want, uint16_t have)
{
    if (want == have) return 0u;
    if (want >= 400u && want <= 500u) {
        if (have >= want && have <= 500u) return (uint32_t)(have - want);
        if (have < want) return 200u + (uint32_t)(want - have);
        return 1000u + (uint32_t)(have - want);
    }
    if (want < 400u) {
        if (have < want) return (uint32_t)(want - have);
        return 1000u + (uint32_t)(have - want);
    }
    if (have > want) return (uint32_t)(have - want);
    return 1000u + (uint32_t)(want - have);
}

static bool and_font_better_(const LnvAndFontEntry_ *cand, const LnvAndFontEntry_ *best,
                             uint16_t want_weight, bool want_italic)
{
    uint32_t ci, bi, cw, bw;
    if (best == NULL) return true;
    ci = (cand->italic == want_italic) ? 0u : 2u;
    bi = (best->italic == want_italic) ? 0u : 2u;
    if (ci != bi) return ci < bi;
    cw = and_weight_dist_(want_weight, cand->weight);
    bw = and_weight_dist_(want_weight, best->weight);
    return cw < bw;
}

/* Normalize a font family name or filename stem (lowercase ASCII alphanumerics only). */
static void and_norm_stem_(const char *in, bool stop_at_sep, char *out, size_t cap)
{
    size_t i = 0u, o = 0u;
    if (out == NULL || cap == 0u) return;
    out[0] = '\0';
    if (in == NULL) return;
    while (in[i] != '\0' && o + 1u < cap) {
        unsigned char c = (unsigned char)in[i++];
        if (stop_at_sep && (c == '-' || c == '_' || c == '.')) break;
        if (isalnum(c)) {
            out[o++] = (char)tolower(c);
        }
    }
    out[o] = '\0';
}

static void and_resolve_alias_(const LnvAndFontsTable_ *tbl, const char *family, uint16_t *io_weight,
                               char *out_name, size_t out_cap)
{
    uint32_t hops;
    const char *cur = family;
    if (and_ascii_icmp_(cur, "system-ui") == 0) {
        cur = "sans-serif";
    }
    and_copy_str_(out_name, out_cap, cur, strlen(cur));

    for (hops = 0u; hops < 8u; ++hops) {
        uint32_t i;
        bool found = false;
        for (i = 0u; i < tbl->alias_count; ++i) {
            if (and_ascii_icmp_(tbl->aliases[i].name, out_name) == 0) {
                if (tbl->aliases[i].weight != 0u && (*io_weight == 0u || *io_weight == 400u)) {
                    *io_weight = tbl->aliases[i].weight;
                }
                and_copy_str_(out_name, out_cap, tbl->aliases[i].to, strlen(tbl->aliases[i].to));
                found = true;
                break;
            }
        }
        if (!found) break;
    }
}

static const LnvAndFontEntry_ *and_best_in_family_(const LnvAndFontsTable_ *tbl, const LnvAndFontFamily_ *fam,
                                                   uint16_t want_weight, bool want_italic)
{
    const LnvAndFontEntry_ *best = NULL;
    uint32_t i;
    for (i = 0u; i < fam->font_count; ++i) {
        const LnvAndFontEntry_ *e = &tbl->fonts[fam->first_font + i];
        if (and_font_better_(e, best, want_weight, want_italic)) {
            best = e;
        }
    }
    return best;
}

const LnvAndFontEntry_ *lnv_and_fonts_table_match_family_(const LnvAndFontsTable_ *tbl, const char *family,
                                                          uint16_t weight, LnvFontStyle style, const char *lang,
                                                          char *out_family, size_t family_cap)
{
    char resolved[LNV_AND_FONTS_NAME_MAX];
    char want_stem[LNV_AND_FONTS_NAME_MAX];
    uint16_t want_w = weight == 0u ? 400u : weight;
    bool want_ital = (style == LNV_FONT_STYLE_ITALIC || style == LNV_FONT_STYLE_OBLIQUE);
    uint32_t i;
    const LnvAndFontFamily_ *best_fam = NULL;
    int best_lang_score = -1;

    if (out_family != NULL && family_cap > 0u) out_family[0] = '\0';
    if (tbl == NULL || family == NULL || family[0] == '\0') return NULL;

    if (and_ascii_icmp_(family, "emoji") == 0) {
        for (i = 0u; i < tbl->family_count; ++i) {
            const LnvAndFontFamily_ *fam = &tbl->families[i];
            if (fam->font_count == 0u) continue;
            if (fam->is_emoji || and_ascii_contains_ci_(tbl->fonts[fam->first_font].filename, "ColorEmoji")) {
                if (out_family != NULL && family_cap > 0u) {
                    and_copy_str_(out_family, family_cap, "Noto Color Emoji", 16u);
                }
                return and_best_in_family_(tbl, fam, 400u, false);
            }
        }
        return NULL;
    }

    and_resolve_alias_(tbl, family, &want_w, resolved, sizeof(resolved));

    /* 1. Exact named <family name="..."> match (prefer language match, else default un-tagged). */
    for (i = 0u; i < tbl->family_count; ++i) {
        const LnvAndFontFamily_ *fam = &tbl->families[i];
        int lsc = 0;
        if (fam->is_fallback || fam->font_count == 0u) continue;
        if (and_ascii_icmp_(fam->name, resolved) != 0) continue;
        if (fam->lang[0] != '\0' && lang != NULL && lang[0] != '\0') {
            (void)lnv_and_fonts_lang_matches_(fam->lang, lang, &lsc);
        } else if (fam->lang[0] == '\0') {
            lsc = 10;
        }
        if (lsc > best_lang_score) {
            best_lang_score = lsc;
            best_fam = fam;
        }
    }
    if (best_fam != NULL) {
        if (out_family != NULL && family_cap > 0u) {
            and_copy_str_(out_family, family_cap, best_fam->name, strlen(best_fam->name));
        }
        return and_best_in_family_(tbl, best_fam, want_w, want_ital);
    }

    /* 2. Filename-stem match (e.g., "Roboto" -> Roboto-Regular.ttf, "Noto Sans" -> NotoSans-Regular.ttf). */
    and_norm_stem_(resolved, false, want_stem, sizeof(want_stem));
    if (want_stem[0] != '\0') {
        const LnvAndFontEntry_ *best_entry = NULL;
        for (i = 0u; i < tbl->font_count; ++i) {
            char fstem[LNV_AND_FONTS_NAME_MAX];
            const LnvAndFontEntry_ *e = &tbl->fonts[i];
            and_norm_stem_(e->filename, true, fstem, sizeof(fstem));
            if (fstem[0] != '\0' && strcmp(fstem, want_stem) == 0) {
                if (and_font_better_(e, best_entry, want_w, want_ital)) {
                    best_entry = e;
                }
            }
        }
        if (best_entry != NULL) {
            if (out_family != NULL && family_cap > 0u) {
                and_copy_str_(out_family, family_cap, resolved, strlen(resolved));
            }
            return best_entry;
        }
    }
    return NULL;
}

/* "NotoSansCJK-Regular.ttc" as "Noto Sans CJK": without the spaces it is what and_norm_stem_ makes of both. */
static void and_name_of_file_(const char *filename, char *out, size_t cap)
{
    size_t i, o = 0u;
    for (i = 0u; filename[i] != '\0'; ++i) {
        unsigned char c = (unsigned char)filename[i];
        if (c == '-' || c == '_' || c == '.') break;
        if (i > 0u && isupper(c) &&
            (!isupper((unsigned char)filename[i - 1u]) || islower((unsigned char)filename[i + 1u])) && o + 1u < cap) {
            out[o++] = ' ';
        }
        if (o + 1u >= cap) break;
        out[o++] = (char)c;
    }
    out[o] = '\0';
}

/* The families that have a name, and those that are only found by the names of their files. */
LnvResult lnv_and_fonts_table_list_families_(const LnvAndFontsTable_ *tbl, LnvFontFamilyList *list)
{
    uint32_t i, k;
    for (i = 0u; i < tbl->family_count; ++i) {
        const LnvAndFontFamily_ *fam = &tbl->families[i];
        LnvResult r = LNV_OK;
        if (!fam->is_fallback && fam->name[0] != '\0') {
            if (fam->font_count > 0u) r = lnv_text_family_list_add_(list, fam->name, NULL, 0u);
        } else {
            for (k = 0u; r == LNV_OK && k < fam->font_count; ++k) {
                char name[LNV_TEXT_FAMILY_NAME_CAP];
                and_name_of_file_(tbl->fonts[fam->first_font + k].filename, name, sizeof(name));
                r = lnv_text_family_list_add_(list, name, NULL, 0u);
            }
        }
        if (r != LNV_OK) return r;
    }
    return LNV_OK;
}

typedef struct AndFbCandidate_ {
    const LnvAndFontEntry_ *entry;
    int score;
    uint32_t order;
} AndFbCandidate_;

static int and_cmp_fb_cand_(const void *a, const void *b)
{
    const AndFbCandidate_ *ca = (const AndFbCandidate_ *)a;
    const AndFbCandidate_ *cb = (const AndFbCandidate_ *)b;
    if (ca->score != cb->score) return (cb->score > ca->score) ? 1 : -1;
    if (ca->order != cb->order) return (ca->order < cb->order) ? -1 : 1;
    return 0;
}

size_t lnv_and_fonts_table_collect_fallbacks_(const LnvAndFontsTable_ *tbl, uint16_t weight, LnvFontStyle style,
                                              const char *lang, const char *base_family, bool skip_emoji,
                                              const LnvAndFontEntry_ **out_entries, size_t max_entries)
{
    AndFbCandidate_ cands[LNV_AND_FONTS_MAX_FAMILIES];
    size_t count = 0u, out_n = 0u;
    uint16_t want_w = weight == 0u ? 400u : weight;
    bool want_ital = (style == LNV_FONT_STYLE_ITALIC || style == LNV_FONT_STYLE_OBLIQUE);
    uint32_t i;

    if (tbl == NULL || out_entries == NULL || max_entries == 0u) return 0u;

    for (i = 0u; i < tbl->family_count && count < LNV_AND_FONTS_MAX_FAMILIES; ++i) {
        const LnvAndFontFamily_ *fam = &tbl->families[i];
        const LnvAndFontEntry_ *best = NULL;
        int score = 0;
        uint32_t j;

        if (fam->font_count == 0u) continue;
        if (skip_emoji && fam->is_emoji) continue;
        if (fam->is_fallback) {
            score += 50;
        }
        if (fam->lang[0] != '\0' && lang != NULL && lang[0] != '\0') {
            int lsc = 0;
            if (lnv_and_fonts_lang_matches_(fam->lang, lang, &lsc)) {
                score += lsc * 10;
            }
        }
        if (base_family != NULL && base_family[0] != '\0') {
            for (j = 0u; j < fam->font_count; ++j) {
                const LnvAndFontEntry_ *e = &tbl->fonts[fam->first_font + j];
                if (e->has_fallback_for && and_ascii_icmp_(e->fallback_for, base_family) == 0) {
                    if (and_font_better_(e, best, want_w, want_ital)) {
                        best = e;
                    }
                }
            }
            if (best != NULL) {
                score += 200;
            }
        }
        if (best == NULL) {
            best = and_best_in_family_(tbl, fam, want_w, want_ital);
        }
        if (best == NULL) continue;
        if (skip_emoji && and_ascii_contains_ci_(best->filename, "ColorEmoji")) continue;
        if (!fam->is_emoji) score += 10;

        cands[count].entry = best;
        cands[count].score = score;
        cands[count].order = i;
        count++;
    }

    if (count > 1u) {
        qsort(cands, count, sizeof(cands[0]), and_cmp_fb_cand_);
    }
    while (out_n < count && out_n < max_entries) {
        out_entries[out_n] = cands[out_n].entry;
        out_n++;
    }
    return out_n;
}

/* ---- Pure-C UTF-32 -> UTF-16 + offset map for AFontMatcher & libicu.so ubrk_* ---------------- */

bool lnv_and_utf32_to_utf16_map_(const uint32_t *codepoints, uint32_t cp_count, bool prefer_monochrome,
                                 uint16_t *out_u16, size_t u16_cap, uint32_t *out_u16_to_cp,
                                 size_t *out_u16_len)
{
    uint32_t i;
    size_t pos = 0u;

    if (out_u16_len != NULL) *out_u16_len = 0u;
    if (cp_count == 0u) return true;
    if (codepoints == NULL || out_u16 == NULL || u16_cap == 0u) return false;

    for (i = 0u; i < cp_count; ++i) {
        uint32_t cp = codepoints[i];
        if (prefer_monochrome && cp == 0xFE0Fu) {
            continue;
        }
        if (cp <= 0xFFFFu) {
            if (cp >= 0xD800u && cp <= 0xDFFFu) cp = 0xFFFDu;
            if (pos >= u16_cap) return false;
            out_u16[pos] = (uint16_t)cp;
            if (out_u16_to_cp != NULL) out_u16_to_cp[pos] = i;
            pos++;
        } else if (cp <= 0x10FFFFu) {
            uint32_t u = cp - 0x10000u;
            if (pos + 2u > u16_cap) return false;
            out_u16[pos] = (uint16_t)(0xD800u + (u >> 10));
            out_u16[pos + 1u] = (uint16_t)(0xDC00u + (u & 0x3FFu));
            if (out_u16_to_cp != NULL) {
                out_u16_to_cp[pos] = i;
                out_u16_to_cp[pos + 1u] = i;
            }
            pos += 2u;
        } else {
            if (pos >= u16_cap) return false;
            out_u16[pos] = 0xFFFDu;
            if (out_u16_to_cp != NULL) out_u16_to_cp[pos] = i;
            pos++;
        }
    }

    if (out_u16_len != NULL) *out_u16_len = pos;
    return true;
}

void lnv_and_icu_boundary_to_cp_(const uint32_t *u16_to_cp, size_t u16_len, int32_t boundary_u16,
                                 uint32_t cp_count, uint8_t *out_breaks)
{
    uint32_t cp_idx;
    if (u16_to_cp == NULL || out_breaks == NULL || u16_len == 0u || cp_count == 0u) return;
    if (boundary_u16 <= 0 || (size_t)boundary_u16 > u16_len) return;
    /* Ignore any boundary landing strictly between a high and low surrogate pair. */
    if ((size_t)boundary_u16 < u16_len &&
        u16_to_cp[(size_t)(boundary_u16 - 1)] == u16_to_cp[(size_t)boundary_u16]) {
        return;
    }
    cp_idx = u16_to_cp[(size_t)(boundary_u16 - 1)];
    if (cp_idx < cp_count) {
        out_breaks[cp_idx] = 1u;
    }
}

/* ---- Android runtime backend (dlopen libandroid.so / libicu.so + fonts.xml fallback) --------- */
#if defined(__ANDROID__)

#include <android/api-level.h>
#include <dlfcn.h>
#include <sys/system_properties.h>

/* ABI-stable declarations matching NDK r30 <android/font_matcher.h>, <android/system_fonts.h>,
 * and <unicode/ubrk.h> so API 26 builds never hit -Wunguarded-availability or link-time refs. */
struct AndAFont_;
struct AndAFontMatcher_;
struct AndASystemFontIterator_;
struct AndUBreakIterator_;

enum {
    AND_AFAMILY_VARIANT_DEFAULT_ = 0u,
    AND_UBRK_LINE_ = 2,
    AND_UBRK_DONE_ = -1
};

typedef struct AndAFont_ *(*AndIterNextFn_)(struct AndASystemFontIterator_ *);
typedef struct AndASystemFontIterator_ *(*AndIterOpenFn_)(void);
typedef void (*AndIterCloseFn_)(struct AndASystemFontIterator_ *);

typedef const char *(*AndFontGetPathFn_)(const struct AndAFont_ *);
typedef uint16_t (*AndFontGetWeightFn_)(const struct AndAFont_ *);
typedef bool (*AndFontIsItalicFn_)(const struct AndAFont_ *);
typedef const char *(*AndFontGetLocaleFn_)(const struct AndAFont_ *);
typedef size_t (*AndFontGetIndexFn_)(const struct AndAFont_ *);
typedef void (*AndFontCloseFn_)(struct AndAFont_ *);

typedef struct AndAFontMatcher_ *(*AndMatcherCreateFn_)(void);
typedef void (*AndMatcherDestroyFn_)(struct AndAFontMatcher_ *);
typedef void (*AndMatcherSetStyleFn_)(struct AndAFontMatcher_ *, uint16_t, bool);
typedef void (*AndMatcherSetLocalesFn_)(struct AndAFontMatcher_ *, const char *);
typedef void (*AndMatcherSetVariantFn_)(struct AndAFontMatcher_ *, uint32_t);
typedef struct AndAFont_ *(*AndMatcherMatchFn_)(const struct AndAFontMatcher_ *, const char *,
                                                 const uint16_t *, uint32_t, uint32_t *);

typedef struct AndUBreakIterator_ *(*AndUbrkOpenFn_)(int, const char *, const uint16_t *, int32_t, int32_t *);
typedef void (*AndUbrkSetTextFn_)(struct AndUBreakIterator_ *, const uint16_t *, int32_t, int32_t *);
typedef int32_t (*AndUbrkNextFn_)(struct AndUBreakIterator_ *);
typedef void (*AndUbrkCloseFn_)(struct AndUBreakIterator_ *);

struct LnvTextPlat_ {
    const LnvAllocator *alloc;
    LnvMutex lock;
    LnvTextCachedFile_ *files;
    uint32_t file_count;
    uint32_t file_cap;

    LnvAndFontsTable_ fonts_tbl;
    bool has_fonts_tbl;

    void *libandroid_h;
    bool has_font_iter;
    bool has_font_matcher;
    AndIterOpenFn_ p_iter_open;
    AndIterNextFn_ p_iter_next;
    AndIterCloseFn_ p_iter_close;
    AndFontGetPathFn_ p_font_path;
    AndFontGetWeightFn_ p_font_weight;
    AndFontIsItalicFn_ p_font_italic;
    AndFontGetLocaleFn_ p_font_locale;
    AndFontGetIndexFn_ p_font_index;
    AndFontCloseFn_ p_font_close;
    AndMatcherCreateFn_ p_matcher_create;
    AndMatcherDestroyFn_ p_matcher_destroy;
    AndMatcherSetStyleFn_ p_matcher_set_style;
    AndMatcherSetLocalesFn_ p_matcher_set_locales;
    AndMatcherSetVariantFn_ p_matcher_set_variant;
    AndMatcherMatchFn_ p_matcher_match;
    struct AndAFontMatcher_ *matcher; /* guarded by plat->lock */

    void *libicu_h;
    bool has_icu_ubrk;
    AndUbrkOpenFn_ p_ubrk_open;
    AndUbrkSetTextFn_ p_ubrk_set_text;
    AndUbrkNextFn_ p_ubrk_next;
    AndUbrkCloseFn_ p_ubrk_close;
};

static bool and_dlsym_load_(void *handle, const char *sym_name, void *out_fn_ptr, size_t fn_size)
{
    void *sym = dlsym(handle, sym_name);
    if (sym == NULL) return false;
    memcpy(out_fn_ptr, &sym, fn_size);
    return true;
}

static bool and_is_generic_family_(const char *family)
{
    return and_ascii_icmp_(family, "system-ui") == 0 ||
           and_ascii_icmp_(family, "sans-serif") == 0 ||
           and_ascii_icmp_(family, "serif") == 0 ||
           and_ascii_icmp_(family, "monospace") == 0;
}

static const char *and_map_generic_family_(const char *family)
{
    if (family == NULL || family[0] == '\0' || and_ascii_icmp_(family, "system-ui") == 0) {
        return "sans-serif";
    }
    if (and_ascii_icmp_(family, "serif") == 0) return "serif";
    if (and_ascii_icmp_(family, "monospace") == 0) return "monospace";
    return "sans-serif";
}

static void and_normalize_locale_arg_(const char *lang, char *out, size_t cap)
{
    size_t i = 0u;
    if (out == NULL || cap == 0u) return;
    out[0] = '\0';
    if (lang == NULL || lang[0] == '\0') return;
    while (lang[i] != '\0' && i + 1u < cap) {
        out[i] = (lang[i] == '_') ? '-' : lang[i];
        i++;
    }
    out[i] = '\0';
}

static bool and_join_sys_font_path_(const char *filename, char *out, size_t cap)
{
    static const char k_prefix[] = "/system/fonts/";
    size_t plen = sizeof(k_prefix) - 1u;
    size_t flen;
    if (!lnv_and_fonts_is_safe_filename_(filename)) return false;
    flen = strlen(filename);
    if (plen + flen + 1u > cap) return false;
    memcpy(out, k_prefix, plen);
    memcpy(out + plen, filename, flen + 1u);
    return true;
}

static void and_extract_basename_(const char *path, char *out, size_t cap)
{
    const char *slash;
    if (out == NULL || cap == 0u) return;
    out[0] = '\0';
    if (path == NULL) return;
    slash = strrchr(path, '/');
    if (slash != NULL) path = slash + 1;
    and_copy_str_(out, cap, path, strlen(path));
}

static void and_extract_family_name_(LnvTextBlob_ *blob, uint32_t face_index, char *out_family, size_t family_cap)
{
    hb_face_t *hf;
    hb_blob_t *b_name;
    unsigned int len = 0u;
    const uint8_t *tbl;
    if (out_family == NULL || family_cap < 2u || blob == NULL || blob->hb_blob == NULL) return;
    hf = hb_face_create(blob->hb_blob, face_index);
    if (hf == NULL) return;
    b_name = hb_face_reference_table(hf, HB_TAG('n', 'a', 'm', 'e'));
    tbl = (const uint8_t *)hb_blob_get_data(b_name, &len);
    if (!lnv_text_sfnt_extract_name_id_(tbl, (uint32_t)len, 16u, out_family, family_cap)) {
        (void)lnv_text_sfnt_extract_name_id_(tbl, (uint32_t)len, 1u, out_family, family_cap);
    }
    hb_blob_destroy(b_name);
    hb_face_destroy(hf);
}

static bool and_blob_is_color_(LnvTextBlob_ *blob, uint32_t face_index)
{
    hb_face_t *hf;
    hb_blob_t *t;
    bool is_color = false;
    if (blob == NULL || blob->hb_blob == NULL) return false;
    hf = hb_face_create(blob->hb_blob, face_index);
    if (hf == NULL) return false;
    t = hb_face_reference_table(hf, HB_TAG('C', 'O', 'L', 'R'));
    if (hb_blob_get_length(t) > 0u) is_color = true;
    hb_blob_destroy(t);
    if (!is_color) {
        t = hb_face_reference_table(hf, HB_TAG('C', 'B', 'D', 'T'));
        if (hb_blob_get_length(t) > 0u) is_color = true;
        hb_blob_destroy(t);
    }
    if (!is_color) {
        t = hb_face_reference_table(hf, HB_TAG('s', 'b', 'i', 'x'));
        if (hb_blob_get_length(t) > 0u) is_color = true;
        hb_blob_destroy(t);
    }
    hb_face_destroy(hf);
    return is_color;
}

static bool and_blob_covers_cluster_(LnvTextBlob_ *blob, uint32_t face_index,
                                     const uint32_t *codepoints, uint32_t cp_count)
{
    hb_face_t *hf;
    hb_font_t *font;
    uint32_t i;
    bool covered = false;
    uint32_t checked = 0u;

    if (blob == NULL || blob->hb_blob == NULL || codepoints == NULL || cp_count == 0u) return false;
    hf = hb_face_create(blob->hb_blob, face_index);
    if (hf == NULL) return false;
    font = hb_font_create(hf);
    if (font != NULL) {
        covered = true;
        for (i = 0u; i < cp_count; ++i) {
            uint32_t cp = codepoints[i];
            hb_codepoint_t gid = 0u;
            if (cp == 0x200Du || cp == 0x200Cu || cp == 0xFE0Eu || cp == 0xFE0Fu || cp == 0xFEFFu) {
                continue;
            }
            checked++;
            if (!hb_font_get_nominal_glyph(font, (hb_codepoint_t)cp, &gid) || gid == 0u) {
                covered = false;
                break;
            }
        }
        hb_font_destroy(font);
    }
    hb_face_destroy(hf);
    return covered && checked > 0u;
}

/* Load a font blob by path without holding plat->lock during file I/O (KI-117 pattern).
 * When `cache_on_success` is false, caller uses the returned blob for probing without polluting cache. */
static bool and_load_blob_by_path_(LnvTextPlat_ *plat, const LnvAllocator *alloc, const char *path,
                                   bool cache_on_success, LnvTextBlob_ **out_blob)
{
    uint64_t h;
    uint32_t i;
    LnvTextBlob_ *blob = NULL;
    LnvTextBlob_ *winner = NULL;
    LnvResult lr;

    *out_blob = NULL;
    if (plat == NULL || path == NULL || path[0] == '\0') return false;
    h = lnv_hash_bytes(path, strlen(path), 0x414E4446494C4531ull);

    lnv_mutex_lock(&plat->lock);
    for (i = 0u; i < plat->file_count; ++i) {
        if (plat->files[i].path_hash == h) {
            blob = plat->files[i].blob;
            lnv_text_blob_retain_(blob);
            break;
        }
    }
    lnv_mutex_unlock(&plat->lock);

    if (blob != NULL) {
        *out_blob = blob;
        return true;
    }

    lr = lnv_text_blob_map_or_read_file_(alloc, path, &blob);
    if (lr != LNV_OK || blob == NULL) return false;

    if (!cache_on_success) {
        *out_blob = blob;
        return true;
    }

    lnv_mutex_lock(&plat->lock);
    for (i = 0u; i < plat->file_count; ++i) {
        if (plat->files[i].path_hash == h) {
            winner = plat->files[i].blob;
            lnv_text_blob_retain_(winner);
            break;
        }
    }
    if (winner == NULL) {
        if (plat->file_count == plat->file_cap) {
            uint32_t nc = plat->file_cap == 0u ? 32u : plat->file_cap * 2u;
            size_t ob = (size_t)plat->file_cap * sizeof(LnvTextCachedFile_);
            size_t nb = 0u;
            if (nc > plat->file_cap && !lnv_mul_overflow_size((size_t)nc, sizeof(LnvTextCachedFile_), &nb)) {
                LnvTextCachedFile_ *na = (LnvTextCachedFile_ *)lnv_alloc(alloc, nb, LNV_TEXT_ALIGNOF(LnvTextCachedFile_));
                if (na != NULL) {
                    if (plat->files != NULL && ob > 0u) {
                        memcpy(na, plat->files, ob);
                        lnv_free(alloc, plat->files, ob, LNV_TEXT_ALIGNOF(LnvTextCachedFile_));
                    }
                    plat->files = na;
                    plat->file_cap = nc;
                }
            }
        }
        if (plat->file_count < plat->file_cap) {
            lnv_text_blob_retain_(blob);
            plat->files[plat->file_count].path_hash = h;
            plat->files[plat->file_count].blob = blob;
            plat->file_count++;
        }
        winner = blob;
        blob = NULL;
    }
    lnv_mutex_unlock(&plat->lock);

    if (blob != NULL) lnv_text_blob_release_(blob);
    *out_blob = winner;
    return true;
}

static void and_cache_blob_by_path_(LnvTextPlat_ *plat, const LnvAllocator *alloc, const char *path,
                                    LnvTextBlob_ *blob)
{
    uint64_t h;
    uint32_t i;
    if (plat == NULL || path == NULL || blob == NULL) return;
    h = lnv_hash_bytes(path, strlen(path), 0x414E4446494C4531ull);

    lnv_mutex_lock(&plat->lock);
    for (i = 0u; i < plat->file_count; ++i) {
        if (plat->files[i].path_hash == h) {
            lnv_mutex_unlock(&plat->lock);
            return;
        }
    }
    if (plat->file_count == plat->file_cap) {
        uint32_t nc = plat->file_cap == 0u ? 32u : plat->file_cap * 2u;
        size_t ob = (size_t)plat->file_cap * sizeof(LnvTextCachedFile_);
        size_t nb = 0u;
        if (nc > plat->file_cap && !lnv_mul_overflow_size((size_t)nc, sizeof(LnvTextCachedFile_), &nb)) {
            LnvTextCachedFile_ *na = (LnvTextCachedFile_ *)lnv_alloc(alloc, nb, LNV_TEXT_ALIGNOF(LnvTextCachedFile_));
            if (na != NULL) {
                if (plat->files != NULL && ob > 0u) {
                    memcpy(na, plat->files, ob);
                    lnv_free(alloc, plat->files, ob, LNV_TEXT_ALIGNOF(LnvTextCachedFile_));
                }
                plat->files = na;
                plat->file_cap = nc;
            }
        }
    }
    if (plat->file_count < plat->file_cap) {
        lnv_text_blob_retain_(blob);
        plat->files[plat->file_count].path_hash = h;
        plat->files[plat->file_count].blob = blob;
        plat->file_count++;
    }
    lnv_mutex_unlock(&plat->lock);
}

static bool and_matcher_query_(LnvTextPlat_ *plat, const char *family, uint16_t weight, LnvFontStyle style,
                               const char *lang, const uint16_t *u16, uint32_t u16_len,
                               char *out_path, size_t path_cap, uint32_t *out_face_index)
{
    struct AndAFont_ *af = NULL;
    const char *fp = NULL;
    char loc_buf[64];
    uint16_t w = weight == 0u ? 400u : (weight > 1000u ? 1000u : weight);
    bool is_ital = (style == LNV_FONT_STYLE_ITALIC || style == LNV_FONT_STYLE_OBLIQUE);
    uint32_t run_len = 0u;
    bool ok = false;

    out_path[0] = '\0';
    *out_face_index = 0u;
    if (plat == NULL || u16 == NULL || u16_len == 0u) return false;
    and_normalize_locale_arg_(lang, loc_buf, sizeof(loc_buf));

    lnv_mutex_lock(&plat->lock);
    if (plat->has_font_matcher && plat->matcher != NULL) {
        plat->p_matcher_set_style(plat->matcher, w, is_ital);
        plat->p_matcher_set_locales(plat->matcher, loc_buf);
        plat->p_matcher_set_variant(plat->matcher, AND_AFAMILY_VARIANT_DEFAULT_);
        af = plat->p_matcher_match(plat->matcher, family, u16, u16_len, &run_len);
        if (af != NULL) {
            fp = plat->p_font_path(af);
            if (fp != NULL && fp[0] != '\0' && strlen(fp) + 1u <= path_cap) {
                and_copy_str_(out_path, path_cap, fp, strlen(fp));
                *out_face_index = (uint32_t)plat->p_font_index(af);
                ok = true;
            }
            plat->p_font_close(af);
        }
    }
    lnv_mutex_unlock(&plat->lock);
    return ok;
}

static bool and_iterator_find_family_(LnvTextPlat_ *plat, const char *want_family, uint16_t weight,
                                      LnvFontStyle style, bool emoji_only, char *out_path, size_t path_cap,
                                      uint32_t *out_face_index)
{
    struct AndASystemFontIterator_ *it = NULL;
    struct AndAFont_ *af = NULL;
    char want_stem[LNV_AND_FONTS_NAME_MAX];
    uint16_t want_w = weight == 0u ? 400u : weight;
    bool want_ital = (style == LNV_FONT_STYLE_ITALIC || style == LNV_FONT_STYLE_OBLIQUE);
    uint32_t best_ital_dist = 99u;
    uint32_t best_w_dist = UINT32_MAX;
    bool found = false;

    out_path[0] = '\0';
    *out_face_index = 0u;
    if (plat == NULL) return false;
    and_norm_stem_(want_family, false, want_stem, sizeof(want_stem));
    if (!emoji_only && want_stem[0] == '\0') return false;

    lnv_mutex_lock(&plat->lock);
    if (plat->has_font_iter) {
        it = plat->p_iter_open();
        if (it != NULL) {
            while ((af = plat->p_iter_next(it)) != NULL) {
                const char *fp = plat->p_font_path(af);
                const char *loc = plat->p_font_locale(af);
                bool match = false;
                if (fp != NULL && fp[0] != '\0' && strlen(fp) + 1u <= path_cap) {
                    if (emoji_only) {
                        if ((loc != NULL && and_ascii_contains_ci_(loc, "zsye")) ||
                            and_ascii_contains_ci_(fp, "ColorEmoji")) {
                            match = true;
                        }
                    } else {
                        char base[LNV_AND_FONTS_FILE_MAX];
                        char fstem[LNV_AND_FONTS_NAME_MAX];
                        and_extract_basename_(fp, base, sizeof(base));
                        and_norm_stem_(base, true, fstem, sizeof(fstem));
                        if (fstem[0] != '\0' && strcmp(fstem, want_stem) == 0) {
                            match = true;
                        }
                    }
                }
                if (match) {
                    uint16_t fw = plat->p_font_weight(af);
                    bool fi = plat->p_font_italic(af);
                    uint32_t idist = (fi == want_ital) ? 0u : 2u;
                    uint32_t wdist = and_weight_dist_(want_w, fw);
                    if (!found || idist < best_ital_dist || (idist == best_ital_dist && wdist < best_w_dist)) {
                        best_ital_dist = idist;
                        best_w_dist = wdist;
                        and_copy_str_(out_path, path_cap, fp, strlen(fp));
                        *out_face_index = (uint32_t)plat->p_font_index(af);
                        found = true;
                    }
                }
                plat->p_font_close(af);
            }
            plat->p_iter_close(it);
        }
    }
    lnv_mutex_unlock(&plat->lock);
    return found;
}

static void and_init_default_lang_(char *out_default_lang, size_t lang_cap)
{
    const char *env_lang;
    char prop[PROP_VALUE_MAX];
    size_t k = 0u;

    if (out_default_lang == NULL || lang_cap == 0u) return;
    out_default_lang[0] = '\0';

    env_lang = getenv("LC_ALL");
    if (env_lang == NULL || env_lang[0] == '\0') env_lang = getenv("LC_MESSAGES");
    if (env_lang == NULL || env_lang[0] == '\0') env_lang = getenv("LANG");
    if (env_lang == NULL || env_lang[0] == '\0' || strcmp(env_lang, "C") == 0 || strcmp(env_lang, "POSIX") == 0) {
        prop[0] = '\0';
        if (__system_property_get("persist.sys.locale", prop) > 0 && prop[0] != '\0') {
            env_lang = prop;
        } else if (__system_property_get("ro.product.locale", prop) > 0 && prop[0] != '\0') {
            env_lang = prop;
        } else {
            env_lang = "en";
        }
    }
    while (env_lang[k] != '\0' && env_lang[k] != '.' && env_lang[k] != '@' && k + 1u < lang_cap) {
        out_default_lang[k] = (env_lang[k] == '_') ? '-' : env_lang[k];
        k++;
    }
    out_default_lang[k] = '\0';
    if (out_default_lang[0] == '\0') {
        and_copy_str_(out_default_lang, lang_cap, "en", 2u);
    }
}

static bool and_proc_has_libart_(void)
{
    FILE *fp = fopen("/proc/self/maps", "r");
    char line[1024];
    bool found = false;
    if (fp == NULL) return false;
    while (fgets(line, (int)sizeof(line), fp) != NULL) {
        const char *hit = strstr(line, "/libart.so");
        if (hit != NULL) {
            char next = hit[sizeof("/libart.so") - 1u];
            if (next == '\0' || next == '\n' || next == '\r' || next == ' ' || next == '\t') {
                found = true;
                break;
            }
        }
    }
    (void)fclose(fp);
    return found;
}

static void and_load_dynamic_libs_(LnvTextPlat_ *p)
{
    int api = android_get_device_api_level();

    p->libandroid_h = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
    if (p->libandroid_h != NULL) {
        bool core_font_ok =
            and_dlsym_load_(p->libandroid_h, "AFont_getFontFilePath", &p->p_font_path, sizeof(p->p_font_path)) &&
            and_dlsym_load_(p->libandroid_h, "AFont_getWeight", &p->p_font_weight, sizeof(p->p_font_weight)) &&
            and_dlsym_load_(p->libandroid_h, "AFont_isItalic", &p->p_font_italic, sizeof(p->p_font_italic)) &&
            and_dlsym_load_(p->libandroid_h, "AFont_getLocale", &p->p_font_locale, sizeof(p->p_font_locale)) &&
            and_dlsym_load_(p->libandroid_h, "AFont_getCollectionIndex", &p->p_font_index, sizeof(p->p_font_index)) &&
            and_dlsym_load_(p->libandroid_h, "AFont_close", &p->p_font_close, sizeof(p->p_font_close));

        if (core_font_ok) {
            p->has_font_iter =
                and_dlsym_load_(p->libandroid_h, "ASystemFontIterator_open", &p->p_iter_open, sizeof(p->p_iter_open)) &&
                and_dlsym_load_(p->libandroid_h, "ASystemFontIterator_next", &p->p_iter_next, sizeof(p->p_iter_next)) &&
                and_dlsym_load_(p->libandroid_h, "ASystemFontIterator_close", &p->p_iter_close, sizeof(p->p_iter_close));

            /* In standalone native CLI processes (outside Zygote/ART, where libart.so is not
             * mapped), AFontMatcher_match segfaults inside libminikin.so because SystemFonts
             * is uninitialized (FontCollection::getFamilyForChar called with this == nullptr).
             * Android 10+ isolates libart.so inside the ART APEX linker namespace so
             * dlopen("libart.so", RTLD_NOLOAD) returns NULL even inside real apps; inspect
             * /proc/self/maps once instead. Standalone processes fall back cleanly to
             * ASystemFontIterator + /system/etc/fonts.xml. */
            if (and_proc_has_libart_()) {
                p->has_font_matcher =
                    and_dlsym_load_(p->libandroid_h, "AFontMatcher_create", &p->p_matcher_create, sizeof(p->p_matcher_create)) &&
                    and_dlsym_load_(p->libandroid_h, "AFontMatcher_destroy", &p->p_matcher_destroy, sizeof(p->p_matcher_destroy)) &&
                    and_dlsym_load_(p->libandroid_h, "AFontMatcher_setStyle", &p->p_matcher_set_style, sizeof(p->p_matcher_set_style)) &&
                    and_dlsym_load_(p->libandroid_h, "AFontMatcher_setLocales", &p->p_matcher_set_locales, sizeof(p->p_matcher_set_locales)) &&
                    and_dlsym_load_(p->libandroid_h, "AFontMatcher_setFamilyVariant", &p->p_matcher_set_variant, sizeof(p->p_matcher_set_variant)) &&
                    and_dlsym_load_(p->libandroid_h, "AFontMatcher_match", &p->p_matcher_match, sizeof(p->p_matcher_match));
            }

            if (p->has_font_matcher) {
                p->matcher = p->p_matcher_create();
                if (p->matcher == NULL) p->has_font_matcher = false;
            }
        }
    }

    if (api >= 31) {
        p->libicu_h = dlopen("libicu.so", RTLD_NOW | RTLD_LOCAL);
        if (p->libicu_h != NULL) {
            p->has_icu_ubrk =
                and_dlsym_load_(p->libicu_h, "ubrk_open", &p->p_ubrk_open, sizeof(p->p_ubrk_open)) &&
                and_dlsym_load_(p->libicu_h, "ubrk_setText", &p->p_ubrk_set_text, sizeof(p->p_ubrk_set_text)) &&
                and_dlsym_load_(p->libicu_h, "ubrk_next", &p->p_ubrk_next, sizeof(p->p_ubrk_next)) &&
                and_dlsym_load_(p->libicu_h, "ubrk_close", &p->p_ubrk_close, sizeof(p->p_ubrk_close));
        }
    }
}

LnvResult lnv_text_plat_create_(const LnvAllocator *alloc, char *out_default_lang, size_t lang_cap,
                                LnvTextPlat_ **out_plat)
{
    LnvTextPlat_ *p;
    LnvResult mr;
    void *xml_buf = NULL;
    size_t xml_sz = 0u;

    *out_plat = NULL;
    and_init_default_lang_(out_default_lang, lang_cap);

    p = (LnvTextPlat_ *)lnv_text_alloc_zero_(alloc, sizeof(LnvTextPlat_), LNV_TEXT_ALIGNOF(LnvTextPlat_));
    if (p == NULL) return LNV_ERR_OUT_OF_MEMORY;
    p->alloc = alloc;
    mr = lnv_mutex_init(&p->lock);
    if (mr != LNV_OK) {
        lnv_free(alloc, p, sizeof(LnvTextPlat_), LNV_TEXT_ALIGNOF(LnvTextPlat_));
        return mr;
    }

    /* Load bounded /system/etc/fonts.xml (<= 512 KiB) for API 26-28, aliases, and fallback. */
    if (lnv_fs_read_all(lnv_native_file_system(), "/system/etc/fonts.xml", alloc,
                        LNV_AND_FONTS_XML_MAX_BYTES, &xml_buf, &xml_sz) == LNV_OK && xml_buf != NULL) {
        if (lnv_and_fonts_xml_parse_(alloc, (const char *)xml_buf, xml_sz, &p->fonts_tbl) == LNV_OK) {
            p->has_fonts_tbl = true;
        }
        lnv_free(alloc, xml_buf, xml_sz + 1u, 1u);
    }

    and_load_dynamic_libs_(p);
    *out_plat = p;
    return LNV_OK;
}

void lnv_text_plat_destroy_(LnvTextPlat_ *plat, const LnvAllocator *alloc)
{
    uint32_t i;
    if (plat == NULL) return;
    if (plat->matcher != NULL && plat->p_matcher_destroy != NULL) {
        plat->p_matcher_destroy(plat->matcher);
        plat->matcher = NULL;
    }
    if (plat->has_fonts_tbl) {
        lnv_and_fonts_table_destroy_(&plat->fonts_tbl);
        plat->has_fonts_tbl = false;
    }
    for (i = 0u; i < plat->file_count; ++i) {
        lnv_text_blob_release_(plat->files[i].blob);
    }
    if (plat->files != NULL) {
        lnv_free(alloc, plat->files, (size_t)plat->file_cap * sizeof(LnvTextCachedFile_),
                 LNV_TEXT_ALIGNOF(LnvTextCachedFile_));
    }
    if (plat->libicu_h != NULL) {
        (void)dlclose(plat->libicu_h);
        plat->libicu_h = NULL;
    }
    if (plat->libandroid_h != NULL) {
        (void)dlclose(plat->libandroid_h);
        plat->libandroid_h = NULL;
    }
    lnv_mutex_destroy(&plat->lock);
    lnv_free(alloc, plat, sizeof(LnvTextPlat_), LNV_TEXT_ALIGNOF(LnvTextPlat_));
}

LnvResult lnv_text_plat_list_families_(LnvTextPlat_ *plat, const char *lang, LnvFontFamilyList *list)
{
    (void)lang; /* the table has no names in languages */
    if (plat == NULL || !plat->has_fonts_tbl) return LNV_ERR_IO;
    return lnv_and_fonts_table_list_families_(&plat->fonts_tbl, list);
}

void lnv_text_plat_trim_files_(LnvTextPlat_ *plat, LnvTextEngine *engine)
{
    lnv_mutex_lock(&plat->lock);
    plat->file_count = lnv_text_trim_files_(engine, plat->files, plat->file_count);
    lnv_mutex_unlock(&plat->lock);
}

bool lnv_text_plat_match_family_(LnvTextPlat_ *plat, const LnvAllocator *alloc, const char *family, uint16_t weight,
                                 LnvFontStyle style, float stretch, const char *lang, LnvTextBlob_ **out_blob,
                                 uint32_t *out_face_index, char *out_family, size_t family_cap)
{
    char path[4096];
    uint32_t face_idx = 0u;
    LnvTextBlob_ *blob = NULL;

    (void)stretch;
    *out_blob = NULL;
    *out_face_index = 0u;
    if (out_family != NULL && family_cap > 0u) out_family[0] = '\0';
    if (plat == NULL || family == NULL || family[0] == '\0') return false;

    /* Emoji family: prefer AFontMatcher color emoji (API 29+ app), then fonts.xml, then iterator scan. */
    if (and_ascii_icmp_(family, "emoji") == 0) {
        if (plat->has_font_matcher) {
            static const uint16_t k_emoji_u16[2] = {0xD83Du, 0xDE00u};
            if (and_matcher_query_(plat, "sans-serif", 400u, LNV_FONT_STYLE_NORMAL, "und-Zsye",
                                   k_emoji_u16, 2u, path, sizeof(path), &face_idx) &&
                and_load_blob_by_path_(plat, alloc, path, false, &blob)) {
                if (and_blob_is_color_(blob, face_idx)) {
                    and_cache_blob_by_path_(plat, alloc, path, blob);
                    and_extract_family_name_(blob, face_idx, out_family, family_cap);
                    *out_blob = blob;
                    *out_face_index = face_idx;
                    return true;
                }
                lnv_text_blob_release_(blob);
                blob = NULL;
            }
        }
        if (plat->has_fonts_tbl) {
            const LnvAndFontEntry_ *e = lnv_and_fonts_table_match_family_(
                &plat->fonts_tbl, "emoji", 400u, LNV_FONT_STYLE_NORMAL, lang, out_family, family_cap);
            if (e != NULL && and_join_sys_font_path_(e->filename, path, sizeof(path)) &&
                and_load_blob_by_path_(plat, alloc, path, true, &blob)) {
                *out_blob = blob;
                *out_face_index = (uint32_t)e->face_index;
                return true;
            }
        }
        if (and_iterator_find_family_(plat, "emoji", 400u, LNV_FONT_STYLE_NORMAL, true,
                                      path, sizeof(path), &face_idx) &&
            and_load_blob_by_path_(plat, alloc, path, true, &blob)) {
            and_extract_family_name_(blob, face_idx, out_family, family_cap);
            *out_blob = blob;
            *out_face_index = face_idx;
            return true;
        }
        return false;
    }

    /* Generic CSS families: use AFontMatcher on API 29+, falling back to fonts.xml. */
    if (and_is_generic_family_(family)) {
        const char *mapped = and_map_generic_family_(family);
        if (plat->has_font_matcher) {
            static const uint16_t k_latin_a[1] = {0x0041u};
            if (and_matcher_query_(plat, mapped, weight, style, lang, k_latin_a, 1u,
                                   path, sizeof(path), &face_idx) &&
                and_load_blob_by_path_(plat, alloc, path, true, &blob)) {
                and_extract_family_name_(blob, face_idx, out_family, family_cap);
                if (out_family != NULL && family_cap > 0u && out_family[0] == '\0') {
                    and_copy_str_(out_family, family_cap, mapped, strlen(mapped));
                }
                *out_blob = blob;
                *out_face_index = face_idx;
                return true;
            }
        }
        if (plat->has_fonts_tbl) {
            const LnvAndFontEntry_ *e = lnv_and_fonts_table_match_family_(
                &plat->fonts_tbl, mapped, weight, style, lang, out_family, family_cap);
            if (e != NULL && and_join_sys_font_path_(e->filename, path, sizeof(path)) &&
                and_load_blob_by_path_(plat, alloc, path, true, &blob)) {
                and_extract_family_name_(blob, e->face_index, out_family, family_cap);
                *out_blob = blob;
                *out_face_index = (uint32_t)e->face_index;
                return true;
            }
        }
        return false;
    }

    /* Non-generic named family: check fonts.xml (exact name, alias, stem) and ASystemFontIterator.
     * Never pass unknown names straight to AFontMatcher_match because it substitutes sans-serif. */
    if (plat->has_fonts_tbl) {
        const LnvAndFontEntry_ *e = lnv_and_fonts_table_match_family_(
            &plat->fonts_tbl, family, weight, style, lang, out_family, family_cap);
        if (e != NULL && and_join_sys_font_path_(e->filename, path, sizeof(path)) &&
            and_load_blob_by_path_(plat, alloc, path, true, &blob)) {
            and_extract_family_name_(blob, e->face_index, out_family, family_cap);
            *out_blob = blob;
            *out_face_index = (uint32_t)e->face_index;
            return true;
        }
    }
    if (and_iterator_find_family_(plat, family, weight, style, false, path, sizeof(path), &face_idx) &&
        and_load_blob_by_path_(plat, alloc, path, true, &blob)) {
        and_extract_family_name_(blob, face_idx, out_family, family_cap);
        *out_blob = blob;
        *out_face_index = face_idx;
        return true;
    }
    return false;
}

bool lnv_text_plat_fallback_cluster_(LnvTextPlat_ *plat, const LnvAllocator *alloc, const uint32_t *codepoints,
                                     uint32_t cp_count, const char *base_family, uint16_t weight, LnvFontStyle style,
                                     float stretch, const char *lang, bool prefer_monochrome, LnvTextBlob_ **out_blob,
                                     uint32_t *out_face_index, char *out_family, size_t family_cap)
{
    uint16_t u16[64];
    size_t u16_len = 0u;
    char path[4096];
    uint32_t face_idx = 0u;
    bool matcher_returned_color = false;
    const char *mapped_base;

    (void)stretch;
    *out_blob = NULL;
    *out_face_index = 0u;
    if (out_family != NULL && family_cap > 0u) out_family[0] = '\0';
    if (plat == NULL || codepoints == NULL || cp_count == 0u) return false;

    if (!lnv_and_utf32_to_utf16_map_(codepoints, cp_count, prefer_monochrome, u16, 63u, NULL, &u16_len) ||
        u16_len == 0u) {
        return false;
    }
    if (prefer_monochrome && u16[u16_len - 1u] != 0xFE0Eu && u16_len < 63u) {
        u16[u16_len++] = 0xFE0Eu;
    }

    mapped_base = and_map_generic_family_(base_family);

    /* 1. API 29+ AFontMatcher path (Minikin already handles CJK/Arabic/Thai/Emoji fallback). */
    if (plat->has_font_matcher) {
        if (and_matcher_query_(plat, mapped_base, weight, style, lang, u16, (uint32_t)u16_len,
                               path, sizeof(path), &face_idx)) {
            LnvTextBlob_ *blob = NULL;
            if (and_load_blob_by_path_(plat, alloc, path, false, &blob)) {
                bool covers = and_blob_covers_cluster_(blob, face_idx, codepoints, cp_count);
                bool is_color = prefer_monochrome ? and_blob_is_color_(blob, face_idx) : false;
                if (covers && !is_color) {
                    and_cache_blob_by_path_(plat, alloc, path, blob);
                    and_extract_family_name_(blob, face_idx, out_family, family_cap);
                    *out_blob = blob;
                    *out_face_index = face_idx;
                    return true;
                }
                lnv_text_blob_release_(blob);
                if (!covers) {
                    /* Minikin already searched all system fonts and returned the tofu fallback. */
                    return false;
                }
                matcher_returned_color = true;
            }
        }
    }

    /* 2. API 26-28 fonts.xml fallback, or monochrome retry when AFontMatcher returned a color font. */
    if (plat->has_fonts_tbl && (!plat->has_font_matcher || matcher_returned_color)) {
        const LnvAndFontEntry_ *cands[64];
        size_t max_probes = matcher_returned_color ? 16u : 64u;
        size_t n_cands = lnv_and_fonts_table_collect_fallbacks_(
            &plat->fonts_tbl, weight, style, lang, base_family, prefer_monochrome, cands, max_probes);
        size_t i;
        for (i = 0u; i < n_cands; ++i) {
            LnvTextBlob_ *blob = NULL;
            if (!and_join_sys_font_path_(cands[i]->filename, path, sizeof(path))) continue;
            if (!and_load_blob_by_path_(plat, alloc, path, false, &blob)) continue;
            if (and_blob_covers_cluster_(blob, cands[i]->face_index, codepoints, cp_count) &&
                (!prefer_monochrome || !and_blob_is_color_(blob, cands[i]->face_index))) {
                and_cache_blob_by_path_(plat, alloc, path, blob);
                and_extract_family_name_(blob, cands[i]->face_index, out_family, family_cap);
                *out_blob = blob;
                *out_face_index = (uint32_t)cands[i]->face_index;
                return true;
            }
            lnv_text_blob_release_(blob);
        }
    }

    return false;
}

bool lnv_text_plat_sa_line_breaks_(LnvTextPlat_ *plat, const uint32_t *codepoints, uint32_t cp_count,
                                   const char *lang, uint8_t *out_breaks)
{
    uint16_t u16_stack[256];
    uint32_t map_stack[256];
    uint16_t *u16 = u16_stack;
    uint32_t *u16_to_cp = map_stack;
    size_t u16_cap = 256u;
    size_t u16_bytes = 0u, map_bytes = 0u;
    size_t u16_len = 0u;
    bool heap_used = false;
    bool ok = false;
    char loc_buf[64];
    int32_t err = 0;
    struct AndUBreakIterator_ *bi = NULL;

    if (plat == NULL || !plat->has_icu_ubrk || codepoints == NULL || cp_count == 0u || out_breaks == NULL) {
        return false;
    }
    memset(out_breaks, 0, cp_count);

    if (cp_count > (uint32_t)(INT32_MAX / 2)) return false;
    if ((size_t)cp_count > 128u) {
        if (lnv_mul_overflow_size((size_t)cp_count, 2u, &u16_cap) ||
            lnv_mul_overflow_size(u16_cap, sizeof(uint16_t), &u16_bytes) ||
            lnv_mul_overflow_size(u16_cap, sizeof(uint32_t), &map_bytes)) {
            return false;
        }
        u16 = (uint16_t *)lnv_alloc(plat->alloc, u16_bytes, LNV_TEXT_ALIGNOF(uint16_t));
        u16_to_cp = (uint32_t *)lnv_alloc(plat->alloc, map_bytes, LNV_TEXT_ALIGNOF(uint32_t));
        if (u16 == NULL || u16_to_cp == NULL) {
            if (u16 != NULL) lnv_free(plat->alloc, u16, u16_bytes, LNV_TEXT_ALIGNOF(uint16_t));
            if (u16_to_cp != NULL) lnv_free(plat->alloc, u16_to_cp, map_bytes, LNV_TEXT_ALIGNOF(uint32_t));
            return false;
        }
        heap_used = true;
    }

    if (lnv_and_utf32_to_utf16_map_(codepoints, cp_count, false, u16, u16_cap, u16_to_cp, &u16_len) &&
        u16_len > 0u && u16_len <= (size_t)INT32_MAX) {
        and_normalize_locale_arg_((lang != NULL && lang[0] != '\0') ? lang : "th", loc_buf, sizeof(loc_buf));
        bi = plat->p_ubrk_open(AND_UBRK_LINE_, loc_buf, NULL, 0, &err);
        if (bi != NULL && err <= 0) {
            plat->p_ubrk_set_text(bi, u16, (int32_t)u16_len, &err);
            if (err <= 0) {
                int32_t pos;
                while ((pos = plat->p_ubrk_next(bi)) != AND_UBRK_DONE_) {
                    lnv_and_icu_boundary_to_cp_(u16_to_cp, u16_len, pos, cp_count, out_breaks);
                }
                ok = true;
            }
        }
        if (bi != NULL) plat->p_ubrk_close(bi);
    }

    if (heap_used) {
        lnv_free(plat->alloc, u16, u16_bytes, LNV_TEXT_ALIGNOF(uint16_t));
        lnv_free(plat->alloc, u16_to_cp, map_bytes, LNV_TEXT_ALIGNOF(uint32_t));
    }
    return ok;
}

#endif /* __ANDROID__ */

#endif /* __ANDROID__ || LNV_TEXT_ANDROID_HELPERS_TEST */
