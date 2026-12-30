/*
 * Lunivect Render3D - LnvR3dMesh and LnvR3dMaterial management (T6-R3D-01, RFC-0024).
 * SPDX-License-Identifier: MIT
 */
#include "r3d_internal.h"

static void r3d_copy_debug_name_(char dst[LNV_GPU_DEBUG_NAME_MAX], const char *src, const char *fallback)
{
    const char *s = (src != NULL && src[0] != '\0') ? src : fallback;
    size_t n = strlen(s);
    if (n >= LNV_GPU_DEBUG_NAME_MAX) n = LNV_GPU_DEBUG_NAME_MAX - 1u;
    memcpy(dst, s, n);
    dst[n] = '\0';
}

static bool r3d_bounds_needs_compute_(LnvR3dBounds b)
{
    if (b.min.x > b.max.x || b.min.y > b.max.y || b.min.z > b.max.z) return true;
    if (b.min.x == 0.0f && b.min.y == 0.0f && b.min.z == 0.0f &&
        b.max.x == 0.0f && b.max.y == 0.0f && b.max.z == 0.0f) {
        return true;
    }
    return false;
}

static void r3d_bounds_expand_(LnvR3dBounds *b, LnvVec3 p)
{
    if (p.x < b->min.x) b->min.x = p.x;
    if (p.y < b->min.y) b->min.y = p.y;
    if (p.z < b->min.z) b->min.z = p.z;
    if (p.x > b->max.x) b->max.x = p.x;
    if (p.y > b->max.y) b->max.y = p.y;
    if (p.z > b->max.z) b->max.z = p.z;
}

static LnvR3dBounds r3d_bounds_empty_(void)
{
    LnvR3dBounds b;
    b.min = lnv_vec3(FLT_MAX, FLT_MAX, FLT_MAX);
    b.max = lnv_vec3(-FLT_MAX, -FLT_MAX, -FLT_MAX);
    return b;
}

static bool r3d_topology_valid_(LnvGpuTopology t)
{
    return t == LNV_GPU_TOPOLOGY_TRIANGLE_LIST ||
           t == LNV_GPU_TOPOLOGY_LINE_LIST ||
           t == LNV_GPU_TOPOLOGY_POINT_LIST;
}

void lnv_r3d_mesh_free_payload_(LnvRender3D *r3d, LnvR3dMesh_ *m)
{
    const LnvAllocator *a = r3d->allocator;
    LnvGpuBuffer zero = {0};
    LnvGpuTexture zero_tex = {0};
    if (m == NULL) return;
    lnv_gpu_buffer_destroy(r3d->device, m->vb);
    lnv_gpu_buffer_destroy(r3d->device, m->ib);
    lnv_gpu_buffer_destroy(r3d->device, m->skin_vb);
    lnv_gpu_buffer_destroy(r3d->device, m->morph_buf);
    lnv_gpu_texture_destroy(r3d->device, m->morph_tex);
    m->vb = zero;
    m->ib = zero;
    m->skin_vb = zero;
    m->morph_buf = zero;
    m->morph_tex = zero_tex;
    if (m->submeshes != NULL) {
        lnv_free(a, m->submeshes, (size_t)m->submesh_count * sizeof(LnvR3dSubmesh), LNV_ALIGNOF(LnvR3dSubmesh));
        m->submeshes = NULL;
    }
    if (m->cpu_vertices != NULL) {
        lnv_free(a, m->cpu_vertices, m->cpu_vertices_bytes, LNV_ALIGNOF(LnvR3dVertex_));
        m->cpu_vertices = NULL;
        m->cpu_vertices_bytes = 0u;
    }
    if (m->cpu_indices != NULL) {
        lnv_free(a, m->cpu_indices, m->cpu_indices_bytes, 4u);
        m->cpu_indices = NULL;
        m->cpu_indices_bytes = 0u;
    }
    if (m->cpu_skin_verts != NULL) {
        lnv_free(a, m->cpu_skin_verts, m->cpu_skin_bytes, LNV_ALIGNOF(LnvR3dSkinVertex_));
        m->cpu_skin_verts = NULL;
        m->cpu_skin_bytes = 0u;
    }
    if (m->cpu_morph_floats != NULL) {
        lnv_free(a, m->cpu_morph_floats, m->cpu_morph_bytes, LNV_ALIGNOF(float));
        m->cpu_morph_floats = NULL;
        m->cpu_morph_bytes = 0u;
    }
}

LnvResult lnv_r3d_mesh_reupload_retained_(LnvRender3D *r3d, uint64_t new_gen)
{
    uint32_t cursor = 0u;
    uint64_t h = 0u;
    void *payload = NULL;
    while (lnv_handle_table_next(&r3d->meshes, &cursor, &h, &payload)) {
        LnvR3dMesh_ *m = (LnvR3dMesh_ *)payload;
        if ((m->flags & LNV_R3D_MESH_RETAIN_CPU_COPY) != 0u && m->cpu_vertices != NULL) {
            LnvResult r = lnv_gpu_buffer_update(r3d->device, m->vb, 0u, m->cpu_vertices,
                                                (uint64_t)m->cpu_vertices_bytes);
            if (r != LNV_OK) return r;
            if (m->ib.id != 0u && m->cpu_indices != NULL) {
                r = lnv_gpu_buffer_update(r3d->device, m->ib, 0u, m->cpu_indices, (uint64_t)m->cpu_indices_bytes);
                if (r != LNV_OK) return r;
            }
            if (m->skin_vb.id != 0u && m->cpu_skin_verts != NULL) {
                r = lnv_gpu_buffer_update(r3d->device, m->skin_vb, 0u, m->cpu_skin_verts,
                                          (uint64_t)m->cpu_skin_bytes);
                if (r != LNV_OK) return r;
            }
            if (m->morph_buf.id != 0u && m->cpu_morph_floats != NULL) {
                r = lnv_gpu_buffer_update(r3d->device, m->morph_buf, 0u, m->cpu_morph_floats,
                                          (uint64_t)m->cpu_morph_bytes);
                if (r != LNV_OK) return r;
            }
            if (m->morph_tex.id != 0u && m->cpu_morph_floats != NULL) {
                LnvGpuTextureRegion reg;
                memset(&reg, 0, sizeof(reg));
                reg.width = m->morph_tex_width;
                reg.height = m->morph_tex_height;
                r = lnv_gpu_texture_update(r3d->device, m->morph_tex, &reg, m->cpu_morph_floats,
                                           m->morph_tex_width * 16u);
                if (r != LNV_OK) return r;
            }
            m->gpu_generation = new_gen;
        }
    }
    return LNV_OK;
}

