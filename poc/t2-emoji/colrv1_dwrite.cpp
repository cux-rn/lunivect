/* PoC-T2: Scheme B - Windows DirectWrite / Direct2D (ID2D1DeviceContext7) COLRv1 rasterizer + WIC PNG writer.
 * Experimental PoC code -- must not be referenced or copied by src/.
 * SPDX-License-Identifier: MIT */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d2d1_3.h>
#include <dwrite_3.h>
#include <wincodec.h>

#include "colrv1_dwrite.h"

#include <algorithm>
#include <cstring>

static const GUID kIidWicFactory      = {0xec5ec8a9, 0xc395, 0x4314, {0x9c, 0x77, 0x54, 0xd7, 0xa9, 0x35, 0xff, 0x70}};
static const GUID kIidD2dFactory1     = {0xbb12d362, 0xdaee, 0x4b9a, {0xaa, 0x1d, 0x14, 0xba, 0x40, 0x1c, 0xfa, 0x1f}};
static const GUID kIidD2dDc7          = {0xec891cf7, 0x9b69, 0x4851, {0x9d, 0xef, 0x4e, 0x09, 0x15, 0x77, 0x1e, 0x62}};
static const GUID kIidDWriteFactory   = {0xb859ee5a, 0xd838, 0x4b5b, {0xa2, 0xe8, 0x1a, 0xdc, 0x7d, 0x93, 0xdb, 0x48}};
static const GUID kIidDWriteFactory8  = {0xee0a7fb5, 0xdef4, 0x4c23, {0xa4, 0x54, 0xc9, 0xc7, 0xdc, 0x87, 0x83, 0x98}};

struct PocDwContext {
    IWICImagingFactory *wic = nullptr;
    ID2D1Factory1 *d2d_factory = nullptr;
    IDWriteFactory *dw_factory = nullptr;
    IDWriteFactory8 *dw_factory8 = nullptr;
    IDWriteFontFile *font_file = nullptr;
    IDWriteFontFace *font_face = nullptr;

    /* Reusable WIC render target for per-glyph rendering (recreated only when size changes). */
    int target_w = 0;
    int target_h = 0;
    IWICBitmap *wic_bitmap = nullptr;
    ID2D1RenderTarget *rt = nullptr;
    ID2D1DeviceContext7 *dc7 = nullptr;
    ID2D1SolidColorBrush *black_brush = nullptr;

    PocDwInfo info;
};

static void release_target(PocDwContext *ctx)
{
    if (ctx->black_brush) { ctx->black_brush->Release(); ctx->black_brush = nullptr; }
    if (ctx->dc7) { ctx->dc7->Release(); ctx->dc7 = nullptr; }
    if (ctx->rt) { ctx->rt->Release(); ctx->rt = nullptr; }
    if (ctx->wic_bitmap) { ctx->wic_bitmap->Release(); ctx->wic_bitmap = nullptr; }
    ctx->target_w = 0;
    ctx->target_h = 0;
}

static bool ensure_target(PocDwContext *ctx, int w, int h)
{
    if (ctx->target_w == w && ctx->target_h == h && ctx->rt != nullptr) return true;
    release_target(ctx);

    HRESULT hr = ctx->wic->CreateBitmap(static_cast<UINT>(w), static_cast<UINT>(h),
                                        GUID_WICPixelFormat32bppPBGRA,
                                        WICBitmapCacheOnDemand, &ctx->wic_bitmap);
    if (FAILED(hr)) return false;

    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    hr = ctx->d2d_factory->CreateWicBitmapRenderTarget(ctx->wic_bitmap, &props, &ctx->rt);
    if (FAILED(hr)) {
        release_target(ctx);
        return false;
    }

    ctx->rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    hr = ctx->rt->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::Black), &ctx->black_brush);
    if (FAILED(hr)) {
        release_target(ctx);
        return false;
    }

    if (SUCCEEDED(ctx->rt->QueryInterface(kIidD2dDc7, reinterpret_cast<void **>(&ctx->dc7)))) {
        ctx->info.has_dc7 = true;
        ctx->info.paint_feature_level = static_cast<int>(ctx->dc7->GetPaintFeatureLevel());
    }

    ctx->target_w = w;
    ctx->target_h = h;
    return true;
}

