/*
 * PoC-9: Windows Media Foundation + D3D11 NV12 zero-copy hardware decode,
 * dual-SRV (R8 + R8G8) YUV->RGB shader render, software fallback, device-loss
 * recovery (D3D11On12 RemoveDevice), and MF codec inventory probe (T4-POC-02).
 *
 * Experimental PoC code only; never referenced or copied into src/.
 * SPDX-License-Identifier: MIT
 */
#include <windows.h>
#include <d3d11.h>
#include <d3d11_4.h>
#include <d3d11on12.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <propvarutil.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

/* AV1 MF subtype GUID (not always declared in older SDK headers): {31305641-0000-0010-8000-00AA00389B71} */
static const GUID K_MFVIDEOFORMAT_AV1 = {
    0x31305641u, 0x0000u, 0x0010u, { 0x80u, 0x00u, 0x00u, 0xAAu, 0x00u, 0x38u, 0x9Bu, 0x71u }
};

static double qpc_now_ms()
{
    static LARGE_INTEGER freq = {};
    if (freq.QuadPart == 0) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER now = {};
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart * 1000.0 / (double)freq.QuadPart;
}

static std::string wide_to_utf8(const wchar_t *ws)
{
    if (!ws || !ws[0]) return "";
    int need = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
    if (need <= 1) return "";
    std::string out((size_t)(need - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws, -1, &out[0], need, nullptr, nullptr);
    return out;
}

static std::string json_escape(const std::string &s)
{
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c < 0x20u) {
            char buf[8];
            snprintf(buf, sizeof(buf), "\\u%04x", (unsigned)c);
            out += buf;
        } else {
            out.push_back((char)c);
        }
    }
    return out;
}

struct Stats {
    double p50 = 0.0;
    double p95 = 0.0;
    double max_v = 0.0;
    double mean = 0.0;
    size_t n = 0;
};

static Stats compute_stats(std::vector<double> vals)
{
    Stats st;
    st.n = vals.size();
    if (vals.empty()) return st;
    std::sort(vals.begin(), vals.end());
    double sum = 0.0;
    for (double v : vals) sum += v;
    st.mean = sum / (double)vals.size();
    st.p50 = vals[vals.size() / 2];
    size_t idx95 = (size_t)((double)(vals.size() - 1) * 0.95);
    st.p95 = vals[idx95];
    st.max_v = vals.back();
    return st;
}

/* ==== 1. Media Foundation Codec Capability Probe ============================================ */

struct CodecCap {
    const char *name;
    GUID subtype;
    std::vector<std::string> sw_decoders;
    std::vector<std::string> hw_decoders;
    std::vector<std::string> sw_encoders;
    std::vector<std::string> hw_encoders;
};

static std::vector<std::string> enum_mfts(const GUID &category, const GUID &subtype, bool is_decoder, bool hardware)
{
    std::vector<std::string> names;
    MFT_REGISTER_TYPE_INFO ti = { MFMediaType_Video, subtype };
    UINT32 flags = hardware
        ? (MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER)
        : (MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER);
    IMFActivate **acts = nullptr;
    UINT32 count = 0;
    HRESULT hr = MFTEnumEx(
        category, flags,
        is_decoder ? &ti : nullptr,
        is_decoder ? nullptr : &ti,
        &acts, &count);
    if (SUCCEEDED(hr) && acts) {
        for (UINT32 i = 0; i < count; ++i) {
            wchar_t *fname = nullptr;
            UINT32 flen = 0;
            if (SUCCEEDED(acts[i]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &fname, &flen)) && fname) {
                names.push_back(wide_to_utf8(fname));
                CoTaskMemFree(fname);
            } else {
                names.push_back("<unnamed MFT>");
            }
            acts[i]->Release();
        }
        CoTaskMemFree(acts);
    }
    return names;
}

static std::vector<CodecCap> probe_mf_codecs()
{
    std::vector<CodecCap> caps = {
        { "H.264", MFVideoFormat_H264, {}, {}, {}, {} },
        { "HEVC",  MFVideoFormat_HEVC, {}, {}, {}, {} },
        { "VP9",   MFVideoFormat_VP90, {}, {}, {}, {} },
        { "AV1",   K_MFVIDEOFORMAT_AV1, {}, {}, {}, {} },
        { "MJPEG", MFVideoFormat_MJPG, {}, {}, {}, {} },
        { "WMV3",  MFVideoFormat_WMV3, {}, {}, {}, {} },
        { "MP4V",  MFVideoFormat_MP4V, {}, {}, {}, {} },
    };
    for (auto &c : caps) {
        c.sw_decoders = enum_mfts(MFT_CATEGORY_VIDEO_DECODER, c.subtype, true, false);
        c.hw_decoders = enum_mfts(MFT_CATEGORY_VIDEO_DECODER, c.subtype, true, true);
        c.sw_encoders = enum_mfts(MFT_CATEGORY_VIDEO_ENCODER, c.subtype, false, false);
        c.hw_encoders = enum_mfts(MFT_CATEGORY_VIDEO_ENCODER, c.subtype, false, true);
    }
    return caps;
}

/* ==== 2. Synthetic BT.709 Limited-Range NV12 Color-Bar MP4 Generator ======================== */

/* BT.709 limited-range YCbCr for 4 vertical quadrant bars:
 * Q0 (left):  Red   (235, 16, 16)  -> Y=63,  U=102, V=240
 * Q1:         Green (16, 235, 16)  -> Y=173, U=42,  V=26
 * Q2:         Blue  (16, 16, 235)  -> Y=32,  U=240, V=118
 * Q3 (right): White (235,235,235)  -> Y=235, U=128, V=128
 */
