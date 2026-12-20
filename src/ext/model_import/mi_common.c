/*
 * Lunivect Ext::ModelImport - shared options, rollback tracker, sandboxed FS, and format dispatch.
 * SPDX-License-Identifier: MIT
 */
#include "mi_internal.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

LnvRender3D *lnv_r3d_get_device_r3d_unused_(void);
extern LnvGpuDevice *lnv_r3d_get_device_(const LnvRender3D *r3d);

static void *mi_budget_alloc_cb_(void *user, size_t size, size_t align)
{
    LnvMiBudget_ *b = (LnvMiBudget_ *)user;
    void *p;
    if (b == NULL) return NULL;
    if ((uint64_t)size > b->budget_bytes || b->live_bytes > b->budget_bytes - (uint64_t)size) {
        b->exceeded = true;
        return NULL;
    }
    p = lnv_alloc(b->inner, size, align);
    if (p != NULL) b->live_bytes += (uint64_t)size;
    return p;
}

static void mi_budget_free_cb_(void *user, void *ptr, size_t size, size_t align)
{
    LnvMiBudget_ *b = (LnvMiBudget_ *)user;
    if (ptr == NULL || b == NULL) return;
    if (b->live_bytes >= (uint64_t)size) b->live_bytes -= (uint64_t)size;
    else b->live_bytes = 0u;
    lnv_free(b->inner, ptr, size, align);
}

static void *mi_budget_realloc_cb_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    LnvMiBudget_ *b = (LnvMiBudget_ *)user;
    void *p;
    if (b == NULL) return NULL;
    if (ptr == NULL) return mi_budget_alloc_cb_(user, new_size, align);
    if (new_size == 0u) {
        mi_budget_free_cb_(user, ptr, old_size, align);
        return NULL;
    }
    if (new_size > old_size) {
        size_t delta = new_size - old_size;
        if ((uint64_t)delta > b->budget_bytes || b->live_bytes > b->budget_bytes - (uint64_t)delta) {
            b->exceeded = true;
            return NULL;
        }
        p = lnv_realloc(b->inner, ptr, old_size, new_size, align);
        if (p != NULL) b->live_bytes += (uint64_t)delta;
        return p;
    }
    p = lnv_realloc(b->inner, ptr, old_size, new_size, align);
    if (p != NULL) {
        size_t drop = old_size - new_size;
        if (b->live_bytes >= (uint64_t)drop) b->live_bytes -= (uint64_t)drop;
        else b->live_bytes = 0u;
    }
    return p;
}

void lnv_mi_budget_init_(LnvMiBudget_ *b, const LnvAllocator *inner,
                         uint64_t budget_bytes, uint64_t ext_budget_bytes)
{
    memset(b, 0, sizeof(*b));
    b->iface = lnv_allocator_init();
    b->iface.alloc = mi_budget_alloc_cb_;
    b->iface.realloc = mi_budget_realloc_cb_;
    b->iface.free = mi_budget_free_cb_;
    b->iface.user = b;
    b->inner = inner != NULL ? inner : lnv_default_allocator();
    b->budget_bytes = budget_bytes;
    b->ext_budget_bytes = ext_budget_bytes;
}

LnvResult lnv_mi_extract_base_dir_(const char *path, char *out_buf, size_t out_cap)
{
    char norm_path[1024];
    const char *slash;
    LnvResult r;
    if (path == NULL || out_buf == NULL || out_cap == 0u) return LNV_ERR_INVALID_ARGUMENT;
    out_buf[0] = '\0';
    r = lnv_mi_sanitize_rel_path_(NULL, path, norm_path, sizeof(norm_path));
    if (r != LNV_OK) return r;
    slash = strrchr(norm_path, '/');
    if (slash != NULL) {
        size_t bl = (size_t)(slash - norm_path);
        if (bl + 1u > out_cap) return LNV_ERR_LIMIT_EXCEEDED;
        memcpy(out_buf, norm_path, bl);
        out_buf[bl] = '\0';
    }
    return LNV_OK;
}

