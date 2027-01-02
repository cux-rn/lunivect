/*
 * Lunivect tests - Ext::ModelImport unit & integration tests (T6-S3D-01 Part 3, ADR-0022, RFC-0024 §4).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/ext/model_import.h"
#include "lunivect/gpu.h"
#include "lunivect/render3d.h"
#include "lunivect/scene3d.h"

#include <locale.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct MiCountAlloc_ {
    LnvAllocator iface;
    uint64_t live_bytes;
} MiCountAlloc_;

static void *mi_ca_alloc_(void *u, size_t sz, size_t align)
{
    MiCountAlloc_ *c = (MiCountAlloc_ *)u;
    void *p;
    (void)align;
    p = calloc(1u, sz > 0u ? sz : 1u);
    if (p != NULL) c->live_bytes += (uint64_t)sz;
    return p;
}

static void *mi_ca_realloc_(void *u, void *ptr, size_t old_sz, size_t new_sz, size_t align)
{
    MiCountAlloc_ *c = (MiCountAlloc_ *)u;
    void *p;
    (void)align;
    p = realloc(ptr, new_sz > 0u ? new_sz : 1u);
    if (p != NULL) {
        if (c->live_bytes >= (uint64_t)old_sz) c->live_bytes -= (uint64_t)old_sz;
        c->live_bytes += (uint64_t)new_sz;
    }
    return p;
}

static void mi_ca_free_(void *u, void *ptr, size_t sz, size_t align)
{
    MiCountAlloc_ *c = (MiCountAlloc_ *)u;
    (void)align;
    if (ptr == NULL) return;
    if (c->live_bytes >= (uint64_t)sz) c->live_bytes -= (uint64_t)sz;
    free(ptr);
}

typedef struct MiFx_ {
    LnvContext *ctx;
    LnvGpuDevice *dev;
    LnvRender3D *r3d;
    LnvScene3D *scene;
    MiCountAlloc_ alloc;
} MiFx_;

static bool mi_fx_init_ex_(MiFx_ *f, uint32_t ctx_flags)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvGpuBackend order[4] = {
        LNV_GPU_BACKEND_D3D11, LNV_GPU_BACKEND_D3D12, LNV_GPU_BACKEND_VULKAN, LNV_GPU_BACKEND_METAL
    };
    uint32_t i;

    memset(f, 0, sizeof(*f));
    f->alloc.iface = lnv_allocator_init();
    f->alloc.iface.alloc = mi_ca_alloc_;
    f->alloc.iface.realloc = mi_ca_realloc_;
    f->alloc.iface.free = mi_ca_free_;
    f->alloc.iface.user = &f->alloc;
    cd.allocator = &f->alloc.iface;
    cd.flags |= ctx_flags;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK) return false;

    for (i = 0u; i < 4u; ++i) {
        gd.backend = order[i];
#if defined(__APPLE__) || defined(__ANDROID__)
        gd.flags = 0u;
#else
        gd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
        if (lnv_gpu_device_create(f->ctx, &gd, &f->dev) == LNV_OK) break;
    }
    if (f->dev == NULL) {
        lnv_context_destroy(f->ctx);
        f->ctx = NULL;
        return false;
    }
    if (lnv_r3d_create(f->dev, NULL, &f->r3d) != LNV_OK ||
        lnv_s3d_create(f->r3d, NULL, &f->scene) != LNV_OK) {
        if (f->r3d) lnv_r3d_destroy(f->r3d);
        lnv_gpu_device_destroy(f->dev);
        lnv_context_destroy(f->ctx);
        memset(f, 0, sizeof(*f));
        return false;
    }
    return true;
}

static bool mi_fx_init_(MiFx_ *f)
{
    return mi_fx_init_ex_(f, 0u);
}

static void mi_fx_destroy_(MiFx_ *f)
{
    if (f->scene) lnv_s3d_destroy(f->scene);
    if (f->r3d) lnv_r3d_destroy(f->r3d);
    if (f->dev) lnv_gpu_device_destroy(f->dev);
    if (f->ctx) lnv_context_destroy(f->ctx);
    LNV_CHECK(f->alloc.live_bytes == 0u);
}

/* Minimal in-memory LnvFileSystem for sandboxed FS tests. */
typedef struct MiMemEntry_ {
    const char *name;
    const void *data;
    size_t size;
} MiMemEntry_;

typedef struct MiMemFs_ {
    const MiMemEntry_ *entries;
    size_t count;
} MiMemFs_;

typedef struct MiMemFile_ {
    const uint8_t *data;
    size_t size;
    size_t cursor;
} MiMemFile_;

static LnvResult mi_mfs_open_(void *user, const char *path, LnvFile **out_f)
{
    const MiMemFs_ *m = (const MiMemFs_ *)user;
    size_t i;
    for (i = 0u; i < m->count; ++i) {
        if (strcmp(m->entries[i].name, path) == 0) {
            MiMemFile_ *mf = (MiMemFile_ *)calloc(1u, sizeof(MiMemFile_));
            if (!mf) return LNV_ERR_OUT_OF_MEMORY;
            mf->data = (const uint8_t *)m->entries[i].data;
            mf->size = m->entries[i].size;
            *out_f = (LnvFile *)mf;
            return LNV_OK;
        }
    }
    return LNV_ERR_NOT_FOUND;
}

static void mi_mfs_close_(void *user, LnvFile *file)
{
    (void)user;
    free(file);
}

static LnvResult mi_mfs_read_(void *user, LnvFile *file, void *buf, size_t cap, size_t *out_n)
{
    MiMemFile_ *mf = (MiMemFile_ *)file;
    size_t rem = mf->size - mf->cursor;
    size_t n = cap < rem ? cap : rem;
    (void)user;
    if (n > 0u) memcpy(buf, mf->data + mf->cursor, n);
    mf->cursor += n;
    *out_n = n;
    return LNV_OK;
}

static LnvResult mi_mfs_size_(void *user, LnvFile *file, uint64_t *out_sz)
{
    MiMemFile_ *mf = (MiMemFile_ *)file;
    (void)user;
    *out_sz = (uint64_t)mf->size;
    return LNV_OK;
}

static LnvFileSystem mi_make_mem_fs_(const MiMemFs_ *m)
{
    LnvFileSystem fs = lnv_file_system_init();
    fs.user = (void *)(uintptr_t)m;
    fs.open_read = mi_mfs_open_;
    fs.close = mi_mfs_close_;
    fs.read = mi_mfs_read_;
    fs.file_size = mi_mfs_size_;
    return fs;
}

static void test_mi_gltf_asset_lifecycle(void)
{
    /* Triangle (3 verts) + 1 node + 1 material + 1 animation clip via data: URI. */
    static const char k_gltf[] =
        "{"
        "\"asset\":{\"version\":\"2.0\"},"
        "\"scene\":0,"
        "\"scenes\":[{\"nodes\":[0]}],"
        "\"nodes\":[{\"mesh\":0,\"name\":\"tri\"}],"
        "\"materials\":[{\"name\":\"m0\",\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.2,0.8,0.3,1.0]}}],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"material\":0}]}],"
        "\"animations\":[{\"name\":\"slide\",\"channels\":[{\"sampler\":0,\"target\":{\"node\":0,\"path\":\"translation\"}}],"
        "\"samplers\":[{\"input\":1,\"output\":2,\"interpolation\":\"LINEAR\"}]}],"
        "\"buffers\":[{\"byteLength\":68,"
        "\"uri\":\"data:application/octet-stream;base64,"
        "AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAAAAAAAAAAgD8AAAAAAAAAAAAAAAAAAABAAAAAAAAAAAA=\"}],"
        "\"bufferViews\":["
        "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},"
        "{\"buffer\":0,\"byteOffset\":36,\"byteLength\":8},"
        "{\"buffer\":0,\"byteOffset\":44,\"byteLength\":24}"
        "],"
        "\"accessors\":["
        "{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\",\"min\":[0,0,0],\"max\":[1,1,0]},"
        "{\"bufferView\":1,\"componentType\":5126,\"count\":2,\"type\":\"SCALAR\",\"min\":[0],\"max\":[1]},"
        "{\"bufferView\":2,\"componentType\":5126,\"count\":2,\"type\":\"VEC3\"}"
        "]"
        "}";

    MiFx_ f;
    LnvModelImportOptions opts = lnv_model_import_options_init();
    LnvModelImportStats stats = lnv_model_import_stats_init();
    LnvS3dAsset asset = {0};
    LnvS3dNode root = {0};
    LnvR3dBounds bounds;
    uint32_t clip_cnt = 0u;
    LnvS3dClip clip = {0};

    LNV_REQUIRE(mi_fx_init_(&f));
    LNV_REQUIRE(lnv_model_import_gltf_memory(
        f.scene, k_gltf, sizeof(k_gltf) - 1u, NULL, NULL, &opts, &asset, &stats) == LNV_OK);
    LNV_CHECK(asset.id != 0u);
    LNV_CHECK(stats.nodes_created == 1u);
    LNV_CHECK(stats.meshes_created == 1u);
    LNV_CHECK(stats.materials_created == 1u);
    LNV_CHECK(stats.clips_created == 1u);
    LNV_CHECK(stats.vertices_total == 3u);
    LNV_CHECK(stats.triangles_total == 1u);

    /* Verify LnvS3dAsset queries and strict reverse destruction. */
    LNV_CHECK_OK(lnv_s3d_asset_root(f.scene, asset, &root));
    LNV_CHECK(root.id != 0u);
    LNV_CHECK_OK(lnv_s3d_asset_bounds(f.scene, asset, &bounds));
    LNV_CHECK(bounds.max.x >= 0.99f && bounds.max.y >= 0.99f);
    LNV_CHECK_OK(lnv_s3d_asset_clip_count(f.scene, asset, &clip_cnt));
    LNV_CHECK(clip_cnt == 1u);
    LNV_CHECK_OK(lnv_s3d_asset_clip_at(f.scene, asset, 0u, &clip));
    LNV_CHECK(clip.id != 0u);

    lnv_s3d_asset_destroy(f.scene, asset);
    LNV_CHECK(lnv_s3d_asset_root(f.scene, asset, &root) == LNV_ERR_STALE_HANDLE);
    mi_fx_destroy_(&f);
}

static void test_mi_obj_mtl_and_locale(void)
{
    static const char k_obj[] =
        "mtllib mat.mtl\n"
        "usemtl red\n"
        "v 0.0 0.0 0.0\n"
        "v 1.5 0.0 0.0\n"
        "v 0.0 1.5 0.0\n"
        "f 1 2 3\n";
    static const char k_mtl[] =
        "newmtl red\n"
        "Kd 0.9 0.1 0.1\n"
        "Ns 250.0\n"
        "d 1.0\n"
        "map_Kd tex.png\n";
    static const uint8_t k_dummy_png[8] = {0x89u, 'P', 'N', 'G', 0x0Du, 0x0Au, 0x1Au, 0x0Au};
    static const MiMemEntry_ entries[3] = {
        {"models/tri.obj", k_obj, sizeof(k_obj) - 1u},
        {"models/mat.mtl", k_mtl, sizeof(k_mtl) - 1u},
        {"models/tex.png", k_dummy_png, sizeof(k_dummy_png)},
    };
    MiMemFs_ mfs = {entries, 3u};
    LnvFileSystem fs = mi_make_mem_fs_(&mfs);
    MiFx_ f;
    LnvModelImportOptions opts = lnv_model_import_options_init();
    LnvModelImportStats stats = lnv_model_import_stats_init();
    LnvS3dAsset asset = {0};
    char prev_loc[64] = {0};
    const char *cur_loc = setlocale(LC_NUMERIC, NULL);

    if (cur_loc) {
        size_t l = strlen(cur_loc);
        if (l >= sizeof(prev_loc)) l = sizeof(prev_loc) - 1u;
        memcpy(prev_loc, cur_loc, l);
    }
    (void)setlocale(LC_NUMERIC, "de_DE.UTF-8");

    LNV_REQUIRE(mi_fx_init_(&f));
    opts.allow_external_files = true;
    opts.decode_textures = false;
    LNV_REQUIRE(lnv_model_import_fs(f.scene, &fs, "models/tri.obj", &opts, &asset, &stats) == LNV_OK);
    LNV_CHECK(stats.nodes_created == 1u);
    LNV_CHECK(stats.meshes_created == 1u);
    LNV_CHECK(stats.materials_created == 1u);
    LNV_CHECK(stats.textures_skipped_no_image == 1u);
    LNV_CHECK(stats.vertices_total == 3u);
    LNV_CHECK(stats.triangles_total == 1u);

    lnv_s3d_asset_destroy(f.scene, asset);
    mi_fx_destroy_(&f);
    if (prev_loc[0] != '\0') (void)setlocale(LC_NUMERIC, prev_loc);
}

static void test_mi_gltf_padded_data_uri_images(void)
{
    static const char k_gltf_pad1[] =
        "{"
        "\"asset\":{\"version\":\"2.0\"},"
        "\"scene\":0,"
        "\"scenes\":[{\"nodes\":[0]}],"
        "\"nodes\":[{\"mesh\":0}],"
        "\"images\":[{\"uri\":\"data:image/png;base64,"
        "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8DwHwAFAAH/iZk9HQAAAAF0RVh0YXXziykAAAAASUVORK5CYII=\"}],"
        "\"textures\":[{\"source\":0}],"
        "\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":0}}}],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"material\":0}]}],"
        "\"buffers\":[{\"byteLength\":36,"
        "\"uri\":\"data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAA\"}],"
        "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36}],"
        "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"}]"
        "}";
    static const char k_gltf_pad2[] =
        "{"
        "\"asset\":{\"version\":\"2.0\"},"
        "\"scene\":0,"
        "\"scenes\":[{\"nodes\":[0]}],"
        "\"nodes\":[{\"mesh\":0}],"
        "\"images\":[{\"uri\":\"data:image/png;base64,"
        "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8DwHwAFAAH/iZk9HQAAAABJRU5ErkJggg==\"}],"
        "\"textures\":[{\"source\":0}],"
        "\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":0}}}],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"material\":0}]}],"
        "\"buffers\":[{\"byteLength\":36,"
        "\"uri\":\"data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAA\"}],"
        "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36}],"
        "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"}]"
        "}";
    const char *cases[2] = {k_gltf_pad1, k_gltf_pad2};
    size_t lens[2] = {sizeof(k_gltf_pad1) - 1u, sizeof(k_gltf_pad2) - 1u};
    int ci;

    for (ci = 0; ci < 2; ++ci) {
        MiFx_ f;
        LnvModelImportOptions opts = lnv_model_import_options_init();
        LnvModelImportStats stats = lnv_model_import_stats_init();
        LnvS3dAsset asset = {0};
        LNV_REQUIRE(mi_fx_init_(&f));
        LNV_REQUIRE(lnv_model_import_gltf_memory(
            f.scene, cases[ci], lens[ci], NULL, NULL, &opts, &asset, &stats) == LNV_OK);
        LNV_CHECK(asset.id != 0u);
        LNV_CHECK(stats.textures_created == 1u);
        lnv_s3d_asset_destroy(f.scene, asset);
        mi_fx_destroy_(&f);
    }
}

