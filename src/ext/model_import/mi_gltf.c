/*
 * Lunivect Ext::ModelImport - glTF 2.0 (.gltf/.glb) importer built on cgltf v1.15.
 * Two-stage design: Stage 1 (CPU decode to MiGltfDecoded_, exercised in full by fuzz_gltf)
 * and Stage 2 (GPU/Scene3D creation with atomic rollback).
 * SPDX-License-Identifier: MIT
 */
#include "mi_internal.h"

#define CGLTF_IMPLEMENTATION
#include "cgltf.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct MiCgltfFileCtx_ {
    LnvMiBudget_ *budget;
    const LnvFileSystem *fs;
    const char *base_dir;
    bool allow_external;
    uint64_t max_file_bytes;
} MiCgltfFileCtx_;

typedef struct MiCgltfHeader_ {
    size_t req_size;
    size_t pad;
} MiCgltfHeader_;

static void *mi_cgltf_alloc_(void *user, cgltf_size size)
{
    LnvMiBudget_ *b = (LnvMiBudget_ *)user;
    size_t total = 0u;
    MiCgltfHeader_ *hdr;
    if (b == NULL || size == 0u) return NULL;
    if (lnv_add_overflow_size((size_t)size, sizeof(MiCgltfHeader_), &total)) {
        b->exceeded = true;
        return NULL;
    }
    /* Allocate at 16-byte alignment; MiCgltfHeader_ is 2*sizeof(size_t) (8B on 32-bit, 16B on 64-bit),
     * so returned base64/external buffers are always at least 8-byte aligned (>= 4B for cgltf reads). */
    hdr = (MiCgltfHeader_ *)lnv_alloc(&b->iface, total, 16u);
    if (hdr == NULL) return NULL;
    hdr->req_size = (size_t)size;
    hdr->pad = 0u;
    return (void *)(hdr + 1);
}

static void mi_cgltf_free_(void *user, void *ptr)
{
    LnvMiBudget_ *b = (LnvMiBudget_ *)user;
    MiCgltfHeader_ *hdr;
    size_t total;
    if (ptr == NULL || b == NULL) return;
    hdr = ((MiCgltfHeader_ *)ptr) - 1;
    total = hdr->req_size + sizeof(MiCgltfHeader_);
    lnv_free(&b->iface, hdr, total, 16u);
}

static cgltf_result mi_cgltf_file_read_(const struct cgltf_memory_options *memory_options,
                                         const struct cgltf_file_options *file_options,
                                         const char *path,
                                         cgltf_size *size,
                                         void **data)
{
    MiCgltfFileCtx_ *fc = (MiCgltfFileCtx_ *)(file_options != NULL ? file_options->user_data : NULL);
    char norm[1024];
    void *buf = NULL;
    size_t sz = 0u;
    uint64_t ext_rem, budget_rem, max_read;
    LnvResult r;
    if (fc == NULL || fc->budget == NULL || !fc->allow_external || fc->fs == NULL ||
        path == NULL || size == NULL || data == NULL) {
        return cgltf_result_file_not_found;
    }
    /* cgltf already percent-decoded buffer.uri before calling file_options->read. */
    if (lnv_mi_sanitize_rel_path_(fc->base_dir, path, norm, sizeof(norm)) != LNV_OK) {
        return cgltf_result_file_not_found;
    }
    if (fc->budget->ext_read_bytes >= fc->budget->ext_budget_bytes ||
        fc->budget->live_bytes >= fc->budget->budget_bytes) {
        fc->budget->exceeded = true;
        return cgltf_result_out_of_memory;
    }
    ext_rem = fc->budget->ext_budget_bytes - fc->budget->ext_read_bytes;
    budget_rem = fc->budget->budget_bytes - fc->budget->live_bytes;
    max_read = ext_rem < fc->max_file_bytes ? ext_rem : fc->max_file_bytes;
    if (budget_rem < max_read) max_read = budget_rem;
    /* Read scratch buffer via inner allocator so the temporary copy into wrapped does not double-charge. */
    r = lnv_mi_read_sandbox_file_(fc->fs, norm, max_read, fc->budget->inner, &buf, &sz);
    if (r != LNV_OK) {
        if (r == LNV_ERR_LIMIT_EXCEEDED) {
            fc->budget->exceeded = true;
            return cgltf_result_out_of_memory;
        }
        return (r == LNV_ERR_OUT_OF_MEMORY) ?
            cgltf_result_out_of_memory : cgltf_result_file_not_found;
    }
    /* cgltf passes declared buffer.byteLength in *size (0 if unknown) and discards the written-back
     * length; short external files must fail here to prevent heap OOB reads on accessor access. */
    if (*size != 0u && (cgltf_size)sz < *size) {
        if (buf != NULL) lnv_free(fc->budget->inner, buf, sz, 16u);
        return cgltf_result_data_too_short;
    }
    {
        size_t alloc_sz = (*size != 0u) ? (size_t)(*size) : (sz > 0u ? sz : 1u);
        void *wrapped = mi_cgltf_alloc_(memory_options->user_data, alloc_sz);
        if (wrapped == NULL) {
            if (buf != NULL) lnv_free(fc->budget->inner, buf, sz, 16u);
            return cgltf_result_out_of_memory;
        }
        if (buf != NULL) memcpy(wrapped, buf, alloc_sz);
        else memset(wrapped, 0, alloc_sz);   /* an empty file for a buffer without a length: one byte that nothing reads */
        if (buf != NULL) lnv_free(fc->budget->inner, buf, sz, 16u);
        fc->budget->ext_read_bytes += (uint64_t)alloc_sz;
        *size = alloc_sz;
        *data = wrapped;
    }
    return cgltf_result_success;
}

static void mi_cgltf_file_release_(const struct cgltf_memory_options *memory_options,
                                   const struct cgltf_file_options *file_options,
                                   void *data)
{
    (void)file_options;
    mi_cgltf_free_(memory_options->user_data, data);
}

static LnvResult mi_cgltf_res_to_lnv_(cgltf_result cr)
{
    switch (cr) {
    case cgltf_result_success:          return LNV_OK;
    case cgltf_result_out_of_memory:    return LNV_ERR_OUT_OF_MEMORY;
    case cgltf_result_file_not_found:   return LNV_ERR_NOT_FOUND;
    case cgltf_result_io_error:         return LNV_ERR_IO;
    case cgltf_result_invalid_gltf:
    case cgltf_result_invalid_json:
    case cgltf_result_data_too_short:
    default:                            return LNV_ERR_INVALID_DATA;
    }
}

static bool mi_gltf_ext_supported_(const char *ext)
{
    if (ext == NULL) return false;
    return strcmp(ext, "KHR_materials_unlit") == 0 ||
           strcmp(ext, "KHR_texture_transform") == 0 ||
           strcmp(ext, "KHR_lights_punctual") == 0;
}

static size_t mi_gltf_comp_size_(cgltf_component_type ct)
{
    switch (ct) {
    case cgltf_component_type_r_8:
    case cgltf_component_type_r_8u:  return 1u;
    case cgltf_component_type_r_16:
    case cgltf_component_type_r_16u: return 2u;
    case cgltf_component_type_r_32u:
    case cgltf_component_type_r_32f: return 4u;
    default:                         return 0u;
    }
}

static size_t mi_gltf_type_components_(cgltf_type t)
{
    switch (t) {
    case cgltf_type_scalar: return 1u;
    case cgltf_type_vec2:   return 2u;
    case cgltf_type_vec3:   return 3u;
    case cgltf_type_vec4:   return 4u;
    case cgltf_type_mat2:   return 4u;
    case cgltf_type_mat3:   return 9u;
    case cgltf_type_mat4:   return 16u;
    default:                return 0u;
    }
}

/* Overflow-safe validation of ALL bufferViews, accessors, and sparse sub-views (32#1, 32#2).
 * Must run both before cgltf_load_buffers (preventing stride wrap before loading) and after
 * cgltf_load_buffers (verifying loaded sparse indices against accessor->count). */
static LnvResult mi_gltf_validate_views_and_accessors_(const cgltf_data *data)
{
    cgltf_size i;
    if (data == NULL) return LNV_ERR_INVALID_DATA;

    for (i = 0u; i < data->buffer_views_count; ++i) {
        const cgltf_buffer_view *bv = &data->buffer_views[i];
        size_t end = 0u;
        if (bv->buffer == NULL) return LNV_ERR_INVALID_DATA;
        if ((uint64_t)bv->offset > (uint64_t)SIZE_MAX ||
            (uint64_t)bv->size > (uint64_t)SIZE_MAX ||
            (uint64_t)bv->stride > (uint64_t)SIZE_MAX) {
            return LNV_ERR_INVALID_DATA;
        }
        if (lnv_add_overflow_size((size_t)bv->offset, (size_t)bv->size, &end) ||
            (uint64_t)end > (uint64_t)bv->buffer->size) {
            return LNV_ERR_INVALID_DATA;
        }
        if (bv->buffer->data != NULL && ((uintptr_t)bv->buffer->data & 3u) != 0u) {
            return LNV_ERR_INVALID_DATA;
        }
    }

    for (i = 0u; i < data->accessors_count; ++i) {
        const cgltf_accessor *acc = &data->accessors[i];
        size_t comp_sz = mi_gltf_comp_size_(acc->component_type);
        size_t num_comp = mi_gltf_type_components_(acc->type);
        size_t elem_sz = 0u;
        if (comp_sz == 0u || num_comp == 0u || lnv_mul_overflow_size(comp_sz, num_comp, &elem_sz)) {
            return LNV_ERR_INVALID_DATA;
        }
        if ((uint64_t)acc->count > (uint64_t)SIZE_MAX ||
            (uint64_t)acc->offset > (uint64_t)SIZE_MAX ||
            (uint64_t)acc->stride > (uint64_t)SIZE_MAX) {
            return LNV_ERR_INVALID_DATA;
        }
        if (acc->buffer_view != NULL) {
            size_t total_off = 0u;
            if ((uint64_t)acc->stride < (uint64_t)elem_sz) return LNV_ERR_INVALID_DATA;
            if ((uint64_t)acc->offset > (uint64_t)acc->buffer_view->size) return LNV_ERR_INVALID_DATA;
            if (lnv_add_overflow_size((size_t)acc->buffer_view->offset, (size_t)acc->offset, &total_off) ||
                (total_off % comp_sz) != 0u ||
                ((size_t)acc->stride % comp_sz) != 0u) {
                return LNV_ERR_INVALID_DATA;
            }
            if (acc->buffer_view->buffer->data != NULL &&
                (((uintptr_t)acc->buffer_view->buffer->data & (uintptr_t)(comp_sz - 1u)) != 0u)) {
                return LNV_ERR_INVALID_DATA;
            }
            if (acc->count > 0u) {
                size_t span = 0u, end = 0u;
                if (lnv_mul_overflow_size((size_t)acc->stride, (size_t)(acc->count - 1u), &span) ||
                    lnv_add_overflow_size((size_t)acc->offset, span, &end) ||
                    lnv_add_overflow_size(end, elem_sz, &end) ||
                    (uint64_t)end > (uint64_t)acc->buffer_view->size) {
                    return LNV_ERR_INVALID_DATA;
                }
            }
        }
        if (acc->is_sparse) {
            const cgltf_accessor_sparse *sp = &acc->sparse;
            if ((uint64_t)sp->count > (uint64_t)acc->count) return LNV_ERR_INVALID_DATA;
            if (sp->count > 0u) {
                size_t idx_comp_sz = mi_gltf_comp_size_(sp->indices_component_type);
                size_t idx_total_off = 0u, val_total_off = 0u;
                size_t idx_span = 0u, idx_end = 0u;
                size_t val_packed = 0u, val_end = 0u;
                size_t val_stride_span = 0u, val_stride_end = 0u;
                if (sp->indices_buffer_view == NULL || sp->values_buffer_view == NULL ||
                    sp->indices_buffer_view->buffer == NULL || sp->values_buffer_view->buffer == NULL) {
                    return LNV_ERR_INVALID_DATA;
                }
                if (sp->indices_component_type != cgltf_component_type_r_8u &&
                    sp->indices_component_type != cgltf_component_type_r_16u &&
                    sp->indices_component_type != cgltf_component_type_r_32u) {
                    return LNV_ERR_INVALID_DATA;
                }
                if ((uint64_t)sp->indices_byte_offset > (uint64_t)SIZE_MAX ||
                    (uint64_t)sp->values_byte_offset > (uint64_t)SIZE_MAX ||
                    (uint64_t)sp->count > (uint64_t)SIZE_MAX) {
                    return LNV_ERR_INVALID_DATA;
                }
                if (lnv_add_overflow_size((size_t)sp->indices_buffer_view->offset,
                                          (size_t)sp->indices_byte_offset, &idx_total_off) ||
                    (idx_total_off % idx_comp_sz) != 0u ||
                    lnv_add_overflow_size((size_t)sp->values_buffer_view->offset,
                                          (size_t)sp->values_byte_offset, &val_total_off) ||
                    (val_total_off % comp_sz) != 0u ||
                    ((size_t)acc->stride % comp_sz) != 0u) {
                    return LNV_ERR_INVALID_DATA;
                }
                if ((sp->indices_buffer_view->buffer->data != NULL &&
                     (((uintptr_t)sp->indices_buffer_view->buffer->data & (uintptr_t)(idx_comp_sz - 1u)) != 0u)) ||
                    (sp->values_buffer_view->buffer->data != NULL &&
                     (((uintptr_t)sp->values_buffer_view->buffer->data & (uintptr_t)(comp_sz - 1u)) != 0u))) {
                    return LNV_ERR_INVALID_DATA;
                }
                if (lnv_mul_overflow_size(idx_comp_sz, (size_t)sp->count, &idx_span) ||
                    lnv_add_overflow_size((size_t)sp->indices_byte_offset, idx_span, &idx_end) ||
                    (uint64_t)idx_end > (uint64_t)sp->indices_buffer_view->size) {
                    return LNV_ERR_INVALID_DATA;
                }
                /* Check both packed element_size * count (cgltf_validate) AND acc->stride * (count - 1) + elem_sz
                 * (used by cgltf_accessor_unpack_floats). */
                if ((uint64_t)acc->stride < (uint64_t)elem_sz) return LNV_ERR_INVALID_DATA;
                if (lnv_mul_overflow_size(elem_sz, (size_t)sp->count, &val_packed) ||
                    lnv_add_overflow_size((size_t)sp->values_byte_offset, val_packed, &val_end) ||
                    (uint64_t)val_end > (uint64_t)sp->values_buffer_view->size) {
                    return LNV_ERR_INVALID_DATA;
                }
                if (lnv_mul_overflow_size((size_t)acc->stride, (size_t)(sp->count - 1u), &val_stride_span) ||
                    lnv_add_overflow_size((size_t)sp->values_byte_offset, val_stride_span, &val_stride_end) ||
                    lnv_add_overflow_size(val_stride_end, elem_sz, &val_stride_end) ||
                    (uint64_t)val_stride_end > (uint64_t)sp->values_buffer_view->size) {
                    return LNV_ERR_INVALID_DATA;
                }
                /* If buffer data is already loaded, explicitly validate every sparse index < acc->count. */
                if (sp->indices_buffer_view->buffer->data != NULL) {
                    const uint8_t *idx_ptr = (const uint8_t *)sp->indices_buffer_view->buffer->data +
                                             sp->indices_buffer_view->offset + sp->indices_byte_offset;
                    cgltf_size si;
                    for (si = 0u; si < sp->count; ++si) {
                        uint64_t widx = 0u;
                        if (idx_comp_sz == 1u) {
                            widx = (uint64_t)idx_ptr[si];
                        } else if (idx_comp_sz == 2u) {
                            uint16_t v16 = 0u;
                            memcpy(&v16, idx_ptr + si * 2u, 2u);
                            widx = (uint64_t)v16;
                        } else {
                            uint32_t v32 = 0u;
                            memcpy(&v32, idx_ptr + si * 4u, 4u);
                            widx = (uint64_t)v32;
                        }
                        if (widx >= (uint64_t)acc->count) return LNV_ERR_INVALID_DATA;
                    }
                }
            }
        }
    }
    return LNV_OK;
}

