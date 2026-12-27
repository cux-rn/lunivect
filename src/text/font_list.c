/*
 * Lunivect Text - lists of font families, and which fonts have pictures instead of letters (RFC-0041 section 9.1).
 * SPDX-License-Identifier: MIT
 */
#include "text_internal.h"

#include <stdlib.h>
#include <string.h>

typedef struct FlEntry_ {
    size_t name_at, local_at; /* in `text` while the list grows */
    const char *name;         /* once it is finished */
    const char *local_name;
    size_t order;
    LnvFontFamilyFlags flags;
} FlEntry_;

struct LnvFontFamilyList {
    const LnvAllocator *alloc;
    LnvVec entries; /* FlEntry_ */
    LnvVec text;    /* char */
};

/* ---- Languages --------------------------------------------------------------------------------- */

static size_t fl_subtag_len_(const char *s)
{
    size_t n = 0u;
    while (s[n] != '\0' && s[n] != '-' && s[n] != '_') ++n;
    return n;
}

static int fl_lower_(unsigned char c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c; }

static bool fl_alpha_(unsigned char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

static bool fl_subtag_is_(const char *s, size_t len, const char *lower)
{
    size_t i;
    for (i = 0u; i < len; ++i) {
        if (fl_lower_((unsigned char)s[i]) != (unsigned char)lower[i]) return false; /* also where `lower` ends */
    }
    return lower[len] == '\0';
}

/* The two letters of the region, in lower case, or 0. For Chinese, also which of its two scripts the tag means. */
static uint32_t fl_region_(const char *tag, bool *out_traditional)
{
    const char *s = tag + fl_subtag_len_(tag);
    uint32_t region = 0u;
    bool has_script = false;
    *out_traditional = false;
    while (*s != '\0') {
        size_t n = fl_subtag_len_(++s);
        if (n == 1u) break; /* BCP-47 singleton extension/private-use introducer (-u-, -t-, -x-) */
        if (n == 4u && (fl_subtag_is_(s, n, "hant") || fl_subtag_is_(s, n, "hans"))) {
            *out_traditional = fl_subtag_is_(s, n, "hant");
            has_script = true;
        } else if (n == 2u && region == 0u && fl_alpha_((unsigned char)s[0]) && fl_alpha_((unsigned char)s[1])) {
            region = ((uint32_t)fl_lower_((unsigned char)s[0]) << 8) | (uint32_t)fl_lower_((unsigned char)s[1]);
            if (!has_script) {
                *out_traditional = fl_subtag_is_(s, n, "tw") || fl_subtag_is_(s, n, "hk") || fl_subtag_is_(s, n, "mo");
            }
        }
        s += n;
    }
    return region;
}

int lnv_text_lang_score_(const char *have, const char *want)
{
    size_t i, n;
    uint32_t have_region, want_region;
    bool have_traditional, want_traditional;

    if (have == NULL || want == NULL) return 0;
    n = fl_subtag_len_(have);
    if (n == 0u || n != fl_subtag_len_(want)) return 0;
    for (i = 0u; i < n; ++i) {
        if (fl_lower_((unsigned char)have[i]) != fl_lower_((unsigned char)want[i])) return 0;
    }
    have_region = fl_region_(have, &have_traditional);
    want_region = fl_region_(want, &want_traditional);
    if (fl_subtag_is_(have, n, "zh") && have_traditional != want_traditional) return 0;
    if (have_region == want_region) return 3;
    return have_region == 0u ? 2 : 1;
}

/* ---- Names in a font file ---------------------------------------------------------------------- */

/* The languages that Windows numbers, as far as fonts have names in them. The lower ten bits are the language. */
static const char *fl_language_of_(uint16_t lcid)
{
    static const struct {
        uint8_t language;
        char tag[3];
    } k_tags[] = {{0x01u, "ar"}, {0x05u, "cs"}, {0x07u, "de"}, {0x08u, "el"}, {0x09u, "en"}, {0x0Au, "es"},
                  {0x0Cu, "fr"}, {0x0Du, "he"}, {0x10u, "it"}, {0x11u, "ja"}, {0x12u, "ko"}, {0x13u, "nl"},
                  {0x15u, "pl"}, {0x16u, "pt"}, {0x19u, "ru"}, {0x1Eu, "th"}, {0x1Fu, "tr"}, {0x22u, "uk"},
                  {0x29u, "fa"}, {0x2Au, "vi"}, {0x39u, "hi"}};
    size_t i;
    switch (lcid) {
    case 0x0404u: return "zh-tw";
    case 0x0804u: return "zh-cn";
    case 0x0C04u: return "zh-hk";
    case 0x1004u: return "zh-sg";
    case 0x1404u: return "zh-mo";
    default: break;
    }
    for (i = 0u; i < sizeof(k_tags) / sizeof(k_tags[0]); ++i) {
        if (k_tags[i].language == (lcid & 0x3FFu)) return k_tags[i].tag;
    }
    return "";
}

static uint16_t fl_u16_(const uint8_t *p) { return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]); }