static void test_mi_security_and_rollback(void)
{
    static const char k_draco[] =
        "{\"asset\":{\"version\":\"2.0\"},\"extensionsRequired\":[\"KHR_draco_mesh_compression\"]}";
    static const char k_short_bin_gltf[] =
        "{"
        "\"asset\":{\"version\":\"2.0\"},"
        "\"scene\":0,"
        "\"scenes\":[{\"nodes\":[0]}],"
        "\"nodes\":[{\"mesh\":0}],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}],"
        "\"buffers\":[{\"byteLength\":65536,\"uri\":\"short.bin\"}],"
        "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36}],"
        "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"}]"
        "}";
    static const uint8_t k_short_bin[16] = {0};
    static const MiMemEntry_ short_entries[1] = {
        {"short.bin", k_short_bin, sizeof(k_short_bin)},
    };
    MiMemFs_ short_mfs = {short_entries, 1u};
    LnvFileSystem short_fs = mi_make_mem_fs_(&short_mfs);
    static const char k_traversal[] =
        "mtllib ../secret.mtl\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n";
    static const char k_win_dev[] =
        "mtllib CON\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n";
    static const char k_file_scheme[] =
        "mtllib file:///etc/passwd\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n";
    static const char k_valid_obj[] =
        "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n";

    MiFx_ f;
    LnvModelImportOptions opts = lnv_model_import_options_init();
    LnvS3dAsset asset = {0};
    uint64_t base_live;

    LNV_REQUIRE(mi_fx_init_(&f));
    base_live = f.alloc.live_bytes;

    opts.allow_external_files = true;
    LNV_CHECK(lnv_model_import_gltf_memory(
        f.scene, k_short_bin_gltf, sizeof(k_short_bin_gltf) - 1u, &short_fs, NULL, &opts, &asset, NULL) != LNV_OK);
    LNV_CHECK(asset.id == 0u);
    LNV_CHECK(f.alloc.live_bytes == base_live);
    opts.allow_external_files = false;

    LNV_CHECK(lnv_model_import_gltf_memory(
        f.scene, k_draco, sizeof(k_draco) - 1u, NULL, NULL, &opts, &asset, NULL) == LNV_ERR_UNSUPPORTED);
    LNV_CHECK(asset.id == 0u);
    LNV_CHECK(f.alloc.live_bytes == base_live);

    LNV_CHECK(lnv_model_import_obj_memory(
        f.scene, k_traversal, sizeof(k_traversal) - 1u, NULL, NULL, &opts, &asset, NULL) == LNV_ERR_INVALID_DATA);
    LNV_CHECK(f.alloc.live_bytes == base_live);

    LNV_CHECK(lnv_model_import_obj_memory(
        f.scene, k_win_dev, sizeof(k_win_dev) - 1u, NULL, NULL, &opts, &asset, NULL) == LNV_ERR_INVALID_DATA);
    LNV_CHECK(f.alloc.live_bytes == base_live);

    LNV_CHECK(lnv_model_import_obj_memory(
        f.scene, k_file_scheme, sizeof(k_file_scheme) - 1u, NULL, NULL, &opts, &asset, NULL) == LNV_ERR_INVALID_DATA);
    LNV_CHECK(f.alloc.live_bytes == base_live);

    opts.max_vertices = 2u;
    LNV_CHECK(lnv_model_import_obj_memory(
        f.scene, k_valid_obj, sizeof(k_valid_obj) - 1u, NULL, NULL, &opts, &asset, NULL) == LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(asset.id == 0u);
    LNV_CHECK(f.alloc.live_bytes == base_live);

    mi_fx_destroy_(&f);
}

static void test_mi_gltf_joints_bounds_and_percent_uri(void)
{
    static const char k_pct_gltf[] =
        "{\"asset\":{\"version\":\"2.0\"},"
        "\"buffers\":[{\"uri\":\"my%25buf.bin\",\"byteLength\":44}],"
        "\"bufferViews\":["
        "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},"
        "{\"buffer\":0,\"byteOffset\":36,\"byteLength\":6}"
        "],"
        "\"accessors\":["
        "{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\",\"min\":[0,0,0],\"max\":[1,1,0]},"
        "{\"bufferView\":1,\"componentType\":5123,\"count\":3,\"type\":\"SCALAR\"}"
        "],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"indices\":1}]}],"
        "\"nodes\":[{\"mesh\":0}],"
        "\"scenes\":[{\"nodes\":[0]}],\"scene\":0}";

    static const char k_oob_joints_gltf[] =
        "{\"asset\":{\"version\":\"2.0\"},"
        "\"buffers\":[{\"uri\":\"skin.bin\",\"byteLength\":104}],"
        "\"bufferViews\":["
        "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},"
        "{\"buffer\":0,\"byteOffset\":36,\"byteLength\":12},"
        "{\"buffer\":0,\"byteOffset\":48,\"byteLength\":48},"
        "{\"buffer\":0,\"byteOffset\":96,\"byteLength\":6}"
        "],"
        "\"accessors\":["
        "{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\",\"min\":[0,0,0],\"max\":[1,1,0]},"
        "{\"bufferView\":1,\"componentType\":5121,\"count\":3,\"type\":\"VEC4\"},"
        "{\"bufferView\":2,\"componentType\":5126,\"count\":3,\"type\":\"VEC4\"},"
        "{\"bufferView\":3,\"componentType\":5123,\"count\":3,\"type\":\"SCALAR\"}"
        "],"
        "\"skins\":[{\"joints\":[0]}],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"JOINTS_0\":1,\"WEIGHTS_0\":2},\"indices\":3}]}],"
        "\"nodes\":[{\"mesh\":0,\"skin\":0}],"
        "\"scenes\":[{\"nodes\":[0]}],\"scene\":0}";

    uint8_t pct_bin[44];
    uint8_t skin_bin[104];
    const float pos[9] = {0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f};
    const uint16_t idx[3] = {0u, 1u, 2u};
    const uint8_t joints[12] = {1u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u};
    const float weights[12] = {1.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f};
    MiMemEntry_ pct_entries[1];
    MiMemEntry_ skin_entries[1];
    MiMemFs_ pct_mfs;
    MiMemFs_ skin_mfs;
    LnvFileSystem pct_fs;
    LnvFileSystem skin_fs;
    MiFx_ f;
    LnvModelImportOptions opts = lnv_model_import_options_init();
    LnvS3dAsset asset = {0};
    uint64_t base_live;

    memset(pct_bin, 0, sizeof(pct_bin));
    memcpy(pct_bin, pos, sizeof(pos));
    memcpy(pct_bin + 36, idx, sizeof(idx));
    pct_entries[0].name = "my%buf.bin";
    pct_entries[0].data = pct_bin;
    pct_entries[0].size = sizeof(pct_bin);
    pct_mfs.entries = pct_entries;
    pct_mfs.count = 1u;
    pct_fs = mi_make_mem_fs_(&pct_mfs);

    memset(skin_bin, 0, sizeof(skin_bin));
    memcpy(skin_bin, pos, sizeof(pos));
    memcpy(skin_bin + 36, joints, sizeof(joints));
    memcpy(skin_bin + 48, weights, sizeof(weights));
    memcpy(skin_bin + 96, idx, sizeof(idx));
    skin_entries[0].name = "skin.bin";
    skin_entries[0].data = skin_bin;
    skin_entries[0].size = sizeof(skin_bin);
    skin_mfs.entries = skin_entries;
    skin_mfs.count = 1u;
    skin_fs = mi_make_mem_fs_(&skin_mfs);

    LNV_REQUIRE(mi_fx_init_(&f));
    base_live = f.alloc.live_bytes;
    opts.allow_external_files = true;

    LNV_CHECK(lnv_model_import_gltf_memory(
        f.scene, k_oob_joints_gltf, sizeof(k_oob_joints_gltf) - 1u, &skin_fs, NULL, &opts, &asset, NULL) == LNV_ERR_INVALID_DATA);
    LNV_CHECK(asset.id == 0u);
    LNV_CHECK(f.alloc.live_bytes == base_live);

    LNV_CHECK(lnv_model_import_gltf_memory(
        f.scene, k_pct_gltf, sizeof(k_pct_gltf) - 1u, &pct_fs, NULL, &opts, &asset, NULL) == LNV_OK);
    LNV_CHECK(asset.id != 0u);
    lnv_s3d_asset_destroy(f.scene, asset);
    asset.id = 0u;

    mi_fx_destroy_(&f);
    LNV_CHECK(f.alloc.live_bytes == 0u);
}

typedef struct MiNoShrinkAlloc_ {
    LnvAllocator iface;
    LnvTrackingAllocator inner;
    bool fail_shrink;
} MiNoShrinkAlloc_;

static void *mi_ns_alloc_(void *u, size_t sz, size_t align)
{
    MiNoShrinkAlloc_ *a = (MiNoShrinkAlloc_ *)u;
    return a->inner.iface.alloc(a->inner.iface.user, sz, align);
}

static void *mi_ns_realloc_(void *u, void *ptr, size_t old_sz, size_t new_sz, size_t align)
{
    MiNoShrinkAlloc_ *a = (MiNoShrinkAlloc_ *)u;
    if (a->fail_shrink && new_sz < old_sz) return NULL;
    return a->inner.iface.realloc(a->inner.iface.user, ptr, old_sz, new_sz, align);
}

static void mi_ns_free_(void *u, void *ptr, size_t sz, size_t align)
{
    MiNoShrinkAlloc_ *a = (MiNoShrinkAlloc_ *)u;
    a->inner.iface.free(a->inner.iface.user, ptr, sz, align);
}

typedef struct MiFakeFsState_ {
    uint64_t reported_size;
    const uint8_t *bytes;
    size_t actual_size;
    size_t cursor;
} MiFakeFsState_;

static LnvResult mi_ffs_open_(void *user, const char *path, LnvFile **out_f)
{
    MiFakeFsState_ *s = (MiFakeFsState_ *)user;
    (void)path;
    s->cursor = 0u;
    *out_f = (LnvFile *)s;
    return LNV_OK;
}

static void mi_ffs_close_(void *user, LnvFile *file)
{
    (void)user;
    (void)file;
}

static LnvResult mi_ffs_read_(void *user, LnvFile *file, void *buf, size_t cap, size_t *out_n)
{
    MiFakeFsState_ *s = (MiFakeFsState_ *)file;
    size_t rem = s->cursor < s->actual_size ? s->actual_size - s->cursor : 0u;
    size_t n = cap < rem ? cap : rem;
    (void)user;
    if (n > 0u) memcpy(buf, s->bytes + s->cursor, n);
    s->cursor += n;
    *out_n = n;
    return LNV_OK;
}

static LnvResult mi_ffs_size_(void *user, LnvFile *file, uint64_t *out_sz)
{
    MiFakeFsState_ *s = (MiFakeFsState_ *)file;
    (void)user;
    *out_sz = s->reported_size;
    return LNV_OK;
}

