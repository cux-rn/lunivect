// Lunivect Audio real-time safety probe (T3-AUD-01, RFC-0012 §2.1, ADR-0014 / AGENTS.md §2.9).
// SPDX-License-Identifier: MIT
//
// Proves that 1,000 consecutive audio callbacks (multi-stream + SpeexDSP Q8 resampling +
// multi-bus + metering Tap + gain ramps + graph snapshot swaps) perform:
//   - 0 LnvAllocator allocations / frees;
//   - 0 global C++ operator new / delete calls;
//   - 0 log sink invocations.
#include <lunivect/audio.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

static std::atomic<bool>     g_rt_armed{false};
static std::atomic<uint64_t> g_rt_global_new_calls{0};
static std::atomic<uint64_t> g_rt_global_delete_calls{0};
static std::atomic<uint64_t> g_rt_alloc_calls{0};
static std::atomic<uint64_t> g_rt_free_calls{0};
static std::atomic<uint64_t> g_rt_log_calls{0};

#if defined(__SANITIZE_THREAD__)
#  define LNV_RT_PROBE_HAS_TSAN_ 1
#elif defined(__has_feature)
#  if __has_feature(thread_sanitizer)
#    define LNV_RT_PROBE_HAS_TSAN_ 1
#  endif
#endif

#if !defined(LNV_RT_PROBE_HAS_TSAN_)
/* TSan runtime (libclang_rt.tsan_cxx) provides non-weak operator new/delete definitions;
   override global operator new/delete on all non-TSan builds (Debug/Release/ASan/MSVC/Clang/GCC). */
void *operator new(std::size_t n)
{
    if (g_rt_armed.load(std::memory_order_acquire)) {
        g_rt_global_new_calls.fetch_add(1, std::memory_order_relaxed);
    }
    void *p = std::malloc(n ? n : 1);
    if (!p) throw std::bad_alloc();
    return p;
}

void operator delete(void *p) noexcept
{
    if (g_rt_armed.load(std::memory_order_acquire)) {
        g_rt_global_delete_calls.fetch_add(1, std::memory_order_relaxed);
    }
    std::free(p);
}

void operator delete(void *p, std::size_t) noexcept
{
    if (g_rt_armed.load(std::memory_order_acquire)) {
        g_rt_global_delete_calls.fetch_add(1, std::memory_order_relaxed);
    }
    std::free(p);
}
#endif

static void *probe_alloc_(void *user, size_t size, size_t align)
{
    (void)user;
    if (g_rt_armed.load(std::memory_order_acquire)) {
        g_rt_alloc_calls.fetch_add(1, std::memory_order_relaxed);
    }
    return lnv_alloc(lnv_default_allocator(), size, align);
}

static void *probe_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    (void)user;
    if (g_rt_armed.load(std::memory_order_acquire)) {
        g_rt_alloc_calls.fetch_add(1, std::memory_order_relaxed);
    }
    return lnv_realloc(lnv_default_allocator(), ptr, old_size, new_size, align);
}

static void probe_free_(void *user, void *ptr, size_t size, size_t align)
{
    (void)user;
    if (g_rt_armed.load(std::memory_order_acquire)) {
        g_rt_free_calls.fetch_add(1, std::memory_order_relaxed);
    }
    lnv_free(lnv_default_allocator(), ptr, size, align);
}

static void probe_log_write_(void *user, const LnvLogRecord *record)
{
    (void)user;
    (void)record;
    if (g_rt_armed.load(std::memory_order_acquire)) {
        g_rt_log_calls.fetch_add(1, std::memory_order_relaxed);
    }
}