PocDwContext *poc_dw_create(const std::wstring &font_path, PocDwInfo &out_info)
{
    out_info = PocDwInfo{};
    PocDwContext *ctx = new PocDwContext();

    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  kIidWicFactory, reinterpret_cast<void **>(&ctx->wic));
    if (FAILED(hr)) { poc_dw_destroy(ctx); return nullptr; }

    D2D1_FACTORY_OPTIONS opts = {};
    hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, kIidD2dFactory1, &opts,
                           reinterpret_cast<void **>(&ctx->d2d_factory));
    if (FAILED(hr)) { poc_dw_destroy(ctx); return nullptr; }

    hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, kIidDWriteFactory,
                             reinterpret_cast<IUnknown **>(&ctx->dw_factory));
    if (FAILED(hr)) { poc_dw_destroy(ctx); return nullptr; }

    if (SUCCEEDED(ctx->dw_factory->QueryInterface(kIidDWriteFactory8,
                                                  reinterpret_cast<void **>(&ctx->dw_factory8)))) {
        ctx->info.has_factory8 = true;
    }

    hr = ctx->dw_factory->CreateFontFileReference(font_path.c_str(), nullptr, &ctx->font_file);
    if (FAILED(hr)) { poc_dw_destroy(ctx); return nullptr; }

    IDWriteFontFile *files[1] = {ctx->font_file};
    hr = ctx->dw_factory->CreateFontFace(DWRITE_FONT_FACE_TYPE_TRUETYPE, 1, files, 0,
                                         DWRITE_FONT_SIMULATIONS_NONE, &ctx->font_face);
    if (FAILED(hr)) { poc_dw_destroy(ctx); return nullptr; }

    if (!ensure_target(ctx, 64, 64)) {
        poc_dw_destroy(ctx);
        return nullptr;
    }

    out_info = ctx->info;
    return ctx;
}

void poc_dw_destroy(PocDwContext *ctx)
{
    if (!ctx) return;
    release_target(ctx);
    if (ctx->font_face) ctx->font_face->Release();
    if (ctx->font_file) ctx->font_file->Release();
    if (ctx->dw_factory8) ctx->dw_factory8->Release();
    if (ctx->dw_factory) ctx->dw_factory->Release();
    if (ctx->d2d_factory) ctx->d2d_factory->Release();
    if (ctx->wic) ctx->wic->Release();
    delete ctx;
}

static bool copy_wic_pbgra_to_prgba(IWICBitmap *bm, int w, int h, PocRgbaImage &out_img)
{
    out_img.width = w;
    out_img.height = h;
    out_img.pixels.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);

    WICRect rc = {0, 0, w, h};
    IWICBitmapLock *lock = nullptr;
    if (FAILED(bm->Lock(&rc, WICBitmapLockRead, &lock))) return false;
    UINT stride = 0, buf_sz = 0;
    BYTE *ptr = nullptr;
    HRESULT hr = lock->GetStride(&stride);
    if (SUCCEEDED(hr)) hr = lock->GetDataPointer(&buf_sz, &ptr);
    if (SUCCEEDED(hr) && ptr != nullptr) {
        for (int y = 0; y < h; ++y) {
            const uint8_t *src = ptr + static_cast<size_t>(y) * static_cast<size_t>(stride);
            uint8_t *dst = out_img.pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * 4u;
            for (int x = 0; x < w; ++x) {
                dst[x * 4 + 0] = src[x * 4 + 2]; /* R */
                dst[x * 4 + 1] = src[x * 4 + 1]; /* G */
                dst[x * 4 + 2] = src[x * 4 + 0]; /* B */
                dst[x * 4 + 3] = src[x * 4 + 3]; /* A */
            }
        }
    }
    lock->Release();
    return SUCCEEDED(hr);
}

