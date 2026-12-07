/*
 * PoC-3 SDL3 3.4.22 probe (T2-POC-3, ADR-0004):
 *   - IME modes: --ime-hint=composition (default) vs --ime-hint=none
 *     logs every SDL_EVENT_TEXT_EDITING / SDL_EVENT_TEXT_INPUT / SDL_SetTextInputArea
 *   - Titlebar modes:
 *       --titlebar=sdl          : SDL_WINDOW_BORDERLESS | SDL_WINDOW_RESIZABLE + SDL_SetWindowHitTest
 *       --titlebar=sdl-subclass : SDL3 window + minimal SetWindowSubclass(WM_NCCALCSIZE + HTMAXBUTTON)
 *       --titlebar=native       : standard system chrome (baseline for pure IME testing)
 *   - Per-Monitor DPI (SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED)
 *   - Input timestamps: SDL_Event.common.timestamp vs GetMessageTime() vs QueryPerformanceCounter()
 *   - Automated timestamp benchmark mode: --bench-timestamps [--out <json>]
 * SPDX-License-Identifier: MIT
 */
#include "poc3_common.h"

#include <SDL3/SDL.h>
#include <commctrl.h>
#include <windowsx.h>

#include <atomic>
#include <thread>

namespace {

enum class TitlebarMode {
    SdlHitTest,
    SdlWin32Subclass,
    Native
};

struct SdlApp {
    SDL_Window *win = nullptr;
    HWND hwnd = nullptr;
    TitlebarMode tb_mode = TitlebarMode::SdlHitTest;
    std::string ime_hint = "composition";
    poc3::UiLayout ly;
    poc3::UiState st;
    poc3::DibCanvas dib;
    bool running = true;
    bool ncmouse_tracked = false;
    int64_t sdl_clock_offset_ns = 0; /* qpc_now_ns - SDL_GetTicksNS() */

    /* Automated timestamp benchmark */
    bool bench_mode = false;
    std::string bench_out;
    std::vector<poc3::BenchSample> bench_samples;
    std::atomic<int64_t> bench_last_post_ns{0};
    std::atomic<int> bench_phase{0};
    std::atomic<bool> bench_stalled{false};
    std::atomic<uint32_t> bench_recv_count{0};
    Uint32 stall_event_type = 0;
};

static int64_t sdl_ns_to_qpc_ns(const SdlApp *app, Uint64 sdl_ns)
{
    return static_cast<int64_t>(sdl_ns) + app->sdl_clock_offset_ns;
}

static void sync_ime_area(SdlApp *app, const poc3::RectI &area, int cursor_off_px)
{
    SDL_Rect r = {area.x, area.y, area.w, area.h};
    SDL_SetTextInputArea(app->win, &r, cursor_off_px);
    app->st.last_ime_rect = area;
    app->st.last_ime_cursor_px = cursor_off_px;
}

static void repaint_sdl(SdlApp *app)
{
    if (!app->win || app->bench_mode) return;
    int pw = 0, ph = 0;
    SDL_GetWindowSizeInPixels(app->win, &pw, &ph);
    if (pw <= 0 || ph <= 0) return;

    float sc = SDL_GetWindowDisplayScale(app->win);
    if (!(sc > 0.0f)) sc = 1.0f;
    app->ly.width = pw;
    app->ly.height = ph;
    app->ly.scale = sc;
    app->st.dpi = static_cast<uint32_t>(std::lround(sc * 96.0f));
    app->st.maximized = ((SDL_GetWindowFlags(app->win) & SDL_WINDOW_MAXIMIZED) != 0);
    app->st.hkl_id = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(GetKeyboardLayout(0)) & 0xFFFFFFFFu);

    poc3::RectI area = {};
    int cursor_off = 0;
    poc3::render_ui(app->dib, app->ly, app->st, &area, &cursor_off);
    if (area.x != app->st.last_ime_rect.x || area.y != app->st.last_ime_rect.y ||
        cursor_off != app->st.last_ime_cursor_px) {
        sync_ime_area(app, area, cursor_off);
    }

