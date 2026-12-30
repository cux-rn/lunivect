/*
 * Lunivect Text - macOS platform backend: Core Text system font discovery, language-aware
 * multi-script fallback (KI-048), and CFStringTokenizer SA-script word-level line breaking
 * (KI-034, ADR-0005, RFC-0008). Pure C17/C++17 using CoreText & CoreFoundation C APIs.
 * SPDX-License-Identifier: MIT
 */
#if defined(__APPLE__)

#include "text_internal.h"

#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <CoreText/CoreText.h>
#include <TargetConditionals.h>

#include <ctype.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A font of the system that has been handed out, for what only Core Text can draw. The blob of its file may go and come again. */
typedef struct CtFont_ {
    uint64_t content_hash;
    uint32_t face_index;
    CTFontRef font;
} CtFont_;

enum { CT_DRAWN_ = 8 };

struct LnvTextPlat_ {
    const LnvAllocator *alloc;
    LnvMutex lock;
    LnvTextCachedFile_ *files;
    uint32_t file_count;
    uint32_t file_cap;
    CtFont_ *fonts;
    uint32_t font_count;
    uint32_t font_cap;
    /* Owner thread only: the ones that glyphs were drawn with last, with their variations, at CT_UNITS_ points. */
    struct {
        uint32_t face_id;
        CTFontRef font;
    } drawn[CT_DRAWN_];
};

#define CT_UNITS_ 1000.0

enum { CT_PATH_MAX_ = 4096 };

static int ct_ascii_icmp_(const char *a, const char *b)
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

static CGFloat ct_css_weight_to_trait_(uint16_t w)
{
    if (w == 0u) return (CGFloat)0.0;
    if (w <= 150u) return (CGFloat)-0.8;
    if (w <= 250u) return (CGFloat)-0.6;
    if (w <= 350u) return (CGFloat)-0.4;
    if (w <= 450u) return (CGFloat)0.0;
    if (w <= 550u) return (CGFloat)0.23;
    if (w <= 650u) return (CGFloat)0.3;
    if (w <= 750u) return (CGFloat)0.4;
    if (w <= 850u) return (CGFloat)0.56;
    return (CGFloat)0.62;
}

static CGFloat ct_css_stretch_to_trait_(float pct)
{
    float v;
    if (pct <= 0.0f) return (CGFloat)0.0;
    v = (pct - 100.0f) / 100.0f;
    if (v < -0.5f) v = -0.5f;
    if (v > 0.5f) v = 0.5f;
    return (CGFloat)v;
}

static CTFontSymbolicTraits ct_desired_sym_traits_(uint16_t weight, LnvFontStyle style)
{
    CTFontSymbolicTraits sym = 0u;
    if (weight >= 650u) sym |= kCTFontTraitBold;
    if (style == LNV_FONT_STYLE_ITALIC || style == LNV_FONT_STYLE_OBLIQUE) sym |= kCTFontTraitItalic;
    return sym;
}

static CFStringRef ct_create_cf_string_(const char *utf8)
{
    if (utf8 == NULL || utf8[0] == '\0') return NULL;
    return CFStringCreateWithCString(kCFAllocatorDefault, utf8, kCFStringEncodingUTF8);
}

/* Resolve the exact TTC/OTC face index inside `blob` by matching the font's PostScript name
 * against OpenType `name` table ID 6 (via lnv_text_sfnt_extract_name_id_). Falls back to 0 for
 * single-face files or if no PostScript name matches. */
static uint32_t ct_resolve_face_index_(LnvTextBlob_ *blob, CTFontRef font)
{
    unsigned int face_count;
    CFStringRef ps_cf;
    char ps_want[256];
    unsigned int idx;

    if (blob == NULL || blob->hb_blob == NULL || font == NULL) return 0u;
    face_count = hb_face_count(blob->hb_blob);
    if (face_count <= 1u) return 0u;

    ps_cf = CTFontCopyPostScriptName(font);
    if (ps_cf == NULL) return 0u;
    ps_want[0] = '\0';
    if (!CFStringGetCString(ps_cf, ps_want, (CFIndex)sizeof(ps_want), kCFStringEncodingUTF8)) {
        CFRelease(ps_cf);
        return 0u;
    }
    CFRelease(ps_cf);
    if (ps_want[0] == '\0') return 0u;

    for (idx = 0u; idx < face_count; ++idx) {
        hb_face_t *hf = hb_face_create(blob->hb_blob, idx);
        if (hf != NULL) {
            hb_blob_t *b_name = hb_face_reference_table(hf, HB_TAG('n', 'a', 'm', 'e'));
            unsigned int tbl_len = 0u;
            const uint8_t *tbl = (const uint8_t *)hb_blob_get_data(b_name, &tbl_len);
            char ps_have[256];
            bool ok = lnv_text_sfnt_extract_name_id_(tbl, (uint32_t)tbl_len, 6u, ps_have, sizeof(ps_have));
            hb_blob_destroy(b_name);
            hb_face_destroy(hf);
            if (ok && strcmp(ps_have, ps_want) == 0) {
                return (uint32_t)idx;
            }
        }
    }
    return 0u;
}

