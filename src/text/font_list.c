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

static bool fl_digit_(unsigned char c) { return c >= '0' && c <= '9'; }

static uint32_t fl_pack4_(const char *s)
{
    return ((uint32_t)fl_lower_((unsigned char)s[0]) << 24) | ((uint32_t)fl_lower_((unsigned char)s[1]) << 16) |
           ((uint32_t)fl_lower_((unsigned char)s[2]) << 8) | (uint32_t)fl_lower_((unsigned char)s[3]);
}

static bool fl_subtag_is_(const char *s, size_t len, const char *lower)
{
    size_t i;
    for (i = 0u; i < len; ++i) {
        if (fl_lower_((unsigned char)s[i]) != (unsigned char)lower[i]) return false; /* also where `lower` ends */
    }
    return lower[len] == '\0';
}

/* The 4-letter script and 2-letter / 3-digit region, in lower case, or 0. For Chinese, infer Hans/Hant when omitted. */
static void fl_subtags_(const char *tag, size_t lang_len, uint32_t *out_script, uint32_t *out_region)
{
    const char *s = tag + lang_len;
    uint32_t script = 0u, region = 0u;
    while (*s != '\0') {
        size_t n = fl_subtag_len_(++s);
        if (n == 1u) break; /* BCP-47 singleton extension/private-use introducer (-u-, -t-, -x-) */
        if (n == 4u && script == 0u && region == 0u && fl_alpha_((unsigned char)s[0]) && fl_alpha_((unsigned char)s[1]) &&
            fl_alpha_((unsigned char)s[2]) && fl_alpha_((unsigned char)s[3])) {
            script = fl_pack4_(s);
        } else if (n == 2u && region == 0u && fl_alpha_((unsigned char)s[0]) && fl_alpha_((unsigned char)s[1])) {
            region = ((uint32_t)fl_lower_((unsigned char)s[0]) << 8) | (uint32_t)fl_lower_((unsigned char)s[1]);
        } else if (n == 3u && region == 0u && fl_digit_((unsigned char)s[0]) && fl_digit_((unsigned char)s[1]) &&
                   fl_digit_((unsigned char)s[2])) {
            region = ((uint32_t)(unsigned char)s[0] << 16) | ((uint32_t)(unsigned char)s[1] << 8) | (uint32_t)(unsigned char)s[2];
        }
        s += n;
    }
    if (fl_subtag_is_(tag, lang_len, "zh") && script == 0u) {
        const uint32_t tw = ((uint32_t)'t' << 8) | 'w';
        const uint32_t hk = ((uint32_t)'h' << 8) | 'k';
        const uint32_t mo = ((uint32_t)'m' << 8) | 'o';
        script = (region == tw || region == hk || region == mo) ? fl_pack4_("hant") : fl_pack4_("hans");
    }
    *out_script = script;
    *out_region = region;
}

int lnv_text_lang_score_(const char *have, const char *want)
{
    size_t i, n;
    uint32_t have_script, want_script, have_region, want_region;

    if (have == NULL || want == NULL) return 0;
    n = fl_subtag_len_(have);
    if (n == 0u || n != fl_subtag_len_(want)) return 0;
    for (i = 0u; i < n; ++i) {
        if (fl_lower_((unsigned char)have[i]) != fl_lower_((unsigned char)want[i])) return 0;
    }
    fl_subtags_(have, n, &have_script, &have_region);
    fl_subtags_(want, n, &want_script, &want_region);
    if (have_script != 0u && want_script != 0u && have_script != want_script) return 0;
    if (want_script != 0u && have_script == 0u) return 1;
    if (have_region == want_region) return have_script == want_script ? 3 : 2;
    if (have_region == 0u) return 2;
    if (want_script != 0u && have_script == want_script && want_region == 0u) return 2;
    return 1;
}

/* ---- Names in a font file ---------------------------------------------------------------------- */

