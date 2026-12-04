/* PoC-T1: DirectWrite system font fallback and reference renderer implementation.
 * Experimental PoC code -- must not be referenced or copied by src/.
 * SPDX-License-Identifier: MIT */

#include "dwrite_fallback.h"
#include "png_writer.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#pragma warning(push, 0)
#include <windows.h>
#include <d2d1.h>
#include <dwrite_2.h>
#include <wincodec.h>
#pragma warning(pop)

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

std::wstring utf8_to_wide(const std::string &s)
{
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return std::wstring();
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::string wide_to_utf8(const wchar_t *ws, int len = -1)
{
    if (!ws || (len == 0)) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, ws, len, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    /* If len == -1, WideCharToMultiByte includes the NUL terminator. */
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws, len, out.data(), n, nullptr, nullptr);
    if (len == -1 && !out.empty() && out.back() == '\0') {
        out.pop_back();
    }
    return out;
}

class StackTextAnalysisSource final : public IDWriteTextAnalysisSource {
public:
    StackTextAnalysisSource(const wchar_t *text,
                            uint32_t length,
                            const wchar_t *locale,
                            DWRITE_READING_DIRECTION dir)
        : text_(text), length_(length), locale_(locale), dir_(dir) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override
    {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWriteTextAnalysisSource)) {
            *ppv = static_cast<IDWriteTextAnalysisSource *>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }

    HRESULT STDMETHODCALLTYPE GetTextAtPosition(UINT32 textPosition,
                                                const WCHAR **textString,
                                                UINT32 *textLength) override
    {
        if (textPosition >= length_) {
            *textString = nullptr;
            *textLength = 0;
            return S_OK;
        }
        *textString = text_ + textPosition;
        *textLength = length_ - textPosition;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetTextBeforePosition(UINT32 textPosition,
                                                    const WCHAR **textString,
                                                    UINT32 *textLength) override
    {
        if (textPosition == 0 || textPosition > length_) {
            *textString = nullptr;
            *textLength = 0;
            return S_OK;
        }
        *textString = text_;
        *textLength = textPosition;
        return S_OK;
    }

    DWRITE_READING_DIRECTION STDMETHODCALLTYPE GetParagraphReadingDirection() override
    {
        return dir_;
    }

    HRESULT STDMETHODCALLTYPE GetLocaleName(UINT32 textPosition,
                                            UINT32 *textLength,
                                            const WCHAR **localeName) override
    {
        *textLength = (textPosition < length_) ? (length_ - textPosition) : 0;
        *localeName = locale_;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetNumberSubstitution(UINT32 textPosition,
                                                    UINT32 *textLength,
                                                    IDWriteNumberSubstitution **numberSubstitution) override
    {
        *textLength = (textPosition < length_) ? (length_ - textPosition) : 0;
        *numberSubstitution = nullptr;
        return S_OK;
    }

private:
    const wchar_t *text_;
    uint32_t length_;
    const wchar_t *locale_;
    DWRITE_READING_DIRECTION dir_;
};

bool extract_font_file_info(IDWriteFont *font, FallbackMapResult *res)
{
    if (!font) return false;

    IDWriteFontFamily *family = nullptr;
    if (SUCCEEDED(font->GetFontFamily(&family)) && family) {
        IDWriteLocalizedStrings *names = nullptr;
        if (SUCCEEDED(family->GetFamilyNames(&names)) && names) {
            UINT32 idx = 0;
            BOOL exists = FALSE;
            names->FindLocaleName(L"en-us", &idx, &exists);
            if (!exists) idx = 0;
            UINT32 len = 0;
            if (SUCCEEDED(names->GetStringLength(idx, &len)) && len > 0) {
                std::wstring buf(len + 1, L'\0');
                if (SUCCEEDED(names->GetString(idx, buf.data(), len + 1))) {
                    res->family_name_utf8 = wide_to_utf8(buf.c_str(), static_cast<int>(len));
                }
            }
            names->Release();
        }
        family->Release();
    }

    IDWriteFontFace *face = nullptr;
    if (FAILED(font->CreateFontFace(&face)) || !face) {
        return false;
    }
    res->face_index = face->GetIndex();

    UINT32 file_count = 0;
    bool ok = false;
    if (SUCCEEDED(face->GetFiles(&file_count, nullptr)) && file_count > 0) {
        std::vector<IDWriteFontFile *> files(file_count, nullptr);
        if (SUCCEEDED(face->GetFiles(&file_count, files.data())) && files[0]) {
            const void *ref_key = nullptr;
            UINT32 ref_key_size = 0;
            if (SUCCEEDED(files[0]->GetReferenceKey(&ref_key, &ref_key_size))) {
                IDWriteFontFileLoader *loader = nullptr;
                if (SUCCEEDED(files[0]->GetLoader(&loader)) && loader) {
                    IDWriteLocalFontFileLoader *local_loader = nullptr;
                    if (SUCCEEDED(loader->QueryInterface(__uuidof(IDWriteLocalFontFileLoader),
                                                         reinterpret_cast<void **>(&local_loader))) &&
                        local_loader) {
                        UINT32 path_len = 0;
                        if (SUCCEEDED(local_loader->GetFilePathLengthFromKey(ref_key, ref_key_size, &path_len))) {
                            std::wstring wpath(path_len + 1, L'\0');
                            if (SUCCEEDED(local_loader->GetFilePathFromKey(ref_key, ref_key_size,
                                                                           wpath.data(), path_len + 1))) {
                                res->font_path_utf8 = wide_to_utf8(wpath.c_str(), static_cast<int>(path_len));
                                ok = !res->font_path_utf8.empty();
                            }
                        }
                        local_loader->Release();
                    }
                    loader->Release();
                }
            }
            for (IDWriteFontFile *f : files) {
                if (f) f->Release();
            }
        }
    }
    face->Release();
    return ok;
}

} /* namespace */

