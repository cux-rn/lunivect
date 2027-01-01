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

struct LnvTextPlat_ {
    FcConfig *cfg;
    LnvMutex lock;
    LnvTextCachedFile_ *files;
    uint32_t file_count;
    uint32_t file_cap;
    LnvTextPlatFileLoaderFn_ file_loader_override;
    void *file_loader_user;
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

/* The family name of `font` for a reader of `lang`, or NULL. Fontconfig puts the names in the language of the user first, so
 * the first one is not always the same. */
static const char *fc_family_for_(FcPattern *font, const char *lang)
{
    FcChar8 *tag = NULL, *name = NULL;
    const char *found = NULL;
    int i, best = 0;
    for (i = 0; FcPatternGetString(font, FC_FAMILYLANG, i, &tag) == FcResultMatch && tag != NULL; ++i) {
        int score = lnv_text_lang_score_((const char *)tag, lang);
        if (score > best && FcPatternGetString(font, FC_FAMILY, i, &name) == FcResultMatch && name != NULL) {
            best = score;
            found = (const char *)name;
        }
    }
    return found;
}

/* What a family is called in a document: its name in English, or the first one. */
static const char *fc_family_name_(FcPattern *font)
{
    const char *name = fc_family_for_(font, "en");
    FcChar8 *first = NULL;
    if (name != NULL) return name;
    return FcPatternGetString(font, FC_FAMILY, 0, &first) == FcResultMatch ? (const char *)first : NULL;
}

typedef struct FcPendingLoad_ {
    bool need_load;
    bool hit_cache;
    uint64_t path_hash;
    uint32_t face_index;
    LnvTextBlob_ *blob;
    char stack_path[4096];
    char *heap_path;
    size_t heap_path_size;
    const char *path_ptr;
    LnvTextPlatFileLoaderFn_ loader_fn;
    void *loader_user;
} FcPendingLoad_;

/* Must be called with plat->lock held. Performs NO file I/O (KI-117). */
static void fc_prepare_match_locked_(LnvTextPlat_ *plat, const LnvAllocator *alloc, FcPattern *match,
                                     char *out_family, size_t family_cap, FcPendingLoad_ *out_plan)
{
    FcChar8 *file_str = NULL;
    const char *fam_str;
    int idx = 0;
    size_t path_len;
    uint64_t h;
    uint32_t i;

    memset(out_plan, 0, sizeof(*out_plan));
    if (out_family != NULL && family_cap > 0u) out_family[0] = '\0';
    if (match == NULL) return;
    if (FcPatternGetString(match, FC_FILE, 0, &file_str) != FcResultMatch || file_str == NULL) {
        return;
    }
    (void)FcPatternGetInteger(match, FC_INDEX, 0, &idx);
    if (idx < 0) idx = 0;
    fam_str = fc_family_name_(match);
    if (out_family != NULL && family_cap > 0u && fam_str != NULL) {
        (void)snprintf(out_family, family_cap, "%s", fam_str);
    }

    path_len = strlen((const char *)file_str);
    h = lnv_hash_bytes(file_str, path_len, 0x464346494C453031ull);
    out_plan->path_hash = h;
    out_plan->face_index = (uint32_t)idx;

    for (i = 0u; i < plat->file_count; ++i) {
        if (plat->files[i].path_hash == h) {
            out_plan->blob = plat->files[i].blob;
            lnv_text_blob_retain_(out_plan->blob);
            out_plan->hit_cache = true;
            return;
        }
    }

    if (path_len + 1u <= sizeof(out_plan->stack_path)) {
        memcpy(out_plan->stack_path, file_str, path_len + 1u);
        out_plan->path_ptr = out_plan->stack_path;
    } else {
        out_plan->heap_path = (char *)lnv_alloc(alloc, path_len + 1u, 1u);
        if (out_plan->heap_path == NULL) return;
        memcpy(out_plan->heap_path, file_str, path_len + 1u);
        out_plan->heap_path_size = path_len + 1u;
        out_plan->path_ptr = out_plan->heap_path;
    }
    out_plan->loader_fn = plat->file_loader_override;
    out_plan->loader_user = plat->file_loader_user;
    out_plan->need_load = true;
}

/* Must be called with plat->lock NOT held. Reads the font file outside the mutex and inserts into
 * the cache under a short critical section, discarding our duplicate blob if another thread won (KI-117). */
static bool fc_finish_load_unlocked_(LnvTextPlat_ *plat, const LnvAllocator *alloc, FcPendingLoad_ *plan,
                                     LnvTextBlob_ **out_blob, uint32_t *out_face_index)
{
    LnvTextBlob_ *loaded = NULL;
    LnvTextBlob_ *winner = NULL;
    LnvResult lr;
    uint32_t i;

    *out_blob = NULL;
    *out_face_index = 0u;

    if (plan->hit_cache) {
        *out_blob = plan->blob;
        *out_face_index = plan->face_index;
        return true;
    }
    if (!plan->need_load || plan->path_ptr == NULL) {
        return false;
    }

    if (plan->loader_fn != NULL) {
        lr = plan->loader_fn(alloc, plan->path_ptr, &loaded, plan->loader_user);
    } else {
        lr = lnv_text_blob_map_or_read_file_(alloc, plan->path_ptr, &loaded);
    }
    if (plan->heap_path != NULL) {
        lnv_free(alloc, plan->heap_path, plan->heap_path_size, 1u);
        plan->heap_path = NULL;
        plan->heap_path_size = 0u;
    }
    if (lr != LNV_OK || loaded == NULL) {
        return false;
    }

    lnv_mutex_lock(&plat->lock);
    for (i = 0u; i < plat->file_count; ++i) {
        if (plat->files[i].path_hash == plan->path_hash) {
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
                    if (plat->files != NULL) {
                        memcpy(na, plat->files, ob);
                        lnv_free(alloc, plat->files, ob, LNV_TEXT_ALIGNOF(LnvTextCachedFile_));
                    }
                    plat->files = na;
                    plat->file_cap = nc;
                }
            }
        }
        if (plat->file_count < plat->file_cap) {
            lnv_text_blob_retain_(loaded);
            plat->files[plat->file_count].path_hash = plan->path_hash;
            plat->files[plat->file_count].blob = loaded;
            plat->file_count++;
        }
        winner = loaded;
        loaded = NULL;
    }
    lnv_mutex_unlock(&plat->lock);

    /* Release losing duplicate blob outside plat->lock. */
    if (loaded != NULL) {
        lnv_text_blob_release_(loaded);
    }

    *out_blob = winner;
    *out_face_index = plan->face_index;
    return true;
}