/* So that lnv_text_plat_glyph_path_ finds it again. Without memory the font has no glyphs that only the system can draw. */
static void ct_remember_font_(LnvTextPlat_ *plat, const LnvAllocator *alloc, const LnvTextBlob_ *blob, uint32_t face_index, CTFontRef font)
{
    uint32_t i;
    lnv_mutex_lock(&plat->lock);
    for (i = 0u; i < plat->font_count; ++i) {
        if (plat->fonts[i].content_hash == blob->content_hash && plat->fonts[i].face_index == face_index) break;
    }
    if (i == plat->font_count && plat->font_count == plat->font_cap) {
        const uint32_t cap = plat->font_cap == 0u ? 16u : plat->font_cap * 2u;
        CtFont_ *more = (CtFont_ *)lnv_alloc(alloc, (size_t)cap * sizeof(CtFont_), LNV_TEXT_ALIGNOF(CtFont_));
        if (more != NULL) {
            if (plat->fonts != NULL) {
                memcpy(more, plat->fonts, (size_t)plat->font_count * sizeof(CtFont_));
                lnv_free(alloc, plat->fonts, (size_t)plat->font_cap * sizeof(CtFont_), LNV_TEXT_ALIGNOF(CtFont_));
            }
            plat->fonts = more;
            plat->font_cap = cap;
        }
    }
    if (i == plat->font_count && plat->font_count < plat->font_cap) {
        plat->fonts[i].content_hash = blob->content_hash;
        plat->fonts[i].face_index = face_index;
        plat->fonts[i].font = (CTFontRef)CFRetain(font);
        plat->font_count++;
    }
    lnv_mutex_unlock(&plat->lock);
}

