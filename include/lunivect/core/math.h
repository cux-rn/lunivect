/*
 * Lunivect Core - math types.
 * SPDX-License-Identifier: MIT
 *
 * Conventions (docs/architecture/06-core.md §5): right-handed, column vectors (v' = M * v),
 * matrices stored column-major, 2D UI coordinates origin top-left with y down in DIP.
 * Colors: LnvColor = linear premultiplied-capable float RGBA; LnvColor8 = sRGB-encoded bytes.
 * @stability stable
 */
#ifndef LUNIVECT_CORE_MATH_H
#define LUNIVECT_CORE_MATH_H

#include "lunivect/core/base.h"

LNV_EXTERN_C_BEGIN

typedef struct LnvVec2 { float x, y; } LnvVec2;
typedef struct LnvVec3 { float x, y, z; } LnvVec3;
typedef struct LnvVec4 { float x, y, z, w; } LnvVec4;
typedef struct LnvQuat { float x, y, z, w; } LnvQuat;
typedef struct LnvRect { float x, y, w, h; } LnvRect;
typedef struct LnvInsets { float left, top, right, bottom; } LnvInsets;
/** 2D affine transform as a 3x3 column-major matrix (last row implicitly 0 0 1 is stored). */
typedef struct LnvMat3 { float m[9]; } LnvMat3;
typedef struct LnvMat4 { float m[16]; } LnvMat4;
typedef struct LnvColor { float r, g, b, a; } LnvColor;
typedef struct LnvColor8 { uint8_t r, g, b, a; } LnvColor8;

LNV_INLINE LnvVec2 lnv_vec2(float x, float y) { LnvVec2 v; v.x = x; v.y = y; return v; }
LNV_INLINE LnvVec3 lnv_vec3(float x, float y, float z) { LnvVec3 v; v.x = x; v.y = y; v.z = z; return v; }
LNV_INLINE LnvVec4 lnv_vec4(float x, float y, float z, float w) { LnvVec4 v; v.x = x; v.y = y; v.z = z; v.w = w; return v; }
LNV_INLINE LnvRect lnv_rect(float x, float y, float w, float h) { LnvRect r; r.x = x; r.y = y; r.w = w; r.h = h; return r; }
LNV_INLINE LnvInsets lnv_insets(float left, float top, float right, float bottom)
{
    LnvInsets i; i.left = left; i.top = top; i.right = right; i.bottom = bottom; return i;
}

LNV_INLINE float lnv_minf(float a, float b) { return a < b ? a : b; }
LNV_INLINE float lnv_maxf(float a, float b) { return a > b ? a : b; }
LNV_INLINE float lnv_clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
LNV_INLINE float lnv_lerpf(float a, float b, float t) { return a + (b - a) * t; }

