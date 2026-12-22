/*
 * Lunivect manual acceptance test: drag a window border with real mouse input and inspect every
 * frame the compositor shows (RFC-0003 Rev 2, RFC-0030 §5, KI-026, KI-1106).
 * SPDX-License-Identifier: MIT
 *
 * It takes over the mouse for about 6 s, so it is not a ctest: build it with
 * -DLNV_BUILD_MANUAL_TESTS=ON and start it by hand. It waits until keyboard and mouse have been idle,
 * drags only its own window (verified with WindowFromPoint and WM_NCHITTEST), and lets go as soon as
 * the user moves the mouse. A blue backdrop covers the captured area; nothing else is recorded.
 *
 *   lnv_manual_drag_resize [d3d11|d3d12] [transparent] [chrome] [left] [old] [idle=SECONDS] [out=PREFIX]
 *
 * "old" turns off what RFC-0003 Rev 2 added (drawing ahead of the border, the window background), to
 * measure what it is worth.
 *
 * SendInput enters the system's modal sizing loop exactly like a hand on the mouse (checked with
 * GUI_INMOVESIZE); SetWindowPos would not. Desktop Duplication delivers each composed frame.
 * Reported: black frames, and the distance between the content and the window border ("gap").
 * Three single black frames are drawn before the drag; a run counts only if all three are detected.
 *
 * Exit code: 0 passed (no black frame), 1 setup failed, 2 aborted or not conclusive, 3 black frames.
 * It does not cover: Vulkan and OpenGL ES, other monitors or DPI changes, variable refresh rate,
 * title-bar moves. A crash or a killed process during the drag can leave the button pressed: click once.
 */
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/platform.h"

namespace {

const int kBackW = 1500, kBackH = 950;   /* backdrop size in physical pixels */
const int kSteps = 600;                  /* mouse steps, one every 8 ms */
const int kBlackPixels = 1500;           /* a frame with more black pixels than this is a black frame */

enum Phase { kWait, kCalibrate, kDrag, kSettle, kQuit };
enum Abort { kNone, kNotReady, kUserMoved, kNeverIdle, kTimeout };

struct Options {
    LnvGpuBackend backend = LNV_GPU_BACKEND_D3D11;
    bool transparent = false, chrome = false, left = false, old = false;
    int idle_s = 20;
    std::string out;
};

struct Sample {
    double t_ms;
    int phase, composed;
    int border_l, border_r, content_l, content_r;   /* -1: not visible in the sampled row */
    int black;
};

Options g_opt;
int g_back_x, g_back_y, g_client_top;
HWND g_hwnd, g_back;
DWORD g_main_tid;
std::atomic<int> g_phase{kWait}, g_abort{kNone};
std::atomic<int> g_modal_events{0}, g_modal_steps{0}, g_steps{0}, g_live{0};
std::atomic<bool> g_black_frame{false}, g_capture_ready{false}, g_capture_failed{false};
std::vector<Sample> g_samples;

LnvContext *g_ctx;
LnvPlatform *g_platform;
LnvPlatformWindow *g_window;
LnvGpuDevice *g_device;
LnvGpuSwapchain *g_swapchain;
bool g_rendering;

double now_ms() { return (double)lnv_time_now_ns() * 1e-6; }

/* The same order as LnvApp's live-resize path: resize, record, present. */
void render()
{
    int32_t pw = 0, ph = 0;
    LnvGpuTexture back = {0};
    LnvGpuCommandBuffer *cmd = nullptr;
    lnv_platform_window_pixel_size(g_window, &pw, &ph);
    if (g_rendering || pw <= 0 || ph <= 0) return;
    g_rendering = true;
    if (lnv_gpu_swapchain_resize(g_swapchain, (uint32_t)pw, (uint32_t)ph) == LNV_OK &&
        lnv_gpu_begin_frame(g_device, nullptr) == LNV_OK) {
        if (lnv_gpu_swapchain_acquire(g_swapchain, &back) == LNV_OK &&
            lnv_gpu_acquire_command_buffer(g_device, &cmd) == LNV_OK) {
            LnvGpuColorAttachment att;
            LnvGpuRenderPassDesc rp = lnv_gpu_render_pass_desc_default();
            bool black = g_black_frame.exchange(false);
            std::memset(&att, 0, sizeof(att));
            att.texture = back;
            att.load = LNV_GPU_LOAD_CLEAR;
            att.store = LNV_GPU_STORE_STORE;
            /* Half-transparent green over the blue backdrop, or opaque teal: both show (0, 128, 128). */
            att.clear[1] = black ? 0.0f : 0.5f;
            att.clear[2] = (black || g_opt.transparent) ? 0.0f : 0.5f;
            att.clear[3] = (black || !g_opt.transparent) ? 1.0f : 0.5f;
            rp.color = &att;
            rp.color_count = 1u;
            lnv_gpu_cmd_begin_render_pass(cmd, &rp);
            lnv_gpu_cmd_end_render_pass(cmd);
            (void)lnv_gpu_submit(g_device, cmd);
            (void)lnv_gpu_swapchain_present(g_swapchain);
        }
        (void)lnv_gpu_end_frame(g_device);
    }
    g_rendering = false;
}

void drain()
{
    LnvEvent e;
    while (lnv_platform_poll_event(g_platform, &e)) {
    }
}

void on_live_resize(void *, LnvPlatform *, uint32_t)
{
    g_live++;
    drain();
    render();
}

LRESULT CALLBACK back_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_PAINT) {
        PAINTSTRUCT ps;
        RECT r;
        HDC dc = BeginPaint(h, &ps);
        HBRUSH blue = CreateSolidBrush(RGB(0, 0, 255));
        GetClientRect(h, &r);
        FillRect(dc, &r, blue);
        DeleteObject(blue);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(160, 160, 255));
        r.top = 12;
        DrawTextW(dc, L"Lunivect drag-resize test: closes by itself, move the mouse to abort", -1, &r,
                  DT_CENTER | DT_TOP | DT_SINGLELINE);
        EndPaint(h, &ps);
        return 0;
    }
    if (m == WM_ERASEBKGND) return 1;
    if (m == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(h, m, w, l);
}