/* Full Windows LCIDs first so high-bit sublanguages (region and script) are preserved; primary-only fallback last. */
static const char *fl_language_of_(uint16_t lcid)
{
    static const struct {
        uint16_t lcid;
        const char *tag;
    } k_lcids[] = {
        /* Chinese */
        {0x0004u, "zh-hans"}, {0x0404u, "zh-tw"}, {0x0804u, "zh-cn"}, {0x0C04u, "zh-hk"},
        {0x1004u, "zh-sg"}, {0x1404u, "zh-mo"}, {0x7804u, "zh-hans"}, {0x7C04u, "zh-hant"},
        /* Portuguese */
        {0x0416u, "pt-br"}, {0x0816u, "pt-pt"},
        /* English */
        {0x0409u, "en-us"}, {0x0809u, "en-gb"}, {0x0C09u, "en-au"}, {0x1009u, "en-ca"},
        {0x1409u, "en-nz"}, {0x1809u, "en-ie"}, {0x1C09u, "en-za"}, {0x4009u, "en-in"},
        {0x4409u, "en-my"}, {0x4809u, "en-sg"},
        /* Spanish */
        {0x040Au, "es-es"}, {0x080Au, "es-mx"}, {0x0C0Au, "es-es"}, {0x200Au, "es-ve"},
        {0x240Au, "es-co"}, {0x280Au, "es-pe"}, {0x2C0Au, "es-ar"}, {0x340Au, "es-cl"},
        {0x540Au, "es-us"}, {0x580Au, "es-419"},
        /* French, German, Italian, Dutch */
        {0x040Cu, "fr-fr"}, {0x080Cu, "fr-be"}, {0x0C0Cu, "fr-ca"}, {0x100Cu, "fr-ch"},
        {0x140Cu, "fr-lu"}, {0x180Cu, "fr-mc"},
        {0x0407u, "de-de"}, {0x0807u, "de-ch"}, {0x0C07u, "de-at"}, {0x1007u, "de-lu"}, {0x1407u, "de-li"},
        {0x0410u, "it-it"}, {0x0810u, "it-ch"},
        {0x0413u, "nl-nl"}, {0x0813u, "nl-be"},
        /* Croatian / Bosnian / Serbian (all share primary 0x1A) */
        {0x041Au, "hr-hr"}, {0x101Au, "hr-ba"},
        {0x081Au, "sr-latn-cs"}, {0x0C1Au, "sr-cyrl-cs"},
        {0x141Au, "bs-latn-ba"}, {0x201Au, "bs-cyrl-ba"}, {0x641Au, "bs-cyrl"}, {0x681Au, "bs-latn"}, {0x781Au, "bs"},
        {0x181Au, "sr-latn-ba"}, {0x1C1Au, "sr-cyrl-ba"},
        {0x241Au, "sr-latn-rs"}, {0x281Au, "sr-cyrl-rs"},
        {0x2C1Au, "sr-latn-me"}, {0x301Au, "sr-cyrl-me"},
        {0x6C1Au, "sr-cyrl"}, {0x701Au, "sr-latn"}, {0x7C1Au, "sr"},
        /* Multi-script and multi-language primary IDs */
        {0x042Cu, "az-latn-az"}, {0x082Cu, "az-cyrl-az"}, {0x742Cu, "az-cyrl"}, {0x782Cu, "az-latn"},
        {0x0443u, "uz-latn-uz"}, {0x0843u, "uz-cyrl-uz"}, {0x7843u, "uz-cyrl"}, {0x7C43u, "uz-latn"},
        {0x0450u, "mn-cyrl-mn"}, {0x0850u, "mn-mong-cn"}, {0x0C50u, "mn-mong-mn"},
        {0x7850u, "mn-cyrl"}, {0x7C50u, "mn-mong"},
        {0x045Du, "iu-cans-ca"}, {0x085Du, "iu-latn-ca"}, {0x785Du, "iu-cans"}, {0x7C5Du, "iu-latn"},
        {0x0414u, "nb-no"}, {0x0814u, "nn-no"}, {0x7814u, "nn"}, {0x7C14u, "nb"},
        {0x0446u, "pa-guru-in"}, {0x0846u, "pa-arab-pk"},
        {0x0459u, "sd-deva-in"}, {0x0859u, "sd-arab-pk"},
        /* Other multi-region languages */
        {0x041Du, "sv-se"}, {0x081Du, "sv-fi"},
        {0x0418u, "ro-ro"}, {0x0818u, "ro-md"},
        {0x0419u, "ru-ru"}, {0x0819u, "ru-md"},
        {0x043Eu, "ms-my"}, {0x083Eu, "ms-bn"},
        {0x0401u, "ar-sa"}, {0x0801u, "ar-iq"}, {0x0C01u, "ar-eg"}, {0x1001u, "ar-ly"},
        {0x1401u, "ar-dz"}, {0x1801u, "ar-ma"}, {0x1C01u, "ar-tn"}, {0x2001u, "ar-om"},
        {0x2401u, "ar-ye"}, {0x2801u, "ar-sy"}, {0x2C01u, "ar-jo"}, {0x3001u, "ar-lb"},
        {0x3401u, "ar-kw"}, {0x3801u, "ar-ae"}, {0x3C01u, "ar-bh"}, {0x4001u, "ar-qa"},
    };
    static const struct {
        uint8_t language;
        char tag[3];
    } k_tags[] = {{0x01u, "ar"}, {0x02u, "bg"}, {0x05u, "cs"}, {0x06u, "da"}, {0x07u, "de"}, {0x08u, "el"},
                  {0x09u, "en"}, {0x0Au, "es"}, {0x0Bu, "fi"}, {0x0Cu, "fr"}, {0x0Du, "he"}, {0x0Eu, "hu"},
                  {0x0Fu, "is"}, {0x10u, "it"}, {0x11u, "ja"}, {0x12u, "ko"}, {0x13u, "nl"}, {0x15u, "pl"},
                  {0x16u, "pt"}, {0x18u, "ro"}, {0x19u, "ru"}, {0x1Bu, "sk"}, {0x1Du, "sv"}, {0x1Eu, "th"},
                  {0x1Fu, "tr"}, {0x21u, "id"}, {0x22u, "uk"}, {0x23u, "be"}, {0x24u, "sl"}, {0x25u, "et"},
                  {0x26u, "lv"}, {0x27u, "lt"}, {0x29u, "fa"}, {0x2Au, "vi"}, {0x2Fu, "mk"}, {0x39u, "hi"},
                  {0x3Eu, "ms"}, {0x3Fu, "kk"}};
    size_t i;
    for (i = 0u; i < sizeof(k_lcids) / sizeof(k_lcids[0]); ++i) {
        if (k_lcids[i].lcid == lcid) return k_lcids[i].tag;
    }
    for (i = 0u; i < sizeof(k_tags) / sizeof(k_tags[0]); ++i) {
        if (k_tags[i].language == (lcid & 0x3FFu)) return k_tags[i].tag;
    }
    return "";
}

