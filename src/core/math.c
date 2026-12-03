/*
 * Lunivect Core - math.
 * SPDX-License-Identifier: MIT
 *
 * SIMD (06-core.md): lnv_mat4_mul and lnv_mat4_transform use SSE2 on x64 and NEON on arm64, both
 * baseline on those architectures, so the choice is made at compile time. The scalar versions stay
 * as the reference (math_internal.h); the tests require both to agree within a tolerance. The SIMD
 * code multiplies and adds in the same order as the scalar code; results can still differ in the
 * last bits where a compiler contracts the scalar code into fused multiply-adds.
 */
#include "lunivect/core/math.h"
#include "math_internal.h"

#include <math.h>

#if defined(LNV_HAS_SSE2)
#  include <emmintrin.h>
#elif defined(LNV_HAS_NEON)
#  include <arm_neon.h>
#endif

const char *lnv_math_simd_name_(void)
{
#if defined(LNV_HAS_SSE2)
    return "sse2";
#elif defined(LNV_HAS_NEON)
    return "neon";
#else
    return "scalar";
#endif
}

float lnv_vec2_length(LnvVec2 v) { return sqrtf(v.x * v.x + v.y * v.y); }
float lnv_vec3_length(LnvVec3 v) { return sqrtf(v.x * v.x + v.y * v.y + v.z * v.z); }

LnvVec3 lnv_vec3_normalize(LnvVec3 v)
{
    float len = lnv_vec3_length(v);
    if (!(len > 0.0f)) return lnv_vec3(0.0f, 0.0f, 0.0f);
    return lnv_vec3_scale(v, 1.0f / len);
}

LnvRect lnv_rect_intersect(LnvRect a, LnvRect b)
{
    float x0 = lnv_maxf(a.x, b.x), y0 = lnv_maxf(a.y, b.y);
    float x1 = lnv_minf(a.x + a.w, b.x + b.w), y1 = lnv_minf(a.y + a.h, b.y + b.h);
    if (lnv_rect_is_empty(a) || lnv_rect_is_empty(b) || x1 <= x0 || y1 <= y0) return lnv_rect(0, 0, 0, 0);
    return lnv_rect(x0, y0, x1 - x0, y1 - y0);
}

LnvRect lnv_rect_union(LnvRect a, LnvRect b)
{
    float x0, y0, x1, y1;
    if (lnv_rect_is_empty(a)) return b;
    if (lnv_rect_is_empty(b)) return a;
    x0 = lnv_minf(a.x, b.x); y0 = lnv_minf(a.y, b.y);
    x1 = lnv_maxf(a.x + a.w, b.x + b.w); y1 = lnv_maxf(a.y + a.h, b.y + b.h);
    return lnv_rect(x0, y0, x1 - x0, y1 - y0);
}

/* ---- Mat3 (column-major, element (row r, col c) at m[c*3 + r]) ---------------------- */

LnvMat3 lnv_mat3_identity(void)
{
    LnvMat3 r = {{1, 0, 0, 0, 1, 0, 0, 0, 1}};
    return r;
}

LnvMat3 lnv_mat3_mul(LnvMat3 a, LnvMat3 b)
{
    LnvMat3 r;
    int c, row, k;
    for (c = 0; c < 3; ++c) {
        for (row = 0; row < 3; ++row) {
            float s = 0.0f;
            for (k = 0; k < 3; ++k) s += a.m[k * 3 + row] * b.m[c * 3 + k];
            r.m[c * 3 + row] = s;
        }
    }
    return r;
}

LnvMat3 lnv_mat3_translate(float tx, float ty)
{
    LnvMat3 r = lnv_mat3_identity();
    r.m[6] = tx;
    r.m[7] = ty;
    return r;
}

LnvMat3 lnv_mat3_scale(float sx, float sy)
{
    LnvMat3 r = lnv_mat3_identity();
    r.m[0] = sx;
    r.m[4] = sy;
    return r;
}

LnvMat3 lnv_mat3_rotate(float radians)
{
    LnvMat3 r = lnv_mat3_identity();
    float c = cosf(radians), s = sinf(radians);
    r.m[0] = c; r.m[1] = s;
    r.m[3] = -s; r.m[4] = c;
    return r;
}