static void fill_bt709_nv12_bars(uint8_t *nv12, uint32_t w, uint32_t h, uint32_t frame_idx)
{
    static const uint8_t K_Y[4] = { 63u, 173u, 32u, 235u };
    static const uint8_t K_U[4] = { 102u, 42u, 240u, 128u };
    static const uint8_t K_V[4] = { 240u, 26u, 118u, 128u };
    uint32_t qw = w / 4u;
    uint8_t *y_plane = nv12;
    uint8_t *uv_plane = nv12 + (size_t)w * h;

    for (uint32_t y = 0; y < h; ++y) {
        uint8_t *row = y_plane + (size_t)y * w;
        for (uint32_t x = 0; x < w; ++x) {
            uint32_t q = std::min(x / qw, 3u);
            row[x] = K_Y[q];
        }
    }
    /* Small animated marker strip near bottom-left (outside quadrant centers) so frames differ. */
    uint32_t bar_x = (frame_idx * 8u) % (w - 32u);
    for (uint32_t y = h - 16u; y < h - 4u; ++y) {
        memset(y_plane + (size_t)y * w + bar_x, 220, 24u);
    }
    for (uint32_t y = 0; y < h / 2u; ++y) {
        uint8_t *row = uv_plane + (size_t)y * w;
        for (uint32_t x = 0; x < w; x += 2u) {
            uint32_t q = std::min(x / qw, 3u);
            row[x + 0u] = K_U[q];
            row[x + 1u] = K_V[q];
        }
    }
}

struct SynthResult {
    bool ok = false;
    std::string codec_used;
    HRESULT hr = S_OK;
    double encode_ms = 0.0;
    uint32_t frames = 0;
    uint64_t file_bytes = 0;
};

static SynthResult synthesize_test_video(const std::wstring &path, uint32_t w, uint32_t h, uint32_t fps, uint32_t frame_count)
{
    SynthResult sr;
    double t0 = qpc_now_ms();
    ComPtr<IMFAttributes> attr;
    MFCreateAttributes(&attr, 2);
    if (attr) attr->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);

    ComPtr<IMFSinkWriter> writer;
    HRESULT hr = MFCreateSinkWriterFromURL(path.c_str(), nullptr, attr.Get(), &writer);
    if (FAILED(hr)) {
        sr.hr = hr;
        return sr;
    }

    const GUID try_codecs[2] = { MFVideoFormat_H264, MFVideoFormat_WMV3 };
    const char *try_names[2] = { "H.264", "WMV3" };
    DWORD stream_idx = 0;
    bool added = false;

    for (int ci = 0; ci < 2 && !added; ++ci) {
        ComPtr<IMFMediaType> out_mt;
        if (FAILED(MFCreateMediaType(&out_mt))) continue;
        out_mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        out_mt->SetGUID(MF_MT_SUBTYPE, try_codecs[ci]);
        out_mt->SetUINT32(MF_MT_AVG_BITRATE, 4000000u);
        out_mt->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(out_mt.Get(), MF_MT_FRAME_SIZE, w, h);
        MFSetAttributeRatio(out_mt.Get(), MF_MT_FRAME_RATE, fps, 1u);
        MFSetAttributeRatio(out_mt.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1u, 1u);
        out_mt->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
        out_mt->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
        hr = writer->AddStream(out_mt.Get(), &stream_idx);
        if (SUCCEEDED(hr)) {
            ComPtr<IMFMediaType> in_mt;
            MFCreateMediaType(&in_mt);
            in_mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            in_mt->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
            in_mt->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
            MFSetAttributeSize(in_mt.Get(), MF_MT_FRAME_SIZE, w, h);
            MFSetAttributeRatio(in_mt.Get(), MF_MT_FRAME_RATE, fps, 1u);
            MFSetAttributeRatio(in_mt.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1u, 1u);
            in_mt->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
            in_mt->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
            hr = writer->SetInputMediaType(stream_idx, in_mt.Get(), nullptr);
            if (SUCCEEDED(hr)) {
                sr.codec_used = try_names[ci];
                added = true;
            }
        }
    }
    if (!added) {
        sr.hr = hr;
        return sr;
    }

    hr = writer->BeginWriting();
    if (FAILED(hr)) {
        sr.hr = hr;
        return sr;
    }

    const size_t nv12_size = (size_t)w * h * 3u / 2u;
    std::vector<uint8_t> nv12(nv12_size);
    const LONGLONG frame_dur = 10000000LL / (LONGLONG)fps;

    for (uint32_t i = 0; i < frame_count; ++i) {
        fill_bt709_nv12_bars(nv12.data(), w, h, i);
        ComPtr<IMFMediaBuffer> buf;
        hr = MFCreateMemoryBuffer((DWORD)nv12_size, &buf);
        if (FAILED(hr)) break;
        BYTE *dst = nullptr;
        hr = buf->Lock(&dst, nullptr, nullptr);
        if (FAILED(hr)) break;
        memcpy(dst, nv12.data(), nv12_size);
        buf->Unlock();
        buf->SetCurrentLength((DWORD)nv12_size);

        ComPtr<IMFSample> sample;
        hr = MFCreateSample(&sample);
        if (FAILED(hr)) break;
        sample->AddBuffer(buf.Get());
        sample->SetSampleTime((LONGLONG)i * frame_dur);
        sample->SetSampleDuration(frame_dur);
        hr = writer->WriteSample(stream_idx, sample.Get());
        if (FAILED(hr)) break;
        sr.frames++;
    }
    if (SUCCEEDED(hr)) hr = writer->Finalize();
    sr.hr = hr;
    sr.ok = SUCCEEDED(hr) && sr.frames == frame_count;
    sr.encode_ms = qpc_now_ms() - t0;

    WIN32_FILE_ATTRIBUTE_DATA fad = {};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
        sr.file_bytes = ((uint64_t)fad.nFileSizeHigh << 32) | (uint64_t)fad.nFileSizeLow;
    }
    return sr;
}

/* ==== 3. D3D11 Dual-SRV (R8 + R8G8) BT.709 YUV->RGB Renderer ================================ */

