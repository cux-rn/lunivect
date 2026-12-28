/*
 * Lunivect Render2D - grid sampling of particle homes from RGBA8 pixels (T6-FX-08, RFC-0051 §2).
 * SPDX-License-Identifier: MIT
 */
#include "particles_internal.h"

LnvResult lnv_particle_homes_from_pixels(const uint8_t *rgba, uint32_t width, uint32_t height, size_t stride,
                                         LnvRect dst, float spacing, LnvParticleHome *out, uint32_t max,
                                         uint32_t *out_count)
{
    size_t min_stride = 0u, row_stride;
    double s;
    int iter;

    if (out_count != NULL) *out_count = 0u;
    if (rgba == NULL || out_count == NULL || (max > 0u && out == NULL)) return LNV_ERR_INVALID_ARGUMENT;
    if (!isfinite(dst.x) || !isfinite(dst.y) || !isfinite(dst.w) || !isfinite(dst.h) || dst.w < 0.0f || dst.h < 0.0f) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (!isfinite(spacing) || spacing < 0.0f) return LNV_ERR_INVALID_ARGUMENT;
    if (lnv_mul_overflow_size((size_t)width, 4u, &min_stride)) return LNV_ERR_INVALID_ARGUMENT;
    row_stride = (stride == 0u) ? min_stride : stride;
    if (width > 0u && row_stride < min_stride) return LNV_ERR_INVALID_ARGUMENT;
    if (width == 0u || height == 0u || dst.w == 0.0f || dst.h == 0.0f || max == 0u) return LNV_OK;

    s = spacing < 0.25f ? 0.25 : (double)spacing;

    /* Pre-jump spacing on very fine grids so large dst rects converge in O(1) passes. */
    if (((double)dst.w / s) * ((double)dst.h / s) > 262144.0) {
        uint32_t sr, sc, hit = 0u;
        for (sr = 0u; sr < 64u; ++sr) {
            uint32_t py = (uint32_t)(((uint64_t)sr * height) / 64u);
            for (sc = 0u; sc < 64u; ++sc) {
                uint32_t px = (uint32_t)(((uint64_t)sc * width) / 64u);
                if (rgba[(size_t)py * row_stride + (size_t)px * 4u + 3u] >= 128u) hit++;
            }
        }
        if (hit > 0u) {
            double est_area = ((double)hit / 4096.0) * (double)dst.w * (double)dst.h;
            double est_s = sqrt(est_area / (double)max) * 0.85;
            if (est_s > s) s = est_s;
        }
    }

    for (iter = 0; iter < 32; ++iter) {
        uint64_t total = 0u;
        uint32_t written = 0u;
        int64_t row, col;
        double y, x;
        for (row = 0; (y = (double)dst.y + ((double)row + 0.5) * s) < (double)dst.y + (double)dst.h; ++row) {
            uint32_t py = (uint32_t)floor(((y - (double)dst.y) / (double)dst.h) * (double)height);
            const uint8_t *row_ptr;
            if (py >= height) py = height - 1u;
            row_ptr = rgba + (size_t)py * row_stride;
            for (col = 0; (x = (double)dst.x + ((double)col + 0.5) * s) < (double)dst.x + (double)dst.w; ++col) {
                uint32_t px = (uint32_t)floor(((x - (double)dst.x) / (double)dst.w) * (double)width);
                const uint8_t *p;
                if (px >= width) px = width - 1u;
                p = row_ptr + (size_t)px * 4u;
                if (p[3] >= 128u) {
                    total++;
                    if (written < max) {
                        out[written].at.x = (float)x;
                        out[written].at.y = (float)y;
                        out[written].color = lnv_color8(p[0], p[1], p[2], p[3]);
                        written++;
                    }
                }
            }
        }
        if (total <= (uint64_t)max) {
            *out_count = written;
            return LNV_OK;
        }
        {
            double scale = sqrt((double)total / (double)max) * 1.04;
            if (scale < 1.05) scale = 1.05;
            s *= scale;
        }
    }
    return LNV_OK;
}