static LnvResult r3d_mesh_build_(LnvRender3D *r3d, const LnvR3dMeshDesc *desc, LnvR3dMesh_ *out_m, bool is_update)
{
    const LnvAllocator *a = r3d->allocator;
    LnvR3dVertex_ *verts = NULL;
    size_t verts_bytes = 0u;
    LnvR3dSkinVertex_ *skin_verts = NULL;
    size_t skin_bytes = 0u;
    float *morph_floats = NULL;
    size_t morph_bytes = 0u;
    uint32_t morph_tex_w = 0u;
    uint32_t morph_tex_h = 0u;
    bool need_skin_vb = false;
    void *idx_copy = NULL;
    size_t idx_bytes = 0u;
    size_t idx_elem = 0u;
    LnvR3dSubmesh *subs = NULL;
    uint32_t sub_count = 0u;
    LnvR3dBounds total_bounds = r3d_bounds_empty_();
    LnvGpuBuffer new_vb = {0};
    LnvGpuBuffer new_ib = {0};
    LnvGpuBuffer new_skin_vb = {0};
    LnvGpuBuffer new_morph_buf = {0};
    LnvGpuTexture new_morph_tex = {0};
    bool need_rebase = false;
    bool has_base_vertex = (r3d->gpu_caps.features & LNV_GPU_FEATURE_DRAW_BASE_VERTEX) != 0u;
    LnvR3dIndexFormat final_idx_fmt;
    uint32_t i, s;
    LnvResult r = LNV_OK;

    if (desc == NULL || desc->size < (uint32_t)sizeof(LnvR3dMeshDesc)) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_mesh: invalid LnvR3dMeshDesc");
    }
    if (desc->vertex_count == 0u || desc->positions == NULL) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_mesh: vertex_count >= 1 and positions required");
    }
    if (desc->vertex_count > LNV_R3D_MAX_VERTICES_HARD) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_r3d_mesh: vertex_count %u exceeds cap %u",
                                desc->vertex_count, LNV_R3D_MAX_VERTICES_HARD);
    }
    if ((desc->flags & ~(LNV_R3D_MESH_DYNAMIC | LNV_R3D_MESH_RETAIN_CPU_COPY)) != 0u) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_mesh: unknown mesh flags 0x%x",
                                (unsigned)desc->flags);
    }
    if ((desc->joints != NULL) != (desc->weights != NULL)) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_mesh: joints and weights must pair");
    }
    if (desc->morph_target_count > LNV_R3D_MAX_MORPH_TARGETS) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_r3d_mesh: morph_target_count > %u",
                                LNV_R3D_MAX_MORPH_TARGETS);
    }
    if (desc->morph_target_count > 0u && desc->morph_targets == NULL) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_mesh: morph_targets NULL");
    }

    if (desc->index_format == LNV_R3D_INDEX_NONE) {
        if (desc->index_count != 0u || desc->indices != NULL) {
            return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_r3d_mesh: index_count/indices must be 0/NULL when index_format == NONE");
        }
    } else if (desc->index_format == LNV_R3D_INDEX_UINT16 || desc->index_format == LNV_R3D_INDEX_UINT32) {
        if (desc->index_count == 0u || desc->indices == NULL) {
            return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_r3d_mesh: indices and index_count > 0 required for indexed mesh");
        }
        if (desc->index_count > LNV_R3D_MAX_INDICES_HARD) {
            return lnv_context_fail(r3d->ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_r3d_mesh: index_count %u exceeds cap %u",
                                    desc->index_count, LNV_R3D_MAX_INDICES_HARD);
        }
        idx_elem = (desc->index_format == LNV_R3D_INDEX_UINT16) ? 2u : 4u;
    } else {
        return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_mesh: unknown index_format %u",
                                (unsigned)desc->index_format);
    }

    if (desc->submeshes == NULL) {
        if (desc->submesh_count != 0u) {
            return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_mesh: submeshes NULL with count > 0");
        }
        sub_count = 1u;
    } else {
        if (desc->submesh_count == 0u) {
            return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_mesh: submesh_count must be > 0");
        }
        if (desc->submesh_count > LNV_R3D_MAX_SUBMESHES_HARD) {
            return lnv_context_fail(r3d->ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_r3d_mesh: submesh_count > %u",
                                    LNV_R3D_MAX_SUBMESHES_HARD);
        }
        sub_count = desc->submesh_count;
    }

    if (lnv_mul_overflow_size((size_t)desc->vertex_count, sizeof(LnvR3dVertex_), &verts_bytes)) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_r3d_mesh: vertex buffer size overflow");
    }

    /* Validate positions and build packed interleaved vertex array. */
    verts = (LnvR3dVertex_ *)lnv_alloc(a, verts_bytes, LNV_ALIGNOF(LnvR3dVertex_));
    if (verts == NULL) return lnv_context_fail(r3d->ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_r3d_mesh: out of memory");

    for (i = 0u; i < desc->vertex_count; ++i) {
        LnvVec3 p = desc->positions[i];
        LnvVec3 n = desc->normals != NULL ? desc->normals[i] : lnv_vec3(0.0f, 1.0f, 0.0f);
        LnvVec4 t = desc->tangents != NULL ? desc->tangents[i] : lnv_vec4(1.0f, 0.0f, 0.0f, 1.0f);
        LnvVec2 uv0 = desc->uv0 != NULL ? desc->uv0[i] : lnv_vec2(0.0f, 0.0f);
        LnvVec2 uv1 = desc->uv1 != NULL ? desc->uv1[i] : uv0;
        LnvColor8 c = desc->colors != NULL ? desc->colors[i] : lnv_color8(255u, 255u, 255u, 255u);
        if (!lnv_r3d_vec3_is_finite_(p)) {
            r = lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_mesh: non-finite vertex position");
            goto fail;
        }
        verts[i].pos[0] = p.x; verts[i].pos[1] = p.y; verts[i].pos[2] = p.z;
        verts[i].normal[0] = n.x; verts[i].normal[1] = n.y; verts[i].normal[2] = n.z;
        verts[i].tangent[0] = t.x; verts[i].tangent[1] = t.y; verts[i].tangent[2] = t.z; verts[i].tangent[3] = t.w;
        verts[i].uv01[0] = uv0.x; verts[i].uv01[1] = uv0.y; verts[i].uv01[2] = uv1.x; verts[i].uv01[3] = uv1.y;
        verts[i].color[0] = c.r; verts[i].color[1] = c.g; verts[i].color[2] = c.b; verts[i].color[3] = c.a;
    }

    if (desc->joints != NULL) {
        size_t jn = (size_t)desc->vertex_count * 4u;
        size_t k;
        for (k = 0u; k < jn; ++k) {
            if (desc->joints[k] >= LNV_R3D_MAX_JOINTS) {
                r = lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_mesh: joint index >= %u",
                                     LNV_R3D_MAX_JOINTS);
                goto fail;
            }
            if (!isfinite(desc->weights[k])) {
                r = lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_mesh: non-finite skin weight");
                goto fail;
            }
        }
    }

    need_skin_vb = (desc->joints != NULL || desc->morph_target_count > 0u);
    if (need_skin_vb) {
        if (lnv_mul_overflow_size((size_t)desc->vertex_count, sizeof(LnvR3dSkinVertex_), &skin_bytes)) {
            r = lnv_context_fail(r3d->ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_r3d_mesh: skin vertex buffer size overflow");
            goto fail;
        }
        skin_verts = (LnvR3dSkinVertex_ *)lnv_alloc(a, skin_bytes, LNV_ALIGNOF(LnvR3dSkinVertex_));
        if (skin_verts == NULL) {
            r = lnv_context_fail(r3d->ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_r3d_mesh: out of memory");
            goto fail;
        }
        for (i = 0u; i < desc->vertex_count; ++i) {
            if (desc->joints != NULL) {
                float w0 = desc->weights[i * 4u + 0u];
                float w1 = desc->weights[i * 4u + 1u];
                float w2 = desc->weights[i * 4u + 2u];
                float w3 = desc->weights[i * 4u + 3u];
                float sum;
                if (w0 < 0.0f) w0 = 0.0f;
                if (w1 < 0.0f) w1 = 0.0f;
                if (w2 < 0.0f) w2 = 0.0f;
                if (w3 < 0.0f) w3 = 0.0f;
                sum = w0 + w1 + w2 + w3;
                if (sum > 1e-6f) {
                    float inv = 1.0f / sum;
                    w0 *= inv; w1 *= inv; w2 *= inv; w3 *= inv;
                } else {
                    w0 = 1.0f; w1 = 0.0f; w2 = 0.0f; w3 = 0.0f;
                }
                skin_verts[i].joints[0] = (uint8_t)desc->joints[i * 4u + 0u];
                skin_verts[i].joints[1] = (uint8_t)desc->joints[i * 4u + 1u];
                skin_verts[i].joints[2] = (uint8_t)desc->joints[i * 4u + 2u];
                skin_verts[i].joints[3] = (uint8_t)desc->joints[i * 4u + 3u];
                skin_verts[i].weights[0] = w0;
                skin_verts[i].weights[1] = w1;
                skin_verts[i].weights[2] = w2;
                skin_verts[i].weights[3] = w3;
            } else {
                skin_verts[i].joints[0] = 0u; skin_verts[i].joints[1] = 0u;
                skin_verts[i].joints[2] = 0u; skin_verts[i].joints[3] = 0u;
                skin_verts[i].weights[0] = 1.0f; skin_verts[i].weights[1] = 0.0f;
                skin_verts[i].weights[2] = 0.0f; skin_verts[i].weights[3] = 0.0f;
            }
            skin_verts[i].vertex_id = i;
        }
    }

    if (desc->morph_target_count > 0u) {
        size_t total_vec4s = 0u, alloc_vec4s = 0u;
        uint32_t t;
        for (t = 0u; t < desc->morph_target_count; ++t) {
            if (desc->morph_targets[t].position_deltas == NULL) {
                r = lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                     "lnv_r3d_mesh: morph_targets[%u].position_deltas is NULL", t);
                goto fail;
            }
        }
        if (lnv_mul_overflow_size((size_t)desc->morph_target_count, (size_t)desc->vertex_count, &total_vec4s) ||
            lnv_mul_overflow_size(total_vec4s, 3u, &total_vec4s)) {
            r = lnv_context_fail(r3d->ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_r3d_mesh: morph target table overflow");
            goto fail;
        }
        if (r3d->caps.gpu_morph_storage) {
            alloc_vec4s = total_vec4s;
        } else {
            uint32_t max_2d = r3d->gpu_caps.max_texture_2d >= 256u ? r3d->gpu_caps.max_texture_2d : 2048u;
            uint32_t max_w = max_2d < 2048u ? max_2d : 2048u;
            size_t rows;
            morph_tex_w = total_vec4s < (size_t)max_w ? (uint32_t)total_vec4s : max_w;
            if (morph_tex_w == 0u) morph_tex_w = 1u;
            rows = (total_vec4s + (size_t)morph_tex_w - 1u) / (size_t)morph_tex_w;
            if (rows > (size_t)max_2d) {
                r = lnv_context_fail(r3d->ctx, LNV_ERR_LIMIT_EXCEEDED,
                                     "lnv_r3d_mesh: morph target 2D texture height %zu exceeds max_texture_2d %u",
                                     rows, max_2d);
                goto fail;
            }
            morph_tex_h = (uint32_t)rows;
            if (lnv_mul_overflow_size((size_t)morph_tex_w, (size_t)morph_tex_h, &alloc_vec4s)) {
                r = lnv_context_fail(r3d->ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_r3d_mesh: morph texture size overflow");
                goto fail;
            }
        }
        if (lnv_mul_overflow_size(alloc_vec4s, 16u, &morph_bytes)) {
            r = lnv_context_fail(r3d->ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_r3d_mesh: morph buffer byte overflow");
            goto fail;
        }
        morph_floats = (float *)lnv_alloc(a, morph_bytes, LNV_ALIGNOF(float));
        if (morph_floats == NULL) {
            r = lnv_context_fail(r3d->ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_r3d_mesh: out of memory");
            goto fail;
        }
        memset(morph_floats, 0, morph_bytes);
        for (t = 0u; t < desc->morph_target_count; ++t) {
            const LnvR3dMorphTargetData *mt = &desc->morph_targets[t];
            for (i = 0u; i < desc->vertex_count; ++i) {
                LnvVec3 dp = mt->position_deltas[i];
                LnvVec3 dn = mt->normal_deltas != NULL ? mt->normal_deltas[i] : lnv_vec3(0.0f, 0.0f, 0.0f);
                LnvVec3 dt = mt->tangent_deltas != NULL ? mt->tangent_deltas[i] : lnv_vec3(0.0f, 0.0f, 0.0f);
                float *dst = morph_floats + ((size_t)t * (size_t)desc->vertex_count + (size_t)i) * 12u;
                if (!lnv_r3d_vec3_is_finite_(dp) || !lnv_r3d_vec3_is_finite_(dn) || !lnv_r3d_vec3_is_finite_(dt)) {
                    r = lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                         "lnv_r3d_mesh: non-finite morph target delta");
                    goto fail;
                }
                dst[0] = dp.x; dst[1] = dp.y; dst[2] = dp.z; dst[3] = 0.0f;
                dst[4] = dn.x; dst[5] = dn.y; dst[6] = dn.z; dst[7] = 0.0f;
                dst[8] = dt.x; dst[9] = dt.y; dst[10] = dt.z; dst[11] = 0.0f;
            }
        }
    }

    subs = (LnvR3dSubmesh *)lnv_alloc(a, (size_t)sub_count * sizeof(LnvR3dSubmesh), LNV_ALIGNOF(LnvR3dSubmesh));
    if (subs == NULL) {
        r = lnv_context_fail(r3d->ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_r3d_mesh: out of memory");
        goto fail;
    }

    if (desc->submeshes == NULL) {
        memset(&subs[0], 0, sizeof(subs[0]));
        subs[0].index_offset = 0u;
        subs[0].index_count = (desc->index_format != LNV_R3D_INDEX_NONE) ? desc->index_count : desc->vertex_count;
        subs[0].vertex_offset = 0;
        subs[0].topology = LNV_GPU_TOPOLOGY_TRIANGLE_LIST;
        subs[0].bounds = r3d_bounds_empty_();
    } else {
        memcpy(subs, desc->submeshes, (size_t)sub_count * sizeof(LnvR3dSubmesh));
    }

    /* Validate submeshes and compute bounds. */
    final_idx_fmt = desc->index_format;
    for (s = 0u; s < sub_count; ++s) {
        uint64_t end_idx;
        uint32_t limit = (desc->index_format != LNV_R3D_INDEX_NONE) ? desc->index_count : desc->vertex_count;
        if (!lnv_r3d_vec3_is_finite_(subs[s].bounds.min) || !lnv_r3d_vec3_is_finite_(subs[s].bounds.max)) {
            r = lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                 "lnv_r3d_mesh: submesh %u bounds contain non-finite value", s);
            goto fail;
        }
        if (!r3d_topology_valid_(subs[s].topology)) {
            r = lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_mesh: invalid submesh topology %u",
                                 (unsigned)subs[s].topology);
            goto fail;
        }
        if (subs[s].index_count == 0u) {
            r = lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_mesh: submesh index_count must be > 0");
            goto fail;
        }
        end_idx = (uint64_t)subs[s].index_offset + (uint64_t)subs[s].index_count;
        if (end_idx > (uint64_t)limit) {
            r = lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                 "lnv_r3d_mesh: submesh %u range [%u..%llu) exceeds %u", s, subs[s].index_offset,
                                 (unsigned long long)end_idx, limit);
            goto fail;
        }
        if (desc->index_format == LNV_R3D_INDEX_NONE && subs[s].vertex_offset != 0) {
            r = lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                 "lnv_r3d_mesh: vertex_offset must be 0 when index_format == NONE");
            goto fail;
        }
        if (subs[s].vertex_offset != 0 && !has_base_vertex) {
            need_rebase = true;
        }
    }

    if (desc->index_format != LNV_R3D_INDEX_NONE) {
        /* If rebasing is needed on a !DRAW_BASE_VERTEX device, promote to UINT32 if needed. */
        if (need_rebase && desc->index_format == LNV_R3D_INDEX_UINT16 && desc->vertex_count > 65535u) {
            final_idx_fmt = LNV_R3D_INDEX_UINT32;
            idx_elem = 4u;
        }
        if (lnv_mul_overflow_size((size_t)desc->index_count, idx_elem, &idx_bytes)) {
            r = lnv_context_fail(r3d->ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_r3d_mesh: index buffer size overflow");
            goto fail;
        }
        /* Pad to multiple of 4 bytes (required by GPU buffer_update / D3D12 copy alignment). */
        if ((idx_bytes & 3u) != 0u) idx_bytes += 4u - (idx_bytes & 3u);
        idx_copy = lnv_alloc(a, idx_bytes, 4u);
        if (idx_copy == NULL) {
            r = lnv_context_fail(r3d->ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_r3d_mesh: out of memory");
            goto fail;
        }
        memset(idx_copy, 0, idx_bytes);
        if (final_idx_fmt == desc->index_format) {
            memcpy(idx_copy, desc->indices, (size_t)desc->index_count * idx_elem);
        } else {
            const uint16_t *src16 = (const uint16_t *)desc->indices;
            uint32_t *dst32 = (uint32_t *)idx_copy;
            for (i = 0u; i < desc->index_count; ++i) dst32[i] = src16[i];
        }
    }

    /* Validate index bounds per submesh, rebase if needed, and compute missing submesh bounds. */
    for (s = 0u; s < sub_count; ++s) {
        bool compute_b = r3d_bounds_needs_compute_(subs[s].bounds);
        LnvR3dBounds sb = compute_b ? r3d_bounds_empty_() : subs[s].bounds;
        uint32_t k;
        if (desc->index_format != LNV_R3D_INDEX_NONE) {
            for (k = 0u; k < subs[s].index_count; ++k) {
                uint32_t raw = (desc->index_format == LNV_R3D_INDEX_UINT16)
                                   ? (uint32_t)((const uint16_t *)desc->indices)[subs[s].index_offset + k]
                                   : ((const uint32_t *)desc->indices)[subs[s].index_offset + k];
                int64_t vi = (int64_t)raw + (int64_t)subs[s].vertex_offset;
                if (vi < 0 || (uint64_t)vi >= (uint64_t)desc->vertex_count) {
                    r = lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                         "lnv_r3d_mesh: submesh %u index %u resolves out of bounds (%lld >= %u)",
                                         s, k, (long long)vi, desc->vertex_count);
                    goto fail;
                }
                if (need_rebase) {
                    if (final_idx_fmt == LNV_R3D_INDEX_UINT16) {
                        ((uint16_t *)idx_copy)[subs[s].index_offset + k] = (uint16_t)vi;
                    } else {
                        ((uint32_t *)idx_copy)[subs[s].index_offset + k] = (uint32_t)vi;
                    }
                }
                if (compute_b) r3d_bounds_expand_(&sb, desc->positions[(uint32_t)vi]);
            }
            if (need_rebase) subs[s].vertex_offset = 0;
        } else if (compute_b) {
            for (k = 0u; k < subs[s].index_count; ++k) {
                r3d_bounds_expand_(&sb, desc->positions[subs[s].index_offset + k]);
            }
        }
        subs[s].bounds = sb;
        r3d_bounds_expand_(&total_bounds, sb.min);
        r3d_bounds_expand_(&total_bounds, sb.max);
    }

    /* Upload GPU buffers (reuse in-place when updating a same-size dynamic mesh inside an open frame). */
    {
        bool can_inplace = is_update && (lnv_gpu_current_frame(r3d->device) != 0u) &&
                           out_m->vb.id != 0u && out_m->vertex_count == desc->vertex_count &&
                           out_m->skin_vb.id == 0u && !need_skin_vb &&
                           out_m->morph_target_count == 0u && desc->morph_target_count == 0u &&
                           ((out_m->flags & (LNV_R3D_MESH_DYNAMIC | LNV_R3D_MESH_RETAIN_CPU_COPY)) != 0u) &&
                           ((final_idx_fmt == LNV_R3D_INDEX_NONE && out_m->ib.id == 0u) ||
                            (final_idx_fmt == out_m->index_format && out_m->ib.id != 0u &&
                             out_m->index_count == desc->index_count));
        if (can_inplace) {
            r = lnv_gpu_buffer_update(r3d->device, out_m->vb, 0u, verts, (uint64_t)verts_bytes);
            if (r != LNV_OK) goto fail;
            if (idx_copy != NULL) {
                r = lnv_gpu_buffer_update(r3d->device, out_m->ib, 0u, idx_copy, (uint64_t)idx_bytes);
                if (r != LNV_OK) goto fail;
            }
            new_vb = out_m->vb;
            new_ib = out_m->ib;
        } else {
            LnvGpuBufferDesc bd;
            memset(&bd, 0, sizeof(bd));
            bd.size = (uint32_t)sizeof(bd);
            bd.byte_size = (uint64_t)verts_bytes;
            bd.usage = LNV_GPU_BUFFER_VERTEX | LNV_GPU_BUFFER_COPY_DST;
            bd.memory = LNV_GPU_MEMORY_GPU;
            bd.debug_name = desc->debug_name != NULL ? desc->debug_name : "r3d-mesh-vb";
            r = lnv_gpu_buffer_create(r3d->device, &bd, verts, &new_vb);
            if (r != LNV_OK) goto fail;

            if (idx_copy != NULL) {
                bd.byte_size = (uint64_t)idx_bytes;
                bd.usage = LNV_GPU_BUFFER_INDEX | LNV_GPU_BUFFER_COPY_DST;
                bd.debug_name = desc->debug_name != NULL ? desc->debug_name : "r3d-mesh-ib";
                r = lnv_gpu_buffer_create(r3d->device, &bd, idx_copy, &new_ib);
                if (r != LNV_OK) goto fail_gpu;
            }
            if (skin_verts != NULL) {
                bd.byte_size = (uint64_t)skin_bytes;
                bd.usage = LNV_GPU_BUFFER_VERTEX | LNV_GPU_BUFFER_COPY_DST;
                bd.debug_name = desc->debug_name != NULL ? desc->debug_name : "r3d-mesh-skin-vb";
                r = lnv_gpu_buffer_create(r3d->device, &bd, skin_verts, &new_skin_vb);
                if (r != LNV_OK) goto fail_gpu;
            }
            if (morph_floats != NULL) {
                if (r3d->caps.gpu_morph_storage) {
                    bd.byte_size = (uint64_t)morph_bytes;
                    bd.usage = LNV_GPU_BUFFER_STORAGE | LNV_GPU_BUFFER_COPY_DST;
                    bd.debug_name = desc->debug_name != NULL ? desc->debug_name : "r3d-mesh-morph-buf";
                    r = lnv_gpu_buffer_create(r3d->device, &bd, morph_floats, &new_morph_buf);
                    if (r != LNV_OK) goto fail_gpu;
                } else {
                    LnvGpuTextureDesc td;
                    LnvGpuTextureData tdata;
                    memset(&td, 0, sizeof(td));
                    td.size = (uint32_t)sizeof(td);
                    td.format = LNV_GPU_FORMAT_RGBA32_FLOAT;
                    td.width = morph_tex_w;
                    td.height = morph_tex_h;
                    td.mip_levels = 1u;
                    td.sample_count = 1u;
                    td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
                    td.debug_name = desc->debug_name != NULL ? desc->debug_name : "r3d-mesh-morph-tex";
                    tdata.data = morph_floats;
                    tdata.row_pitch = morph_tex_w * 16u;
                    r = lnv_gpu_texture_create(r3d->device, &td, &tdata, &new_morph_tex);
                    if (r != LNV_OK) goto fail_gpu;
                }
            }
            if (is_update) {
                lnv_gpu_buffer_destroy(r3d->device, out_m->vb);
                lnv_gpu_buffer_destroy(r3d->device, out_m->ib);
                lnv_gpu_buffer_destroy(r3d->device, out_m->skin_vb);
                lnv_gpu_buffer_destroy(r3d->device, out_m->morph_buf);
                lnv_gpu_texture_destroy(r3d->device, out_m->morph_tex);
            }
        }
    }

    /* Commit to payload (freeing previous CPU arrays on update). */
    if (is_update) {
        if (out_m->submeshes != NULL) {
            lnv_free(a, out_m->submeshes, (size_t)out_m->submesh_count * sizeof(LnvR3dSubmesh),
                     LNV_ALIGNOF(LnvR3dSubmesh));
        }
        if (out_m->cpu_vertices != NULL) {
            lnv_free(a, out_m->cpu_vertices, out_m->cpu_vertices_bytes, LNV_ALIGNOF(LnvR3dVertex_));
        }
        if (out_m->cpu_indices != NULL) {
            lnv_free(a, out_m->cpu_indices, out_m->cpu_indices_bytes, 4u);
        }
        if (out_m->cpu_skin_verts != NULL) {
            lnv_free(a, out_m->cpu_skin_verts, out_m->cpu_skin_bytes, LNV_ALIGNOF(LnvR3dSkinVertex_));
        }
        if (out_m->cpu_morph_floats != NULL) {
            lnv_free(a, out_m->cpu_morph_floats, out_m->cpu_morph_bytes, LNV_ALIGNOF(float));
        }
    }

    out_m->vb = new_vb;
    out_m->ib = new_ib;
    out_m->skin_vb = new_skin_vb;
    out_m->morph_buf = new_morph_buf;
    out_m->morph_tex = new_morph_tex;
    out_m->morph_tex_width = morph_tex_w;
    out_m->morph_tex_height = morph_tex_h;
    out_m->morph_target_count = desc->morph_target_count;
    out_m->has_skin = (desc->joints != NULL);
    out_m->index_format = final_idx_fmt;
    out_m->vertex_count = desc->vertex_count;
    out_m->index_count = desc->index_count;
    out_m->submeshes = subs;
    out_m->submesh_count = sub_count;
    out_m->bounds = total_bounds;
    out_m->flags = desc->flags;
    out_m->gpu_generation = lnv_gpu_device_generation(r3d->device);
    out_m->rebased_indices = need_rebase;
    r3d_copy_debug_name_(out_m->debug_name, desc->debug_name, "r3d-mesh");

    if ((desc->flags & LNV_R3D_MESH_RETAIN_CPU_COPY) != 0u) {
        out_m->cpu_vertices = verts;
        out_m->cpu_vertices_bytes = verts_bytes;
        out_m->cpu_indices = idx_copy;
        out_m->cpu_indices_bytes = idx_bytes;
        out_m->cpu_skin_verts = skin_verts;
        out_m->cpu_skin_bytes = skin_bytes;
        out_m->cpu_morph_floats = morph_floats;
        out_m->cpu_morph_bytes = morph_bytes;
    } else {
        lnv_free(a, verts, verts_bytes, LNV_ALIGNOF(LnvR3dVertex_));
        if (idx_copy != NULL) lnv_free(a, idx_copy, idx_bytes, 4u);
        if (skin_verts != NULL) lnv_free(a, skin_verts, skin_bytes, LNV_ALIGNOF(LnvR3dSkinVertex_));
        if (morph_floats != NULL) lnv_free(a, morph_floats, morph_bytes, LNV_ALIGNOF(float));
        out_m->cpu_vertices = NULL;
        out_m->cpu_vertices_bytes = 0u;
        out_m->cpu_indices = NULL;
        out_m->cpu_indices_bytes = 0u;
        out_m->cpu_skin_verts = NULL;
        out_m->cpu_skin_bytes = 0u;
        out_m->cpu_morph_floats = NULL;
        out_m->cpu_morph_bytes = 0u;
    }
    return LNV_OK;

fail_gpu:
    lnv_gpu_texture_destroy(r3d->device, new_morph_tex);
    lnv_gpu_buffer_destroy(r3d->device, new_morph_buf);
    lnv_gpu_buffer_destroy(r3d->device, new_skin_vb);
    lnv_gpu_buffer_destroy(r3d->device, new_ib);
    lnv_gpu_buffer_destroy(r3d->device, new_vb);
fail:
    if (subs != NULL) lnv_free(a, subs, (size_t)sub_count * sizeof(LnvR3dSubmesh), LNV_ALIGNOF(LnvR3dSubmesh));
    if (idx_copy != NULL) lnv_free(a, idx_copy, idx_bytes, 4u);
    if (morph_floats != NULL) lnv_free(a, morph_floats, morph_bytes, LNV_ALIGNOF(float));
    if (skin_verts != NULL) lnv_free(a, skin_verts, skin_bytes, LNV_ALIGNOF(LnvR3dSkinVertex_));
    if (verts != NULL) lnv_free(a, verts, verts_bytes, LNV_ALIGNOF(LnvR3dVertex_));
    return r;
}

LnvResult lnv_r3d_mesh_create(LnvRender3D *r3d, const LnvR3dMeshDesc *desc, LnvR3dMesh *out_mesh)
{
    uint64_t handle = 0u;
    void *payload = NULL;
    LnvR3dMesh_ *m;
    LnvResult r;

    if (out_mesh != NULL) out_mesh->id = 0u;
    if (r3d == NULL || out_mesh == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(r3d->ctx);
    if (r != LNV_OK) return r;

    r = lnv_handle_table_create(&r3d->meshes, &handle, &payload);
    if (r != LNV_OK) return r;
    m = (LnvR3dMesh_ *)payload;

    r = r3d_mesh_build_(r3d, desc, m, false);
    if (r != LNV_OK) {
        (void)lnv_handle_table_release(&r3d->meshes, handle);
        return r;
    }
    out_mesh->id = handle;
    return LNV_OK;
}

LnvResult lnv_r3d_mesh_update(LnvRender3D *r3d, LnvR3dMesh mesh, const LnvR3dMeshDesc *desc)
{
    LnvR3dMesh_ *m;
    LnvResult r;
    if (r3d == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(r3d->ctx);
    if (r != LNV_OK) return r;
    m = (LnvR3dMesh_ *)lnv_handle_table_get(&r3d->meshes, mesh.id);
    if (m == NULL) return lnv_context_fail(r3d->ctx, LNV_ERR_STALE_HANDLE, "lnv_r3d_mesh_update: stale mesh handle");
    r = r3d_mesh_build_(r3d, desc, m, true);
    lnv_watch_tell_(r3d->watching);
    return r;
}

LnvResult lnv_r3d_mesh_bounds(const LnvRender3D *r3d, LnvR3dMesh mesh, LnvR3dBounds *out_bounds)
{
    const LnvR3dMesh_ *m;
    LnvResult r;
    if (r3d == NULL || out_bounds == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(r3d->ctx);
    if (r != LNV_OK) return r;
    m = (const LnvR3dMesh_ *)lnv_handle_table_get(&r3d->meshes, mesh.id);
    if (m == NULL) return lnv_context_fail(r3d->ctx, LNV_ERR_STALE_HANDLE, "lnv_r3d_mesh_bounds: stale mesh handle");
    *out_bounds = m->bounds;
    return LNV_OK;
}

void lnv_r3d_mesh_destroy(LnvRender3D *r3d, LnvR3dMesh mesh)
{
    LnvR3dMesh_ *m;
    if (r3d == NULL || mesh.id == 0u) return;
    if (lnv_context_check_thread(r3d->ctx) != LNV_OK) return;
    m = (LnvR3dMesh_ *)lnv_handle_table_get(&r3d->meshes, mesh.id);
    if (m == NULL) return;
    lnv_r3d_mesh_free_payload_(r3d, m);
    (void)lnv_handle_table_release(&r3d->meshes, mesh.id);
    lnv_watch_tell_(r3d->watching);
}

/* ==== Materials =============================================================================== */

static void r3d_fill_uv_xform_(const LnvR3dUvTransform *xf, float dst[8])
{
    float sx = (xf->scale.x == 0.0f && xf->scale.y == 0.0f) ? 1.0f : xf->scale.x;
    float sy = (xf->scale.x == 0.0f && xf->scale.y == 0.0f) ? 1.0f : xf->scale.y;
    float c = cosf(xf->rotation);
    float s = sinf(xf->rotation);
    /* KHR_texture_transform: translate(offset) * rotate(rot) * scale(scale).
     * Note: the extension README GLSL snippet contradicts the official Khronos TextureTransformTest
     * model (rotation = 0.3926991 rad maps uv (0.42095, 1.01627) -> ~(0.778, 0.778)); use the
     * test-model convention [+sin*sy, -sin*sx] for the off-diagonal terms (31#7). */
    dst[0] = c * sx;
    dst[1] = s * sy;
    dst[2] = -s * sx;
    dst[3] = c * sy;
    dst[4] = xf->offset.x;
    dst[5] = xf->offset.y;
    dst[6] = 0.0f;
    dst[7] = 0.0f;
}

static LnvResult r3d_material_fill_(LnvRender3D *r3d, const LnvR3dMaterialDesc *desc, LnvR3dMaterial_ *m)
{
    const LnvR3dTextureSlot *slots[5];
    uint32_t s;
    LnvResult r;

    if (desc == NULL || desc->size < (uint32_t)sizeof(LnvR3dMaterialDesc)) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_material: invalid LnvR3dMaterialDesc");
    }
    if (desc->alpha_mode > LNV_R3D_ALPHA_BLEND) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_material: invalid alpha_mode %u",
                                (unsigned)desc->alpha_mode);
    }

    if (desc->kind == LNV_R3D_MATERIAL_CUSTOM) {
        if (desc->custom_shader.id == 0u ||
            lnv_handle_table_get(&r3d->shaders, desc->custom_shader.id) == NULL) {
            return lnv_context_fail(r3d->ctx, LNV_ERR_STALE_HANDLE,
                                    "lnv_r3d_material: invalid/stale custom_shader handle");
        }
        if (desc->custom_uniform_size > LNV_R3D_MAX_CUSTOM_UNIFORM_SIZE) {
            return lnv_context_fail(r3d->ctx, LNV_ERR_LIMIT_EXCEEDED,
                                    "lnv_r3d_material: custom_uniform_size %u exceeds max %u",
                                    desc->custom_uniform_size, LNV_R3D_MAX_CUSTOM_UNIFORM_SIZE);
        }
        if (desc->custom_uniform_size > 0u && desc->custom_uniforms == NULL) {
            return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_r3d_material: custom_uniforms is NULL with non-zero custom_uniform_size");
        }
        for (s = 0u; s < LNV_R3D_MAX_CUSTOM_TEXTURES; ++s) {
            if (desc->custom_textures[s].texture.id != 0u) {
                LnvGpuTextureDesc td;
                memset(&td, 0, sizeof(td));
                td.size = (uint32_t)sizeof(td);
                r = lnv_gpu_texture_desc(r3d->device, desc->custom_textures[s].texture, &td);
                if (r != LNV_OK) return r;
                if ((td.usage & LNV_GPU_TEXTURE_SAMPLED) == 0u || td.dimension != LNV_GPU_TEXTURE_DIMENSION_2D) {
                    return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                            "lnv_r3d_material: custom_textures[%u] must be a 2D SAMPLED texture", s);
                }
            }
        }

        memset(m, 0, sizeof(*m));
        m->kind = desc->kind;
        m->alpha_mode = desc->alpha_mode;
        m->double_sided = desc->double_sided;
        m->cast_shadows = desc->cast_shadows;
        m->receive_shadows = desc->receive_shadows;
        m->custom_shader_id = desc->custom_shader.id;
        m->custom_uniform_size = desc->custom_uniform_size;
        m->ubo.emissive_alpha[3] = (desc->alpha_cutoff > 0.0f || desc->alpha_mode != LNV_R3D_ALPHA_MASK)
                                       ? desc->alpha_cutoff
                                       : 0.5f;
        if (desc->custom_uniform_size > 0u) {
            memcpy(m->custom_uniforms, desc->custom_uniforms, desc->custom_uniform_size);
        }
        for (s = 0u; s < LNV_R3D_MAX_CUSTOM_TEXTURES; ++s) {
            m->textures[s] = desc->custom_textures[s].texture;
            m->samplers[s] = desc->custom_textures[s].sampler;
        }
        r3d_copy_debug_name_(m->debug_name, desc->debug_name, "r3d-custom-material");
        return LNV_OK;
    }

    if (desc->kind != LNV_R3D_MATERIAL_PBR && desc->kind != LNV_R3D_MATERIAL_UNLIT) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_material: invalid kind %u",
                                (unsigned)desc->kind);
    }

    slots[0] = &desc->base_color_tex;
    slots[1] = &desc->metallic_roughness_tex;
    slots[2] = &desc->normal_tex;
    slots[3] = &desc->occlusion_tex;
    slots[4] = &desc->emissive_tex;

    for (s = 0u; s < 5u; ++s) {
        if (slots[s]->uv_set > 1u) {
            return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_material: uv_set must be 0 or 1");
        }
        if (slots[s]->texture.id != 0u) {
            LnvGpuTextureDesc td;
            memset(&td, 0, sizeof(td));
            td.size = (uint32_t)sizeof(td);
            r = lnv_gpu_texture_desc(r3d->device, slots[s]->texture, &td);
            if (r != LNV_OK) return r;
            if ((td.usage & LNV_GPU_TEXTURE_SAMPLED) == 0u || td.dimension != LNV_GPU_TEXTURE_DIMENSION_2D) {
                return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                        "lnv_r3d_material: texture slot %u must be a 2D SAMPLED texture", s);
            }
        }
    }

    memset(m, 0, sizeof(*m));
    m->kind = desc->kind;
    m->alpha_mode = desc->alpha_mode;
    m->double_sided = desc->double_sided;
    m->cast_shadows = desc->cast_shadows;
    m->receive_shadows = desc->receive_shadows;
    r3d_copy_debug_name_(m->debug_name, desc->debug_name, "r3d-material");

    for (s = 0u; s < 5u; ++s) {
        m->textures[s] = slots[s]->texture;
        m->samplers[s] = slots[s]->sampler;
        r3d_fill_uv_xform_(&slots[s]->transform, &m->ubo.uv_xform[s * 8u]);
    }

    m->ubo.base_color[0] = desc->base_color_factor.r;
    m->ubo.base_color[1] = desc->base_color_factor.g;
    m->ubo.base_color[2] = desc->base_color_factor.b;
    m->ubo.base_color[3] = desc->base_color_factor.a;

    m->ubo.mr_params[0] = lnv_clampf(desc->metallic_factor, 0.0f, 1.0f);
    m->ubo.mr_params[1] = lnv_clampf(desc->roughness_factor, 0.045f, 1.0f);
    m->ubo.mr_params[2] = desc->normal_scale;
    m->ubo.mr_params[3] = lnv_clampf(desc->occlusion_strength, 0.0f, 1.0f);

    m->ubo.emissive_alpha[0] = desc->emissive_factor.x;
    m->ubo.emissive_alpha[1] = desc->emissive_factor.y;
    m->ubo.emissive_alpha[2] = desc->emissive_factor.z;
    m->ubo.emissive_alpha[3] = lnv_clampf(desc->alpha_cutoff, 0.0f, 1.0f);

    m->ubo.flags[0] = (float)desc->kind;
    m->ubo.flags[1] = (float)desc->alpha_mode;
    m->ubo.flags[2] = (desc->normal_tex.texture.id != 0u) ? 1.0f : 0.0f;
    m->ubo.flags[3] = desc->double_sided ? 1.0f : 0.0f;

    m->ubo.uv_select0[0] = (float)slots[0]->uv_set;
    m->ubo.uv_select0[1] = (float)slots[1]->uv_set;
    m->ubo.uv_select0[2] = (float)slots[2]->uv_set;
    m->ubo.uv_select0[3] = (float)slots[3]->uv_set;
    m->ubo.uv_select1[0] = (float)slots[4]->uv_set;
    m->ubo.uv_select1[1] = desc->receive_shadows ? 1.0f : 0.0f;
    return LNV_OK;
}

