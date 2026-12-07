/*
 * PoC-3 minimal native Win32 baseline (T2-POC-3, ADR-0004):
 *   - IMM32 inline composition (GCS_COMPSTR / GCS_COMPATTR / GCS_CURSORPOS / GCS_RESULTSTR)
 *     + ImmSetCandidateWindow(CFS_EXCLUDE) + ImmSetCompositionWindow(CFS_POINT)
 *   - Borderless custom titlebar keeping WS_OVERLAPPEDWINDOW + WM_NCCALCSIZE + DWM shadow +
 *     WM_NCHITTEST(HTCAPTION / HTMAXBUTTON / HTMINBUTTON / HTCLOSE / resize) -> Win11 Snap Layouts
 *   - Per-Monitor V2 DPI (WM_DPICHANGED)
 *   - Input timestamps: GetMessageTime() vs QueryPerformanceCounter() + Raw Input (WM_INPUT)
 *   - Automated timestamp benchmark mode: --bench-timestamps [--out <json>]
 * SPDX-License-Identifier: MIT
 */
#include "poc3_common.h"

#include <imm.h>
#include <windowsx.h>

#include <atomic>
#include <thread>

namespace {

struct Win32App {
    HWND hwnd = nullptr;
    poc3::UiLayout ly;
    poc3::UiState st;
    poc3::DibCanvas dib;
    bool ncmouse_tracked = false;

    /* Automated timestamp benchmark state */
    bool bench_mode = false;
    std::string bench_out;
    std::vector<poc3::BenchSample> bench_samples;
    std::atomic<int64_t> bench_last_post_ns{0};
    std::atomic<int> bench_phase{0};
    std::atomic<bool> bench_stalled{false};
    int64_t msg_clock_offset_ns = 0; /* qpc_now_ns - GetMessageTime()*1e6 at start */
    uint32_t bench_recv_count = 0;
};

static int64_t msg_time_to_qpc_ns(Win32App *app, DWORD msg_ms)
{
    /* Map 32-bit GetMessageTime() ms onto QPC ns via startup offset (same model as SDL3). */
    int64_t now = poc3::qpc_now_ns();
    int64_t ts = static_cast<int64_t>(msg_ms) * 1000000LL + app->msg_clock_offset_ns;
    if (ts > now) {
        app->msg_clock_offset_ns -= (ts - now);
        ts = now;
    }
    return ts;
}

static void update_ime_window(Win32App *app, const poc3::RectI &area, int cursor_off_px)
{
    HIMC himc = ImmGetContext(app->hwnd);
    if (!himc) return;

    COMPOSITIONFORM cf = {};
    cf.dwStyle = CFS_POINT;
    cf.ptCurrentPos.x = area.x + cursor_off_px;
    cf.ptCurrentPos.y = area.y;
    ImmSetCompositionWindow(himc, &cf);

    CANDIDATEFORM cand = {};
    cand.dwIndex = 0;
    cand.dwStyle = CFS_EXCLUDE;
    cand.ptCurrentPos.x = area.x + cursor_off_px;
    cand.ptCurrentPos.y = area.y;
    cand.rcArea.left = area.x;
    cand.rcArea.top = area.y;
    cand.rcArea.right = area.x + area.w;
    cand.rcArea.bottom = area.y + area.h;
    ImmSetCandidateWindow(himc, &cand);

    ImmReleaseContext(app->hwnd, himc);
    app->st.last_ime_rect = area;
    app->st.last_ime_cursor_px = cursor_off_px;
}

static void repaint_window(Win32App *app)
{
    if (!app->hwnd || app->bench_mode) return;
    RECT rc = {};
    GetClientRect(app->hwnd, &rc);
    app->ly.width = rc.right - rc.left;
    app->ly.height = rc.bottom - rc.top;
    app->st.maximized = (IsZoomed(app->hwnd) != FALSE);
    app->st.hkl_id = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(GetKeyboardLayout(0)) & 0xFFFFFFFFu);

    poc3::RectI area = {};
    int cursor_off = 0;
    poc3::render_ui(app->dib, app->ly, app->st, &area, &cursor_off);
    if (area.x != app->st.last_ime_rect.x || area.y != app->st.last_ime_rect.y ||
        cursor_off != app->st.last_ime_cursor_px) {
        update_ime_window(app, area, cursor_off);
    }

