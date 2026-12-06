/*
 * Lunivect Text - Linux platform backend (fontconfig discovery & fallback, ADR-0005).
 * SPDX-License-Identifier: MIT
 */
#if defined(__linux__) && !defined(__ANDROID__)

#include "text_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(LNV_TEXT_HAS_FONTCONFIG)
#  include <fontconfig/fontconfig.h>
#endif

#if defined(LNV_TEXT_HAS_FONTCONFIG)

typedef struct FcCachedFile_ {
    uint64_t path_hash;
    LnvTextBlob_ *blob;
} FcCachedFile_;

struct LnvTextPlat_ {
    FcConfig *cfg;
    LnvMutex lock;
    FcCachedFile_ *files;
    uint32_t file_count;
    uint32_t file_cap;
};

static int fc_ascii_icmp(const char *a, const char *b)
{
    if (a == NULL) a = "";
    if (b == NULL) b = "";
    while (*a && *b) {
        int ca = tolower((unsigned char)*a++);
        int cb = tolower((unsigned char)*b++);
        if (ca != cb) return ca - cb;
    }
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

static int css_weight_to_fc(uint16_t w)
{
    if (w == 0u) return FC_WEIGHT_REGULAR;
    if (w <= 150u) return FC_WEIGHT_THIN;
    if (w <= 250u) return FC_WEIGHT_EXTRALIGHT;
    if (w <= 350u) return FC_WEIGHT_LIGHT;
    if (w <= 450u) return FC_WEIGHT_REGULAR;
    if (w <= 550u) return FC_WEIGHT_MEDIUM;
    if (w <= 650u) return FC_WEIGHT_SEMIBOLD;
    if (w <= 750u) return FC_WEIGHT_BOLD;
    if (w <= 850u) return FC_WEIGHT_EXTRABOLD;
    return FC_WEIGHT_BLACK;
}

static int css_style_to_fc(LnvFontStyle st)
{
    if (st == LNV_FONT_STYLE_ITALIC) return FC_SLANT_ITALIC;
    if (st == LNV_FONT_STYLE_OBLIQUE) return FC_SLANT_OBLIQUE;
    return FC_SLANT_ROMAN;
}

static int css_stretch_to_fc(float pct)
{
    if (pct <= 0.0f) return FC_WIDTH_NORMAL;
    if (pct <= 56.25f) return FC_WIDTH_ULTRACONDENSED;
    if (pct <= 68.75f) return FC_WIDTH_EXTRACONDENSED;
    if (pct <= 81.25f) return FC_WIDTH_CONDENSED;
    if (pct <= 93.75f) return FC_WIDTH_SEMICONDENSED;
    if (pct <= 106.25f) return FC_WIDTH_NORMAL;
    if (pct <= 118.75f) return FC_WIDTH_SEMIEXPANDED;
    if (pct <= 137.5f) return FC_WIDTH_EXPANDED;
    if (pct <= 175.0f) return FC_WIDTH_EXTRAEXPANDED;
    return FC_WIDTH_ULTRAEXPANDED;
}

static const char *normalize_fc_lang(const char *lang)
{
    if (lang == NULL || lang[0] == '\0') return "en";
    if (fc_ascii_icmp(lang, "zh-Hans") == 0 || strncmp(lang, "zh-Hans-", 8) == 0 ||
        strncmp(lang, "zh-hans-", 8) == 0) {
        return "zh-cn";
    }
    if (fc_ascii_icmp(lang, "zh-Hant") == 0 || strncmp(lang, "zh-Hant-", 8) == 0 ||
        strncmp(lang, "zh-hant-", 8) == 0) {
        return "zh-tw";
    }
    return lang;
}

static bool fc_load_matched(LnvTextPlat_ *plat, const LnvAllocator *alloc, FcPattern *match,
                            LnvTextBlob_ **out_blob, uint32_t *out_face_index, char *out_family, size_t family_cap)
{
    FcChar8 *file_str = NULL;
    FcChar8 *fam_str = NULL;
    int idx = 0;
    uint64_t h;
    LnvTextBlob_ *blob = NULL;
    uint32_t i;

    *out_blob = NULL;
    *out_face_index = 0u;
    if (out_family != NULL && family_cap > 0u) out_family[0] = '\0';

    if (match == NULL) return false;
    if (FcPatternGetString(match, FC_FILE, 0, &file_str) != FcResultMatch || file_str == NULL) {
        return false;
    }
    (void)FcPatternGetInteger(match, FC_INDEX, 0, &idx);
    if (idx < 0) idx = 0;
    if (out_family != NULL && family_cap > 0u &&
        FcPatternGetString(match, FC_FAMILY, 0, &fam_str) == FcResultMatch && fam_str != NULL) {
        (void)snprintf(out_family, family_cap, "%s", (const char *)fam_str);
    }

    h = lnv_hash_bytes(file_str, strlen((const char *)file_str), 0x464346494C453031ull);
    for (i = 0u; i < plat->file_count; ++i) {
        if (plat->files[i].path_hash == h) {
            blob = plat->files[i].blob;
            lnv_text_blob_retain_(blob);
            break;
        }
    }
    if (blob == NULL) {
        if (lnv_text_blob_from_file_(alloc, (const char *)file_str, &blob) != LNV_OK) {
            return false;
        }
        if (plat->file_count == plat->file_cap) {
            uint32_t nc = plat->file_cap == 0u ? 32u : plat->file_cap * 2u;
            size_t ob = (size_t)plat->file_cap * sizeof(FcCachedFile_);
            size_t nb = (size_t)nc * sizeof(FcCachedFile_);
            FcCachedFile_ *na = (FcCachedFile_ *)lnv_alloc(alloc, nb, LNV_TEXT_ALIGNOF(FcCachedFile_));
            if (na != NULL) {
                if (plat->files != NULL) {
                    memcpy(na, plat->files, ob);
                    lnv_free(alloc, plat->files, ob, LNV_TEXT_ALIGNOF(FcCachedFile_));
                }
                plat->files = na;
                plat->file_cap = nc;
            }
        }
        if (plat->file_count < plat->file_cap) {
            lnv_text_blob_retain_(blob);
            plat->files[plat->file_count].path_hash = h;
            plat->files[plat->file_count].blob = blob;
            plat->file_count++;
        }
    }
    *out_blob = blob;
    *out_face_index = (uint32_t)idx;
    return true;
}

LnvResult lnv_text_plat_create_(const LnvAllocator *alloc, char *out_default_lang, size_t lang_cap,
                                LnvTextPlat_ **out_plat)
{
    LnvTextPlat_ *p;
    LnvResult mr;
    const char *env_lang;

    *out_plat = NULL;
    if (out_default_lang != NULL && lang_cap > 0u) {
        out_default_lang[0] = '\0';
        env_lang = getenv("LC_ALL");
        if (env_lang == NULL || env_lang[0] == '\0') env_lang = getenv("LC_MESSAGES");
        if (env_lang == NULL || env_lang[0] == '\0') env_lang = getenv("LANG");
        if (env_lang != NULL && env_lang[0] != '\0' && strcmp(env_lang, "C") != 0 && strcmp(env_lang, "POSIX") != 0) {
            size_t k = 0u;
            while (env_lang[k] != '\0' && env_lang[k] != '.' && env_lang[k] != '@' && k + 1u < lang_cap) {
                out_default_lang[k] = (env_lang[k] == '_') ? '-' : env_lang[k];
                ++k;
            }
            out_default_lang[k] = '\0';
        }
    }

    p = (LnvTextPlat_ *)lnv_text_alloc_zero_(alloc, sizeof(LnvTextPlat_), LNV_TEXT_ALIGNOF(LnvTextPlat_));
    if (p == NULL) return LNV_ERR_OUT_OF_MEMORY;
    mr = lnv_mutex_init(&p->lock);
    if (mr != LNV_OK) {
        lnv_free(alloc, p, sizeof(LnvTextPlat_), LNV_TEXT_ALIGNOF(LnvTextPlat_));
        return mr;
    }
    p->cfg = FcInitLoadConfigAndFonts();
    *out_plat = p;
    return LNV_OK;
}

void lnv_text_plat_destroy_(LnvTextPlat_ *plat, const LnvAllocator *alloc)
{
    uint32_t i;
    if (plat == NULL) return;
    for (i = 0u; i < plat->file_count; ++i) {
        lnv_text_blob_release_(plat->files[i].blob);
    }
    if (plat->files != NULL) {
        lnv_free(alloc, plat->files, (size_t)plat->file_cap * sizeof(FcCachedFile_), LNV_TEXT_ALIGNOF(FcCachedFile_));
    }
    if (plat->cfg != NULL) {
        FcConfigDestroy(plat->cfg);
    }
    lnv_mutex_destroy(&plat->lock);
    lnv_free(alloc, plat, sizeof(LnvTextPlat_), LNV_TEXT_ALIGNOF(LnvTextPlat_));
}

bool lnv_text_plat_match_family_(LnvTextPlat_ *plat, const LnvAllocator *alloc, const char *family, uint16_t weight,
                                 LnvFontStyle style, float stretch, const char *lang, LnvTextBlob_ **out_blob,
                                 uint32_t *out_face_index, char *out_family, size_t family_cap)
{
    FcPattern *pat, *match;
    FcResult fres = FcResultNoMatch;
    const char *fc_fam;
    bool ok = false;

    if (plat == NULL || plat->cfg == NULL || family == NULL || family[0] == '\0') return false;
    fc_fam = (fc_ascii_icmp(family, "system-ui") == 0) ? "sans-serif" : family;

    lnv_mutex_lock(&plat->lock);
    pat = FcPatternCreate();
    if (pat != NULL) {
        bool is_emoji = fc_ascii_icmp(family, "emoji") == 0;
        FcPatternAddString(pat, FC_FAMILY, (const FcChar8 *)fc_fam);
        FcPatternAddInteger(pat, FC_WEIGHT, css_weight_to_fc(weight));
        FcPatternAddInteger(pat, FC_SLANT, css_style_to_fc(style));
        FcPatternAddInteger(pat, FC_WIDTH, css_stretch_to_fc(stretch));
        if (is_emoji) {
            /* RFC-0008 §4: system Emoji font on Linux is color=true and lang=und-zsye. */
            FcPatternAddBool(pat, FC_COLOR, FcTrue);
            FcPatternAddString(pat, FC_LANG, (const FcChar8 *)"und-zsye");
        } else {
            FcPatternAddString(pat, FC_LANG, (const FcChar8 *)normalize_fc_lang(lang));
        }
        FcConfigSubstitute(plat->cfg, pat, FcMatchPattern);
        FcDefaultSubstitute(pat);
        match = FcFontMatch(plat->cfg, pat, &fres);
        if (match != NULL) {
            /* For non-generic families, verify the matched family actually matches the requested name. */
            bool is_gen = fc_ascii_icmp(family, "system-ui") == 0 || fc_ascii_icmp(family, "sans-serif") == 0 ||
                          fc_ascii_icmp(family, "serif") == 0 || fc_ascii_icmp(family, "monospace") == 0 ||
                          fc_ascii_icmp(family, "emoji") == 0;
            bool accept = is_gen;
            if (!is_gen) {
                FcChar8 *mf = NULL;
                if (FcPatternGetString(match, FC_FAMILY, 0, &mf) == FcResultMatch && mf != NULL &&
                    fc_ascii_icmp((const char *)mf, family) == 0) {
                    accept = true;
                }
            }
            if (accept) {
                ok = fc_load_matched(plat, alloc, match, out_blob, out_face_index, out_family, family_cap);
            }
            FcPatternDestroy(match);
        }
        FcPatternDestroy(pat);
    }
    lnv_mutex_unlock(&plat->lock);
    return ok;
}

bool lnv_text_plat_fallback_cluster_(LnvTextPlat_ *plat, const LnvAllocator *alloc, const uint32_t *codepoints,
                                     uint32_t cp_count, const char *base_family, uint16_t weight, LnvFontStyle style,
                                     float stretch, const char *lang, bool prefer_monochrome, LnvTextBlob_ **out_blob,
                                     uint32_t *out_face_index, char *out_family, size_t family_cap)
{
    FcPattern *pat, *match;
    FcCharSet *cs;
    FcResult fres = FcResultNoMatch;
    uint32_t i;
    bool ok = false;

    if (plat == NULL || plat->cfg == NULL || codepoints == NULL || cp_count == 0u) return false;

    lnv_mutex_lock(&plat->lock);
    pat = FcPatternCreate();
    cs = FcCharSetCreate();
    if (pat != NULL && cs != NULL) {
        for (i = 0u; i < cp_count; ++i) {
            uint32_t cp = codepoints[i];
            if (cp == 0x200Du || cp == 0x200Cu || cp == 0xFE0Eu || cp == 0xFE0Fu) continue;
            (void)FcCharSetAddChar(cs, (FcChar32)cp);
        }
        if (base_family != NULL && base_family[0] != '\0') {
            const char *fc_fam = (fc_ascii_icmp(base_family, "system-ui") == 0) ? "sans-serif" : base_family;
            FcPatternAddString(pat, FC_FAMILY, (const FcChar8 *)fc_fam);
        }
        if (prefer_monochrome) {
            FcPatternAddBool(pat, FC_COLOR, FcFalse);
        }
        FcPatternAddCharSet(pat, FC_CHARSET, cs);
        FcPatternAddInteger(pat, FC_WEIGHT, css_weight_to_fc(weight));
        FcPatternAddInteger(pat, FC_SLANT, css_style_to_fc(style));
        FcPatternAddInteger(pat, FC_WIDTH, css_stretch_to_fc(stretch));
        FcPatternAddString(pat, FC_LANG, (const FcChar8 *)normalize_fc_lang(lang));
        FcConfigSubstitute(plat->cfg, pat, FcMatchPattern);
        FcDefaultSubstitute(pat);
        match = FcFontMatch(plat->cfg, pat, &fres);
        if (match != NULL) {
            ok = fc_load_matched(plat, alloc, match, out_blob, out_face_index, out_family, family_cap);
            FcPatternDestroy(match);
        }
    }
    if (cs != NULL) FcCharSetDestroy(cs);
    if (pat != NULL) FcPatternDestroy(pat);
    lnv_mutex_unlock(&plat->lock);
    return ok;
}

bool lnv_text_plat_sa_line_breaks_(LnvTextPlat_ *plat, const uint32_t *codepoints, uint32_t cp_count,
                                   const char *lang, uint8_t *out_breaks)
{
    (void)plat;
    (void)codepoints;
    (void)cp_count;
    (void)lang;
    (void)out_breaks;
    /* Linux has no standard SA-script word breaker (ADR-0005 decision 7, KI-034). */
    return false;
}

#else /* !LNV_TEXT_HAS_FONTCONFIG */

struct LnvTextPlat_ { int unused; };

LnvResult lnv_text_plat_create_(const LnvAllocator *alloc, char *out_default_lang, size_t lang_cap,
                                LnvTextPlat_ **out_plat)
{
    (void)alloc;
    if (out_default_lang != NULL && lang_cap > 0u) (void)snprintf(out_default_lang, lang_cap, "en");
    *out_plat = NULL;
    return LNV_OK;
}

void lnv_text_plat_destroy_(LnvTextPlat_ *plat, const LnvAllocator *alloc) { (void)plat; (void)alloc; }

bool lnv_text_plat_match_family_(LnvTextPlat_ *plat, const LnvAllocator *alloc, const char *family, uint16_t weight,
                                 LnvFontStyle style, float stretch, const char *lang, LnvTextBlob_ **out_blob,
                                 uint32_t *out_face_index, char *out_family, size_t family_cap)
{
    (void)plat; (void)alloc; (void)family; (void)weight; (void)style; (void)stretch; (void)lang;
    (void)out_blob; (void)out_face_index; (void)out_family; (void)family_cap;
    return false;
}

bool lnv_text_plat_fallback_cluster_(LnvTextPlat_ *plat, const LnvAllocator *alloc, const uint32_t *codepoints,
                                     uint32_t cp_count, const char *base_family, uint16_t weight, LnvFontStyle style,
                                     float stretch, const char *lang, bool prefer_monochrome, LnvTextBlob_ **out_blob,
                                     uint32_t *out_face_index, char *out_family, size_t family_cap)
{
    (void)plat; (void)alloc; (void)codepoints; (void)cp_count; (void)base_family; (void)weight; (void)style;
    (void)stretch; (void)lang; (void)prefer_monochrome; (void)out_blob; (void)out_face_index; (void)out_family;
    (void)family_cap;
    return false;
}

bool lnv_text_plat_sa_line_breaks_(LnvTextPlat_ *plat, const uint32_t *codepoints, uint32_t cp_count,
                                   const char *lang, uint8_t *out_breaks)
{
    (void)plat; (void)codepoints; (void)cp_count; (void)lang; (void)out_breaks;
    return false;
}

#endif /* LNV_TEXT_HAS_FONTCONFIG */

#endif /* __linux__ && !__ANDROID__ */