/* Read `elem_count` elements (up to `comps` floats per element) from `acc`, handling sparse
 * accessors safely via cgltf_accessor_unpack_floats into a budgeted buffer so sparse writer_index
 * can never exceed `elem_count`. */
static LnvResult mi_gltf_read_floats_(LnvMiBudget_ *budget, const cgltf_accessor *acc,
                                      cgltf_size start_elem, cgltf_size elem_count,
                                      float *out_buf, size_t out_comps)
{
    size_t acc_comps;
    cgltf_size k;
    if (acc == NULL || out_buf == NULL || out_comps == 0u) return LNV_ERR_INVALID_DATA;
    acc_comps = mi_gltf_type_components_(acc->type);
    if (acc_comps == 0u || out_comps > acc_comps) return LNV_ERR_INVALID_DATA;
    if ((uint64_t)start_elem > (uint64_t)acc->count ||
        (uint64_t)elem_count > (uint64_t)(acc->count - start_elem)) {
        return LNV_ERR_INVALID_DATA;
    }
    if (elem_count == 0u) return LNV_OK;

    if (!acc->is_sparse) {
        for (k = 0u; k < elem_count; ++k) {
            if (!cgltf_accessor_read_float(acc, start_elem + k, out_buf + k * out_comps, out_comps)) {
                return LNV_ERR_INVALID_DATA;
            }
        }
        return LNV_OK;
    }

    {
        size_t full_floats = 0u, full_bytes = 0u;
        float *tmp = NULL;
        cgltf_size got;
        if (lnv_mul_overflow_size((size_t)acc->count, acc_comps, &full_floats) ||
            lnv_mul_overflow_size(full_floats, sizeof(float), &full_bytes)) {
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        if (start_elem == 0u && elem_count == acc->count && out_comps == acc_comps) {
            got = cgltf_accessor_unpack_floats(acc, out_buf, full_floats);
            return (got == (cgltf_size)full_floats) ? LNV_OK : LNV_ERR_INVALID_DATA;
        }
        tmp = (float *)lnv_alloc(&budget->iface, full_bytes, 4u);
        if (tmp == NULL) return lnv_mi_budget_oom_err_(budget);
        got = cgltf_accessor_unpack_floats(acc, tmp, full_floats);
        if (got != (cgltf_size)full_floats) {
            lnv_free(&budget->iface, tmp, full_bytes, 4u);
            return LNV_ERR_INVALID_DATA;
        }
        for (k = 0u; k < elem_count; ++k) {
            memcpy(out_buf + k * out_comps, tmp + (start_elem + k) * acc_comps, out_comps * sizeof(float));
        }
        lnv_free(&budget->iface, tmp, full_bytes, 4u);
        return LNV_OK;
    }
}

static LnvResult mi_gltf_check_limits_(const cgltf_data *data, const LnvMiResolvedOpts_ *opts)
{
    uint64_t total_verts = 0u, total_indices = 0u;
    cgltf_size i, j;

    if (data == NULL) return LNV_ERR_INVALID_DATA;
    for (i = 0u; i < data->extensions_required_count; ++i) {
        if (!mi_gltf_ext_supported_(data->extensions_required[i])) {
            return LNV_ERR_UNSUPPORTED;
        }
    }
    if (data->nodes_count > opts->max_nodes) return LNV_ERR_LIMIT_EXCEEDED;
    if (data->meshes_count > opts->max_meshes) return LNV_ERR_LIMIT_EXCEEDED;
    if (data->materials_count > opts->max_materials) return LNV_ERR_LIMIT_EXCEEDED;
    if (data->textures_count > opts->max_textures || data->images_count > opts->max_textures) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    if (data->skins_count > LNV_MI_MAX_SKINS_) return LNV_ERR_LIMIT_EXCEEDED;
    if (data->animations_count > LNV_MI_MAX_CLIPS_) return LNV_ERR_LIMIT_EXCEEDED;

    for (i = 0u; i < data->nodes_count; ++i) {
        const cgltf_node *cur = &data->nodes[i];
        uint32_t depth = 1u;
        while (cur->parent != NULL) {
            cur = cur->parent;
            depth++;
            if (depth > opts->max_nodes + 1u) return LNV_ERR_INVALID_DATA;
            if (depth > opts->max_depth) return LNV_ERR_LIMIT_EXCEEDED;
        }
    }

    for (i = 0u; i < data->meshes_count; ++i) {
        const cgltf_mesh *m = &data->meshes[i];
        if (m->primitives_count > LNV_MI_MAX_PRIMITIVES_) return LNV_ERR_LIMIT_EXCEEDED;
        for (j = 0u; j < m->primitives_count; ++j) {
            const cgltf_primitive *p = &m->primitives[j];
            cgltf_size a;
            uint64_t vcnt = 0u, icnt = 0u;
            if (p->targets_count > LNV_MI_MAX_MORPHS_) return LNV_ERR_LIMIT_EXCEEDED;
            for (a = 0u; a < p->attributes_count; ++a) {
                if (p->attributes[a].type == cgltf_attribute_type_position && p->attributes[a].data != NULL) {
                    vcnt = (uint64_t)p->attributes[a].data->count;
                    break;
                }
            }
            icnt = (p->indices != NULL) ? (uint64_t)p->indices->count : vcnt;
            if (vcnt > (uint64_t)opts->max_vertices || total_verts > (uint64_t)opts->max_vertices - vcnt) {
                return LNV_ERR_LIMIT_EXCEEDED;
            }
            if (icnt > (uint64_t)opts->max_indices || total_indices > (uint64_t)opts->max_indices - icnt) {
                return LNV_ERR_LIMIT_EXCEEDED;
            }
            total_verts += vcnt;
            total_indices += icnt;
        }
    }

    for (i = 0u; i < data->skins_count; ++i) {
        if (data->skins[i].joints_count > LNV_MI_MAX_JOINTS_) return LNV_ERR_LIMIT_EXCEEDED;
    }
    for (i = 0u; i < data->animations_count; ++i) {
        if (data->animations[i].channels_count > LNV_MI_MAX_CHANNELS_) return LNV_ERR_LIMIT_EXCEEDED;
    }
    return LNV_OK;
}

static size_t mi_gltf_idx_(const void *base, const void *elem, size_t stride)
{
    return (size_t)(((const uint8_t *)elem - (const uint8_t *)base) / stride);
}

static LnvR3dUvTransform mi_gltf_tex_xform_(const cgltf_texture_view *tv)
{
    LnvR3dUvTransform xt;
    memset(&xt, 0, sizeof(xt));
    xt.scale = lnv_vec2(1.0f, 1.0f);
    if (tv != NULL && tv->has_transform) {
        xt.offset = lnv_vec2(tv->transform.offset[0], tv->transform.offset[1]);
        xt.scale = lnv_vec2(tv->transform.scale[0], tv->transform.scale[1]);
        xt.rotation = tv->transform.rotation;
    }
    return xt;
}

static void mi_gltf_decompose_mat4_(const float m[16], LnvS3dTransform *out_trs)
{
    LnvVec3 c0 = lnv_vec3(m[0], m[1], m[2]);
    LnvVec3 c1 = lnv_vec3(m[4], m[5], m[6]);
    LnvVec3 c2 = lnv_vec3(m[8], m[9], m[10]);
    float sx = sqrtf(lnv_vec3_dot(c0, c0));
    float sy = sqrtf(lnv_vec3_dot(c1, c1));
    float sz = sqrtf(lnv_vec3_dot(c2, c2));
    float r00, r01, r02, r10, r11, r12, r20, r21, r22, tr;
    *out_trs = lnv_s3d_transform_init();
    out_trs->translation = lnv_vec3(m[12], m[13], m[14]);
    out_trs->scale = lnv_vec3(sx > 1e-6f ? sx : 1.0f, sy > 1e-6f ? sy : 1.0f, sz > 1e-6f ? sz : 1.0f);
    r00 = sx > 1e-6f ? m[0] / sx : 1.0f; r10 = sx > 1e-6f ? m[1] / sx : 0.0f; r20 = sx > 1e-6f ? m[2] / sx : 0.0f;
    r01 = sy > 1e-6f ? m[4] / sy : 0.0f; r11 = sy > 1e-6f ? m[5] / sy : 1.0f; r21 = sy > 1e-6f ? m[6] / sy : 0.0f;
    r02 = sz > 1e-6f ? m[8] / sz : 0.0f; r12 = sz > 1e-6f ? m[9] / sz : 0.0f; r22 = sz > 1e-6f ? m[10] / sz : 1.0f;
    tr = r00 + r11 + r22;
    if (tr > 0.0f) {
        float s = sqrtf(tr + 1.0f) * 2.0f;
        out_trs->rotation.w = 0.25f * s;
        out_trs->rotation.x = (r21 - r12) / s;
        out_trs->rotation.y = (r02 - r20) / s;
        out_trs->rotation.z = (r10 - r01) / s;
    } else if (r00 > r11 && r00 > r22) {
        float s = sqrtf(1.0f + r00 - r11 - r22) * 2.0f;
        out_trs->rotation.w = (r21 - r12) / s;
        out_trs->rotation.x = 0.25f * s;
        out_trs->rotation.y = (r01 + r10) / s;
        out_trs->rotation.z = (r02 + r20) / s;
    } else if (r11 > r22) {
        float s = sqrtf(1.0f + r11 - r00 - r22) * 2.0f;
        out_trs->rotation.w = (r02 - r20) / s;
        out_trs->rotation.x = (r01 + r10) / s;
        out_trs->rotation.y = 0.25f * s;
        out_trs->rotation.z = (r12 + r21) / s;
    } else {
        float s = sqrtf(1.0f + r22 - r00 - r11) * 2.0f;
        out_trs->rotation.w = (r10 - r01) / s;
        out_trs->rotation.x = (r02 + r20) / s;
        out_trs->rotation.y = (r12 + r21) / s;
        out_trs->rotation.z = 0.25f * s;
    }
}

/* ---- Stage 1 intermediate CPU structures (shared by full import and fuzz_gltf) ---------------- */

typedef struct MiGltfDecImage_ {
    uint8_t *bytes;
    size_t size;
} MiGltfDecImage_;

typedef struct MiGltfDecMat_ {
    LnvR3dMaterialKind kind;
    LnvR3dAlphaMode alpha_mode;
    float alpha_cutoff;
    bool double_sided;
    LnvColor base_color_factor;
    float metallic_factor;
    float roughness_factor;
    LnvVec3 emissive_factor;
    float normal_scale;
    int32_t base_color_img;
    LnvR3dUvTransform base_color_xform;
    int32_t normal_img;
    LnvR3dUvTransform normal_xform;
} MiGltfDecMat_;

typedef struct MiGltfDecMesh_ {
    uint32_t total_v;
    uint32_t total_i;
    uint32_t sub_cnt;
    uint32_t max_morphs;
    LnvVec3 *pos;
    LnvVec3 *nrm;
    LnvVec4 *tan;
    LnvVec2 *uv0;
    LnvVec2 *uv1;
    uint16_t *joints;
    float *weights;
    uint32_t *indices;
    LnvR3dSubmesh *subs;
    int32_t *sub_mat_idx;
    LnvVec3 *morph_pos[LNV_MI_MAX_MORPHS_];
} MiGltfDecMesh_;

typedef struct MiGltfDecNode_ {
    const char *name;
    char *owned_name;
    int32_t parent_idx;
    LnvS3dTransform trs;
    int32_t mesh_idx;
    int32_t skin_idx;
    bool has_cam;
    LnvR3dCamera cam;
    bool has_light;
    LnvR3dLight light;
} MiGltfDecNode_;

typedef struct MiGltfDecSkin_ {
    uint32_t joint_count;
    int32_t joint_node_idx[LNV_MI_MAX_JOINTS_];
    LnvMat4 ibms[LNV_MI_MAX_JOINTS_];
    int32_t skeleton_node_idx;
} MiGltfDecSkin_;

typedef struct MiGltfDecChan_ {
    int32_t target_node_idx;
    LnvS3dAnimPath path;
    LnvS3dAnimInterp interp;
    float *times;
    float *values;
    size_t times_bytes;
    size_t values_bytes;
    uint32_t keyframe_count;
    uint32_t morph_count;
    uint32_t comp;
    uint32_t mult;
} MiGltfDecChan_;

typedef struct MiGltfDecClip_ {
    char *owned_name;
    MiGltfDecChan_ *channels;
    uint32_t channel_count;
    uint32_t channel_cap;
} MiGltfDecClip_;

typedef struct MiGltfDecoded_ {
    const LnvAllocator *alloc;
    MiGltfDecImage_ *images;
    uint32_t image_count;
    MiGltfDecMat_ *materials;
    uint32_t material_count;
    MiGltfDecMesh_ *meshes;
    uint32_t mesh_count;
    MiGltfDecNode_ *nodes;
    uint32_t node_count;
    MiGltfDecSkin_ *skins;
    uint32_t skin_count;
    MiGltfDecClip_ *clips;
    uint32_t clip_count;
} MiGltfDecoded_;

static void mi_gltf_decoded_destroy_(MiGltfDecoded_ *d)
{
    uint32_t i, j;
    const LnvAllocator *a;
    if (d == NULL || d->alloc == NULL) return;
    a = d->alloc;
    for (i = 0u; i < d->clip_count; ++i) {
        MiGltfDecClip_ *cl = &d->clips[i];
        for (j = 0u; j < cl->channel_count; ++j) {
            MiGltfDecChan_ *ch = &cl->channels[j];
            if (ch->times) lnv_free(a, ch->times, ch->times_bytes, 4u);
            if (ch->values) lnv_free(a, ch->values, ch->values_bytes, 4u);
        }
        if (cl->channels) {
            lnv_free(a, cl->channels, (size_t)cl->channel_cap * sizeof(MiGltfDecChan_), LNV_ALIGNOF(MiGltfDecChan_));
        }
        if (cl->owned_name) lnv_free(a, cl->owned_name, strlen(cl->owned_name) + 1u, 1u);
    }
    if (d->clips) lnv_free(a, d->clips, (size_t)d->clip_count * sizeof(MiGltfDecClip_), LNV_ALIGNOF(MiGltfDecClip_));
    if (d->skins) lnv_free(a, d->skins, (size_t)d->skin_count * sizeof(MiGltfDecSkin_), LNV_ALIGNOF(MiGltfDecSkin_));
    for (i = 0u; i < d->node_count; ++i) {
        if (d->nodes[i].owned_name) lnv_free(a, d->nodes[i].owned_name, strlen(d->nodes[i].owned_name) + 1u, 1u);
    }
    if (d->nodes) lnv_free(a, d->nodes, (size_t)d->node_count * sizeof(MiGltfDecNode_), LNV_ALIGNOF(MiGltfDecNode_));
    for (i = 0u; i < d->mesh_count; ++i) {
        MiGltfDecMesh_ *m = &d->meshes[i];
        for (j = 0u; j < m->max_morphs; ++j) {
            if (m->morph_pos[j]) lnv_free(a, m->morph_pos[j], (size_t)m->total_v * sizeof(LnvVec3), LNV_ALIGNOF(LnvVec3));
        }
        if (m->sub_mat_idx) lnv_free(a, m->sub_mat_idx, (size_t)m->sub_cnt * sizeof(int32_t), 4u);
        if (m->subs) lnv_free(a, m->subs, (size_t)m->sub_cnt * sizeof(LnvR3dSubmesh), LNV_ALIGNOF(LnvR3dSubmesh));
        if (m->indices) lnv_free(a, m->indices, (size_t)m->total_i * sizeof(uint32_t), 4u);
        if (m->weights) lnv_free(a, m->weights, (size_t)m->total_v * 4u * sizeof(float), 4u);
        if (m->joints) lnv_free(a, m->joints, (size_t)m->total_v * 4u * sizeof(uint16_t), 4u);
        if (m->tan) lnv_free(a, m->tan, (size_t)m->total_v * sizeof(LnvVec4), LNV_ALIGNOF(LnvVec4));
        if (m->uv1) lnv_free(a, m->uv1, (size_t)m->total_v * sizeof(LnvVec2), LNV_ALIGNOF(LnvVec2));
        if (m->uv0) lnv_free(a, m->uv0, (size_t)m->total_v * sizeof(LnvVec2), LNV_ALIGNOF(LnvVec2));
        if (m->nrm) lnv_free(a, m->nrm, (size_t)m->total_v * sizeof(LnvVec3), LNV_ALIGNOF(LnvVec3));
        if (m->pos) lnv_free(a, m->pos, (size_t)m->total_v * sizeof(LnvVec3), LNV_ALIGNOF(LnvVec3));
    }
    if (d->meshes) lnv_free(a, d->meshes, (size_t)d->mesh_count * sizeof(MiGltfDecMesh_), LNV_ALIGNOF(MiGltfDecMesh_));
    if (d->materials) lnv_free(a, d->materials, (size_t)d->material_count * sizeof(MiGltfDecMat_), LNV_ALIGNOF(MiGltfDecMat_));
    for (i = 0u; i < d->image_count; ++i) {
        if (d->images[i].bytes) lnv_free(a, d->images[i].bytes, d->images[i].size, 16u);
    }
    if (d->images) lnv_free(a, d->images, (size_t)d->image_count * sizeof(MiGltfDecImage_), LNV_ALIGNOF(MiGltfDecImage_));
    memset(d, 0, sizeof(*d));
}

static LnvResult mi_gltf_decode_image_bytes_(LnvMiBudget_ *budget, const LnvMiResolvedOpts_ *opts,
                                             const cgltf_image *img, const LnvFileSystem *ext_fs,
                                             const char *base_dir, MiGltfDecImage_ *out_img)
{
    memset(out_img, 0, sizeof(*out_img));
    if (img == NULL) return LNV_OK;
    if (img->buffer_view != NULL && img->buffer_view->buffer != NULL && img->buffer_view->buffer->data != NULL) {
        size_t sz = (size_t)img->buffer_view->size;
        if (sz == 0u) return LNV_ERR_INVALID_DATA;
        if ((uint64_t)sz > opts->max_file_bytes) return LNV_ERR_LIMIT_EXCEEDED;
        out_img->bytes = (uint8_t *)lnv_alloc(&budget->iface, sz, 16u);
        if (!out_img->bytes) return lnv_mi_budget_oom_err_(budget);
        memcpy(out_img->bytes, (const uint8_t *)img->buffer_view->buffer->data + img->buffer_view->offset, sz);
        out_img->size = sz;
        return LNV_OK;
    }
    if (img->uri != NULL) {
        if (strncmp(img->uri, "data:", 5) == 0) {
            const char *comma = strchr(img->uri, ',');
            const char *b64;
            size_t b64_len, pad = 0u, out_sz;
            void *decoded = NULL;
            cgltf_options tmp_opts;
            cgltf_result cr;
            if (comma == NULL || strstr(img->uri, ";base64,") == NULL) return LNV_ERR_INVALID_DATA;
            b64 = comma + 1;
            b64_len = strlen(b64);
            while (b64_len > 0u && (b64[b64_len - 1u] == '\n' || b64[b64_len - 1u] == '\r' ||
                                    b64[b64_len - 1u] == ' '  || b64[b64_len - 1u] == '\t')) {
                b64_len--;
            }
            if (b64_len < 4u || (b64_len % 4u) != 0u) return LNV_ERR_INVALID_DATA;
            if (b64_len > LNV_MI_MAX_EXT_BYTES_) return LNV_ERR_LIMIT_EXCEEDED;
            if (b64[b64_len - 1u] == '=') pad++;
            if (b64[b64_len - 2u] == '=') pad++;
            if (pad > 2u || (b64_len >= 3u && b64[b64_len - 3u] == '=')) return LNV_ERR_INVALID_DATA;
            out_sz = (b64_len / 4u) * 3u - pad;
            if (out_sz == 0u) return LNV_ERR_INVALID_DATA;
            if ((uint64_t)out_sz > opts->max_file_bytes) return LNV_ERR_LIMIT_EXCEEDED;

            /* Share the caller's unified memory budget (32#7). */
            memset(&tmp_opts, 0, sizeof(tmp_opts));
            tmp_opts.memory.alloc_func = mi_cgltf_alloc_;
            tmp_opts.memory.free_func = mi_cgltf_free_;
            tmp_opts.memory.user_data = budget;
            cr = cgltf_load_buffer_base64(&tmp_opts, out_sz, b64, &decoded);
            if (cr != cgltf_result_success) {
                return (cr == cgltf_result_out_of_memory) ? lnv_mi_budget_oom_err_(budget) : mi_cgltf_res_to_lnv_(cr);
            }
            out_img->bytes = (uint8_t *)lnv_alloc(&budget->iface, out_sz, 16u);
            if (!out_img->bytes) {
                mi_cgltf_free_(budget, decoded);
                return lnv_mi_budget_oom_err_(budget);
            }
            memcpy(out_img->bytes, decoded, out_sz);
            out_img->size = out_sz;
            mi_cgltf_free_(budget, decoded);
            return LNV_OK;
        }
        if (opts->allow_external_files && ext_fs != NULL) {
            char norm[1024];
            void *file_bytes = NULL;
            size_t file_sz = 0u;
            uint64_t ext_rem, max_read;
            LnvResult r = lnv_mi_sanitize_uri_path_(base_dir, img->uri, norm, sizeof(norm));
            if (r != LNV_OK) return r;
            if (budget->ext_read_bytes >= budget->ext_budget_bytes) return LNV_ERR_LIMIT_EXCEEDED;
            ext_rem = budget->ext_budget_bytes - budget->ext_read_bytes;
            max_read = ext_rem < opts->max_file_bytes ? ext_rem : opts->max_file_bytes;
            r = lnv_mi_read_sandbox_file_(ext_fs, norm, max_read, &budget->iface, &file_bytes, &file_sz);
            if (r != LNV_OK) {
                return (r == LNV_ERR_OUT_OF_MEMORY) ? lnv_mi_budget_oom_err_(budget) : r;
            }
            budget->ext_read_bytes += (uint64_t)file_sz;
            out_img->bytes = (uint8_t *)file_bytes;
            out_img->size = file_sz;
            return LNV_OK;
        }
        return LNV_ERR_NOT_FOUND;
    }
    return LNV_OK;
}

static bool mi_gltf_prim_has_normal_map_(const cgltf_data *cdata, const cgltf_primitive *p,
                                         const MiGltfDecMat_ *dec_mats, uint32_t dec_mat_count)
{
    int32_t mat_idx;
    if (cdata == NULL || p == NULL || dec_mats == NULL || p->material == NULL || cdata->materials == NULL) {
        return false;
    }
    mat_idx = (int32_t)mi_gltf_idx_(cdata->materials, p->material, sizeof(cgltf_material));
    if (mat_idx < 0 || (uint32_t)mat_idx >= dec_mat_count) return false;
    return dec_mats[mat_idx].normal_img >= 0;
}

static LnvResult mi_gltf_decode_mesh_(LnvMiBudget_ *budget, const LnvMiResolvedOpts_ *opts,
                                      const cgltf_data *cdata,
                                      const MiGltfDecMat_ *dec_mats, uint32_t dec_mat_count,
                                      const cgltf_mesh *cm, MiGltfDecMesh_ *out_m)
{
    cgltf_size pi;
    uint32_t v_cursor = 0u, i_cursor = 0u, mi;
    bool has_nrm = false, has_tan = false, has_skin = false, need_gen_tan = false;
    size_t v3_bytes = 0u, v2_bytes = 0u, v4_bytes = 0u, i_bytes = 0u;
    size_t sub_bytes = 0u, smi_bytes = 0u, jnt_bytes = 0u, wt_bytes = 0u;
    memset(out_m, 0, sizeof(*out_m));
    out_m->sub_cnt = (uint32_t)cm->primitives_count;
    if (out_m->sub_cnt == 0u) return LNV_ERR_INVALID_DATA;

    for (pi = 0u; pi < cm->primitives_count; ++pi) {
        const cgltf_primitive *p = &cm->primitives[pi];
        cgltf_size a;
        uint32_t vcnt = 0u, icnt;
        bool prim_has_tan = false;
        if (p->targets_count > out_m->max_morphs) out_m->max_morphs = (uint32_t)p->targets_count;
        for (a = 0u; a < p->attributes_count; ++a) {
            if (p->attributes[a].type == cgltf_attribute_type_position && p->attributes[a].data != NULL) {
                vcnt = (uint32_t)p->attributes[a].data->count;
            } else if (p->attributes[a].type == cgltf_attribute_type_normal) {
                has_nrm = true;
            } else if (p->attributes[a].type == cgltf_attribute_type_tangent) {
                has_tan = true;
                prim_has_tan = true;
            } else if (p->attributes[a].type == cgltf_attribute_type_joints) {
                has_skin = true;
            }
        }
        if (vcnt == 0u) return LNV_ERR_INVALID_DATA;
        if (opts->generate_missing_tangents && p->type == cgltf_primitive_type_triangles &&
            !prim_has_tan && mi_gltf_prim_has_normal_map_(cdata, p, dec_mats, dec_mat_count)) {
            need_gen_tan = true;
        }
        icnt = p->indices != NULL ? (uint32_t)p->indices->count : vcnt;
        out_m->total_v += vcnt;
        out_m->total_i += icnt;
    }

    if (lnv_mul_overflow_size((size_t)out_m->total_v, sizeof(LnvVec3), &v3_bytes) ||
        lnv_mul_overflow_size((size_t)out_m->total_v, sizeof(LnvVec2), &v2_bytes) ||
        lnv_mul_overflow_size((size_t)out_m->total_v, sizeof(LnvVec4), &v4_bytes) ||
        lnv_mul_overflow_size((size_t)out_m->total_i, sizeof(uint32_t), &i_bytes) ||
        lnv_mul_overflow_size((size_t)out_m->sub_cnt, sizeof(LnvR3dSubmesh), &sub_bytes) ||
        lnv_mul_overflow_size((size_t)out_m->sub_cnt, sizeof(int32_t), &smi_bytes) ||
        lnv_mul_overflow_size((size_t)out_m->total_v, 4u * sizeof(uint16_t), &jnt_bytes) ||
        lnv_mul_overflow_size((size_t)out_m->total_v, 4u * sizeof(float), &wt_bytes)) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }

    out_m->pos = (LnvVec3 *)lnv_alloc(&budget->iface, v3_bytes, LNV_ALIGNOF(LnvVec3));
    out_m->nrm = (LnvVec3 *)lnv_alloc(&budget->iface, v3_bytes, LNV_ALIGNOF(LnvVec3));
    out_m->uv0 = (LnvVec2 *)lnv_alloc(&budget->iface, v2_bytes, LNV_ALIGNOF(LnvVec2));
    out_m->uv1 = (LnvVec2 *)lnv_alloc(&budget->iface, v2_bytes, LNV_ALIGNOF(LnvVec2));
    out_m->indices = (uint32_t *)lnv_alloc(&budget->iface, i_bytes, 4u);
    out_m->subs = (LnvR3dSubmesh *)lnv_alloc(&budget->iface, sub_bytes, LNV_ALIGNOF(LnvR3dSubmesh));
    out_m->sub_mat_idx = (int32_t *)lnv_alloc(&budget->iface, smi_bytes, 4u);
    if (has_tan || need_gen_tan) {
        out_m->tan = (LnvVec4 *)lnv_alloc(&budget->iface, v4_bytes, LNV_ALIGNOF(LnvVec4));
    }
    if (has_skin) {
        out_m->joints = (uint16_t *)lnv_alloc(&budget->iface, jnt_bytes, 4u);
        out_m->weights = (float *)lnv_alloc(&budget->iface, wt_bytes, 4u);
    }
    if (!out_m->pos || !out_m->nrm || !out_m->uv0 || !out_m->uv1 || !out_m->indices ||
        !out_m->subs || !out_m->sub_mat_idx || ((has_tan || need_gen_tan) && !out_m->tan) ||
        (has_skin && (!out_m->joints || !out_m->weights))) {
        return lnv_mi_budget_oom_err_(budget);
    }
    memset(out_m->nrm, 0, v3_bytes);
    memset(out_m->uv0, 0, v2_bytes);
    memset(out_m->uv1, 0, v2_bytes);
    if (out_m->tan) memset(out_m->tan, 0, v4_bytes);
    if (out_m->joints) memset(out_m->joints, 0, jnt_bytes);
    if (out_m->weights) memset(out_m->weights, 0, wt_bytes);

    for (mi = 0u; mi < out_m->max_morphs; ++mi) {
        out_m->morph_pos[mi] = (LnvVec3 *)lnv_alloc(&budget->iface, v3_bytes, LNV_ALIGNOF(LnvVec3));
        if (!out_m->morph_pos[mi]) return lnv_mi_budget_oom_err_(budget);
        memset(out_m->morph_pos[mi], 0, v3_bytes);
    }

    for (pi = 0u; pi < cm->primitives_count; ++pi) {
        const cgltf_primitive *p = &cm->primitives[pi];
        cgltf_size a, k;
        uint32_t vcnt = 0u, icnt = 0u;
        const cgltf_accessor *acc_pos = NULL, *acc_nrm = NULL, *acc_tan = NULL;
        const cgltf_accessor *acc_uv0 = NULL, *acc_uv1 = NULL, *acc_jnt = NULL, *acc_wt = NULL;
        LnvR3dSubmesh sub;
        memset(&sub, 0, sizeof(sub));

        for (a = 0u; a < p->attributes_count; ++a) {
            const cgltf_attribute *at = &p->attributes[a];
            if (at->type == cgltf_attribute_type_position) acc_pos = at->data;
            else if (at->type == cgltf_attribute_type_normal) acc_nrm = at->data;
            else if (at->type == cgltf_attribute_type_tangent) acc_tan = at->data;
            else if (at->type == cgltf_attribute_type_texcoord && at->index == 0) acc_uv0 = at->data;
            else if (at->type == cgltf_attribute_type_texcoord && at->index == 1) acc_uv1 = at->data;
            else if (at->type == cgltf_attribute_type_joints && at->index == 0) acc_jnt = at->data;
            else if (at->type == cgltf_attribute_type_weights && at->index == 0) acc_wt = at->data;
        }
        if (acc_pos == NULL) return LNV_ERR_INVALID_DATA;
        /* glTF 2.0 §3.7.2.1: JOINTS_0 allows only VEC4 of UNSIGNED_BYTE or UNSIGNED_SHORT (32#14). */
        if (acc_jnt != NULL) {
            if (acc_jnt->type != cgltf_type_vec4 ||
                (acc_jnt->component_type != cgltf_component_type_r_8u &&
                 acc_jnt->component_type != cgltf_component_type_r_16u)) {
                return LNV_ERR_INVALID_DATA;
            }
        }
        vcnt = (uint32_t)acc_pos->count;
        /* Sparse float attributes are decoded via mi_gltf_read_floats_; sparse integer JOINTS_0/indices
         * return LNV_ERR_UNSUPPORTED rather than silently reading zeroes. */
        if ((acc_jnt != NULL && acc_jnt->is_sparse) || (p->indices != NULL && p->indices->is_sparse)) {
            return LNV_ERR_UNSUPPORTED;
        }
        {
            float *tmp_v = NULL;
            size_t tmp_bytes = 0u;
            LnvResult rr;
            if (lnv_mul_overflow_size((size_t)vcnt, 4u * sizeof(float), &tmp_bytes)) return LNV_ERR_LIMIT_EXCEEDED;
            tmp_v = (float *)lnv_alloc(&budget->iface, tmp_bytes, 4u);
            if (tmp_v == NULL) return lnv_mi_budget_oom_err_(budget);

            rr = mi_gltf_read_floats_(budget, acc_pos, 0u, vcnt, tmp_v, 3u);
            if (rr != LNV_OK) { lnv_free(&budget->iface, tmp_v, tmp_bytes, 4u); return rr; }
            for (k = 0u; k < vcnt; ++k) {
                out_m->pos[v_cursor + k] = lnv_vec3(tmp_v[k * 3u + 0u], tmp_v[k * 3u + 1u], tmp_v[k * 3u + 2u]);
            }
            if (acc_nrm != NULL) {
                rr = mi_gltf_read_floats_(budget, acc_nrm, 0u, vcnt, tmp_v, 3u);
                if (rr != LNV_OK) { lnv_free(&budget->iface, tmp_v, tmp_bytes, 4u); return rr; }
                for (k = 0u; k < vcnt; ++k) {
                    out_m->nrm[v_cursor + k] = lnv_vec3(tmp_v[k * 3u + 0u], tmp_v[k * 3u + 1u], tmp_v[k * 3u + 2u]);
                }
            }
            if (out_m->tan != NULL && acc_tan != NULL) {
                rr = mi_gltf_read_floats_(budget, acc_tan, 0u, vcnt, tmp_v, 4u);
                if (rr != LNV_OK) { lnv_free(&budget->iface, tmp_v, tmp_bytes, 4u); return rr; }
                for (k = 0u; k < vcnt; ++k) {
                    out_m->tan[v_cursor + k].x = tmp_v[k * 4u + 0u];
                    out_m->tan[v_cursor + k].y = tmp_v[k * 4u + 1u];
                    out_m->tan[v_cursor + k].z = tmp_v[k * 4u + 2u];
                    out_m->tan[v_cursor + k].w = tmp_v[k * 4u + 3u];
                }
            }
            if (acc_uv0 != NULL) {
                rr = mi_gltf_read_floats_(budget, acc_uv0, 0u, vcnt, tmp_v, 2u);
                if (rr != LNV_OK) { lnv_free(&budget->iface, tmp_v, tmp_bytes, 4u); return rr; }
                for (k = 0u; k < vcnt; ++k) {
                    out_m->uv0[v_cursor + k] = lnv_vec2(tmp_v[k * 2u + 0u], tmp_v[k * 2u + 1u]);
                }
            }
            if (acc_uv1 != NULL) {
                rr = mi_gltf_read_floats_(budget, acc_uv1, 0u, vcnt, tmp_v, 2u);
                if (rr != LNV_OK) { lnv_free(&budget->iface, tmp_v, tmp_bytes, 4u); return rr; }
                for (k = 0u; k < vcnt; ++k) {
                    out_m->uv1[v_cursor + k] = lnv_vec2(tmp_v[k * 2u + 0u], tmp_v[k * 2u + 1u]);
                }
            }
            if (out_m->weights != NULL && acc_wt != NULL) {
                rr = mi_gltf_read_floats_(budget, acc_wt, 0u, vcnt, &out_m->weights[v_cursor * 4u], 4u);
                if (rr != LNV_OK) { lnv_free(&budget->iface, tmp_v, tmp_bytes, 4u); return rr; }
            }
            if (out_m->joints != NULL && acc_jnt != NULL) {
                for (k = 0u; k < vcnt; ++k) {
                    cgltf_uint tmpu[4] = {0};
                    if (!cgltf_accessor_read_uint(acc_jnt, k, tmpu, 4u) ||
                        tmpu[0] > (cgltf_uint)UINT16_MAX || tmpu[1] > (cgltf_uint)UINT16_MAX ||
                        tmpu[2] > (cgltf_uint)UINT16_MAX || tmpu[3] > (cgltf_uint)UINT16_MAX) {
                        lnv_free(&budget->iface, tmp_v, tmp_bytes, 4u);
                        return LNV_ERR_INVALID_DATA;
                    }
                    out_m->joints[(v_cursor + k) * 4u + 0u] = (uint16_t)tmpu[0];
                    out_m->joints[(v_cursor + k) * 4u + 1u] = (uint16_t)tmpu[1];
                    out_m->joints[(v_cursor + k) * 4u + 2u] = (uint16_t)tmpu[2];
                    out_m->joints[(v_cursor + k) * 4u + 3u] = (uint16_t)tmpu[3];
                }
            }
            for (mi = 0u; mi < p->targets_count; ++mi) {
                const cgltf_morph_target *mt = &p->targets[mi];
                for (a = 0u; a < mt->attributes_count; ++a) {
                    if (mt->attributes[a].type == cgltf_attribute_type_position && mt->attributes[a].data != NULL) {
                        const cgltf_accessor *macc = mt->attributes[a].data;
                        cgltf_size mc = macc->count < vcnt ? macc->count : vcnt;
                        rr = mi_gltf_read_floats_(budget, macc, 0u, mc, tmp_v, 3u);
                        if (rr != LNV_OK) { lnv_free(&budget->iface, tmp_v, tmp_bytes, 4u); return rr; }
                        for (k = 0u; k < mc; ++k) {
                            out_m->morph_pos[mi][v_cursor + k] = lnv_vec3(tmp_v[k * 3u + 0u], tmp_v[k * 3u + 1u], tmp_v[k * 3u + 2u]);
                        }
                    }
                }
            }
            lnv_free(&budget->iface, tmp_v, tmp_bytes, 4u);
        }

        if (p->indices != NULL) {
            if (p->indices->type != cgltf_type_scalar ||
                (p->indices->component_type != cgltf_component_type_r_8u &&
                 p->indices->component_type != cgltf_component_type_r_16u &&
                 p->indices->component_type != cgltf_component_type_r_32u)) {
                return LNV_ERR_INVALID_DATA;
            }
            icnt = (uint32_t)p->indices->count;
            for (k = 0u; k < icnt; ++k) {
                cgltf_uint idx = (cgltf_uint)cgltf_accessor_read_index(p->indices, k);
                if (idx >= vcnt) return LNV_ERR_INVALID_DATA;
                out_m->indices[i_cursor + k] = v_cursor + (uint32_t)idx;
            }
        } else {
            icnt = vcnt;
            for (k = 0u; k < icnt; ++k) out_m->indices[i_cursor + k] = v_cursor + (uint32_t)k;
        }

        sub.index_offset = i_cursor;
        sub.index_count = icnt;
        sub.vertex_offset = 0;
        sub.topology = (p->type == cgltf_primitive_type_lines) ? LNV_GPU_TOPOLOGY_LINE_LIST :
                       (p->type == cgltf_primitive_type_points) ? LNV_GPU_TOPOLOGY_POINT_LIST :
                                                                  LNV_GPU_TOPOLOGY_TRIANGLE_LIST;
        sub.bounds.min = lnv_vec3(1.0f, 1.0f, 1.0f);
        sub.bounds.max = lnv_vec3(-1.0f, -1.0f, -1.0f);
        out_m->subs[pi] = sub;
        out_m->sub_mat_idx[pi] = (p->material && cdata->materials) ?
            (int32_t)mi_gltf_idx_(cdata->materials, p->material, sizeof(cgltf_material)) : -1;

        v_cursor += vcnt;
        i_cursor += icnt;
    }

    if (!has_nrm && opts->generate_missing_normals) {
        lnv_mi_compute_flat_normals_(out_m->pos, out_m->total_v, out_m->indices, out_m->total_i, out_m->nrm);
    }

    if (need_gen_tan && out_m->tan != NULL) {
        v_cursor = 0u;
        i_cursor = 0u;
        for (pi = 0u; pi < cm->primitives_count; ++pi) {
            const cgltf_primitive *p = &cm->primitives[pi];
            cgltf_size a;
            uint32_t vcnt = 0u, icnt;
            bool prim_has_tan = false;
            for (a = 0u; a < p->attributes_count; ++a) {
                if (p->attributes[a].type == cgltf_attribute_type_position && p->attributes[a].data != NULL) {
                    vcnt = (uint32_t)p->attributes[a].data->count;
                } else if (p->attributes[a].type == cgltf_attribute_type_tangent) {
                    prim_has_tan = true;
                }
            }
            icnt = p->indices != NULL ? (uint32_t)p->indices->count : vcnt;
            if (p->type == cgltf_primitive_type_triangles && !prim_has_tan &&
                mi_gltf_prim_has_normal_map_(cdata, p, dec_mats, dec_mat_count)) {
                LnvResult tr = lnv_mi_compute_tangents_(
                    out_m->pos + v_cursor, out_m->nrm + v_cursor, out_m->uv0 + v_cursor,
                    vcnt, v_cursor, out_m->indices + i_cursor, icnt,
                    out_m->tan + v_cursor, &budget->iface);
                if (tr != LNV_OK) {
                    return (tr == LNV_ERR_OUT_OF_MEMORY) ? lnv_mi_budget_oom_err_(budget) : tr;
                }
            }
            v_cursor += vcnt;
            i_cursor += icnt;
        }
    }
    return LNV_OK;
}

