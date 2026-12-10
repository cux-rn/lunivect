/*
 * Lunivect Game2D - asynchronous scene-scoped asset loader and refcounted cache
 * (T4-G2D-01, RFC-0020 §7.2).
 * SPDX-License-Identifier: MIT
 */
#include "g2d_internal.h"
#include "lunivect/core/atomic.h"
#include "lunivect/core/job.h"

#if defined(LNV_HAS_IMAGE)
#  include "lunivect/image.h"
#endif

#define G2D_MAX_ASSET_FILE_BYTES (64u * 1024u * 1024u) /* 64 MiB per async asset */
#define G2D_MAX_ASSET_GROUPS     16u

typedef struct G2dLoadTask_ {
    LnvJob              job;
    LnvContext         *ctx;
    const LnvAllocator *alloc;
    const LnvFileSystem *fs;
    char               *path;
    size_t              path_len;
    LnvG2dAssetKind     kind;

    LnvAtomicU32        done; /* 0 = running, 1 = complete (RELEASE by worker, ACQUIRE by owner) */
    LnvResult           result;
    void               *raw_data;
    size_t              raw_size;
#if defined(LNV_HAS_IMAGE)
    LnvImage            decoded;
#endif
    struct G2dLoadTask_ *next_retired;
} G2dLoadTask_;

typedef struct G2dGroupRef_ {
    uint32_t group;
    uint32_t refs;
} G2dGroupRef_;

typedef struct G2dAssetRec_ {
    char            *path;
    size_t           path_len;
    LnvG2dAssetKind  kind;
    LnvG2dAssetState state;
    LnvResult        error;
    uint32_t         refcount;

    G2dGroupRef_     groups[G2D_MAX_ASSET_GROUPS];
    uint32_t         group_count;

    G2dLoadTask_    *task; /* non-NULL while LOADING */

    /* Ready payload (owned by asset until release/destroy) */
    void            *raw_data;
    size_t           raw_size;
    LnvRender2DImage image;
} G2dAssetRec_;

struct LnvG2dAssets {
    LnvContext          *ctx;
    const LnvAllocator  *alloc;
    LnvRender2D         *render2d;
    const LnvFileSystem *fs;
    LnvHandleTable       table;
    LnvJobGroup          job_group;
    G2dLoadTask_        *retired_tasks;
};

static void g2d_task_free_(G2dLoadTask_ *t)
{
    const LnvAllocator *alloc;
    if (t == NULL) return;
    alloc = t->alloc;
    if (t->path != NULL) lnv_free(alloc, t->path, t->path_len + 1u, 1u);
    if (t->raw_data != NULL) lnv_free(alloc, t->raw_data, t->raw_size + 1u, 1u);
#if defined(LNV_HAS_IMAGE)
    if (t->decoded.pixels != NULL) lnv_image_free(&t->decoded);
#endif
    lnv_free(alloc, t, sizeof(G2dLoadTask_), LNV_ALIGNOF(G2dLoadTask_));
}

static void g2d_reap_retired_tasks_(LnvG2dAssets *a)
{
    G2dLoadTask_ **pp = &a->retired_tasks;
    while (*pp != NULL) {
        G2dLoadTask_ *t = *pp;
        if (lnv_atomic_load_u32(&t->done, LNV_ORDER_ACQUIRE) != 0u) {
            *pp = t->next_retired;
            g2d_task_free_(t);
        } else {
            pp = &t->next_retired;
        }
    }
}