struct DWriteContext::Impl {
    bool com_inited = false;
    IDWriteFactory2 *dwrite = nullptr;
    IDWriteFontFallback *fallback = nullptr;
    IDWriteFontCollection *sys_fonts = nullptr;
    ID2D1Factory *d2d = nullptr;
    IWICImagingFactory *wic = nullptr;
};

DWriteContext::DWriteContext() = default;

DWriteContext::~DWriteContext()
{
    shutdown();
}

bool DWriteContext::init()
{
    if (impl_) return true;
    impl_ = new Impl();

    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (SUCCEEDED(hr)) {
        impl_->com_inited = true;
    } else if (hr != RPC_E_CHANGED_MODE) {
        shutdown();
        return false;
    }

    hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED,
                             __uuidof(IDWriteFactory2),
                             reinterpret_cast<IUnknown **>(&impl_->dwrite));
    if (FAILED(hr) || !impl_->dwrite) {
        shutdown();
        return false;
    }

    hr = impl_->dwrite->GetSystemFontFallback(&impl_->fallback);
    if (FAILED(hr) || !impl_->fallback) {
        shutdown();
        return false;
    }

    hr = impl_->dwrite->GetSystemFontCollection(&impl_->sys_fonts, FALSE);
    if (FAILED(hr) || !impl_->sys_fonts) {
        shutdown();
        return false;
    }

    hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, &impl_->d2d);
    if (FAILED(hr) || !impl_->d2d) {
        shutdown();
        return false;
    }

    hr = CoCreateInstance(CLSID_WICImagingFactory,
                          nullptr,
                          CLSCTX_INPROC_SERVER,
                          IID_PPV_ARGS(&impl_->wic));
    if (FAILED(hr) || !impl_->wic) {
        shutdown();
        return false;
    }

    return true;
}

void DWriteContext::shutdown()
{
    if (!impl_) return;
    if (impl_->wic) impl_->wic->Release();
    if (impl_->d2d) impl_->d2d->Release();
    if (impl_->sys_fonts) impl_->sys_fonts->Release();
    if (impl_->fallback) impl_->fallback->Release();
    if (impl_->dwrite) impl_->dwrite->Release();
    if (impl_->com_inited) CoUninitialize();
    delete impl_;
    impl_ = nullptr;
}