static void test_mi_batch3_sparse_and_stride_safety(void)
{
    /* 32#1: sparse index OOB (1-sparse-write.gltf). */
    static const char k_sparse_oob[] =
        "{\"asset\":{\"version\":\"2.0\"},\"nodes\":[{\"mesh\":0}],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":2},\"targets\":[{\"POSITION\":2}]}]}],"
        "\"buffers\":[{\"byteLength\":28,\"uri\":\"data:application/octet-stream;base64,AAAAAAAAAD+ghgEAAACAPwAAgD8AAABAAABAQA==\"}],"
        "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":4},{\"buffer\":0,\"byteOffset\":4,\"byteLength\":4},"
        "{\"buffer\":0,\"byteOffset\":8,\"byteLength\":4},{\"buffer\":0,\"byteOffset\":12,\"byteLength\":4},"
        "{\"buffer\":0,\"byteOffset\":16,\"byteLength\":12}],"
        "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":1,\"type\":\"SCALAR\"},"
        "{\"bufferView\":1,\"componentType\":5126,\"count\":1,\"type\":\"SCALAR\",\"sparse\":{\"count\":1,"
        "\"indices\":{\"bufferView\":2,\"componentType\":5125},\"values\":{\"bufferView\":3}}},"
        "{\"bufferView\":4,\"componentType\":5126,\"count\":1,\"type\":\"VEC3\"}],"
        "\"animations\":[{\"samplers\":[{\"input\":0,\"output\":1}],\"channels\":[{\"sampler\":0,\"target\":{\"node\":0,\"path\":\"weights\"}}]}]}";

    /* 32#1: sparse weight output declared as VEC4 instead of SCALAR (1b-sparse-vec4.gltf). */
    static const char k_sparse_vec4[] =
        "{\"asset\":{\"version\":\"2.0\"},\"nodes\":[{\"mesh\":0}],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":2},\"targets\":[{\"POSITION\":2}]}]}],"
        "\"buffers\":[{\"byteLength\":52,\"uri\":\"data:application/octet-stream;base64,AAAAAAAAAD8AAAA/AAAAPwAAAD8AAAAAAACAPwAAgD8AAIA/AACAPwAAgD8AAABAAABAQA==\"}],"
        "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":4},{\"buffer\":0,\"byteOffset\":4,\"byteLength\":16},"
        "{\"buffer\":0,\"byteOffset\":20,\"byteLength\":4},{\"buffer\":0,\"byteOffset\":24,\"byteLength\":16},"
        "{\"buffer\":0,\"byteOffset\":40,\"byteLength\":12}],"
        "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":1,\"type\":\"SCALAR\"},"
        "{\"bufferView\":1,\"componentType\":5126,\"count\":1,\"type\":\"VEC4\",\"sparse\":{\"count\":1,"
        "\"indices\":{\"bufferView\":2,\"componentType\":5125},\"values\":{\"bufferView\":3}}},"
        "{\"bufferView\":4,\"componentType\":5126,\"count\":1,\"type\":\"VEC3\"}],"
        "\"animations\":[{\"samplers\":[{\"input\":0,\"output\":1}],\"channels\":[{\"sampler\":0,\"target\":{\"node\":0,\"path\":\"weights\"}}]}]}";

    /* 32#1 control: valid sparse SCALAR weights (1c-control.gltf). */
    static const char k_sparse_ok[] =
        "{\"asset\":{\"version\":\"2.0\"},\"nodes\":[{\"mesh\":0}],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":2},\"targets\":[{\"POSITION\":2}]}]}],"
        "\"buffers\":[{\"byteLength\":28,\"uri\":\"data:application/octet-stream;base64,AAAAAAAAAD8AAAAAAACAPwAAgD8AAABAAABAQA==\"}],"
        "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":4},{\"buffer\":0,\"byteOffset\":4,\"byteLength\":4},"
        "{\"buffer\":0,\"byteOffset\":8,\"byteLength\":4},{\"buffer\":0,\"byteOffset\":12,\"byteLength\":4},"
        "{\"buffer\":0,\"byteOffset\":16,\"byteLength\":12}],"
        "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":1,\"type\":\"SCALAR\"},"
        "{\"bufferView\":1,\"componentType\":5126,\"count\":1,\"type\":\"SCALAR\",\"sparse\":{\"count\":1,"
        "\"indices\":{\"bufferView\":2,\"componentType\":5125},\"values\":{\"bufferView\":3}}},"
        "{\"bufferView\":4,\"componentType\":5126,\"count\":1,\"type\":\"VEC3\"}],"
        "\"animations\":[{\"samplers\":[{\"input\":0,\"output\":1}],\"channels\":[{\"sampler\":0,\"target\":{\"node\":0,\"path\":\"weights\"}}]}]}";

    /* Valid sparse float POSITION attribute. */
    static const char k_sparse_pos[] =
        "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],\"nodes\":[{\"mesh\":0}],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}],"
        "\"buffers\":[{\"byteLength\":24,\"uri\":\"data:application/octet-stream;base64,AQAAAAAAgD8AAABAAABAQAAAAAAAAAAA\"}],"
        "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":4},{\"buffer\":0,\"byteOffset\":4,\"byteLength\":12}],"
        "\"accessors\":[{\"componentType\":5126,\"count\":3,\"type\":\"VEC3\",\"sparse\":{\"count\":1,"
        "\"indices\":{\"bufferView\":0,\"componentType\":5125},\"values\":{\"bufferView\":1}}}]}";

    /* Sparse integer indices must return LNV_ERR_UNSUPPORTED (not silently read 0). */
    static const char k_sparse_indices[] =
        "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],\"nodes\":[{\"mesh\":0}],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"indices\":1}]}],"
        "\"buffers\":[{\"byteLength\":48,\"uri\":\"data:application/octet-stream;base64,"
        "AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAAAAAAAAAAAAAAAAAAAQAAAA==\"}],"
        "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},"
        "{\"buffer\":0,\"byteOffset\":36,\"byteLength\":2},{\"buffer\":0,\"byteOffset\":38,\"byteLength\":2}],"
        "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"},"
        "{\"componentType\":5123,\"count\":3,\"type\":\"SCALAR\",\"sparse\":{\"count\":1,"
        "\"indices\":{\"bufferView\":1,\"componentType\":5123},\"values\":{\"bufferView\":2}}}]}";

    /* 32#2: byteStride multiplication wrap (2-stride-wrap.gltf). */
    static const char k_stride_wrap[] =
        "{\"nodes\":[{\"mesh\":0}],\"buffers\":[{\"byteLength\":12,\"uri\":\"data:application/octet-stream;base64,AACAPwAAAEAAAEBA\"}],"
        "\"bufferViews\":[{\"buffer\":0,\"byteLength\":12,\"byteStride\":4611686018427387904}],"
        "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":5,\"type\":\"VEC3\"}],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}],\"asset\":{\"version\":\"2.0\"}}";

    /* 32#2: sparse values overrun when acc->stride > elem_sz (cgltf_accessor_unpack_floats advances by acc->stride). */
    static const char k_sparse_stride_oob[] =
        "{\"asset\":{\"version\":\"2.0\"},\"nodes\":[{\"mesh\":0}],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}],"
        "\"buffers\":[{\"byteLength\":80,\"uri\":\"data:application/octet-stream;base64,"
        "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=\"}],"
        "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":48,\"byteStride\":24},"
        "{\"buffer\":0,\"byteOffset\":48,\"byteLength\":8},{\"buffer\":0,\"byteOffset\":56,\"byteLength\":24}],"
        "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":2,\"type\":\"VEC3\","
        "\"sparse\":{\"count\":2,\"indices\":{\"bufferView\":1,\"componentType\":5125},\"values\":{\"bufferView\":2}}}]}";

    MiFx_ f;
    LnvModelImportOptions opts = lnv_model_import_options_init();
    LnvS3dAsset asset = {0};
    uint64_t base_live;

    LNV_REQUIRE(mi_fx_init_(&f));
    base_live = f.alloc.live_bytes;

    LNV_CHECK(lnv_model_import_gltf_memory(
        f.scene, k_sparse_oob, sizeof(k_sparse_oob) - 1u, NULL, NULL, &opts, &asset, NULL) == LNV_ERR_INVALID_DATA);
    LNV_CHECK(asset.id == 0u);
    LNV_CHECK(lnv_model_import_gltf_memory(
        f.scene, k_sparse_vec4, sizeof(k_sparse_vec4) - 1u, NULL, NULL, &opts, &asset, NULL) == LNV_ERR_INVALID_DATA);
    LNV_CHECK(asset.id == 0u);
    LNV_CHECK(lnv_model_import_gltf_memory(
        f.scene, k_stride_wrap, sizeof(k_stride_wrap) - 1u, NULL, NULL, &opts, &asset, NULL) == LNV_ERR_INVALID_DATA);
    LNV_CHECK(asset.id == 0u);
    LNV_CHECK(lnv_model_import_gltf_memory(
        f.scene, k_sparse_stride_oob, sizeof(k_sparse_stride_oob) - 1u, NULL, NULL, &opts, &asset, NULL) == LNV_ERR_INVALID_DATA);
    LNV_CHECK(asset.id == 0u);
    LNV_CHECK(f.alloc.live_bytes == base_live);

    /* Import valid sparse controls; r3d may lazily cache internal pipeline objects on first mesh/material. */
    LNV_CHECK(lnv_model_import_gltf_memory(
        f.scene, k_sparse_ok, sizeof(k_sparse_ok) - 1u, NULL, NULL, &opts, &asset, NULL) == LNV_OK);
    LNV_CHECK(asset.id != 0u);
    lnv_s3d_asset_destroy(f.scene, asset);
    asset.id = 0u;

    LNV_CHECK(lnv_model_import_gltf_memory(
        f.scene, k_sparse_pos, sizeof(k_sparse_pos) - 1u, NULL, NULL, &opts, &asset, NULL) == LNV_OK);
    LNV_CHECK(asset.id != 0u);
    lnv_s3d_asset_destroy(f.scene, asset);
    asset.id = 0u;
    base_live = f.alloc.live_bytes;

    /* Repeating the sparse import and rejecting sparse indices must leave zero net live bytes. */
    LNV_CHECK(lnv_model_import_gltf_memory(
        f.scene, k_sparse_pos, sizeof(k_sparse_pos) - 1u, NULL, NULL, &opts, &asset, NULL) == LNV_OK);
    LNV_CHECK(asset.id != 0u);
    lnv_s3d_asset_destroy(f.scene, asset);
    asset.id = 0u;

    LNV_CHECK(lnv_model_import_gltf_memory(
        f.scene, k_sparse_indices, sizeof(k_sparse_indices) - 1u, NULL, NULL, &opts, &asset, NULL) == LNV_ERR_UNSUPPORTED);
    LNV_CHECK(asset.id == 0u);

    LNV_CHECK(f.alloc.live_bytes == base_live);
    mi_fx_destroy_(&f);
}

static void test_mi_batch3_anim_limits_and_short_ibm(void)
{
    /* 32#3: 200M keyframes in a 318-byte file (5-huge-alloc.gltf). */
    static const char k_huge_alloc[] =
        "{\"nodes\":[{}],\"accessors\":[{\"componentType\":5126,\"count\":200000000,\"type\":\"SCALAR\"},"
        "{\"componentType\":5126,\"count\":200000000,\"type\":\"VEC3\"}],"
        "\"animations\":[{\"samplers\":[{\"input\":0,\"output\":1}],\"channels\":[{\"sampler\":0,\"target\":{\"node\":0,\"path\":\"translation\"}}]}],"
        "\"asset\":{\"version\":\"2.0\"}}";

    /* 32#3 (non-repro check): short animation output rejected by cgltf_validate. */
    static const char k_short_out[] =
        "{\"nodes\":[{}],\"buffers\":[{\"byteLength\":20,\"uri\":\"data:application/octet-stream;base64,AAAAAAAAgD8AAABAAABAQAAAAAA=\"}],"
        "\"bufferViews\":[{\"buffer\":0,\"byteLength\":8},{\"buffer\":0,\"byteOffset\":8,\"byteLength\":12}],"
        "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":2,\"type\":\"SCALAR\"},"
        "{\"bufferView\":1,\"componentType\":5126,\"count\":1,\"type\":\"VEC3\"}],"
        "\"animations\":[{\"samplers\":[{\"input\":0,\"output\":1}],\"channels\":[{\"sampler\":0,\"target\":{\"node\":0,\"path\":\"translation\"}}]}],"
        "\"asset\":{\"version\":\"2.0\"}}";

    /* 32#4: inverseBindMatrices with count 1 < joints_count 2 (minimal variant of 4-short-ibm.gltf). */
    static const char k_short_ibm[] =
        "{\"nodes\":[{}],\"buffers\":[{\"byteLength\":64,\"uri\":\"data:application/octet-stream;base64,"
        "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA==\"}],"
        "\"bufferViews\":[{\"buffer\":0,\"byteLength\":64}],"
        "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":1,\"type\":\"MAT4\"}],"
        "\"skins\":[{\"joints\":[0,0],\"inverseBindMatrices\":0}],\"asset\":{\"version\":\"2.0\"}}";

    /* 32#4: inverseBindMatrices declared as VEC4 instead of MAT4. */
    static const char k_bad_type_ibm[] =
        "{\"nodes\":[{}],\"buffers\":[{\"byteLength\":16,\"uri\":\"data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAAAAAA==\"}],"
        "\"bufferViews\":[{\"buffer\":0,\"byteLength\":16}],"
        "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":1,\"type\":\"VEC4\"}],"
        "\"skins\":[{\"joints\":[0],\"inverseBindMatrices\":0}],\"asset\":{\"version\":\"2.0\"}}";

    /* 32#5: animation with 2 channels where 1 has 0 keyframes (channel_count=1 < channel_cap=2). */
    static const char k_skip_chan[] =
        "{\"asset\":{\"version\":\"2.0\"},\"nodes\":[{}],"
        "\"buffers\":[{\"byteLength\":16,\"uri\":\"data:application/octet-stream;base64,AAAAAAAAgD8AAABAAABAQA==\"}],"
        "\"bufferViews\":[{\"buffer\":0,\"byteLength\":4},{\"buffer\":0,\"byteOffset\":4,\"byteLength\":12}],"
        "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":1,\"type\":\"SCALAR\"},"
        "{\"bufferView\":1,\"componentType\":5126,\"count\":1,\"type\":\"VEC3\"},"
        "{\"componentType\":5126,\"count\":0,\"type\":\"SCALAR\"},"
        "{\"componentType\":5126,\"count\":0,\"type\":\"VEC3\"}],"
        "\"animations\":[{\"samplers\":[{\"input\":0,\"output\":1},{\"input\":2,\"output\":3}],"
        "\"channels\":[{\"sampler\":0,\"target\":{\"node\":0,\"path\":\"translation\"}},"
        "{\"sampler\":1,\"target\":{\"node\":0,\"path\":\"scale\"}}]}]}";

    MiFx_ f;
    LnvModelImportOptions opts = lnv_model_import_options_init();
    LnvS3dAsset asset = {0};
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvContext *tctx = NULL;
    LnvGpuDevice *tdev = NULL;
    LnvRender3D *tr3d = NULL;
    LnvScene3D *tscene = NULL;
    LnvAllocStats st;

    LNV_REQUIRE(mi_fx_init_(&f));
    LNV_CHECK(lnv_model_import_gltf_memory(
        f.scene, k_huge_alloc, sizeof(k_huge_alloc) - 1u, NULL, NULL, &opts, &asset, NULL) == LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(asset.id == 0u);
    LNV_CHECK(lnv_model_import_gltf_memory(
        f.scene, k_short_out, sizeof(k_short_out) - 1u, NULL, NULL, &opts, &asset, NULL) == LNV_ERR_INVALID_DATA);
    LNV_CHECK(asset.id == 0u);
    LNV_CHECK(lnv_model_import_gltf_memory(
        f.scene, k_short_ibm, sizeof(k_short_ibm) - 1u, NULL, NULL, &opts, &asset, NULL) == LNV_ERR_INVALID_DATA);
    LNV_CHECK(asset.id == 0u);
    LNV_CHECK(lnv_model_import_gltf_memory(
        f.scene, k_bad_type_ibm, sizeof(k_bad_type_ibm) - 1u, NULL, NULL, &opts, &asset, NULL) == LNV_ERR_INVALID_DATA);
    LNV_CHECK(asset.id == 0u);
    mi_fx_destroy_(&f);

    /* Run 32#5 under LnvTrackingAllocator so sized-free mismatches panic immediately. */
    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, lnv_default_allocator()) == LNV_OK);
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &tctx) == LNV_OK);
    {
        LnvGpuBackend order[4] = {
            LNV_GPU_BACKEND_D3D11, LNV_GPU_BACKEND_D3D12, LNV_GPU_BACKEND_VULKAN, LNV_GPU_BACKEND_METAL
        };
        uint32_t i;
        for (i = 0u; i < 4u; ++i) {
            gd.backend = order[i];
#if defined(__APPLE__) || defined(__ANDROID__)
            gd.flags = 0u;
#else
            gd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
            if (lnv_gpu_device_create(tctx, &gd, &tdev) == LNV_OK) break;
        }
    }
    LNV_REQUIRE(tdev != NULL);
    LNV_REQUIRE(lnv_r3d_create(tdev, NULL, &tr3d) == LNV_OK);
    LNV_REQUIRE(lnv_s3d_create(tr3d, NULL, &tscene) == LNV_OK);

    LNV_CHECK(lnv_model_import_gltf_memory(
        tscene, k_skip_chan, sizeof(k_skip_chan) - 1u, NULL, NULL, &opts, &asset, NULL) == LNV_OK);
    if (asset.id != 0u) lnv_s3d_asset_destroy(tscene, asset);

    lnv_s3d_destroy(tscene);
    lnv_r3d_destroy(tr3d);
    lnv_gpu_device_destroy(tdev);
    lnv_context_destroy(tctx);
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK(st.live_count == 0u && st.live_bytes == 0u);
    lnv_tracking_allocator_destroy(&tr);
}

