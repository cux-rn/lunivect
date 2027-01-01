/*
 * Lunivect Text - Windows platform backend (DirectWrite font discovery, fallback & SA line breaking).
 * SPDX-License-Identifier: MIT
 */
#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif

#include <windows.h>
#include <dwrite_3.h>

#include "text_internal.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

static const IID k_iid_unknown = {0x00000000u, 0x0000u, 0x0000u, {0xc0u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x46u}};
static const IID k_iid_dwrite_factory2 = {
    0x0439fc60u, 0xca44u, 0x4994u, {0x8du, 0xeeu, 0x3au, 0x9au, 0xf7u, 0xb7u, 0x32u, 0xecu}};
#if defined(DWRITE_STANDARD_FONT_AXIS_COUNT)
static const IID k_iid_dwrite_font_face5 = {
    0x98eff3a5u, 0xb667u, 0x479au, {0xb1u, 0x45u, 0xe2u, 0xfau, 0x5bu, 0x9fu, 0xdcu, 0x29u}};
#endif
static const IID k_iid_dwrite_local_loader = {
    0xb2d9f3ecu, 0xc9feu, 0x4a11u, {0xa2u, 0xecu, 0xd8u, 0x62u, 0x08u, 0xf7u, 0xc0u, 0xa2u}};
static const IID k_iid_dwrite_text_analysis_source = {
    0x688e1a58u, 0x5094u, 0x47c8u, {0xadu, 0xc8u, 0xfbu, 0xceu, 0xa6u, 0x0au, 0xe9u, 0x2bu}};
static const IID k_iid_dwrite_text_analysis_sink = {
    0x5810cd44u, 0x0ca0u, 0x4701u, {0xb3u, 0xfau, 0xbeu, 0xc5u, 0x18u, 0x2au, 0xe4u, 0xf6u}};

struct TextSource final : public IDWriteTextAnalysisSource {
    const wchar_t *text;
    UINT32 len;
    const wchar_t *locale;