static const char K_VS_HLSL[] = R"(
struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};
VSOut main(uint vid : SV_VertexID) {
    VSOut o;
    float2 p = float2((vid == 1) ? 3.0 : -1.0, (vid == 2) ? -3.0 : 1.0);
    o.pos = float4(p, 0.0, 1.0);
    o.uv  = float2((p.x + 1.0) * 0.5, (1.0 - p.y) * 0.5);
    return o;
}
)";

static const char K_PS_HLSL[] = R"(
Texture2D<float>  texY  : register(t0);
Texture2D<float2> texUV : register(t1);
SamplerState      samp  : register(s0);
float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float  y_raw  = texY.Sample(samp, uv);
    float2 uv_raw = texUV.Sample(samp, uv);
    float y  = (y_raw - (16.0 / 255.0)) * (255.0 / 219.0);
    float cb = (uv_raw.x - (128.0 / 255.0)) * (255.0 / 224.0);
    float cr = (uv_raw.y - (128.0 / 255.0)) * (255.0 / 224.0);
    // BT.709 limited-range -> RGB
    float r = saturate(y + 1.5748 * cr);
    float g = saturate(y - 0.187324 * cb - 0.468124 * cr);
    float b = saturate(y + 1.8556 * cb);
    return float4(r, g, b, 1.0);
}
)";

typedef HRESULT(WINAPI *PfnD3DCompile)(
    LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO *, ID3DInclude *,
    LPCSTR, LPCSTR, UINT, UINT, ID3DBlob **, ID3DBlob **);

struct YuvRenderer {
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11SamplerState> samp;
    ComPtr<ID3D11Texture2D> nv12_srv_tex;
    ComPtr<ID3D11ShaderResourceView> srv_y;
    ComPtr<ID3D11ShaderResourceView> srv_uv;
    ComPtr<ID3D11Texture2D> rt_tex;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11Texture2D> staging_tex;
    uint32_t w = 0, h = 0;

    bool init(ID3D11Device *d, ID3D11DeviceContext *c, uint32_t width, uint32_t height)
    {
        dev = d;
        ctx = c;
        w = width;
        h = height;

        HMODULE hcomp = LoadLibraryW(L"d3dcompiler_47.dll");
        if (!hcomp) return false;
        auto fn_compile = (PfnD3DCompile)(void *)GetProcAddress(hcomp, "D3DCompile");
        if (!fn_compile) return false;

        ComPtr<ID3DBlob> vsb, psb, err;
        if (FAILED(fn_compile(K_VS_HLSL, sizeof(K_VS_HLSL) - 1, "vs", nullptr, nullptr, "main", "vs_4_0", 0, 0, &vsb, &err)))
            return false;
        if (FAILED(fn_compile(K_PS_HLSL, sizeof(K_PS_HLSL) - 1, "ps", nullptr, nullptr, "main", "ps_4_0", 0, 0, &psb, &err)))
            return false;
        if (FAILED(dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs)))
            return false;
        if (FAILED(dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps)))
            return false;

        D3D11_SAMPLER_DESC sd = {};
        sd.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        if (FAILED(dev->CreateSamplerState(&sd, &samp))) return false;

        /* Reusable 1-slice NV12 texture with D3D11_BIND_SHADER_RESOURCE for GPU-local copy or CPU upload. */
        D3D11_TEXTURE2D_DESC nd = {};
        nd.Width = w;
        nd.Height = h;
        nd.MipLevels = 1;
        nd.ArraySize = 1;
        nd.Format = DXGI_FORMAT_NV12;
        nd.SampleDesc.Count = 1;
        nd.Usage = D3D11_USAGE_DEFAULT;
        nd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(dev->CreateTexture2D(&nd, nullptr, &nv12_srv_tex))) return false;

        D3D11_SHADER_RESOURCE_VIEW_DESC yv = {};
        yv.Format = DXGI_FORMAT_R8_UNORM;
        yv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        yv.Texture2D.MipLevels = 1;
        if (FAILED(dev->CreateShaderResourceView(nv12_srv_tex.Get(), &yv, &srv_y))) return false;

        D3D11_SHADER_RESOURCE_VIEW_DESC uvv = {};
        uvv.Format = DXGI_FORMAT_R8G8_UNORM;
        uvv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        uvv.Texture2D.MipLevels = 1;
        if (FAILED(dev->CreateShaderResourceView(nv12_srv_tex.Get(), &uvv, &srv_uv))) return false;

        D3D11_TEXTURE2D_DESC rtd = {};
        rtd.Width = w;
        rtd.Height = h;
        rtd.MipLevels = 1;
        rtd.ArraySize = 1;
        rtd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        rtd.SampleDesc.Count = 1;
        rtd.Usage = D3D11_USAGE_DEFAULT;
        rtd.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(dev->CreateTexture2D(&rtd, nullptr, &rt_tex))) return false;
        if (FAILED(dev->CreateRenderTargetView(rt_tex.Get(), nullptr, &rtv))) return false;

        rtd.Usage = D3D11_USAGE_STAGING;
        rtd.BindFlags = 0;
        rtd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(dev->CreateTexture2D(&rtd, nullptr, &staging_tex))) return false;
        return true;
    }

    bool render_from_srv(ID3D11ShaderResourceView *y_view, ID3D11ShaderResourceView *uv_view)
    {
        ID3D11RenderTargetView *rtvs[1] = { rtv.Get() };
        ctx->OMSetRenderTargets(1, rtvs, nullptr);
        D3D11_VIEWPORT vp = { 0.0f, 0.0f, (float)w, (float)h, 0.0f, 1.0f };
        ctx->RSSetViewports(1, &vp);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->IASetInputLayout(nullptr);
        ctx->VSSetShader(vs.Get(), nullptr, 0);
        ctx->PSSetShader(ps.Get(), nullptr, 0);
        ID3D11ShaderResourceView *srvs[2] = { y_view, uv_view };
        ctx->PSSetShaderResources(0, 2, srvs);
        ID3D11SamplerState *samps[1] = { samp.Get() };
        ctx->PSSetSamplers(0, 1, samps);
        ctx->Draw(3, 0);
        ID3D11ShaderResourceView *null_srvs[2] = { nullptr, nullptr };
        ctx->PSSetShaderResources(0, 2, null_srvs);
        return true;
    }

    bool verify_bt709_bars(int *out_max_err)
    {
        ctx->CopyResource(staging_tex.Get(), rt_tex.Get());
        D3D11_MAPPED_SUBRESOURCE map = {};
        if (FAILED(ctx->Map(staging_tex.Get(), 0, D3D11_MAP_READ, 0, &map))) return false;
        const uint8_t *base = (const uint8_t *)map.pData;
        /* Sample center of each of the 4 quadrants (away from edges & bottom animated strip). */
        const uint32_t cy = h / 2u;
        const uint32_t cx[4] = { w / 8u, w * 3u / 8u, w * 5u / 8u, w * 7u / 8u };
        const int expect[4][3] = {
            { 255, 0, 0 },
            { 0, 255, 0 },
            { 0, 0, 255 },
            { 255, 255, 255 }
        };
        int max_err = 0;
        for (int q = 0; q < 4; ++q) {
            const uint8_t *px = base + (size_t)cy * map.RowPitch + (size_t)cx[q] * 4u;
            for (int c = 0; c < 3; ++c) {
                int diff = std::abs((int)px[c] - expect[q][c]);
                if (diff > max_err) max_err = diff;
            }
        }
        ctx->Unmap(staging_tex.Get(), 0);
        if (out_max_err) *out_max_err = max_err;
        /* H.264 4:2:0 lossy quantization + limited-range YCbCr rounding: centers should be within <= 16/255. */
        return max_err <= 16;
    }
};

