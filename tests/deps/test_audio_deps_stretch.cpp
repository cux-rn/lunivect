/* C++17 wrapper smoke check for Signalsmith Stretch 1.4.0 + signalsmith-linear 0.6.4 (T3-DEP-01, ADR-0014).
 * Verifies header inclusion, exception-catching boundary, non-zero latency reporting, and finite output.
 * SPDX-License-Identifier: MIT */
#include <cmath>
#include <cstdio>
#include <new>

#if defined(__clang__)
#  pragma clang diagnostic push
#  pragma clang diagnostic ignored "-Weverything"
#elif defined(__GNUC__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wconversion"
#  pragma GCC diagnostic ignored "-Wshadow"
#  pragma GCC diagnostic ignored "-Wunused-parameter"
#elif defined(_MSC_VER)
#  pragma warning(push, 0)
#endif
#include <signalsmith-stretch.h>
#if defined(__clang__)
#  pragma clang diagnostic pop
#elif defined(__GNUC__)
#  pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#  pragma warning(pop)
#endif

extern "C" int lnv_test_stretch_smoke(void)
{
    try {
        signalsmith::stretch::SignalsmithStretch<float> stretch;
        stretch.presetDefault(2, 48000.0f);
        stretch.setTransposeSemitones(2.0f);

        const int in_lat = stretch.inputLatency();
        const int out_lat = stretch.outputLatency();
        if (in_lat <= 0 || out_lat <= 0) {
            std::printf("deps.audio: stretch invalid latency in=%d out=%d\n", in_lat, out_lat);
            return 1;
        }

        float in_l[256], in_r[256], out_l[256], out_r[256];
        float *in_ptrs[2] = { in_l, in_r };
        float *out_ptrs[2] = { out_l, out_r };
        double energy = 0.0;
        const int blocks = (in_lat + out_lat) / 256 + 16;
        for (int blk = 0; blk < blocks; ++blk) {
            for (int i = 0; i < 256; ++i) {
                const int n = blk * 256 + i;
                const float v = std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(n) / 48000.0f);
                in_l[i] = v;
                in_r[i] = v;
            }
            stretch.process(in_ptrs, 256, out_ptrs, 256);
            for (int i = 0; i < 256; ++i) {
                if (!std::isfinite(out_l[i]) || !std::isfinite(out_r[i])) return 1;
                energy += static_cast<double>(out_l[i]) * static_cast<double>(out_l[i]);
            }
        }
        if (energy <= 10.0) {
            std::printf("deps.audio: stretch output energy too low (%.3f, blocks=%d, in_lat=%d, out_lat=%d)\n",
                        energy, blocks, in_lat, out_lat);
            return 1;
        }
        std::printf("deps.audio: Signalsmith Stretch 1.4.0 ok (in_lat=%d, out_lat=%d, energy=%.1f)\n",
                    in_lat, out_lat, energy);
        return 0;
    } catch (const std::bad_alloc &) {
        std::printf("deps.audio: stretch bad_alloc\n");
        return 1;
    }
}