static void test_mi_batch3_fs_short_read_and_shrink_oom(void)
{
    static const uint8_t k_payload[] = "v 0 0 0\n";
    MiNoShrinkAlloc_ nsa;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender3D *r3d = NULL;
    LnvScene3D *scene = NULL;
    MiFakeFsState_ fst;
    LnvFileSystem fs = lnv_file_system_init();
    LnvModelImportOptions opts = lnv_model_import_options_init();
    LnvS3dAsset asset = {0};
    LnvAllocStats st;

    memset(&nsa, 0, sizeof(nsa));
    LNV_REQUIRE(lnv_tracking_allocator_init(&nsa.inner, lnv_default_allocator()) == LNV_OK);
    nsa.iface = lnv_allocator_init();
    nsa.iface.alloc = mi_ns_alloc_;
    nsa.iface.realloc = mi_ns_realloc_;
    nsa.iface.free = mi_ns_free_;
    nsa.iface.user = &nsa;

    /* Disable context's own tracking wrapper (whose realloc always alloc+copies) so our custom
     * no-shrink realloc wrapper sitting above LnvTrackingAllocator receives shrink calls directly. */
    cd.flags &= ~LNV_CONTEXT_TRACK_ALLOCATIONS;
    cd.allocator = &nsa.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    {
        LnvGpuBackend order[4] = {
            LNV_GPU_BACKEND_D3D11, LNV_GPU_BACKEND_D3D12, LNV_GPU_BACKEND_VULKAN, LNV_GPU_BACKEND_METAL
        };
        uint32_t i;
        for (i = 0u; i < 4u; ++i) {
            gd.backend = order[i];
#if defined(__APPLE__) || defined(__ANDROID__)
            gd.flags = 0u;
#else
            gd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
            if (lnv_gpu_device_create(ctx, &gd, &dev) == LNV_OK) break;
        }
    }
    LNV_REQUIRE(dev != NULL);
    LNV_REQUIRE(lnv_r3d_create(dev, NULL, &r3d) == LNV_OK);
    LNV_REQUIRE(lnv_s3d_create(r3d, NULL, &scene) == LNV_OK);

    fs.user = &fst;
    fs.open_read = mi_ffs_open_;
    fs.close = mi_ffs_close_;
    fs.read = mi_ffs_read_;
    fs.file_size = mi_ffs_size_;

    /* 39#3: file_size reports 100 bytes, read yields only 8 bytes before EOF. */
    fst.reported_size = 100u;
    fst.bytes = k_payload;
    fst.actual_size = sizeof(k_payload) - 1u;
    nsa.fail_shrink = false;
    LNV_CHECK(lnv_model_import_fs(scene, &fs, "short.obj", &opts, &asset, NULL) == LNV_ERR_IO);
    LNV_CHECK(asset.id == 0u);

    /* 32#6: unknown file_size (0), read yields 8 bytes < 4096 cap, shrink realloc fails. */
    fst.reported_size = 0u;
    nsa.fail_shrink = true;
    LNV_CHECK(lnv_model_import_fs(scene, &fs, "noshrink.obj", &opts, &asset, NULL) == LNV_ERR_OUT_OF_MEMORY);
    LNV_CHECK(asset.id == 0u);

    lnv_s3d_destroy(scene);
    lnv_r3d_destroy(r3d);
    lnv_gpu_device_destroy(dev);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&nsa.inner, &st);
    LNV_CHECK(st.live_count == 0u && st.live_bytes == 0u);
    lnv_tracking_allocator_destroy(&nsa.inner);
}

typedef struct MiMtlErrFsState_ {
    LnvResult open_res;
    LnvResult read_res;
    uint64_t reported_size;
    const uint8_t *bytes;
    size_t actual_size;
} MiMtlErrFsState_;

typedef struct MiMtlErrFile_ {
    size_t cursor;
} MiMtlErrFile_;

static LnvResult mi_mef_open_(void *user, const char *path, LnvFile **out_f)
{
    MiMtlErrFsState_ *st = (MiMtlErrFsState_ *)user;
    MiMtlErrFile_ *mf;
    (void)path;
    if (st->open_res != LNV_OK) return st->open_res;
    mf = (MiMtlErrFile_ *)calloc(1u, sizeof(MiMtlErrFile_));
    if (!mf) return LNV_ERR_OUT_OF_MEMORY;
    *out_f = (LnvFile *)mf;
    return LNV_OK;
}

static void mi_mef_close_(void *user, LnvFile *file)
{
    (void)user;
    free(file);
}

static LnvResult mi_mef_size_(void *user, LnvFile *file, uint64_t *out_sz)
{
    MiMtlErrFsState_ *st = (MiMtlErrFsState_ *)user;
    (void)file;
    *out_sz = st->reported_size;
    return LNV_OK;
}

static LnvResult mi_mef_read_(void *user, LnvFile *file, void *buf, size_t cap, size_t *out_n)
{
    MiMtlErrFsState_ *st = (MiMtlErrFsState_ *)user;
    MiMtlErrFile_ *mf = (MiMtlErrFile_ *)file;
    size_t rem, n;
    if (st->read_res != LNV_OK) return st->read_res;
    if (mf->cursor >= st->actual_size) {
        *out_n = 0u;
        return LNV_OK;
    }
    rem = st->actual_size - mf->cursor;
    n = cap < rem ? cap : rem;
    memcpy(buf, st->bytes + mf->cursor, n);
    mf->cursor += n;
    *out_n = n;
    return LNV_OK;
}