void lnv_text_plat_set_file_loader_for_test_(LnvTextPlat_ *plat, LnvTextPlatFileLoaderFn_ fn, void *user)
{
    if (plat == NULL) return;
    lnv_mutex_lock(&plat->lock);
    plat->file_loader_override = fn;
    plat->file_loader_user = user;
    lnv_mutex_unlock(&plat->lock);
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
        lnv_free(alloc, plat->files, (size_t)plat->file_cap * sizeof(LnvTextCachedFile_), LNV_TEXT_ALIGNOF(LnvTextCachedFile_));
    }
    if (plat->cfg != NULL) {
        FcConfigDestroy(plat->cfg);
    }
    lnv_mutex_destroy(&plat->lock);
    lnv_free(alloc, plat, sizeof(LnvTextPlat_), LNV_TEXT_ALIGNOF(LnvTextPlat_));
}

static LnvResult fc_list_one_(FcPattern *font, const char *lang, LnvFontFamilyList *list)
{
    FcChar8 *format = NULL;
    const char *name;
    /* The others (Type 1, bitmaps) the engine cannot read. */
    if (FcPatternGetString(font, FC_FONTFORMAT, 0, &format) != FcResultMatch || format == NULL ||
        (strcmp((const char *)format, "TrueType") != 0 && strcmp((const char *)format, "CFF") != 0)) {
        return LNV_OK;
    }
    name = fc_family_name_(font);
    return name != NULL ? lnv_text_family_list_add_(list, name, fc_family_for_(font, lang), 0u) : LNV_OK;
}