/* ==== 4. Decode + Render Runner (HW Zero-Copy / GPU-Copy / SW Fallback) ===================== */

struct DecodeReport {
    std::string label;
    std::string adapter_name;
    bool ok = false;
    HRESULT hr = S_OK;
    std::string frame_path; /* "direct_srv_zero_copy" | "gpu_copy_subresource_zero_cpu" | "cpu_sw_upload" */
    uint32_t frames_decoded = 0;
    bool color_ok = false;
    int max_color_err = -1;
    uint32_t tex_array_size = 0;
    UINT tex_bind_flags = 0;
    Stats open_first_frame_ms;
    Stats per_frame_ms;
    Stats seek_ms;
    int64_t max_seek_pts_err_100ns = 0;
    bool seek_ok = false;
};

static bool create_d3d11_device(bool warp, ComPtr<ID3D11Device> &dev, ComPtr<ID3D11DeviceContext> &ctx, std::string &adapter_name)
{
    UINT flags = D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    D3D_FEATURE_LEVEL fls[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    D3D_FEATURE_LEVEL got = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = D3D11CreateDevice(
        nullptr,
        warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE,
        nullptr, flags, fls, 2, D3D11_SDK_VERSION, &dev, &got, &ctx);
    if (FAILED(hr) && warp) {
        /* WARP may reject VIDEO_SUPPORT on some setups: retry without VIDEO_SUPPORT. */
        flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags, fls, 2, D3D11_SDK_VERSION, &dev, &got, &ctx);
    }
    if (FAILED(hr)) return false;

    ComPtr<ID3D10Multithread> mt;
    if (SUCCEEDED(dev.As(&mt)) && mt) mt->SetMultithreadProtected(TRUE);

    ComPtr<IDXGIDevice> dxgi_dev;
    if (SUCCEEDED(dev.As(&dxgi_dev)) && dxgi_dev) {
        ComPtr<IDXGIAdapter> ad;
        if (SUCCEEDED(dxgi_dev->GetAdapter(&ad)) && ad) {
            DXGI_ADAPTER_DESC desc = {};
            if (SUCCEEDED(ad->GetDesc(&desc))) adapter_name = wide_to_utf8(desc.Description);
        }
    }
    return true;
}

static HRESULT open_source_reader(const std::wstring &path, IMFDXGIDeviceManager *mgr, bool allow_hw, ComPtr<IMFSourceReader> &reader)
{
    ComPtr<IMFAttributes> attr;
    HRESULT hr = MFCreateAttributes(&attr, 4);
    if (FAILED(hr)) return hr;
    if (mgr) {
        attr->SetUnknown(MF_SOURCE_READER_D3D_MANAGER, mgr);
    }
    attr->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, allow_hw ? TRUE : FALSE);
    attr->SetUINT32(MF_SOURCE_READER_DISABLE_DXVA, (mgr && allow_hw) ? FALSE : TRUE);

    hr = MFCreateSourceReaderFromURL(path.c_str(), attr.Get(), &reader);
    if (FAILED(hr)) return hr;

    ComPtr<IMFMediaType> mt;
    hr = MFCreateMediaType(&mt);
    if (FAILED(hr)) return hr;
    mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    mt->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    return reader->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, mt.Get());
}