/* 39#18: mtllib must continue with default material only on LNV_ERR_NOT_FOUND; all other errors propagate. */
static void test_mi_batch3_obj_mtllib_errors(void)
{
    static const char k_obj[] =
        "mtllib test.mtl\n"
        "usemtl m0\n"
        "v 0 0 0\n"
        "v 1 0 0\n"
        "v 0 1 0\n"
        "f 1 2 3\n";
    static const uint8_t k_empty[1] = {0};
    MiFx_ f;
    MiMtlErrFsState_ fst;
    LnvFileSystem fs = lnv_file_system_init();
    LnvModelImportOptions opts = lnv_model_import_options_init();
    LnvS3dAsset asset = {0};
    LnvModelImportStats stats = lnv_model_import_stats_init();
    uint64_t base_live;

    LNV_REQUIRE(mi_fx_init_(&f));
    opts.allow_external_files = true;
    opts.max_file_bytes = 64u;

    fs.user = &fst;
    fs.open_read = mi_mef_open_;
    fs.close = mi_mef_close_;
    fs.read = mi_mef_read_;
    fs.file_size = mi_mef_size_;

    /* 1. Missing mtllib (NOT_FOUND) continues and imports with default material. */
    memset(&fst, 0, sizeof(fst));
    fst.open_res = LNV_ERR_NOT_FOUND;
    LNV_CHECK_EQ_INT(lnv_model_import_obj_memory(
                         f.scene, k_obj, sizeof(k_obj) - 1u, &fs, "models", &opts, &asset, &stats),
                     LNV_OK);
    LNV_CHECK(asset.id != 0u);
    LNV_CHECK(stats.materials_created == 1u);
    if (asset.id != 0u) lnv_s3d_asset_destroy(f.scene, asset);
    asset.id = 0u;

    /* 2. Empty 0-byte mtllib (OK with NULL/0) still parses the OBJ geometry cleanly. */
    memset(&fst, 0, sizeof(fst));
    fst.bytes = k_empty;
    fst.actual_size = 0u;
    fst.reported_size = 0u;
    LNV_CHECK_EQ_INT(lnv_model_import_obj_memory(
                         f.scene, k_obj, sizeof(k_obj) - 1u, &fs, "models", &opts, &asset, &stats),
                     LNV_OK);
    LNV_CHECK(asset.id != 0u);
    LNV_CHECK(stats.vertices_total == 3u && stats.triangles_total == 1u);
    if (asset.id != 0u) lnv_s3d_asset_destroy(f.scene, asset);
    asset.id = 0u;

    /* Snapshot live bytes after steps 1-2 warmed scene/r3d handle tables; error paths 3-5 must leak 0. */
    base_live = f.alloc.live_bytes;

    /* 3. Oversized mtllib (LIMIT_EXCEEDED) must propagate instead of falling back. */
    memset(&fst, 0, sizeof(fst));
    fst.reported_size = opts.max_file_bytes + 1u;
    LNV_CHECK_EQ_INT(lnv_model_import_obj_memory(
                         f.scene, k_obj, sizeof(k_obj) - 1u, &fs, "models", &opts, &asset, NULL),
                     LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(asset.id == 0u);

    /* 4. I/O error reading mtllib must propagate. */
    memset(&fst, 0, sizeof(fst));
    fst.reported_size = 16u;
    fst.read_res = LNV_ERR_IO;
    LNV_CHECK_EQ_INT(lnv_model_import_obj_memory(
                         f.scene, k_obj, sizeof(k_obj) - 1u, &fs, "models", &opts, &asset, NULL),
                     LNV_ERR_IO);
    LNV_CHECK(asset.id == 0u);

    /* 5. OOM opening mtllib must propagate. */
    memset(&fst, 0, sizeof(fst));
    fst.open_res = LNV_ERR_OUT_OF_MEMORY;
    LNV_CHECK_EQ_INT(lnv_model_import_obj_memory(
                         f.scene, k_obj, sizeof(k_obj) - 1u, &fs, "models", &opts, &asset, NULL),
                     LNV_ERR_OUT_OF_MEMORY);
    LNV_CHECK(asset.id == 0u);

    LNV_CHECK(f.alloc.live_bytes == base_live);
    mi_fx_destroy_(&f);
}

static const uint8_t k_mi_test_png_1x1_[70] = {
    0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au, 0x00u, 0x00u, 0x00u, 0x0Du,
    0x49u, 0x48u, 0x44u, 0x52u, 0x00u, 0x00u, 0x00u, 0x01u, 0x00u, 0x00u, 0x00u, 0x01u,
    0x08u, 0x06u, 0x00u, 0x00u, 0x00u, 0x1Fu, 0x15u, 0xC4u, 0x89u, 0x00u, 0x00u, 0x00u,
    0x0Du, 0x49u, 0x44u, 0x41u, 0x54u, 0x78u, 0x9Cu, 0x63u, 0xF8u, 0xCFu, 0xC0u, 0xF0u,
    0x1Fu, 0x00u, 0x05u, 0x00u, 0x01u, 0xFFu, 0x89u, 0x99u, 0x3Du, 0x1Du, 0x00u, 0x00u,
    0x00u, 0x00u, 0x49u, 0x45u, 0x4Eu, 0x44u, 0xAEu, 0x42u, 0x60u, 0x82u
};

/* 32#7: unified memory budget across glTF meshes/morphs/images and OBJ + vt/vn/max_materials limits. */
static void test_mi_batch3_budget_and_limits(void)
{
    static const char k_morph_budget_gltf[] =
        "{\"asset\":{\"version\":\"2.0\"},\"nodes\":[{\"mesh\":0}],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},"
        "\"targets\":[{\"POSITION\":0},{\"POSITION\":0},{\"POSITION\":0},{\"POSITION\":0},"
        "{\"POSITION\":0},{\"POSITION\":0},{\"POSITION\":0},{\"POSITION\":0}]}]}],"
        "\"accessors\":[{\"componentType\":5126,\"count\":3000,\"type\":\"VEC3\"}]}";
    static const char k_obj_vt_limit[] =
        "v 0 0 0\nv 1 0 0\nv 0 1 0\n"
        "vt 0 0\nvt 1 0\nvt 0 1\nvt 1 1\n"
        "f 1/1 2/2 3/3\n";
    static const char k_obj_vn_limit[] =
        "v 0 0 0\nv 1 0 0\nv 0 1 0\n"
        "vn 0 0 1\nvn 0 0 1\nvn 0 0 1\nvn 0 0 1\n"
        "f 1//1 2//2 3//3\n";
    static const char k_obj_mtl_limit[] =
        "mtllib lim.mtl\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n";
    static const char k_mtl_three[] =
        "newmtl m0\nnewmtl m1\nnewmtl m2\n";
    static const MiMemEntry_ k_mtl_entries[1] = {
        {"lim.mtl", k_mtl_three, sizeof(k_mtl_three) - 1u},
    };
    MiMemFs_ mfs = {k_mtl_entries, 1u};
    LnvFileSystem fs = mi_make_mem_fs_(&mfs);
    MiFx_ f;
    LnvModelImportOptions opts = lnv_model_import_options_init();
    LnvS3dAsset asset = {0};
    char *b64_gltf = NULL;
    char *big_obj = NULL;
    uint64_t base_live;

    LNV_REQUIRE(mi_fx_init_(&f));
    base_live = f.alloc.live_bytes;

    /* glTF mesh + 8 morph targets (~420 KiB) must fail under 64 KiB budget. */
    opts.max_memory_budget_bytes = 65536u;
    LNV_CHECK_EQ_INT(lnv_model_import_gltf_memory(
                         f.scene, k_morph_budget_gltf, sizeof(k_morph_budget_gltf) - 1u,
                         NULL, NULL, &opts, &asset, NULL),
                     LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(asset.id == 0u);

    /* glTF base64 image must share the same budget (local mctx.live_bytes=0 bypass). */
    {
        static const char k_pre[] =
            "{\"asset\":{\"version\":\"2.0\"},\"images\":[{\"uri\":\"data:image/png;base64,";
        static const char k_post[] = "\"}]}";
        size_t b64_len = 52000u; /* ~39 KiB decoded, ~52 KiB JSON + copy > 64 KiB */
        size_t total = (sizeof(k_pre) - 1u) + b64_len + (sizeof(k_post) - 1u);
        b64_gltf = (char *)malloc(total + 1u);
        LNV_REQUIRE(b64_gltf != NULL);
        memcpy(b64_gltf, k_pre, sizeof(k_pre) - 1u);
        memset(b64_gltf + (sizeof(k_pre) - 1u), 'A', b64_len);
        memcpy(b64_gltf + (sizeof(k_pre) - 1u) + b64_len, k_post, sizeof(k_post));
        LNV_CHECK_EQ_INT(lnv_model_import_gltf_memory(
                             f.scene, b64_gltf, total, NULL, NULL, &opts, &asset, NULL),
                         LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(asset.id == 0u);
        free(b64_gltf);
    }

    /* OBJ vt and vn must be constrained by opts.max_vertices. */
    opts = lnv_model_import_options_init();
    opts.max_vertices = 3u;
    LNV_CHECK_EQ_INT(lnv_model_import_obj_memory(
                         f.scene, k_obj_vt_limit, sizeof(k_obj_vt_limit) - 1u,
                         NULL, NULL, &opts, &asset, NULL),
                     LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(lnv_model_import_obj_memory(
                         f.scene, k_obj_vn_limit, sizeof(k_obj_vn_limit) - 1u,
                         NULL, NULL, &opts, &asset, NULL),
                     LNV_ERR_LIMIT_EXCEEDED);

    /* MTL must respect opts.max_materials (not hardcoded 4096). */
    opts = lnv_model_import_options_init();
    opts.allow_external_files = true;
    opts.max_materials = 2u;
    LNV_CHECK_EQ_INT(lnv_model_import_obj_memory(
                         f.scene, k_obj_mtl_limit, sizeof(k_obj_mtl_limit) - 1u,
                         &fs, NULL, &opts, &asset, NULL),
                     LNV_ERR_LIMIT_EXCEEDED);

    /* OBJ allocations must count toward opts.max_memory_budget_bytes. */
    {
        const size_t n_verts = 600u;
        const size_t cap = n_verts * 8u + 64u;
        size_t off = 0u, i;
        big_obj = (char *)malloc(cap);
        LNV_REQUIRE(big_obj != NULL);
        for (i = 0u; i < n_verts; ++i) {
            memcpy(big_obj + off, "v 0 0 0\n", 8u);
            off += 8u;
        }
        memcpy(big_obj + off, "f 1 2 3\n", 8u);
        off += 8u;
        opts = lnv_model_import_options_init();
        opts.max_memory_budget_bytes = 4096u;
        LNV_CHECK_EQ_INT(lnv_model_import_obj_memory(
                             f.scene, big_obj, off, NULL, NULL, &opts, &asset, NULL),
                         LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(asset.id == 0u);
        free(big_obj);
    }

    LNV_CHECK(f.alloc.live_bytes == base_live);
    mi_fx_destroy_(&f);
}

/* 32#13: normalize path before extracting base_dir so "./model.gltf" and "a/../model.obj" load externals. */
static void test_mi_batch3_dot_relative_base_dir(void)
{
    static const char k_gltf[] =
        "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
        "\"nodes\":[{\"mesh\":0}],\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}],"
        "\"buffers\":[{\"byteLength\":36,\"uri\":\"buf.bin\"}],"
        "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36}],"
        "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"}]}";
    static const float k_pos[9] = {0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f};
    static const char k_obj[] =
        "mtllib mat.mtl\nusemtl m0\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n";
    static const char k_mtl[] =
        "newmtl m0\nKd 1 0 0\nnewmtl m1\nKd 0 1 0\n";
    MiMemEntry_ entries[4];
    MiMemFs_ mfs;
    LnvFileSystem fs;
    MiFx_ f;
    LnvModelImportOptions opts = lnv_model_import_options_init();
    LnvModelImportStats stats = lnv_model_import_stats_init();
    LnvS3dAsset asset = {0};

    entries[0].name = "model.gltf"; entries[0].data = k_gltf; entries[0].size = sizeof(k_gltf) - 1u;
    entries[1].name = "buf.bin";    entries[1].data = k_pos;  entries[1].size = sizeof(k_pos);
    entries[2].name = "model.obj";  entries[2].data = k_obj;  entries[2].size = sizeof(k_obj) - 1u;
    entries[3].name = "mat.mtl";    entries[3].data = k_mtl;  entries[3].size = sizeof(k_mtl) - 1u;
    mfs.entries = entries;
    mfs.count = 4u;
    fs = mi_make_mem_fs_(&mfs);

    LNV_REQUIRE(mi_fx_init_(&f));
    opts.allow_external_files = true;

    LNV_CHECK_EQ_INT(lnv_model_import_gltf_fs(f.scene, &fs, "./model.gltf", &opts, &asset, NULL), LNV_OK);
    if (asset.id != 0u) { lnv_s3d_asset_destroy(f.scene, asset); asset.id = 0u; }

    LNV_CHECK_EQ_INT(lnv_model_import_gltf_fs(f.scene, &fs, "a/../model.gltf", &opts, &asset, NULL), LNV_OK);
    if (asset.id != 0u) { lnv_s3d_asset_destroy(f.scene, asset); asset.id = 0u; }

    LNV_CHECK_EQ_INT(lnv_model_import_fs(f.scene, &fs, "./model.gltf", &opts, &asset, NULL), LNV_OK);
    if (asset.id != 0u) { lnv_s3d_asset_destroy(f.scene, asset); asset.id = 0u; }

    stats = lnv_model_import_stats_init();
    LNV_CHECK_EQ_INT(lnv_model_import_obj_fs(f.scene, &fs, "./model.obj", &opts, &asset, &stats), LNV_OK);
    LNV_CHECK(stats.materials_created == 2u);
    if (asset.id != 0u) { lnv_s3d_asset_destroy(f.scene, asset); asset.id = 0u; }

    stats = lnv_model_import_stats_init();
    LNV_CHECK_EQ_INT(lnv_model_import_obj_fs(f.scene, &fs, "a/../model.obj", &opts, &asset, &stats), LNV_OK);
    LNV_CHECK(stats.materials_created == 2u);
    if (asset.id != 0u) { lnv_s3d_asset_destroy(f.scene, asset); asset.id = 0u; }

    mi_fx_destroy_(&f);
}

/* 32#12: double-to-float overflow (1e100) and homogeneous divide overflow must fail cleanly. */
static void test_mi_batch3_obj_float_overflow(void)
{
    static const char *const k_cases[] = {
        "v 1e100 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n",
        "v 1e100 0 0 1e100\nv 1 0 0\nv 0 1 0\nf 1 2 3\n",
        "v 1e38 0 0 1e-5\nv 1 0 0\nv 0 1 0\nf 1 2 3\n",
        "v 0 0 0\nv 1 0 0\nv 0 1 0\nvt 1e100 0\nf 1/1 2/1 3/1\n",
        "v 0 0 0\nv 1 0 0\nv 0 1 0\nvn 0 1e100 0\nf 1//1 2//1 3//1\n",
    };
    MiFx_ f;
    LnvModelImportOptions opts = lnv_model_import_options_init();
    LnvS3dAsset asset = {0};
    size_t i;

    LNV_REQUIRE(mi_fx_init_(&f));
    for (i = 0u; i < sizeof(k_cases) / sizeof(k_cases[0]); ++i) {
        LNV_CHECK_EQ_INT(lnv_model_import_obj_memory(
                             f.scene, k_cases[i], strlen(k_cases[i]), NULL, NULL, &opts, &asset, NULL),
                         LNV_ERR_INVALID_DATA);
        LNV_CHECK(asset.id == 0u);
    }
    mi_fx_destroy_(&f);
}

/* 32#8: indexed usemtl lookup scales smoothly across 4096 materials and preserves first-match. */
static void test_mi_batch3_obj_usemtl_index(void)
{
    const uint32_t n_mtls = 4096u;
    const uint32_t n_uses = 20000u;
    size_t mtl_cap = (size_t)n_mtls * 80u + 128u;
    size_t obj_cap = (size_t)n_uses * 80u + 256u;
    char *mtl = (char *)malloc(mtl_cap);
    char *obj = (char *)malloc(obj_cap);
    size_t moff = 0u, ooff = 0u;
    uint32_t i;
    MiMemEntry_ entries[1];
    MiMemFs_ mfs;
    LnvFileSystem fs;
    MiFx_ f;
    LnvModelImportOptions opts = lnv_model_import_options_init();
    LnvModelImportStats stats = lnv_model_import_stats_init();
    LnvS3dAsset asset = {0};
    int64_t t0, t1;

    LNV_REQUIRE(mtl != NULL && obj != NULL);
    for (i = 0u; i < n_mtls; ++i) {
        int w = snprintf(mtl + moff, mtl_cap - moff,
                         "newmtl long_shared_material_prefix_0123456789_%04u\n", i);
        LNV_REQUIRE(w > 0 && (size_t)w < mtl_cap - moff);
        moff += (size_t)w;
    }
    {
        int w = snprintf(obj + ooff, obj_cap - ooff, "mtllib many.mtl\n");
        LNV_REQUIRE(w > 0 && (size_t)w < obj_cap - ooff);
        ooff += (size_t)w;
    }
    for (i = 0u; i < n_uses; ++i) {
        int w = snprintf(obj + ooff, obj_cap - ooff,
                         "usemtl long_shared_material_prefix_0123456789_miss_%04u\n", i % 100u);
        LNV_REQUIRE(w > 0 && (size_t)w < obj_cap - ooff);
        ooff += (size_t)w;
    }
    {
        int w = snprintf(obj + ooff, obj_cap - ooff,
                         "usemtl long_shared_material_prefix_0123456789_4095\n"
                         "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n");
        LNV_REQUIRE(w > 0 && (size_t)w < obj_cap - ooff);
        ooff += (size_t)w;
    }
    entries[0].name = "many.mtl";
    entries[0].data = mtl;
    entries[0].size = moff;
    mfs.entries = entries;
    mfs.count = 1u;
    fs = mi_make_mem_fs_(&mfs);

    LNV_REQUIRE(mi_fx_init_(&f));
    opts.allow_external_files = true;
    t0 = lnv_time_now_ns();
    LNV_CHECK_EQ_INT(lnv_model_import_obj_memory(f.scene, obj, ooff, &fs, NULL, &opts, &asset, &stats), LNV_OK);
    t1 = lnv_time_now_ns();
    LNV_CHECK(asset.id != 0u);
    LNV_CHECK(stats.materials_created == n_mtls);
    /* Linear scan over 4096 * 20000 long strings is noticeably slower; hash lookup finishes in tens of ms. */
    LNV_CHECK((t1 - t0) < 5000000000LL);
    if (asset.id != 0u) lnv_s3d_asset_destroy(f.scene, asset);
    mi_fx_destroy_(&f);
    free(obj);
    free(mtl);
}

/* 32#14: JOINTS_0 only allows UNSIGNED_BYTE (5121) and UNSIGNED_SHORT (5123). */
static void test_mi_batch3_gltf_joints_component_types(void)
{
    static const char k_u32_gltf[] =
        "{\"asset\":{\"version\":\"2.0\"},"
        "\"buffers\":[{\"uri\":\"j32.bin\",\"byteLength\":140}],"
        "\"bufferViews\":["
        "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},"
        "{\"buffer\":0,\"byteOffset\":36,\"byteLength\":48},"
        "{\"buffer\":0,\"byteOffset\":84,\"byteLength\":48},"
        "{\"buffer\":0,\"byteOffset\":132,\"byteLength\":6}"
        "],"
        "\"accessors\":["
        "{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"},"
        "{\"bufferView\":1,\"componentType\":5125,\"count\":3,\"type\":\"VEC4\"},"
        "{\"bufferView\":2,\"componentType\":5126,\"count\":3,\"type\":\"VEC4\"},"
        "{\"bufferView\":3,\"componentType\":5123,\"count\":3,\"type\":\"SCALAR\"}"
        "],"
        "\"skins\":[{\"joints\":[0]}],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"JOINTS_0\":1,\"WEIGHTS_0\":2},\"indices\":3}]}],"
        "\"nodes\":[{\"mesh\":0,\"skin\":0}],"
        "\"scenes\":[{\"nodes\":[0]}],\"scene\":0}";
    static const char k_u16_gltf[] =
        "{\"asset\":{\"version\":\"2.0\"},"
        "\"buffers\":[{\"uri\":\"j16.bin\",\"byteLength\":116}],"
        "\"bufferViews\":["
        "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},"
        "{\"buffer\":0,\"byteOffset\":36,\"byteLength\":24},"
        "{\"buffer\":0,\"byteOffset\":60,\"byteLength\":48},"
        "{\"buffer\":0,\"byteOffset\":108,\"byteLength\":6}"
        "],"
        "\"accessors\":["
        "{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"},"
        "{\"bufferView\":1,\"componentType\":5123,\"count\":3,\"type\":\"VEC4\"},"
        "{\"bufferView\":2,\"componentType\":5126,\"count\":3,\"type\":\"VEC4\"},"
        "{\"bufferView\":3,\"componentType\":5123,\"count\":3,\"type\":\"SCALAR\"}"
        "],"
        "\"skins\":[{\"joints\":[0]}],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"JOINTS_0\":1,\"WEIGHTS_0\":2},\"indices\":3}]}],"
        "\"nodes\":[{\"mesh\":0,\"skin\":0}],"
        "\"scenes\":[{\"nodes\":[0]}],\"scene\":0}";
    uint8_t bin32_wrap[140], bin32_zero[140], bin16[116];
    const float pos[9] = {0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f};
    const float wt[12] = {1.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f};
    const uint16_t idx[3] = {0u, 1u, 2u};
    const uint32_t j_wrap = 65536u;
    MiMemEntry_ e_wrap[1], e_zero[1], e_u16[1];
    MiMemFs_ mfs_wrap, mfs_zero, mfs_u16;
    LnvFileSystem fs_wrap, fs_zero, fs_u16;
    MiFx_ f;
    LnvModelImportOptions opts = lnv_model_import_options_init();
    LnvS3dAsset asset = {0};

    memset(bin32_wrap, 0, sizeof(bin32_wrap));
    memcpy(bin32_wrap, pos, sizeof(pos));
    memcpy(bin32_wrap + 36, &j_wrap, sizeof(j_wrap));
    memcpy(bin32_wrap + 84, wt, sizeof(wt));
    memcpy(bin32_wrap + 132, idx, sizeof(idx));

    memset(bin32_zero, 0, sizeof(bin32_zero));
    memcpy(bin32_zero, pos, sizeof(pos));
    memcpy(bin32_zero + 84, wt, sizeof(wt));
    memcpy(bin32_zero + 132, idx, sizeof(idx));

    memset(bin16, 0, sizeof(bin16));
    memcpy(bin16, pos, sizeof(pos));
    memcpy(bin16 + 60, wt, sizeof(wt));
    memcpy(bin16 + 108, idx, sizeof(idx));

    e_wrap[0].name = "j32.bin"; e_wrap[0].data = bin32_wrap; e_wrap[0].size = sizeof(bin32_wrap);
    e_zero[0].name = "j32.bin"; e_zero[0].data = bin32_zero; e_zero[0].size = sizeof(bin32_zero);
    e_u16[0].name  = "j16.bin"; e_u16[0].data  = bin16;      e_u16[0].size  = sizeof(bin16);
    mfs_wrap.entries = e_wrap; mfs_wrap.count = 1u; fs_wrap = mi_make_mem_fs_(&mfs_wrap);
    mfs_zero.entries = e_zero; mfs_zero.count = 1u; fs_zero = mi_make_mem_fs_(&mfs_zero);
    mfs_u16.entries  = e_u16;  mfs_u16.count  = 1u; fs_u16  = mi_make_mem_fs_(&mfs_u16);

    LNV_REQUIRE(mi_fx_init_(&f));
    opts.allow_external_files = true;
    LNV_CHECK_EQ_INT(lnv_model_import_gltf_memory(
                         f.scene, k_u32_gltf, sizeof(k_u32_gltf) - 1u, &fs_wrap, NULL, &opts, &asset, NULL),
                     LNV_ERR_INVALID_DATA);
    LNV_CHECK_EQ_INT(lnv_model_import_gltf_memory(
                         f.scene, k_u32_gltf, sizeof(k_u32_gltf) - 1u, &fs_zero, NULL, &opts, &asset, NULL),
                     LNV_ERR_INVALID_DATA);
    LNV_CHECK_EQ_INT(lnv_model_import_gltf_memory(
                         f.scene, k_u16_gltf, sizeof(k_u16_gltf) - 1u, &fs_u16, NULL, &opts, &asset, NULL),
                     LNV_OK);
    if (asset.id != 0u) lnv_s3d_asset_destroy(f.scene, asset);
    mi_fx_destroy_(&f);
}