bool poc_dw_render_color_glyph(PocDwContext *ctx,
                               uint32_t glyph_id,
                               float size_px,
                               int canvas_w,
                               int canvas_h,
                               float base_x,
                               float base_y,
                               PocRgbaImage &out_img,
                               uint32_t *out_dw_image_format)
{
    if (out_dw_image_format) *out_dw_image_format = 0u;
    if (!ctx || !ensure_target(ctx, canvas_w, canvas_h)) return false;

    UINT16 gidx = static_cast<UINT16>(glyph_id);
    FLOAT adv = 0.0f;
    DWRITE_GLYPH_OFFSET off = {0.0f, 0.0f};
    DWRITE_GLYPH_RUN run = {};
    run.fontFace = ctx->font_face;
    run.fontEmSize = size_px;
    run.glyphCount = 1;
    run.glyphIndices = &gidx;
    run.glyphAdvances = &adv;
    run.glyphOffsets = &off;
    run.isSideways = FALSE;
    run.bidiLevel = 0;

    if (out_dw_image_format != nullptr && ctx->dw_factory8 != nullptr) {
        IDWriteColorGlyphRunEnumerator1 *en = nullptr;
        DWRITE_GLYPH_IMAGE_FORMATS desired =
            DWRITE_GLYPH_IMAGE_FORMATS_TRUETYPE |
            DWRITE_GLYPH_IMAGE_FORMATS_CFF |
            DWRITE_GLYPH_IMAGE_FORMATS_COLR |
            DWRITE_GLYPH_IMAGE_FORMATS_COLR_PAINT_TREE |
            DWRITE_GLYPH_IMAGE_FORMATS_PNG |
            DWRITE_GLYPH_IMAGE_FORMATS_JPEG |
            DWRITE_GLYPH_IMAGE_FORMATS_TIFF |
            DWRITE_GLYPH_IMAGE_FORMATS_PREMULTIPLIED_B8G8R8A8;
        HRESULT hr = ctx->dw_factory8->TranslateColorGlyphRun(
            D2D1::Point2F(base_x, base_y), &run, nullptr, desired,
            DWRITE_PAINT_FEATURE_LEVEL_COLR_V1, DWRITE_MEASURING_MODE_NATURAL,
            nullptr, 0, &en);
        if (SUCCEEDED(hr) && en != nullptr) {
            BOOL has_run = FALSE;
            if (SUCCEEDED(en->MoveNext(&has_run)) && has_run) {
                const DWRITE_COLOR_GLYPH_RUN1 *cr = nullptr;
                if (SUCCEEDED(en->GetCurrentRun(&cr)) && cr != nullptr) {
                    *out_dw_image_format = static_cast<uint32_t>(cr->glyphImageFormat);
                }
            }
            en->Release();
        }
    }

    ctx->rt->BeginDraw();
    ctx->rt->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
    if (ctx->dc7 != nullptr) {
        ctx->dc7->DrawGlyphRunWithColorSupport(
            D2D1::Point2F(base_x, base_y), &run, nullptr, ctx->black_brush, nullptr,
            0, DWRITE_MEASURING_MODE_NATURAL, D2D1_COLOR_BITMAP_GLYPH_SNAP_OPTION_DEFAULT);
    } else {
        ctx->rt->DrawGlyphRun(D2D1::Point2F(base_x, base_y), &run, ctx->black_brush,
                              DWRITE_MEASURING_MODE_NATURAL);
    }
    HRESULT hr = ctx->rt->EndDraw();
    if (FAILED(hr)) return false;

    return copy_wic_pbgra_to_prgba(ctx->wic_bitmap, canvas_w, canvas_h, out_img);
}