FallbackMapResult DWriteContext::map_characters(const std::u16string &utf16,
                                                uint32_t offset,
                                                const std::string &base_family,
                                                const std::string &locale,
                                                bool base_rtl) const
{
    FallbackMapResult res;
    if (!impl_ || !impl_->fallback || offset >= utf16.size()) return res;

    std::wstring wfamily = utf8_to_wide(base_family);
    std::wstring wlocale = utf8_to_wide(locale.empty() ? "en-US" : locale);
    const wchar_t *wtext = reinterpret_cast<const wchar_t *>(utf16.data());
    uint32_t total_len = static_cast<uint32_t>(utf16.size());
    uint32_t rem_len = total_len - offset;

    StackTextAnalysisSource source(wtext,
                                   total_len,
                                   wlocale.c_str(),
                                   base_rtl ? DWRITE_READING_DIRECTION_RIGHT_TO_LEFT
                                            : DWRITE_READING_DIRECTION_LEFT_TO_RIGHT);

    UINT32 mapped_len = 0;
    IDWriteFont *mapped_font = nullptr;
    FLOAT scale = 1.0f;

    HRESULT hr = impl_->fallback->MapCharacters(&source,
                                                offset,
                                                rem_len,
                                                impl_->sys_fonts,
                                                wfamily.empty() ? nullptr : wfamily.c_str(),
                                                DWRITE_FONT_WEIGHT_REGULAR,
                                                DWRITE_FONT_STYLE_NORMAL,
                                                DWRITE_FONT_STRETCH_NORMAL,
                                                &mapped_len,
                                                &mapped_font,
                                                &scale);
    if (SUCCEEDED(hr)) {
        res.mapped_utf16_len = mapped_len;
        res.scale = scale;
        if (mapped_font) {
            res.found = extract_font_file_info(mapped_font, &res);
            mapped_font->Release();
        }
    }
    return res;
}

FallbackMapResult DWriteContext::resolve_family(const std::string &family_name) const
{
    FallbackMapResult res;
    if (!impl_ || !impl_->sys_fonts) return res;
    std::wstring wfamily = utf8_to_wide(family_name);
    UINT32 idx = 0;
    BOOL exists = FALSE;
    if (SUCCEEDED(impl_->sys_fonts->FindFamilyName(wfamily.c_str(), &idx, &exists)) && exists) {
        IDWriteFontFamily *fam = nullptr;
        if (SUCCEEDED(impl_->sys_fonts->GetFontFamily(idx, &fam)) && fam) {
            IDWriteFont *font = nullptr;
            if (SUCCEEDED(fam->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_REGULAR,
                                                    DWRITE_FONT_STRETCH_NORMAL,
                                                    DWRITE_FONT_STYLE_NORMAL,
                                                    &font)) &&
                font) {
                res.found = extract_font_file_info(font, &res);
                font->Release();
            }
            fam->Release();
        }
    }
    return res;
}