static bool render_mf_sample(YuvRenderer &ren, IMFSample *sample, uint32_t w, uint32_t h,
                             std::string &out_path, uint32_t &out_array_sz, UINT &out_bind_flags)
{
    ComPtr<IMFMediaBuffer> buf;
    if (FAILED(sample->ConvertToContiguousBuffer(&buf)) || !buf) return false;

    ComPtr<IMFDXGIBuffer> dxgi_buf;
    if (SUCCEEDED(buf.As(&dxgi_buf)) && dxgi_buf) {
        ComPtr<ID3D11Texture2D> src_tex;
        UINT subres = 0;
        if (SUCCEEDED(dxgi_buf->GetResource(IID_ID3D11Texture2D, (void **)src_tex.GetAddressOf())) && src_tex
            && SUCCEEDED(dxgi_buf->GetSubresourceIndex(&subres))) {
            D3D11_TEXTURE2D_DESC td = {};
            src_tex->GetDesc(&td);
            out_array_sz = td.ArraySize;
            out_bind_flags = td.BindFlags;
            if ((td.BindFlags & D3D11_BIND_SHADER_RESOURCE) != 0u && td.ArraySize == 1u) {
                ComPtr<ID3D11ShaderResourceView> yv, uvv;
                D3D11_SHADER_RESOURCE_VIEW_DESC d1 = {}, d2 = {};
                d1.Format = DXGI_FORMAT_R8_UNORM;
                d1.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                d1.Texture2D.MipLevels = 1;
                d2.Format = DXGI_FORMAT_R8G8_UNORM;
                d2.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                d2.Texture2D.MipLevels = 1;
                if (SUCCEEDED(ren.dev->CreateShaderResourceView(src_tex.Get(), &d1, &yv))
                    && SUCCEEDED(ren.dev->CreateShaderResourceView(src_tex.Get(), &d2, &uvv))) {
                    out_path = "direct_srv_zero_copy";
                    return ren.render_from_srv(yv.Get(), uvv.Get());
                }
            }
            /* Decoder pool texture is Texture2DArray or lacks BIND_SHADER_RESOURCE:
             * GPU-to-GPU CopySubresourceRegion (zero CPU readback / zero CPU upload). */
            D3D11_BOX box = { 0, 0, 0, std::min(w, td.Width), std::min(h, td.Height), 1 };
            ren.ctx->CopySubresourceRegion(ren.nv12_srv_tex.Get(), 0, 0, 0, 0, src_tex.Get(), subres, &box);
            out_path = "gpu_copy_subresource_zero_cpu";
            return ren.render_from_srv(ren.srv_y.Get(), ren.srv_uv.Get());
        }
    }

    /* Software CPU buffer path: lock IMF2DBuffer or IMFMediaBuffer and upload via UpdateSubresource. */
    out_path = "cpu_sw_upload";
    ComPtr<IMF2DBuffer> buf2d;
    if (SUCCEEDED(buf.As(&buf2d)) && buf2d) {
        BYTE *scan0 = nullptr;
        LONG pitch = 0;
        if (SUCCEEDED(buf2d->Lock2D(&scan0, &pitch)) && scan0 && pitch > 0) {
            ren.ctx->UpdateSubresource(ren.nv12_srv_tex.Get(), 0, nullptr, scan0, (UINT)pitch, 0);
            buf2d->Unlock2D();
            return ren.render_from_srv(ren.srv_y.Get(), ren.srv_uv.Get());
        }
    }
    BYTE *ptr = nullptr;
    DWORD cur_len = 0;
    if (SUCCEEDED(buf->Lock(&ptr, nullptr, &cur_len)) && ptr && cur_len >= w * h * 3u / 2u) {
        ren.ctx->UpdateSubresource(ren.nv12_srv_tex.Get(), 0, nullptr, ptr, w, 0);
        buf->Unlock();
        return ren.render_from_srv(ren.srv_y.Get(), ren.srv_uv.Get());
    }
    return false;
}

static DecodeReport run_decode_benchmark(const std::string &label, const std::wstring &video_path,
                                         bool warp, bool use_d3d_mgr, bool allow_hw,
                                         uint32_t w, uint32_t h, uint32_t open_iters)
{
    DecodeReport rep;
    rep.label = label;

    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    if (!create_d3d11_device(warp, dev, ctx, rep.adapter_name)) {
        rep.hr = E_FAIL;
        return rep;
    }
    YuvRenderer ren;
    if (!ren.init(dev.Get(), ctx.Get(), w, h)) {
        rep.hr = E_FAIL;
        return rep;
    }

    ComPtr<IMFDXGIDeviceManager> mgr;
    UINT reset_token = 0;
    if (use_d3d_mgr) {
        HRESULT hr = MFCreateDXGIDeviceManager(&reset_token, &mgr);
        if (FAILED(hr)) { rep.hr = hr; return rep; }
        hr = mgr->ResetDevice(dev.Get(), reset_token);
        if (FAILED(hr)) { rep.hr = hr; return rep; }
    }

    /* 1. Open -> first decoded & rendered frame latency (N iterations). */
    std::vector<double> open_times;
    for (uint32_t it = 0; it < open_iters; ++it) {
        double t0 = qpc_now_ms();
        ComPtr<IMFSourceReader> rdr;
        HRESULT hr = open_source_reader(video_path, mgr.Get(), allow_hw, rdr);
        if (FAILED(hr)) { rep.hr = hr; return rep; }
        DWORD flags = 0;
        LONGLONG ts = 0;
        ComPtr<IMFSample> sample;
        while (true) {
            sample.Reset();
            hr = rdr->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags, &ts, &sample);
            if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) break;
            if (sample) {
                render_mf_sample(ren, sample.Get(), w, h, rep.frame_path, rep.tex_array_size, rep.tex_bind_flags);
                ctx->Flush();
                break;
            }
        }
        if (FAILED(hr) || !sample) { rep.hr = FAILED(hr) ? hr : E_FAIL; return rep; }
        open_times.push_back(qpc_now_ms() - t0);
    }
    rep.open_first_frame_ms = compute_stats(open_times);

    /* 2. Full stream decode + render + color verification. */
    ComPtr<IMFSourceReader> rdr;
    HRESULT hr = open_source_reader(video_path, mgr.Get(), allow_hw, rdr);
    if (FAILED(hr)) { rep.hr = hr; return rep; }
    std::vector<double> frame_times;
    for (;;) {
        double tf0 = qpc_now_ms();
        DWORD flags = 0;
        LONGLONG ts = 0;
        ComPtr<IMFSample> sample;
        hr = rdr->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags, &ts, &sample);
        if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) break;
        if (!sample) continue;
        if (!render_mf_sample(ren, sample.Get(), w, h, rep.frame_path, rep.tex_array_size, rep.tex_bind_flags)) {
            rep.hr = E_FAIL;
            return rep;
        }
        if (rep.frames_decoded == 5u) {
            rep.color_ok = ren.verify_bt709_bars(&rep.max_color_err);
        }
        frame_times.push_back(qpc_now_ms() - tf0);
        rep.frames_decoded++;
    }
    rep.per_frame_ms = compute_stats(frame_times);

    /* 3. Seek accuracy (20 seeks across the 2.0 s video: decode until PTS >= target - 0.5 frame). */
    const LONGLONG frame_dur = 10000000LL / 60LL;
    std::vector<double> seek_times;
    rep.seek_ok = true;
    for (int si = 0; si < 20; ++si) {
        LONGLONG target_frame = (LONGLONG)((si * 37 + 11) % 100);
        LONGLONG target_pts = target_frame * frame_dur;
        PROPVARIANT pv;
        PropVariantInit(&pv);
        pv.vt = VT_I8;
        pv.hVal.QuadPart = target_pts;
        double ts0 = qpc_now_ms();
        hr = rdr->SetCurrentPosition(GUID_NULL, pv);
        PropVariantClear(&pv);
        if (FAILED(hr)) { rep.seek_ok = false; break; }
        LONGLONG landed_pts = -1;
        for (int guard = 0; guard < 120; ++guard) {
            DWORD flags = 0;
            LONGLONG ts = 0;
            ComPtr<IMFSample> sample;
            hr = rdr->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags, &ts, &sample);
            if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) break;
            if (!sample) continue;
            landed_pts = ts;
            if (ts + frame_dur / 2 >= target_pts) break;
        }
        seek_times.push_back(qpc_now_ms() - ts0);
        if (landed_pts < 0) {
            rep.seek_ok = false;
        } else {
            int64_t err = std::llabs((int64_t)landed_pts - (int64_t)target_pts);
            if (err > rep.max_seek_pts_err_100ns) rep.max_seek_pts_err_100ns = err;
            if (err > frame_dur) rep.seek_ok = false;
        }
    }
    rep.seek_ms = compute_stats(seek_times);
    rep.ok = (rep.frames_decoded >= 60u) && rep.color_ok && rep.seek_ok;
    return rep;
}