    SDL_Surface *surf = SDL_GetWindowSurface(app->win);
    if (surf && app->dib.bits && surf->w == app->dib.width && surf->h == app->dib.height) {
        if (SDL_LockSurface(surf)) {
            const uint8_t *src = static_cast<const uint8_t *>(app->dib.bits);
            uint8_t *dst = static_cast<uint8_t *>(surf->pixels);
            const size_t row_bytes = static_cast<size_t>(surf->w) * 4u;
            for (int y = 0; y < surf->h; ++y) {
                std::memcpy(dst + static_cast<size_t>(y) * static_cast<size_t>(surf->pitch),
                            src + static_cast<size_t>(y) * row_bytes, row_bytes);
            }
            SDL_UnlockSurface(surf);
            SDL_UpdateWindowSurface(app->win);
        }
    }
}

/* ---- Mode A: Pure SDL3 SDL_SetWindowHitTest (no HTMAXBUTTON available in SDL_HitTestResult) -- */

static SDL_HitTestResult SDLCALL sdl_hit_test_cb(SDL_Window *win, const SDL_Point *pt, void *userdata)
{
    auto *app = static_cast<SdlApp *>(userdata);
    const bool zoomed = ((SDL_GetWindowFlags(win) & SDL_WINDOW_MAXIMIZED) != 0);

    /* Buttons stay HTCLIENT (SDL_HITTEST_NORMAL) because SDL_HitTestResult has no MAXIMIZE_BUTTON. */
    if (app->ly.btn_close().contains(pt->x, pt->y) ||
        app->ly.btn_max().contains(pt->x, pt->y) ||
        app->ly.btn_min().contains(pt->x, pt->y)) {
        return SDL_HITTEST_NORMAL;
    }

    if (!zoomed) {
        const UINT dpi = app->hwnd ? GetDpiForWindow(app->hwnd) : 96u;
        const int sys_b = GetSystemMetricsForDpi(SM_CXFRAME, dpi) +
                          GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
        const int b = (std::max)(sys_b, app->ly.dip(8.0f));
        const bool left = pt->x < b;
        const bool right = pt->x >= app->ly.width - b;
        const bool top = pt->y < b;
        const bool bottom = pt->y >= app->ly.height - b;
        if (top && left) return SDL_HITTEST_RESIZE_TOPLEFT;
        if (top && right) return SDL_HITTEST_RESIZE_TOPRIGHT;
        if (bottom && left) return SDL_HITTEST_RESIZE_BOTTOMLEFT;
        if (bottom && right) return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
        if (top) return SDL_HITTEST_RESIZE_TOP;
        if (bottom) return SDL_HITTEST_RESIZE_BOTTOM;
        if (left) return SDL_HITTEST_RESIZE_LEFT;
        if (right) return SDL_HITTEST_RESIZE_RIGHT;
    }

    if (app->ly.titlebar().contains(pt->x, pt->y)) return SDL_HITTEST_DRAGGABLE;
    return SDL_HITTEST_NORMAL;
}

/* ---- Mode B: SDL3 + minimal Win32 SetWindowSubclass for WM_NCCALCSIZE + HTMAXBUTTON ---------- */

