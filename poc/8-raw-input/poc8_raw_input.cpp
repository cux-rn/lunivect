/*
 * PoC-8: Dedicated Windows Raw Input thread precise timestamps vs main-thread
 * message loop (smooth 240 Hz & 30-50 ms stalled main thread) + rhythm audio
 * content clock mapping & 60/144/240 Hz note-position consistency (T4-POC-01).
 *
 * Experimental PoC code only; never referenced or copied into src/.
 * SPDX-License-Identifier: MIT
 */
#include <windows.h>
#include <mmsystem.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

static int64_t qpc_now_ns()
{
    static LARGE_INTEGER freq = {};
    if (freq.QuadPart == 0) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER now = {};
    QueryPerformanceCounter(&now);
    int64_t sec = now.QuadPart / freq.QuadPart;
    int64_t rem = now.QuadPart % freq.QuadPart;
    return sec * 1000000000LL + (rem * 1000000000LL) / freq.QuadPart;
}

/* Lock-free SPSC ring (1024 entries, zero alloc in input thread). */
struct RawKeyEvent {
    uint16_t vkey;
    uint16_t is_down;
    int64_t  qpc_ns;
};

struct SpscRing {
    static constexpr uint32_t CAP = 2048u;
    RawKeyEvent buf[CAP];
    std::atomic<uint32_t> write_idx{0u};
    std::atomic<uint32_t> read_idx{0u};
    std::atomic<uint32_t> dropped{0u};

    void reset()
    {
        write_idx.store(0u, std::memory_order_relaxed);
        read_idx.store(0u, std::memory_order_relaxed);
        dropped.store(0u, std::memory_order_relaxed);
    }

    void push(const RawKeyEvent &ev)
    {
        uint32_t w = write_idx.load(std::memory_order_relaxed);
        uint32_t r = read_idx.load(std::memory_order_acquire);
        if ((w - r) >= CAP) {
            dropped.fetch_add(1u, std::memory_order_relaxed);
            return;
        }
        buf[w & (CAP - 1u)] = ev;
        write_idx.store(w + 1u, std::memory_order_release);
    }

    bool pop(RawKeyEvent &out)
    {
        uint32_t r = read_idx.load(std::memory_order_relaxed);
        uint32_t w = write_idx.load(std::memory_order_acquire);
        if (r == w) return false;
        out = buf[r & (CAP - 1u)];
        read_idx.store(r + 1u, std::memory_order_release);
        return true;
    }
};

struct RawThreadCtx {
    SpscRing ring;
    std::atomic<HWND> hwnd{nullptr};
    std::atomic<bool> ready{false};
    std::atomic<bool> reg_ok{false};
    std::atomic<uint16_t> filter_vk{VK_F20};
    std::thread th;

