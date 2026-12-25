/*
 * Lunivect Text - platform font discovery stub for platforms without a native text backend.
 * Application fonts still work in full.
 * SPDX-License-Identifier: MIT
 */
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(__linux__) && !defined(__ANDROID__)

#include "text_internal.h"

#include <stdio.h>

struct LnvTextPlat_ {
    int unused;
};

LnvResult lnv_text_plat_create_(const LnvAllocator *alloc, char *out_default_lang, size_t lang_cap,
                                LnvTextPlat_ **out_plat)
{
    (void)alloc;
    if (out_default_lang != NULL && lang_cap > 0u) {
        (void)snprintf(out_default_lang, lang_cap, "en");
    }
    *out_plat = NULL;
    return LNV_OK;
}

void lnv_text_plat_destroy_(LnvTextPlat_ *plat, const LnvAllocator *alloc)
{
    (void)plat;
    (void)alloc;
}

LnvResult lnv_text_plat_list_families_(LnvTextPlat_ *plat, const char *lang, LnvFontFamilyList *list)
{
    (void)plat; (void)lang; (void)list;
    return LNV_OK;
}

void lnv_text_plat_trim_files_(LnvTextPlat_ *plat, LnvTextEngine *engine)
{
    (void)plat;
    (void)engine;
}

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

#endif