/* ==== 5. Real GPU Device-Loss & Recovery Test (D3D11On12 + ID3D12Device5::RemoveDevice) ===== */

struct RecoveryReport {
    bool supported = false;
    bool loss_detected = false;
    bool recovered = false;
    bool post_recovery_color_ok = false;
    HRESULT loss_hr = S_OK;
    double recovery_ms = 0.0;
    uint32_t pre_frames = 0;
    uint32_t post_frames = 0;
};

typedef HRESULT(WINAPI *PfnD3D12CreateDevice)(IUnknown *, D3D_FEATURE_LEVEL, REFIID, void **);
typedef HRESULT(WINAPI *PfnD3D11On12CreateDevice)(
    IUnknown *, UINT, const D3D_FEATURE_LEVEL *, UINT, IUnknown *const *, UINT, UINT,
    ID3D11Device **, ID3D11DeviceContext **, D3D_FEATURE_LEVEL *);

static RecoveryReport run_device_loss_recovery(const std::wstring &video_path, uint32_t w, uint32_t h)
{
    RecoveryReport rr;
    HMODULE h12 = LoadLibraryW(L"d3d12.dll");
    HMODULE h11 = LoadLibraryW(L"d3d11.dll");
    if (!h12 || !h11) return rr;
    auto fn12 = (PfnD3D12CreateDevice)(void *)GetProcAddress(h12, "D3D12CreateDevice");
    auto fn11on12 = (PfnD3D11On12CreateDevice)(void *)GetProcAddress(h11, "D3D11On12CreateDevice");
    if (!fn12 || !fn11on12) return rr;

    ComPtr<IDXGIFactory4> factory;
    if (FAILED(CreateDXGIFactory1(IID_IDXGIFactory4, (void **)factory.GetAddressOf()))) return rr;
    ComPtr<IDXGIAdapter> warp_adapter;
    if (FAILED(factory->EnumWarpAdapter(IID_IDXGIAdapter, (void **)warp_adapter.GetAddressOf()))) return rr;

    ComPtr<ID3D12Device5> d12;
    if (FAILED(fn12(warp_adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_ID3D12Device5, (void **)d12.GetAddressOf()))) return rr;
    D3D12_COMMAND_QUEUE_DESC qd = {};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ComPtr<ID3D12CommandQueue> queue;
    if (FAILED(d12->CreateCommandQueue(&qd, IID_ID3D12CommandQueue, (void **)queue.GetAddressOf()))) return rr;

    ComPtr<ID3D11Device> d11;
    ComPtr<ID3D11DeviceContext> ctx;
    IUnknown *qs[1] = { queue.Get() };
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    if (FAILED(fn11on12(d12.Get(), D3D11_CREATE_DEVICE_BGRA_SUPPORT, &fl, 1, qs, 1, 0, &d11, &ctx, nullptr)))
        return rr;
    ComPtr<ID3D10Multithread> mt;
    if (SUCCEEDED(d11.As(&mt)) && mt) mt->SetMultithreadProtected(TRUE);
    rr.supported = true;

    ComPtr<IMFDXGIDeviceManager> mgr;
    UINT token = 0;
    if (FAILED(MFCreateDXGIDeviceManager(&token, &mgr)) || FAILED(mgr->ResetDevice(d11.Get(), token)))
        return rr;
    ComPtr<IMFSourceReader> rdr;
    if (FAILED(open_source_reader(video_path, mgr.Get(), true, rdr))) return rr;

    LONGLONG last_pts = 0;
    for (int i = 0; i < 15; ++i) {
        DWORD flags = 0;
        LONGLONG ts = 0;
        ComPtr<IMFSample> sample;
        HRESULT hr = rdr->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags, &ts, &sample);
        if (FAILED(hr) || !sample) break;
        last_pts = ts;
        rr.pre_frames++;
    }

    /* Trigger REAL D3D12 device removal -> propagates DXGI_ERROR_DEVICE_REMOVED to D3D11 + MF! */
    d12->RemoveDevice();
    HRESULT reason = d11->GetDeviceRemovedReason();
    DWORD flags = 0;
    LONGLONG ts = 0;
    ComPtr<IMFSample> probe_sample;
    HRESULT read_hr = rdr->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags, &ts, &probe_sample);
    rr.loss_hr = FAILED(read_hr) ? read_hr : reason;
    rr.loss_detected = FAILED(reason) || FAILED(read_hr);

    /* Tear down old reader, manager, D3D11, D3D12; rebuild fresh D3D11 device + manager + reader, seek & resume. */
    double tr0 = qpc_now_ms();
    rdr.Reset();
    mgr.Reset();
    ctx.Reset();
    d11.Reset();
    queue.Reset();
    d12.Reset();

    std::string ad_name;
    ComPtr<ID3D11Device> new_dev;
    ComPtr<ID3D11DeviceContext> new_ctx;
    if (!create_d3d11_device(true, new_dev, new_ctx, ad_name)) return rr;
    YuvRenderer ren;
    if (!ren.init(new_dev.Get(), new_ctx.Get(), w, h)) return rr;

    ComPtr<IMFDXGIDeviceManager> new_mgr;
    UINT new_tok = 0;
    if (FAILED(MFCreateDXGIDeviceManager(&new_tok, &new_mgr)) || FAILED(new_mgr->ResetDevice(new_dev.Get(), new_tok)))
        return rr;
    ComPtr<IMFSourceReader> new_rdr;
    if (FAILED(open_source_reader(video_path, new_mgr.Get(), true, new_rdr))) return rr;

    PROPVARIANT pv;
    PropVariantInit(&pv);
    pv.vt = VT_I8;
    pv.hVal.QuadPart = last_pts;
    HRESULT seek_hr = new_rdr->SetCurrentPosition(GUID_NULL, pv);
    PropVariantClear(&pv);
    if (FAILED(seek_hr)) return rr;

    std::string dummy_path;
    uint32_t dummy_arr = 0;
    UINT dummy_bind = 0;
    int max_err = 999;
    for (int i = 0; i < 15; ++i) {
        ComPtr<IMFSample> sample;
        HRESULT hr = new_rdr->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags, &ts, &sample);
        if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM)) break;
        if (!sample) continue;
        if (render_mf_sample(ren, sample.Get(), w, h, dummy_path, dummy_arr, dummy_bind)) {
            if (rr.post_frames == 2u) rr.post_recovery_color_ok = ren.verify_bt709_bars(&max_err);
            rr.post_frames++;
        }
    }
    rr.recovery_ms = qpc_now_ms() - tr0;
    rr.recovered = rr.loss_detected && (rr.post_frames >= 10u) && rr.post_recovery_color_ok;
    return rr;
}