/* The family name of `face` for a reader of `lang`: the typographic one (16) before the other (1), as in face->family. */
static void fl_local_name_(const LnvFontFace *face, const char *lang, char *out, size_t cap)
{
    hb_blob_t *blob = hb_face_reference_table(face->hb_face, HB_TAG('n', 'a', 'm', 'e'));
    unsigned int len = 0u;
    const uint8_t *tbl = (const uint8_t *)hb_blob_get_data(blob, &len);
    int best = 0;

    out[0] = '\0';
    if (tbl != NULL && len >= 6u) {
        uint32_t count = fl_u16_(tbl + 2u), strings = fl_u16_(tbl + 4u), i;
        for (i = 0u; i < count && 6u + (i + 1u) * 12u <= len; ++i) {
            const uint8_t *rec = tbl + 6u + i * 12u;
            uint16_t encoding = fl_u16_(rec + 2u), name_id = fl_u16_(rec + 6u);
            uint32_t bytes = fl_u16_(rec + 8u), at = strings + fl_u16_(rec + 10u);
            char name[LNV_TEXT_FAMILY_NAME_CAP];
            int score;
            if (fl_u16_(rec) != 3u || (encoding != 1u && encoding != 10u) || (name_id != 1u && name_id != 16u)) continue;
            if (bytes == 0u || at + bytes > len) continue;
            score = lnv_text_lang_score_(fl_language_of_(fl_u16_(rec + 4u)), lang);
            if (score > 0 && name_id == 16u) score += 4;
            if (score <= best || !lnv_text_utf16be_to_utf8_(tbl + at, bytes, name, sizeof(name)) || name[0] == '\0') continue;
            best = score;
            memcpy(out, name, cap < sizeof(name) ? cap : sizeof(name));
        }
    }
    hb_blob_destroy(blob);
}

bool lnv_font_face_is_symbol(const LnvFontFace *face)
{
    hb_blob_t *blob;
    const uint8_t *tbl;
    unsigned int len = 0u;
    bool symbol = false;

    if (face == NULL) return false;
    blob = hb_face_reference_table(face->hb_face, HB_TAG('O', 'S', '/', '2'));
    tbl = (const uint8_t *)hb_blob_get_data(blob, &len);
    if (tbl != NULL && len >= 42u) symbol = tbl[32] == 5u; /* PANOSE, family kind: Latin Symbol */
    hb_blob_destroy(blob);
    if (symbol) return true;

    blob = hb_face_reference_table(face->hb_face, HB_TAG('c', 'm', 'a', 'p'));
    tbl = (const uint8_t *)hb_blob_get_data(blob, &len);
    if (tbl != NULL && len >= 4u) {
        uint32_t count = fl_u16_(tbl + 2u), i;
        for (i = 0u; i < count && 4u + (i + 1u) * 8u <= len; ++i) {
            const uint8_t *rec = tbl + 4u + i * 8u;
            if (fl_u16_(rec) == 3u && fl_u16_(rec + 2u) == 0u) symbol = true;
        }
    }
    hb_blob_destroy(blob);
    return symbol;
}

/* ---- The list ---------------------------------------------------------------------------------- */

LnvResult lnv_text_family_list_begin_(const LnvAllocator *alloc, LnvFontFamilyList **out_list)
{
    LnvFontFamilyList *list = (LnvFontFamilyList *)lnv_text_alloc_zero_(alloc, sizeof(LnvFontFamilyList),
                                                                        LNV_TEXT_ALIGNOF(LnvFontFamilyList));
    *out_list = list;
    if (list == NULL) return LNV_ERR_OUT_OF_MEMORY;
    list->alloc = alloc;
    lnv_vec_init(&list->entries, alloc, sizeof(FlEntry_), LNV_TEXT_ALIGNOF(FlEntry_));
    lnv_vec_init(&list->text, alloc, 1u, 1u);
    return LNV_OK;
}

LnvResult lnv_text_family_list_add_(LnvFontFamilyList *list, const char *name, const char *local_name,
                                    LnvFontFamilyFlags flags)
{
    size_t name_len = strlen(name);
    size_t local_len = local_name != NULL ? strlen(local_name) : 0u;
    FlEntry_ e;
    LnvResult r;

    if (name_len == 0u || name_len >= LNV_TEXT_FAMILY_NAME_CAP) return LNV_OK;
    if (local_len >= LNV_TEXT_FAMILY_NAME_CAP || (local_len == name_len && memcmp(name, local_name, name_len) == 0)) {
        local_len = 0u;
    }
    memset(&e, 0, sizeof(e));
    e.order = list->entries.count;
    e.flags = flags;
    e.name_at = e.local_at = list->text.count;
    r = lnv_vec_push_n(&list->text, name, name_len + 1u);
    if (r == LNV_OK && local_len > 0u) {
        e.local_at = list->text.count;
        r = lnv_vec_push_n(&list->text, local_name, local_len + 1u);
    }
    return r == LNV_OK ? lnv_vec_push(&list->entries, &e) : r;
}