typedef struct MiThreadCheckArgs_ {
    LnvScene3D *scene;
    const LnvFileSystem *fs;
    LnvResult r[5];
} MiThreadCheckArgs_;

static void mi_thread_check_fn_(void *user)
{
    MiThreadCheckArgs_ *a = (MiThreadCheckArgs_ *)user;
    LnvS3dAsset asset = {0};
    a->r[0] = lnv_model_import_gltf_memory(a->scene, "{", 1u, NULL, NULL, NULL, &asset, NULL);
    a->r[1] = lnv_model_import_gltf_fs(a->scene, a->fs, "missing.gltf", NULL, &asset, NULL);
    a->r[2] = lnv_model_import_obj_memory(a->scene, "x", 1u, NULL, NULL, NULL, &asset, NULL);
    a->r[3] = lnv_model_import_obj_fs(a->scene, a->fs, "missing.obj", NULL, &asset, NULL);
    a->r[4] = lnv_model_import_fs(a->scene, a->fs, "missing.gltf", NULL, &asset, NULL);
}

/* 32#11: all five public entry points enforce owner thread check. */
static void test_mi_batch3_wrong_thread_checks(void)
{
    MiMemFs_ empty_mfs = {NULL, 0u};
    LnvFileSystem fs = mi_make_mem_fs_(&empty_mfs);
    MiThreadCheckArgs_ args;
    MiFx_ f;
    LnvThread *th = NULL;
    int i;

    LNV_REQUIRE(mi_fx_init_ex_(&f, LNV_CONTEXT_CHECK_THREAD));
    memset(&args, 0, sizeof(args));
    args.scene = f.scene;
    args.fs = &fs;
    LNV_REQUIRE(lnv_thread_create(NULL, mi_thread_check_fn_, &args, "mi_wrong_thread", &th) == LNV_OK);
    lnv_thread_join(th);
    for (i = 0; i < 5; ++i) {
        LNV_CHECK_EQ_INT(args.r[i], LNV_ERR_WRONG_THREAD);
    }
    mi_fx_destroy_(&f);
}

typedef struct MiKdErrFsState_ {
    const char *mtl;
    size_t mtl_len;
    LnvResult tex_open_res;
    LnvResult tex_read_res;
    uint64_t tex_reported_size;
} MiKdErrFsState_;

typedef struct MiKdErrFile_ {
    bool is_mtl;
    size_t cursor;
} MiKdErrFile_;

static LnvResult mi_kef_open_(void *user, const char *path, LnvFile **out_f)
{
    MiKdErrFsState_ *st = (MiKdErrFsState_ *)user;
    MiKdErrFile_ *mf;
    bool is_mtl = (strcmp(path, "kd.mtl") == 0);
    if (!is_mtl && st->tex_open_res != LNV_OK) return st->tex_open_res;
    mf = (MiKdErrFile_ *)calloc(1u, sizeof(MiKdErrFile_));
    if (!mf) return LNV_ERR_OUT_OF_MEMORY;
    mf->is_mtl = is_mtl;
    *out_f = (LnvFile *)mf;
    return LNV_OK;
}

static void mi_kef_close_(void *user, LnvFile *file)
{
    (void)user;
    free(file);
}

static LnvResult mi_kef_size_(void *user, LnvFile *file, uint64_t *out_sz)
{
    MiKdErrFsState_ *st = (MiKdErrFsState_ *)user;
    MiKdErrFile_ *mf = (MiKdErrFile_ *)file;
    *out_sz = mf->is_mtl ? (uint64_t)st->mtl_len : st->tex_reported_size;
    return LNV_OK;
}

static LnvResult mi_kef_read_(void *user, LnvFile *file, void *buf, size_t cap, size_t *out_n)
{
    MiKdErrFsState_ *st = (MiKdErrFsState_ *)user;
    MiKdErrFile_ *mf = (MiKdErrFile_ *)file;
    size_t rem, n;
    if (!mf->is_mtl) {
        if (st->tex_read_res != LNV_OK) return st->tex_read_res;
        *out_n = 0u;
        return LNV_OK;
    }
    if (mf->cursor >= st->mtl_len) { *out_n = 0u; return LNV_OK; }
    rem = st->mtl_len - mf->cursor;
    n = cap < rem ? cap : rem;
    memcpy(buf, st->mtl + mf->cursor, n);
    mf->cursor += n;
    *out_n = n;
    return LNV_OK;
}

