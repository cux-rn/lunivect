/*
 * libFuzzer target: fuzz_rhythm_chart (T4-VAL-02).
 *
 * Exercises both untrusted disk parsers in apps/rhythm/rhythm_core.c:
 *   - (data[0] & 1) == 0 -> rhythm_chart_parse (.lnvchart) + compile + serialize round-trip
 *   - (data[0] & 1) == 1 -> rhythm_calib_store_parse (.lnvcalib) + serialize round-trip
 * SPDX-License-Identifier: MIT
 */
#include "rhythm_core.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 2u || size > 65536u) return 0;

    if ((data[0] & 1u) == 0u) {
        RhythmChart chart;
        memset(&chart, 0, sizeof(chart));
        if (rhythm_chart_parse((const char *)(data + 1u), size - 1u, &chart) == LNV_OK) {
            char *serialized = NULL;
            size_t ser_len = 0u;
            (void)rhythm_chart_beat_to_ns(&chart, 0.0);
            (void)rhythm_chart_beat_to_ns(&chart, 1e300);
            (void)rhythm_chart_bpm_at_ns(&chart, chart.duration_ns);
            if (rhythm_chart_serialize(&chart, &serialized, &ser_len) == LNV_OK && serialized != NULL) {
                RhythmChart roundtrip;
                memset(&roundtrip, 0, sizeof(roundtrip));
                (void)rhythm_chart_parse(serialized, ser_len, &roundtrip);
                rhythm_chart_destroy(&roundtrip);
                free(serialized);
            }
            rhythm_chart_destroy(&chart);
        }
    } else {
        RhythmCalibStore store;
        rhythm_calib_store_init(&store);
        if (rhythm_calib_store_parse((const char *)(data + 1u), size - 1u, &store) == LNV_OK) {
            char *serialized = NULL;
            size_t ser_len = 0u;
            if (rhythm_calib_store_serialize(&store, &serialized, &ser_len) == LNV_OK && serialized != NULL) {
                RhythmCalibStore roundtrip;
                rhythm_calib_store_init(&roundtrip);
                (void)rhythm_calib_store_parse(serialized, ser_len, &roundtrip);
                free(serialized);
            }
        }
    }
    return 0;
}