static LnvResult mi_gltf_decode_cpu_(const void *data, size_t byte_len,
                                     const LnvFileSystem *external_fs, const char *base_dir,
                                     const LnvMiResolvedOpts_ *opts, const LnvAllocator *alloc,
                                     MiGltfDecoded_ *out_dec)
{
    LnvMiBudget_ budget;
    MiCgltfFileCtx_ fctx;
    cgltf_options copts;
    cgltf_data *cdata = NULL;
    void *aligned_glb = NULL;
    size_t aligned_glb_sz = 0u;
    const void *parse_data = data;
    cgltf_result cr;
    LnvResult r;
    cgltf_size i;

    memset(out_dec, 0, sizeof(*out_dec));
    out_dec->alloc = alloc;

    /* Enforce ADR-0022 §5.1 JSON chunk size cap (32 MiB). */
    if (byte_len >= 4u && memcmp(data, "glTF", 4) == 0) {
        if (byte_len >= 20u) {
            const uint8_t *b = (const uint8_t *)data;
            uint32_t chunk_len = (uint32_t)b[12] | ((uint32_t)b[13] << 8u) |
                                 ((uint32_t)b[14] << 16u) | ((uint32_t)b[15] << 24u);
            uint32_t chunk_type = (uint32_t)b[16] | ((uint32_t)b[17] << 8u) |
                                  ((uint32_t)b[18] << 16u) | ((uint32_t)b[19] << 24u);
            if (chunk_type == 0x4E4F534Au && (uint64_t)chunk_len > LNV_MI_MAX_JSON_BYTES_) {
                return LNV_ERR_LIMIT_EXCEEDED;
            }
        }
    } else if ((uint64_t)byte_len > LNV_MI_MAX_JSON_BYTES_) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }

    lnv_mi_budget_init_(&budget, alloc, opts->max_memory_budget_bytes, LNV_MI_MAX_EXT_BYTES_);

    memset(&fctx, 0, sizeof(fctx));
    fctx.budget = &budget;
    fctx.fs = external_fs;
    fctx.base_dir = base_dir;
    fctx.allow_external = opts->allow_external_files;
    fctx.max_file_bytes = opts->max_file_bytes;

    memset(&copts, 0, sizeof(copts));
    copts.memory.alloc_func = mi_cgltf_alloc_;
    copts.memory.free_func = mi_cgltf_free_;
    copts.memory.user_data = &budget;
    copts.file.read = mi_cgltf_file_read_;
    copts.file.release = mi_cgltf_file_release_;
    copts.file.user_data = &fctx;

    if (byte_len >= 4u && memcmp(data, "glTF", 4) == 0 && ((uintptr_t)data & 3u) != 0u) {
        aligned_glb = lnv_alloc(&budget.iface, byte_len, 16u);
        if (aligned_glb == NULL) return lnv_mi_budget_oom_err_(&budget);
        aligned_glb_sz = byte_len;
        memcpy(aligned_glb, data, byte_len);
        parse_data = aligned_glb;
    }

    cr = cgltf_parse(&copts, parse_data, byte_len, &cdata);
    if (cr != cgltf_result_success) {
        if (aligned_glb != NULL) lnv_free(&budget.iface, aligned_glb, aligned_glb_sz, 16u);
        return (cr == cgltf_result_out_of_memory) ? lnv_mi_budget_oom_err_(&budget) : mi_cgltf_res_to_lnv_(cr);
    }

    r = mi_gltf_check_limits_(cdata, opts);
    if (r != LNV_OK) goto fail;

    r = mi_gltf_validate_views_and_accessors_(cdata);
    if (r != LNV_OK) goto fail;

    cr = cgltf_validate(cdata);
    if (cr != cgltf_result_success) { r = LNV_ERR_INVALID_DATA; goto fail; }

    cr = cgltf_load_buffers(&copts, cdata, "");
    if (cr != cgltf_result_success) {
        r = (cr == cgltf_result_out_of_memory) ? lnv_mi_budget_oom_err_(&budget) : mi_cgltf_res_to_lnv_(cr);
        goto fail;
    }

    /* Re-validate after buffer contents are loaded so sparse index bounds are checked (32#1). */
    r = mi_gltf_validate_views_and_accessors_(cdata);
    if (r != LNV_OK) goto fail;

    cr = cgltf_validate(cdata);
    if (cr != cgltf_result_success) { r = LNV_ERR_INVALID_DATA; goto fail; }

    if (cdata->images_count > 0u) {
        size_t bytes = 0u;
        if (lnv_mul_overflow_size((size_t)cdata->images_count, sizeof(MiGltfDecImage_), &bytes)) {
            r = LNV_ERR_LIMIT_EXCEEDED;
            goto fail;
        }
        out_dec->images = (MiGltfDecImage_ *)lnv_alloc(&budget.iface, bytes, LNV_ALIGNOF(MiGltfDecImage_));
        if (!out_dec->images) { r = lnv_mi_budget_oom_err_(&budget); goto fail; }
        memset(out_dec->images, 0, bytes);
        out_dec->image_count = (uint32_t)cdata->images_count;
        for (i = 0u; i < cdata->images_count; ++i) {
            r = mi_gltf_decode_image_bytes_(&budget, opts, &cdata->images[i], external_fs, base_dir, &out_dec->images[i]);
            if (r != LNV_OK) goto fail;
        }
    }

    if (cdata->materials_count > 0u) {
        size_t bytes = 0u;
        if (lnv_mul_overflow_size((size_t)cdata->materials_count, sizeof(MiGltfDecMat_), &bytes)) {
            r = LNV_ERR_LIMIT_EXCEEDED;
            goto fail;
        }
        out_dec->materials = (MiGltfDecMat_ *)lnv_alloc(&budget.iface, bytes, LNV_ALIGNOF(MiGltfDecMat_));
        if (!out_dec->materials) { r = lnv_mi_budget_oom_err_(&budget); goto fail; }
        memset(out_dec->materials, 0, bytes);
        out_dec->material_count = (uint32_t)cdata->materials_count;
        for (i = 0u; i < cdata->materials_count; ++i) {
            const cgltf_material *cm = &cdata->materials[i];
            MiGltfDecMat_ *dm = &out_dec->materials[i];
            dm->kind = cm->unlit ? LNV_R3D_MATERIAL_UNLIT : LNV_R3D_MATERIAL_PBR;
            dm->double_sided = cm->double_sided != 0;
            dm->alpha_mode = (cm->alpha_mode == cgltf_alpha_mode_mask) ? LNV_R3D_ALPHA_MASK :
                             (cm->alpha_mode == cgltf_alpha_mode_blend) ? LNV_R3D_ALPHA_BLEND : LNV_R3D_ALPHA_OPAQUE;
            dm->alpha_cutoff = cm->alpha_cutoff;
            dm->emissive_factor = lnv_vec3(cm->emissive_factor[0], cm->emissive_factor[1], cm->emissive_factor[2]);
            dm->base_color_factor.r = 1.0f; dm->base_color_factor.g = 1.0f;
            dm->base_color_factor.b = 1.0f; dm->base_color_factor.a = 1.0f;
            dm->metallic_factor = 1.0f;
            dm->roughness_factor = 1.0f;
            dm->base_color_img = -1;
            dm->normal_img = -1;
            if (cm->has_pbr_metallic_roughness) {
                const cgltf_pbr_metallic_roughness *p = &cm->pbr_metallic_roughness;
                dm->base_color_factor.r = p->base_color_factor[0];
                dm->base_color_factor.g = p->base_color_factor[1];
                dm->base_color_factor.b = p->base_color_factor[2];
                dm->base_color_factor.a = p->base_color_factor[3];
                dm->metallic_factor = p->metallic_factor;
                dm->roughness_factor = p->roughness_factor;
                if (p->base_color_texture.texture && p->base_color_texture.texture->image && cdata->images) {
                    dm->base_color_img = (int32_t)mi_gltf_idx_(cdata->images, p->base_color_texture.texture->image,
                                                               sizeof(cgltf_image));
                    dm->base_color_xform = mi_gltf_tex_xform_(&p->base_color_texture);
                }
            }
            if (cm->normal_texture.texture && cm->normal_texture.texture->image && cdata->images) {
                dm->normal_img = (int32_t)mi_gltf_idx_(cdata->images, cm->normal_texture.texture->image,
                                                       sizeof(cgltf_image));
                dm->normal_scale = cm->normal_texture.scale;
                dm->normal_xform = mi_gltf_tex_xform_(&cm->normal_texture);
            }
        }
    }

    if (cdata->meshes_count > 0u) {
        size_t bytes = 0u;
        if (lnv_mul_overflow_size((size_t)cdata->meshes_count, sizeof(MiGltfDecMesh_), &bytes)) {
            r = LNV_ERR_LIMIT_EXCEEDED;
            goto fail;
        }
        out_dec->meshes = (MiGltfDecMesh_ *)lnv_alloc(&budget.iface, bytes, LNV_ALIGNOF(MiGltfDecMesh_));
        if (!out_dec->meshes) { r = lnv_mi_budget_oom_err_(&budget); goto fail; }
        memset(out_dec->meshes, 0, bytes);
        out_dec->mesh_count = (uint32_t)cdata->meshes_count;
        for (i = 0u; i < cdata->meshes_count; ++i) {
            r = mi_gltf_decode_mesh_(&budget, opts, cdata, out_dec->materials, out_dec->material_count,
                                     &cdata->meshes[i], &out_dec->meshes[i]);
            if (r != LNV_OK) goto fail;
        }
    }

    if (cdata->nodes_count > 0u) {
        size_t bytes = 0u;
        if (lnv_mul_overflow_size((size_t)cdata->nodes_count, sizeof(MiGltfDecNode_), &bytes)) {
            r = LNV_ERR_LIMIT_EXCEEDED;
            goto fail;
        }
        out_dec->nodes = (MiGltfDecNode_ *)lnv_alloc(&budget.iface, bytes, LNV_ALIGNOF(MiGltfDecNode_));
        if (!out_dec->nodes) { r = lnv_mi_budget_oom_err_(&budget); goto fail; }
        memset(out_dec->nodes, 0, bytes);
        out_dec->node_count = (uint32_t)cdata->nodes_count;
        for (i = 0u; i < cdata->nodes_count; ++i) {
            const cgltf_node *cn = &cdata->nodes[i];
            MiGltfDecNode_ *dn = &out_dec->nodes[i];
            if (cn->name != NULL) {
                size_t nl = strlen(cn->name);
                size_t nb = 0u;
                if (lnv_add_overflow_size(nl, 1u, &nb)) { r = LNV_ERR_LIMIT_EXCEEDED; goto fail; }
                dn->owned_name = (char *)lnv_alloc(&budget.iface, nb, 1u);
                if (!dn->owned_name) { r = lnv_mi_budget_oom_err_(&budget); goto fail; }
                memcpy(dn->owned_name, cn->name, nb);
                dn->name = dn->owned_name;
            }
            dn->parent_idx = cn->parent ? (int32_t)mi_gltf_idx_(cdata->nodes, cn->parent, sizeof(cgltf_node)) : -1;
            dn->mesh_idx = cn->mesh ? (int32_t)mi_gltf_idx_(cdata->meshes, cn->mesh, sizeof(cgltf_mesh)) : -1;
            dn->skin_idx = cn->skin ? (int32_t)mi_gltf_idx_(cdata->skins, cn->skin, sizeof(cgltf_skin)) : -1;
            if (cn->has_matrix) {
                mi_gltf_decompose_mat4_(cn->matrix, &dn->trs);
            } else {
                dn->trs = lnv_s3d_transform_init();
                if (cn->has_translation) dn->trs.translation = lnv_vec3(cn->translation[0], cn->translation[1], cn->translation[2]);
                if (cn->has_rotation) {
                    dn->trs.rotation.x = cn->rotation[0]; dn->trs.rotation.y = cn->rotation[1];
                    dn->trs.rotation.z = cn->rotation[2]; dn->trs.rotation.w = cn->rotation[3];
                }
                if (cn->has_scale) dn->trs.scale = lnv_vec3(cn->scale[0], cn->scale[1], cn->scale[2]);
            }
            if (cn->camera != NULL) {
                dn->has_cam = true;
                dn->cam = lnv_r3d_camera_init();
                if (cn->camera->type == cgltf_camera_type_orthographic) {
                    float xmag = cn->camera->data.orthographic.xmag;
                    float ymag = cn->camera->data.orthographic.ymag;
                    float znear = cn->camera->data.orthographic.znear;
                    float zfar = cn->camera->data.orthographic.zfar;
                    if (!isfinite(xmag) || !(xmag > 0.0f) || !isfinite(xmag * 2.0f) ||
                        !isfinite(ymag) || !(ymag > 0.0f) || !isfinite(ymag * 2.0f) ||
                        !isfinite(znear) || !isfinite(zfar) || !(zfar > znear)) {
                        r = LNV_ERR_INVALID_DATA;
                        goto fail;
                    }
                    dn->cam.projection = LNV_R3D_PROJ_ORTHOGRAPHIC;
                    dn->cam.ortho_width = xmag * 2.0f;
                    dn->cam.ortho_height = ymag * 2.0f;
                    dn->cam.z_near = znear;
                    dn->cam.z_far = zfar;
                } else if (cn->camera->type == cgltf_camera_type_perspective) {
                    float yfov = cn->camera->data.perspective.yfov;
                    float aspect = cn->camera->data.perspective.aspect_ratio;
                    float znear = cn->camera->data.perspective.znear;
                    float zfar = cn->camera->data.perspective.has_zfar ? cn->camera->data.perspective.zfar : 0.0f;
                    if (!isfinite(yfov) || !(yfov > 0.0f && yfov < 3.14159265f) ||
                        !isfinite(aspect) || aspect < 0.0f ||
                        !isfinite(znear) || !(znear > 0.0f) ||
                        (cn->camera->data.perspective.has_zfar && (!isfinite(zfar) || !(zfar > znear)))) {
                        r = LNV_ERR_INVALID_DATA;
                        goto fail;
                    }
                    dn->cam.projection = LNV_R3D_PROJ_PERSPECTIVE;
                    dn->cam.fov_y_rad = yfov;
                    dn->cam.aspect = aspect;
                    dn->cam.z_near = znear;
                    dn->cam.z_far = zfar;
                } else {
                    r = LNV_ERR_INVALID_DATA;
                    goto fail;
                }
            }
            if (cn->light != NULL) {
                float c0 = cn->light->color[0], c1 = cn->light->color[1], c2 = cn->light->color[2];
                float inten = cn->light->intensity;
                float rng = cn->light->range;
                float inner = cn->light->spot_inner_cone_angle;
                float outer = cn->light->spot_outer_cone_angle;
                if (!isfinite(c0) || c0 < 0.0f || !isfinite(c1) || c1 < 0.0f || !isfinite(c2) || c2 < 0.0f ||
                    !isfinite(inten) || inten < 0.0f || !isfinite(rng) || rng < 0.0f) {
                    r = LNV_ERR_INVALID_DATA;
                    goto fail;
                }
                if (cn->light->type == cgltf_light_type_spot &&
                    (!isfinite(inner) || !isfinite(outer) || inner < 0.0f || !(outer > 0.0f) || inner > outer)) {
                    r = LNV_ERR_INVALID_DATA;
                    goto fail;
                }
                dn->has_light = true;
                dn->light = lnv_r3d_light_init();
                dn->light.color = lnv_vec3(c0, c1, c2);
                dn->light.intensity = inten;
                dn->light.range = rng;
                dn->light.kind = (cn->light->type == cgltf_light_type_point) ? LNV_R3D_LIGHT_POINT :
                                 (cn->light->type == cgltf_light_type_spot)  ? LNV_R3D_LIGHT_SPOT :
                                                                               LNV_R3D_LIGHT_DIRECTIONAL;
                dn->light.inner_cone_rad = inner;
                dn->light.outer_cone_rad = outer;
            }
        }
    }

    if (cdata->skins_count > 0u) {
        size_t bytes = 0u;
        if (lnv_mul_overflow_size((size_t)cdata->skins_count, sizeof(MiGltfDecSkin_), &bytes)) {
            r = LNV_ERR_LIMIT_EXCEEDED;
            goto fail;
        }
        out_dec->skins = (MiGltfDecSkin_ *)lnv_alloc(&budget.iface, bytes, LNV_ALIGNOF(MiGltfDecSkin_));
        if (!out_dec->skins) { r = lnv_mi_budget_oom_err_(&budget); goto fail; }
        memset(out_dec->skins, 0, bytes);
        out_dec->skin_count = (uint32_t)cdata->skins_count;
        for (i = 0u; i < cdata->skins_count; ++i) {
            const cgltf_skin *cs = &cdata->skins[i];
            MiGltfDecSkin_ *ds = &out_dec->skins[i];
            cgltf_size ji;
            ds->joint_count = (uint32_t)cs->joints_count;
            ds->skeleton_node_idx = cs->skeleton ? (int32_t)mi_gltf_idx_(cdata->nodes, cs->skeleton, sizeof(cgltf_node)) : -1;
            if (cs->inverse_bind_matrices != NULL) {
                if (cs->inverse_bind_matrices->type != cgltf_type_mat4 ||
                    (uint64_t)cs->inverse_bind_matrices->count < (uint64_t)cs->joints_count) {
                    r = LNV_ERR_INVALID_DATA;
                    goto fail;
                }
            }
            for (ji = 0u; ji < cs->joints_count; ++ji) {
                if (cs->joints[ji] == NULL) { r = LNV_ERR_INVALID_DATA; goto fail; }
                ds->joint_node_idx[ji] = (int32_t)mi_gltf_idx_(cdata->nodes, cs->joints[ji], sizeof(cgltf_node));
                if (cs->inverse_bind_matrices != NULL) {
                    r = mi_gltf_read_floats_(&budget, cs->inverse_bind_matrices, ji, 1u, ds->ibms[ji].m, 16u);
                    if (r != LNV_OK) goto fail;
                } else {
                    ds->ibms[ji] = lnv_mat4_identity();
                }
            }
        }
        for (i = 0u; i < out_dec->node_count; ++i) {
            int32_t mi = out_dec->nodes[i].mesh_idx;
            int32_t si = out_dec->nodes[i].skin_idx;
            if (mi >= 0 && si >= 0 && (uint32_t)mi < out_dec->mesh_count && (uint32_t)si < out_dec->skin_count) {
                const MiGltfDecMesh_ *dm = &out_dec->meshes[mi];
                uint32_t jcnt = out_dec->skins[si].joint_count;
                if (dm->joints != NULL) {
                    uint32_t jv;
                    for (jv = 0u; jv < dm->total_v * 4u; ++jv) {
                        if ((uint32_t)dm->joints[jv] >= jcnt) {
                            r = LNV_ERR_INVALID_DATA;
                            goto fail;
                        }
                    }
                }
            }
        }
    }

    if (cdata->animations_count > 0u) {
        uint64_t total_kf = 0u, total_floats = 0u;
        size_t clip_bytes = 0u;
        if (lnv_mul_overflow_size((size_t)cdata->animations_count, sizeof(MiGltfDecClip_), &clip_bytes)) {
            r = LNV_ERR_LIMIT_EXCEEDED;
            goto fail;
        }
        out_dec->clips = (MiGltfDecClip_ *)lnv_alloc(&budget.iface, clip_bytes, LNV_ALIGNOF(MiGltfDecClip_));
        if (!out_dec->clips) { r = lnv_mi_budget_oom_err_(&budget); goto fail; }
        memset(out_dec->clips, 0, clip_bytes);
        out_dec->clip_count = (uint32_t)cdata->animations_count;
        for (i = 0u; i < cdata->animations_count; ++i) {
            const cgltf_animation *ca = &cdata->animations[i];
            MiGltfDecClip_ *dc = &out_dec->clips[i];
            cgltf_size ci;
            size_t ch_bytes = 0u;
            if (ca->name != NULL) {
                size_t nl = strlen(ca->name);
                size_t nb = 0u;
                if (lnv_add_overflow_size(nl, 1u, &nb)) { r = LNV_ERR_LIMIT_EXCEEDED; goto fail; }
                dc->owned_name = (char *)lnv_alloc(&budget.iface, nb, 1u);
                if (!dc->owned_name) { r = lnv_mi_budget_oom_err_(&budget); goto fail; }
                memcpy(dc->owned_name, ca->name, nb);
            }
            if (ca->channels_count == 0u) continue;
            if (lnv_mul_overflow_size((size_t)ca->channels_count, sizeof(MiGltfDecChan_), &ch_bytes)) {
                r = LNV_ERR_LIMIT_EXCEEDED;
                goto fail;
            }
            dc->channels = (MiGltfDecChan_ *)lnv_alloc(&budget.iface, ch_bytes, LNV_ALIGNOF(MiGltfDecChan_));
            if (!dc->channels) { r = lnv_mi_budget_oom_err_(&budget); goto fail; }
            memset(dc->channels, 0, ch_bytes);
            dc->channel_cap = (uint32_t)ca->channels_count;
            for (ci = 0u; ci < ca->channels_count; ++ci) {
                const cgltf_animation_channel *cch = &ca->channels[ci];
                const cgltf_animation_sampler *smp = cch->sampler;
                uint64_t kcnt64, mult64, denom64, comp64, val_elems64, val_floats64;
                size_t times_bytes = 0u, values_bytes = 0u;
                uint32_t kcnt, comp, mult;
                MiGltfDecChan_ *dch;
                if (!cch->target_node || !smp || !smp->input || !smp->output) continue;
                if (cch->target_path == cgltf_animation_path_type_invalid) continue;
                if (smp->input->type != cgltf_type_scalar) { r = LNV_ERR_INVALID_DATA; goto fail; }
                kcnt64 = (uint64_t)smp->input->count;
                if (kcnt64 == 0u) continue;
                if (kcnt64 > (uint64_t)UINT32_MAX || kcnt64 > (uint64_t)LNV_MI_MAX_ANIM_KEYFRAMES_ ||
                    total_kf > (uint64_t)LNV_MI_MAX_ANIM_KEYFRAMES_ - kcnt64) {
                    r = LNV_ERR_LIMIT_EXCEEDED;
                    goto fail;
                }
                mult64 = (smp->interpolation == cgltf_interpolation_type_cubic_spline) ? 3u : 1u;
                if (kcnt64 > UINT64_MAX / mult64) { r = LNV_ERR_LIMIT_EXCEEDED; goto fail; }
                denom64 = kcnt64 * mult64;

                if (cch->target_path == cgltf_animation_path_type_weights) {
                    /* Weights output must be SCALAR with count == keyframes * morph_count * mult (32#1). */
                    if (smp->output->type != cgltf_type_scalar) { r = LNV_ERR_INVALID_DATA; goto fail; }
                    if ((uint64_t)smp->output->count == 0u || ((uint64_t)smp->output->count % denom64) != 0u) {
                        r = LNV_ERR_INVALID_DATA;
                        goto fail;
                    }
                    comp64 = (uint64_t)smp->output->count / denom64;
                    if (comp64 == 0u || comp64 > (uint64_t)LNV_MI_MAX_MORPHS_) {
                        r = LNV_ERR_INVALID_DATA;
                        goto fail;
                    }
                    val_elems64 = (uint64_t)smp->output->count;
                    val_floats64 = val_elems64;
                } else {
                    cgltf_type want_type = (cch->target_path == cgltf_animation_path_type_rotation) ?
                                               cgltf_type_vec4 : cgltf_type_vec3;
                    comp64 = (cch->target_path == cgltf_animation_path_type_rotation) ? 4u : 3u;
                    if (smp->output->type != want_type || (uint64_t)smp->output->count < denom64) {
                        r = LNV_ERR_INVALID_DATA;
                        goto fail;
                    }
                    if (denom64 > UINT64_MAX / comp64) { r = LNV_ERR_LIMIT_EXCEEDED; goto fail; }
                    val_elems64 = denom64;
                    val_floats64 = denom64 * comp64;
                }
                if (val_floats64 > (uint64_t)LNV_MI_MAX_ANIM_FLOATS_ ||
                    total_floats > (uint64_t)LNV_MI_MAX_ANIM_FLOATS_ - val_floats64) {
                    r = LNV_ERR_LIMIT_EXCEEDED;
                    goto fail;
                }
                if (lnv_mul_overflow_size((size_t)kcnt64, sizeof(float), &times_bytes) ||
                    lnv_mul_overflow_size((size_t)val_floats64, sizeof(float), &values_bytes)) {
                    r = LNV_ERR_LIMIT_EXCEEDED;
                    goto fail;
                }
                /* Charge animation payloads against the unified memory budget (32#3). */
                if ((uint64_t)times_bytes > budget.budget_bytes ||
                    budget.live_bytes > budget.budget_bytes - (uint64_t)times_bytes ||
                    (uint64_t)values_bytes > budget.budget_bytes - (uint64_t)times_bytes ||
                    budget.live_bytes + (uint64_t)times_bytes > budget.budget_bytes - (uint64_t)values_bytes) {
                    r = LNV_ERR_LIMIT_EXCEEDED;
                    goto fail;
                }

                kcnt = (uint32_t)kcnt64;
                comp = (uint32_t)comp64;
                mult = (uint32_t)mult64;
                dch = &dc->channels[dc->channel_count];
                dch->times = (float *)lnv_alloc(&budget.iface, times_bytes, 4u);
                dch->values = (float *)lnv_alloc(&budget.iface, values_bytes, 4u);
                if (!dch->times || !dch->values) {
                    if (dch->times) { lnv_free(&budget.iface, dch->times, times_bytes, 4u); dch->times = NULL; }
                    if (dch->values) { lnv_free(&budget.iface, dch->values, values_bytes, 4u); dch->values = NULL; }
                    r = lnv_mi_budget_oom_err_(&budget);
                    goto fail;
                }
                dch->times_bytes = times_bytes;
                dch->values_bytes = values_bytes;

                r = mi_gltf_read_floats_(&budget, smp->input, 0u, (cgltf_size)kcnt64, dch->times, 1u);
                if (r != LNV_OK) {
                    lnv_free(&budget.iface, dch->times, times_bytes, 4u); dch->times = NULL;
                    lnv_free(&budget.iface, dch->values, values_bytes, 4u); dch->values = NULL;
                    goto fail;
                }
                if (cch->target_path == cgltf_animation_path_type_weights) {
                    r = mi_gltf_read_floats_(&budget, smp->output, 0u, (cgltf_size)val_elems64, dch->values, 1u);
                } else {
                    r = mi_gltf_read_floats_(&budget, smp->output, 0u, (cgltf_size)val_elems64, dch->values, (size_t)comp);
                }
                if (r != LNV_OK) {
                    lnv_free(&budget.iface, dch->times, times_bytes, 4u); dch->times = NULL;
                    lnv_free(&budget.iface, dch->values, values_bytes, 4u); dch->values = NULL;
                    goto fail;
                }

                total_kf += kcnt64;
                total_floats += val_floats64;
                dch->target_node_idx = (int32_t)mi_gltf_idx_(cdata->nodes, cch->target_node, sizeof(cgltf_node));
                dch->path = (cch->target_path == cgltf_animation_path_type_rotation) ? LNV_S3D_ANIM_ROTATION :
                            (cch->target_path == cgltf_animation_path_type_scale) ? LNV_S3D_ANIM_SCALE :
                            (cch->target_path == cgltf_animation_path_type_weights) ? LNV_S3D_ANIM_WEIGHTS :
                                                                                      LNV_S3D_ANIM_TRANSLATION;
                dch->interp = (smp->interpolation == cgltf_interpolation_type_step) ? LNV_S3D_INTERP_STEP :
                              (smp->interpolation == cgltf_interpolation_type_cubic_spline) ? LNV_S3D_INTERP_CUBICSPLINE :
                                                                                              LNV_S3D_INTERP_LINEAR;
                dch->keyframe_count = kcnt;
                dch->morph_count = (cch->target_path == cgltf_animation_path_type_weights) ? comp : 0u;
                dch->comp = comp;
                dch->mult = mult;
                dc->channel_count++;
            }
        }
    }

    cgltf_free(cdata);
    if (aligned_glb != NULL) lnv_free(&budget.iface, aligned_glb, aligned_glb_sz, 16u);
    return LNV_OK;