void CALLBACK on_win_event(HWINEVENTHOOK, DWORD ev, HWND h, LONG, LONG, DWORD, DWORD)
{
    if (ev == EVENT_SYSTEM_MOVESIZESTART && h == g_hwnd) g_modal_events++;
}

IDXGIOutputDuplication *open_duplication(ID3D11Device **dev, ID3D11DeviceContext **ctx)
{
    IDXGIFactory1 *factory = nullptr;
    IDXGIAdapter1 *adapter = nullptr;
    HMONITOR mon = MonitorFromWindow(g_back, MONITOR_DEFAULTTOPRIMARY);
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void **)&factory))) return nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) == S_OK; ++i) {
        IDXGIOutput *output = nullptr;
        for (UINT j = 0; adapter->EnumOutputs(j, &output) == S_OK; ++j) {
            DXGI_OUTPUT_DESC od;
            IDXGIOutput1 *output1 = nullptr;
            IDXGIOutputDuplication *dup = nullptr;
            output->GetDesc(&od);
            if (od.Monitor == mon &&
                SUCCEEDED(D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0,
                                            D3D11_SDK_VERSION, dev, nullptr, ctx)) &&
                SUCCEEDED(output->QueryInterface(&output1))) {
                HRESULT hr = output1->DuplicateOutput(*dev, &dup);
                if (FAILED(hr)) std::printf("DuplicateOutput failed: 0x%08lx\n", (unsigned long)hr);
                output1->Release();
            }
            output->Release();
            if (dup != nullptr) return dup;   /* process-lifetime objects: the program exits right after */
        }
        adapter->Release();
    }
    return nullptr;
}

void save_bmp(const char *what, const uint8_t *px, UINT pitch)
{
    BITMAPFILEHEADER fh = {};
    BITMAPINFOHEADER ih = {};
    std::string name = g_opt.out + "_" + what + ".bmp";
    FILE *f = g_opt.out.empty() ? nullptr : std::fopen(name.c_str(), "wb");
    if (f == nullptr) return;
    ih.biSize = sizeof(ih);
    ih.biWidth = kBackW;
    ih.biHeight = -kBackH;
    ih.biPlanes = 1;
    ih.biBitCount = 32;
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(fh) + sizeof(ih);
    fh.bfSize = fh.bfOffBits + (DWORD)(kBackW * kBackH * 4);
    std::fwrite(&fh, sizeof(fh), 1, f);
    std::fwrite(&ih, sizeof(ih), 1, f);
    for (int y = 0; y < kBackH; ++y) std::fwrite(px + (size_t)y * pitch, 4, kBackW, f);
    std::fclose(f);
}