static void g2d_asset_worker_fn_(void *user)
{
    G2dLoadTask_ *t = (G2dLoadTask_ *)user;
    void *data = NULL;
    size_t size = 0u;
    LnvResult r;

    r = lnv_fs_read_all(t->fs, t->path, t->alloc, G2D_MAX_ASSET_FILE_BYTES, &data, &size);
    if (r != LNV_OK) {
        t->result = r;
        lnv_atomic_store_u32(&t->done, 1u, LNV_ORDER_RELEASE);
        return;
    }

    if (t->kind == LNV_G2D_ASSET_RAW_BYTES) {
        t->raw_data = data;
        t->raw_size = size;
        t->result = LNV_OK;
    } else if (t->kind == LNV_G2D_ASSET_IMAGE) {
#if defined(LNV_HAS_IMAGE)
        LnvImageDecodeDesc dd = lnv_image_decode_desc_default();
        dd.alpha = LNV_IMAGE_ALPHA_STRAIGHT;
        r = lnv_image_decode(t->ctx, data, size, &dd, &t->decoded);
        lnv_free(t->alloc, data, size + 1u, 1u);
        t->result = r;
#else
        lnv_free(t->alloc, data, size + 1u, 1u);
        t->result = LNV_ERR_UNSUPPORTED;
#endif
    } else {
        lnv_free(t->alloc, data, size + 1u, 1u);
        t->result = LNV_ERR_INVALID_ARGUMENT;
    }

    lnv_atomic_store_u32(&t->done, 1u, LNV_ORDER_RELEASE);
}

static void g2d_asset_destroy_rec_(LnvG2dAssets *a, G2dAssetRec_ *rec)
{
    if (rec->path != NULL) {
        lnv_free(a->alloc, rec->path, rec->path_len + 1u, 1u);
        rec->path = NULL;
    }
    if (rec->raw_data != NULL) {
        lnv_free(a->alloc, rec->raw_data, rec->raw_size + 1u, 1u);
        rec->raw_data = NULL;
    }
    if (rec->image.id != 0u) {
        lnv_render2d_image_destroy(a->render2d, rec->image);
        rec->image.id = 0u;
    }
    if (rec->task != NULL) {
        if (lnv_atomic_load_u32(&rec->task->done, LNV_ORDER_ACQUIRE) != 0u) {
            g2d_task_free_(rec->task);
        } else {
            rec->task->next_retired = a->retired_tasks;
            a->retired_tasks = rec->task;
        }
        rec->task = NULL;
    }
}

static void g2d_asset_add_group_ref_(G2dAssetRec_ *rec, uint32_t scene_group)
{
    uint32_t i;
    if (scene_group == 0u) return;
    for (i = 0u; i < rec->group_count; ++i) {
        if (rec->groups[i].group == scene_group) {
            rec->groups[i].refs += 1u;
            return;
        }
    }
    if (rec->group_count < G2D_MAX_ASSET_GROUPS) {
        rec->groups[rec->group_count].group = scene_group;
        rec->groups[rec->group_count].refs = 1u;
        rec->group_count += 1u;
    }
}