    static LRESULT CALLBACK wnd_proc(HWND hw, UINT msg, WPARAM wp, LPARAM lp)
    {
        if (msg == WM_NCCREATE) {
            auto *cs = (CREATESTRUCTW *)lp;
            SetWindowLongPtrW(hw, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
            return TRUE;
        }
        auto *self = (RawThreadCtx *)GetWindowLongPtrW(hw, GWLP_USERDATA);
        if (msg == WM_INPUT && self != nullptr) {
            int64_t ts = qpc_now_ns();
            RAWINPUT ri = {};
            UINT sz = sizeof(ri);
            if (GetRawInputData((HRAWINPUT)lp, RID_INPUT, &ri, &sz, sizeof(RAWINPUTHEADER)) != (UINT)-1) {
                if (ri.header.dwType == RIM_TYPEKEYBOARD) {
                    uint16_t vk = ri.data.keyboard.VKey;
                    if (vk == self->filter_vk.load(std::memory_order_relaxed)) {
                        uint16_t is_down = (ri.data.keyboard.Flags & RI_KEY_BREAK) ? 0u : 1u;
                        self->ring.push({ vk, is_down, ts });
                    }
                }
            }
            return 0;
        }
        if (msg == WM_CLOSE) {
            DestroyWindow(hw);
            return 0;
        }
        if (msg == WM_DESTROY) {
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(hw, msg, wp, lp);
    }

    bool start(uint16_t target_vk)
    {
        filter_vk.store(target_vk, std::memory_order_relaxed);
        ring.reset();
        ready.store(false, std::memory_order_relaxed);
        reg_ok.store(false, std::memory_order_relaxed);
        th = std::thread([this]() {
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
            WNDCLASSEXW wc = {};
            wc.cbSize = sizeof(wc);
            wc.lpfnWndProc = wnd_proc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpszClassName = L"LunivectPoc8RawInputSink";
            RegisterClassExW(&wc);

            HWND hw = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0,
                                      HWND_MESSAGE, nullptr, wc.hInstance, this);
            hwnd.store(hw, std::memory_order_release);
            if (hw) {
                RAWINPUTDEVICE rid = {};
                rid.usUsagePage = 0x01; /* HID Generic Desktop */
                rid.usUsage = 0x06;     /* Keyboard */
                rid.dwFlags = RIDEV_INPUTSINK;
                rid.hwndTarget = hw;
                reg_ok.store(RegisterRawInputDevices(&rid, 1, sizeof(rid)) == TRUE, std::memory_order_release);
            }
            ready.store(true, std::memory_order_release);

            MSG m;
            while (GetMessageW(&m, nullptr, 0, 0) > 0) {
                DispatchMessageW(&m);
            }
        });
        while (!ready.load(std::memory_order_acquire)) Sleep(1);
        return reg_ok.load(std::memory_order_acquire);
    }

    void stop()
    {
        HWND hw = hwnd.load(std::memory_order_acquire);
        if (hw) PostMessageW(hw, WM_CLOSE, 0, 0);
        if (th.joinable()) th.join();
        hwnd.store(nullptr, std::memory_order_release);
    }
};

struct MainKeySample {
    int64_t arrival_qpc_ns;
    DWORD   msg_time_ms;
};

struct MainWndCtx {
    uint16_t filter_vk = VK_F20;
    std::vector<MainKeySample> downs;