LnvResult lnv_r3d_material_create(LnvRender3D *r3d, const LnvR3dMaterialDesc *desc, LnvR3dMaterial *out_mat)
{
    uint64_t handle = 0u;
    void *payload = NULL;
    LnvR3dMaterial_ *m;
    LnvResult r;

    if (out_mat != NULL) out_mat->id = 0u;
    if (r3d == NULL || out_mat == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(r3d->ctx);
    if (r != LNV_OK) return r;

    r = lnv_handle_table_create(&r3d->materials, &handle, &payload);
    if (r != LNV_OK) return r;
    m = (LnvR3dMaterial_ *)payload;

    r = r3d_material_fill_(r3d, desc, m);
    if (r != LNV_OK) {
        (void)lnv_handle_table_release(&r3d->materials, handle);
        return r;
    }
    out_mat->id = handle;
    return LNV_OK;
}

LnvResult lnv_r3d_material_update(LnvRender3D *r3d, LnvR3dMaterial mat, const LnvR3dMaterialDesc *desc)
{
    LnvR3dMaterial_ *m;
    LnvR3dMaterial_ tmp;
    LnvResult r;
    if (r3d == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(r3d->ctx);
    if (r != LNV_OK) return r;
    m = (LnvR3dMaterial_ *)lnv_handle_table_get(&r3d->materials, mat.id);
    if (m == NULL) return lnv_context_fail(r3d->ctx, LNV_ERR_STALE_HANDLE, "lnv_r3d_material_update: stale material handle");
    r = r3d_material_fill_(r3d, desc, &tmp);
    if (r != LNV_OK) return r;
    *m = tmp;
    lnv_watch_tell_(r3d->watching);
    return LNV_OK;
}

void lnv_r3d_material_destroy(LnvRender3D *r3d, LnvR3dMaterial mat)
{
    if (r3d == NULL || mat.id == 0u) return;
    if (lnv_context_check_thread(r3d->ctx) != LNV_OK) return;
    if (lnv_handle_table_release(&r3d->materials, mat.id) == LNV_OK) lnv_watch_tell_(r3d->watching);
}