LnvVec2 lnv_mat3_transform_point(LnvMat3 m, LnvVec2 p)
{
    return lnv_vec2(m.m[0] * p.x + m.m[3] * p.y + m.m[6], m.m[1] * p.x + m.m[4] * p.y + m.m[7]);
}

bool lnv_mat3_invert(LnvMat3 m, LnvMat3 *out)
{
    const float *a = m.m;
    float c00 = a[4] * a[8] - a[7] * a[5];
    float c01 = a[7] * a[2] - a[1] * a[8];
    float c02 = a[1] * a[5] - a[4] * a[2];
    float det = a[0] * c00 + a[3] * c01 + a[6] * c02;
    float inv;
    if (!(fabsf(det) > 1e-20f)) { *out = lnv_mat3_identity(); return false; }
    inv = 1.0f / det;
    out->m[0] = c00 * inv;
    out->m[1] = c01 * inv;
    out->m[2] = c02 * inv;
    out->m[3] = (a[6] * a[5] - a[3] * a[8]) * inv;
    out->m[4] = (a[0] * a[8] - a[6] * a[2]) * inv;
    out->m[5] = (a[3] * a[2] - a[0] * a[5]) * inv;
    out->m[6] = (a[3] * a[7] - a[6] * a[4]) * inv;
    out->m[7] = (a[6] * a[1] - a[0] * a[7]) * inv;
    out->m[8] = (a[0] * a[4] - a[3] * a[1]) * inv;
    return true;
}

/* ---- Mat4 -------------------------------------------------------------------------- */

LnvMat4 lnv_mat4_identity(void)
{
    LnvMat4 r = {{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}};
    return r;
}

LnvMat4 lnv_math_mat4_mul_scalar_(LnvMat4 a, LnvMat4 b)
{
    LnvMat4 r;
    int c, row, k;
    for (c = 0; c < 4; ++c) {
        for (row = 0; row < 4; ++row) {
            float s = 0.0f;
            for (k = 0; k < 4; ++k) s += a.m[k * 4 + row] * b.m[c * 4 + k];
            r.m[c * 4 + row] = s;
        }
    }
    return r;
}

/* Column-major: column c of a*b = sum over k of (column k of a) * b[c][k]. */
LnvMat4 lnv_mat4_mul(LnvMat4 a, LnvMat4 b)
{
#if defined(LNV_HAS_SSE2)
    LnvMat4 r;
    const __m128 a0 = _mm_loadu_ps(&a.m[0]), a1 = _mm_loadu_ps(&a.m[4]);
    const __m128 a2 = _mm_loadu_ps(&a.m[8]), a3 = _mm_loadu_ps(&a.m[12]);
    int c;
    for (c = 0; c < 4; ++c) {
        const float *bc = &b.m[c * 4];
        __m128 s = _mm_mul_ps(a0, _mm_set1_ps(bc[0]));
        s = _mm_add_ps(s, _mm_mul_ps(a1, _mm_set1_ps(bc[1])));
        s = _mm_add_ps(s, _mm_mul_ps(a2, _mm_set1_ps(bc[2])));
        s = _mm_add_ps(s, _mm_mul_ps(a3, _mm_set1_ps(bc[3])));
        _mm_storeu_ps(&r.m[c * 4], s);
    }
    return r;
#elif defined(LNV_HAS_NEON)
    LnvMat4 r;
    const float32x4_t a0 = vld1q_f32(&a.m[0]), a1 = vld1q_f32(&a.m[4]);
    const float32x4_t a2 = vld1q_f32(&a.m[8]), a3 = vld1q_f32(&a.m[12]);
    int c;
    for (c = 0; c < 4; ++c) {
        const float *bc = &b.m[c * 4];
        float32x4_t s = vmulq_n_f32(a0, bc[0]);
        s = vaddq_f32(s, vmulq_n_f32(a1, bc[1]));
        s = vaddq_f32(s, vmulq_n_f32(a2, bc[2]));
        s = vaddq_f32(s, vmulq_n_f32(a3, bc[3]));
        vst1q_f32(&r.m[c * 4], s);
    }
    return r;
#else
    return lnv_math_mat4_mul_scalar_(a, b);
#endif
}

LnvMat4 lnv_mat4_translate(LnvVec3 t)
{
    LnvMat4 r = lnv_mat4_identity();
    r.m[12] = t.x; r.m[13] = t.y; r.m[14] = t.z;
    return r;
}

