/*
 * PoC-3 shared utilities: QPC clock, UTF-8/UTF-16 conversion, GDI DIB surface renderer,
 * shared custom-titlebar & IME-box layout, timestamp statistics, and session logging.
 * SPDX-License-Identifier: MIT
 */
#ifndef POC3_COMMON_H
#define POC3_COMMON_H

#include <windows.h>
#include <dwmapi.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace poc3 {

inline int64_t qpc_now_ns()
{
    static LARGE_INTEGER freq = {};
    if (freq.QuadPart == 0) {
        QueryPerformanceFrequency(&freq);
    }
    LARGE_INTEGER now = {};
    QueryPerformanceCounter(&now);
    const int64_t sec = now.QuadPart / freq.QuadPart;
    const int64_t rem = now.QuadPart % freq.QuadPart;
    return sec * 1000000000LL + (rem * 1000000000LL) / freq.QuadPart;
}

/* Query Windows system timer resolution (100 ns units -> ms) without modifying it. */
inline void query_timer_resolution_ms(double *min_ms, double *max_ms, double *cur_ms)
{
    *min_ms = *max_ms = *cur_ms = 0.0;
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) return;
    typedef LONG(WINAPI * NtQueryTimerResolutionFn)(ULONG *, ULONG *, ULONG *);
    auto fn = reinterpret_cast<NtQueryTimerResolutionFn>(GetProcAddress(ntdll, "NtQueryTimerResolution"));
    if (!fn) return;
    ULONG mn = 0, mx = 0, cur = 0;
    if (fn(&mn, &mx, &cur) == 0) {
        *min_ms = static_cast<double>(mn) / 10000.0;
        *max_ms = static_cast<double>(mx) / 10000.0;
        *cur_ms = static_cast<double>(cur) / 10000.0;
    }
}

inline std::wstring utf8_to_wide(const std::string &s)
{
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

inline std::string wide_to_utf8(const wchar_t *ws, int len = -1)
{
    if (!ws || (len == 0)) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, ws, len, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    if (len < 0) n -= 1; /* exclude NUL */
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws, len, out.data(), n, nullptr, nullptr);
    return out;
}

/* Erase one UTF-8 codepoint from the end of `s`. */
inline void utf8_pop_back(std::string &s)
{
    while (!s.empty()) {
        unsigned char c = static_cast<unsigned char>(s.back());
        s.pop_back();
        if ((c & 0xC0u) != 0x80u) break;
    }
}

/* ---- Shared UI geometry (DIP -> physical px via scale) --------------------------------------- */

struct RectI {
    int x = 0, y = 0, w = 0, h = 0;
    bool contains(int px, int py) const { return px >= x && px < x + w && py >= y && py < y + h; }
};

struct UiLayout {
    int width = 960;
    int height = 640;
    float scale = 1.0f;
    bool has_custom_titlebar = true;
    int box_slot = 0; /* 0 = top-left, 1 = middle, 2 = bottom-right (to test IME candidate tracking) */

    int dip(float v) const { return static_cast<int>(std::lround(v * scale)); }

    RectI titlebar() const { return {0, 0, width, has_custom_titlebar ? dip(36.0f) : 0}; }
    RectI btn_close() const
    {
        if (!has_custom_titlebar) return {};
        int bw = dip(46.0f), bh = dip(36.0f);
        return {width - bw, 0, bw, bh};
    }
    RectI btn_max() const
    {
        if (!has_custom_titlebar) return {};
        int bw = dip(46.0f), bh = dip(36.0f);
        return {width - bw * 2, 0, bw, bh};
    }
    RectI btn_min() const
    {
        if (!has_custom_titlebar) return {};
        int bw = dip(46.0f), bh = dip(36.0f);
        return {width - bw * 3, 0, bw, bh};
    }
    RectI btn_move_box() const
    {
        int y = (has_custom_titlebar ? dip(42.0f) : dip(8.0f)) + dip(26.0f);
        return {dip(14.0f), y, dip(170.0f), dip(26.0f)};
    }
    RectI btn_clear() const
    {
        RectI m = btn_move_box();
        return {m.x + m.w + dip(8.0f), m.y, dip(110.0f), m.h};
    }
    RectI btn_flush() const
    {
        RectI c = btn_clear();
        return {c.x + c.w + dip(8.0f), c.y, dip(120.0f), c.h};
    }
    RectI ime_box() const
    {
        int top_base = btn_move_box().y + btn_move_box().h + dip(10.0f);
        int bw = (std::min)(dip(520.0f), width - dip(28.0f));
        int bh = dip(44.0f);
        if (box_slot == 0) {
            return {dip(14.0f), top_base, bw, bh};
        } else if (box_slot == 1) {
            int cx = (std::max)(dip(14.0f), (width - bw) / 2);
            int cy = top_base + dip(52.0f);
            return {cx, cy, bw, bh};
        } else {
            int rx = (std::max)(dip(14.0f), width - bw - dip(14.0f));
            int ry = (std::max)(top_base + dip(104.0f), height - bh - dip(16.0f));
            return {rx, ry, bw, bh};
        }
    }
    RectI log_box() const
    {
        int top = btn_move_box().y + btn_move_box().h + dip(162.0f);
        int bottom = (box_slot == 2) ? (ime_box().y - dip(10.0f)) : (height - dip(12.0f));
        if (bottom < top + dip(40.0f)) bottom = top + dip(40.0f);
        return {dip(14.0f), top, width - dip(28.0f), bottom - top};
    }
};