bool DWriteContext::render_paragraph(const std::string &utf8_text,
                                     const std::string &base_family,
                                     const std::string &locale,
                                     bool base_rtl,
                                     float size_px,
                                     float max_width_px,
                                     int pad_px,
                                     RgbaImage *out_img,
                                     DWriteRenderMetrics *out_metrics) const
{
    if (!impl_ || !impl_->dwrite || !impl_->d2d || !impl_->wic || !out_img) return false;

    std::wstring wtext = utf8_to_wide(utf8_text);
    std::wstring wfamily = utf8_to_wide(base_family);
    std::wstring wlocale = utf8_to_wide(locale.empty() ? "en-US" : locale);

    IDWriteTextFormat *fmt = nullptr;
    HRESULT hr = impl_->dwrite->CreateTextFormat(wfamily.c_str(),
                                                 impl_->sys_fonts,
                                                 DWRITE_FONT_WEIGHT_REGULAR,
                                                 DWRITE_FONT_STYLE_NORMAL,
                                                 DWRITE_FONT_STRETCH_NORMAL,
                                                 size_px,
                                                 wlocale.c_str(),
                                                 &fmt);
    if (FAILED(hr) || !fmt) return false;

    fmt->SetReadingDirection(base_rtl ? DWRITE_READING_DIRECTION_RIGHT_TO_LEFT
                                      : DWRITE_READING_DIRECTION_LEFT_TO_RIGHT);
    fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);

    IDWriteTextLayout *layout = nullptr;
    hr = impl_->dwrite->CreateTextLayout(wtext.c_str(),
                                         static_cast<UINT32>(wtext.size()),
                                         fmt,
                                         max_width_px,
                                         10000.0f,
                                         &layout);
    fmt->Release();
    if (FAILED(hr) || !layout) return false;

    DWRITE_TEXT_METRICS tm{};
    layout->GetMetrics(&tm);
    if (out_metrics) {
        out_metrics->layout_width = tm.widthIncludingTrailingWhitespace;
        out_metrics->layout_height = tm.height;
        out_metrics->line_count = tm.lineCount;
    }

    int img_w = static_cast<int>(std::ceil(max_width_px)) + pad_px * 2;
    int img_h = std::max(32, static_cast<int>(std::ceil(tm.height)) + pad_px * 2);

    IWICBitmap *wic_bmp = nullptr;
    hr = impl_->wic->CreateBitmap(static_cast<UINT>(img_w),
                                  static_cast<UINT>(img_h),
                                  GUID_WICPixelFormat32bppPBGRA,
                                  WICBitmapCacheOnLoad,
                                  &wic_bmp);
    if (FAILED(hr) || !wic_bmp) {
        layout->Release();
        return false;
    }

    D2D1_RENDER_TARGET_PROPERTIES rt_props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f,
        96.0f);

    ID2D1RenderTarget *rt = nullptr;
    hr = impl_->d2d->CreateWicBitmapRenderTarget(wic_bmp, rt_props, &rt);
    if (FAILED(hr) || !rt) {
        wic_bmp->Release();
        layout->Release();
        return false;
    }

    rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

    ID2D1SolidColorBrush *brush = nullptr;
    hr = rt->CreateSolidColorBrush(D2D1::ColorF(0.08f, 0.08f, 0.10f, 1.0f), &brush);
    if (SUCCEEDED(hr) && brush) {
        rt->BeginDraw();
        rt->Clear(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f));
        rt->DrawTextLayout(D2D1::Point2F(static_cast<float>(pad_px), static_cast<float>(pad_px)),
                           layout,
                           brush,
                           D2D1_DRAW_TEXT_OPTIONS_NONE);
        hr = rt->EndDraw();
        brush->Release();
    }

    rt->Release();
    layout->Release();

    if (FAILED(hr)) {
        wic_bmp->Release();
        return false;
    }

    out_img->width = img_w;
    out_img->height = img_h;
    out_img->pixels.resize(static_cast<size_t>(img_w) * static_cast<size_t>(img_h) * 4u);

    WICRect rc = {0, 0, img_w, img_h};
    std::vector<uint8_t> bgra(out_img->pixels.size());
    hr = wic_bmp->CopyPixels(&rc,
                             static_cast<UINT>(img_w * 4),
                             static_cast<UINT>(bgra.size()),
                             bgra.data());
    wic_bmp->Release();
    if (FAILED(hr)) return false;

    for (size_t i = 0; i < bgra.size(); i += 4) {
        out_img->pixels[i + 0] = bgra[i + 2]; /* R */
        out_img->pixels[i + 1] = bgra[i + 1]; /* G */
        out_img->pixels[i + 2] = bgra[i + 0]; /* B */
        out_img->pixels[i + 3] = bgra[i + 3]; /* A */
    }
    return true;
}