/* 32#15 & KI-285: texture upload/read errors, map_Bump wiring, line continuation & comments, tangents. */
static void test_mi_batch3_obj_textures_syntax_and_tangents(void)
{
    static const char k_obj_cont[] =
        "# comment \\\n"
        "mtllib cont.mtl\n"
        "usemtl m0\n"
        "v 0 0 \\\n"
        "0 # origin\n"
        "v 1 0 0\n"
        "v 0 1 0\n"
        "vt 0 0 # uv0\n"
        "vt 1 0\n"
        "vt 0 1\n"
        "f 1/1 2/2\\\n"
        "3/3 # tri\n";
    static const char k_mtl_cont[] =
        "newmtl m0\n"
        "Kd 1.0 \\\n"
        "0.2 0.1 # rgb\n"
        "map_Bump -bm 0.5 norm.png\n";
    static const char k_obj_two_tex[] =
        "mtllib two.mtl\n"
        "usemtl a\n"
        "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n";
    static const char k_mtl_two_tex[] =
        "newmtl a\nmap_Kd tex.png\nnewmtl b\nmap_Kd tex.png\n";
    static const char k_obj_kd[] =
        "mtllib kd.mtl\nusemtl a\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n";
    static const char k_mtl_kd[] =
        "newmtl a\nmap_Kd tex.png\n";
    static const char k_mtl_bad_png[] =
        "newmtl a\nmap_Kd bad.png\n";
    static const char k_obj_bad_png[] =
        "mtllib bad.mtl\nusemtl a\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n";
    static const char k_gltf_norm_tan[] =
        "{\"asset\":{\"version\":\"2.0\"},\"nodes\":[{\"mesh\":0}],"
        "\"images\":[{\"uri\":\"data:image/png;base64,"
        "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8DwHwAFAAH/iZk9HQAAAABJRU5ErkJggg==\"}],"
        "\"textures\":[{\"source\":0}],"
        "\"materials\":[{\"normalTexture\":{\"index\":0}}],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"TEXCOORD_0\":1},\"material\":0}]}],"
        "\"accessors\":["
        "{\"componentType\":5126,\"count\":1500,\"type\":\"VEC3\"},"
        "{\"componentType\":5126,\"count\":1500,\"type\":\"VEC2\"}"
        "]}";
    static const uint8_t k_bad_png[8] = {0x89u, 'P', 'N', 'G', 0x00u, 0x00u, 0x00u, 0x00u};
    MiMemEntry_ entries[6];
    MiMemFs_ mfs;
    LnvFileSystem fs;
    MiKdErrFsState_ err_fst;
    LnvFileSystem err_fs = lnv_file_system_init();
    MiFx_ f;
    LnvModelImportOptions opts = lnv_model_import_options_init();
    LnvModelImportStats stats = lnv_model_import_stats_init();
    LnvS3dAsset asset = {0};
    uint64_t base_live;

    entries[0].name = "cont.mtl"; entries[0].data = k_mtl_cont;      entries[0].size = sizeof(k_mtl_cont) - 1u;
    entries[1].name = "norm.png"; entries[1].data = k_mi_test_png_1x1_; entries[1].size = sizeof(k_mi_test_png_1x1_);
    entries[2].name = "two.mtl";  entries[2].data = k_mtl_two_tex;   entries[2].size = sizeof(k_mtl_two_tex) - 1u;
    entries[3].name = "tex.png";  entries[3].data = k_mi_test_png_1x1_; entries[3].size = sizeof(k_mi_test_png_1x1_);
    entries[4].name = "bad.mtl";  entries[4].data = k_mtl_bad_png;   entries[4].size = sizeof(k_mtl_bad_png) - 1u;
    entries[5].name = "bad.png";  entries[5].data = k_bad_png;       entries[5].size = sizeof(k_bad_png);
    mfs.entries = entries;
    mfs.count = 6u;
    fs = mi_make_mem_fs_(&mfs);

    LNV_REQUIRE(mi_fx_init_(&f));
    opts.allow_external_files = true;
    opts.decode_textures = true;

    /* Line continuation, EOL comments, and map_Bump texture upload. */
    stats = lnv_model_import_stats_init();
    LNV_CHECK_EQ_INT(lnv_model_import_obj_memory(
                         f.scene, k_obj_cont, sizeof(k_obj_cont) - 1u, &fs, NULL, &opts, &asset, &stats),
                     LNV_OK);
    LNV_CHECK(stats.vertices_total == 3u && stats.triangles_total == 1u);
    LNV_CHECK(stats.textures_created == 1u);
    if (asset.id != 0u) { lnv_s3d_asset_destroy(f.scene, asset); asset.id = 0u; }

    /* Warm handles before leak-checked failure tests. */
    base_live = f.alloc.live_bytes;

    /* max_textures exceeded on second map_Kd must fail instead of being swallowed. */
    opts.max_textures = 1u;
    LNV_CHECK_EQ_INT(lnv_model_import_obj_memory(
                         f.scene, k_obj_two_tex, sizeof(k_obj_two_tex) - 1u, &fs, NULL, &opts, &asset, NULL),
                     LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(asset.id == 0u);
    opts.max_textures = 0u;

    /* Corrupt PNG decode error must propagate instead of being swallowed. */
    LNV_CHECK(lnv_model_import_obj_memory(
                  f.scene, k_obj_bad_png, sizeof(k_obj_bad_png) - 1u, &fs, NULL, &opts, &asset, NULL) != LNV_OK);
    LNV_CHECK(asset.id == 0u);

    /* KI-285: non-NOT_FOUND map_Kd sandbox read errors must propagate; NOT_FOUND continues cleanly. */
    err_fs.user = &err_fst;
    err_fs.open_read = mi_kef_open_;
    err_fs.close = mi_kef_close_;
    err_fs.read = mi_kef_read_;
    err_fs.file_size = mi_kef_size_;
    opts.max_file_bytes = 64u;

    memset(&err_fst, 0, sizeof(err_fst));
    err_fst.mtl = k_mtl_kd;
    err_fst.mtl_len = sizeof(k_mtl_kd) - 1u;
    err_fst.tex_open_res = LNV_ERR_NOT_FOUND;
    LNV_CHECK_EQ_INT(lnv_model_import_obj_memory(
                         f.scene, k_obj_kd, sizeof(k_obj_kd) - 1u, &err_fs, NULL, &opts, &asset, NULL),
                     LNV_OK);
    if (asset.id != 0u) { lnv_s3d_asset_destroy(f.scene, asset); asset.id = 0u; }

    base_live = f.alloc.live_bytes;
    memset(&err_fst, 0, sizeof(err_fst));
    err_fst.mtl = k_mtl_kd;
    err_fst.mtl_len = sizeof(k_mtl_kd) - 1u;
    err_fst.tex_reported_size = 100u; /* > max_file_bytes specifically on map_Kd tex.png */
    LNV_CHECK_EQ_INT(lnv_model_import_obj_memory(
                         f.scene, k_obj_kd, sizeof(k_obj_kd) - 1u, &err_fs, NULL, &opts, &asset, NULL),
                     LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(asset.id == 0u);

    memset(&err_fst, 0, sizeof(err_fst));
    err_fst.mtl = k_mtl_kd;
    err_fst.mtl_len = sizeof(k_mtl_kd) - 1u;
    err_fst.tex_reported_size = 16u;
    err_fst.tex_read_res = LNV_ERR_IO;
    LNV_CHECK_EQ_INT(lnv_model_import_obj_memory(
                         f.scene, k_obj_kd, sizeof(k_obj_kd) - 1u, &err_fs, NULL, &opts, &asset, NULL),
                     LNV_ERR_IO);
    LNV_CHECK(asset.id == 0u);
    LNV_CHECK(f.alloc.live_bytes == base_live);

    /* generate_missing_tangents=true allocates tangents (+scratch) for normal-mapped glTF missing TANGENT:
     * with 1500 verts, base mesh arrays ~ 78 KiB; with tan (24 KiB) + tan1/tan2 scratch (36 KiB) ~ 138 KiB. */
    opts = lnv_model_import_options_init();
    opts.max_memory_budget_bytes = 110000u;
    opts.generate_missing_tangents = false;
    LNV_CHECK_EQ_INT(lnv_model_import_gltf_memory(
                         f.scene, k_gltf_norm_tan, sizeof(k_gltf_norm_tan) - 1u, NULL, NULL, &opts, &asset, NULL),
                     LNV_OK);
    if (asset.id != 0u) { lnv_s3d_asset_destroy(f.scene, asset); asset.id = 0u; }
    opts.generate_missing_tangents = true;
    LNV_CHECK_EQ_INT(lnv_model_import_gltf_memory(
                         f.scene, k_gltf_norm_tan, sizeof(k_gltf_norm_tan) - 1u, NULL, NULL, &opts, &asset, NULL),
                     LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(asset.id == 0u);

    mi_fx_destroy_(&f);
}

extern LnvResult lnv_mi_compute_tangents_(const LnvVec3 *pos, const LnvVec3 *nrm, const LnvVec2 *uv0,
                                          uint32_t vcount, uint32_t v_base,
                                          const uint32_t *idx, uint32_t icount,
                                          LnvVec4 *out_tangents, const LnvAllocator *alloc);

static void test_mi_batch3_tangent_math_and_dup_mtl(void)
{
    const LnvAllocator *a = lnv_default_allocator();
    /* V-down quad facing +Z: U increases along +X, V increases along -Y (glTF image convention). */
    const LnvVec3 pos[4] = {
        {0.f, 1.f, 0.f}, {1.f, 1.f, 0.f}, {1.f, 0.f, 0.f}, {0.f, 0.f, 0.f}
    };
    const LnvVec3 nrm[4] = {
        {0.f, 0.f, 1.f}, {0.f, 0.f, 1.f}, {0.f, 0.f, 1.f}, {0.f, 0.f, 1.f}
    };
    const LnvVec2 uv_std[4] = {{0.f, 0.f}, {1.f, 0.f}, {1.f, 1.f}, {0.f, 1.f}};
    const LnvVec2 uv_mir[4] = {{1.f, 0.f}, {0.f, 0.f}, {0.f, 1.f}, {1.f, 1.f}};
    const LnvVec2 uv_deg[4] = {{0.f, 0.f}, {0.f, 0.f}, {0.f, 0.f}, {0.f, 0.f}};
    const uint32_t idx[6] = {0u, 2u, 1u, 0u, 3u, 2u};
    LnvVec4 tan[4];
    uint32_t i;

    /* Standard glTF V-down quad: N=(0,0,+1), T=(+1,0,0), dP/dV=(0,-1,0) => cross(N,T)*w = -dP/dV => w=+1. */
    LNV_CHECK_EQ_INT(lnv_mi_compute_tangents_(pos, nrm, uv_std, 4u, 0u, idx, 6u, tan, a), LNV_OK);
    for (i = 0u; i < 4u; ++i) {
        LNV_CHECK(fabsf(tan[i].x - 1.0f) < 1e-4f);
        LNV_CHECK(fabsf(tan[i].y) < 1e-4f);
        LNV_CHECK(fabsf(tan[i].z) < 1e-4f);
        LNV_CHECK(tan[i].w == 1.0f);
    }

    /* Mirrored U with V-down: T=(-1,0,0), dP/dV=(0,-1,0) => w=-1. */
    LNV_CHECK_EQ_INT(lnv_mi_compute_tangents_(pos, nrm, uv_mir, 4u, 0u, idx, 6u, tan, a), LNV_OK);
    for (i = 0u; i < 4u; ++i) {
        LNV_CHECK(fabsf(tan[i].x + 1.0f) < 1e-4f);
        LNV_CHECK(fabsf(tan[i].y) < 1e-4f);
        LNV_CHECK(fabsf(tan[i].z) < 1e-4f);
        LNV_CHECK(tan[i].w == -1.0f);
    }

    /* Degenerate UV: finite unit tangent orthogonal to normal, |w| == 1. */
    LNV_CHECK_EQ_INT(lnv_mi_compute_tangents_(pos, nrm, uv_deg, 4u, 0u, idx, 6u, tan, a), LNV_OK);
    for (i = 0u; i < 4u; ++i) {
        float len = sqrtf(tan[i].x * tan[i].x + tan[i].y * tan[i].y + tan[i].z * tan[i].z);
        float ndott = tan[i].x * nrm[i].x + tan[i].y * nrm[i].y + tan[i].z * nrm[i].z;
        LNV_CHECK(isfinite(len) && fabsf(len - 1.0f) < 1e-4f);
        LNV_CHECK(fabsf(ndott) < 1e-4f);
        LNV_CHECK(tan[i].w == 1.0f || tan[i].w == -1.0f);
    }

    /* Non-zero v_base slice (multi-primitive glTF case). */
    {
        const uint32_t idx_off[6] = {10u, 12u, 11u, 10u, 13u, 12u};
        LNV_CHECK_EQ_INT(lnv_mi_compute_tangents_(pos, nrm, uv_std, 4u, 10u, idx_off, 6u, tan, a), LNV_OK);
        LNV_CHECK(fabsf(tan[0].x - 1.0f) < 1e-4f && tan[0].w == 1.0f);
    }

    /* Duplicate newmtl name must preserve first-match (with tex.png on first entry, not second). */
    {
        static const char k_obj_dup[] =
            "mtllib dup.mtl\nusemtl dup\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n";
        static const char k_mtl_dup[] =
            "newmtl dup\nKd 1 0 0\nmap_Kd tex.png\nnewmtl dup\nKd 0 1 0\n";
        MiMemEntry_ entries[2];
        MiMemFs_ mfs;
        LnvFileSystem fs;
        MiFx_ f;
        LnvModelImportOptions opts = lnv_model_import_options_init();
        LnvModelImportStats stats = lnv_model_import_stats_init();
        LnvS3dAsset asset = {0};

        entries[0].name = "dup.mtl"; entries[0].data = k_mtl_dup; entries[0].size = sizeof(k_mtl_dup) - 1u;
        entries[1].name = "tex.png"; entries[1].data = k_mi_test_png_1x1_; entries[1].size = sizeof(k_mi_test_png_1x1_);
        mfs.entries = entries; mfs.count = 2u; fs = mi_make_mem_fs_(&mfs);

        LNV_REQUIRE(mi_fx_init_(&f));
        opts.allow_external_files = true;
        opts.decode_textures = true;
        LNV_CHECK_EQ_INT(lnv_model_import_obj_memory(
                             f.scene, k_obj_dup, sizeof(k_obj_dup) - 1u, &fs, NULL, &opts, &asset, &stats),
                         LNV_OK);
        LNV_CHECK(stats.materials_created == 2u);
        LNV_CHECK(stats.textures_created == 1u);
        if (asset.id != 0u) lnv_s3d_asset_destroy(f.scene, asset);
        mi_fx_destroy_(&f);
    }
}

/* PR #336 Claude request: glTF 2.0 component-alignment checks for regular/sparse accessors, stride,
 * base64 buffers, and unaligned GLB caller pointers (prevents UBSan misalignment in cgltf). */
static void test_mi_gltf_alignment(void)
{
    static const char k_unaligned_acc_off[] =
        "{\"asset\":{\"version\":\"2.0\"},"
        "\"buffers\":[{\"uri\":\"data:application/octet-stream;base64,"
        "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA==\",\"byteLength\":43}],"
        "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":1,\"byteLength\":36}],"
        "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"}],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}],"
        "\"nodes\":[{\"mesh\":0}],\"scenes\":[{\"nodes\":[0]}],\"scene\":0}";
    static const char k_unaligned_stride[] =
        "{\"asset\":{\"version\":\"2.0\"},"
        "\"buffers\":[{\"uri\":\"data:application/octet-stream;base64,"
        "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=\",\"byteLength\":44}],"
        "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":40,\"byteStride\":13}],"
        "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"}],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}],"
        "\"nodes\":[{\"mesh\":0}],\"scenes\":[{\"nodes\":[0]}],\"scene\":0}";
    static const char k_unaligned_sparse_idx[] =
        "{\"asset\":{\"version\":\"2.0\"},"
        "\"buffers\":[{\"uri\":\"data:application/octet-stream;base64,"
        "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\",\"byteLength\":60}],"
        "\"bufferViews\":["
        "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},"
        "{\"buffer\":0,\"byteOffset\":37,\"byteLength\":4},"
        "{\"buffer\":0,\"byteOffset\":44,\"byteLength\":12}"
        "],"
        "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\","
        "\"sparse\":{\"count\":1,"
        "\"indices\":{\"bufferView\":1,\"byteOffset\":0,\"componentType\":5123},"
        "\"values\":{\"bufferView\":2,\"byteOffset\":0}}}],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}],"
        "\"nodes\":[{\"mesh\":0}],\"scenes\":[{\"nodes\":[0]}],\"scene\":0}";
    static const char k_unaligned_sparse_val[] =
        "{\"asset\":{\"version\":\"2.0\"},"
        "\"buffers\":[{\"uri\":\"data:application/octet-stream;base64,"
        "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\",\"byteLength\":60}],"
        "\"bufferViews\":["
        "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},"
        "{\"buffer\":0,\"byteOffset\":36,\"byteLength\":4},"
        "{\"buffer\":0,\"byteOffset\":42,\"byteLength\":12}"
        "],"
        "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\","
        "\"sparse\":{\"count\":1,"
        "\"indices\":{\"bufferView\":1,\"byteOffset\":0,\"componentType\":5123},"
        "\"values\":{\"bufferView\":2,\"byteOffset\":0}}}],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0}}]}],"
        "\"nodes\":[{\"mesh\":0}],\"scenes\":[{\"nodes\":[0]}],\"scene\":0}";
    static const char k_valid_base64[] =
        "{\"asset\":{\"version\":\"2.0\"},"
        "\"buffers\":[{\"uri\":\"data:application/octet-stream;base64,"
        "AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAAAAAAAAAAAAA=\",\"byteLength\":44}],"
        "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},"
        "{\"buffer\":0,\"byteOffset\":36,\"byteLength\":6}],"
        "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"},"
        "{\"bufferView\":1,\"componentType\":5123,\"count\":3,\"type\":\"SCALAR\"}],"
        "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"indices\":1}]}],"
        "\"nodes\":[{\"mesh\":0}],\"scenes\":[{\"nodes\":[0]}],\"scene\":0}";
    MiFx_ f;
    LnvModelImportOptions opts = lnv_model_import_options_init();
    LnvModelImportStats stats;
    LnvS3dAsset asset = {0u};

    LNV_REQUIRE(mi_fx_init_(&f));
    LNV_CHECK_EQ_INT(lnv_model_import_gltf_memory(
                         f.scene, k_unaligned_acc_off, sizeof(k_unaligned_acc_off) - 1u, NULL, NULL, &opts, &asset, &stats),
                     LNV_ERR_INVALID_DATA);
    LNV_CHECK_EQ_INT(lnv_model_import_gltf_memory(
                         f.scene, k_unaligned_stride, sizeof(k_unaligned_stride) - 1u, NULL, NULL, &opts, &asset, &stats),
                     LNV_ERR_INVALID_DATA);
    LNV_CHECK_EQ_INT(lnv_model_import_gltf_memory(
                         f.scene, k_unaligned_sparse_idx, sizeof(k_unaligned_sparse_idx) - 1u, NULL, NULL, &opts, &asset, &stats),
                     LNV_ERR_INVALID_DATA);
    LNV_CHECK_EQ_INT(lnv_model_import_gltf_memory(
                         f.scene, k_unaligned_sparse_val, sizeof(k_unaligned_sparse_val) - 1u, NULL, NULL, &opts, &asset, &stats),
                     LNV_ERR_INVALID_DATA);
    /* Valid base64 buffer must stay aligned and succeed. */
    asset.id = 0u;
    LNV_CHECK_EQ_INT(lnv_model_import_gltf_memory(
                         f.scene, k_valid_base64, sizeof(k_valid_base64) - 1u, NULL, NULL, &opts, &asset, &stats),
                     LNV_OK);
    if (asset.id != 0u) lnv_s3d_asset_destroy(f.scene, asset);

    /* Unaligned GLB caller pointer (buf + 1) must be copied to an aligned buffer and import cleanly. */
    {
        static const char k_glb_json[] =
            "{\"asset\":{\"version\":\"2.0\"},"
            "\"buffers\":[{\"byteLength\":44}],"
            "\"bufferViews\":[{\"buffer\":0,\"byteOffset\":0,\"byteLength\":36},"
            "{\"buffer\":0,\"byteOffset\":36,\"byteLength\":6}],"
            "\"accessors\":[{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"},"
            "{\"bufferView\":1,\"componentType\":5123,\"count\":3,\"type\":\"SCALAR\"}],"
            "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0},\"indices\":1}]}],"
            "\"nodes\":[{\"mesh\":0}],\"scenes\":[{\"nodes\":[0]}],\"scene\":0}";
        uint32_t jlen = (uint32_t)(sizeof(k_glb_json) - 1u);
        uint32_t jpad = (jlen + 3u) & ~3u;
        uint32_t total = 12u + 8u + jpad + 8u + 44u;
        uint8_t raw[600];
        const float pos[9] = {0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, 0.f};
        const uint16_t idx[3] = {0u, 1u, 2u};
        uint32_t v;
        size_t o = 1u; /* Intentionally start GLB at offset 1 (unaligned). */
        LNV_REQUIRE(total + 1u <= sizeof(raw));
        memset(raw, 0, sizeof(raw));
        memcpy(raw + o, "glTF", 4u); o += 4u;
        v = 2u; memcpy(raw + o, &v, 4u); o += 4u;
        v = total; memcpy(raw + o, &v, 4u); o += 4u;
        v = jpad; memcpy(raw + o, &v, 4u); o += 4u;
        v = 0x4E4F534Au; memcpy(raw + o, &v, 4u); o += 4u;
        memcpy(raw + o, k_glb_json, jlen);
        if (jpad > jlen) memset(raw + o + jlen, ' ', jpad - jlen);
        o += jpad;
        v = 44u; memcpy(raw + o, &v, 4u); o += 4u;
        v = 0x004E4942u; memcpy(raw + o, &v, 4u); o += 4u;
        memcpy(raw + o, pos, sizeof(pos)); o += sizeof(pos);
        memcpy(raw + o, idx, sizeof(idx));

        asset.id = 0u;
        LNV_CHECK_EQ_INT(lnv_model_import_gltf_memory(
                             f.scene, raw + 1u, total, NULL, NULL, &opts, &asset, &stats),
                         LNV_OK);
        if (asset.id != 0u) lnv_s3d_asset_destroy(f.scene, asset);
    }
    mi_fx_destroy_(&f);
}