Sample analyse(const uint8_t *px, UINT pitch)
{
    Sample s = {};
    const uint8_t *row = px + (size_t)(g_client_top + 100) * pitch;
    for (int y = g_client_top; y < kBackH; ++y) {
        const uint8_t *q = px + (size_t)y * pitch;
        int n = 0;
        for (int x = 0; x < kBackW; ++x) n += (q[4 * x] < 24) & (q[4 * x + 1] < 24) & (q[4 * x + 2] < 24);
        s.black += n;
    }
    s.border_l = s.border_r = s.content_l = s.content_r = -1;
    for (int x = 0; x < kBackW; ++x) {
        int b = row[4 * x], g = row[4 * x + 1], r = row[4 * x + 2];
        if (r > 20) {   /* only the window border has red in it */
            if (s.border_l < 0) s.border_l = x;
            s.border_r = x;
        } else if (g > 100 && g < 156 && b > 100 && b < 156) {
            if (s.content_l < 0) s.content_l = x;
            s.content_r = x;
        }
    }
    return s;
}

int gap_of(const Sample &s)
{
    if (s.border_l < 0 || s.content_l < 0) return -1;
    return std::max(s.content_l - s.border_l, s.border_r - s.content_r) - 1;
}

void capture()
{
    ID3D11Device *dev = nullptr;
    ID3D11DeviceContext *ctx = nullptr;
    ID3D11Texture2D *staging = nullptr;
    IDXGIOutputDuplication *dup = open_duplication(&dev, &ctx);
    D3D11_TEXTURE2D_DESC td = {};
    int worst = -1;
    bool saved_black = false;
    double t0 = now_ms();
    td.Width = kBackW;
    td.Height = kBackH;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (dup == nullptr || FAILED(dev->CreateTexture2D(&td, nullptr, &staging))) {
        g_capture_failed = true;
        return;
    }
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    g_capture_ready = true;
    while (g_phase != kQuit) {
        DXGI_OUTDUPL_FRAME_INFO info = {};
        IDXGIResource *res = nullptr;
        ID3D11Texture2D *tex = nullptr;
        D3D11_BOX box = {(UINT)g_back_x, (UINT)g_back_y, 0, (UINT)(g_back_x + kBackW), (UINT)(g_back_y + kBackH), 1};
        D3D11_MAPPED_SUBRESOURCE m;
        HRESULT hr = dup->AcquireNextFrame(50, &info, &res);
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) continue;
        if (FAILED(hr)) {
            std::printf("AcquireNextFrame failed: 0x%08lx\n", (unsigned long)hr);
            g_capture_failed = true;
            return;
        }
        if (info.LastPresentTime.QuadPart != 0 && SUCCEEDED(res->QueryInterface(&tex))) {
            ctx->CopySubresourceRegion(staging, 0, 0, 0, 0, tex, 0, &box);
            tex->Release();
        }
        res->Release();
        dup->ReleaseFrame();
        if (tex == nullptr || FAILED(ctx->Map(staging, 0, D3D11_MAP_READ, 0, &m))) continue;
        Sample s = analyse((const uint8_t *)m.pData, m.RowPitch);
        s.t_ms = now_ms() - t0;
        s.phase = g_phase;
        s.composed = (int)info.AccumulatedFrames;
        if (s.phase == kDrag) {
            if (gap_of(s) > worst) {
                worst = gap_of(s);
                save_bmp("gap", (const uint8_t *)m.pData, m.RowPitch);
            }
            if (s.black > kBlackPixels && !saved_black) {
                saved_black = true;
                save_bmp("black", (const uint8_t *)m.pData, m.RowPitch);
            }
        }
        ctx->Unmap(staging, 0);
        g_samples.push_back(s);
    }
}

POINT g_expected;

void mouse(int x, int y, DWORD flags)
{
    INPUT in = {};
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    in.type = INPUT_MOUSE;
    in.mi.dx = (LONG)(((double)(x - vx) + 0.5) * 65536.0 / vw);
    in.mi.dy = (LONG)(((double)(y - vy) + 0.5) * 65536.0 / vh);
    in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK | flags;
    SendInput(1, &in, sizeof(in));
    g_expected.x = x;
    g_expected.y = y;
}

std::atomic<bool> g_pressed{false};

