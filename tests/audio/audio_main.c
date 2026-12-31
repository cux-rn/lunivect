/*
 * Lunivect Audio tests entry point (T3-AUD-01 / T3-AUD-02, RFC-0012).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

LNV_DECLARE_SUITE(audio_core)
LNV_DECLARE_SUITE(audio_bitperfect)
LNV_DECLARE_SUITE(audio_clock)
LNV_DECLARE_SUITE(audio_resampler)
LNV_DECLARE_SUITE(audio_concurrency)
LNV_DECLARE_SUITE(audio_dsp)
LNV_DECLARE_SUITE(audio_analysis)
LNV_DECLARE_SUITE(audio_follow)
LNV_DECLARE_SUITE(audio_session)

static const LnvTestSuiteRef g_suites[] = {
    LNV_SUITE_REF(audio_core),
    LNV_SUITE_REF(audio_bitperfect),
    LNV_SUITE_REF(audio_clock),
    LNV_SUITE_REF(audio_resampler),
    LNV_SUITE_REF(audio_concurrency),
    LNV_SUITE_REF(audio_dsp),
    LNV_SUITE_REF(audio_analysis),
    LNV_SUITE_REF(audio_follow),
    LNV_SUITE_REF(audio_session),
};

int main(int argc, char **argv)
{
    return lnv_test_run(g_suites, sizeof(g_suites) / sizeof(g_suites[0]), argc, argv);
}