LnvMat4 lnv_mat4_scale(LnvVec3 s)
{
    LnvMat4 r = lnv_mat4_identity();
    r.m[0] = s.x; r.m[5] = s.y; r.m[10] = s.z;
    return r;
}

LnvMat4 lnv_mat4_from_quat(LnvQuat q)
{
    LnvMat4 r = lnv_mat4_identity();
    float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
    float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
    float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
    r.m[0] = 1.0f - 2.0f * (yy + zz); r.m[1] = 2.0f * (xy + wz);        r.m[2] = 2.0f * (xz - wy);
    r.m[4] = 2.0f * (xy - wz);        r.m[5] = 1.0f - 2.0f * (xx + zz); r.m[6] = 2.0f * (yz + wx);
    r.m[8] = 2.0f * (xz + wy);        r.m[9] = 2.0f * (yz - wx);        r.m[10] = 1.0f - 2.0f * (xx + yy);
    return r;
}

LnvMat4 lnv_mat4_perspective_reverse_z(float fov_y, float aspect, float z_near, float z_far)
{
    LnvMat4 r;
    float f = 1.0f / tanf(fov_y * 0.5f);
    int i;
    for (i = 0; i < 16; ++i) r.m[i] = 0.0f;
    r.m[0] = f / aspect;
    r.m[5] = f;
    /* view-space z in [-far, -near] maps to depth [0, 1] with near -> 1 */
    r.m[10] = z_near / (z_far - z_near);
    r.m[11] = -1.0f;
    r.m[14] = (z_far * z_near) / (z_far - z_near);
    return r;
}

LnvMat4 lnv_mat4_ortho(float left, float right, float bottom, float top, float z_near, float z_far)
{
    LnvMat4 r = lnv_mat4_identity();
    r.m[0] = 2.0f / (right - left);
    r.m[5] = 2.0f / (top - bottom);
    r.m[10] = -1.0f / (z_far - z_near);
    r.m[12] = -(right + left) / (right - left);
    r.m[13] = -(top + bottom) / (top - bottom);
    r.m[14] = -z_near / (z_far - z_near);
    return r;
}

LnvVec4 lnv_math_mat4_transform_scalar_(LnvMat4 m, LnvVec4 v)
{
    return lnv_vec4(m.m[0] * v.x + m.m[4] * v.y + m.m[8] * v.z + m.m[12] * v.w,
                    m.m[1] * v.x + m.m[5] * v.y + m.m[9] * v.z + m.m[13] * v.w,
                    m.m[2] * v.x + m.m[6] * v.y + m.m[10] * v.z + m.m[14] * v.w,
                    m.m[3] * v.x + m.m[7] * v.y + m.m[11] * v.z + m.m[15] * v.w);
}

LnvVec4 lnv_mat4_transform(LnvMat4 m, LnvVec4 v)
{
#if defined(LNV_HAS_SSE2)
    float r[4];
    __m128 s = _mm_mul_ps(_mm_loadu_ps(&m.m[0]), _mm_set1_ps(v.x));
    s = _mm_add_ps(s, _mm_mul_ps(_mm_loadu_ps(&m.m[4]), _mm_set1_ps(v.y)));
    s = _mm_add_ps(s, _mm_mul_ps(_mm_loadu_ps(&m.m[8]), _mm_set1_ps(v.z)));
    s = _mm_add_ps(s, _mm_mul_ps(_mm_loadu_ps(&m.m[12]), _mm_set1_ps(v.w)));
    _mm_storeu_ps(r, s);
    return lnv_vec4(r[0], r[1], r[2], r[3]);
#elif defined(LNV_HAS_NEON)
    float r[4];
    float32x4_t s = vmulq_n_f32(vld1q_f32(&m.m[0]), v.x);
    s = vaddq_f32(s, vmulq_n_f32(vld1q_f32(&m.m[4]), v.y));
    s = vaddq_f32(s, vmulq_n_f32(vld1q_f32(&m.m[8]), v.z));
    s = vaddq_f32(s, vmulq_n_f32(vld1q_f32(&m.m[12]), v.w));
    vst1q_f32(r, s);
    return lnv_vec4(r[0], r[1], r[2], r[3]);
#else
    return lnv_math_mat4_transform_scalar_(m, v);
#endif
}