    InvalidateRect(app->hwnd, nullptr, FALSE);
}

static LRESULT hit_test_custom_titlebar(Win32App *app, POINT pt_screen)
{
    POINT pt = pt_screen;
    ScreenToClient(app->hwnd, &pt);

    if (app->ly.btn_close().contains(pt.x, pt.y)) return HTCLOSE;
    if (app->ly.btn_max().contains(pt.x, pt.y)) return HTMAXBUTTON;
    if (app->ly.btn_min().contains(pt.x, pt.y)) return HTMINBUTTON;

    /* Resize borders (disabled when maximized); match Windows frame + padded border (>= 8 DIP). */
    if (!IsZoomed(app->hwnd)) {
        RECT crc = {};
        GetClientRect(app->hwnd, &crc);
        const int cw = crc.right - crc.left;
        const int ch = crc.bottom - crc.top;
        const UINT dpi = GetDpiForWindow(app->hwnd);
        const int sys_b = GetSystemMetricsForDpi(SM_CXFRAME, dpi) +
                          GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
        const int b = (std::max)(sys_b, app->ly.dip(8.0f));
        const bool left = pt.x < b;
        const bool right = pt.x >= cw - b;
        const bool top = pt.y < b;
        const bool bottom = pt.y >= ch - b;
        if (top && left) return HTTOPLEFT;
        if (top && right) return HTTOPRIGHT;
        if (bottom && left) return HTBOTTOMLEFT;
        if (bottom && right) return HTBOTTOMRIGHT;
        if (top) return HTTOP;
        if (bottom) return HTBOTTOM;
        if (left) return HTLEFT;
        if (right) return HTRIGHT;
    }

    if (app->ly.titlebar().contains(pt.x, pt.y)) return HTCAPTION;
    return HTCLIENT;
}

static void handle_ime_composition(Win32App *app, LPARAM lParam)
{
    HIMC himc = ImmGetContext(app->hwnd);
    if (!himc) return;

    if (lParam & GCS_RESULTSTR) {
        LONG bytes = ImmGetCompositionStringW(himc, GCS_RESULTSTR, nullptr, 0);
        if (bytes > 0) {
            std::wstring ws(static_cast<size_t>(bytes) / sizeof(wchar_t), L'\0');
            ImmGetCompositionStringW(himc, GCS_RESULTSTR, ws.data(), static_cast<DWORD>(bytes));
            std::string utf8 = poc3::wide_to_utf8(ws.c_str(), static_cast<int>(ws.size()));
            app->st.committed_utf8 += utf8;
            app->st.composition_utf8.clear();
            app->st.comp_cursor_cp = 0;
            app->st.comp_sel_len_cp = 0;
            app->st.log("[IME RESULT] \"%s\" (bytes=%zu)", utf8.c_str(), utf8.size());
        }
    }

    if (lParam & GCS_COMPSTR) {
        LONG bytes = ImmGetCompositionStringW(himc, GCS_COMPSTR, nullptr, 0);
        if (bytes > 0) {
            std::wstring ws(static_cast<size_t>(bytes) / sizeof(wchar_t), L'\0');
            ImmGetCompositionStringW(himc, GCS_COMPSTR, ws.data(), static_cast<DWORD>(bytes));
            app->st.composition_utf8 = poc3::wide_to_utf8(ws.c_str(), static_cast<int>(ws.size()));

            LONG cursor = 0;
            if (lParam & GCS_CURSORPOS) {
                cursor = ImmGetCompositionStringW(himc, GCS_CURSORPOS, nullptr, 0);
                if (cursor < 0) cursor = 0;
            } else {
                cursor = static_cast<LONG>(ws.size());
            }
            app->st.comp_cursor_cp = static_cast<int>(cursor);

            /* Parse GCS_COMPATTR to highlight the active target clause (ATTR_TARGET_CONVERTED / NOTCONVERTED). */
            int sel_start = -1, sel_len = 0;
            LONG abytes = ImmGetCompositionStringW(himc, GCS_COMPATTR, nullptr, 0);
            if (abytes > 0) {
                app->st.comp_attrs.resize(static_cast<size_t>(abytes));
                ImmGetCompositionStringW(himc, GCS_COMPATTR, app->st.comp_attrs.data(), static_cast<DWORD>(abytes));
                for (size_t i = 0; i < app->st.comp_attrs.size(); ++i) {
                    uint8_t a = app->st.comp_attrs[i];
                    if (a == ATTR_TARGET_CONVERTED || a == ATTR_TARGET_NOTCONVERTED) {
                        if (sel_start < 0) sel_start = static_cast<int>(i);
                        sel_len++;
                    } else if (sel_start >= 0) {
                        break;
                    }
                }
            }
            if (sel_start >= 0) {
                app->st.comp_cursor_cp = sel_start;
                app->st.comp_sel_len_cp = sel_len;
            } else {
                app->st.comp_sel_len_cp = 0;
            }

            app->st.log("[IME EDIT] \"%s\" cursor=%d sel_len=%d lParam=0x%X",
                        app->st.composition_utf8.c_str(), app->st.comp_cursor_cp, app->st.comp_sel_len_cp,
                        static_cast<unsigned>(lParam));
        } else {
            app->st.composition_utf8.clear();
            app->st.comp_cursor_cp = 0;
            app->st.comp_sel_len_cp = 0;
            app->st.log("[IME EDIT] (cleared)");
        }
    }

    ImmReleaseContext(app->hwnd, himc);
    repaint_window(app);
}

