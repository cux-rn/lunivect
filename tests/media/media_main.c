/*
 * Lunivect Media test entry point (T3-MED-01, RFC-0013, ADR-0015).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

LNV_DECLARE_SUITE(media)
LNV_DECLARE_SUITE(media_video)
#if defined(LNV_TEST_MEDIA_MF)
LNV_DECLARE_SUITE(media_video_mf)
#endif
LNV_DECLARE_SUITE(media_subtitle)
LNV_DECLARE_SUITE(media_player)
LNV_DECLARE_SUITE(media_player_transport)

int main(int argc, char **argv)
{
    const LnvTestSuiteRef suites[] = {
        LNV_SUITE_REF(media),
        LNV_SUITE_REF(media_video),
#if defined(LNV_TEST_MEDIA_MF)
        LNV_SUITE_REF(media_video_mf),
#endif
        LNV_SUITE_REF(media_subtitle),
        LNV_SUITE_REF(media_player),
        LNV_SUITE_REF(media_player_transport),
    };
    return lnv_test_run(suites, sizeof(suites) / sizeof(suites[0]), argc, argv);
}