fail:
    if (cdata) cgltf_free(cdata);
    if (aligned_glb != NULL) lnv_free(&budget.iface, aligned_glb, aligned_glb_sz, 16u);
    mi_gltf_decoded_destroy_(out_dec);
    return r;
}

/* ---- Stage 2: create GPU & Scene3D objects from MiGltfDecoded_ -------------------------------- */

static LnvResult mi_gltf_commit_scene_(LnvMiTracker_ *tr, const MiGltfDecoded_ *dec,
                                       LnvS3dAsset *out_asset, LnvModelImportStats *out_stats)
{
    LnvScene3D *scene = tr->scene;
    LnvGpuTexture *img_texs = NULL;
    LnvR3dMaterial *mats = NULL;
    LnvR3dMesh *meshes = NULL;
    LnvS3dNode *nodes = NULL;
    LnvS3dSkin *skins = NULL;
    LnvR3dMaterial default_mat = {0};
    bool has_default_mat = false;
    uint32_t i, j;
    LnvResult r = LNV_OK;

    if (dec->image_count > 0u) {
        img_texs = (LnvGpuTexture *)lnv_alloc(tr->alloc, (size_t)dec->image_count * sizeof(LnvGpuTexture),
                                              LNV_ALIGNOF(LnvGpuTexture));
        if (!img_texs) { r = LNV_ERR_OUT_OF_MEMORY; goto fail; }
        memset(img_texs, 0, (size_t)dec->image_count * sizeof(LnvGpuTexture));
        for (i = 0u; i < dec->image_count; ++i) {
            if (dec->images[i].bytes != NULL && dec->images[i].size > 0u) {
                r = lnv_mi_upload_image_bytes_(tr, dec->images[i].bytes, dec->images[i].size, true, &img_texs[i]);
                if (r != LNV_OK) goto fail;
            }
        }
    }

    if (dec->material_count > 0u) {
        mats = (LnvR3dMaterial *)lnv_alloc(tr->alloc, (size_t)dec->material_count * sizeof(LnvR3dMaterial),
                                           LNV_ALIGNOF(LnvR3dMaterial));
        if (!mats) { r = LNV_ERR_OUT_OF_MEMORY; goto fail; }
        memset(mats, 0, (size_t)dec->material_count * sizeof(LnvR3dMaterial));
        for (i = 0u; i < dec->material_count; ++i) {
            const MiGltfDecMat_ *dm = &dec->materials[i];
            LnvR3dMaterialDesc md = lnv_r3d_material_desc_init();
            md.kind = dm->kind;
            md.double_sided = dm->double_sided;
            md.alpha_mode = dm->alpha_mode;
            md.alpha_cutoff = dm->alpha_cutoff;
            md.emissive_factor = dm->emissive_factor;
            md.base_color_factor = dm->base_color_factor;
            md.metallic_factor = dm->metallic_factor;
            md.roughness_factor = dm->roughness_factor;
            if (dm->base_color_img >= 0 && img_texs && (uint32_t)dm->base_color_img < dec->image_count) {
                md.base_color_tex.texture = img_texs[dm->base_color_img];
                md.base_color_tex.transform = dm->base_color_xform;
            }
            if (dm->normal_img >= 0 && img_texs && (uint32_t)dm->normal_img < dec->image_count) {
                md.normal_tex.texture = img_texs[dm->normal_img];
                md.normal_scale = dm->normal_scale;
                md.normal_tex.transform = dm->normal_xform;
            }
            r = lnv_r3d_material_create(tr->r3d, &md, &mats[i]);
            if (r != LNV_OK) goto fail;
            r = lnv_mi_push_material_(tr, mats[i]);
            if (r != LNV_OK) { lnv_r3d_material_destroy(tr->r3d, mats[i]); goto fail; }
        }
    } else {
        LnvR3dMaterialDesc md = lnv_r3d_material_desc_init();
        r = lnv_r3d_material_create(tr->r3d, &md, &default_mat);
        if (r != LNV_OK) goto fail;
        r = lnv_mi_push_material_(tr, default_mat);
        if (r != LNV_OK) { lnv_r3d_material_destroy(tr->r3d, default_mat); goto fail; }
        has_default_mat = true;
    }

    if (dec->mesh_count > 0u) {
        meshes = (LnvR3dMesh *)lnv_alloc(tr->alloc, (size_t)dec->mesh_count * sizeof(LnvR3dMesh),
                                         LNV_ALIGNOF(LnvR3dMesh));
        if (!meshes) { r = LNV_ERR_OUT_OF_MEMORY; goto fail; }
        memset(meshes, 0, (size_t)dec->mesh_count * sizeof(LnvR3dMesh));
        for (i = 0u; i < dec->mesh_count; ++i) {
            const MiGltfDecMesh_ *dm = &dec->meshes[i];
            LnvR3dMorphTargetData morphs[LNV_MI_MAX_MORPHS_];
            LnvR3dMeshDesc md = lnv_r3d_mesh_desc_init();
            memset(morphs, 0, sizeof(morphs));
            for (j = 0u; j < dm->max_morphs; ++j) morphs[j].position_deltas = dm->morph_pos[j];
            md.vertex_count = dm->total_v;
            md.positions = dm->pos;
            md.normals = dm->nrm;
            md.tangents = dm->tan;
            md.uv0 = dm->uv0;
            md.uv1 = dm->uv1;
            md.joints = dm->joints;
            md.weights = dm->weights;
            md.index_format = LNV_R3D_INDEX_UINT32;
            md.indices = dm->indices;
            md.index_count = dm->total_i;
            md.submeshes = dm->subs;
            md.submesh_count = dm->sub_cnt;
            md.morph_targets = dm->max_morphs > 0u ? morphs : NULL;
            md.morph_target_count = dm->max_morphs;
            md.flags = tr->opts.retain_mesh_cpu_copy ? LNV_R3D_MESH_RETAIN_CPU_COPY : 0u;
            r = lnv_r3d_mesh_create(tr->r3d, &md, &meshes[i]);
            if (r != LNV_OK) goto fail;
            r = lnv_mi_push_mesh_(tr, meshes[i]);
            if (r != LNV_OK) { lnv_r3d_mesh_destroy(tr->r3d, meshes[i]); goto fail; }
            tr->vertices_total += dm->total_v;
            tr->triangles_total += dm->total_i / 3u;
        }
    }

    r = lnv_s3d_node_create(scene, tr->opts.parent_node, "gltf_root", &tr->root_node);
    if (r != LNV_OK) goto fail;

    if (dec->node_count > 0u) {
        nodes = (LnvS3dNode *)lnv_alloc(tr->alloc, (size_t)dec->node_count * sizeof(LnvS3dNode),
                                        LNV_ALIGNOF(LnvS3dNode));
        if (!nodes) { r = LNV_ERR_OUT_OF_MEMORY; goto fail; }
        memset(nodes, 0, (size_t)dec->node_count * sizeof(LnvS3dNode));
        for (i = 0u; i < dec->node_count; ++i) {
            r = lnv_s3d_node_create(scene, tr->root_node, dec->nodes[i].name, &nodes[i]);
            if (r != LNV_OK) goto fail;
            r = lnv_mi_push_node_(tr, nodes[i]);
            if (r != LNV_OK) { lnv_s3d_node_destroy(scene, nodes[i]); goto fail; }
        }
        for (i = 0u; i < dec->node_count; ++i) {
            const MiGltfDecNode_ *dn = &dec->nodes[i];
            if (dn->parent_idx >= 0 && (uint32_t)dn->parent_idx < dec->node_count) {
                r = lnv_s3d_node_set_parent(scene, nodes[i], nodes[dn->parent_idx]);
                if (r != LNV_OK) goto fail;
            }
            r = lnv_s3d_node_set_trs(scene, nodes[i], &dn->trs);
            if (r != LNV_OK) goto fail;
            if (dn->mesh_idx >= 0 && meshes && (uint32_t)dn->mesh_idx < dec->mesh_count) {
                const MiGltfDecMesh_ *dm = &dec->meshes[dn->mesh_idx];
                LnvR3dMaterial sub_mats[LNV_MI_MAX_PRIMITIVES_];
                LnvR3dMaterial null_mat = {0};
                for (j = 0u; j < dm->sub_cnt; ++j) {
                    int32_t mi = dm->sub_mat_idx[j];
                    sub_mats[j] = (mi >= 0 && mats && (uint32_t)mi < dec->material_count) ?
                        mats[mi] : (mats ? mats[0] : (has_default_mat ? default_mat : null_mat));
                }
                r = lnv_s3d_node_set_mesh(scene, nodes[i], meshes[dn->mesh_idx], sub_mats, dm->sub_cnt);
                if (r != LNV_OK) goto fail;
            }
            if (dn->has_cam) {
                r = lnv_s3d_node_set_camera(scene, nodes[i], &dn->cam);
                if (r != LNV_OK) goto fail;
            }
            if (dn->has_light) {
                r = lnv_s3d_node_set_light(scene, nodes[i], &dn->light);
                if (r != LNV_OK) goto fail;
            }
        }
    }

    if (dec->skin_count > 0u && nodes != NULL) {
        skins = (LnvS3dSkin *)lnv_alloc(tr->alloc, (size_t)dec->skin_count * sizeof(LnvS3dSkin),
                                        LNV_ALIGNOF(LnvS3dSkin));
        if (!skins) { r = LNV_ERR_OUT_OF_MEMORY; goto fail; }
        for (i = 0u; i < dec->skin_count; ++i) {
            const MiGltfDecSkin_ *ds = &dec->skins[i];
            LnvS3dNode jnodes[LNV_MI_MAX_JOINTS_];
            LnvS3dSkinDesc sd = lnv_s3d_skin_desc_init();
            for (j = 0u; j < ds->joint_count; ++j) jnodes[j] = nodes[ds->joint_node_idx[j]];
            sd.joints = jnodes;
            sd.inverse_bind_matrices = ds->ibms;
            sd.joint_count = ds->joint_count;
            if (ds->skeleton_node_idx >= 0) sd.skeleton_root = nodes[ds->skeleton_node_idx];
            r = lnv_s3d_skin_create(scene, &sd, &skins[i]);
            if (r != LNV_OK) goto fail;
            r = lnv_mi_push_skin_(tr, skins[i]);
            if (r != LNV_OK) { lnv_s3d_skin_destroy(scene, skins[i]); goto fail; }
        }
        for (i = 0u; i < dec->node_count; ++i) {
            if (dec->nodes[i].skin_idx >= 0 && (uint32_t)dec->nodes[i].skin_idx < dec->skin_count) {
                r = lnv_s3d_node_set_skin(scene, nodes[i], skins[dec->nodes[i].skin_idx]);
                if (r != LNV_OK) goto fail;
            }
        }
    }

    for (i = 0u; i < dec->clip_count; ++i) {
        const MiGltfDecClip_ *dc = &dec->clips[i];
        LnvS3dAnimChannelDesc *chs;
        LnvS3dClip clip = {0};
        LnvS3dClipDesc cd = lnv_s3d_clip_desc_init();
        if (dc->channel_count == 0u || nodes == NULL) continue;
        chs = (LnvS3dAnimChannelDesc *)lnv_alloc(tr->alloc, (size_t)dc->channel_count * sizeof(LnvS3dAnimChannelDesc),
                                                 LNV_ALIGNOF(LnvS3dAnimChannelDesc));
        if (!chs) { r = LNV_ERR_OUT_OF_MEMORY; goto fail; }
        for (j = 0u; j < dc->channel_count; ++j) {
            const MiGltfDecChan_ *dch = &dc->channels[j];
            chs[j].target_node = nodes[dch->target_node_idx];
            chs[j].path = dch->path;
            chs[j].interpolation = dch->interp;
            chs[j].times_sec = dch->times;
            chs[j].values = dch->values;
            chs[j].keyframe_count = dch->keyframe_count;
            chs[j].morph_count = dch->morph_count;
        }
        cd.name = dc->owned_name;
        cd.channels = chs;
        cd.channel_count = dc->channel_count;
        r = lnv_s3d_clip_create(scene, &cd, &clip);
        lnv_free(tr->alloc, chs, (size_t)dc->channel_count * sizeof(LnvS3dAnimChannelDesc), LNV_ALIGNOF(LnvS3dAnimChannelDesc));
        if (r != LNV_OK) goto fail;
        r = lnv_mi_push_clip_(tr, clip);
        if (r != LNV_OK) { lnv_s3d_clip_destroy(scene, clip); goto fail; }
    }

    if (skins) lnv_free(tr->alloc, skins, (size_t)dec->skin_count * sizeof(LnvS3dSkin), LNV_ALIGNOF(LnvS3dSkin));
    if (nodes) lnv_free(tr->alloc, nodes, (size_t)dec->node_count * sizeof(LnvS3dNode), LNV_ALIGNOF(LnvS3dNode));
    if (meshes) lnv_free(tr->alloc, meshes, (size_t)dec->mesh_count * sizeof(LnvR3dMesh), LNV_ALIGNOF(LnvR3dMesh));
    if (mats) lnv_free(tr->alloc, mats, (size_t)dec->material_count * sizeof(LnvR3dMaterial), LNV_ALIGNOF(LnvR3dMaterial));
    if (img_texs) lnv_free(tr->alloc, img_texs, (size_t)dec->image_count * sizeof(LnvGpuTexture), LNV_ALIGNOF(LnvGpuTexture));
    return lnv_mi_tracker_finalize_(tr, out_asset, out_stats);

fail:
    if (skins) lnv_free(tr->alloc, skins, (size_t)dec->skin_count * sizeof(LnvS3dSkin), LNV_ALIGNOF(LnvS3dSkin));
    if (nodes) lnv_free(tr->alloc, nodes, (size_t)dec->node_count * sizeof(LnvS3dNode), LNV_ALIGNOF(LnvS3dNode));
    if (meshes) lnv_free(tr->alloc, meshes, (size_t)dec->mesh_count * sizeof(LnvR3dMesh), LNV_ALIGNOF(LnvR3dMesh));
    if (mats) lnv_free(tr->alloc, mats, (size_t)dec->material_count * sizeof(LnvR3dMaterial), LNV_ALIGNOF(LnvR3dMaterial));
    if (img_texs) lnv_free(tr->alloc, img_texs, (size_t)dec->image_count * sizeof(LnvGpuTexture), LNV_ALIGNOF(LnvGpuTexture));
    lnv_mi_tracker_rollback_(tr);
    return r;
}