LnvResult lnv_text_plat_list_families_(LnvTextPlat_ *plat, const char *lang, LnvFontFamilyList *list)
{
    FcPattern *pat;
    FcObjectSet *wanted;
    FcFontSet *fonts = NULL;
    LnvResult r = LNV_OK;
    int i;

    if (plat == NULL || plat->cfg == NULL) return LNV_ERR_IO;
    lnv_mutex_lock(&plat->lock);
    pat = FcPatternCreate();
    wanted = FcObjectSetBuild(FC_FAMILY, FC_FAMILYLANG, FC_FONTFORMAT, (char *)NULL);
    if (pat != NULL && wanted != NULL) fonts = FcFontList(plat->cfg, pat, wanted);
    if (fonts == NULL) r = LNV_ERR_OUT_OF_MEMORY;
    for (i = 0; r == LNV_OK && i < fonts->nfont; ++i) r = fc_list_one_(fonts->fonts[i], lang, list);
    if (fonts != NULL) FcFontSetDestroy(fonts);
    if (wanted != NULL) FcObjectSetDestroy(wanted);
    if (pat != NULL) FcPatternDestroy(pat);
    lnv_mutex_unlock(&plat->lock);
    return r;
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
    FcPattern *pat, *match;
    FcResult fres = FcResultNoMatch;
    const char *fc_fam;
    FcPendingLoad_ plan;

    *out_blob = NULL;
    *out_face_index = 0u;
    if (out_family != NULL && family_cap > 0u) out_family[0] = '\0';
    if (plat == NULL || plat->cfg == NULL || family == NULL || family[0] == '\0') return false;
    fc_fam = (fc_ascii_icmp(family, "system-ui") == 0) ? "sans-serif" : family;
    memset(&plan, 0, sizeof(plan));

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
            FcChar8 *mf = NULL;
            int k;
            /* Any of its names: which one is the first depends on the language of the user (KI-2120). */
            for (k = 0; !accept && FcPatternGetString(match, FC_FAMILY, k, &mf) == FcResultMatch && mf != NULL; ++k) {
                accept = fc_ascii_icmp((const char *)mf, family) == 0;
            }
            if (accept) {
                fc_prepare_match_locked_(plat, alloc, match, out_family, family_cap, &plan);
            }
            FcPatternDestroy(match);
        }
        FcPatternDestroy(pat);
    }
    lnv_mutex_unlock(&plat->lock);
    return fc_finish_load_unlocked_(plat, alloc, &plan, out_blob, out_face_index);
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
    FcPendingLoad_ plan;

    *out_blob = NULL;
    *out_face_index = 0u;
    if (out_family != NULL && family_cap > 0u) out_family[0] = '\0';
    if (plat == NULL || plat->cfg == NULL || codepoints == NULL || cp_count == 0u) return false;
    memset(&plan, 0, sizeof(plan));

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
            fc_prepare_match_locked_(plat, alloc, match, out_family, family_cap, &plan);
            FcPatternDestroy(match);
        }
    }
    if (cs != NULL) FcCharSetDestroy(cs);
    if (pat != NULL) FcPatternDestroy(pat);
    lnv_mutex_unlock(&plat->lock);
    return fc_finish_load_unlocked_(plat, alloc, &plan, out_blob, out_face_index);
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

LnvResult lnv_text_plat_list_families_(LnvTextPlat_ *plat, const char *lang, LnvFontFamilyList *list)
{
    (void)plat; (void)lang; (void)list;
    return LNV_OK;
}

void lnv_text_plat_trim_files_(LnvTextPlat_ *plat, LnvTextEngine *engine) { (void)plat; (void)engine; }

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

void lnv_text_plat_set_file_loader_for_test_(LnvTextPlat_ *plat, LnvTextPlatFileLoaderFn_ fn, void *user)
{
    (void)plat; (void)fn; (void)user;
}

#endif /* LNV_TEXT_HAS_FONTCONFIG */

#endif /* __linux__ && !__ANDROID__ */