static LRESULT CALLBACK win32_wndproc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    Win32App *app = reinterpret_cast<Win32App *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto *cs = reinterpret_cast<CREATESTRUCTW *>(lParam);
        app = reinterpret_cast<Win32App *>(cs->lpCreateParams);
        app->hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
    if (!app) return DefWindowProcW(hwnd, msg, wParam, lParam);

    switch (msg) {
    case WM_NCCALCSIZE:
        if (wParam == TRUE && app->ly.has_custom_titlebar) {
            auto *nc = reinterpret_cast<NCCALCSIZE_PARAMS *>(lParam);
            if (IsZoomed(hwnd)) {
                UINT dpi = GetDpiForWindow(hwnd);
                int pad = GetSystemMetricsForDpi(SM_CXFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
                nc->rgrc[0].left += pad;
                nc->rgrc[0].top += pad;
                nc->rgrc[0].right -= pad;
                nc->rgrc[0].bottom -= pad;
            }
            return 0;
        }
        break;

    case WM_NCHITTEST:
        if (app->ly.has_custom_titlebar) {
            POINT pt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            return hit_test_custom_titlebar(app, pt);
        }
        break;

    case WM_NCMOUSEMOVE: {
        bool hmin = (wParam == HTMINBUTTON);
        bool hmax = (wParam == HTMAXBUTTON);
        bool hcls = (wParam == HTCLOSE);
        if (!app->ncmouse_tracked) {
            TRACKMOUSEEVENT tme = {};
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE | TME_NONCLIENT;
            tme.hwndTrack = hwnd;
            TrackMouseEvent(&tme);
            app->ncmouse_tracked = true;
        }
        if (hmin != app->st.hover_min || hmax != app->st.hover_max || hcls != app->st.hover_close) {
            app->st.hover_min = hmin;
            app->st.hover_max = hmax;
            app->st.hover_close = hcls;
            repaint_window(app);
        }
        return 0;
    }

    case WM_NCMOUSELEAVE:
        app->ncmouse_tracked = false;
        if (app->st.hover_min || app->st.hover_max || app->st.hover_close) {
            app->st.hover_min = app->st.hover_max = app->st.hover_close = false;
            repaint_window(app);
        }
        return 0;

    case WM_NCLBUTTONDOWN:
        if (wParam == HTMINBUTTON || wParam == HTMAXBUTTON || wParam == HTCLOSE) {
            return 0; /* suppress legacy Win95 caption button painting */
        }
        break;

    case WM_NCLBUTTONUP:
        if (wParam == HTMINBUTTON) { ShowWindow(hwnd, SW_MINIMIZE); return 0; }
        if (wParam == HTMAXBUTTON) { ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE); return 0; }
        if (wParam == HTCLOSE) { PostMessageW(hwnd, WM_CLOSE, 0, 0); return 0; }
        break;

    case WM_DPICHANGED: {
        UINT new_dpi = HIWORD(wParam);
        const RECT *sug = reinterpret_cast<const RECT *>(lParam);
        app->st.dpi = new_dpi;
        app->ly.scale = static_cast<float>(new_dpi) / 96.0f;
        SetWindowPos(hwnd, nullptr, sug->left, sug->top, sug->right - sug->left, sug->bottom - sug->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        app->st.log("[DPI] WM_DPICHANGED -> %u (%.0f%%)", new_dpi, app->ly.scale * 100.0f);
        repaint_window(app);
        return 0;
    }

    case WM_SIZE:
        repaint_window(app);
        return 0;

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        if (app->dib.hdc && app->dib.width > 0 && app->dib.height > 0) {
            BitBlt(hdc, 0, 0, app->dib.width, app->dib.height, app->dib.hdc, 0, 0, SRCCOPY);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_ERASEBKGND:
        return 1;

    case WM_LBUTTONDOWN: {
        int x = GET_X_LPARAM(lParam);
        int y = GET_Y_LPARAM(lParam);
        if (app->ly.btn_move_box().contains(x, y)) {
            app->ly.box_slot = (app->ly.box_slot + 1) % 3;
            app->st.log("[UI] Move IME box -> slot %d", app->ly.box_slot + 1);
            repaint_window(app);
            return 0;
        }
        if (app->ly.btn_clear().contains(x, y)) {
            app->st.committed_utf8.clear();
            app->st.composition_utf8.clear();
            app->st.log("[UI] Cleared text");
            repaint_window(app);
            return 0;
        }
        if (app->ly.btn_flush().contains(x, y)) {
            if (app->st.log_fp) std::fflush(app->st.log_fp);
            app->st.log("[UI] Flushed log -> %s", app->st.log_path.c_str());
            repaint_window(app);
            return 0;
        }
        break;
    }

    case WM_MOUSEMOVE: {
        if (app->st.hover_min || app->st.hover_max || app->st.hover_close) {
            app->st.hover_min = app->st.hover_max = app->st.hover_close = false;
            repaint_window(app);
        }
        if (!app->bench_mode) {
            DWORD mt = static_cast<DWORD>(GetMessageTime());
            int64_t qpc = poc3::qpc_now_ns();
            int64_t evt = msg_time_to_qpc_ns(app, mt);
            app->st.ts.record(mt, static_cast<double>(qpc - evt) / 1e6);
        }
        return 0;
    }

    case WM_INPUT: {
        if (!app->bench_mode) {
            DWORD mt = static_cast<DWORD>(GetMessageTime());
            int64_t qpc = poc3::qpc_now_ns();
            int64_t evt = msg_time_to_qpc_ns(app, mt);
            app->st.ts.record(mt, static_cast<double>(qpc - evt) / 1e6);
        }
        break;
    }

    case WM_KEYDOWN: {
        DWORD mt = static_cast<DWORD>(GetMessageTime());
        int64_t qpc = poc3::qpc_now_ns();
        int64_t evt = msg_time_to_qpc_ns(app, mt);
        if (app->bench_mode && wParam == 'A') {
            poc3::BenchSample s;
            s.phase = app->bench_phase.load(std::memory_order_acquire);
            s.post_qpc_ns = app->bench_last_post_ns.load(std::memory_order_acquire);
            s.dispatch_qpc_ns = qpc;
            s.evt_qpc_ns = evt;
            s.msg_time_ms = mt;
            s.stalled = app->bench_stalled.load(std::memory_order_acquire);
            app->bench_samples.push_back(s);
            app->bench_recv_count++;
            return 0;
        }
        app->st.ts.record(mt, static_cast<double>(qpc - evt) / 1e6);
        if (wParam == VK_F2) {
            app->ly.box_slot = (app->ly.box_slot + 1) % 3;
            app->st.log("[UI] Move IME box -> slot %d", app->ly.box_slot + 1);
            repaint_window(app);
            return 0;
        }
        if (wParam == VK_F3) {
            app->st.committed_utf8.clear();
            app->st.composition_utf8.clear();
            app->st.log("[UI] Cleared text");
            repaint_window(app);
            return 0;
        }
        if (wParam == VK_F4) {
            if (app->st.log_fp) std::fflush(app->st.log_fp);
            app->st.log("[UI] Flushed log -> %s", app->st.log_path.c_str());
            repaint_window(app);
            return 0;
        }
        if (wParam == VK_BACK && app->st.composition_utf8.empty()) {
            poc3::utf8_pop_back(app->st.committed_utf8);
            repaint_window(app);
            return 0;
        }
        if (wParam == VK_ESCAPE && app->st.composition_utf8.empty()) {
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            return 0;
        }
        break;
    }

    case WM_CHAR: {
        if (!app->bench_mode && wParam >= 0x20 && wParam != 0x7F) {
            wchar_t ch = static_cast<wchar_t>(wParam);
            std::string utf8 = poc3::wide_to_utf8(&ch, 1);
            app->st.committed_utf8 += utf8;
            app->st.log("[CHAR] \"%s\" (U+%04X)", utf8.c_str(), static_cast<unsigned>(ch));
            repaint_window(app);
        }
        return 0;
    }

    case WM_INPUTLANGCHANGE:
        app->st.hkl_id = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(GetKeyboardLayout(0)) & 0xFFFFFFFFu);
        app->st.log("[IME] WM_INPUTLANGCHANGE HKL=0x%08X", app->st.hkl_id);
        repaint_window(app);
        return 0;

    case WM_IME_SETCONTEXT:
        lParam &= ~static_cast<LPARAM>(ISC_SHOWUICOMPOSITIONWINDOW);
        return DefWindowProcW(hwnd, msg, wParam, lParam);

    case WM_IME_STARTCOMPOSITION:
        app->st.log("[IME] WM_IME_STARTCOMPOSITION");
        update_ime_window(app, app->st.last_ime_rect, app->st.last_ime_cursor_px);
        return 0; /* suppress OS floating composition window */

    case WM_IME_COMPOSITION:
        handle_ime_composition(app, lParam);
        return 0;

    case WM_IME_ENDCOMPOSITION:
        app->st.composition_utf8.clear();
        app->st.comp_cursor_cp = 0;
        app->st.comp_sel_len_cp = 0;
        app->st.log("[IME] WM_IME_ENDCOMPOSITION");
        repaint_window(app);
        return 0;

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static int run_bench_timestamps(Win32App &app)
{
    /* Establish startup clock offset using a dummy posted message's GetMessageTime(). */
    PostMessageW(app.hwnd, WM_USER + 1, 0, 0);
    MSG msg = {};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_USER + 1) {
            app.msg_clock_offset_ns = poc3::qpc_now_ns() - static_cast<int64_t>(msg.time) * 1000000LL;
            break;
        }
        DispatchMessageW(&msg);
    }

    std::atomic<bool> done{false};
    std::thread pacer([&]() {
        /* Phase 0: 100 events at 3 ms spacing */
        app.bench_phase.store(0, std::memory_order_release);
        app.bench_stalled.store(false, std::memory_order_release);
        for (int i = 0; i < 100; ++i) {
            int64_t target = poc3::qpc_now_ns() + 3000000LL;
            while (poc3::qpc_now_ns() < target) { SwitchToThread(); }
            app.bench_last_post_ns.store(poc3::qpc_now_ns(), std::memory_order_release);
            PostMessageW(app.hwnd, WM_KEYDOWN, 'A', 0);
            /* Wait briefly so main thread reads each sample before next post overwrites post_ns */
            int64_t wait_end = poc3::qpc_now_ns() + 50000000LL;
            while (app.bench_recv_count <= static_cast<uint32_t>(i) && poc3::qpc_now_ns() < wait_end) {
                SwitchToThread();
            }
        }
        /* Phase 1: 40 events where main thread stalls 22 ms before dispatching */
        app.bench_phase.store(1, std::memory_order_release);
        for (int i = 0; i < 40; ++i) {
            int64_t target = poc3::qpc_now_ns() + 4000000LL;
            while (poc3::qpc_now_ns() < target) { SwitchToThread(); }
            app.bench_stalled.store(true, std::memory_order_release);
            PostMessageW(app.hwnd, WM_USER + 2, 0, 0); /* ask main thread to stall 22 ms */
            int64_t stall_lead = poc3::qpc_now_ns() + 4000000LL;
            while (poc3::qpc_now_ns() < stall_lead) { SwitchToThread(); }
            app.bench_last_post_ns.store(poc3::qpc_now_ns(), std::memory_order_release);
            PostMessageW(app.hwnd, WM_KEYDOWN, 'A', 0);
            int64_t wait_end = poc3::qpc_now_ns() + 100000000LL;
            while (app.bench_recv_count <= static_cast<uint32_t>(100 + i) && poc3::qpc_now_ns() < wait_end) {
                SwitchToThread();
            }
        }
        done.store(true, std::memory_order_release);
        PostMessageW(app.hwnd, WM_CLOSE, 0, 0);
    });

    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_USER + 2) {
            int64_t end = poc3::qpc_now_ns() + 22000000LL;
            while (poc3::qpc_now_ns() < end) { Sleep(1); }
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    pacer.join();
    poc3::write_bench_report("win32_native", app.bench_out, app.bench_samples);
    return 0;
}

} /* namespace */