static void write_json_report(const char *path, const std::vector<CodecCap> &caps,
                              const SynthResult &synth,
                              const std::vector<DecodeReport> &runs,
                              const RecoveryReport &rec)
{
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "{\n  \"poc\": \"PoC-9\",\n  \"codecs\": [\n");
    for (size_t i = 0; i < caps.size(); ++i) {
        const auto &c = caps[i];
        fprintf(f, "    {\"name\": \"%s\", \"sw_dec\": %zu, \"hw_dec\": %zu, \"sw_enc\": %zu, \"hw_enc\": %zu, \"sw_dec_names\": [",
                c.name, c.sw_decoders.size(), c.hw_decoders.size(), c.sw_encoders.size(), c.hw_encoders.size());
        for (size_t j = 0; j < c.sw_decoders.size(); ++j)
            fprintf(f, "%s\"%s\"", j ? ", " : "", json_escape(c.sw_decoders[j]).c_str());
        fprintf(f, "], \"hw_dec_names\": [");
        for (size_t j = 0; j < c.hw_decoders.size(); ++j)
            fprintf(f, "%s\"%s\"", j ? ", " : "", json_escape(c.hw_decoders[j]).c_str());
        fprintf(f, "]}%s\n", (i + 1 < caps.size()) ? "," : "");
    }
    fprintf(f, "  ],\n");
    fprintf(f, "  \"synth\": {\"ok\": %s, \"codec\": \"%s\", \"hr\": \"0x%08lX\", \"frames\": %u, \"bytes\": %llu, \"encode_ms\": %.3f},\n",
            synth.ok ? "true" : "false", synth.codec_used.c_str(), (unsigned long)synth.hr,
            synth.frames, (unsigned long long)synth.file_bytes, synth.encode_ms);
    fprintf(f, "  \"decode_runs\": [\n");
    for (size_t i = 0; i < runs.size(); ++i) {
        const auto &r = runs[i];
        fprintf(f, "    {\"label\": \"%s\", \"adapter\": \"%s\", \"ok\": %s, \"hr\": \"0x%08lX\", \"frame_path\": \"%s\", "
                   "\"tex_array_size\": %u, \"tex_bind_flags\": \"0x%X\", \"frames_decoded\": %u, "
                   "\"color_ok\": %s, \"max_color_err\": %d, "
                   "\"open_first_frame_ms\": {\"p50\": %.3f, \"p95\": %.3f, \"max\": %.3f, \"n\": %zu}, "
                   "\"per_frame_ms\": {\"p50\": %.3f, \"p95\": %.3f, \"max\": %.3f, \"n\": %zu}, "
                   "\"seek_ok\": %s, \"seek_ms\": {\"p50\": %.3f, \"p95\": %.3f, \"max\": %.3f}, \"max_seek_pts_err_ms\": %.3f}%s\n",
                r.label.c_str(), json_escape(r.adapter_name).c_str(),
                r.ok ? "true" : "false", (unsigned long)r.hr, r.frame_path.c_str(),
                r.tex_array_size, (unsigned)r.tex_bind_flags, r.frames_decoded,
                r.color_ok ? "true" : "false", r.max_color_err,
                r.open_first_frame_ms.p50, r.open_first_frame_ms.p95, r.open_first_frame_ms.max_v, r.open_first_frame_ms.n,
                r.per_frame_ms.p50, r.per_frame_ms.p95, r.per_frame_ms.max_v, r.per_frame_ms.n,
                r.seek_ok ? "true" : "false",
                r.seek_ms.p50, r.seek_ms.p95, r.seek_ms.max_v,
                (double)r.max_seek_pts_err_100ns / 10000.0,
                (i + 1 < runs.size()) ? "," : "");
    }
    fprintf(f, "  ],\n");
    fprintf(f, "  \"device_loss_recovery\": {\"supported\": %s, \"loss_detected\": %s, \"loss_hr\": \"0x%08lX\", "
               "\"recovered\": %s, \"post_recovery_color_ok\": %s, \"pre_frames\": %u, \"post_frames\": %u, \"recovery_ms\": %.3f}\n",
            rec.supported ? "true" : "false", rec.loss_detected ? "true" : "false", (unsigned long)rec.loss_hr,
            rec.recovered ? "true" : "false", rec.post_recovery_color_ok ? "true" : "false",
            rec.pre_frames, rec.post_frames, rec.recovery_ms);
    fprintf(f, "}\n");
    fclose(f);
}

