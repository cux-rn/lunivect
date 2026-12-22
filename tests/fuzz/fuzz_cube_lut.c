/*
 * Fuzz target: .cube LUT parser (RFC-0029 §3.2.3, T6-FX-03b).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/render2d.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static void fuzz_cube_log_noop_(void *user, const LnvLogRecord *record)
{
    LNV_UNUSED(user);
    LNV_UNUSED(record);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    LnvContextDesc cd;
    LnvLogSink sink;
    LnvTrackingAllocator tr;
    LnvAllocStats st;
    LnvContext *ctx = NULL;
    LnvCubeLut lut;
    LnvResult r;
    if (size > 262144u) return 0;
    sink = lnv_log_sink_init();
    sink.write = fuzz_cube_log_noop_;
    sink.min_level = LNV_LOG_FATAL + 1u;
    cd = lnv_context_desc_default();
    cd.log = &sink;
    if (lnv_context_create(&cd, &ctx) != LNV_OK) return 0;
    lnv_tracking_allocator_init(&tr, NULL);
    lut = lnv_cube_lut_default();
    r = lnv_cube_lut_parse(ctx, &tr.iface, data, size, &lut);
    if (r == LNV_OK) {
        size_t total_u16, i;
        if (lut.pixels == NULL || lut.byte_size == 0u || lut.width < 2u || lut.height < 1u ||
            lut.format != LNV_GPU_FORMAT_RGBA16_FLOAT) {
            abort();
        }
        /* Reject any NaN / Inf half-float output (exponent bits all 1). */
        total_u16 = (size_t)lut.width * (size_t)lut.height * 4u;
        for (i = 0u; i < total_u16; ++i) {
            if ((lut.pixels[i] & 0x7C00u) == 0x7C00u) abort();
        }
        lnv_cube_lut_free(&lut);
    } else if (lut.pixels != NULL) {
        abort();
    }
    lnv_tracking_allocator_stats(&tr, &st);
    if (st.live_count != 0u || st.live_bytes != 0u) abort();
    lnv_tracking_allocator_destroy(&tr);
    lnv_context_destroy(ctx);
    return 0;
}