/* ---- Live timestamp & event logger ----------------------------------------------------------- */

struct TsStats {
    uint64_t count = 0;
    uint32_t last_msg_ms = 0;
    bool has_last_msg = false;
    uint32_t nonzero_msg_steps = 0;
    uint32_t min_nonzero_msg_step_ms = 0xFFFFFFFFu;
    std::vector<double> delta_qpc_minus_evt_ms;
    std::vector<uint32_t> msg_steps_ms;

    void record(uint32_t msg_time_ms, double qpc_minus_evt_ms)
    {
        count++;
        if (delta_qpc_minus_evt_ms.size() < 4096u) {
            delta_qpc_minus_evt_ms.push_back(qpc_minus_evt_ms);
        }
        if (has_last_msg) {
            uint32_t step = msg_time_ms - last_msg_ms;
            if (step > 0u && step < 1000u) {
                nonzero_msg_steps++;
                if (step < min_nonzero_msg_step_ms) min_nonzero_msg_step_ms = step;
                if (msg_steps_ms.size() < 4096u) msg_steps_ms.push_back(step);
            }
        }
        last_msg_ms = msg_time_ms;
        has_last_msg = true;
    }

    double p50_delta_ms() const
    {
        if (delta_qpc_minus_evt_ms.empty()) return 0.0;
        std::vector<double> tmp = delta_qpc_minus_evt_ms;
        std::sort(tmp.begin(), tmp.end());
        return tmp[tmp.size() / 2u];
    }
    double p95_delta_ms() const
    {
        if (delta_qpc_minus_evt_ms.empty()) return 0.0;
        std::vector<double> tmp = delta_qpc_minus_evt_ms;
        std::sort(tmp.begin(), tmp.end());
        return tmp[(tmp.size() * 95u) / 100u];
    }
};

struct UiState {
    std::string backend_title;
    std::string mode_summary;
    std::string committed_utf8;
    std::string composition_utf8;
    int comp_cursor_cp = 0;    /* codepoint index */
    int comp_sel_len_cp = 0;   /* selected/target clause length in codepoints */
    std::vector<uint8_t> comp_attrs; /* optional Win32 GCS_COMPATTR per UTF-16 unit */
    bool maximized = false;
    bool hover_min = false;
    bool hover_max = false;
    bool hover_close = false;
    uint32_t dpi = 96u;
    uint32_t hkl_id = 0u;
    RectI last_ime_rect = {};
    int last_ime_cursor_px = 0;
    TsStats ts;
    std::vector<std::string> log_lines;
    std::string log_path;
    FILE *log_fp = nullptr;

    void open_log(const std::string &path)
    {
        log_path = path;
        if (!path.empty()) {
            log_fp = std::fopen(path.c_str(), "wb");
            if (log_fp) {
                std::fprintf(log_fp, "# %s | %s\n", backend_title.c_str(), mode_summary.c_str());
                std::fflush(log_fp);
            }
        }
    }

