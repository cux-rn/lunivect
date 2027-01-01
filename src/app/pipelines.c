/*
 * What the driver has made of the pipelines, kept in a file for the next start (RFC-0060 section 5).
 * SPDX-License-Identifier: MIT
 */
#include "pipelines.h"

#include <string.h>

#define PL_FILE_ "pipelines.bin"
#define PL_MARK_ "pipelines.trying"

/* <folder>/<name> in `out`, which has been initialised. */
static bool pl_path_(const LnvAppPipelines_ *p, const char *name, LnvStrBuf *out)
{
    lnv_strbuf_clear(out);
    return lnv_strbuf_append(out, lnv_strbuf_view(&p->folder)) == LNV_OK && lnv_strbuf_append_cstr(out, "/") == LNV_OK &&
           lnv_strbuf_append_cstr(out, name) == LNV_OK;
}

static LnvResult pl_remove_(const LnvAppPipelines_ *p, const char *name)
{
    LnvStrBuf path;
    LnvResult r = LNV_ERR_OUT_OF_MEMORY;
    lnv_strbuf_init(&path, lnv_context_allocator(p->ctx));
    if (pl_path_(p, name, &path)) r = lnv_fs_remove(path.data);
    lnv_strbuf_destroy(&path);
    return r;
}

static LnvResult pl_write_(const LnvAppPipelines_ *p, const char *name, const void *data, size_t size)
{
    LnvStrBuf path;
    LnvResult r = LNV_ERR_OUT_OF_MEMORY;
    lnv_strbuf_init(&path, lnv_context_allocator(p->ctx));
    if (pl_path_(p, name, &path)) r = lnv_fs_make_dir(p->folder.data, LNV_FS_PARENTS | LNV_FS_PRIVATE);
    if (r == LNV_OK) r = lnv_fs_write_all(path.data, data, size, LNV_FS_REPLACE | LNV_FS_PRIVATE);
    lnv_strbuf_destroy(&path);
    return r;
}

/* What is left of a file that was being written when the program ended. */
static void pl_sweep_(const LnvAppPipelines_ *p)
{
    static const char left[] = PL_FILE_ ".tmp.";
    LnvDir *dir = NULL;
    LnvDirEntry e;
    if (lnv_dir_open(lnv_context_allocator(p->ctx), p->folder.data, 0u, &dir) != LNV_OK) return;
    while (lnv_dir_next(dir, &e) == LNV_OK && e.name != NULL) {
        if (strncmp(e.name, left, sizeof(left) - 1u) == 0) (void)pl_remove_(p, e.name);
    }
    lnv_dir_close(dir);
}

static size_t pl_size_(const LnvAppPipelines_ *p)
{
    size_t size = 0u;
    return lnv_gpu_device_pipeline_cache_save(p->device, NULL, 0u, &size) == LNV_OK ? size : 0u;
}

/* What the last start has kept, to the device. */
static void pl_read_(LnvAppPipelines_ *p)
{
    const LnvAllocator *a = lnv_context_allocator(p->ctx);
    LnvStrBuf path;
    void *data = NULL;
    size_t size = 0u;
    LnvResult r = LNV_ERR_OUT_OF_MEMORY;
    lnv_strbuf_init(&path, a);
    if (pl_path_(p, PL_FILE_, &path)) r = lnv_fs_read_all(lnv_native_file_system(), path.data, a, LNV_GPU_PIPELINE_CACHE_MAX, &data, &size);
    lnv_strbuf_destroy(&path);
    if (r == LNV_ERR_NOT_FOUND || r == LNV_ERR_OUT_OF_MEMORY) return;
    if (r == LNV_OK) {
        r = pl_write_(p, PL_MARK_, NULL, 0u);         /* without the mark a file that kills the driver would do it every time */
        p->trying = r == LNV_OK;
        if (p->trying) r = lnv_gpu_device_pipeline_cache_load(p->device, data, size);
        lnv_free(a, data, size + 1u, 1u);
    }
    if (r == LNV_OK) return;
    LNV_LOG_INFOF(p->ctx, "app", "the pipelines of the last start are not used (%s)", lnv_result_name(r));
    (void)pl_remove_(p, PL_FILE_);
    (void)pl_remove_(p, PL_MARK_);
    p->trying = false;
}

void lnv_app_pipelines_open_(LnvAppPipelines_ *p, LnvContext *ctx, LnvGpuDevice *device, const char *folder)
{
    LnvGpuCaps caps = lnv_gpu_caps_init();
    memset(p, 0, sizeof(*p));
    if (lnv_gpu_device_caps(device, &caps) != LNV_OK || (caps.features & LNV_GPU_FEAT_PIPELINE_CACHE) == 0u) return;
    p->ctx = ctx;
    lnv_strbuf_init(&p->folder, lnv_context_allocator(ctx));
    if (lnv_strbuf_append_cstr(&p->folder, folder) != LNV_OK) {
        lnv_strbuf_destroy(&p->folder);
        return;
    }
    p->device = device;
    if (pl_remove_(p, PL_MARK_) == LNV_OK) {          /* the last start that used the file has never shown a frame */
        LNV_LOG_WARNF(ctx, "app", "%s", "the last start with the kept pipelines showed nothing: they are made again");
        (void)pl_remove_(p, PL_FILE_);
    } else {
        pl_read_(p);
    }
    p->known = pl_size_(p);
}

void lnv_app_pipelines_shown_(LnvAppPipelines_ *p)
{
    if (!p->trying) return;
    p->trying = false;
    (void)pl_remove_(p, PL_MARK_);
}

void lnv_app_pipelines_keep_(LnvAppPipelines_ *p)
{
    const LnvAllocator *a;
    const int64_t began = lnv_time_now_ns();
    size_t room, size = 0u;
    void *data;
    LnvResult r;
    if (p->device == NULL) return;
    room = pl_size_(p);
    if (room == 0u || room == p->known) return;
    a = lnv_context_allocator(p->ctx);
    data = lnv_alloc(a, room, 1u);
    if (data == NULL) return;
    pl_sweep_(p);
    r = lnv_gpu_device_pipeline_cache_save(p->device, data, room, &size);
    if (r == LNV_OK) r = pl_write_(p, PL_FILE_, data, size);
    lnv_free(a, data, room, 1u);
    if (r == LNV_OK) {
        p->known = room;
        LNV_LOG_DEBUGF(p->ctx, "app", "pipelines kept: %zu bytes in %.1f ms", size, (double)(lnv_time_now_ns() - began) / 1e6);
        return;
    }
    LNV_LOG_INFOF(p->ctx, "app", "the pipelines are not kept (%s)", lnv_result_name(r));
}

void lnv_app_pipelines_close_(LnvAppPipelines_ *p)
{
    if (p->device != NULL) lnv_strbuf_destroy(&p->folder);
    memset(p, 0, sizeof(*p));
}