static uint16_t fl_u16_(const uint8_t *p) { return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]); }

static const char *fl_record_lang_(const uint8_t *tbl, unsigned int len, uint32_t count, uint32_t strings,
                                   uint16_t lang_id, char *buf, size_t buf_cap)
{
    if (lang_id < 0x8000u) return fl_language_of_(lang_id);
    if (fl_u16_(tbl) == 1u) {
        uint32_t tag_off = 6u + count * 12u;
        if (tag_off + 2u <= len) {
            uint32_t tag_count = fl_u16_(tbl + tag_off);
            uint32_t idx = (uint32_t)(lang_id - 0x8000u);
            if (idx < tag_count && tag_off + 2u + (idx + 1u) * 4u <= len) {
                const uint8_t *tr = tbl + tag_off + 2u + idx * 4u;
                uint32_t tbytes = fl_u16_(tr), tat = strings + fl_u16_(tr + 2u);
                if (tbytes > 0u && tat + tbytes <= len &&
                    lnv_text_utf16be_to_utf8_(tbl + tat, tbytes, buf, buf_cap)) {
                    return buf;
                }
            }
        }
    }
    return "";
}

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
            char tag_buf[64];
            int score;
            if (fl_u16_(rec) != 3u || (encoding != 1u && encoding != 10u) || (name_id != 1u && name_id != 16u)) continue;
            if (bytes == 0u || at + bytes > len) continue;
            score = lnv_text_lang_score_(fl_record_lang_(tbl, len, count, strings, fl_u16_(rec + 4u), tag_buf, sizeof(tag_buf)),
                                         lang);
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