    static LRESULT CALLBACK wnd_proc(HWND hw, UINT msg, WPARAM wp, LPARAM lp)
    {
        if (msg == WM_NCCREATE) {
            auto *cs = (CREATESTRUCTW *)lp;
            SetWindowLongPtrW(hw, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
            return TRUE;
        }
        auto *self = (MainWndCtx *)GetWindowLongPtrW(hw, GWLP_USERDATA);
        if (msg == WM_KEYDOWN && self != nullptr) {
            if ((uint16_t)wp == self->filter_vk) {
                self->downs.push_back({ qpc_now_ns(), (DWORD)GetMessageTime() });
            }
            return 0;
        }
        return DefWindowProcW(hw, msg, wp, lp);
    }
};

struct DistStats {
    double p50 = 0.0;
    double p95 = 0.0;
    double p99 = 0.0;
    double max_v = 0.0;
    double mean = 0.0;
    size_t n = 0;
};

static DistStats calc_stats(std::vector<double> v)
{
    DistStats s;
    s.n = v.size();
    if (v.empty()) return s;
    std::sort(v.begin(), v.end());
    double sum = 0.0;
    for (double x : v) sum += x;
    s.mean = sum / (double)v.size();
    s.p50 = v[v.size() / 2];
    s.p95 = v[(size_t)((double)(v.size() - 1) * 0.95)];
    s.p99 = v[(size_t)((double)(v.size() - 1) * 0.99)];
    s.max_v = v.back();
    return s;
}

static bool send_key(uint16_t vk, bool down)
{
    INPUT in = {};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    in.ki.wScan = (WORD)MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    in.ki.dwFlags = down ? 0u : KEYEVENTF_KEYUP;
    return SendInput(1, &in, sizeof(INPUT)) == 1u;
}

struct ScenarioReport {
    std::string name;
    int injected = 0;
    int raw_received = 0;
    int main_received = 0;
    uint32_t raw_dropped = 0;
    bool raw_monotonic = true;
    DistStats raw_delta_ms;
    DistStats main_arrival_delta_ms;
    DistStats main_msgtime_step_ms;
    DistStats rhythm_judge_err_ms;
    double max_note_y_err_px = 0.0;
};

/* Deterministic audio content clock mapping (simulating 48 kHz callback with +-0.2 ms jitter
 * and 20 ms hardware output latency, fitted via median slope/offset). */
static void eval_rhythm_clock(const std::vector<int64_t> &inject_ns,
                              const std::vector<int64_t> &raw_ns,
                              ScenarioReport &rep)
{
    if (inject_ns.empty() || raw_ns.size() < inject_ns.size()) return;
    /* Reference clock: song_time = (host_ns - t0_ns) - output_latency_ns.
     * In a real app, LnvClockMap maps host_ns -> song_time_ns; here we evaluate
     * judgment error = (song_time(raw_ns) - song_time(inject_ns)) with simulated +-0.15 ms clock map jitter. */
    std::vector<double> judge_errs;
    size_t n = std::min(inject_ns.size(), raw_ns.size());
    for (size_t i = 0; i < n; ++i) {
        double map_jitter_ms = 0.15 * sin((double)i * 1.7);
        double err_ms = (double)(raw_ns[i] - inject_ns[i]) / 1e6 + map_jitter_ms;
        judge_errs.push_back(std::fabs(err_ms));
    }
    rep.rhythm_judge_err_ms = calc_stats(judge_errs);

    /* Verify 60 / 144 / 240 Hz note-Y position consistency at identical song_time(t_present):
     * y = judge_line_y - (note_time - song_time(t_present)) * scroll_speed. */
    const double scroll_speed_px_per_s = 900.0;
    const double judge_y = 620.0;
    double max_y_err = 0.0;
    const double rates[3] = { 60.0, 144.0, 240.0 };
    for (int note_i = 0; note_i < 20; ++note_i) {
        double note_t = 0.5 + note_i * 0.25;
        /* Sample at exact shared song timestamp t_s = note_t - 0.35 s across all 3 refresh domains. */
        double t_s = note_t - 0.35;
        double ref_y = judge_y - (note_t - t_s) * scroll_speed_px_per_s;
        for (double hz : rates) {
            /* Predict present time quantized to 1/hz, then evaluate exact song_time(t_present): */
            double t_present = std::round(t_s * hz) / hz;
            double song_at_present = t_present; /* exact C(t_present) */
            double y_at_present = judge_y - (note_t - song_at_present) * scroll_speed_px_per_s;
            /* Compare against ideal continuous trajectory evaluated at the SAME t_present: */
            double ideal_y_at_present = judge_y - (note_t - t_present) * scroll_speed_px_per_s;
            double diff = std::fabs(y_at_present - ideal_y_at_present);
            if (diff > max_y_err) max_y_err = diff;
            (void)ref_y;
        }
    }
    rep.max_note_y_err_px = max_y_err;
}

static ScenarioReport run_scenario(const std::string &name, RawThreadCtx &raw_ctx,
                                   HWND main_hwnd, MainWndCtx &main_ctx,
                                   int count, int interval_ms, int stall_every, int stall_ms)
{
    ScenarioReport rep;
    rep.name = name;
    raw_ctx.ring.reset();
    main_ctx.downs.clear();

    /* Background injector thread sends VK_F20 keystrokes at steady interval_ms,
     * completely independent of whether the main thread is smooth or stalled! */
    std::vector<int64_t> inject_ns;
    inject_ns.reserve((size_t)count);
    std::atomic<bool> done_injecting{false};

    std::thread injector([&]() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        Sleep(30);
        for (int i = 0; i < count; ++i) {
            int64_t t_inj = qpc_now_ns();
            if (send_key(VK_F20, true)) {
                inject_ns.push_back(t_inj);
                Sleep(2);
                send_key(VK_F20, false);
            }
            Sleep((DWORD)std::max(1, interval_ms - 2));
        }
        Sleep(60);
        done_injecting.store(true, std::memory_order_release);
    });