/* Extract the backing font file blob, exact TTC face index, and family name from a CTFontRef. */
static bool ct_load_font_(LnvTextPlat_ *plat, const LnvAllocator *alloc, CTFontRef font,
                          LnvTextBlob_ **out_blob, uint32_t *out_face_index, char *out_family, size_t family_cap)
{
    CFURLRef url = NULL;
    char path_buf[CT_PATH_MAX_];
    uint64_t h;
    LnvTextBlob_ *blob = NULL;
    uint32_t i;

    *out_blob = NULL;
    *out_face_index = 0u;
    if (out_family != NULL && family_cap > 0u) out_family[0] = '\0';
    if (plat == NULL || font == NULL) return false;

    url = (CFURLRef)CTFontCopyAttribute(font, kCTFontURLAttribute);
    if (url == NULL) return false;
    path_buf[0] = '\0';
    if (!CFURLGetFileSystemRepresentation(url, true, (UInt8 *)path_buf, (CFIndex)sizeof(path_buf)) ||
        path_buf[0] == '\0') {
        CFRelease(url);
        return false;
    }
    CFRelease(url);

    if (out_family != NULL && family_cap > 0u) {
        CFStringRef fam_cf = CTFontCopyFamilyName(font);
        if (fam_cf != NULL) {
            (void)CFStringGetCString(fam_cf, out_family, (CFIndex)family_cap, kCFStringEncodingUTF8);
            CFRelease(fam_cf);
        }
    }

    h = lnv_hash_bytes(path_buf, strlen(path_buf), 0x435446494C453031ull);

    lnv_mutex_lock(&plat->lock);
    for (i = 0u; i < plat->file_count; ++i) {
        if (plat->files[i].path_hash == h) {
            blob = plat->files[i].blob;
            lnv_text_blob_retain_(blob);
            break;
        }
    }
    lnv_mutex_unlock(&plat->lock);

    if (blob == NULL) {
        /* What Apple ships is on a volume that cannot be written to. A font of the user may change while we run, so that is read. */
        const bool of_system = strncmp(path_buf, "/System/", 8u) == 0 || TARGET_OS_IPHONE != 0;
        if ((of_system ? lnv_text_blob_map_file_(alloc, path_buf, &blob) : lnv_text_blob_from_file_(alloc, path_buf, &blob)) != LNV_OK) {
            return false;
        }
        lnv_mutex_lock(&plat->lock);
        {
            bool exists = false;
            for (i = 0u; i < plat->file_count; ++i) {
                if (plat->files[i].path_hash == h) {
                    exists = true;
                    break;
                }
            }
            if (!exists) {
                if (plat->file_count == plat->file_cap) {
                    uint32_t nc = plat->file_cap == 0u ? 32u : plat->file_cap * 2u;
                    size_t ob = (size_t)plat->file_cap * sizeof(LnvTextCachedFile_);
                    size_t nb = (size_t)nc * sizeof(LnvTextCachedFile_);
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
                if (plat->file_count < plat->file_cap) {
                    lnv_text_blob_retain_(blob);
                    plat->files[plat->file_count].path_hash = h;
                    plat->files[plat->file_count].blob = blob;
                    plat->file_count++;
                }
            }
        }
        lnv_mutex_unlock(&plat->lock);
    }

    *out_face_index = ct_resolve_face_index_(blob, font);
    ct_remember_font_(plat, alloc, blob, *out_face_index, font);
    *out_blob = blob;
    return true;
}

static CTFontRef ct_create_named_font_(const char *family, uint16_t weight, LnvFontStyle style, float stretch,
                                       bool exact_family)
{
    CFStringRef fam_cf = ct_create_cf_string_(family);
    CGFloat w_val = ct_css_weight_to_trait_(weight);
    CGFloat s_val = ct_css_stretch_to_trait_(stretch);
    CGFloat sl_val = (style == LNV_FONT_STYLE_ITALIC || style == LNV_FONT_STYLE_OBLIQUE) ? (CGFloat)1.0 : (CGFloat)0.0;
    CFNumberRef num_w = NULL, num_s = NULL, num_sl = NULL;
    CFDictionaryRef traits = NULL;
    CFDictionaryRef attrs = NULL;
    CTFontDescriptorRef desc = NULL;
    CTFontDescriptorRef matched = NULL;
    CTFontRef font = NULL;

    if (fam_cf == NULL) return NULL;

    num_w = CFNumberCreate(kCFAllocatorDefault, kCFNumberCGFloatType, &w_val);
    num_s = CFNumberCreate(kCFAllocatorDefault, kCFNumberCGFloatType, &s_val);
    num_sl = CFNumberCreate(kCFAllocatorDefault, kCFNumberCGFloatType, &sl_val);
    if (num_w != NULL && num_s != NULL && num_sl != NULL) {
        const void *t_keys[3] = {kCTFontWeightTrait, kCTFontWidthTrait, kCTFontSlantTrait};
        const void *t_vals[3] = {num_w, num_s, num_sl};
        traits = CFDictionaryCreate(kCFAllocatorDefault, t_keys, t_vals, 3,
                                    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    }
    if (traits != NULL) {
        const void *a_keys[2] = {kCTFontFamilyNameAttribute, kCTFontTraitsAttribute};
        const void *a_vals[2] = {fam_cf, traits};
        attrs = CFDictionaryCreate(kCFAllocatorDefault, a_keys, a_vals, 2,
                                   &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    }
    if (attrs != NULL) {
        desc = CTFontDescriptorCreateWithAttributes(attrs);
    }
    if (desc != NULL) {
        if (exact_family) {
            const void *m_keys[1] = {kCTFontFamilyNameAttribute};
            CFSetRef mand = CFSetCreate(kCFAllocatorDefault, m_keys, 1, &kCFTypeSetCallBacks);
            if (mand != NULL) {
                matched = CTFontDescriptorCreateMatchingFontDescriptor(desc, mand);
                CFRelease(mand);
            }
        } else {
            matched = CTFontDescriptorCreateMatchingFontDescriptor(desc, NULL);
        }
        if (matched != NULL) {
            font = CTFontCreateWithFontDescriptor(matched, (CGFloat)16.0, NULL);
            /* Apply symbolic bold/italic if the descriptor trait weighting alone picked Regular. */
            if (font != NULL) {
                CTFontSymbolicTraits sym = ct_desired_sym_traits_(weight, style);
                if (sym != 0u) {
                    CTFontRef styled = CTFontCreateCopyWithSymbolicTraits(font, (CGFloat)16.0, NULL, sym, sym);
                    if (styled != NULL) {
                        CFRelease(font);
                        font = styled;
                    }
                }
            }
            CFRelease(matched);
        }
        CFRelease(desc);
    }
    if (attrs != NULL) CFRelease(attrs);
    if (traits != NULL) CFRelease(traits);
    if (num_w != NULL) CFRelease(num_w);
    if (num_s != NULL) CFRelease(num_s);
    if (num_sl != NULL) CFRelease(num_sl);
    CFRelease(fam_cf);
    return font;
}

/* Names that begin with a dot are the system's own, like the ".AppleSystemUIFont" that lnv_font_face_family says for system-ui. Core Text finds
 * nothing by them: it gives Times New Roman, and says so in the log. */
static bool ct_is_system_name_(const char *family)
{
    return family[0] == '.' || ct_ascii_icmp_(family, "system-ui") == 0;
}

static CTFontRef ct_create_system_ui_font_(uint16_t weight, LnvFontStyle style, const char *lang)
{
    CFStringRef lang_cf = ct_create_cf_string_(lang);
    CTFontRef ui = CTFontCreateUIFontForLanguage(kCTFontUIFontSystem, (CGFloat)16.0, lang_cf);
    if (lang_cf != NULL) CFRelease(lang_cf);
    if (ui != NULL) {
        CTFontSymbolicTraits sym = ct_desired_sym_traits_(weight, style);
        if (sym != 0u) {
            CTFontRef styled = CTFontCreateCopyWithSymbolicTraits(ui, (CGFloat)16.0, NULL, sym, sym);
            if (styled != NULL) {
                CFRelease(ui);
                ui = styled;
            }
        }
    }
    return ui;
}

static bool ct_try_family_list_(LnvTextPlat_ *plat, const LnvAllocator *alloc, const char *const *names,
                                size_t count, uint16_t weight, LnvFontStyle style, float stretch,
                                LnvTextBlob_ **out_blob, uint32_t *out_face_index, char *out_family,
                                size_t family_cap)
{
    size_t i;
    for (i = 0u; i < count; ++i) {
        CTFontRef f = ct_create_named_font_(names[i], weight, style, stretch, true);
        if (f != NULL) {
            bool ok = ct_load_font_(plat, alloc, f, out_blob, out_face_index, out_family, family_cap);
            CFRelease(f);
            if (ok) return true;
        }
    }
    return false;
}

static size_t ct_encode_utf16_(const uint32_t *codepoints, uint32_t cp_count, bool strip_vs,
                               UniChar *out_u16, size_t u16_cap, uint32_t *out_u16_to_cp)
{
    uint32_t i;
    size_t n = 0u;
    for (i = 0u; i < cp_count; ++i) {
        uint32_t cp = codepoints[i];
        if (strip_vs && (cp == 0xFE0Eu || cp == 0xFE0Fu)) continue;
        if (cp <= 0xFFFFu) {
            if (n + 1u > u16_cap) break;
            if (out_u16_to_cp != NULL) out_u16_to_cp[n] = i;
            out_u16[n++] = (UniChar)cp;
        } else if (cp <= 0x10FFFFu) {
            uint32_t u = cp - 0x10000u;
            if (n + 2u > u16_cap) break;
            if (out_u16_to_cp != NULL) {
                out_u16_to_cp[n] = i;
                out_u16_to_cp[n + 1u] = i;
            }
            out_u16[n++] = (UniChar)(0xD800u + (u >> 10));
            out_u16[n++] = (UniChar)(0xDC00u + (u & 0x3FFu));
        } else {
            if (n + 1u > u16_cap) break;
            if (out_u16_to_cp != NULL) out_u16_to_cp[n] = i;
            out_u16[n++] = (UniChar)0xFFFDu;
        }
    }
    return n;
}

static bool ct_font_covers_u16_(CTFontRef font, const UniChar *u16, size_t u16_len)
{
    CGGlyph glyphs[64];
    size_t check_n = u16_len < 64u ? u16_len : 64u;
    if (font == NULL || check_n == 0u) return false;
    return CTFontGetGlyphsForCharacters(font, u16, glyphs, (CFIndex)check_n);
}

LnvResult lnv_text_plat_create_(const LnvAllocator *alloc, char *out_default_lang, size_t lang_cap,
                                LnvTextPlat_ **out_plat)
{
    LnvTextPlat_ *p;
    LnvResult mr;

    *out_plat = NULL;
    if (out_default_lang != NULL && lang_cap > 0u) {
        CFArrayRef langs = CFLocaleCopyPreferredLanguages();
        out_default_lang[0] = '\0';
        if (langs != NULL) {
            if (CFArrayGetCount(langs) > 0) {
                CFStringRef first = (CFStringRef)CFArrayGetValueAtIndex(langs, 0);
                if (first != NULL && CFStringGetCString(first, out_default_lang, (CFIndex)lang_cap,
                                                        kCFStringEncodingUTF8)) {
                    size_t k;
                    for (k = 0u; out_default_lang[k] != '\0'; ++k) {
                        if (out_default_lang[k] == '_') out_default_lang[k] = '-';
                    }
                }
            }
            CFRelease(langs);
        }
        if (out_default_lang[0] == '\0') {
            (void)snprintf(out_default_lang, lang_cap, "en");
        }
    }

    p = (LnvTextPlat_ *)lnv_text_alloc_zero_(alloc, sizeof(LnvTextPlat_), LNV_TEXT_ALIGNOF(LnvTextPlat_));
    if (p == NULL) return LNV_ERR_OUT_OF_MEMORY;
    p->alloc = alloc;
    mr = lnv_mutex_init(&p->lock);
    if (mr != LNV_OK) {
        lnv_free(alloc, p, sizeof(LnvTextPlat_), LNV_TEXT_ALIGNOF(LnvTextPlat_));
        return mr;
    }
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
    for (i = 0u; i < plat->font_count; ++i) CFRelease(plat->fonts[i].font);
    if (plat->fonts != NULL) lnv_free(alloc, plat->fonts, (size_t)plat->font_cap * sizeof(CtFont_), LNV_TEXT_ALIGNOF(CtFont_));
    for (i = 0u; i < (uint32_t)CT_DRAWN_; ++i) {
        if (plat->drawn[i].font != NULL) CFRelease(plat->drawn[i].font);
    }
    lnv_mutex_destroy(&plat->lock);
    lnv_free(alloc, plat, sizeof(LnvTextPlat_), LNV_TEXT_ALIGNOF(LnvTextPlat_));
}

/* One family. Core Text has its name in the language of the user only: that is the one to show if `lang` is this one. */
static LnvResult ct_list_one_(CFStringRef family, const char *lang, LnvFontFamilyList *list)
{
    char name[LNV_TEXT_FAMILY_NAME_CAP], local[LNV_TEXT_FAMILY_NAME_CAP], tag[64];
    CTFontDescriptorRef desc;
    CFStringRef language = NULL, shown = NULL;

    /* Names with a dot are parts of the system that programs do not offer. */
    if (!CFStringGetCString(family, name, (CFIndex)sizeof(name), kCFStringEncodingUTF8) || name[0] == '.') return LNV_OK;
    local[0] = '\0';
    desc = CTFontDescriptorCreateWithNameAndSize(family, (CGFloat)0.0);
    if (desc != NULL) {
        shown = (CFStringRef)CTFontDescriptorCopyLocalizedAttribute(desc, kCTFontFamilyNameAttribute, &language);
        if (shown != NULL && language != NULL &&
            CFStringGetCString(language, tag, (CFIndex)sizeof(tag), kCFStringEncodingUTF8) &&
            lnv_text_lang_score_(tag, lang) > 0 &&
            !CFStringGetCString(shown, local, (CFIndex)sizeof(local), kCFStringEncodingUTF8)) {
            local[0] = '\0';
        }
        if (shown != NULL) CFRelease(shown);
        if (language != NULL) CFRelease(language);
        CFRelease(desc);
    }
    return lnv_text_family_list_add_(list, name, local, 0u);
}

LnvResult lnv_text_plat_list_families_(LnvTextPlat_ *plat, const char *lang, LnvFontFamilyList *list)
{
    CFArrayRef all = NULL;
    LnvResult r = LNV_OK;
    CFIndex i, n;
    (void)plat;
#if TARGET_OS_OSX
    all = CTFontManagerCopyAvailableFontFamilyNames();
    if (all == NULL) return LNV_ERR_IO;
    n = CFArrayGetCount(all);
    for (i = 0; r == LNV_OK && i < n; ++i) r = ct_list_one_((CFStringRef)CFArrayGetValueAtIndex(all, i), lang, list);
#else
    {
        CTFontCollectionRef fonts = CTFontCollectionCreateFromAvailableFonts(NULL);
        if (fonts != NULL) {
            all = CTFontCollectionCreateMatchingFontDescriptors(fonts);
            CFRelease(fonts);
        }
    }
    if (all == NULL) return LNV_ERR_IO;
    n = CFArrayGetCount(all);
    for (i = 0; r == LNV_OK && i < n; ++i) {
        CTFontDescriptorRef desc = (CTFontDescriptorRef)CFArrayGetValueAtIndex(all, i);
        CFStringRef family = (CFStringRef)CTFontDescriptorCopyAttribute(desc, kCTFontFamilyNameAttribute);
        if (family != NULL) {
            r = ct_list_one_(family, lang, list);
            CFRelease(family);
        }
    }
#endif
    CFRelease(all);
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
    static const char *const k_sans[] = {"Helvetica Neue", "Arial", "Helvetica"};
    static const char *const k_serif[] = {"Times New Roman", "Georgia", "Times"};
    static const char *const k_mono[] = {"Menlo", "SF Mono", "Courier New", "Monaco"};
    static const char *const k_emoji[] = {"Apple Color Emoji"};

    if (plat == NULL || family == NULL || family[0] == '\0') return false;

    if (ct_is_system_name_(family)) {
        CTFontRef ui = ct_create_system_ui_font_(weight, style, lang);
        if (ui != NULL) {
            bool ok = ct_load_font_(plat, alloc, ui, out_blob, out_face_index, out_family, family_cap);
            CFRelease(ui);
            if (ok) return true;
        }
        return ct_try_family_list_(plat, alloc, k_sans, sizeof(k_sans) / sizeof(k_sans[0]),
                                   weight, style, stretch, out_blob, out_face_index, out_family, family_cap);
    }
    if (ct_ascii_icmp_(family, "sans-serif") == 0) {
        if (ct_try_family_list_(plat, alloc, k_sans, sizeof(k_sans) / sizeof(k_sans[0]),
                                weight, style, stretch, out_blob, out_face_index, out_family, family_cap)) {
            return true;
        }
        {
            CTFontRef ui = ct_create_system_ui_font_(weight, style, lang);
            if (ui != NULL) {
                bool ok = ct_load_font_(plat, alloc, ui, out_blob, out_face_index, out_family, family_cap);
                CFRelease(ui);
                if (ok) return true;
            }
        }
        return false;
    }
    if (ct_ascii_icmp_(family, "serif") == 0) {
        return ct_try_family_list_(plat, alloc, k_serif, sizeof(k_serif) / sizeof(k_serif[0]),
                                   weight, style, stretch, out_blob, out_face_index, out_family, family_cap);
    }
    if (ct_ascii_icmp_(family, "monospace") == 0) {
        return ct_try_family_list_(plat, alloc, k_mono, sizeof(k_mono) / sizeof(k_mono[0]),
                                   weight, style, stretch, out_blob, out_face_index, out_family, family_cap);
    }
    if (ct_ascii_icmp_(family, "emoji") == 0) {
        return ct_try_family_list_(plat, alloc, k_emoji, sizeof(k_emoji) / sizeof(k_emoji[0]),
                                   weight, style, stretch, out_blob, out_face_index, out_family, family_cap);
    }

    {
        CTFontRef f = ct_create_named_font_(family, weight, style, stretch, true);
        if (f != NULL) {
            bool ok = ct_load_font_(plat, alloc, f, out_blob, out_face_index, out_family, family_cap);
            CFRelease(f);
            return ok;
        }
    }
    return false;
}

/* ---- Glyphs that only the system can draw (KI-2260) ------------------------------------------- */

/* Retained; NULL: the face did not come from here, but from a file of the application. */
static CTFontRef ct_font_of_face_(LnvTextPlat_ *plat, const LnvFontFace *face)
{
    CTFontRef font = NULL;
    uint32_t i;
    lnv_mutex_lock(&plat->lock);
    for (i = 0u; i < plat->font_count && font == NULL; ++i) {
        if (plat->fonts[i].content_hash == face->blob->content_hash && plat->fonts[i].face_index == face->face_index) {
            font = (CTFontRef)CFRetain(plat->fonts[i].font);
        }
    }
    lnv_mutex_unlock(&plat->lock);
    return font;
}

/* Every axis of `font` where `face` has it, or else at its default: what HarfBuzz has measured the glyphs with. NULL: it has none. */
static CFDictionaryRef ct_variations_(CTFontRef font, const LnvFontFace *face)
{
    CFArrayRef axes = CTFontCopyVariationAxes(font);
    CFMutableDictionaryRef values;
    CFIndex i, n;
    if (axes == NULL) return NULL;
    values = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    n = values != NULL ? CFArrayGetCount(axes) : 0;
    for (i = 0; i < n; ++i) {
        CFDictionaryRef axis = (CFDictionaryRef)CFArrayGetValueAtIndex(axes, i);
        CFNumberRef tag = (CFNumberRef)CFDictionaryGetValue(axis, kCTFontVariationAxisIdentifierKey);
        CFNumberRef value = (CFNumberRef)CFDictionaryGetValue(axis, kCTFontVariationAxisDefaultValueKey);
        int64_t id = 0;
        uint32_t k;
        if (tag == NULL || value == NULL || !CFNumberGetValue(tag, kCFNumberSInt64Type, &id)) continue;
        for (k = 0u; k < face->variation_count && (int64_t)face->variations[k].tag != id; ++k) {
        }
        if (k < face->variation_count) {
            const double own = (double)face->variations[k].value;
            CFNumberRef number = CFNumberCreate(kCFAllocatorDefault, kCFNumberDoubleType, &own);
            if (number != NULL) {
                CFDictionarySetValue(values, tag, number);
                CFRelease(number);
            }
        } else {
            CFDictionarySetValue(values, tag, value);
        }
    }
    CFRelease(axes);
    return values;
}

/* Not retained: it is kept until another face takes its place. */
static CTFontRef ct_drawn_font_(LnvTextPlat_ *plat, const LnvFontFace *face)
{
    const uint32_t slot = face->id % (uint32_t)CT_DRAWN_;
    CTFontRef base, font;
    CFDictionaryRef variations;
    if (plat->drawn[slot].font != NULL && plat->drawn[slot].face_id == face->id) return plat->drawn[slot].font;
    base = ct_font_of_face_(plat, face);
    if (base == NULL) return NULL;
    font = CTFontCreateCopyWithAttributes(base, (CGFloat)CT_UNITS_, NULL, NULL);
    variations = ct_variations_(base, face);
    if (font != NULL && variations != NULL && CFDictionaryGetCount(variations) > 0) {
        const void *key = kCTFontVariationAttribute, *value = variations;
        CFDictionaryRef attributes = CFDictionaryCreate(kCFAllocatorDefault, &key, &value, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CTFontDescriptorRef desc = attributes != NULL ? CTFontDescriptorCreateWithAttributes(attributes) : NULL;
        CTFontRef varied = desc != NULL ? CTFontCreateCopyWithAttributes(base, (CGFloat)CT_UNITS_, NULL, desc) : NULL;
        if (varied != NULL) {
            CFRelease(font);
            font = varied;
        }
        if (desc != NULL) CFRelease(desc);
        if (attributes != NULL) CFRelease(attributes);
    }
    if (variations != NULL) CFRelease(variations);
    CFRelease(base);
    if (font == NULL) return NULL;
    if (plat->drawn[slot].font != NULL) CFRelease(plat->drawn[slot].font);
    plat->drawn[slot].face_id = face->id;
    plat->drawn[slot].font = font;
    return font;
}

typedef struct CtPathUser_ {
    LnvTextSegmentFn_ add;
    void *user;
} CtPathUser_;

static void ct_path_element_(void *info, const CGPathElement *element)
{
    const CtPathUser_ *u = (const CtPathUser_ *)info;
    LnvPathVerb verb = LNV_PATH_CLOSE;
    uint32_t i, n = 0u;
    float xy[6];
    switch (element->type) {
    case kCGPathElementMoveToPoint: verb = LNV_PATH_MOVE_TO; n = 1u; break;
    case kCGPathElementAddLineToPoint: verb = LNV_PATH_LINE_TO; n = 1u; break;
    case kCGPathElementAddQuadCurveToPoint: verb = LNV_PATH_QUAD_TO; n = 2u; break;
    case kCGPathElementAddCurveToPoint: verb = LNV_PATH_CUBIC_TO; n = 3u; break;
    case kCGPathElementCloseSubpath: break;
    default: return;
    }
    for (i = 0u; i < n; ++i) {
        xy[2u * i] = (float)((double)element->points[i].x / CT_UNITS_);
        xy[2u * i + 1u] = (float)((double)element->points[i].y / CT_UNITS_);
    }
    u->add(u->user, verb, xy);
}

LnvResult lnv_text_plat_glyph_path_(LnvTextPlat_ *plat, const LnvFontFace *face, uint32_t glyph, LnvTextSegmentFn_ add, void *user)
{
    CTFontRef font = ct_drawn_font_(plat, face);
    CtPathUser_ u;
    CGPathRef path;
    if (font == NULL || glyph > 0xFFFFu) return LNV_ERR_NOT_FOUND;
    path = CTFontCreatePathForGlyph(font, (CGGlyph)glyph, NULL);
    if (path == NULL) return LNV_OK;                       /* a space, says the documentation */
    u.add = add;
    u.user = user;
    CGPathApply(path, &u, ct_path_element_);
    CGPathRelease(path);
    return LNV_OK;
}

LnvResult lnv_text_plat_glyph_picture_(LnvTextEngine *engine, const LnvFontFace *face, uint32_t glyph, float size_px, LnvGlyphBitmap *out,
                                       bool *out_had_color)
{
    CTFontRef base, font;
    const CGGlyph g = (CGGlyph)glyph;
    CGRect box;
    LnvResult r = LNV_OK;
    *out_had_color = false;
    if (glyph > 0xFFFFu) return LNV_OK;
    base = ct_font_of_face_(engine->plat, face);
    if (base == NULL) return LNV_OK;
    font = CTFontCreateCopyWithAttributes(base, (CGFloat)size_px, NULL, NULL);
    CFRelease(base);
    if (font == NULL) return LNV_ERR_OUT_OF_MEMORY;
    box = CTFontGetBoundingRectsForGlyphs(font, kCTFontOrientationHorizontal, &g, NULL, 1);
    if (!CGRectIsNull(box) && !CGRectIsEmpty(box)) {
        const double left = floor((double)CGRectGetMinX(box)), bottom = floor((double)CGRectGetMinY(box));
        const double w = ceil((double)CGRectGetMaxX(box)) - left, h = ceil((double)CGRectGetMaxY(box)) - bottom;
        if (!(w <= (double)LNV_TEXT_MAX_BITMAP_STRIKE_PX) || !(h <= (double)LNV_TEXT_MAX_BITMAP_STRIKE_PX)) {
            r = LNV_ERR_LIMIT_EXCEEDED;
        } else {
            const size_t pw = (size_t)w, ph = (size_t)h;
            r = lnv_text_ensure_raster_buf_(engine, pw * ph * 4u);
            if (r == LNV_OK) {
                CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
                CGContextRef context;
                memset(engine->raster_buf, 0, pw * ph * 4u);
                context = CGBitmapContextCreate(engine->raster_buf, pw, ph, 8u, pw * 4u, space,
                                                (uint32_t)kCGImageAlphaPremultipliedLast | (uint32_t)kCGBitmapByteOrder32Big);
                if (context != NULL) {
                    const CGPoint at = CGPointMake((CGFloat)-left, (CGFloat)-bottom);
                    CGContextSetInterpolationQuality(context, kCGInterpolationHigh);
                    CTFontDrawGlyphs(font, &g, &at, 1u, context);
                    CGContextFlush(context);
                    CGContextRelease(context);
                    out->width = (uint32_t)pw;
                    out->height = (uint32_t)ph;
                    out->left = (int32_t)left;
                    out->top = (int32_t)(bottom + h);
                    out->pitch = (uint32_t)pw * 4u;
                    out->pixels = engine->raster_buf;
                    out->format = LNV_GLYPH_BITMAP_RGBA8_PREMUL;
                    out->flags = 0u;
                    *out_had_color = true;
                } else {
                    r = LNV_ERR_OUT_OF_MEMORY;
                }
                CGColorSpaceRelease(space);
            }
        }
    }
    CFRelease(font);
    return r;
}

static bool ct_is_last_resort_font_(CTFontRef font)
{
    CFStringRef ps;
    char buf[64];
    bool is_lr = false;
    if (font == NULL) return false;
    ps = CTFontCopyPostScriptName(font);
    if (ps != NULL) {
        if (CFStringGetCString(ps, buf, (CFIndex)sizeof(buf), kCFStringEncodingUTF8)) {
            const char *p = (buf[0] == '.') ? buf + 1 : buf;
            if (ct_ascii_icmp_(p, "LastResort") == 0) is_lr = true;
        }
        CFRelease(ps);
    }
    return is_lr;
}

bool lnv_text_plat_fallback_cluster_(LnvTextPlat_ *plat, const LnvAllocator *alloc, const uint32_t *codepoints,
                                     uint32_t cp_count, const char *base_family, uint16_t weight, LnvFontStyle style,
                                     float stretch, const char *lang, bool prefer_monochrome, LnvTextBlob_ **out_blob,
                                     uint32_t *out_face_index, char *out_family, size_t family_cap)
{
    UniChar u16[64];
    size_t u16_len;
    CFStringRef cf_str = NULL;
    CFStringRef cf_lang = NULL;
    CTFontRef base_ct = NULL;
    CTFontRef fb_ct = NULL;
    bool ok = false;

    if (plat == NULL || codepoints == NULL || cp_count == 0u) return false;

    u16_len = ct_encode_utf16_(codepoints, cp_count, prefer_monochrome, u16, 64u, NULL);
    if (u16_len == 0u) return false;

    cf_str = CFStringCreateWithCharacters(kCFAllocatorDefault, u16, (CFIndex)u16_len);
    if (cf_str == NULL) return false;
    cf_lang = ct_create_cf_string_(lang != NULL && lang[0] != '\0' ? lang : "en");

    if (base_family != NULL && base_family[0] != '\0') {
        if (ct_is_system_name_(base_family)) {
            base_ct = ct_create_system_ui_font_(weight, style, lang);
        } else if (ct_ascii_icmp_(base_family, "sans-serif") == 0) {
            base_ct = ct_create_named_font_("Helvetica Neue", weight, style, stretch, true);
        } else if (ct_ascii_icmp_(base_family, "serif") == 0) {
            base_ct = ct_create_named_font_("Times New Roman", weight, style, stretch, true);
        } else if (ct_ascii_icmp_(base_family, "monospace") == 0) {
            base_ct = ct_create_named_font_("Menlo", weight, style, stretch, true);
        } else if (ct_ascii_icmp_(base_family, "emoji") == 0) {
            base_ct = ct_create_named_font_("Apple Color Emoji", weight, style, stretch, true);
        } else {
            base_ct = ct_create_named_font_(base_family, weight, style, stretch, true);
        }
    }
    if (base_ct == NULL) {
        base_ct = ct_create_system_ui_font_(weight, style, lang);
    }
    if (base_ct == NULL) {
        base_ct = ct_create_named_font_("Helvetica Neue", weight, style, stretch, false);
    }

    if (base_ct != NULL) {
#if (defined(__MAC_10_15) && defined(__MAC_OS_X_VERSION_MIN_REQUIRED) && (__MAC_OS_X_VERSION_MIN_REQUIRED >= 101500)) || \
    (defined(__IPHONE_OS_VERSION_MIN_REQUIRED) && (__IPHONE_OS_VERSION_MIN_REQUIRED >= 130000))
        fb_ct = CTFontCreateForStringWithLanguage(base_ct, cf_str, CFRangeMake(0, (CFIndex)u16_len), cf_lang);
#else
        fb_ct = CTFontCreateForString(base_ct, cf_str, CFRangeMake(0, (CFIndex)u16_len));
#endif
        /* If U+FE0E monochrome presentation is requested and CoreText returned a color emoji font,
         * walk the language cascade list to prefer a non-color font covering the same codepoints. */
        if (prefer_monochrome && fb_ct != NULL &&
            (CTFontGetSymbolicTraits(fb_ct) & kCTFontTraitColorGlyphs) != 0u) {
            CFArrayRef lang_arr = NULL;
            CFArrayRef cascade = NULL;
            if (cf_lang != NULL) {
                const void *lv[1] = {cf_lang};
                lang_arr = CFArrayCreate(kCFAllocatorDefault, lv, 1, &kCFTypeArrayCallBacks);
            }
            cascade = CTFontCopyDefaultCascadeListForLanguages(base_ct, lang_arr);
            if (cascade != NULL) {
                CFIndex c_cnt = CFArrayGetCount(cascade);
                CFIndex ci;
                for (ci = 0; ci < c_cnt; ++ci) {
                    CTFontDescriptorRef cdesc = (CTFontDescriptorRef)CFArrayGetValueAtIndex(cascade, ci);
                    CTFontRef cand = CTFontCreateWithFontDescriptor(cdesc, (CGFloat)16.0, NULL);
                    if (cand != NULL) {
                        if (!ct_is_last_resort_font_(cand) &&
                            (CTFontGetSymbolicTraits(cand) & kCTFontTraitColorGlyphs) == 0u &&
                            ct_font_covers_u16_(cand, u16, u16_len)) {
                            CFRelease(fb_ct);
                            fb_ct = cand;
                            break;
                        }
                        CFRelease(cand);
                    }
                }
                CFRelease(cascade);
            }
            if (lang_arr != NULL) CFRelease(lang_arr);
        }

        if (fb_ct != NULL) {
            /* Reject Apple's LastResort synthetic tofu font so uncovered codepoints fall back
             * uniformly to engine .notdef across Windows, Linux, and macOS (PR #203 follow-up). */
            if (!ct_is_last_resort_font_(fb_ct)) {
                ok = ct_load_font_(plat, alloc, fb_ct, out_blob, out_face_index, out_family, family_cap);
            }
            CFRelease(fb_ct);
        }
        CFRelease(base_ct);
    }

    if (cf_lang != NULL) CFRelease(cf_lang);
    CFRelease(cf_str);
    return ok;
}

bool lnv_text_plat_sa_line_breaks_(LnvTextPlat_ *plat, const uint32_t *codepoints, uint32_t cp_count,
                                   const char *lang, uint8_t *out_breaks)
{
    UniChar u16_stack[256];
    uint32_t map_stack[256];
    UniChar *u16 = u16_stack;
    uint32_t *u16_to_cp = map_stack;
    size_t u16_cap = 256u;
    bool heap_used = false;
    size_t u16_len;
    CFStringRef cf_str = NULL;
    CFStringRef cf_lang = NULL;
    CFLocaleRef locale = NULL;
    CFStringTokenizerRef tok = NULL;
    bool ok = false;

    if (plat == NULL || codepoints == NULL || cp_count == 0u || out_breaks == NULL) return false;
    memset(out_breaks, 0, cp_count);

    if ((size_t)cp_count > 128u) {
        if ((size_t)cp_count > SIZE_MAX / 2u / sizeof(uint32_t)) return false;
        u16_cap = (size_t)cp_count * 2u;
        u16 = (UniChar *)lnv_alloc(plat->alloc, u16_cap * sizeof(UniChar), LNV_TEXT_ALIGNOF(UniChar));
        u16_to_cp = (uint32_t *)lnv_alloc(plat->alloc, u16_cap * sizeof(uint32_t), LNV_TEXT_ALIGNOF(uint32_t));
        if (u16 == NULL || u16_to_cp == NULL) {
            if (u16 != NULL) lnv_free(plat->alloc, u16, u16_cap * sizeof(UniChar), LNV_TEXT_ALIGNOF(UniChar));
            if (u16_to_cp != NULL) {
                lnv_free(plat->alloc, u16_to_cp, u16_cap * sizeof(uint32_t), LNV_TEXT_ALIGNOF(uint32_t));
            }
            return false;
        }
        heap_used = true;
    }

    u16_len = ct_encode_utf16_(codepoints, cp_count, false, u16, u16_cap, u16_to_cp);
    if (u16_len > 0u) {
        cf_str = CFStringCreateWithCharactersNoCopy(kCFAllocatorDefault, u16, (CFIndex)u16_len, kCFAllocatorNull);
        cf_lang = ct_create_cf_string_(lang != NULL && lang[0] != '\0' ? lang : "th");
        if (cf_lang != NULL) {
            locale = CFLocaleCreate(kCFAllocatorDefault, cf_lang);
        }
        if (cf_str != NULL) {
            tok = CFStringTokenizerCreate(kCFAllocatorDefault, cf_str, CFRangeMake(0, (CFIndex)u16_len),
                                          kCFStringTokenizerUnitLineBreak, locale);
            if (tok != NULL) {
                while (CFStringTokenizerAdvanceToNextToken(tok) != kCFStringTokenizerTokenNone) {
                    CFRange r = CFStringTokenizerGetCurrentTokenRange(tok);
                    CFIndex end_pos = r.location + r.length;
                    if (end_pos > 0 && end_pos <= (CFIndex)u16_len) {
                        uint32_t cp_idx = u16_to_cp[(size_t)(end_pos - 1)];
                        if (cp_idx < cp_count) {
                            out_breaks[cp_idx] = 1u;
                        }
                    }
                }
                ok = true;
                CFRelease(tok);
            }
        }
        if (locale != NULL) CFRelease(locale);
        if (cf_lang != NULL) CFRelease(cf_lang);
        if (cf_str != NULL) CFRelease(cf_str);
    }

    if (heap_used) {
        lnv_free(plat->alloc, u16, u16_cap * sizeof(UniChar), LNV_TEXT_ALIGNOF(UniChar));
        lnv_free(plat->alloc, u16_to_cp, u16_cap * sizeof(uint32_t), LNV_TEXT_ALIGNOF(uint32_t));
    }
    return ok;
}

#endif /* __APPLE__ */