bool poc_dw_render_batch_atlas(PocDwContext *ctx,
                               const std::vector<uint32_t> &glyph_ids,
                               float size_px,
                               int cell_w,
                               int cell_h,
                               int cols,
                               float base_x,
                               float base_y,
                               PocRgbaImage &out_atlas)
{
    if (!ctx || glyph_ids.empty() || cols <= 0) return false;
    int rows = static_cast<int>((glyph_ids.size() + static_cast<size_t>(cols) - 1u) / static_cast<size_t>(cols));
    int aw = cols * cell_w;
    int ah = rows * cell_h;
    if (!ensure_target(ctx, aw, ah)) return false;

    ctx->rt->BeginDraw();
    ctx->rt->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
    for (size_t i = 0; i < glyph_ids.size(); ++i) {
        int col = static_cast<int>(i) % cols;
        int row = static_cast<int>(i) / cols;
        UINT16 gidx = static_cast<UINT16>(glyph_ids[i]);
        FLOAT adv = 0.0f;
        DWRITE_GLYPH_OFFSET off = {0.0f, 0.0f};
        DWRITE_GLYPH_RUN run = {};
        run.fontFace = ctx->font_face;
        run.fontEmSize = size_px;
        run.glyphCount = 1;
        run.glyphIndices = &gidx;
        run.glyphAdvances = &adv;
        run.glyphOffsets = &off;

        D2D1_RECT_F clip_rc = D2D1::RectF(
            static_cast<FLOAT>(col * cell_w), static_cast<FLOAT>(row * cell_h),
            static_cast<FLOAT>((col + 1) * cell_w), static_cast<FLOAT>((row + 1) * cell_h));
        ctx->rt->PushAxisAlignedClip(clip_rc, D2D1_ANTIALIAS_MODE_ALIASED);
        D2D1_POINT_2F origin = D2D1::Point2F(
            static_cast<FLOAT>(col * cell_w) + base_x,
            static_cast<FLOAT>(row * cell_h) + base_y);
        if (ctx->dc7 != nullptr) {
            ctx->dc7->DrawGlyphRunWithColorSupport(
                origin, &run, nullptr, ctx->black_brush, nullptr,
                0, DWRITE_MEASURING_MODE_NATURAL, D2D1_COLOR_BITMAP_GLYPH_SNAP_OPTION_DEFAULT);
        } else {
            ctx->rt->DrawGlyphRun(origin, &run, ctx->black_brush, DWRITE_MEASURING_MODE_NATURAL);
        }
        ctx->rt->PopAxisAlignedClip();
    }
    HRESULT hr = ctx->rt->EndDraw();
    if (FAILED(hr)) return false;

    return copy_wic_pbgra_to_prgba(ctx->wic_bitmap, aw, ah, out_atlas);
}

bool poc_save_rgba_png(const std::string &utf8_path,
                       int width,
                       int height,
                       const uint8_t *rgba_pixels)
{
    if (width <= 0 || height <= 0 || rgba_pixels == nullptr) return false;
    int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8_path.c_str(), -1, nullptr, 0);
    if (wlen <= 0) return false;
    std::wstring wpath(static_cast<size_t>(wlen), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8_path.c_str(), -1, &wpath[0], wlen);
    if (!wpath.empty() && wpath.back() == L'\0') wpath.pop_back();

    IWICImagingFactory *wic = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                kIidWicFactory, reinterpret_cast<void **>(&wic)))) {
        return false;
    }
    IWICStream *stream = nullptr;
    IWICBitmapEncoder *encoder = nullptr;
    IWICBitmapFrameEncode *frame = nullptr;
    bool ok = false;

    if (SUCCEEDED(wic->CreateStream(&stream)) &&
        SUCCEEDED(stream->InitializeFromFilename(wpath.c_str(), GENERIC_WRITE)) &&
        SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
        SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) &&
        SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) &&
        SUCCEEDED(frame->Initialize(nullptr)) &&
        SUCCEEDED(frame->SetSize(static_cast<UINT>(width), static_cast<UINT>(height)))) {
        WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
        if (SUCCEEDED(frame->SetPixelFormat(&fmt))) {
            std::vector<uint8_t> bgra(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u);
            for (size_t i = 0; i < static_cast<size_t>(width) * static_cast<size_t>(height); ++i) {
                bgra[i * 4 + 0] = rgba_pixels[i * 4 + 2];
                bgra[i * 4 + 1] = rgba_pixels[i * 4 + 1];
                bgra[i * 4 + 2] = rgba_pixels[i * 4 + 0];
                bgra[i * 4 + 3] = rgba_pixels[i * 4 + 3];
            }
            if (SUCCEEDED(frame->WritePixels(static_cast<UINT>(height), static_cast<UINT>(width * 4),
                                             static_cast<UINT>(bgra.size()), bgra.data())) &&
                SUCCEEDED(frame->Commit()) &&
                SUCCEEDED(encoder->Commit())) {
                ok = true;
            }
        }
    }

    if (frame) frame->Release();
    if (encoder) encoder->Release();
    if (stream) stream->Release();
    wic->Release();
    return ok;
}