LnvResult lnv_model_import_gltf_memory(LnvScene3D *scene, const void *data, size_t byte_len,
                                       const LnvFileSystem *external_fs, const char *base_dir,
                                       const LnvModelImportOptions *opts,
                                       LnvS3dAsset *out_asset, LnvModelImportStats *out_stats)
{
    LnvMiResolvedOpts_ ropts;
    LnvMiTracker_ tr;
    MiGltfDecoded_ dec;
    LnvResult r;

    if (out_asset != NULL) out_asset->id = 0u;
    if (scene == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (lnv_mi_check_thread_(scene) != LNV_OK) return LNV_ERR_WRONG_THREAD;
    if (data == NULL || byte_len == 0u || out_asset == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_mi_resolve_opts_(opts, &ropts);
    if (r != LNV_OK) return r;
    if ((uint64_t)byte_len > ropts.max_file_bytes) return LNV_ERR_LIMIT_EXCEEDED;

    r = lnv_mi_tracker_init_(&tr, scene, &ropts);
    if (r != LNV_OK) return r;

    r = mi_gltf_decode_cpu_(data, byte_len, external_fs, base_dir, &ropts, tr.alloc, &dec);
    if (r != LNV_OK) {
        lnv_mi_tracker_rollback_(&tr);
        return r;
    }

    r = mi_gltf_commit_scene_(&tr, &dec, out_asset, out_stats);
    mi_gltf_decoded_destroy_(&dec);
    return r;
}

LnvResult lnv_model_import_gltf_fs(LnvScene3D *scene, const LnvFileSystem *fs, const char *path,
                                   const LnvModelImportOptions *opts,
                                   LnvS3dAsset *out_asset, LnvModelImportStats *out_stats)
{
    LnvMiResolvedOpts_ ropts;
    void *data = NULL;
    size_t sz = 0u;
    const LnvAllocator *alloc;
    LnvResult r;
    char base_dir[1024];

    if (out_asset != NULL) out_asset->id = 0u;
    if (scene == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (lnv_mi_check_thread_(scene) != LNV_OK) return LNV_ERR_WRONG_THREAD;
    if (fs == NULL || path == NULL || out_asset == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_mi_resolve_opts_(opts, &ropts);
    if (r != LNV_OK) return r;

    r = lnv_mi_extract_base_dir_(path, base_dir, sizeof(base_dir));
    if (r != LNV_OK) return r;

    alloc = lnv_s3d_get_allocator_(scene);
    r = lnv_mi_read_sandbox_file_(fs, path, ropts.max_file_bytes, alloc, &data, &sz);
    if (r != LNV_OK) return r;

    r = lnv_model_import_gltf_memory(scene, data, sz, fs, base_dir, opts, out_asset, out_stats);
    if (data != NULL) lnv_free(alloc, data, sz, 16u);
    return r;
}

LnvResult lnv_mi_fuzz_validate_gltf_fs_(const void *data, size_t byte_len,
                                        const LnvFileSystem *external_fs, const char *base_dir,
                                        const LnvAllocator *alloc)
{
    LnvMiResolvedOpts_ ropts;
    MiGltfDecoded_ dec;
    LnvResult r;
    if (data == NULL || byte_len == 0u) return LNV_ERR_INVALID_ARGUMENT;
    if (alloc == NULL) alloc = lnv_default_allocator();
    lnv_mi_resolve_opts_(NULL, &ropts);
    ropts.allow_external_files = (external_fs != NULL);
    /* Bound fuzz memory budget aggressively so crafted tiny inputs cannot OOM sanitizer runs. */
    ropts.max_file_bytes = 4ULL * 1024ULL * 1024ULL;
    ropts.max_memory_budget_bytes = 16ULL * 1024ULL * 1024ULL;
    ropts.max_vertices = 65536u;
    ropts.max_indices = 196608u;
    if ((uint64_t)byte_len > ropts.max_file_bytes) return LNV_ERR_LIMIT_EXCEEDED;
    r = mi_gltf_decode_cpu_(data, byte_len, external_fs, base_dir, &ropts, alloc, &dec);
    mi_gltf_decoded_destroy_(&dec);
    return r;
}

LnvResult lnv_mi_fuzz_validate_gltf_(const void *data, size_t byte_len)
{
    return lnv_mi_fuzz_validate_gltf_fs_(data, byte_len, NULL, NULL, lnv_default_allocator());
}