int main(int argc, char **argv)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    Win32App app;
    app.st.backend_title = "PoC-3 Win32 Native";
    app.st.mode_summary = "Custom Titlebar (WM_NCCALCSIZE + HTMAXBUTTON) | IMM32 Inline | RawInput";
    std::string log_path = "poc3_win32_session.log";

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--bench-timestamps") == 0) {
            app.bench_mode = true;
        } else if (std::strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
            app.bench_out = argv[++i];
        } else if (std::strcmp(argv[i], "--log") == 0 && i + 1 < argc) {
            log_path = argv[++i];
        } else if (std::strcmp(argv[i], "--native-titlebar") == 0) {
            app.ly.has_custom_titlebar = false;
            app.st.mode_summary = "Native Titlebar | IMM32 Inline | RawInput";
        }
    }

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = win32_wndproc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"LunivectPoc3Win32Class";
    if (!RegisterClassExW(&wc)) return 1;

    HWND hwnd = CreateWindowExW(
        0, wc.lpszClassName, L"Lunivect PoC-3: Native Win32",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 960, 640,
        nullptr, nullptr, wc.hInstance, &app);
    if (!hwnd) return 1;

    app.st.dpi = GetDpiForWindow(hwnd);
    app.ly.scale = static_cast<float>(app.st.dpi) / 96.0f;
    SetWindowPos(hwnd, nullptr, 0, 0, app.ly.dip(960.0f), app.ly.dip(640.0f),
                 SWP_NOMOVE | SWP_NOZORDER | SWP_FRAMECHANGED);

    if (app.ly.has_custom_titlebar) {
        /* 1 px bottom margin restores DWM drop shadow and Windows 11 rounded corners under WM_NCCALCSIZE=0. */
        MARGINS margins = {0, 0, 0, 1};
        DwmExtendFrameIntoClientArea(hwnd, &margins);
    }

    if (app.bench_mode) {
        return run_bench_timestamps(app);
    }

    /* Register Raw Input (mouse + keyboard) for interactive timestamp accuracy observation. */
    RAWINPUTDEVICE rids[2] = {};
    rids[0].usUsagePage = 0x01; rids[0].usUsage = 0x02; rids[0].hwndTarget = hwnd; /* mouse */
    rids[1].usUsagePage = 0x01; rids[1].usUsage = 0x06; rids[1].hwndTarget = hwnd; /* keyboard */
    RegisterRawInputDevices(rids, 2, sizeof(RAWINPUTDEVICE));

    app.msg_clock_offset_ns = poc3::qpc_now_ns() - static_cast<int64_t>(GetTickCount()) * 1000000LL;
    app.st.open_log(log_path);
    app.st.log("[INIT] Win32 native ready (DPI=%u, custom_titlebar=%d). Hover [] for Win11 Snap Layouts; type with IME.",
               app.st.dpi, app.ly.has_custom_titlebar ? 1 : 0);

    ShowWindow(hwnd, SW_SHOW);
    repaint_window(&app);

    MSG msg = {};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    app.st.close_log();
    return 0;
}