static void test_mi_batch3_obj_hash_names_and_norm_prio(void)
{
    /* Material #1 vs Material #2 must not collide after '#' handling; name/path lines preserve '#',
     * while leading '#' and whitespace-preceded '#' on numeric lines act as comments. */
    static const char k_obj_hash[] =
        "  # leading comment\n"
        "mtllib mat#lib.mtl\n"
        "o Mesh#A\n"
        "g Group#1\n"
        "v 0 0 0 # origin\n"
        "v 1 0 0\n"
        "v 0 1 0\n"
        "vt 0 0 # bottom-left\n"
        "vt 1 0\n"
        "vt 0 1\n"
        "usemtl Material #1\n"
        "f 1/1 2/2 3/3 # tri 1\n"
        "usemtl Material #2\n"
        "f 1/1 2/2 3/3\n";
    static const char k_mtl_hash[] =
        "# comment line\n"
        "newmtl Material #1\n"
        "Kd 1 0 0 # red\n"
        "newmtl Material #2\n"
        "Kd 0 1 0\n"
        "map_Kd tex#2.png\n";
    /* norm must win over map_Bump regardless of order (corrupt PNG on map_Bump would fail if chosen). */
    static const char k_obj_norm1[] =
        "mtllib n1.mtl\nusemtl M\nv 0 1 0\nv 1 1 0\nv 1 0 0\nvt 0 0\nvt 1 0\nvt 1 1\nf 1/1 2/2 3/3\n";
    static const char k_obj_norm2[] =
        "mtllib n2.mtl\nusemtl M\nv 0 1 0\nv 1 1 0\nv 1 0 0\nvt 0 0\nvt 1 0\nvt 1 1\nf 1/1 2/2 3/3\n";
    static const char k_mtl_norm1[] =
        "newmtl M\nmap_Bump -bm 2.0 bad_bump.png\nnorm -bm 0.5 good_norm#1.png\n";
    static const char k_mtl_norm2[] =
        "newmtl M\nnorm -bm 0.5 good_norm#1.png\nmap_Bump -bm 2.0 bad_bump.png\n";
    static const char k_obj_tight_hash[] =
        "v 0 0 0#notacomment\nv 1 0 0\nv 0 1 0\nf 1 2 3\n";
    static const uint8_t k_bad_png[8] = {0x89u, 'P', 'N', 'G', 0x00u, 0x00u, 0x00u, 0x00u};
    MiMemEntry_ entries[6];
    MiMemFs_ mfs;
    LnvFileSystem fs;
    MiFx_ f;
    LnvModelImportOptions opts = lnv_model_import_options_init();
    LnvModelImportStats stats = lnv_model_import_stats_init();
    LnvS3dAsset asset = {0};

    entries[0].name = "mat#lib.mtl";     entries[0].data = k_mtl_hash;          entries[0].size = sizeof(k_mtl_hash) - 1u;
    entries[1].name = "tex#2.png";       entries[1].data = k_mi_test_png_1x1_;  entries[1].size = sizeof(k_mi_test_png_1x1_);
    entries[2].name = "n1.mtl";          entries[2].data = k_mtl_norm1;         entries[2].size = sizeof(k_mtl_norm1) - 1u;
    entries[3].name = "n2.mtl";          entries[3].data = k_mtl_norm2;         entries[3].size = sizeof(k_mtl_norm2) - 1u;
    entries[4].name = "good_norm#1.png"; entries[4].data = k_mi_test_png_1x1_;  entries[4].size = sizeof(k_mi_test_png_1x1_);
    entries[5].name = "bad_bump.png";    entries[5].data = k_bad_png;           entries[5].size = sizeof(k_bad_png);
    mfs.entries = entries;
    mfs.count = 6u;
    fs = mi_make_mem_fs_(&mfs);

    LNV_REQUIRE(mi_fx_init_(&f));
    opts.allow_external_files = true;
    opts.decode_textures = true;

    LNV_CHECK_EQ_INT(lnv_model_import_obj_memory(
                         f.scene, k_obj_hash, sizeof(k_obj_hash) - 1u, &fs, NULL, &opts, &asset, &stats),
                     LNV_OK);
    LNV_CHECK(stats.materials_created == 2u);
    LNV_CHECK(stats.textures_created == 1u);
    if (asset.id != 0u) { lnv_s3d_asset_destroy(f.scene, asset); asset.id = 0u; }

    stats = lnv_model_import_stats_init();
    LNV_CHECK_EQ_INT(lnv_model_import_obj_memory(
                         f.scene, k_obj_norm1, sizeof(k_obj_norm1) - 1u, &fs, NULL, &opts, &asset, &stats),
                     LNV_OK);
    LNV_CHECK(stats.textures_created == 1u);
    if (asset.id != 0u) { lnv_s3d_asset_destroy(f.scene, asset); asset.id = 0u; }

    stats = lnv_model_import_stats_init();
    LNV_CHECK_EQ_INT(lnv_model_import_obj_memory(
                         f.scene, k_obj_norm2, sizeof(k_obj_norm2) - 1u, &fs, NULL, &opts, &asset, &stats),
                     LNV_OK);
    LNV_CHECK(stats.textures_created == 1u);
    if (asset.id != 0u) { lnv_s3d_asset_destroy(f.scene, asset); asset.id = 0u; }

    /* Without preceding whitespace on a non-name statement, '#' is not a comment. */
    LNV_CHECK_EQ_INT(lnv_model_import_obj_memory(
                         f.scene, k_obj_tight_hash, sizeof(k_obj_tight_hash) - 1u, NULL, NULL, &opts, &asset, NULL),
                     LNV_ERR_INVALID_DATA);
    LNV_CHECK(asset.id == 0u);

    mi_fx_destroy_(&f);
}

/* R6: Untrusted glTF cameras and lights with non-finite, zero, negative, or inverted bounds must be rejected. */
static void test_mi_gltf_invalid_camera_and_light(void)
{
    static const char k_bad_persp_fov[] =
        "{\"asset\":{\"version\":\"2.0\"},"
        "\"cameras\":[{\"type\":\"perspective\",\"perspective\":{\"yfov\":0.0,\"znear\":0.1}}],"
        "\"nodes\":[{\"camera\":0}]}";
    static const char k_bad_persp_zfar[] =
        "{\"asset\":{\"version\":\"2.0\"},"
        "\"cameras\":[{\"type\":\"perspective\",\"perspective\":{\"yfov\":1.0,\"znear\":5.0,\"zfar\":1.0}}],"
        "\"nodes\":[{\"camera\":0}]}";
    static const char k_bad_ortho_mag[] =
        "{\"asset\":{\"version\":\"2.0\"},"
        "\"cameras\":[{\"type\":\"orthographic\",\"orthographic\":{\"xmag\":0.0,\"ymag\":1.0,\"znear\":0.1,\"zfar\":10.0}}],"
        "\"nodes\":[{\"camera\":0}]}";
    static const char k_bad_light_neg[] =
        "{\"asset\":{\"version\":\"2.0\"},"
        "\"extensionsUsed\":[\"KHR_lights_punctual\"],"
        "\"extensions\":{\"KHR_lights_punctual\":{\"lights\":[{\"type\":\"point\",\"intensity\":-5.0,\"color\":[1,1,1]}]}},"
        "\"nodes\":[{\"extensions\":{\"KHR_lights_punctual\":{\"light\":0}}}]}";
    static const char k_bad_spot_cone[] =
        "{\"asset\":{\"version\":\"2.0\"},"
        "\"extensionsUsed\":[\"KHR_lights_punctual\"],"
        "\"extensions\":{\"KHR_lights_punctual\":{\"lights\":[{\"type\":\"spot\",\"intensity\":1.0,"
        "\"spot\":{\"innerConeAngle\":1.2,\"outerConeAngle\":0.5}}]}},"
        "\"nodes\":[{\"extensions\":{\"KHR_lights_punctual\":{\"light\":0}}}]}";
    static const char k_good_cam_light[] =
        "{\"asset\":{\"version\":\"2.0\"},"
        "\"extensionsUsed\":[\"KHR_lights_punctual\"],"
        "\"cameras\":[{\"type\":\"perspective\",\"perspective\":{\"yfov\":1.0,\"znear\":0.1,\"zfar\":100.0}}],"
        "\"extensions\":{\"KHR_lights_punctual\":{\"lights\":[{\"type\":\"spot\",\"intensity\":2.0,\"color\":[1,0.5,0.2],"
        "\"spot\":{\"innerConeAngle\":0.3,\"outerConeAngle\":0.6}}]}},"
        "\"nodes\":[{\"camera\":0,\"extensions\":{\"KHR_lights_punctual\":{\"light\":0}}}]}";
    MiFx_ f;
    LnvModelImportOptions opts = lnv_model_import_options_init();
    LnvS3dAsset asset = {0};

    LNV_REQUIRE(mi_fx_init_(&f));

    LNV_CHECK_EQ_INT(lnv_model_import_gltf_memory(
                         f.scene, k_bad_persp_fov, sizeof(k_bad_persp_fov) - 1u, NULL, NULL, &opts, &asset, NULL),
                     LNV_ERR_INVALID_DATA);
    LNV_CHECK(asset.id == 0u);
    LNV_CHECK_EQ_INT(lnv_model_import_gltf_memory(
                         f.scene, k_bad_persp_zfar, sizeof(k_bad_persp_zfar) - 1u, NULL, NULL, &opts, &asset, NULL),
                     LNV_ERR_INVALID_DATA);
    LNV_CHECK(asset.id == 0u);
    LNV_CHECK_EQ_INT(lnv_model_import_gltf_memory(
                         f.scene, k_bad_ortho_mag, sizeof(k_bad_ortho_mag) - 1u, NULL, NULL, &opts, &asset, NULL),
                     LNV_ERR_INVALID_DATA);
    LNV_CHECK(asset.id == 0u);
    LNV_CHECK_EQ_INT(lnv_model_import_gltf_memory(
                         f.scene, k_bad_light_neg, sizeof(k_bad_light_neg) - 1u, NULL, NULL, &opts, &asset, NULL),
                     LNV_ERR_INVALID_DATA);
    LNV_CHECK(asset.id == 0u);
    LNV_CHECK_EQ_INT(lnv_model_import_gltf_memory(
                         f.scene, k_bad_spot_cone, sizeof(k_bad_spot_cone) - 1u, NULL, NULL, &opts, &asset, NULL),
                     LNV_ERR_INVALID_DATA);
    LNV_CHECK(asset.id == 0u);

    /* Valid camera and spot light must still import cleanly. */
    LNV_CHECK_EQ_INT(lnv_model_import_gltf_memory(
                         f.scene, k_good_cam_light, sizeof(k_good_cam_light) - 1u, NULL, NULL, &opts, &asset, NULL),
                     LNV_OK);
    if (asset.id != 0u) lnv_s3d_asset_destroy(f.scene, asset);

    mi_fx_destroy_(&f);
}

LNV_TEST_SUITE(model_import) = {
    {"ext.model_import.gltf_asset_lifecycle", test_mi_gltf_asset_lifecycle},
    {"ext.model_import.gltf_padded_data_uri_images", test_mi_gltf_padded_data_uri_images},
    {"ext.model_import.obj_mtl_and_locale", test_mi_obj_mtl_and_locale},
    {"ext.model_import.security_and_rollback", test_mi_security_and_rollback},
    {"ext.model_import.gltf_joints_bounds_and_percent_uri", test_mi_gltf_joints_bounds_and_percent_uri},
    {"ext.model_import.batch3_sparse_and_stride_safety", test_mi_batch3_sparse_and_stride_safety},
    {"ext.model_import.batch3_anim_limits_and_short_ibm", test_mi_batch3_anim_limits_and_short_ibm},
    {"ext.model_import.batch3_fs_short_read_and_shrink_oom", test_mi_batch3_fs_short_read_and_shrink_oom},
    {"ext.model_import.batch3_obj_mtllib_errors", test_mi_batch3_obj_mtllib_errors},
    {"ext.model_import.batch3_budget_and_limits", test_mi_batch3_budget_and_limits},
    {"ext.model_import.batch3_dot_relative_base_dir", test_mi_batch3_dot_relative_base_dir},
    {"ext.model_import.batch3_obj_float_overflow", test_mi_batch3_obj_float_overflow},
    {"ext.model_import.batch3_obj_usemtl_index", test_mi_batch3_obj_usemtl_index},
    {"ext.model_import.batch3_gltf_joints_component_types", test_mi_batch3_gltf_joints_component_types},
    {"ext.model_import.batch3_wrong_thread_checks", test_mi_batch3_wrong_thread_checks},
    {"ext.model_import.batch3_obj_textures_syntax_and_tangents", test_mi_batch3_obj_textures_syntax_and_tangents},
    {"ext.model_import.batch3_tangent_math_and_dup_mtl", test_mi_batch3_tangent_math_and_dup_mtl},
    {"ext.model_import.gltf_alignment", test_mi_gltf_alignment},
    {"ext.model_import.batch3_obj_hash_names_and_norm_prio", test_mi_batch3_obj_hash_names_and_norm_prio},
    {"ext.model_import.gltf_invalid_camera_and_light", test_mi_gltf_invalid_camera_and_light},
};
LNV_TEST_SUITE_COUNT(model_import);