    TextSource(const wchar_t *t, UINT32 l, const wchar_t *loc) : text(t), len(l), locale(loc) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) noexcept override
    {
        if (ppv == nullptr) return E_POINTER;
        if (riid == k_iid_unknown || riid == k_iid_dwrite_text_analysis_source) {
            *ppv = static_cast<IDWriteTextAnalysisSource *>(this);
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() noexcept override { return 1; }
    ULONG STDMETHODCALLTYPE Release() noexcept override { return 1; }

    HRESULT STDMETHODCALLTYPE GetTextAtPosition(UINT32 pos, const WCHAR **out_text, UINT32 *out_len) noexcept override
    {
        if (pos >= len) {
            *out_text = nullptr;
            *out_len = 0;
        } else {
            *out_text = text + pos;
            *out_len = len - pos;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetTextBeforePosition(UINT32 pos, const WCHAR **out_text,
                                                    UINT32 *out_len) noexcept override
    {
        if (pos == 0 || pos > len) {
            *out_text = nullptr;
            *out_len = 0;
        } else {
            *out_text = text;
            *out_len = pos;
        }
        return S_OK;
    }
    DWRITE_READING_DIRECTION STDMETHODCALLTYPE GetParagraphReadingDirection() noexcept override
    {
        return DWRITE_READING_DIRECTION_LEFT_TO_RIGHT;
    }
    HRESULT STDMETHODCALLTYPE GetLocaleName(UINT32 pos, UINT32 *out_len, const WCHAR **out_locale) noexcept override
    {
        *out_len = pos < len ? (len - pos) : 0;
        *out_locale = locale != nullptr ? locale : L"";
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetNumberSubstitution(UINT32 pos, UINT32 *out_len,
                                                    IDWriteNumberSubstitution **out_sub) noexcept override
    {
        *out_len = pos < len ? (len - pos) : 0;
        *out_sub = nullptr;
        return S_OK;
    }
};

struct LineBreakSink final : public IDWriteTextAnalysisSink {
    uint8_t *utf16_can_break;
    UINT32 utf16_len;

    LineBreakSink(uint8_t *buf, UINT32 n) : utf16_can_break(buf), utf16_len(n) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) noexcept override
    {
        if (ppv == nullptr) return E_POINTER;
        if (riid == k_iid_unknown || riid == k_iid_dwrite_text_analysis_sink) {
            *ppv = static_cast<IDWriteTextAnalysisSink *>(this);
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() noexcept override { return 1; }
    ULONG STDMETHODCALLTYPE Release() noexcept override { return 1; }

    HRESULT STDMETHODCALLTYPE SetScriptAnalysis(UINT32, UINT32, const DWRITE_SCRIPT_ANALYSIS *) noexcept override
    {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetLineBreakpoints(UINT32 pos, UINT32 len,
                                                 const DWRITE_LINE_BREAKPOINT *bps) noexcept override
    {
        for (UINT32 i = 0; i < len && pos + i < utf16_len; ++i) {
            DWRITE_BREAK_CONDITION after = static_cast<DWRITE_BREAK_CONDITION>(bps[i].breakConditionAfter);
            if (after == DWRITE_BREAK_CONDITION_CAN_BREAK || after == DWRITE_BREAK_CONDITION_MUST_BREAK) {
                utf16_can_break[pos + i] = 1u;
            }
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetBidiLevel(UINT32, UINT32, UINT8, UINT8) noexcept override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetNumberSubstitution(UINT32, UINT32, IDWriteNumberSubstitution *) noexcept override
    {
        return S_OK;
    }
};

int ascii_icmp(const char *a, const char *b)
{
    if (a == nullptr) a = "";
    if (b == nullptr) b = "";
    while (*a && *b) {
        int ca = tolower(static_cast<unsigned char>(*a++));
        int cb = tolower(static_cast<unsigned char>(*b++));
        if (ca != cb) return ca - cb;
    }
    return tolower(static_cast<unsigned char>(*a)) - tolower(static_cast<unsigned char>(*b));
}

void utf8_to_wide(const char *s, wchar_t *out, int out_cap)
{
    if (out_cap <= 0) return;
    out[0] = L'\0';
    if (s == nullptr || s[0] == '\0') return;
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, out, out_cap);
    if (n <= 0) out[0] = L'\0';
}

void wide_to_utf8(const wchar_t *w, char *out, int out_cap)
{
    if (out_cap <= 0) return;
    out[0] = '\0';
    if (w == nullptr || w[0] == L'\0') return;
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, out_cap, nullptr, nullptr);
    if (n <= 0) out[0] = '\0';
}

DWRITE_FONT_WEIGHT to_dw_weight(uint16_t w)
{
    if (w == 0u) return DWRITE_FONT_WEIGHT_REGULAR;
    if (w > 999u) w = 999u;
    return static_cast<DWRITE_FONT_WEIGHT>(w);
}

DWRITE_FONT_STYLE to_dw_style(LnvFontStyle st)
{
    if (st == LNV_FONT_STYLE_ITALIC) return DWRITE_FONT_STYLE_ITALIC;
    if (st == LNV_FONT_STYLE_OBLIQUE) return DWRITE_FONT_STYLE_OBLIQUE;
    return DWRITE_FONT_STYLE_NORMAL;
}

DWRITE_FONT_STRETCH to_dw_stretch(float pct)
{
    if (pct <= 0.0f) return DWRITE_FONT_STRETCH_NORMAL;
    if (pct <= 56.25f) return DWRITE_FONT_STRETCH_ULTRA_CONDENSED;
    if (pct <= 68.75f) return DWRITE_FONT_STRETCH_EXTRA_CONDENSED;
    if (pct <= 81.25f) return DWRITE_FONT_STRETCH_CONDENSED;
    if (pct <= 93.75f) return DWRITE_FONT_STRETCH_SEMI_CONDENSED;
    if (pct <= 106.25f) return DWRITE_FONT_STRETCH_NORMAL;
    if (pct <= 118.75f) return DWRITE_FONT_STRETCH_SEMI_EXPANDED;
    if (pct <= 137.5f) return DWRITE_FONT_STRETCH_EXPANDED;
    if (pct <= 175.0f) return DWRITE_FONT_STRETCH_EXTRA_EXPANDED;
    return DWRITE_FONT_STRETCH_ULTRA_EXPANDED;
}

} /* namespace */

struct LnvTextPlat_ {
    IDWriteFactory2 *factory;
    IDWriteFontCollection *sys_collection;
    IDWriteFontFallback *fallback;
    IDWriteTextAnalyzer *analyzer;
    LnvMutex lock;
    LnvTextCachedFile_ *files;
    uint32_t file_count;
    uint32_t file_cap;
    bool no_face5_for_test;
};

/* The name in English, or the first one: this is what a family is called in a document. */
static UINT32 dw_name_index(IDWriteLocalizedStrings *names)
{
    UINT32 idx = 0u;
    BOOL exists = FALSE;
    return SUCCEEDED(names->FindLocaleName(L"en-us", &idx, &exists)) && exists ? idx : 0u;
}

/* Empty if the name is longer than `cap` allows. */
static void dw_get_name(IDWriteLocalizedStrings *names, UINT32 idx, char *out, size_t cap)
{
    wchar_t wname[LNV_TEXT_FAMILY_NAME_CAP];
    out[0] = '\0';
    if (SUCCEEDED(names->GetString(idx, wname, LNV_TEXT_FAMILY_NAME_CAP))) wide_to_utf8(wname, out, static_cast<int>(cap));
}

#if defined(DWRITE_STANDARD_FONT_AXIS_COUNT)
/* DirectWrite encodes axis tags little-endian (DWRITE_MAKE_OPENTYPE_TAG); LNV_FONT_TAG / HarfBuzz use big-endian. */
static uint32_t dw_axis_tag_to_lnv(UINT32 dw_tag)
{
    return ((dw_tag & 0x000000FFu) << 24) | ((dw_tag & 0x0000FF00u) << 8) | ((dw_tag & 0x00FF0000u) >> 8) |
           ((dw_tag & 0xFF000000u) >> 24);
}

static void dw_extract_axis_values(const LnvTextPlat_ *plat, const LnvAllocator *alloc, IDWriteFontFace *dw_face,
                                   LnvFontVariation *out_vars, uint32_t var_cap, uint32_t *out_var_count)
{
    IDWriteFontFace5 *face5 = nullptr;
    if (out_var_count != nullptr) *out_var_count = 0u;
    if (plat == nullptr || plat->no_face5_for_test || dw_face == nullptr || out_vars == nullptr || var_cap == 0u ||
        out_var_count == nullptr) {
        return;
    }
    if (FAILED(dw_face->QueryInterface(k_iid_dwrite_font_face5, reinterpret_cast<void **>(&face5))) || face5 == nullptr) {
        return;
    }
    if (face5->HasVariations()) {
        UINT32 axis_count = face5->GetFontAxisValueCount();
        if (axis_count > 0u && axis_count <= 256u) {
            DWRITE_FONT_AXIS_VALUE stack_vals[32];
            DWRITE_FONT_AXIS_VALUE *vals = stack_vals;
            if (axis_count > 32u) {
                vals = static_cast<DWRITE_FONT_AXIS_VALUE *>(
                    lnv_alloc(alloc, static_cast<size_t>(axis_count) * sizeof(DWRITE_FONT_AXIS_VALUE),
                              LNV_TEXT_ALIGNOF(DWRITE_FONT_AXIS_VALUE)));
            }
            if (vals != nullptr) {
                if (SUCCEEDED(face5->GetFontAxisValues(vals, axis_count))) {
                    IDWriteFontResource *res = nullptr;
                    bool have_res = SUCCEEDED(face5->GetFontResource(&res)) && res != nullptr;
                    UINT32 res_count = have_res ? res->GetFontAxisCount() : 0u;
                    uint32_t out_n = 0u;
                    for (UINT32 ai = 0u; ai < axis_count && out_n < var_cap; ++ai) {
                        /* Only carry actual variable axes; DirectWrite also reports static axes. */
                        if (have_res && ai < res_count &&
                            (res->GetFontAxisAttributes(ai) & DWRITE_FONT_AXIS_ATTRIBUTES_VARIABLE) == 0) {
                            continue;
                        }
                        if (isfinite(vals[ai].value)) {
                            out_vars[out_n].tag = dw_axis_tag_to_lnv(static_cast<UINT32>(vals[ai].axisTag));
                            out_vars[out_n].value = vals[ai].value == 0.0f ? 0.0f : vals[ai].value;
                            out_n++;
                        }
                    }
                    if (res != nullptr) res->Release();
                    *out_var_count = out_n;
                }
                if (vals != stack_vals) {
                    lnv_free(alloc, vals, static_cast<size_t>(axis_count) * sizeof(DWRITE_FONT_AXIS_VALUE),
                             LNV_TEXT_ALIGNOF(DWRITE_FONT_AXIS_VALUE));
                }
            }
        }
    }
    face5->Release();
}
#endif

/* Only map fonts inside %WINDIR%\Fonts on Windows: mapping a writable per-user font causes
 * CreateFileW(CREATE_ALWAYS) updates to fail with ERROR_USER_MAPPED_FILE (1224) and allows
 * live in-place mutation under FreeType/HarfBuzz (KI-2113). */
static bool dw_is_in_windows_fonts_(const wchar_t *wpath)
{
    wchar_t win_dir[512];
    UINT n = GetWindowsDirectoryW(win_dir, 512u);
    if (n == 0u || n >= 500u || wpath == nullptr) return false;
    if (wpath[0] == L'\\' && wpath[1] == L'\\' && wpath[2] == L'?' && wpath[3] == L'\\') {
        wpath += 4;
    }
    static const wchar_t k_suffix[] = L"\\Fonts\\";
    size_t wlen = static_cast<size_t>(n);
    if (wlen > 0u && (win_dir[wlen - 1u] == L'\\' || win_dir[wlen - 1u] == L'/')) wlen--;
    size_t pos = 0u;
    for (size_t i = 0u; i < wlen; ++i, ++pos) {
        wchar_t a = win_dir[i], b = wpath[pos];
        if (b == L'\0') return false;
        if (a == L'/') a = L'\\';
        if (b == L'/') b = L'\\';
        if (a >= L'A' && a <= L'Z') a = static_cast<wchar_t>(a + (L'a' - L'A'));
        if (b >= L'A' && b <= L'Z') b = static_cast<wchar_t>(b + (L'a' - L'A'));
        if (a != b) return false;
    }
    for (size_t i = 0u; k_suffix[i] != L'\0'; ++i, ++pos) {
        wchar_t a = k_suffix[i], b = wpath[pos];
        if (b == L'\0') return false;
        if (b == L'/') b = L'\\';
        if (a >= L'A' && a <= L'Z') a = static_cast<wchar_t>(a + (L'a' - L'A'));
        if (b >= L'A' && b <= L'Z') b = static_cast<wchar_t>(b + (L'a' - L'A'));
        if (a != b) return false;
    }
    if (wpath[pos] == L'\0') return false;
    for (const wchar_t *p = wpath + pos; *p != L'\0'; ++p) {
        if (p[0] == L'.' && p[1] == L'.' &&
            (p == wpath + pos || p[-1] == L'\\' || p[-1] == L'/') &&
            (p[2] == L'\0' || p[2] == L'\\' || p[2] == L'/')) {
            return false;
        }
    }
    return true;
}

static LNV_TEXT_ONCE_ bool dw_extract_font_blob(LnvTextPlat_ *plat, const LnvAllocator *alloc, IDWriteFont *font,
                                                LnvTextBlob_ **out_blob, uint32_t *out_face_index,
                                                char *out_family, size_t family_cap,
                                                LnvFontVariation *out_vars, uint32_t var_cap, uint32_t *out_var_count)
{
    IDWriteFontFace *dw_face = nullptr;
    IDWriteFontFile *dw_file = nullptr;
    UINT32 file_count = 1u;
    const void *ref_key = nullptr;
    UINT32 ref_key_size = 0u;
    uint64_t key_hash = 0u;
    LnvTextBlob_ *blob = nullptr;

    *out_blob = nullptr;
    *out_face_index = 0u;
    if (out_family != nullptr && family_cap > 0u) out_family[0] = '\0';
    if (out_var_count != nullptr) *out_var_count = 0u;

    if (font == nullptr) return false;

    /* Read English (or first) family name from DirectWrite font family. */
    if (out_family != nullptr && family_cap > 0u) {
        IDWriteFontFamily *fam = nullptr;
        if (SUCCEEDED(font->GetFontFamily(&fam)) && fam != nullptr) {
            IDWriteLocalizedStrings *names = nullptr;
            if (SUCCEEDED(fam->GetFamilyNames(&names)) && names != nullptr) {
                dw_get_name(names, dw_name_index(names), out_family, family_cap);
                names->Release();
            }
            fam->Release();
        }
    }

    if (FAILED(font->CreateFontFace(&dw_face)) || dw_face == nullptr) return false;
    *out_face_index = dw_face->GetIndex();
#if defined(DWRITE_STANDARD_FONT_AXIS_COUNT)
    dw_extract_axis_values(plat, alloc, dw_face, out_vars, var_cap, out_var_count);
#else
    (void)out_vars;
    (void)var_cap;
#endif

    if (FAILED(dw_face->GetFiles(&file_count, &dw_file)) || dw_file == nullptr) {
        dw_face->Release();
        return false;
    }

    if (SUCCEEDED(dw_file->GetReferenceKey(&ref_key, &ref_key_size)) && ref_key != nullptr && ref_key_size > 0u) {
        key_hash = lnv_hash_bytes(ref_key, ref_key_size, 0x445746494C453031ull);
        lnv_mutex_lock(&plat->lock);
        for (uint32_t i = 0u; i < plat->file_count; ++i) {
            if (plat->files[i].path_hash == key_hash) {
                blob = plat->files[i].blob;
                lnv_text_blob_retain_(blob);
                break;
            }
        }
        lnv_mutex_unlock(&plat->lock);
    }

    if (blob == nullptr) {
        IDWriteFontFileLoader *loader = nullptr;
        IDWriteFontFileStream *stream = nullptr;
        if (SUCCEEDED(dw_file->GetLoader(&loader)) && loader != nullptr) {
            IDWriteLocalFontFileLoader *local_loader = nullptr;
            if (SUCCEEDED(loader->QueryInterface(k_iid_dwrite_local_loader, reinterpret_cast<void **>(&local_loader))) &&
                local_loader != nullptr) {
                UINT32 path_len = 0u;
                if (SUCCEEDED(local_loader->GetFilePathLengthFromKey(ref_key, ref_key_size, &path_len)) &&
                    path_len > 0u && path_len < 1024u) {
                    wchar_t wpath[1024];
                    if (SUCCEEDED(local_loader->GetFilePathFromKey(ref_key, ref_key_size, wpath, path_len + 1u)) &&
                        dw_is_in_windows_fonts_(wpath)) {
                        if (lnv_text_blob_map_file_w_(alloc, wpath, &blob) != LNV_OK) {
                            blob = nullptr; /* fall back to stream copy below without error */
                        }
                    }
                }
                local_loader->Release();
            }
            if (blob == nullptr && SUCCEEDED(loader->CreateStreamFromKey(ref_key, ref_key_size, &stream)) &&
                stream != nullptr) {
                UINT64 fsize = 0u;
                if (SUCCEEDED(stream->GetFileSize(&fsize)) && fsize > 0u && fsize <= LNV_TEXT_MAX_FONT_BYTES) {
                    const void *frag = nullptr;
                    void *frag_ctx = nullptr;
                    if (SUCCEEDED(stream->ReadFileFragment(&frag, 0u, fsize, &frag_ctx)) && frag != nullptr) {
                        uint8_t *copy = static_cast<uint8_t *>(lnv_alloc(alloc, static_cast<size_t>(fsize), 16u));
                        if (copy != nullptr) {
                            memcpy(copy, frag, static_cast<size_t>(fsize));
                            if (lnv_text_blob_create_owned_(alloc, copy, static_cast<size_t>(fsize), &blob) != LNV_OK) {
                                blob = nullptr;
                            }
                        }
                        stream->ReleaseFileFragment(frag_ctx);
                    }
                }
                stream->Release();
            }
            loader->Release();
        }

        if (blob != nullptr && key_hash != 0u) {
            lnv_mutex_lock(&plat->lock);
            bool exists = false;
            for (uint32_t i = 0u; i < plat->file_count; ++i) {
                if (plat->files[i].path_hash == key_hash) {
                    exists = true;
                    break;
                }
            }
            if (!exists) {
                if (plat->file_count == plat->file_cap) {
                    uint32_t nc = plat->file_cap == 0u ? 32u : plat->file_cap * 2u;
                    size_t ob = static_cast<size_t>(plat->file_cap) * sizeof(LnvTextCachedFile_);
                    size_t nb = static_cast<size_t>(nc) * sizeof(LnvTextCachedFile_);
                    LnvTextCachedFile_ *na = static_cast<LnvTextCachedFile_ *>(
                        lnv_alloc(alloc, nb, LNV_TEXT_ALIGNOF(LnvTextCachedFile_)));
                    if (na != nullptr) {
                        if (plat->files != nullptr) {
                            memcpy(na, plat->files, ob);
                            lnv_free(alloc, plat->files, ob, LNV_TEXT_ALIGNOF(LnvTextCachedFile_));
                        }
                        plat->files = na;
                        plat->file_cap = nc;
                    }
                }
                if (plat->file_count < plat->file_cap) {
                    lnv_text_blob_retain_(blob);
                    plat->files[plat->file_count].path_hash = key_hash;
                    plat->files[plat->file_count].blob = blob;
                    plat->file_count++;
                }
            }
            lnv_mutex_unlock(&plat->lock);
        }
    }

    dw_file->Release();
    dw_face->Release();

    if (blob == nullptr) return false;
    *out_blob = blob;
    return true;
}

extern "C" {

LnvResult lnv_text_plat_create_(const LnvAllocator *alloc, char *out_default_lang, size_t lang_cap,
                                LnvTextPlat_ **out_plat)
{
    *out_plat = nullptr;
    if (out_default_lang != nullptr && lang_cap > 0u) {
        wchar_t loc[LOCALE_NAME_MAX_LENGTH];
        if (GetUserDefaultLocaleName(loc, LOCALE_NAME_MAX_LENGTH) > 0) {
            wide_to_utf8(loc, out_default_lang, static_cast<int>(lang_cap));
        } else {
            out_default_lang[0] = '\0';
        }
    }

    LnvTextPlat_ *p = static_cast<LnvTextPlat_ *>(
        lnv_text_alloc_zero_(alloc, sizeof(LnvTextPlat_), LNV_TEXT_ALIGNOF(LnvTextPlat_)));
    if (p == nullptr) return LNV_ERR_OUT_OF_MEMORY;

    LnvResult mr = lnv_mutex_init(&p->lock);
    if (mr != LNV_OK) {
        lnv_free(alloc, p, sizeof(LnvTextPlat_), LNV_TEXT_ALIGNOF(LnvTextPlat_));
        return mr;
    }

    IUnknown *unk = nullptr;
    HRESULT hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, k_iid_dwrite_factory2, &unk);
    if (FAILED(hr) || unk == nullptr) {
        lnv_mutex_destroy(&p->lock);
        lnv_free(alloc, p, sizeof(LnvTextPlat_), LNV_TEXT_ALIGNOF(LnvTextPlat_));
        return LNV_ERR_UNSUPPORTED;
    }
    p->factory = static_cast<IDWriteFactory2 *>(unk);
    (void)p->factory->GetSystemFontCollection(&p->sys_collection, FALSE);
    (void)p->factory->GetSystemFontFallback(&p->fallback);
    (void)p->factory->CreateTextAnalyzer(&p->analyzer);

    *out_plat = p;
    return LNV_OK;
}

void lnv_text_plat_destroy_(LnvTextPlat_ *plat, const LnvAllocator *alloc)
{
    if (plat == nullptr) return;
    for (uint32_t i = 0u; i < plat->file_count; ++i) {
        lnv_text_blob_release_(plat->files[i].blob);
    }
    if (plat->files != nullptr) {
        lnv_free(alloc, plat->files, static_cast<size_t>(plat->file_cap) * sizeof(LnvTextCachedFile_),
                 LNV_TEXT_ALIGNOF(LnvTextCachedFile_));
    }
    if (plat->analyzer != nullptr) plat->analyzer->Release();
    if (plat->fallback != nullptr) plat->fallback->Release();
    if (plat->sys_collection != nullptr) plat->sys_collection->Release();
    if (plat->factory != nullptr) plat->factory->Release();
    lnv_mutex_destroy(&plat->lock);
    lnv_free(alloc, plat, sizeof(LnvTextPlat_), LNV_TEXT_ALIGNOF(LnvTextPlat_));
}

LnvResult lnv_text_plat_list_families_(LnvTextPlat_ *plat, const char *lang, LnvFontFamilyList *list)
{
    if (plat == nullptr || plat->sys_collection == nullptr) return LNV_ERR_IO;
    UINT32 count = plat->sys_collection->GetFontFamilyCount();
    for (UINT32 i = 0u; i < count; ++i) {
        IDWriteFontFamily *fam = nullptr;
        IDWriteLocalizedStrings *names = nullptr;
        char name[LNV_TEXT_FAMILY_NAME_CAP], local[LNV_TEXT_FAMILY_NAME_CAP];
        if (FAILED(plat->sys_collection->GetFontFamily(i, &fam)) || fam == nullptr) continue;
        HRESULT hr = fam->GetFamilyNames(&names);
        fam->Release();
        if (FAILED(hr) || names == nullptr) continue;
        dw_get_name(names, dw_name_index(names), name, sizeof(name));
        int best = 0;
        UINT32 best_idx = 0u;
        for (UINT32 k = 0u, n = names->GetCount(); k < n; ++k) {
            wchar_t wloc[LOCALE_NAME_MAX_LENGTH];
            char loc[LOCALE_NAME_MAX_LENGTH];
            if (FAILED(names->GetLocaleName(k, wloc, LOCALE_NAME_MAX_LENGTH))) continue;
            wide_to_utf8(wloc, loc, LOCALE_NAME_MAX_LENGTH);
            int score = lnv_text_lang_score_(loc, lang);
            if (score > best) {
                best = score;
                best_idx = k;
            }
        }
        local[0] = '\0';
        if (best > 0) dw_get_name(names, best_idx, local, sizeof(local));
        names->Release();
        LnvResult r = lnv_text_family_list_add_(list, name, local, 0u);
        if (r != LNV_OK) return r;
    }
    return LNV_OK;
}

void lnv_text_plat_trim_files_(LnvTextPlat_ *plat, LnvTextEngine *engine)
{
    lnv_mutex_lock(&plat->lock);
    plat->file_count = lnv_text_trim_files_(engine, plat->files, plat->file_count);
    lnv_mutex_unlock(&plat->lock);
}

static bool dw_find_family(LnvTextPlat_ *plat, const LnvAllocator *alloc, const wchar_t *wfam,
                           uint16_t weight, LnvFontStyle style, float stretch,
                           LnvTextBlob_ **out_blob, uint32_t *out_face_index, char *out_family, size_t family_cap,
                           LnvFontVariation *out_vars, uint32_t var_cap, uint32_t *out_var_count)
{
    UINT32 idx = 0u;
    BOOL exists = FALSE;
    if (plat->sys_collection == nullptr || wfam == nullptr || wfam[0] == L'\0') return false;
    if (FAILED(plat->sys_collection->FindFamilyName(wfam, &idx, &exists)) || !exists) return false;

    IDWriteFontFamily *fam = nullptr;
    if (FAILED(plat->sys_collection->GetFontFamily(idx, &fam)) || fam == nullptr) return false;

    IDWriteFont *font = nullptr;
    HRESULT hr = fam->GetFirstMatchingFont(to_dw_weight(weight), to_dw_stretch(stretch), to_dw_style(style), &font);
    fam->Release();
    if (FAILED(hr) || font == nullptr) return false;

    bool ok = dw_extract_font_blob(plat, alloc, font, out_blob, out_face_index, out_family, family_cap,
                                   out_vars, var_cap, out_var_count);
    font->Release();
    return ok;
}

bool lnv_text_plat_match_family_vars_(LnvTextPlat_ *plat, const LnvAllocator *alloc, const char *family,
                                      uint16_t weight, LnvFontStyle style, float stretch, const char *lang,
                                      LnvTextBlob_ **out_blob, uint32_t *out_face_index, char *out_family,
                                      size_t family_cap, LnvFontVariation *out_vars, uint32_t var_cap,
                                      uint32_t *out_var_count)
{
    (void)lang;
    if (out_var_count != nullptr) *out_var_count = 0u;
    if (plat == nullptr || family == nullptr || family[0] == '\0') return false;

    if (ascii_icmp(family, "system-ui") == 0 || ascii_icmp(family, "sans-serif") == 0) {
        if (dw_find_family(plat, alloc, L"Segoe UI", weight, style, stretch, out_blob, out_face_index, out_family,
                           family_cap, out_vars, var_cap, out_var_count)) {
            return true;
        }
        return dw_find_family(plat, alloc, L"Arial", weight, style, stretch, out_blob, out_face_index, out_family,
                              family_cap, out_vars, var_cap, out_var_count);
    }
    if (ascii_icmp(family, "serif") == 0) {
        if (dw_find_family(plat, alloc, L"Times New Roman", weight, style, stretch, out_blob, out_face_index,
                           out_family, family_cap, out_vars, var_cap, out_var_count)) {
            return true;
        }
        return dw_find_family(plat, alloc, L"Georgia", weight, style, stretch, out_blob, out_face_index, out_family,
                              family_cap, out_vars, var_cap, out_var_count);
    }
    if (ascii_icmp(family, "monospace") == 0) {
        if (dw_find_family(plat, alloc, L"Consolas", weight, style, stretch, out_blob, out_face_index, out_family,
                           family_cap, out_vars, var_cap, out_var_count)) {
            return true;
        }
        return dw_find_family(plat, alloc, L"Courier New", weight, style, stretch, out_blob, out_face_index, out_family,
                              family_cap, out_vars, var_cap, out_var_count);
    }
    if (ascii_icmp(family, "emoji") == 0) {
        return dw_find_family(plat, alloc, L"Segoe UI Emoji", weight, style, stretch, out_blob, out_face_index,
                              out_family, family_cap, out_vars, var_cap, out_var_count);
    }

    wchar_t wfam[128];
    utf8_to_wide(family, wfam, 128);
    return dw_find_family(plat, alloc, wfam, weight, style, stretch, out_blob, out_face_index, out_family, family_cap,
                          out_vars, var_cap, out_var_count);
}

bool lnv_text_plat_match_family_(LnvTextPlat_ *plat, const LnvAllocator *alloc, const char *family, uint16_t weight,
                                 LnvFontStyle style, float stretch, const char *lang, LnvTextBlob_ **out_blob,
                                 uint32_t *out_face_index, char *out_family, size_t family_cap)
{
    return lnv_text_plat_match_family_vars_(plat, alloc, family, weight, style, stretch, lang, out_blob, out_face_index,
                                            out_family, family_cap, nullptr, 0u, nullptr);
}

bool lnv_text_plat_fallback_cluster_vars_(LnvTextPlat_ *plat, const LnvAllocator *alloc, const uint32_t *codepoints,
                                          uint32_t cp_count, const char *base_family, uint16_t weight,
                                          LnvFontStyle style, float stretch, const char *lang, bool prefer_monochrome,
                                          LnvTextBlob_ **out_blob, uint32_t *out_face_index, char *out_family,
                                          size_t family_cap, LnvFontVariation *out_vars, uint32_t var_cap,
                                          uint32_t *out_var_count)
{
    if (out_var_count != nullptr) *out_var_count = 0u;
    if (plat == nullptr || plat->fallback == nullptr || codepoints == nullptr || cp_count == 0u) return false;

    /* For UTS #51 text presentation (U+FE0E), Windows DirectWrite MapCharacters often routes
     * dingbats/hearts to Segoe UI Emoji; try Segoe UI Symbol (monochrome) first if it covers
     * the cluster's base codepoint. */
    if (prefer_monochrome && plat->sys_collection != nullptr) {
        UINT32 sym_idx = 0u;
        BOOL sym_exists = FALSE;
        if (SUCCEEDED(plat->sys_collection->FindFamilyName(L"Segoe UI Symbol", &sym_idx, &sym_exists)) && sym_exists) {
            IDWriteFontFamily *sym_fam = nullptr;
            if (SUCCEEDED(plat->sys_collection->GetFontFamily(sym_idx, &sym_fam)) && sym_fam != nullptr) {
                IDWriteFont *sym_font = nullptr;
                if (SUCCEEDED(sym_fam->GetFirstMatchingFont(to_dw_weight(weight), to_dw_stretch(stretch),
                                                            to_dw_style(style), &sym_font)) &&
                    sym_font != nullptr) {
                    BOOL has_cp = FALSE;
                    if (SUCCEEDED(sym_font->HasCharacter(codepoints[0], &has_cp)) && has_cp) {
                        bool ok = dw_extract_font_blob(plat, alloc, sym_font, out_blob, out_face_index, out_family,
                                                       family_cap, out_vars, var_cap, out_var_count);
                        sym_font->Release();
                        sym_fam->Release();
                        if (ok) return true;
                    } else {
                        sym_font->Release();
                        sym_fam->Release();
                    }
                } else {
                    sym_fam->Release();
                }
            }
        }
    }

    wchar_t wbuf[64];
    UINT32 wlen = 0u;
    for (uint32_t i = 0u; i < cp_count && wlen + 2u < 64u; ++i) {
        uint32_t cp = codepoints[i];
        if (cp <= 0xFFFFu) {
            wbuf[wlen++] = static_cast<wchar_t>(cp);
        } else if (cp <= 0x10FFFFu) {
            uint32_t u = cp - 0x10000u;
            wbuf[wlen++] = static_cast<wchar_t>(0xD800u + (u >> 10));
            wbuf[wlen++] = static_cast<wchar_t>(0xDC00u + (u & 0x3FFu));
        }
    }
    if (wlen == 0u) return false;
    wbuf[wlen] = L'\0';

    wchar_t wloc[64];
    utf8_to_wide(lang != nullptr ? lang : "en-US", wloc, 64);

    wchar_t wbase[128];
    const wchar_t *wbase_ptr = nullptr;
    if (base_family != nullptr && base_family[0] != '\0') {
        if (ascii_icmp(base_family, "system-ui") == 0 || ascii_icmp(base_family, "sans-serif") == 0) {
            wbase_ptr = L"Segoe UI";
        } else if (ascii_icmp(base_family, "serif") == 0) {
            wbase_ptr = L"Times New Roman";
        } else if (ascii_icmp(base_family, "monospace") == 0) {
            wbase_ptr = L"Consolas";
        } else if (ascii_icmp(base_family, "emoji") == 0) {
            wbase_ptr = L"Segoe UI Emoji";
        } else {
            utf8_to_wide(base_family, wbase, 128);
            if (wbase[0] != L'\0') wbase_ptr = wbase;
        }
    }

    TextSource src(wbuf, wlen, wloc);
    UINT32 mapped_len = 0u;
    IDWriteFont *mapped_font = nullptr;
    FLOAT scale = 1.0f;
    HRESULT hr = plat->fallback->MapCharacters(&src, 0u, wlen, plat->sys_collection,
                                               wbase_ptr,
                                               to_dw_weight(weight), to_dw_style(style), to_dw_stretch(stretch),
                                               &mapped_len, &mapped_font, &scale);
    if (FAILED(hr) || mapped_font == nullptr || mapped_len == 0u) {
        if (mapped_font != nullptr) mapped_font->Release();
        return false;
    }

    bool ok = dw_extract_font_blob(plat, alloc, mapped_font, out_blob, out_face_index, out_family, family_cap,
                                   out_vars, var_cap, out_var_count);
    mapped_font->Release();
    return ok;
}

bool lnv_text_plat_fallback_cluster_(LnvTextPlat_ *plat, const LnvAllocator *alloc, const uint32_t *codepoints,
                                     uint32_t cp_count, const char *base_family, uint16_t weight, LnvFontStyle style,
                                     float stretch, const char *lang, bool prefer_monochrome, LnvTextBlob_ **out_blob,
                                     uint32_t *out_face_index, char *out_family, size_t family_cap)
{
    return lnv_text_plat_fallback_cluster_vars_(plat, alloc, codepoints, cp_count, base_family, weight, style, stretch,
                                                lang, prefer_monochrome, out_blob, out_face_index, out_family,
                                                family_cap, nullptr, 0u, nullptr);
}

void lnv_text_plat_win_set_no_face5_for_test_(LnvTextPlat_ *plat, bool disable)
{
    if (plat != nullptr) plat->no_face5_for_test = disable;
}

bool lnv_text_plat_sa_line_breaks_(LnvTextPlat_ *plat, const uint32_t *codepoints, uint32_t cp_count,
                                   const char *lang, uint8_t *out_breaks)
{
    if (plat == nullptr || plat->analyzer == nullptr || codepoints == nullptr || cp_count == 0u ||
        out_breaks == nullptr) {
        return false;
    }
    memset(out_breaks, 0, cp_count);

    UINT32 wcap = cp_count * 2u;
    wchar_t *wbuf = static_cast<wchar_t *>(malloc(static_cast<size_t>(wcap) * sizeof(wchar_t)));
    uint8_t *wcan = static_cast<uint8_t *>(calloc(wcap, 1u));
    uint32_t *cp_end = static_cast<uint32_t *>(malloc(static_cast<size_t>(cp_count) * sizeof(uint32_t)));
    if (wbuf == nullptr || wcan == nullptr || cp_end == nullptr) {
        free(wbuf);
        free(wcan);
        free(cp_end);
        return false;
    }

    UINT32 wlen = 0u;
    for (uint32_t i = 0u; i < cp_count; ++i) {
        uint32_t cp = codepoints[i];
        if (cp <= 0xFFFFu) {
            wbuf[wlen++] = static_cast<wchar_t>(cp);
        } else if (cp <= 0x10FFFFu) {
            uint32_t u = cp - 0x10000u;
            wbuf[wlen++] = static_cast<wchar_t>(0xD800u + (u >> 10));
            wbuf[wlen++] = static_cast<wchar_t>(0xDC00u + (u & 0x3FFu));
        } else {
            wbuf[wlen++] = 0xFFFDu;
        }
        cp_end[i] = wlen - 1u;
    }

    wchar_t wloc[64];
    utf8_to_wide(lang != nullptr ? lang : "th", wloc, 64);

    TextSource src(wbuf, wlen, wloc);
    LineBreakSink sink(wcan, wlen);
    HRESULT hr = plat->analyzer->AnalyzeLineBreakpoints(&src, 0u, wlen, &sink);
    if (SUCCEEDED(hr)) {
        for (uint32_t i = 0u; i < cp_count; ++i) {
            out_breaks[i] = wcan[cp_end[i]];
        }
    }

    free(wbuf);
    free(wcan);
    free(cp_end);
    return SUCCEEDED(hr);
}

} /* extern "C" */

#endif /* _WIN32 */