LnvResult lnv_g2d_assets_create(LnvContext *ctx, LnvRender2D *render2d, const LnvFileSystem *fs,
                                LnvG2dAssets **out_assets)
{
    const LnvAllocator *alloc;
    LnvG2dAssets *a;
    LnvResult r;

    if (out_assets != NULL) *out_assets = NULL;
    if (ctx == NULL || render2d == NULL || out_assets == NULL) return LNV_ERR_INVALID_ARGUMENT;

    alloc = lnv_context_allocator(ctx);
    a = (LnvG2dAssets *)lnv_alloc(alloc, sizeof(LnvG2dAssets), LNV_ALIGNOF(LnvG2dAssets));
    if (a == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(a, 0, sizeof(*a));
    a->ctx = ctx;
    a->alloc = alloc;
    a->render2d = render2d;
    a->fs = fs != NULL ? fs : lnv_native_file_system();

    r = lnv_handle_table_init(&a->table, alloc, sizeof(G2dAssetRec_), LNV_ALIGNOF(G2dAssetRec_),
                              LNV_HANDLE_TAG_G2D_ASSET, 0u);
    if (r != LNV_OK) {
        lnv_free(alloc, a, sizeof(LnvG2dAssets), LNV_ALIGNOF(LnvG2dAssets));
        return r;
    }
    r = lnv_job_group_init(&a->job_group);
    if (r != LNV_OK) {
        lnv_handle_table_destroy(&a->table);
        lnv_free(alloc, a, sizeof(LnvG2dAssets), LNV_ALIGNOF(LnvG2dAssets));
        return r;
    }
    *out_assets = a;
    return LNV_OK;
}

void lnv_g2d_assets_destroy(LnvG2dAssets *assets)
{
    const LnvAllocator *alloc;
    uint32_t cur = 0u;
    uint64_t h = 0u;
    void *p = NULL;
    if (assets == NULL) return;
    alloc = assets->alloc;

    /* Wait for every in-flight worker job before freeing tasks or records. */
    lnv_job_group_wait(&assets->job_group, lnv_context_jobs(assets->ctx));
    lnv_job_group_destroy(&assets->job_group);

    while (lnv_handle_table_next(&assets->table, &cur, &h, &p)) {
        g2d_asset_destroy_rec_(assets, (G2dAssetRec_ *)p);
    }
    g2d_reap_retired_tasks_(assets);
    lnv_handle_table_destroy(&assets->table);
    lnv_free(alloc, assets, sizeof(LnvG2dAssets), LNV_ALIGNOF(LnvG2dAssets));
}

LnvResult lnv_g2d_assets_load_async(LnvG2dAssets *assets, const char *path,
                                    LnvG2dAssetKind kind, uint32_t scene_group,
                                    LnvG2dAsset *out_asset)
{
    size_t plen;
    uint32_t cur = 0u;
    uint64_t h = 0u;
    void *p = NULL;
    G2dAssetRec_ *rec;
    G2dLoadTask_ *task;
    LnvResult r;

    if (out_asset != NULL) out_asset->id = 0u;
    if (assets == NULL || path == NULL || path[0] == '\0' || out_asset == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (kind != LNV_G2D_ASSET_RAW_BYTES && kind != LNV_G2D_ASSET_IMAGE) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
#if !defined(LNV_HAS_IMAGE)
    if (kind == LNV_G2D_ASSET_IMAGE) return LNV_ERR_UNSUPPORTED;
#endif

    plen = strlen(path);

    /* Deduplicate by (path, kind) among active assets. */
    while (lnv_handle_table_next(&assets->table, &cur, &h, &p)) {
        G2dAssetRec_ *ex = (G2dAssetRec_ *)p;
        if (ex->kind == kind && ex->path_len == plen && memcmp(ex->path, path, plen) == 0) {
            ex->refcount += 1u;
            g2d_asset_add_group_ref_(ex, scene_group);
            out_asset->id = h;
            return LNV_OK;
        }
    }

    r = lnv_handle_table_create(&assets->table, &h, &p);
    if (r != LNV_OK) return r;
    rec = (G2dAssetRec_ *)p;

    rec->path = (char *)lnv_alloc(assets->alloc, plen + 1u, 1u);
    task = (G2dLoadTask_ *)lnv_alloc(assets->alloc, sizeof(G2dLoadTask_), LNV_ALIGNOF(G2dLoadTask_));
    if (rec->path == NULL || task == NULL) {
        if (rec->path != NULL) lnv_free(assets->alloc, rec->path, plen + 1u, 1u);
        if (task != NULL) lnv_free(assets->alloc, task, sizeof(G2dLoadTask_), LNV_ALIGNOF(G2dLoadTask_));
        (void)lnv_handle_table_release(&assets->table, h);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(task, 0, sizeof(*task));
    memcpy(rec->path, path, plen + 1u);
    rec->path_len = plen;
    rec->kind = kind;
    rec->state = LNV_G2D_ASSET_LOADING;
    rec->error = LNV_OK;
    rec->refcount = 1u;
    g2d_asset_add_group_ref_(rec, scene_group);

    task->path = (char *)lnv_alloc(assets->alloc, plen + 1u, 1u);
    if (task->path == NULL) {
        lnv_free(assets->alloc, rec->path, plen + 1u, 1u);
        lnv_free(assets->alloc, task, sizeof(G2dLoadTask_), LNV_ALIGNOF(G2dLoadTask_));
        (void)lnv_handle_table_release(&assets->table, h);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memcpy(task->path, path, plen + 1u);
    task->path_len = plen;
    task->ctx = assets->ctx;
    task->alloc = assets->alloc;
    task->fs = assets->fs;
    task->kind = kind;
    lnv_atomic_store_u32(&task->done, 0u, LNV_ORDER_RELAXED);
    task->job = lnv_job_make(g2d_asset_worker_fn_, task, LNV_JOB_PRIORITY_NORMAL);
    rec->task = task;

    r = lnv_job_submit(lnv_context_jobs(assets->ctx), &assets->job_group, &task->job, 1u);
    if (r != LNV_OK) {
        rec->task = NULL;
        g2d_task_free_(task);
        lnv_free(assets->alloc, rec->path, plen + 1u, 1u);
        (void)lnv_handle_table_release(&assets->table, h);
        return r;
    }

    out_asset->id = h;
    return LNV_OK;
}

LnvResult lnv_g2d_assets_retain(LnvG2dAssets *assets, LnvG2dAsset asset)
{
    G2dAssetRec_ *rec;
    if (assets == NULL) return LNV_ERR_INVALID_ARGUMENT;
    rec = (G2dAssetRec_ *)lnv_handle_table_get(&assets->table, asset.id);
    if (rec == NULL) return LNV_ERR_STALE_HANDLE;
    rec->refcount += 1u;
    return LNV_OK;
}

void lnv_g2d_assets_release(LnvG2dAssets *assets, LnvG2dAsset asset)
{
    G2dAssetRec_ *rec;
    if (assets == NULL || asset.id == 0u) return;
    rec = (G2dAssetRec_ *)lnv_handle_table_get(&assets->table, asset.id);
    if (rec == NULL) return;
    if (rec->refcount > 1u) {
        rec->refcount -= 1u;
        return;
    }
    g2d_asset_destroy_rec_(assets, rec);
    (void)lnv_handle_table_release(&assets->table, asset.id);
}

void lnv_g2d_assets_unload_group(LnvG2dAssets *assets, uint32_t scene_group)
{
    uint32_t cur = 0u;
    uint64_t h = 0u;
    void *p = NULL;
    if (assets == NULL || scene_group == 0u) return;

    while (lnv_handle_table_next(&assets->table, &cur, &h, &p)) {
        G2dAssetRec_ *rec = (G2dAssetRec_ *)p;
        uint32_t i;
        for (i = 0u; i < rec->group_count; ++i) {
            if (rec->groups[i].group == scene_group) {
                uint32_t drop = rec->groups[i].refs;
                rec->groups[i] = rec->groups[--rec->group_count];
                if (drop >= rec->refcount) {
                    g2d_asset_destroy_rec_(assets, rec);
                    (void)lnv_handle_table_release(&assets->table, h);
                } else {
                    rec->refcount -= drop;
                }
                break;
            }
        }
    }
}

LnvResult lnv_g2d_assets_poll(LnvG2dAssets *assets, uint32_t max_uploads, uint32_t *out_completed)
{
    uint32_t cur = 0u;
    uint64_t h = 0u;
    void *p = NULL;
    uint32_t uploaded = 0u;
    uint32_t completed = 0u;

    if (out_completed != NULL) *out_completed = 0u;
    if (assets == NULL) return LNV_ERR_INVALID_ARGUMENT;

    g2d_reap_retired_tasks_(assets);

    while (lnv_handle_table_next(&assets->table, &cur, &h, &p)) {
        G2dAssetRec_ *rec = (G2dAssetRec_ *)p;
        G2dLoadTask_ *t = rec->task;
        if (rec->state != LNV_G2D_ASSET_LOADING || t == NULL) continue;
        if (lnv_atomic_load_u32(&t->done, LNV_ORDER_ACQUIRE) == 0u) continue;

        if (t->result != LNV_OK) {
            rec->state = LNV_G2D_ASSET_FAILED;
            rec->error = t->result;
            rec->task = NULL;
            g2d_task_free_(t);
            ++completed;
            continue;
        }

        if (rec->kind == LNV_G2D_ASSET_RAW_BYTES) {
            rec->raw_data = t->raw_data;
            rec->raw_size = t->raw_size;
            t->raw_data = NULL;
            t->raw_size = 0u;
            rec->state = LNV_G2D_ASSET_READY;
            rec->error = LNV_OK;
            rec->task = NULL;
            g2d_task_free_(t);
            ++completed;
        } else if (rec->kind == LNV_G2D_ASSET_IMAGE) {
            if (max_uploads != 0u && uploaded >= max_uploads) continue;
#if defined(LNV_HAS_IMAGE)
            {
                LnvRender2DImageDesc idesc;
                LnvRender2DImage img;
                LnvResult ur;
                memset(&idesc, 0, sizeof(idesc));
                idesc.size = sizeof(idesc);
                idesc.width = t->decoded.width;
                idesc.height = t->decoded.height;
                idesc.format = LNV_RENDER2D_IMAGE_RGBA8;
                idesc.pixels = t->decoded.pixels;
                idesc.row_pitch = t->decoded.stride;
                idesc.debug_name = rec->path;
                img.id = 0u;
                ur = lnv_render2d_image_create(assets->render2d, &idesc, &img);
                rec->task = NULL;
                g2d_task_free_(t);
                if (ur != LNV_OK) {
                    rec->state = LNV_G2D_ASSET_FAILED;
                    rec->error = ur;
                } else {
                    rec->image = img;
                    rec->state = LNV_G2D_ASSET_READY;
                    rec->error = LNV_OK;
                }
                ++uploaded;
                ++completed;
            }
#endif
        }
    }

    if (out_completed != NULL) *out_completed = completed;
    return LNV_OK;
}

LnvG2dAssetState lnv_g2d_assets_state(const LnvG2dAssets *assets, LnvG2dAsset asset,
                                      LnvResult *out_error)
{
    const G2dAssetRec_ *rec;
    if (out_error != NULL) *out_error = LNV_OK;
    if (assets == NULL) {
        if (out_error != NULL) *out_error = LNV_ERR_INVALID_ARGUMENT;
        return LNV_G2D_ASSET_FAILED;
    }
    rec = (const G2dAssetRec_ *)lnv_handle_table_get(&assets->table, asset.id);
    if (rec == NULL) {
        if (out_error != NULL) *out_error = LNV_ERR_STALE_HANDLE;
        return LNV_G2D_ASSET_FAILED;
    }
    if (out_error != NULL) *out_error = rec->error;
    return rec->state;
}

LnvResult lnv_g2d_assets_get_image(const LnvG2dAssets *assets, LnvG2dAsset asset,
                                   LnvRender2DImage *out_image)
{
    const G2dAssetRec_ *rec;
    if (out_image != NULL) out_image->id = 0u;
    if (assets == NULL || out_image == NULL) return LNV_ERR_INVALID_ARGUMENT;
    rec = (const G2dAssetRec_ *)lnv_handle_table_get(&assets->table, asset.id);
    if (rec == NULL) return LNV_ERR_STALE_HANDLE;
    if (rec->kind != LNV_G2D_ASSET_IMAGE || rec->state != LNV_G2D_ASSET_READY) {
        return LNV_ERR_PRECONDITION;
    }
    *out_image = rec->image;
    return LNV_OK;
}

LnvResult lnv_g2d_assets_get_bytes(const LnvG2dAssets *assets, LnvG2dAsset asset,
                                   const void **out_data, size_t *out_size)
{
    const G2dAssetRec_ *rec;
    if (out_data != NULL) *out_data = NULL;
    if (out_size != NULL) *out_size = 0u;
    if (assets == NULL || out_data == NULL || out_size == NULL) return LNV_ERR_INVALID_ARGUMENT;
    rec = (const G2dAssetRec_ *)lnv_handle_table_get(&assets->table, asset.id);
    if (rec == NULL) return LNV_ERR_STALE_HANDLE;
    if (rec->kind != LNV_G2D_ASSET_RAW_BYTES || rec->state != LNV_G2D_ASSET_READY) {
        return LNV_ERR_PRECONDITION;
    }
    *out_data = rec->raw_data;
    *out_size = rec->raw_size;
    return LNV_OK;
}
