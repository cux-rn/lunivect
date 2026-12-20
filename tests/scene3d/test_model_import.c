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

static bool mi_fx_init_(MiFx_ *f)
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

LNV_TEST_SUITE(model_import) = {
    {"ext.model_import.gltf_asset_lifecycle", test_mi_gltf_asset_lifecycle},
    {"ext.model_import.gltf_padded_data_uri_images", test_mi_gltf_padded_data_uri_images},
    {"ext.model_import.obj_mtl_and_locale", test_mi_obj_mtl_and_locale},
    {"ext.model_import.security_and_rollback", test_mi_security_and_rollback},
    {"ext.model_import.gltf_joints_bounds_and_percent_uri", test_mi_gltf_joints_bounds_and_percent_uri},
};
LNV_TEST_SUITE_COUNT(model_import);