    void close_log()
    {
        if (log_fp) {
            std::fprintf(log_fp, "# summary: events=%llu min_msg_step_ms=%u p50_delta_ms=%.3f p95_delta_ms=%.3f\n",
                         static_cast<unsigned long long>(ts.count),
                         ts.nonzero_msg_steps ? ts.min_nonzero_msg_step_ms : 0u,
                         ts.p50_delta_ms(), ts.p95_delta_ms());
            std::fclose(log_fp);
            log_fp = nullptr;
        }
    }

#if defined(__clang__) || defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    void log(const char *fmt, ...)
    {
        char buf[1024];
        va_list ap;
        va_start(ap, fmt);
        std::vsnprintf(buf, sizeof(buf), fmt, ap);
        va_end(ap);
        log_lines.emplace_back(buf);
        if (log_lines.size() > 200u) {
            log_lines.erase(log_lines.begin(), log_lines.begin() + 100);
        }
        if (log_fp) {
            std::fprintf(log_fp, "%s\n", buf);
            std::fflush(log_fp);
        }
    }
};

/* ---- Offscreen 32-bit BGRA GDI DIB renderer (shared identically by SDL3 & Win32) ------------- */

struct DibCanvas {
    HDC hdc = nullptr;
    HBITMAP bmp = nullptr;
    HBITMAP old_bmp = nullptr;
    void *bits = nullptr;
    int width = 0;
    int height = 0;

    void destroy()
    {
        if (hdc && old_bmp) SelectObject(hdc, old_bmp);
        if (bmp) DeleteObject(bmp);
        if (hdc) DeleteDC(hdc);
        hdc = nullptr;
        bmp = nullptr;
        old_bmp = nullptr;
        bits = nullptr;
        width = height = 0;
    }

    bool ensure(int w, int h)
    {
        if (w <= 0 || h <= 0) return false;
        if (hdc && width == w && height == h) return true;
        destroy();
        HDC screen = GetDC(nullptr);
        hdc = CreateCompatibleDC(screen);
        ReleaseDC(nullptr, screen);
        if (!hdc) return false;

        BITMAPINFO bi = {};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h; /* top-down */
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        bmp = CreateDIBSection(hdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!bmp || !bits) {
            destroy();
            return false;
        }
        old_bmp = static_cast<HBITMAP>(SelectObject(hdc, bmp));
        width = w;
        height = h;
        return true;
    }

    ~DibCanvas() { destroy(); }
};

inline void fill_rect(HDC hdc, const RectI &r, COLORREF c)
{
    if (r.w <= 0 || r.h <= 0) return;
    RECT rc = {r.x, r.y, r.x + r.w, r.y + r.h};
    HBRUSH br = CreateSolidBrush(c);
    FillRect(hdc, &rc, br);
    DeleteObject(br);
}

inline void frame_rect(HDC hdc, const RectI &r, COLORREF c, int thickness = 1)
{
    if (r.w <= 0 || r.h <= 0) return;
    HBRUSH br = CreateSolidBrush(c);
    for (int i = 0; i < thickness; ++i) {
        RECT rc = {r.x + i, r.y + i, r.x + r.w - i, r.y + r.h - i};
        FrameRect(hdc, &rc, br);
    }
    DeleteObject(br);
}

inline void draw_text_utf8(HDC hdc, const RectI &r, const std::string &s, COLORREF color, UINT flags)
{
    std::wstring ws = utf8_to_wide(s);
    RECT rc = {r.x, r.y, r.x + r.w, r.y + r.h};
    SetTextColor(hdc, color);
    SetBkMode(hdc, TRANSPARENT);
    DrawTextW(hdc, ws.c_str(), static_cast<int>(ws.size()), &rc, flags);
}

/* Measure width of `ws` in pixels under currently selected font. */
inline int measure_wstr_px(HDC hdc, const std::wstring &ws)
{
    if (ws.empty()) return 0;
    SIZE sz = {};
    GetTextExtentPoint32W(hdc, ws.c_str(), static_cast<int>(ws.size()), &sz);
    return sz.cx;
}

