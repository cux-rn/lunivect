/*
 * Lunivect Render2D - points of a grid inside of a picture, as homes of particles (T6-FX-08, RFC-0051 §2).
 * SPDX-License-Identifier: MIT
 */
#include "particles_internal.h"

#define R2D_P_MAX_CELLS 16777216.0   /* a picture with nothing in it would not stop a finer grid */

LnvResult lnv_particle_homes_from_pixels(const uint8_t *rgba, uint32_t width, uint32_t height, size_t stride,
                                         LnvRect dst, float spacing, LnvParticleHome *out, uint32_t max,
                                         uint32_t *out_count)
{
    size_t row_bytes = 0u;
    uint64_t had = 0u, every = 1u;
    double s, before;
    if (out_count != NULL) *out_count = 0u;
    if (rgba == NULL || out_count == NULL || (max > 0u && out == NULL) || !isfinite(dst.x) || !isfinite(dst.y) || !isfinite(dst.w) ||
        !isfinite(dst.h) || dst.w < 0.0f || dst.h < 0.0f || !isfinite(spacing) || spacing < 0.0f ||
        lnv_mul_overflow_size((size_t)width, 4u, &row_bytes) || (stride != 0u && stride < row_bytes)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (fabsf(dst.x) > 1.0e7f || fabsf(dst.y) > 1.0e7f || dst.w > 1.0e7f || dst.h > 1.0e7f) return LNV_ERR_LIMIT_EXCEEDED;
    if (stride != 0u) row_bytes = stride;
    if (width == 0u || height == 0u || dst.w == 0.0f || dst.h == 0.0f || max == 0u) return LNV_OK;
    s = fmax(fmax(spacing, 0.25), fmax(dst.w, dst.h) / LNV_R2D_SCAN_MAX_LINES_);
    before = s = fmax(s, sqrt((double)dst.w * dst.h / R2D_P_MAX_CELLS));
    for (;;) {   /* no row is left as soon as `s` is twice the height */
        const double across = ceil(dst.w / s - 0.5), down = ceil(dst.h / s - 0.5);
        const uint32_t columns = across > 0.0 ? (uint32_t)across : 0u, rows = down > 0.0 ? (uint32_t)down : 0u;
        uint32_t row, col, written = 0u;
        uint64_t total = 0u;
        for (row = 0u; row < rows; ++row) {
            const double y = ((double)row + 0.5) * s;
            const uint32_t v = (uint32_t)fmin(y / dst.h * height, (double)height - 1.0);
            const uint8_t *line = rgba + (size_t)v * row_bytes;
            for (col = 0u; col < columns; ++col) {
                const double x = ((double)col + 0.5) * s;
                const uint8_t *px = line + (size_t)fmin(x / dst.w * width, (double)width - 1.0) * 4u;
                if (px[3] < 128u) continue;
                if (total++ % every != 0u || written == max) continue;
                out[written].at = lnv_vec2((float)(dst.x + x), (float)(dst.y + y));
                out[written++].color = lnv_color8(px[0], px[1], px[2], px[3]);
            }
        }
        if (every == 1u && lnv_r2d_scan_misses_(had, total, max)) {
            s = before;
            every = (had + max - 1u) / max;
            continue;
        }
        if (total <= max || every > 1u) {
            *out_count = written;
            return LNV_OK;
        }
        had = total;
        before = s;
        s *= fmax(1.05, sqrt((double)total / (double)max) * 1.04);
    }
}