LNV_INLINE LnvVec2 lnv_vec2_add(LnvVec2 a, LnvVec2 b) { return lnv_vec2(a.x + b.x, a.y + b.y); }
LNV_INLINE LnvVec2 lnv_vec2_sub(LnvVec2 a, LnvVec2 b) { return lnv_vec2(a.x - b.x, a.y - b.y); }
LNV_INLINE LnvVec2 lnv_vec2_scale(LnvVec2 a, float s) { return lnv_vec2(a.x * s, a.y * s); }
LNV_INLINE float lnv_vec2_dot(LnvVec2 a, LnvVec2 b) { return a.x * b.x + a.y * b.y; }
LNV_INLINE LnvVec3 lnv_vec3_add(LnvVec3 a, LnvVec3 b) { return lnv_vec3(a.x + b.x, a.y + b.y, a.z + b.z); }
LNV_INLINE LnvVec3 lnv_vec3_sub(LnvVec3 a, LnvVec3 b) { return lnv_vec3(a.x - b.x, a.y - b.y, a.z - b.z); }
LNV_INLINE LnvVec3 lnv_vec3_scale(LnvVec3 a, float s) { return lnv_vec3(a.x * s, a.y * s, a.z * s); }
LNV_INLINE float lnv_vec3_dot(LnvVec3 a, LnvVec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
LNV_INLINE LnvVec3 lnv_vec3_cross(LnvVec3 a, LnvVec3 b)
{
    return lnv_vec3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}
/** @thread any-thread @ownership Value arguments. @return Euclidean length of `v`. */
LNV_API float lnv_vec2_length(LnvVec2 v);
/** @thread any-thread @ownership Value arguments. @return Euclidean length of `v`. */
LNV_API float lnv_vec3_length(LnvVec3 v);
/** Returns the zero vector for zero-length input. @thread any-thread @ownership Value arguments. @return Unit vector or {0,0,0}. */
LNV_API LnvVec3 lnv_vec3_normalize(LnvVec3 v);

/* Rectangles (x, y = top-left; w, h >= 0 for valid rectangles). */
LNV_INLINE bool lnv_rect_contains(LnvRect r, LnvVec2 p) { return p.x >= r.x && p.y >= r.y && p.x < r.x + r.w && p.y < r.y + r.h; }
LNV_INLINE bool lnv_rect_is_empty(LnvRect r) { return !(r.w > 0.0f && r.h > 0.0f); }
/** Intersection; empty rectangles yield {0,0,0,0}. @thread any-thread @ownership Value arguments. @return Intersected rectangle. */
LNV_API LnvRect lnv_rect_intersect(LnvRect a, LnvRect b);
/** Union bounding box; an empty operand is ignored. @thread any-thread @ownership Value arguments. @return Union rectangle. */
LNV_API LnvRect lnv_rect_union(LnvRect a, LnvRect b);

/* 2D affine (LnvMat3) */
/** @thread any-thread @ownership None. @return 3x3 identity matrix. */
LNV_API LnvMat3 lnv_mat3_identity(void);
/** @thread any-thread @ownership Value arguments. @return Product `a * b`. */
LNV_API LnvMat3 lnv_mat3_mul(LnvMat3 a, LnvMat3 b);
/** @thread any-thread @ownership Value arguments. @return Translation matrix. */
LNV_API LnvMat3 lnv_mat3_translate(float tx, float ty);
/** @thread any-thread @ownership Value arguments. @return Scale matrix. */
LNV_API LnvMat3 lnv_mat3_scale(float sx, float sy);
/** @thread any-thread @ownership Value arguments. @return Rotation matrix. */
LNV_API LnvMat3 lnv_mat3_rotate(float radians);
/** @thread any-thread @ownership Value arguments. @return Transformed point. */
LNV_API LnvVec2 lnv_mat3_transform_point(LnvMat3 m, LnvVec2 p);
/** @thread any-thread @ownership Writes caller-owned `*out`. @return false if singular (`*out` is set to identity), true otherwise. */
LNV_API bool lnv_mat3_invert(LnvMat3 m, LnvMat3 *out);

/* 3D (LnvMat4) */
/** @thread any-thread @ownership None. @return 4x4 identity matrix. */
LNV_API LnvMat4 lnv_mat4_identity(void);
/** @thread any-thread @ownership Value arguments. @return Product `a * b`. */
LNV_API LnvMat4 lnv_mat4_mul(LnvMat4 a, LnvMat4 b);
/** @thread any-thread @ownership Value arguments. @return Translation matrix. */
LNV_API LnvMat4 lnv_mat4_translate(LnvVec3 t);
/** @thread any-thread @ownership Value arguments. @return Scale matrix. */
LNV_API LnvMat4 lnv_mat4_scale(LnvVec3 s);
/** @thread any-thread @ownership Value arguments. @return Rotation matrix for quaternion `q`. */
LNV_API LnvMat4 lnv_mat4_from_quat(LnvQuat q);
/** Right-handed perspective, depth [0,1], reverse-Z (near -> 1, far -> 0), y-fov in radians. @thread any-thread @ownership Value arguments. @return Projection matrix. */
LNV_API LnvMat4 lnv_mat4_perspective_reverse_z(float fov_y, float aspect, float z_near, float z_far);
/** Right-handed orthographic, depth [0,1]. @thread any-thread @ownership Value arguments. @return Projection matrix. */
LNV_API LnvMat4 lnv_mat4_ortho(float left, float right, float bottom, float top, float z_near, float z_far);
/** @thread any-thread @ownership Value arguments. @return Transformed 4D vector. */
LNV_API LnvVec4 lnv_mat4_transform(LnvMat4 m, LnvVec4 v);
/** @thread any-thread @ownership Writes caller-owned `*out`. @return false if singular (`*out` is set to identity), true otherwise. */
LNV_API bool lnv_mat4_invert(LnvMat4 m, LnvMat4 *out);

/* Quaternions (unit quaternions represent rotations) */
/** @thread any-thread @ownership None. @return Identity quaternion. */
LNV_API LnvQuat lnv_quat_identity(void);
/** @thread any-thread @ownership Value arguments. @return Axis-angle quaternion. */
LNV_API LnvQuat lnv_quat_from_axis_angle(LnvVec3 axis, float radians);
/** @thread any-thread @ownership Value arguments. @return Hamilton product `a * b`. */
LNV_API LnvQuat lnv_quat_mul(LnvQuat a, LnvQuat b);
/** @thread any-thread @ownership Value arguments. @return Normalized quaternion. */
LNV_API LnvQuat lnv_quat_normalize(LnvQuat q);
/** Shortest-path spherical interpolation. @thread any-thread @ownership Value arguments. @return Interpolated quaternion. */
LNV_API LnvQuat lnv_quat_slerp(LnvQuat a, LnvQuat b, float t);
/** @thread any-thread @ownership Value arguments. @return Rotated vector. */
LNV_API LnvVec3 lnv_quat_rotate(LnvQuat q, LnvVec3 v);

/* Color */
/** Exact IEC 61966-2-1 transfer function (sRGB to linear). @thread any-thread @ownership Value arguments. @return Linear channel value. */
LNV_API float lnv_srgb_to_linear(float c);
/** Exact IEC 61966-2-1 transfer function (linear to sRGB). @thread any-thread @ownership Value arguments. @return sRGB channel value. */
LNV_API float lnv_linear_to_srgb(float c);
/** @thread any-thread @ownership Value arguments. @return Linear RGBA color. */
LNV_API LnvColor lnv_color8_to_linear(LnvColor8 c);
/** Rounds to nearest; clamps to [0,1]. Alpha is linear in both representations. @thread any-thread @ownership Value arguments. @return sRGB8 RGBA color. */
LNV_API LnvColor8 lnv_color_to_srgb8(LnvColor c);
LNV_INLINE LnvColor8 lnv_color8(uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    LnvColor8 c; c.r = r; c.g = g; c.b = b; c.a = a; return c;
}

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_MATH_H */