bool DWriteContext::save_rgba_png(const std::string &utf8_path,
                                  int width,
                                  int height,
                                  const uint8_t *rgba_pixels) const
{
    if (!impl_ || !impl_->wic || width <= 0 || height <= 0 || !rgba_pixels) return false;

    std::wstring wpath = utf8_to_wide(utf8_path);
    IWICStream *stream = nullptr;
    HRESULT hr = impl_->wic->CreateStream(&stream);
    if (FAILED(hr) || !stream) return false;

    hr = stream->InitializeFromFilename(wpath.c_str(), GENERIC_WRITE);
    if (FAILED(hr)) {
        stream->Release();
        return false;
    }

    IWICBitmapEncoder *encoder = nullptr;
    hr = impl_->wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
    if (FAILED(hr) || !encoder) {
        stream->Release();
        return false;
    }

    hr = encoder->Initialize(stream, WICBitmapEncoderNoCache);
    IWICBitmapFrameEncode *frame = nullptr;
    if (SUCCEEDED(hr)) {
        hr = encoder->CreateNewFrame(&frame, nullptr);
    }
    if (SUCCEEDED(hr) && frame) {
        hr = frame->Initialize(nullptr);
    }
    if (SUCCEEDED(hr) && frame) {
        hr = frame->SetSize(static_cast<UINT>(width), static_cast<UINT>(height));
    }
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    if (SUCCEEDED(hr) && frame) {
        hr = frame->SetPixelFormat(&fmt);
    }
    if (SUCCEEDED(hr) && frame) {
        size_t total = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
        std::vector<uint8_t> bgra(total);
        for (size_t i = 0; i < total; i += 4) {
            bgra[i + 0] = rgba_pixels[i + 2];
            bgra[i + 1] = rgba_pixels[i + 1];
            bgra[i + 2] = rgba_pixels[i + 0];
            bgra[i + 3] = rgba_pixels[i + 3];
        }
        hr = frame->WritePixels(static_cast<UINT>(height),
                                static_cast<UINT>(width * 4),
                                static_cast<UINT>(total),
                                bgra.data());
    }
    if (SUCCEEDED(hr) && frame) {
        hr = frame->Commit();
    }
    if (SUCCEEDED(hr)) {
        hr = encoder->Commit();
    }
    if (frame) frame->Release();
    encoder->Release();
    stream->Release();
    return SUCCEEDED(hr);
}

bool poc_save_rgba_png(const std::string &utf8_path,
                       int width,
                       int height,
                       const uint8_t *rgba_pixels)
{
    DWriteContext ctx;
    if (!ctx.init()) return false;
    return ctx.save_rgba_png(utf8_path, width, height, rgba_pixels);
}

std::u16string poc_utf8_to_utf16(const std::string &utf8, std::vector<size_t> *out_u16_to_u8_byte)
{
    std::u16string out;
    out.reserve(utf8.size());
    if (out_u16_to_u8_byte) {
        out_u16_to_u8_byte->clear();
        out_u16_to_u8_byte->reserve(utf8.size() + 1);
    }

    size_t i = 0;
    const size_t n = utf8.size();
    while (i < n) {
        size_t start = i;
        uint8_t c = static_cast<uint8_t>(utf8[i]);
        uint32_t cp = 0xFFFDu;
        if (c < 0x80u) {
            cp = c;
            i += 1;
        } else if ((c & 0xE0u) == 0xC0u && i + 1 < n) {
            cp = ((c & 0x1Fu) << 6) | (static_cast<uint8_t>(utf8[i + 1]) & 0x3Fu);
            i += 2;
        } else if ((c & 0xF0u) == 0xE0u && i + 2 < n) {
            cp = ((c & 0x0Fu) << 12) |
                 ((static_cast<uint8_t>(utf8[i + 1]) & 0x3Fu) << 6) |
                 (static_cast<uint8_t>(utf8[i + 2]) & 0x3Fu);
            i += 3;
        } else if ((c & 0xF8u) == 0xF0u && i + 3 < n) {
            cp = ((c & 0x07u) << 18) |
                 ((static_cast<uint8_t>(utf8[i + 1]) & 0x3Fu) << 12) |
                 ((static_cast<uint8_t>(utf8[i + 2]) & 0x3Fu) << 6) |
                 (static_cast<uint8_t>(utf8[i + 3]) & 0x3Fu);
            i += 4;
        } else {
            i += 1;
        }

        if (cp <= 0xFFFFu) {
            out.push_back(static_cast<char16_t>(cp));
            if (out_u16_to_u8_byte) out_u16_to_u8_byte->push_back(start);
        } else {
            uint32_t v = cp - 0x10000u;
            out.push_back(static_cast<char16_t>(0xD800u + (v >> 10)));
            out.push_back(static_cast<char16_t>(0xDC00u + (v & 0x3FFu)));
            if (out_u16_to_u8_byte) {
                out_u16_to_u8_byte->push_back(start);
                out_u16_to_u8_byte->push_back(start);
            }
        }
    }
    if (out_u16_to_u8_byte) out_u16_to_u8_byte->push_back(n);
    return out;
}