bool lnv_mat4_invert(LnvMat4 mat, LnvMat4 *out)
{
    const float *m = mat.m;
    float inv[16], det;
    int i;
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (!(fabsf(det) > 1e-30f)) { *out = lnv_mat4_identity(); return false; }
    det = 1.0f / det;
    for (i = 0; i < 16; ++i) out->m[i] = inv[i] * det;
    return true;
}

/* ---- Quaternions ---------------------------------------------------------------------- */

LnvQuat lnv_quat_identity(void)
{
    LnvQuat q = {0.0f, 0.0f, 0.0f, 1.0f};
    return q;
}

LnvQuat lnv_quat_from_axis_angle(LnvVec3 axis, float radians)
{
    LnvVec3 n = lnv_vec3_normalize(axis);
    float s = sinf(radians * 0.5f);
    LnvQuat q;
    q.x = n.x * s; q.y = n.y * s; q.z = n.z * s; q.w = cosf(radians * 0.5f);
    return q;
}

LnvQuat lnv_quat_mul(LnvQuat a, LnvQuat b)
{
    LnvQuat q;
    q.w = a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z;
    q.x = a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y;
    q.y = a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x;
    q.z = a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w;
    return q;
}

LnvQuat lnv_quat_normalize(LnvQuat q)
{
    float len = sqrtf(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (!(len > 0.0f)) return lnv_quat_identity();
    q.x /= len; q.y /= len; q.z /= len; q.w /= len;
    return q;
}

LnvQuat lnv_quat_slerp(LnvQuat a, LnvQuat b, float t)
{
    float cos_theta = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    float wa, wb;
    LnvQuat r;
    if (cos_theta < 0.0f) {   /* shortest path */
        b.x = -b.x; b.y = -b.y; b.z = -b.z; b.w = -b.w;
        cos_theta = -cos_theta;
    }
    if (cos_theta > 0.9995f) {   /* nearly parallel: normalized lerp */
        wa = 1.0f - t;
        wb = t;
    } else {
        float theta = acosf(cos_theta);
        float sin_theta = sinf(theta);
        wa = sinf((1.0f - t) * theta) / sin_theta;
        wb = sinf(t * theta) / sin_theta;
    }
    r.x = wa * a.x + wb * b.x; r.y = wa * a.y + wb * b.y; r.z = wa * a.z + wb * b.z; r.w = wa * a.w + wb * b.w;
    return lnv_quat_normalize(r);
}

LnvVec3 lnv_quat_rotate(LnvQuat q, LnvVec3 v)
{
    LnvVec3 u = lnv_vec3(q.x, q.y, q.z);
    LnvVec3 t = lnv_vec3_scale(lnv_vec3_cross(u, v), 2.0f);
    return lnv_vec3_add(lnv_vec3_add(v, lnv_vec3_scale(t, q.w)), lnv_vec3_cross(u, t));
}

/* ---- Color ------------------------------------------------------------------------- */

float lnv_srgb_to_linear(float c)
{
    if (c <= 0.04045f) return c / 12.92f;
    return powf((c + 0.055f) / 1.055f, 2.4f);
}

float lnv_linear_to_srgb(float c)
{
    if (c <= 0.0031308f) return c * 12.92f;
    return 1.055f * powf(c, 1.0f / 2.4f) - 0.055f;
}

LnvColor lnv_color8_to_linear(LnvColor8 c)
{
    LnvColor r;
    r.r = lnv_srgb_to_linear((float)c.r / 255.0f);
    r.g = lnv_srgb_to_linear((float)c.g / 255.0f);
    r.b = lnv_srgb_to_linear((float)c.b / 255.0f);
    r.a = (float)c.a / 255.0f;
    return r;
}

static uint8_t lnv_math_to_u8_(float v)
{
    v = lnv_clampf(v, 0.0f, 1.0f) * 255.0f + 0.5f;
    return (uint8_t)v;
}

LnvColor8 lnv_color_to_srgb8(LnvColor c)
{
    return lnv_color8(lnv_math_to_u8_(lnv_linear_to_srgb(lnv_clampf(c.r, 0.0f, 1.0f))),
                      lnv_math_to_u8_(lnv_linear_to_srgb(lnv_clampf(c.g, 0.0f, 1.0f))),
                      lnv_math_to_u8_(lnv_linear_to_srgb(lnv_clampf(c.b, 0.0f, 1.0f))), lnv_math_to_u8_(c.a));
}