int main(int argc, char **argv)
{
    bool ci_probe = false;
    const char *json_path = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--ci-probe") == 0) ci_probe = true;
        else if (strcmp(argv[i], "--json") == 0 && i + 1 < argc) json_path = argv[++i];
    }

    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) {
        fprintf(stderr, "PoC-9: CoInitializeEx failed\n");
        return 1;
    }
    if (FAILED(MFStartup(MF_VERSION, MFSTARTUP_FULL))) {
        fprintf(stderr, "PoC-9: MFStartup failed\n");
        CoUninitialize();
        return 1;
    }

    printf("=== PoC-9: Windows Media Foundation Codec Inventory ===\n");
    auto caps = probe_mf_codecs();
    for (const auto &c : caps) {
        printf("  %-6s | dec: sw=%zu hw=%zu | enc: sw=%zu hw=%zu",
               c.name, c.sw_decoders.size(), c.hw_decoders.size(), c.sw_encoders.size(), c.hw_encoders.size());
        if (!c.sw_decoders.empty()) printf(" | sw0=%s", c.sw_decoders[0].c_str());
        if (!c.hw_decoders.empty()) printf(" | hw0=%s", c.hw_decoders[0].c_str());
        printf("\n");
    }

    wchar_t tmp_dir[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tmp_dir);
    std::wstring vid_path = std::wstring(tmp_dir) + L"lunivect_poc9_synth_720p60.mp4";
    DeleteFileW(vid_path.c_str());

    const uint32_t W = 1280u, H = 720u, FPS = 60u, FRAMES = 120u;
    SynthResult synth = synthesize_test_video(vid_path, W, H, FPS, FRAMES);
    printf("\n=== PoC-9: Synthetic 1280x720@60 Video (MF SinkWriter) ===\n");
    printf("  ok=%d codec=%s hr=0x%08lX frames=%u bytes=%llu encode_ms=%.2f\n",
           synth.ok ? 1 : 0, synth.codec_used.c_str(), (unsigned long)synth.hr,
           synth.frames, (unsigned long long)synth.file_bytes, synth.encode_ms);

    std::vector<DecodeReport> runs;
    RecoveryReport rec;
    if (synth.ok) {
        uint32_t iters = ci_probe ? 3u : 10u;
        if (!ci_probe) {
            runs.push_back(run_decode_benchmark("hw_d3d11_mgr", vid_path, false, true, true, W, H, iters));
            runs.push_back(run_decode_benchmark("hw_sw_fallback", vid_path, false, false, false, W, H, iters));
        }
        runs.push_back(run_decode_benchmark("warp_d3d11_mgr", vid_path, true, true, true, W, H, iters));
        runs.push_back(run_decode_benchmark("warp_sw_fallback", vid_path, true, false, false, W, H, iters));

        printf("\n=== PoC-9: Decode + Dual-SRV YUV->RGB Render ===\n");
        for (const auto &r : runs) {
            printf("  %-18s | ok=%d path=%-29s array=%u bind=0x%X | open_p50=%.2fms p95=%.2fms | frame_p50=%.2fms p95=%.2fms | color_ok=%d(err=%d) | seek_ok=%d(max_pts_err=%.2fms)\n",
                   r.label.c_str(), r.ok ? 1 : 0, r.frame_path.c_str(), r.tex_array_size, (unsigned)r.tex_bind_flags,
                   r.open_first_frame_ms.p50, r.open_first_frame_ms.p95,
                   r.per_frame_ms.p50, r.per_frame_ms.p95,
                   r.color_ok ? 1 : 0, r.max_color_err,
                   r.seek_ok ? 1 : 0, (double)r.max_seek_pts_err_100ns / 10000.0);
        }

        rec = run_device_loss_recovery(vid_path, W, H);
        printf("\n=== PoC-9: D3D11On12 Real Device-Loss & Recovery ===\n");
        printf("  supported=%d loss_detected=%d (hr=0x%08lX) recovered=%d post_color_ok=%d pre=%u post=%u recovery_ms=%.2f\n",
               rec.supported ? 1 : 0, rec.loss_detected ? 1 : 0, (unsigned long)rec.loss_hr,
               rec.recovered ? 1 : 0, rec.post_recovery_color_ok ? 1 : 0,
               rec.pre_frames, rec.post_frames, rec.recovery_ms);
    }

    if (json_path) write_json_report(json_path, caps, synth, runs, rec);
    DeleteFileW(vid_path.c_str());

    MFShutdown();
    CoUninitialize();

    /* In --ci-probe mode, always exit 0 after printing capabilities even if a stripped runner lacks H.264 encoder! */
    if (ci_probe) return 0;
    bool all_ok = synth.ok && rec.recovered;
    for (const auto &r : runs) {
        if (!r.ok) all_ok = false;
    }
    return all_ok ? 0 : 1;
}