/* Let go of the button, and make sure the system has taken it (a UAC prompt can swallow input). */
void release_button()
{
    bool swapped = GetSystemMetrics(SM_SWAPBUTTON) != 0;
    for (int i = 0; i < 100 && g_pressed; ++i) {
        INPUT in = {};
        in.type = INPUT_MOUSE;
        in.mi.dwFlags = swapped ? MOUSEEVENTF_RIGHTUP : MOUSEEVENTF_LEFTUP;
        bool sent = SendInput(1, &in, sizeof(in)) == 1;   /* fails while another desktop is active */
        Sleep(20);
        if (sent && (GetAsyncKeyState(swapped ? VK_RBUTTON : VK_LBUTTON) & 0x8000) == 0) g_pressed = false;
    }
}

BOOL WINAPI on_console_event(DWORD)
{
    release_button();   /* Ctrl+C or a closed console must not leave the button down */
    return FALSE;
}

bool over_border(POINT grab, int want_hit)
{
    DWORD_PTR hit = 0;
    SendMessageTimeoutW(g_hwnd, WM_NCHITTEST, 0, MAKELPARAM(grab.x, grab.y), SMTO_ABORTIFHUNG, 500, &hit);
    return GetAncestor(WindowFromPoint(grab), GA_ROOT) == g_hwnd && (int)hit == want_hit;
}

DWORD idle_ms()
{
    LASTINPUTINFO li = {sizeof(li), 0};
    GetLastInputInfo(&li);
    return GetTickCount() - li.dwTime;
}

void drive()
{
    const double pi = 3.14159265358979;
    double t0 = now_ms();
    POINT saved, grab;
    RECT r;
    HWND foreground;
    int want_hit = g_opt.left ? HTBOTTOMLEFT : HTBOTTOMRIGHT;
    bool swapped = GetSystemMetrics(SM_SWAPBUTTON) != 0;
    while (idle_ms() < (DWORD)g_opt.idle_s * 1000u) {
        if (now_ms() - t0 > 20.0 * 60000.0) {
            g_abort = kNeverIdle;
            g_phase = kQuit;
            return;
        }
        Sleep(200);
    }
    GetCursorPos(&saved);
    foreground = GetForegroundWindow();
    g_phase = kCalibrate;
    Sleep(1200);
    for (int i = 0; i < 3; ++i) {
        g_black_frame = true;
        Sleep(150);
    }
    GetWindowRect(g_hwnd, &r);
    grab.x = g_opt.left ? r.left + 3 : r.right - 4;
    grab.y = r.bottom - 4;
    if (!over_border(grab, want_hit) || idle_ms() < 1000u) {
        g_abort = kNotReady;   /* something covers the border, or the user is back */
        g_phase = kQuit;
        return;
    }
    mouse(grab.x, grab.y, 0);
    Sleep(80);
    if (!over_border(grab, want_hit)) {   /* a notification may have come up meanwhile */
        SetCursorPos(saved.x, saved.y);
        g_abort = kNotReady;
        g_phase = kQuit;
        return;
    }
    g_pressed = true;
    mouse(grab.x, grab.y, swapped ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_LEFTDOWN);
    Sleep(60);
    g_phase = kDrag;
    t0 = now_ms();
    for (int i = 0; i < kSteps; ++i) {
        double u = (double)i / kSteps;
        double grow = 0.5 - 0.5 * std::cos(u * 2.0 * pi * 3.0), jitter = 18.0 * std::sin(u * 2.0 * pi * 40.0);
        int dx = (int)(620.0 * grow + jitter), dy = (int)(330.0 * grow + 0.6 * jitter);
        GUITHREADINFO gi = {};
        POINT p = g_expected;
        gi.cbSize = sizeof(gi);
        mouse(grab.x + (g_opt.left ? -dx : dx), grab.y + dy, 0);
        g_steps++;
        while (now_ms() < t0 + (i + 1) * 8.0) Sleep(1);
        if (GetGUIThreadInfo(g_main_tid, &gi) && (gi.flags & GUI_INMOVESIZE) != 0) g_modal_steps++;
        if (!GetCursorPos(&p) || std::abs(p.x - g_expected.x) > 4 || std::abs(p.y - g_expected.y) > 4) {
            g_abort = kUserMoved;
            break;
        }
    }
    release_button();
    g_phase = kSettle;
    Sleep(400);
    if (g_abort != kUserMoved) SetCursorPos(saved.x, saved.y);
    if (foreground != nullptr && GetForegroundWindow() != foreground) SetForegroundWindow(foreground);
    g_phase = kQuit;
}