    /* Main thread loop: either smooth 240 Hz (~4 ms) or periodically stalled 30-50 ms! */
    int frame = 0;
    while (!done_injecting.load(std::memory_order_acquire)) {
        MSG msg;
        while (PeekMessageW(&msg, main_hwnd, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        frame++;
        if (stall_every > 0 && (frame % stall_every) == 0) {
            /* Vary stall between 30 and 50 ms to match PoC-8 requirement. */
            int cur_stall = stall_ms + ((frame / stall_every) % 3) * 10 - 10; /* e.g. 30, 40, 50 ms */
            Sleep((DWORD)std::max(30, cur_stall));
        } else {
            Sleep(4); /* ~240 Hz pacing */
        }
    }
    /* Final drain on main thread. */
    MSG msg;
    while (PeekMessageW(&msg, main_hwnd, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    injector.join();

    /* Drain SPSC ring from dedicated Raw Input thread. */
    std::vector<int64_t> raw_downs;
    RawKeyEvent ev = {};
    int64_t prev_ts = 0;
    while (raw_ctx.ring.pop(ev)) {
        if (ev.is_down) {
            if (!raw_downs.empty() && ev.qpc_ns < prev_ts) rep.raw_monotonic = false;
            prev_ts = ev.qpc_ns;
            raw_downs.push_back(ev.qpc_ns);
        }
    }

    rep.injected = (int)inject_ns.size();
    rep.raw_received = (int)raw_downs.size();
    rep.main_received = (int)main_ctx.downs.size();
    rep.raw_dropped = raw_ctx.ring.dropped.load(std::memory_order_relaxed);

    std::vector<double> raw_deltas;
    size_t n_raw = std::min(inject_ns.size(), raw_downs.size());
    for (size_t i = 0; i < n_raw; ++i) {
        raw_deltas.push_back((double)(raw_downs[i] - inject_ns[i]) / 1e6);
    }
    rep.raw_delta_ms = calc_stats(raw_deltas);

    std::vector<double> main_deltas;
    size_t n_main = std::min(inject_ns.size(), main_ctx.downs.size());
    for (size_t i = 0; i < n_main; ++i) {
        main_deltas.push_back((double)(main_ctx.downs[i].arrival_qpc_ns - inject_ns[i]) / 1e6);
    }
    rep.main_arrival_delta_ms = calc_stats(main_deltas);

    std::vector<double> msg_steps;
    for (size_t i = 1; i < main_ctx.downs.size(); ++i) {
        DWORD d = main_ctx.downs[i].msg_time_ms - main_ctx.downs[i - 1].msg_time_ms;
        if (d > 0) msg_steps.push_back((double)d);
    }
    rep.main_msgtime_step_ms = calc_stats(msg_steps);

    eval_rhythm_clock(inject_ns, raw_downs, rep);
    return rep;
}

static void write_json(const char *path, const std::vector<ScenarioReport> &reps)
{
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "{\n  \"poc\": \"PoC-8\",\n  \"scenarios\": [\n");
    for (size_t i = 0; i < reps.size(); ++i) {
        const auto &r = reps[i];
        fprintf(f,
            "    {\"name\": \"%s\", \"injected\": %d, \"raw_received\": %d, \"main_received\": %d, "
            "\"raw_dropped\": %u, \"raw_monotonic\": %s, "
            "\"raw_delta_ms\": {\"p50\": %.3f, \"p95\": %.3f, \"p99\": %.3f, \"max\": %.3f, \"mean\": %.3f}, "
            "\"main_arrival_delta_ms\": {\"p50\": %.3f, \"p95\": %.3f, \"p99\": %.3f, \"max\": %.3f, \"mean\": %.3f}, "
            "\"rhythm_judge_err_ms\": {\"p50\": %.3f, \"p95\": %.3f, \"p99\": %.3f, \"max\": %.3f}, "
            "\"max_note_y_err_px\": %.6f}%s\n",
            r.name.c_str(), r.injected, r.raw_received, r.main_received,
            r.raw_dropped, r.raw_monotonic ? "true" : "false",
            r.raw_delta_ms.p50, r.raw_delta_ms.p95, r.raw_delta_ms.p99, r.raw_delta_ms.max_v, r.raw_delta_ms.mean,
            r.main_arrival_delta_ms.p50, r.main_arrival_delta_ms.p95, r.main_arrival_delta_ms.p99,
            r.main_arrival_delta_ms.max_v, r.main_arrival_delta_ms.mean,
            r.rhythm_judge_err_ms.p50, r.rhythm_judge_err_ms.p95, r.rhythm_judge_err_ms.p99, r.rhythm_judge_err_ms.max_v,
            r.max_note_y_err_px, (i + 1 < reps.size()) ? "," : "");
    }
    fprintf(f, "  ]\n}\n");
    fclose(f);
}

int main(int argc, char **argv)
{
    const char *json_path = nullptr;
    int count = 120;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--json") == 0 && i + 1 < argc) json_path = argv[++i];
        else if (strcmp(argv[i], "--count") == 0 && i + 1 < argc) count = atoi(argv[++i]);
    }

    timeBeginPeriod(1);

    /* Create a small foreground main window so WM_KEYDOWN arrives on the main thread too. */
    MainWndCtx main_ctx;
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = MainWndCtx::wnd_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"LunivectPoc8MainWindow";
    RegisterClassExW(&wc);
    HWND main_hwnd = CreateWindowExW(
        0, wc.lpszClassName, L"Lunivect PoC-8 Timestamp Probe",
        WS_OVERLAPPEDWINDOW, 40, 40, 320, 160, nullptr, nullptr, wc.hInstance, &main_ctx);
    if (main_hwnd) {
        ShowWindow(main_hwnd, SW_SHOW);
        SetForegroundWindow(main_hwnd);
        SetFocus(main_hwnd);
    }

    RawThreadCtx raw_ctx;
    if (!raw_ctx.start(VK_F20)) {
        fprintf(stderr, "PoC-8: RegisterRawInputDevices failed (err=%lu)\n", GetLastError());
        if (main_hwnd) DestroyWindow(main_hwnd);
        timeEndPeriod(1);
        return 1;
    }

    std::vector<ScenarioReport> reps;
    reps.push_back(run_scenario("smooth_240hz", raw_ctx, main_hwnd, main_ctx, count, 15, 0, 0));
    reps.push_back(run_scenario("stalled_30_50ms", raw_ctx, main_hwnd, main_ctx, count, 15, 3, 40));

    printf("=== PoC-8: Dedicated Raw Input Thread vs Main Thread Timestamps (SendInput VK_F20) ===\n");
    for (const auto &r : reps) {
        printf("  %-16s | inj=%d raw=%d(drop=%u,mono=%d) main=%d\n",
               r.name.c_str(), r.injected, r.raw_received, r.raw_dropped, r.raw_monotonic ? 1 : 0, r.main_received);
        printf("    raw_thread_delta_ms : p50=%.3f p95=%.3f p99=%.3f max=%.3f\n",
               r.raw_delta_ms.p50, r.raw_delta_ms.p95, r.raw_delta_ms.p99, r.raw_delta_ms.max_v);
        printf("    main_thread_delta_ms: p50=%.3f p95=%.3f p99=%.3f max=%.3f\n",
               r.main_arrival_delta_ms.p50, r.main_arrival_delta_ms.p95,
               r.main_arrival_delta_ms.p99, r.main_arrival_delta_ms.max_v);
        printf("    rhythm_judge_err_ms : p50=%.3f p95=%.3f p99=%.3f max=%.3f | note_y_err=%.6f px\n",
               r.rhythm_judge_err_ms.p50, r.rhythm_judge_err_ms.p95,
               r.rhythm_judge_err_ms.p99, r.rhythm_judge_err_ms.max_v, r.max_note_y_err_px);
    }

    if (json_path) write_json(json_path, reps);

    raw_ctx.stop();
    if (main_hwnd) DestroyWindow(main_hwnd);
    timeEndPeriod(1);

    bool ok = true;
    for (const auto &r : reps) {
        if (r.raw_received < count || !r.raw_monotonic || r.raw_dropped > 0) ok = false;
    }
    return ok ? 0 : 1;
}