/* Render the full PoC-3 interactive UI into `dib` and return exact caret rect for IME positioning. */
inline void render_ui(DibCanvas &dib, const UiLayout &ly, UiState &st, RectI *out_ime_area, int *out_cursor_offset_px)
{
    if (!dib.ensure(ly.width, ly.height)) return;
    HDC hdc = dib.hdc;

    HFONT font_ui = CreateFontW(-ly.dip(14.0f), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                                L"Microsoft YaHei UI");
    HFONT font_input = CreateFontW(-ly.dip(20.0f), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                   OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                                   L"Microsoft YaHei UI");
    HFONT font_mono = CreateFontW(-ly.dip(12.0f), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FIXED_PITCH,
                                  L"Consolas");
    HGDIOBJ old_font = SelectObject(hdc, font_ui);

    /* Background */
    fill_rect(hdc, {0, 0, ly.width, ly.height}, RGB(245, 247, 250));

    /* Custom titlebar */
    if (ly.has_custom_titlebar) {
        RectI tb = ly.titlebar();
        fill_rect(hdc, tb, RGB(28, 34, 48));
        draw_text_utf8(hdc, {ly.dip(12.0f), 0, ly.width - ly.dip(160.0f), tb.h},
                       st.backend_title + "  |  " + st.mode_summary, RGB(236, 240, 248),
                       DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

        RectI bmin = ly.btn_min();
        RectI bmax = ly.btn_max();
        RectI bcls = ly.btn_close();
        fill_rect(hdc, bmin, st.hover_min ? RGB(56, 66, 88) : RGB(28, 34, 48));
        fill_rect(hdc, bmax, st.hover_max ? RGB(42, 118, 196) : RGB(28, 34, 48));
        fill_rect(hdc, bcls, st.hover_close ? RGB(212, 54, 62) : RGB(28, 34, 48));
        draw_text_utf8(hdc, bmin, "_", RGB(240, 244, 250), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        draw_text_utf8(hdc, bmax, st.maximized ? "R" : "[]", RGB(240, 244, 250), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        draw_text_utf8(hdc, bcls, "X", RGB(240, 244, 250), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    /* Status strip */
    {
        double tmin = 0, tmax = 0, tcur = 0;
        query_timer_resolution_ms(&tmin, &tmax, &tcur);
        char sbuf[512];
        std::snprintf(sbuf, sizeof(sbuf),
                      "DPI: %u (%.0f%%) | Size: %dx%d px | HKL: 0x%08X | TimerRes: %.2f ms | "
                      "Events: %llu | MinMsgStep: %u ms | P50(QPC-Evt): %.2f ms (P95: %.2f ms)",
                      st.dpi, ly.scale * 100.0f, ly.width, ly.height, st.hkl_id, tcur,
                      static_cast<unsigned long long>(st.ts.count),
                      st.ts.nonzero_msg_steps ? st.ts.min_nonzero_msg_step_ms : 0u,
                      st.ts.p50_delta_ms(), st.ts.p95_delta_ms());
        int sy = ly.has_custom_titlebar ? ly.dip(42.0f) : ly.dip(8.0f);
        draw_text_utf8(hdc, {ly.dip(14.0f), sy, ly.width - ly.dip(28.0f), ly.dip(22.0f)},
                       sbuf, RGB(36, 44, 62), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }

    /* Action buttons */
    {
        RectI bm = ly.btn_move_box();
        RectI bc = ly.btn_clear();
        RectI bf = ly.btn_flush();
        fill_rect(hdc, bm, RGB(224, 232, 246)); frame_rect(hdc, bm, RGB(120, 148, 198));
        fill_rect(hdc, bc, RGB(238, 238, 242)); frame_rect(hdc, bc, RGB(164, 170, 184));
        fill_rect(hdc, bf, RGB(238, 238, 242)); frame_rect(hdc, bf, RGB(164, 170, 184));
        draw_text_utf8(hdc, bm, "[F2] Move IME Box (" + std::to_string(ly.box_slot + 1) + "/3)", RGB(24, 42, 74),
                       DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        draw_text_utf8(hdc, bc, "[F3] Clear Text", RGB(24, 34, 48), DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        draw_text_utf8(hdc, bf, "[F4] Flush Log", RGB(24, 34, 48), DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }

    /* IME Input Box */
    {
        RectI ib = ly.ime_box();
        fill_rect(hdc, ib, RGB(255, 255, 255));
        frame_rect(hdc, ib, RGB(44, 108, 224), 2);

        SelectObject(hdc, font_input);
        int pad_x = ly.dip(10.0f);
        int tx = ib.x + pad_x;
        int ty = ib.y + ly.dip(8.0f);
        int th = ib.h - ly.dip(16.0f);

        std::wstring w_comm = utf8_to_wide(st.committed_utf8);
        std::wstring w_comp = utf8_to_wide(st.composition_utf8);

        int comm_w = measure_wstr_px(hdc, w_comm);
        int comp_w = measure_wstr_px(hdc, w_comp);

        /* Draw committed text */
        if (!w_comm.empty()) {
            RECT rc = {tx, ty, ib.x + ib.w - pad_x, ty + th};
            SetTextColor(hdc, RGB(20, 24, 32));
            SetBkMode(hdc, TRANSPARENT);
            DrawTextW(hdc, w_comm.c_str(), static_cast<int>(w_comm.size()), &rc,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }

        /* Draw inline IME composition (preedit) with dotted underline + target clause thick underline */
        int comp_x = tx + comm_w;
        if (!w_comp.empty()) {
            RECT rc = {comp_x, ty, ib.x + ib.w - pad_x, ty + th};
            SetTextColor(hdc, RGB(22, 92, 206));
            SetBkMode(hdc, TRANSPARENT);
            DrawTextW(hdc, w_comp.c_str(), static_cast<int>(w_comp.size()), &rc,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

            /* Dotted underline under whole composition */
            int uy = ib.y + ib.h - ly.dip(7.0f);
            int dot = (std::max)(2, ly.dip(2.0f));
            for (int x = comp_x; x < comp_x + comp_w; x += dot * 2) {
                fill_rect(hdc, {x, uy, dot, (std::max)(1, ly.dip(1.5f))}, RGB(44, 108, 224));
            }
            /* Thick underline under selected/target clause */
            if (st.comp_sel_len_cp > 0 && st.comp_cursor_cp >= 0) {
                size_t s0 = static_cast<size_t>((std::min)(st.comp_cursor_cp, static_cast<int>(w_comp.size())));
                size_t s1 = static_cast<size_t>((std::min)(st.comp_cursor_cp + st.comp_sel_len_cp,
                                                           static_cast<int>(w_comp.size())));
                int x0 = comp_x + measure_wstr_px(hdc, w_comp.substr(0, s0));
                int x1 = comp_x + measure_wstr_px(hdc, w_comp.substr(0, s1));
                if (x1 > x0) {
                    fill_rect(hdc, {x0, uy - ly.dip(1.0f), x1 - x0, (std::max)(2, ly.dip(3.0f))}, RGB(226, 98, 24));
                }
            }
        }

        /* Compute caret x inside composition or at end of committed text */
        int caret_offset_in_comp = 0;
        if (!w_comp.empty()) {
            size_t cidx = static_cast<size_t>((std::max)(0, (std::min)(st.comp_cursor_cp,
                                                                       static_cast<int>(w_comp.size()))));
            caret_offset_in_comp = measure_wstr_px(hdc, w_comp.substr(0, cidx));
        }
        int caret_x = comp_x + caret_offset_in_comp;
        if (caret_x > ib.x + ib.w - pad_x) caret_x = ib.x + ib.w - pad_x;

        /* Draw caret bar */
        fill_rect(hdc, {caret_x, ib.y + ly.dip(7.0f), (std::max)(2, ly.dip(2.0f)), ib.h - ly.dip(14.0f)},
                  RGB(218, 48, 64));

        /* Report IME area (whole input box or active composition span) + cursor offset */
        RectI area = {ib.x + pad_x, ib.y + ly.dip(6.0f), (std::max)(ly.dip(20.0f), ib.w - pad_x * 2),
                      ib.h - ly.dip(12.0f)};
        int cursor_off = (std::max)(0, caret_x - area.x);
        if (out_ime_area) *out_ime_area = area;
        if (out_cursor_offset_px) *out_cursor_offset_px = cursor_off;
    }

    /* Live Event Log Panel */
    {
        RectI lb = ly.log_box();
        fill_rect(hdc, lb, RGB(22, 26, 34));
        frame_rect(hdc, lb, RGB(58, 68, 86));
        SelectObject(hdc, font_mono);

        int lh = (std::max)(14, ly.dip(15.0f));
        int max_rows = (std::max)(1, (lb.h - ly.dip(10.0f)) / lh);
        size_t total = st.log_lines.size();
        size_t start = (total > static_cast<size_t>(max_rows)) ? (total - static_cast<size_t>(max_rows)) : 0u;
        int y = lb.y + ly.dip(6.0f);
        for (size_t i = start; i < total; ++i) {
            draw_text_utf8(hdc, {lb.x + ly.dip(8.0f), y, lb.w - ly.dip(16.0f), lh},
                           st.log_lines[i], RGB(214, 224, 240), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            y += lh;
        }
    }

    SelectObject(hdc, old_font);
    DeleteObject(font_ui);
    DeleteObject(font_input);
    DeleteObject(font_mono);
}

/* ---- Automated timestamp benchmark shared stats writer --------------------------------------- */

struct BenchSample {
    int phase = 0;        /* 0 = steady 3ms pace, 1 = 10ms pace with 22ms main-thread stalls */
    int64_t post_qpc_ns = 0;
    int64_t dispatch_qpc_ns = 0;
    int64_t evt_qpc_ns = 0;  /* event timestamp mapped into QPC ns */
    uint32_t msg_time_ms = 0;
    bool stalled = false;
};

inline void write_bench_report(const char *backend_name, const std::string &out_path,
                               const std::vector<BenchSample> &samples)
{
    double tmin = 0, tmax = 0, tcur = 0;
    query_timer_resolution_ms(&tmin, &tmax, &tcur);

    auto summarize = [&](int phase, bool only_stalled, double *out_p50_err, double *out_p95_err,
                         double *out_max_err, double *out_p50_lag, uint32_t *out_min_step,
                         uint32_t *out_max_step, uint32_t *out_n) {
        std::vector<double> errs, lags;
        uint32_t min_s = 0xFFFFFFFFu, max_s = 0u, prev_m = 0u;
        bool have_prev = false;
        for (const auto &s : samples) {
            if (s.phase != phase) continue;
            if (only_stalled && !s.stalled) continue;
            /* Error = |evt_qpc_ns - post_qpc_ns| in ms (how close event timestamp is to true enqueue QPC). */
            double err_ms = std::fabs(static_cast<double>(s.evt_qpc_ns - s.post_qpc_ns)) / 1e6;
            double lag_ms = static_cast<double>(s.dispatch_qpc_ns - s.evt_qpc_ns) / 1e6;
            errs.push_back(err_ms);
            lags.push_back(lag_ms);
            if (have_prev) {
                uint32_t st = s.msg_time_ms - prev_m;
                if (st > 0u && st < 1000u) {
                    if (st < min_s) min_s = st;
                    if (st > max_s) max_s = st;
                }
            }
            prev_m = s.msg_time_ms;
            have_prev = true;
        }
        *out_n = static_cast<uint32_t>(errs.size());
        *out_min_step = (min_s == 0xFFFFFFFFu) ? 0u : min_s;
        *out_max_step = max_s;
        if (errs.empty()) {
            *out_p50_err = *out_p95_err = *out_max_err = *out_p50_lag = 0.0;
            return;
        }
        std::sort(errs.begin(), errs.end());
        std::sort(lags.begin(), lags.end());
        *out_p50_err = errs[errs.size() / 2u];
        *out_p95_err = errs[(errs.size() * 95u) / 100u];
        *out_max_err = errs.back();
        *out_p50_lag = lags[lags.size() / 2u];
    };

    double p0_p50, p0_p95, p0_max, p0_lag;
    uint32_t p0_mins, p0_maxs, p0_n;
    summarize(0, false, &p0_p50, &p0_p95, &p0_max, &p0_lag, &p0_mins, &p0_maxs, &p0_n);

    double p1_p50, p1_p95, p1_max, p1_lag;
    uint32_t p1_mins, p1_maxs, p1_n;
    summarize(1, true, &p1_p50, &p1_p95, &p1_max, &p1_lag, &p1_mins, &p1_maxs, &p1_n);

    FILE *fp = out_path.empty() ? stdout : std::fopen(out_path.c_str(), "wb");
    if (!fp) fp = stdout;
    std::fprintf(fp, "{\n");
    std::fprintf(fp, "  \"backend\": \"%s\",\n", backend_name);
    std::fprintf(fp, "  \"timer_resolution_ms\": {\"min\": %.4f, \"max\": %.4f, \"current\": %.4f},\n",
                 tmin, tmax, tcur);
    std::fprintf(fp, "  \"phase0_steady_3ms\": {\"count\": %u, \"p50_abs_err_ms\": %.3f, \"p95_abs_err_ms\": %.3f, "
                     "\"max_abs_err_ms\": %.3f, \"p50_dispatch_minus_evt_ms\": %.3f, "
                     "\"min_nonzero_msg_step_ms\": %u, \"max_nonzero_msg_step_ms\": %u},\n",
                 p0_n, p0_p50, p0_p95, p0_max, p0_lag, p0_mins, p0_maxs);
    std::fprintf(fp, "  \"phase1_stalled_22ms\": {\"count\": %u, \"p50_abs_err_ms\": %.3f, \"p95_abs_err_ms\": %.3f, "
                     "\"max_abs_err_ms\": %.3f, \"p50_dispatch_minus_evt_ms\": %.3f}\n",
                 p1_n, p1_p50, p1_p95, p1_max, p1_lag);
    std::fprintf(fp, "}\n");
    if (fp != stdout) std::fclose(fp);
}

} /* namespace poc3 */

#endif /* POC3_COMMON_H */