LnvResult lnv_mi_resolve_opts_(const LnvModelImportOptions *in_opts, LnvMiResolvedOpts_ *out_opts)
{
    LnvModelImportOptions def = lnv_model_import_options_init();
    const LnvModelImportOptions *o = in_opts != NULL ? in_opts : &def;
    if (out_opts == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (o->size < sizeof(LnvModelImportOptions)) return LNV_ERR_INVALID_ARGUMENT;

    if (o->max_file_bytes > LNV_MI_MAX_FILE_BYTES_ ||
        o->max_memory_budget_bytes > LNV_MI_MAX_MEM_BUDGET_ ||
        o->max_vertices > LNV_MI_MAX_VERTICES_ ||
        o->max_indices > LNV_MI_MAX_INDICES_ ||
        o->max_nodes > LNV_MI_MAX_NODES_ ||
        o->max_depth > LNV_MI_MAX_DEPTH_ ||
        o->max_meshes > LNV_MI_MAX_MESHES_ ||
        o->max_materials > LNV_MI_MAX_MATERIALS_ ||
        o->max_textures > LNV_MI_MAX_TEXTURES_) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    memset(out_opts, 0, sizeof(*out_opts));
    out_opts->allow_external_files = o->allow_external_files;
    out_opts->decode_textures = o->decode_textures;
    out_opts->generate_missing_normals = o->generate_missing_normals;
    out_opts->generate_missing_tangents = o->generate_missing_tangents;
    out_opts->retain_mesh_cpu_copy = o->retain_mesh_cpu_copy;
    out_opts->parent_node = o->parent_node;

    out_opts->max_file_bytes = o->max_file_bytes != 0u ? o->max_file_bytes : LNV_MI_DEF_FILE_BYTES_;
    out_opts->max_memory_budget_bytes =
        o->max_memory_budget_bytes != 0u ? o->max_memory_budget_bytes : LNV_MI_DEF_MEM_BUDGET_;
    out_opts->max_vertices = o->max_vertices != 0u ? o->max_vertices : LNV_MI_DEF_VERTICES_;
    out_opts->max_indices = o->max_indices != 0u ? o->max_indices : LNV_MI_DEF_INDICES_;
    out_opts->max_nodes = o->max_nodes != 0u ? o->max_nodes : LNV_MI_MAX_NODES_;
    out_opts->max_depth = o->max_depth != 0u ? o->max_depth : LNV_MI_MAX_DEPTH_;
    out_opts->max_meshes = o->max_meshes != 0u ? o->max_meshes : LNV_MI_MAX_MESHES_;
    out_opts->max_materials = o->max_materials != 0u ? o->max_materials : LNV_MI_MAX_MATERIALS_;
    out_opts->max_textures = o->max_textures != 0u ? o->max_textures : LNV_MI_MAX_TEXTURES_;
    return LNV_OK;
}

void lnv_mi_write_stats_(const LnvMiTracker_ *tr, LnvModelImportStats *out_stats)
{
    LnvModelImportStats st;
    uint32_t caller_sz, copy_sz;
    if (tr == NULL || out_stats == NULL) return;
    caller_sz = out_stats->size;
    if (caller_sz < sizeof(uint32_t)) return;

    memset(&st, 0, sizeof(st));
    copy_sz = caller_sz < (uint32_t)sizeof(st) ? caller_sz : (uint32_t)sizeof(st);
    st.size = copy_sz;
    st.nodes_created = (uint32_t)tr->nodes.count;
    st.meshes_created = (uint32_t)tr->meshes.count;
    st.materials_created = (uint32_t)tr->materials.count;
    st.textures_created = (uint32_t)tr->textures.count;
    st.textures_skipped_no_image = tr->textures_skipped_no_image;
    st.skins_created = (uint32_t)tr->skins.count;
    st.clips_created = (uint32_t)tr->clips.count;
    st.vertices_total = tr->vertices_total;
    st.triangles_total = tr->triangles_total;
    memcpy(out_stats, &st, copy_sz);
}

LnvResult lnv_mi_tracker_init_(LnvMiTracker_ *tr, LnvScene3D *scene, const LnvMiResolvedOpts_ *opts)
{
    if (tr == NULL || scene == NULL || opts == NULL) return LNV_ERR_INVALID_ARGUMENT;
    memset(tr, 0, sizeof(*tr));
    tr->scene = scene;
    tr->r3d = lnv_s3d_get_r3d_(scene);
    tr->ctx = lnv_s3d_get_context_(scene);
    tr->alloc = lnv_s3d_get_allocator_(scene);
    tr->dev = tr->r3d != NULL ? lnv_r3d_get_device_(tr->r3d) : NULL;
    tr->opts = *opts;

    lnv_vec_init(&tr->nodes, tr->alloc, sizeof(LnvS3dNode), LNV_ALIGNOF(LnvS3dNode));
    lnv_vec_init(&tr->skins, tr->alloc, sizeof(LnvS3dSkin), LNV_ALIGNOF(LnvS3dSkin));
    lnv_vec_init(&tr->clips, tr->alloc, sizeof(LnvS3dClip), LNV_ALIGNOF(LnvS3dClip));
    lnv_vec_init(&tr->materials, tr->alloc, sizeof(LnvR3dMaterial), LNV_ALIGNOF(LnvR3dMaterial));
    lnv_vec_init(&tr->meshes, tr->alloc, sizeof(LnvR3dMesh), LNV_ALIGNOF(LnvR3dMesh));
    lnv_vec_init(&tr->textures, tr->alloc, sizeof(LnvGpuTexture), LNV_ALIGNOF(LnvGpuTexture));
    lnv_vec_init(&tr->samplers, tr->alloc, sizeof(LnvGpuSampler), LNV_ALIGNOF(LnvGpuSampler));
    return LNV_OK;
}

void lnv_mi_tracker_free_arrays_(LnvMiTracker_ *tr)
{
    if (tr == NULL) return;
    lnv_vec_destroy(&tr->nodes);
    lnv_vec_destroy(&tr->skins);
    lnv_vec_destroy(&tr->clips);
    lnv_vec_destroy(&tr->materials);
    lnv_vec_destroy(&tr->meshes);
    lnv_vec_destroy(&tr->textures);
    lnv_vec_destroy(&tr->samplers);
}

void lnv_mi_tracker_rollback_(LnvMiTracker_ *tr)
{
    size_t i;
    if (tr == NULL || tr->scene == NULL) return;

    i = tr->clips.count;
    while (i > 0u) {
        --i;
        lnv_s3d_clip_destroy(tr->scene, *(const LnvS3dClip *)lnv_vec_at(&tr->clips, i));
    }
    i = tr->skins.count;
    while (i > 0u) {
        --i;
        lnv_s3d_skin_destroy(tr->scene, *(const LnvS3dSkin *)lnv_vec_at(&tr->skins, i));
    }
    i = tr->nodes.count;
    while (i > 0u) {
        --i;
        lnv_s3d_node_destroy(tr->scene, *(const LnvS3dNode *)lnv_vec_at(&tr->nodes, i));
    }
    if (tr->root_node.id != 0u) {
        lnv_s3d_node_destroy(tr->scene, tr->root_node);
        tr->root_node.id = 0u;
    }
    if (tr->r3d != NULL) {
        i = tr->materials.count;
        while (i > 0u) {
            --i;
            lnv_r3d_material_destroy(tr->r3d, *(const LnvR3dMaterial *)lnv_vec_at(&tr->materials, i));
        }
        i = tr->meshes.count;
        while (i > 0u) {
            --i;
            lnv_r3d_mesh_destroy(tr->r3d, *(const LnvR3dMesh *)lnv_vec_at(&tr->meshes, i));
        }
    }
    if (tr->dev != NULL) {
        i = tr->samplers.count;
        while (i > 0u) {
            --i;
            lnv_gpu_sampler_destroy(tr->dev, *(const LnvGpuSampler *)lnv_vec_at(&tr->samplers, i));
        }
        i = tr->textures.count;
        while (i > 0u) {
            --i;
            lnv_gpu_texture_destroy(tr->dev, *(const LnvGpuTexture *)lnv_vec_at(&tr->textures, i));
        }
    }
    lnv_mi_tracker_free_arrays_(tr);
}

LnvResult lnv_mi_tracker_finalize_(LnvMiTracker_ *tr, LnvS3dAsset *out_asset, LnvModelImportStats *out_stats)
{
    LnvResult r;
    if (tr == NULL || out_asset == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_s3d_asset_create_(
        tr->scene,
        tr->root_node,
        (const LnvS3dNode *)tr->nodes.data, (uint32_t)tr->nodes.count,
        (const LnvS3dSkin *)tr->skins.data, (uint32_t)tr->skins.count,
        (const LnvS3dClip *)tr->clips.data, (uint32_t)tr->clips.count,
        (const LnvR3dMaterial *)tr->materials.data, (uint32_t)tr->materials.count,
        (const LnvR3dMesh *)tr->meshes.data, (uint32_t)tr->meshes.count,
        (const LnvGpuTexture *)tr->textures.data, (uint32_t)tr->textures.count,
        (const LnvGpuSampler *)tr->samplers.data, (uint32_t)tr->samplers.count,
        out_asset);
    if (r != LNV_OK) {
        lnv_mi_tracker_rollback_(tr);
        return r;
    }
    lnv_mi_write_stats_(tr, out_stats);
    lnv_mi_tracker_free_arrays_(tr);
    return LNV_OK;
}

LnvResult lnv_mi_push_node_(LnvMiTracker_ *tr, LnvS3dNode h) { return lnv_vec_push(&tr->nodes, &h); }
LnvResult lnv_mi_push_skin_(LnvMiTracker_ *tr, LnvS3dSkin h) { return lnv_vec_push(&tr->skins, &h); }
LnvResult lnv_mi_push_clip_(LnvMiTracker_ *tr, LnvS3dClip h) { return lnv_vec_push(&tr->clips, &h); }
LnvResult lnv_mi_push_material_(LnvMiTracker_ *tr, LnvR3dMaterial h) { return lnv_vec_push(&tr->materials, &h); }
LnvResult lnv_mi_push_mesh_(LnvMiTracker_ *tr, LnvR3dMesh h) { return lnv_vec_push(&tr->meshes, &h); }
LnvResult lnv_mi_push_texture_(LnvMiTracker_ *tr, LnvGpuTexture h) { return lnv_vec_push(&tr->textures, &h); }
LnvResult lnv_mi_push_sampler_(LnvMiTracker_ *tr, LnvGpuSampler h) { return lnv_vec_push(&tr->samplers, &h); }

static int mi_hex_val_(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static bool mi_has_uri_scheme_(const char *s)
{
    size_t i = 0u;
    if (s == NULL) return false;
    while (s[i] != '\0') {
        char c = s[i];
        if (c == ':') return i > 0u;
        if (c == '/' || c == '\\') return false;
        i++;
    }
    return false;
}

LnvResult lnv_mi_sanitize_rel_path_(const char *base_dir, const char *rel_path, char *out_buf, size_t out_cap)
{
    char combined[1024];
    char joined[1024];
    size_t norm_len = 0u;
    LnvResult r;
    if (rel_path == NULL || rel_path[0] == '\0' || out_buf == NULL || out_cap == 0u) return LNV_ERR_INVALID_ARGUMENT;
    if (mi_has_uri_scheme_(rel_path)) return LNV_ERR_INVALID_DATA;

    /* Normalize relative path alone first to reject leading slash, '..', drive letters, UNC, reserved names. */
    r = lnv_path_normalize(rel_path, strlen(rel_path), combined, sizeof(combined), &norm_len);
    if (r != LNV_OK) return LNV_ERR_INVALID_DATA;

    if (base_dir != NULL && base_dir[0] != '\0') {
        char norm_base[512];
        size_t bl, cl;
        if (lnv_path_normalize(base_dir, strlen(base_dir), norm_base, sizeof(norm_base), &norm_len) != LNV_OK) {
            return LNV_ERR_INVALID_DATA;
        }
        bl = strlen(norm_base);
        cl = strlen(combined);
        if (bl + 1u + cl + 1u > sizeof(joined)) return LNV_ERR_LIMIT_EXCEEDED;
        memcpy(joined, norm_base, bl);
        joined[bl] = '/';
        memcpy(joined + bl + 1u, combined, cl + 1u);
        if (lnv_path_normalize(joined, strlen(joined), out_buf, out_cap, &norm_len) != LNV_OK) {
            return LNV_ERR_INVALID_DATA;
        }
    } else {
        size_t cl = strlen(combined);
        if (cl + 1u > out_cap) return LNV_ERR_LIMIT_EXCEEDED;
        memcpy(out_buf, combined, cl + 1u);
    }
    return LNV_OK;
}

LnvResult lnv_mi_sanitize_uri_path_(const char *base_dir, const char *uri, char *out_buf, size_t out_cap)
{
    char decoded[1024];
    size_t di = 0u, ui = 0u;
    if (uri == NULL || uri[0] == '\0' || out_buf == NULL || out_cap == 0u) return LNV_ERR_INVALID_ARGUMENT;
    if (mi_has_uri_scheme_(uri)) return LNV_ERR_INVALID_DATA;

    while (uri[ui] != '\0') {
        unsigned char ch = (unsigned char)uri[ui];
        if (ch == '%') {
            int h1 = mi_hex_val_(uri[ui + 1u]);
            int h2 = (h1 >= 0) ? mi_hex_val_(uri[ui + 2u]) : -1;
            int val;
            if (h1 < 0 || h2 < 0) return LNV_ERR_INVALID_DATA;
            val = (h1 << 4) | h2;
            if (val == 0) return LNV_ERR_INVALID_DATA; /* Reject %00 NUL byte */
            ch = (unsigned char)val;
            ui += 3u;
        } else {
            ui++;
        }
        if (di + 1u >= sizeof(decoded)) return LNV_ERR_LIMIT_EXCEEDED;
        decoded[di++] = (char)ch;
    }
    decoded[di] = '\0';
    return lnv_mi_sanitize_rel_path_(base_dir, decoded, out_buf, out_cap);
}

LnvResult lnv_mi_read_sandbox_file_(const LnvFileSystem *fs, const char *path, uint64_t max_bytes,
                                    const LnvAllocator *alloc, void **out_data, size_t *out_size)
{
    char norm_path[1024];
    LnvFile *file = NULL;
    uint64_t file_sz = 0u;
    uint8_t *buf = NULL;
    size_t read_total = 0u;
    LnvResult r;

    if (out_data != NULL) *out_data = NULL;
    if (out_size != NULL) *out_size = 0u;
    if (fs == NULL || fs->open_read == NULL || fs->read == NULL || fs->close == NULL ||
        path == NULL || out_data == NULL || out_size == NULL) return LNV_ERR_INVALID_ARGUMENT;

    r = lnv_mi_sanitize_rel_path_(NULL, path, norm_path, sizeof(norm_path));
    if (r != LNV_OK) return r;

    r = fs->open_read(fs->user, norm_path, &file);
    if (r != LNV_OK) return r;

    if (fs->file_size != NULL && fs->file_size(fs->user, file, &file_sz) == LNV_OK) {
        if (file_sz > max_bytes) {
            fs->close(fs->user, file);
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        if (file_sz > (uint64_t)SIZE_MAX) {
            fs->close(fs->user, file);
            return LNV_ERR_LIMIT_EXCEEDED;
        }
    }

    if (file_sz > 0u) {
        size_t cap = (size_t)file_sz;
        buf = (uint8_t *)lnv_alloc(alloc, cap, 16u);
        if (buf == NULL) {
            fs->close(fs->user, file);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        while (read_total < cap) {
            size_t got = 0u;
            r = fs->read(fs->user, file, buf + read_total, cap - read_total, &got);
            if (r != LNV_OK) {
                lnv_free(alloc, buf, cap, 16u);
                fs->close(fs->user, file);
                return r;
            }
            if (got == 0u) break;
            read_total += got;
        }
        /* Reject short reads instead of returning read_total < cap (sized-free mismatch, 39#3). */
        if (read_total != cap) {
            lnv_free(alloc, buf, cap, 16u);
            fs->close(fs->user, file);
            return LNV_ERR_IO;
        }
    } else {
        size_t cap = 4096u;
        buf = (uint8_t *)lnv_alloc(alloc, cap, 16u);
        if (buf == NULL) {
            fs->close(fs->user, file);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        for (;;) {
            size_t got = 0u;
            if (read_total == cap) {
                size_t next_cap = cap * 2u;
                uint8_t *nb;
                if ((uint64_t)next_cap > max_bytes) next_cap = (size_t)max_bytes + 1u;
                if (next_cap <= cap) {
                    lnv_free(alloc, buf, cap, 16u);
                    fs->close(fs->user, file);
                    return LNV_ERR_LIMIT_EXCEEDED;
                }
                nb = (uint8_t *)lnv_realloc(alloc, buf, cap, next_cap, 16u);
                if (nb == NULL) {
                    lnv_free(alloc, buf, cap, 16u);
                    fs->close(fs->user, file);
                    return LNV_ERR_OUT_OF_MEMORY;
                }
                buf = nb;
                cap = next_cap;
            }
            r = fs->read(fs->user, file, buf + read_total, cap - read_total, &got);
            if (r != LNV_OK) {
                lnv_free(alloc, buf, cap, 16u);
                fs->close(fs->user, file);
                return r;
            }
            if (got == 0u) break;
            read_total += got;
            if ((uint64_t)read_total > max_bytes) {
                lnv_free(alloc, buf, cap, 16u);
                fs->close(fs->user, file);
                return LNV_ERR_LIMIT_EXCEEDED;
            }
        }
        if (read_total > 0u && read_total < cap) {
            uint8_t *shrunk = (uint8_t *)lnv_realloc(alloc, buf, cap, read_total, 16u);
            if (shrunk == NULL) {
                /* Do not return a larger block under *out_size = read_total (sized-free mismatch, 32#6). */
                lnv_free(alloc, buf, cap, 16u);
                fs->close(fs->user, file);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            buf = shrunk;
        } else if (read_total == 0u) {
            lnv_free(alloc, buf, cap, 16u);
            buf = NULL;
        }
    }

    fs->close(fs->user, file);
    *out_data = buf;
    *out_size = read_total;
    return LNV_OK;
}

LnvResult lnv_mi_upload_image_bytes_(LnvMiTracker_ *tr, const void *encoded_bytes, size_t byte_len,
                                     bool srgb, LnvGpuTexture *out_tex)
{
    if (out_tex != NULL) out_tex->id = 0u;
    if (tr == NULL || out_tex == NULL || encoded_bytes == NULL || byte_len == 0u) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (!tr->opts.decode_textures) {
        tr->textures_skipped_no_image++;
        return LNV_OK;
    }
#if defined(LNV_MODEL_IMPORT_HAS_IMAGE)
    {
        LnvImage img;
        LnvImageDecodeDesc idesc;
        LnvGpuTextureDesc td;
        LnvGpuTexture tex = {0};
        LnvResult r;
        if (tr->dev == NULL) return LNV_ERR_PRECONDITION;
        memset(&idesc, 0, sizeof(idesc));
        idesc.size = (uint32_t)sizeof(idesc);
        memset(&img, 0, sizeof(img));
        r = lnv_image_decode(tr->ctx, encoded_bytes, byte_len, &idesc, &img);
        if (r != LNV_OK) return r;

        if (tr->textures.count >= tr->opts.max_textures) {
            lnv_image_free(&img);
            return LNV_ERR_LIMIT_EXCEEDED;
        }

        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.format = srgb ? LNV_GPU_FORMAT_RGBA8_UNORM_SRGB : LNV_GPU_FORMAT_RGBA8_UNORM;
        td.width = img.width;
        td.height = img.height;
        td.mip_levels = 1u;
        td.sample_count = 1u;
        td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;

        LnvGpuTextureData tdata;
        tdata.data = img.pixels;
        tdata.row_pitch = img.stride;
        r = lnv_gpu_texture_create(tr->dev, &td, &tdata, &tex);
        if (r == LNV_OK) {
            r = lnv_mi_push_texture_(tr, tex);
            if (r != LNV_OK) lnv_gpu_texture_destroy(tr->dev, tex);
        }
        lnv_image_free(&img);
        if (r != LNV_OK) return r;
        *out_tex = tex;
        return LNV_OK;
    }
#else
    (void)srgb;
    tr->textures_skipped_no_image++;
    return LNV_OK;
#endif
}

void lnv_mi_compute_flat_normals_(const LnvVec3 *pos, uint32_t vcount, const uint32_t *idx, uint32_t icount,
                                  LnvVec3 *out_normals)
{
    uint32_t i;
    if (pos == NULL || out_normals == NULL || vcount == 0u) return;
    memset(out_normals, 0, (size_t)vcount * sizeof(LnvVec3));
    for (i = 0u; i + 2u < icount; i += 3u) {
        uint32_t i0 = idx[i + 0u], i1 = idx[i + 1u], i2 = idx[i + 2u];
        LnvVec3 e1, e2, fn;
        if (i0 >= vcount || i1 >= vcount || i2 >= vcount) continue;
        e1 = lnv_vec3_sub(pos[i1], pos[i0]);
        e2 = lnv_vec3_sub(pos[i2], pos[i0]);
        fn = lnv_vec3_cross(e1, e2);
        if (isfinite(fn.x) && isfinite(fn.y) && isfinite(fn.z)) {
            out_normals[i0] = lnv_vec3_add(out_normals[i0], fn);
            out_normals[i1] = lnv_vec3_add(out_normals[i1], fn);
            out_normals[i2] = lnv_vec3_add(out_normals[i2], fn);
        }
    }
    for (i = 0u; i < vcount; ++i) {
        float len = sqrtf(lnv_vec3_dot(out_normals[i], out_normals[i]));
        if (isfinite(len) && len > 1e-12f) {
            out_normals[i] = lnv_vec3_scale(out_normals[i], 1.0f / len);
        } else {
            out_normals[i] = lnv_vec3(0.0f, 1.0f, 0.0f);
        }
    }
}

LnvResult lnv_mi_compute_tangents_(const LnvVec3 *pos, const LnvVec3 *nrm, const LnvVec2 *uv0,
                                   uint32_t vcount, uint32_t v_base,
                                   const uint32_t *idx, uint32_t icount,
                                   LnvVec4 *out_tangents, const LnvAllocator *alloc)
{
    size_t vec_bytes = 0u;
    LnvVec3 *tan1 = NULL;
    LnvVec3 *tan2 = NULL;
    uint32_t i;

    if (pos == NULL || nrm == NULL || uv0 == NULL || out_tangents == NULL || alloc == NULL || vcount == 0u) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (lnv_mul_overflow_size((size_t)vcount, sizeof(LnvVec3), &vec_bytes)) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    tan1 = (LnvVec3 *)lnv_alloc(alloc, vec_bytes, LNV_ALIGNOF(LnvVec3));
    if (tan1 == NULL) return LNV_ERR_OUT_OF_MEMORY;
    tan2 = (LnvVec3 *)lnv_alloc(alloc, vec_bytes, LNV_ALIGNOF(LnvVec3));
    if (tan2 == NULL) {
        lnv_free(alloc, tan1, vec_bytes, LNV_ALIGNOF(LnvVec3));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(tan1, 0, vec_bytes);
    memset(tan2, 0, vec_bytes);

    if (idx != NULL) {
        for (i = 0u; i + 2u < icount; i += 3u) {
            uint32_t r0 = idx[i + 0u], r1 = idx[i + 1u], r2 = idx[i + 2u];
            uint32_t i0, i1, i2;
            double e1x, e1y, e1z, e2x, e2y, e2z;
            double du1, dv1, du2, dv2, det, inv_det;
            float tx, ty, tz, bx, by, bz;
            if (r0 < v_base || r1 < v_base || r2 < v_base) continue;
            i0 = r0 - v_base; i1 = r1 - v_base; i2 = r2 - v_base;
            if (i0 >= vcount || i1 >= vcount || i2 >= vcount) continue;

            e1x = (double)pos[i1].x - (double)pos[i0].x;
            e1y = (double)pos[i1].y - (double)pos[i0].y;
            e1z = (double)pos[i1].z - (double)pos[i0].z;
            e2x = (double)pos[i2].x - (double)pos[i0].x;
            e2y = (double)pos[i2].y - (double)pos[i0].y;
            e2z = (double)pos[i2].z - (double)pos[i0].z;
            du1 = (double)uv0[i1].x - (double)uv0[i0].x;
            dv1 = (double)uv0[i1].y - (double)uv0[i0].y;
            du2 = (double)uv0[i2].x - (double)uv0[i0].x;
            dv2 = (double)uv0[i2].y - (double)uv0[i0].y;

            det = du1 * dv2 - du2 * dv1;
            if (!isfinite(det) || fabs(det) <= 1e-20) continue;
            inv_det = 1.0 / det;
            tx = (float)((dv2 * e1x - dv1 * e2x) * inv_det);
            ty = (float)((dv2 * e1y - dv1 * e2y) * inv_det);
            tz = (float)((dv2 * e1z - dv1 * e2z) * inv_det);
            bx = (float)((du1 * e2x - du2 * e1x) * inv_det);
            by = (float)((du1 * e2y - du2 * e1y) * inv_det);
            bz = (float)((du1 * e2z - du2 * e1z) * inv_det);
            if (!isfinite(tx) || !isfinite(ty) || !isfinite(tz) ||
                !isfinite(bx) || !isfinite(by) || !isfinite(bz)) {
                continue;
            }
            {
                LnvVec3 tv = lnv_vec3(tx, ty, tz);
                LnvVec3 bv = lnv_vec3(bx, by, bz);
                LnvVec3 s0 = lnv_vec3_add(tan1[i0], tv);
                LnvVec3 s1 = lnv_vec3_add(tan1[i1], tv);
                LnvVec3 s2 = lnv_vec3_add(tan1[i2], tv);
                LnvVec3 b0 = lnv_vec3_add(tan2[i0], bv);
                LnvVec3 b1 = lnv_vec3_add(tan2[i1], bv);
                LnvVec3 b2 = lnv_vec3_add(tan2[i2], bv);
                if (isfinite(s0.x) && isfinite(s0.y) && isfinite(s0.z) &&
                    isfinite(s1.x) && isfinite(s1.y) && isfinite(s1.z) &&
                    isfinite(s2.x) && isfinite(s2.y) && isfinite(s2.z) &&
                    isfinite(b0.x) && isfinite(b0.y) && isfinite(b0.z) &&
                    isfinite(b1.x) && isfinite(b1.y) && isfinite(b1.z) &&
                    isfinite(b2.x) && isfinite(b2.y) && isfinite(b2.z)) {
                    tan1[i0] = s0; tan1[i1] = s1; tan1[i2] = s2;
                    tan2[i0] = b0; tan2[i1] = b1; tan2[i2] = b2;
                }
            }
        }
    }

    for (i = 0u; i < vcount; ++i) {
        LnvVec3 n = nrm[i];
        float nlen = sqrtf(lnv_vec3_dot(n, n));
        LnvVec3 t = tan1[i];
        float ndott;
        LnvVec3 t_orth;
        float tlen;

        if (!isfinite(nlen) || nlen <= 1e-8f) {
            n = lnv_vec3(0.0f, 1.0f, 0.0f);
        } else {
            n = lnv_vec3_scale(n, 1.0f / nlen);
        }

        ndott = lnv_vec3_dot(n, t);
        t_orth = lnv_vec3_sub(t, lnv_vec3_scale(n, ndott));
        tlen = sqrtf(lnv_vec3_dot(t_orth, t_orth));
        if (isfinite(tlen) && tlen > 1e-8f) {
            /* glTF V axis points down, while normal-map green points up (-dP/dV); shaders use cross(N, T) * w. */
            float w = (lnv_vec3_dot(lnv_vec3_cross(n, t_orth), tan2[i]) < 0.0f) ? 1.0f : -1.0f;
            t_orth = lnv_vec3_scale(t_orth, 1.0f / tlen);
            out_tangents[i].x = t_orth.x;
            out_tangents[i].y = t_orth.y;
            out_tangents[i].z = t_orth.z;
            out_tangents[i].w = w;
        } else {
            LnvVec3 axis = (fabsf(n.y) < 0.9f) ? lnv_vec3(0.0f, 1.0f, 0.0f) : lnv_vec3(1.0f, 0.0f, 0.0f);
            LnvVec3 fb = lnv_vec3_cross(axis, n);
            float flen = sqrtf(lnv_vec3_dot(fb, fb));
            if (isfinite(flen) && flen > 1e-8f) {
                fb = lnv_vec3_scale(fb, 1.0f / flen);
            } else {
                fb = lnv_vec3(1.0f, 0.0f, 0.0f);
            }
            out_tangents[i].x = fb.x;
            out_tangents[i].y = fb.y;
            out_tangents[i].z = fb.z;
            out_tangents[i].w = 1.0f;
        }
    }

    lnv_free(alloc, tan2, vec_bytes, LNV_ALIGNOF(LnvVec3));
    lnv_free(alloc, tan1, vec_bytes, LNV_ALIGNOF(LnvVec3));
    return LNV_OK;
}

LnvResult lnv_model_import_fs(LnvScene3D *scene, const LnvFileSystem *fs, const char *path,
                              const LnvModelImportOptions *opts,
                              LnvS3dAsset *out_asset, LnvModelImportStats *out_stats)
{
    LnvMiResolvedOpts_ ropts;
    void *data = NULL;
    size_t sz = 0u;
    const LnvAllocator *alloc;
    LnvResult r;
    const uint8_t *bytes;
    size_t i = 0u;
    bool is_glb = false, is_json = false;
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

    bytes = (const uint8_t *)data;
    if (sz >= 4u && bytes[0] == 0x67u && bytes[1] == 0x6Cu && bytes[2] == 0x54u && bytes[3] == 0x46u) {
        is_glb = true;
    } else {
        while (i < sz && (bytes[i] == ' ' || bytes[i] == '\t' || bytes[i] == '\r' || bytes[i] == '\n')) i++;
        if (i < sz && bytes[i] == '{') is_json = true;
    }

    if (is_glb || is_json) {
        r = lnv_model_import_gltf_memory(scene, data, sz, fs, base_dir, opts, out_asset, out_stats);
    } else {
        r = lnv_model_import_obj_memory(scene, data, sz, fs, base_dir, opts, out_asset, out_stats);
    }

    if (data != NULL) lnv_free(alloc, data, sz, 16u);
    return r;
}