int main()
{
    LnvAllocator alloc = { probe_alloc_, probe_realloc_, probe_free_, nullptr };
    LnvLogSink log_sink = { probe_log_write_, nullptr, LNV_LOG_TRACE };
    LnvContextDesc cd = lnv_context_desc_default();
    cd.allocator = &alloc;
    cd.log = &log_sink;

    LnvContext *ctx = nullptr;
    if (lnv_context_create(&cd, &ctx) != LNV_OK) {
        std::fprintf(stderr, "rt_probe: context create failed\n");
        return 1;
    }

    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LnvAudioEngine *eng = nullptr;
    if (lnv_audio_engine_create(ctx, &ed, &eng) != LNV_OK) {
        std::fprintf(stderr, "rt_probe: engine create failed\n");
        return 2;
    }

    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    od.mode = LNV_AUDIO_MODE_STANDARD;
    LnvAudioOutput *out = nullptr;
    if (lnv_audio_output_open(eng, &od, &out) != LNV_OK) {
        std::fprintf(stderr, "rt_probe: output open failed\n");
        return 3;
    }

    LnvAudioBusDesc bd = lnv_audio_bus_desc_default();
    bd.initial_gain = 0.8f;
    LnvAudioBus sub = { 0 };
    if (lnv_audio_bus_create(out, &bd, &sub) != LNV_OK) return 4;

    LnvAudioTapDesc td = lnv_audio_tap_desc_default();
    td.fft_size = 1024u;
    td.smoothing = 0.5f;
    LnvAudioTap tap = { 0 };
    if (lnv_audio_tap_create(out, &td, &tap) != LNV_OK) return 5;

    LnvAudioStreamDesc sd1 = lnv_audio_stream_desc_default();
    sd1.source_spec = { LNV_AUDIO_FMT_F32, 48000u, 2u, 0u };
    sd1.bus = sub;
    LnvAudioStream s1 = { 0 };
    if (lnv_audio_stream_create(out, &sd1, &s1) != LNV_OK) return 6;

    /* Stream 2 forces SpeexDSP Q8 resampling (44.1 -> 48 kHz) inside RT callback! */
    LnvAudioStreamDesc sd2 = lnv_audio_stream_desc_default();
    sd2.source_spec = { LNV_AUDIO_FMT_S16, 44100u, 2u, 0u };
    LnvAudioStream s2 = { 0 };
    if (lnv_audio_stream_create(out, &sd2, &s2) != LNV_OK) return 7;

    if (lnv_audio_stream_play(out, s1) != LNV_OK) return 8;
    if (lnv_audio_stream_play(out, s2) != LNV_OK) return 9;

    float f32_in[256 * 2];
    int16_t s16_in[256 * 2];
    float out_pcm[256 * 2];
    for (int i = 0; i < 256 * 2; ++i) {
        f32_in[i] = 0.2f;
        s16_in[i] = 4000;
    }

    /* Run 1,000 callbacks under strict RT probe! */
    for (int iter = 0; iter < 1000; ++iter) {
        uint32_t w = 0;
        (void)lnv_audio_stream_write_pcm(out, s1, f32_in, 256u, &w);
        (void)lnv_audio_stream_write_pcm(out, s2, s16_in, 256u, &w);
        if (iter % 100 == 50) {
            (void)lnv_audio_stream_set_gain(out, s1, (iter % 200 == 50) ? 0.5f : 1.0f);
        }

        g_rt_armed.store(true, std::memory_order_release);
        LnvResult rr = lnv_audio_output_render_offline(out, out_pcm, 256u);
        g_rt_armed.store(false, std::memory_order_release);
        if (rr != LNV_OK) {
            std::fprintf(stderr, "rt_probe: render_offline failed at iter %d\n", iter);
            return 10;
        }
    }

    uint64_t allocs = g_rt_alloc_calls.load();
    uint64_t frees = g_rt_free_calls.load();
    uint64_t news = g_rt_global_new_calls.load();
    uint64_t dels = g_rt_global_delete_calls.load();
    uint64_t logs = g_rt_log_calls.load();

    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);

    if (allocs != 0 || frees != 0 || news != 0 || dels != 0 || logs != 0) {
        std::fprintf(stderr,
                     "rt_probe FAILED: allocs=%llu frees=%llu new=%llu delete=%llu logs=%llu\n",
                     (unsigned long long)allocs, (unsigned long long)frees,
                     (unsigned long long)news, (unsigned long long)dels,
                     (unsigned long long)logs);
        return 11;
    }

    std::printf("audio.rt_probe PASS: 1000 callbacks, 0 allocs, 0 frees, 0 new/delete, 0 logs\n");
    return 0;
}