/* As fonts are matched: ASCII letters without regard to case. */
static int fl_compare_(const char *a, const char *b)
{
    for (;; ++a, ++b) {
        int x = fl_lower_((unsigned char)*a), y = fl_lower_((unsigned char)*b);
        if (x != y || x == 0) return x - y;
    }
}

/* Families with one name next to each other, that of the application first. */
static int fl_by_name_(const void *pa, const void *pb)
{
    const FlEntry_ *a = (const FlEntry_ *)pa, *b = (const FlEntry_ *)pb;
    int c = fl_compare_(a->name, b->name);
    if (c != 0) return c;
    if (a->flags != b->flags) return (a->flags & LNV_FONT_FAMILY_APP) != 0u ? -1 : 1;
    return a->order < b->order ? -1 : (a->order > b->order ? 1 : 0);
}

static int fl_by_local_name_(const void *pa, const void *pb)
{
    const FlEntry_ *a = (const FlEntry_ *)pa, *b = (const FlEntry_ *)pb;
    int c;
    if (a->flags != b->flags) return (a->flags & LNV_FONT_FAMILY_APP) != 0u ? -1 : 1;
    c = fl_compare_(a->local_name, b->local_name);
    return c != 0 ? c : fl_compare_(a->name, b->name);
}

LnvResult lnv_text_family_list_finish_(LnvFontFamilyList *list)
{
    FlEntry_ *e;
    const char *text;
    size_t i, n = list->entries.count, kept = 0u;

    if (n == 0u) return LNV_OK;
    e = LNV_VEC_AT(&list->entries, FlEntry_, 0u);
    text = LNV_VEC_AT(&list->text, char, 0u);
    for (i = 0u; i < n; ++i) {
        e[i].name = text + e[i].name_at;
        e[i].local_name = text + e[i].local_at;
    }
    qsort(e, n, sizeof(FlEntry_), fl_by_name_);
    for (i = 0u; i < n; ++i) {
        FlEntry_ *last = kept > 0u ? &e[kept - 1u] : NULL;
        if (last == NULL || fl_compare_(last->name, e[i].name) != 0) {
            e[kept++] = e[i];
        } else if (last->flags == e[i].flags && last->local_at == last->name_at && e[i].local_at != e[i].name_at) {
            last->local_name = e[i].local_name; /* not every weight of a family has all its names */
            last->local_at = e[i].local_at;
        }
    }
    qsort(e, kept, sizeof(FlEntry_), fl_by_local_name_);
    return lnv_vec_resize(&list->entries, kept < LNV_TEXT_MAX_FAMILIES ? kept : LNV_TEXT_MAX_FAMILIES);
}

LnvResult lnv_font_family_list_create(LnvFontCollection *collection, const char *lang, LnvFontFamilyList **out_list)
{
    LnvTextEngine *engine;
    LnvFontFamilyList *list = NULL;
    LnvResult r;
    uint32_t i;

    if (out_list != NULL) *out_list = NULL;
    if (collection == NULL || out_list == NULL) return LNV_ERR_INVALID_ARGUMENT;
    engine = collection->engine;
    if (lang == NULL || lang[0] == '\0') lang = engine->default_lang;

    r = lnv_text_family_list_begin_(engine->alloc, &list);
    for (i = 0u; r == LNV_OK && i < collection->app_face_count; ++i) {
        char local[LNV_TEXT_FAMILY_NAME_CAP];
        fl_local_name_(collection->app_faces[i], lang, local, sizeof(local));
        r = lnv_text_family_list_add_(list, collection->app_faces[i]->family, local, LNV_FONT_FAMILY_APP);
    }
    if (r == LNV_OK && !collection->no_system) r = lnv_text_plat_list_families_(engine->plat, lang, list);
    if (r == LNV_OK) r = lnv_text_family_list_finish_(list);
    if (r != LNV_OK) {
        lnv_font_family_list_destroy(list);
        return lnv_text_fail_(engine, r, "lnv_font_family_list_create: %s", lnv_result_name(r));
    }
    *out_list = list;
    return LNV_OK;
}

uint32_t lnv_font_family_list_count(const LnvFontFamilyList *list)
{
    return list != NULL ? (uint32_t)list->entries.count : 0u;
}

LnvResult lnv_font_family_list_get(const LnvFontFamilyList *list, uint32_t index, LnvFontFamilyInfo *out_info)
{
    const FlEntry_ *e;
    if (list == NULL || out_info == NULL || index >= list->entries.count ||
        !LNV_DESC_HAS(out_info, LnvFontFamilyInfo, local_name)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    e = LNV_VEC_AT(&list->entries, const FlEntry_, index);
    out_info->flags = e->flags;
    out_info->name = e->name;
    out_info->local_name = e->local_name;
    return LNV_OK;
}

void lnv_font_family_list_destroy(LnvFontFamilyList *list)
{
    const LnvAllocator *alloc;
    if (list == NULL) return;
    alloc = list->alloc;
    lnv_vec_destroy(&list->entries);
    lnv_vec_destroy(&list->text);
    lnv_free(alloc, list, sizeof(LnvFontFamilyList), LNV_TEXT_ALIGNOF(LnvFontFamilyList));
}