bool parse(int argc, char **argv)
{
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "d3d11") g_opt.backend = LNV_GPU_BACKEND_D3D11;
        else if (a == "d3d12") g_opt.backend = LNV_GPU_BACKEND_D3D12;
        else if (a == "transparent") g_opt.transparent = true;
        else if (a == "chrome") g_opt.chrome = true;
        else if (a == "left") g_opt.left = true;
        else if (a == "old") g_opt.old = true;
        else if (a.rfind("idle=", 0) == 0) g_opt.idle_s = std::max(2, std::atoi(a.c_str() + 5));
        else if (a.rfind("out=", 0) == 0) g_opt.out = a.substr(4);
        else return false;
    }
    return true;
}

int fail(const char *what)
{
    std::printf("%s: %s\n", what, g_ctx != nullptr ? lnv_context_last_error(g_ctx) : "no context");
    return 1;
}

int report()
{
    int calibrated = 0, frames = 0, composed = 0, black = 0, max_black = 0, base = -1;
    std::vector<int> gaps;
    if (!g_opt.out.empty()) {
        FILE *f = std::fopen((g_opt.out + ".csv").c_str(), "w");
        if (f != nullptr) {
            std::fputs("t_ms,phase,composed,border_l,border_r,content_l,content_r,black\n", f);
            for (const Sample &s : g_samples) {
                std::fprintf(f, "%.2f,%d,%d,%d,%d,%d,%d,%d\n", s.t_ms, s.phase, s.composed, s.border_l, s.border_r,
                             s.content_l, s.content_r, s.black);
            }
            std::fclose(f);
        }
    }
    for (const Sample &s : g_samples) {
        if (s.phase == kCalibrate) {
            if (s.black > 100000) calibrated++;
            else if (gap_of(s) >= 0) base = gap_of(s);   /* the border itself, at rest */
        }
        if (s.phase != kDrag) continue;
        frames++;
        composed += s.composed;
        if (s.black > kBlackPixels) black++;
        max_black = std::max(max_black, s.black);
        if (gap_of(s) >= 0 && base >= 0) gaps.push_back(std::max(0, gap_of(s) - base));
    }
    std::sort(gaps.begin(), gaps.end());
    std::printf("modal loop: %d MOVESIZESTART, %d/%d steps inside, %d live-resize callbacks\n", (int)g_modal_events,
                (int)g_modal_steps, (int)g_steps, (int)g_live);
    std::printf("captured %d of %d composed frames; calibration flashes seen: %d of 3\n", frames, composed, calibrated);
    std::printf("black frames: %d (at most %d black pixels)\n", black, max_black);
    if (!gaps.empty()) {
        long long over = std::count_if(gaps.begin(), gaps.end(), [](int g) { return g > 4; });
        std::printf("gap between content and border: p50 %d px, p99 %d px, max %d px; %lld of %zu frames above 4 px\n",
                    gaps[gaps.size() / 2], gaps[(size_t)((double)(gaps.size() - 1) * 0.99)], gaps.back(), over, gaps.size());
    }
    if (g_abort != kNone || calibrated < 3 || g_modal_steps < kSteps * 9 / 10 || frames < 100) {
        std::printf("NOT CONCLUSIVE (abort code %d)\n", (int)g_abort);
        return 2;
    }
    std::printf(black == 0 ? "PASSED\n" : "FAILED\n");
    return black == 0 ? 0 : 3;
}

}   /* namespace */