static LRESULT CALLBACK sdl_win32_subclass_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                                UINT_PTR uIdSubclass, DWORD_PTR dwRefData)
{
    (void)uIdSubclass;
    auto *app = reinterpret_cast<SdlApp *>(dwRefData);
    switch (msg) {
    case WM_NCCALCSIZE:
        if (wParam == TRUE) {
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

    case WM_NCHITTEST: {
        POINT pt = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ScreenToClient(hwnd, &pt);
        if (app->ly.btn_close().contains(pt.x, pt.y)) return HTCLOSE;
        if (app->ly.btn_max().contains(pt.x, pt.y)) return HTMAXBUTTON;
        if (app->ly.btn_min().contains(pt.x, pt.y)) return HTMINBUTTON;
        if (!IsZoomed(hwnd)) {
            RECT crc = {};
            GetClientRect(hwnd, &crc);
            const int cw = crc.right - crc.left;
            const int ch = crc.bottom - crc.top;
            const UINT dpi = GetDpiForWindow(hwnd);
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
            repaint_sdl(app);
        }
        return 0;
    }

    case WM_NCMOUSELEAVE:
        app->ncmouse_tracked = false;
        if (app->st.hover_min || app->st.hover_max || app->st.hover_close) {
            app->st.hover_min = app->st.hover_max = app->st.hover_close = false;
            repaint_sdl(app);
        }
        return 0;

    case WM_NCLBUTTONDOWN:
        if (wParam == HTMINBUTTON || wParam == HTMAXBUTTON || wParam == HTCLOSE) return 0;
        break;

    case WM_NCLBUTTONUP:
        if (wParam == HTMINBUTTON) { SDL_MinimizeWindow(app->win); return 0; }
        if (wParam == HTMAXBUTTON) {
            if (SDL_GetWindowFlags(app->win) & SDL_WINDOW_MAXIMIZED) SDL_RestoreWindow(app->win);
            else SDL_MaximizeWindow(app->win);
            return 0;
        }
        if (wParam == HTCLOSE) {
            app->running = false;
            return 0;
        }
        break;
    }
    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

static int run_bench_timestamps(SdlApp &app)
{
    app.stall_event_type = SDL_RegisterEvents(1);
    /* Calibrate clock offset right before posting messages */
    app.sdl_clock_offset_ns = poc3::qpc_now_ns() - static_cast<int64_t>(SDL_GetTicksNS());

    std::thread pacer([&]() {
        /* Phase 0: 100 events at 3 ms spacing */
        app.bench_phase.store(0, std::memory_order_release);
        app.bench_stalled.store(false, std::memory_order_release);
        for (int i = 0; i < 100; ++i) {
            int64_t target = poc3::qpc_now_ns() + 3000000LL;
            while (poc3::qpc_now_ns() < target) { SwitchToThread(); }
            app.bench_last_post_ns.store(poc3::qpc_now_ns(), std::memory_order_release);
            PostMessageW(app.hwnd, WM_KEYDOWN, 'A', (0x1E << 16));
            int64_t wait_end = poc3::qpc_now_ns() + 50000000LL;
            while (app.bench_recv_count.load(std::memory_order_acquire) <= static_cast<uint32_t>(i) &&
                   poc3::qpc_now_ns() < wait_end) {
                SwitchToThread();
            }
        }
        /* Phase 1: 40 events while main thread stalls 22 ms before pumping */
        app.bench_phase.store(1, std::memory_order_release);
        for (int i = 0; i < 40; ++i) {
            int64_t target = poc3::qpc_now_ns() + 4000000LL;
            while (poc3::qpc_now_ns() < target) { SwitchToThread(); }
            app.bench_stalled.store(true, std::memory_order_release);
            SDL_Event se;
            SDL_zero(se);
            se.type = app.stall_event_type;
            SDL_PushEvent(&se);
            int64_t lead = poc3::qpc_now_ns() + 4000000LL;
            while (poc3::qpc_now_ns() < lead) { SwitchToThread(); }
            app.bench_last_post_ns.store(poc3::qpc_now_ns(), std::memory_order_release);
            PostMessageW(app.hwnd, WM_KEYDOWN, 'A', (0x1E << 16));
            int64_t wait_end = poc3::qpc_now_ns() + 100000000LL;
            while (app.bench_recv_count.load(std::memory_order_acquire) <= static_cast<uint32_t>(100 + i) &&
                   poc3::qpc_now_ns() < wait_end) {
                SwitchToThread();
            }
        }
        SDL_Event qe;
        SDL_zero(qe);
        qe.type = SDL_EVENT_QUIT;
        SDL_PushEvent(&qe);
    });

    SDL_Event ev;
    while (SDL_WaitEvent(&ev)) {
        if (ev.type == SDL_EVENT_QUIT) break;
        if (ev.type == app.stall_event_type) {
            int64_t end = poc3::qpc_now_ns() + 22000000LL;
            while (poc3::qpc_now_ns() < end) { Sleep(1); }
            continue;
        }
        if (ev.type == SDL_EVENT_KEY_DOWN && ev.key.key == SDLK_A) {
            int64_t qpc = poc3::qpc_now_ns();
            int64_t evt = sdl_ns_to_qpc_ns(&app, ev.common.timestamp);
            poc3::BenchSample s;
            s.phase = app.bench_phase.load(std::memory_order_acquire);
            s.post_qpc_ns = app.bench_last_post_ns.load(std::memory_order_acquire);
            s.dispatch_qpc_ns = qpc;
            s.evt_qpc_ns = evt;
            s.msg_time_ms = static_cast<uint32_t>(ev.common.timestamp / 1000000ULL);
            s.stalled = app.bench_stalled.load(std::memory_order_acquire);
            app.bench_samples.push_back(s);
            app.bench_recv_count.fetch_add(1u, std::memory_order_release);
        }
    }

    pacer.join();
    poc3::write_bench_report("sdl3_3_4_22", app.bench_out, app.bench_samples);
    return 0;
}

} /* namespace */

int main(int argc, char **argv)
{
    SdlApp app;
    std::string log_path = "poc3_sdl3_session.log";

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--bench-timestamps") == 0) {
            app.bench_mode = true;
        } else if (std::strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
            app.bench_out = argv[++i];
        } else if (std::strcmp(argv[i], "--log") == 0 && i + 1 < argc) {
            log_path = argv[++i];
        } else if (std::strcmp(argv[i], "--ime-hint=none") == 0) {
            app.ime_hint = "none";
        } else if (std::strcmp(argv[i], "--ime-hint=composition") == 0) {
            app.ime_hint = "composition";
        } else if (std::strcmp(argv[i], "--titlebar=sdl") == 0) {
            app.tb_mode = TitlebarMode::SdlHitTest;
        } else if (std::strcmp(argv[i], "--titlebar=sdl-subclass") == 0) {
            app.tb_mode = TitlebarMode::SdlWin32Subclass;
        } else if (std::strcmp(argv[i], "--titlebar=native") == 0) {
            app.tb_mode = TitlebarMode::Native;
        }
    }

    /* Set SDL_HINT_IME_IMPLEMENTED_UI BEFORE SDL_Init / SDL_StartTextInput (read in IME_Init!). */
    if (app.ime_hint == "composition") {
        SDL_SetHint(SDL_HINT_IME_IMPLEMENTED_UI, "composition");
    }

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (app.tb_mode == TitlebarMode::SdlHitTest) {
        flags |= SDL_WINDOW_BORDERLESS;
    }
    if (app.bench_mode) {
        flags |= SDL_WINDOW_HIDDEN;
    }

    app.ly.has_custom_titlebar = (app.tb_mode != TitlebarMode::Native);
    app.st.backend_title = "PoC-3 SDL3 3.4.22";
    app.st.mode_summary =
        std::string("Titlebar=") +
        (app.tb_mode == TitlebarMode::SdlHitTest ? "SDL_HitTest"
         : app.tb_mode == TitlebarMode::SdlWin32Subclass ? "SDL+Win32Subclass(HTMAXBUTTON)"
                                                         : "Native") +
        " | IME_UI=" + app.ime_hint;

    app.win = SDL_CreateWindow("Lunivect PoC-3: SDL3 3.4.22", 960, 640, flags);
    if (!app.win) {
        std::fprintf(stderr, "SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }

    SDL_PropertiesID props = SDL_GetWindowProperties(app.win);
    app.hwnd = static_cast<HWND>(SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));

    /* Scale initial window size by display scale (same as Lunivect backend_sdl3.c) */
    int want_w = 960;
    int want_h = 640;
    {
        float sc = SDL_GetWindowDisplayScale(app.win);
        if (sc > 0.0f && sc != 1.0f) {
            want_w = static_cast<int>(960.0f * sc + 0.5f);
            want_h = static_cast<int>(640.0f * sc + 0.5f);
            SDL_SetWindowSize(app.win, want_w, want_h);
        }
    }

    if (app.tb_mode == TitlebarMode::SdlHitTest) {
        SDL_SetWindowHitTest(app.win, sdl_hit_test_cb, &app);
    } else if (app.tb_mode == TitlebarMode::SdlWin32Subclass && app.hwnd) {
        SetWindowSubclass(app.hwnd, sdl_win32_subclass_proc, 1, reinterpret_cast<DWORD_PTR>(&app));
        MARGINS margins = {0, 0, 0, 1};
        DwmExtendFrameIntoClientArea(app.hwnd, &margins);
        /*
         * Re-apply desired client dimensions after WM_NCCALCSIZE removes the standard frame;
         * otherwise the outer window rect (which included standard frame/caption) becomes the
         * client area (e.g. 1462x1016 instead of 1440x960 at 150% DPI).
         */
        SetWindowPos(app.hwnd, nullptr, 0, 0, want_w, want_h,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_FRAMECHANGED);
    }

    if (app.bench_mode) {
        int rc = run_bench_timestamps(app);
        if (app.tb_mode == TitlebarMode::SdlWin32Subclass && app.hwnd) {
            RemoveWindowSubclass(app.hwnd, sdl_win32_subclass_proc, 1);
        }
        SDL_DestroyWindow(app.win);
        SDL_Quit();
        return rc;
    }

    app.sdl_clock_offset_ns = poc3::qpc_now_ns() - static_cast<int64_t>(SDL_GetTicksNS());
    app.st.open_log(log_path);
    app.st.log("[INIT] SDL3 ready (%s). Hover [] to test Win11 Snap Layouts; type with IME.",
               app.st.mode_summary.c_str());

    SDL_StartTextInput(app.win);
    repaint_sdl(&app);

    SDL_Event ev;
    while (app.running && SDL_WaitEvent(&ev)) {
        bool need_paint = false;
        switch (ev.type) {
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            app.running = false;
            break;

        case SDL_EVENT_WINDOW_EXPOSED:
        case SDL_EVENT_WINDOW_RESIZED:
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        case SDL_EVENT_WINDOW_MAXIMIZED:
        case SDL_EVENT_WINDOW_RESTORED:
            need_paint = true;
            break;

        case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED: {
            float sc = SDL_GetWindowDisplayScale(app.win);
            app.st.log("[DPI] SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED -> %.0f%%", sc * 100.0f);
            need_paint = true;
            break;
        }

        case SDL_EVENT_WINDOW_HIT_TEST:
            app.st.log("[TITLEBAR] SDL_EVENT_WINDOW_HIT_TEST");
            need_paint = true;
            break;

        case SDL_EVENT_MOUSE_MOTION: {
            int x = static_cast<int>(ev.motion.x);
            int y = static_cast<int>(ev.motion.y);
            int64_t qpc = poc3::qpc_now_ns();
            int64_t evt = sdl_ns_to_qpc_ns(&app, ev.common.timestamp);
            app.st.ts.record(static_cast<uint32_t>(ev.common.timestamp / 1000000ULL),
                             static_cast<double>(qpc - evt) / 1e6);
            if (app.tb_mode == TitlebarMode::SdlHitTest) {
                bool hmin = app.ly.btn_min().contains(x, y);
                bool hmax = app.ly.btn_max().contains(x, y);
                bool hcls = app.ly.btn_close().contains(x, y);
                if (hmin != app.st.hover_min || hmax != app.st.hover_max || hcls != app.st.hover_close) {
                    app.st.hover_min = hmin;
                    app.st.hover_max = hmax;
                    app.st.hover_close = hcls;
                    need_paint = true;
                }
            } else if (app.st.hover_min || app.st.hover_max || app.st.hover_close) {
                app.st.hover_min = app.st.hover_max = app.st.hover_close = false;
                need_paint = true;
            }
            break;
        }

        case SDL_EVENT_MOUSE_BUTTON_DOWN: {
            int x = static_cast<int>(ev.button.x);
            int y = static_cast<int>(ev.button.y);
            if (app.tb_mode == TitlebarMode::SdlHitTest) {
                if (app.ly.btn_close().contains(x, y)) { app.running = false; break; }
                if (app.ly.btn_min().contains(x, y)) { SDL_MinimizeWindow(app.win); break; }
                if (app.ly.btn_max().contains(x, y)) {
                    if (SDL_GetWindowFlags(app.win) & SDL_WINDOW_MAXIMIZED) SDL_RestoreWindow(app.win);
                    else SDL_MaximizeWindow(app.win);
                    need_paint = true;
                    break;
                }
            }
            if (app.ly.btn_move_box().contains(x, y)) {
                app.ly.box_slot = (app.ly.box_slot + 1) % 3;
                app.st.log("[UI] Move IME box -> slot %d", app.ly.box_slot + 1);
                need_paint = true;
            } else if (app.ly.btn_clear().contains(x, y)) {
                app.st.committed_utf8.clear();
                app.st.composition_utf8.clear();
                app.st.log("[UI] Cleared text");
                need_paint = true;
            } else if (app.ly.btn_flush().contains(x, y)) {
                if (app.st.log_fp) std::fflush(app.st.log_fp);
                app.st.log("[UI] Flushed log -> %s", app.st.log_path.c_str());
                need_paint = true;
            }
            break;
        }

        case SDL_EVENT_KEY_DOWN: {
            int64_t qpc = poc3::qpc_now_ns();
            int64_t evt = sdl_ns_to_qpc_ns(&app, ev.common.timestamp);
            app.st.ts.record(static_cast<uint32_t>(ev.common.timestamp / 1000000ULL),
                             static_cast<double>(qpc - evt) / 1e6);
            if (ev.key.key == SDLK_F2) {
                app.ly.box_slot = (app.ly.box_slot + 1) % 3;
                app.st.log("[UI] Move IME box -> slot %d", app.ly.box_slot + 1);
                need_paint = true;
            } else if (ev.key.key == SDLK_F3) {
                app.st.committed_utf8.clear();
                app.st.composition_utf8.clear();
                app.st.log("[UI] Cleared text");
                need_paint = true;
            } else if (ev.key.key == SDLK_F4) {
                if (app.st.log_fp) std::fflush(app.st.log_fp);
                app.st.log("[UI] Flushed log -> %s", app.st.log_path.c_str());
                need_paint = true;
            } else if (ev.key.key == SDLK_BACKSPACE && app.st.composition_utf8.empty()) {
                poc3::utf8_pop_back(app.st.committed_utf8);
                need_paint = true;
            } else if (ev.key.key == SDLK_ESCAPE && app.st.composition_utf8.empty()) {
                app.running = false;
            }
            break;
        }

        case SDL_EVENT_TEXT_EDITING: {
            const char *txt = ev.edit.text ? ev.edit.text : "";
            app.st.composition_utf8 = txt;
            app.st.comp_cursor_cp = ev.edit.start;
            app.st.comp_sel_len_cp = ev.edit.length;
            app.st.log("[IME EDIT] \"%s\" start=%d length=%d", txt, ev.edit.start, ev.edit.length);
            need_paint = true;
            break;
        }

        case SDL_EVENT_TEXT_INPUT: {
            const char *txt = ev.text.text ? ev.text.text : "";
            app.st.committed_utf8 += txt;
            app.st.composition_utf8.clear();
            app.st.comp_cursor_cp = 0;
            app.st.comp_sel_len_cp = 0;
            app.st.log("[IME INPUT] \"%s\" (bytes=%zu)", txt, std::strlen(txt));
            need_paint = true;
            break;
        }

        default:
            break;
        }

        if (need_paint && app.running) {
            repaint_sdl(&app);
        }
    }

    app.st.close_log();
    SDL_StopTextInput(app.win);
    if (app.tb_mode == TitlebarMode::SdlWin32Subclass && app.hwnd) {
        RemoveWindowSubclass(app.hwnd, sdl_win32_subclass_proc, 1);
    }
    SDL_DestroyWindow(app.win);
    SDL_Quit();
    return 0;
}