int main(int argc, char **argv)
{
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuSwapchainDesc sd = lnv_gpu_swapchain_desc_default();
    LnvNativeSurface surface;
    WNDCLASSW wc = {};
    RECT r;
    POINT origin = {0, 0};
    int32_t pw = 0, ph = 0;
    bool shown = false;
    double shown_at = 0.0;
    if (!parse(argc, argv)) {
        std::printf("usage: %s [d3d11|d3d12] [transparent] [chrome] [left] [old] [idle=SECONDS] [out=PREFIX]\n", argv[0]);
        return 1;
    }
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    g_main_tid = GetCurrentThreadId();
    pd.backend = LNV_PLATFORM_BACKEND_SDL3;
    pd.app_name = "Lunivect drag-resize test";
    if (lnv_context_create(nullptr, &g_ctx) != LNV_OK) return fail("context");
    if (lnv_platform_create(g_ctx, &pd, &g_platform) != LNV_OK) return fail("platform");
    g_back_x = (GetSystemMetrics(SM_CXSCREEN) - kBackW) / 2;
    g_back_y = (GetSystemMetrics(SM_CYSCREEN) - kBackH) / 2 - 30;
    if (g_back_x < 0 || g_back_y < 0) {
        std::printf("the primary display must be larger than %d x %d pixels\n", kBackW, kBackH + 60);
        return 1;
    }
    wc.lpfnWndProc = back_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"LnvManualDragBackdrop";
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    RegisterClassW(&wc);
    g_back = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, L"", WS_POPUP,
                             g_back_x, g_back_y, kBackW, kBackH, nullptr, nullptr, wc.hInstance, nullptr);
    wd.title = " ";
    wd.width = 380;
    wd.height = 260;
    wd.flags = LNV_PLATFORM_WINDOW_RESIZABLE | LNV_PLATFORM_WINDOW_HIDDEN | LNV_PLATFORM_WINDOW_ALWAYS_ON_TOP;
    if (g_opt.transparent) wd.flags |= LNV_PLATFORM_WINDOW_TRANSPARENT | LNV_PLATFORM_WINDOW_NO_ACTIVATE;
    if (g_opt.chrome) wd.flags |= LNV_PLATFORM_WINDOW_CUSTOM_CHROME;
    if (!g_opt.old) wd.background = lnv_color8(0u, 60u, 60u, 255u);   /* neither black nor the content */
    if (lnv_platform_window_create(g_platform, &wd, &g_window) != LNV_OK) return fail("window");
    (void)lnv_platform_window_native_surface(g_window, &surface);
    g_hwnd = (HWND)surface.window;
    GetWindowRect(g_hwnd, &r);
    SetWindowPos(g_hwnd, nullptr, g_opt.left ? g_back_x + kBackW - 40 - (r.right - r.left) : g_back_x + 40,
                 g_back_y + 60, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    ClientToScreen(g_hwnd, &origin);
    g_client_top = origin.y - g_back_y;
    gd.backend = g_opt.backend;
    if (lnv_gpu_device_create(g_ctx, &gd, &g_device) != LNV_OK) return fail("device");
    lnv_platform_window_pixel_size(g_window, &pw, &ph);
    sd.surface = surface;
    sd.width = (uint32_t)pw;
    sd.height = (uint32_t)ph;
    if (g_opt.transparent) sd.alpha_mode = LNV_GPU_ALPHA_PREMULTIPLIED;
    if (lnv_gpu_swapchain_create(g_device, &sd, &g_swapchain) != LNV_OK) return fail("swapchain");
    (void)lnv_platform_set_live_resize_callback(g_platform, on_live_resize, nullptr);
    if (!g_opt.old && lnv_platform_set_resize_ahead(g_platform, true) != LNV_OK) return fail("resize ahead");
    HWINEVENTHOOK hook = SetWinEventHook(EVENT_SYSTEM_MOVESIZESTART, EVENT_SYSTEM_MOVESIZEEND, nullptr, on_win_event,
                                         GetCurrentProcessId(), 0, WINEVENT_OUTOFCONTEXT);
    render();
    std::thread capture_thread(capture);
    while (!g_capture_ready && !g_capture_failed) Sleep(10);
    if (g_capture_failed) {
        capture_thread.join();
        std::printf("cannot capture the screen (a remote session, or another program duplicates it)\n");
        return 1;
    }
    SetConsoleCtrlHandler(on_console_event, TRUE);
    std::printf("waiting until keyboard and mouse have been idle for %d s ...\n", g_opt.idle_s);
    std::thread drive_thread(drive);
    while (g_phase != kQuit) {
        if (g_phase >= kCalibrate && !shown) {
            shown = true;
            shown_at = now_ms();
            ShowWindow(g_back, SW_SHOWNOACTIVATE);
            UpdateWindow(g_back);
            (void)lnv_platform_window_show(g_window);
        }
        drain();
        if (shown) render();
        else Sleep(20);
        if (g_capture_failed || (shown && now_ms() - shown_at > 30000.0)) {
            g_abort = kTimeout;
            g_phase = kQuit;   /* drive() still finishes its steps and releases the button */
        }
    }
    drive_thread.join();
    capture_thread.join();
    ShowWindow(g_back, SW_HIDE);
    if (hook != nullptr) UnhookWinEvent(hook);
    lnv_gpu_swapchain_destroy(g_swapchain);
    lnv_gpu_device_destroy(g_device);
    lnv_platform_window_destroy(g_window);
    lnv_platform_destroy(g_platform);
    lnv_context_destroy(g_ctx);
    DestroyWindow(g_back);
    return report();
}
