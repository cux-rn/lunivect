/*
 * What the driver has made of the pipelines, for the next start of the program (RFC-0060).
 * It comes back from a file, and a driver may do anything with bytes that are not its own: everything is checked here first.
 * SPDX-License-Identifier: MIT
 */
#include "gpu_internal.h"

#include <string.h>

/* Little-endian: "LNPC", format, backend, vendor, device, driver, uuid[16], LNV_VERSION, size of a pointer, bytes that follow (8),
 * CRC-32C of them, CRC-32C of the 60 bytes before. */
#define PC_FORMAT_ 1u
#define PC_KEY_AT_ 12u
#define PC_DRIVER_HEAD_ 32u    /* VkPipelineCacheHeaderVersionOne: nothing shorter is a cache */

static void pc_put_(uint8_t *at, uint64_t v, uint32_t bytes)
{
    uint32_t i;
    for (i = 0u; i < bytes; ++i) at[i] = (uint8_t)(v >> (8u * i));
}

static uint64_t pc_get_(const uint8_t *at, uint32_t bytes)
{
    uint64_t v = 0u;
    uint32_t i;
    for (i = 0u; i < bytes; ++i) v |= (uint64_t)at[i] << (8u * i);
    return v;
}

/* From 4 to 56: for whom it is. */
static void pc_for_whom_(uint8_t *head, LnvGpuBackend backend, const LnvGpuPipelineCacheKey *key)
{
    pc_put_(head + 8, (uint64_t)backend, 4u);
    pc_put_(head + PC_KEY_AT_, key->vendor_id, 4u);
    pc_put_(head + 16, key->device_id, 4u);
    pc_put_(head + 20, key->driver_version, 4u);
    memcpy(head + 24, key->uuid, sizeof(key->uuid));
    pc_put_(head + 40, LNV_VERSION, 4u);
    pc_put_(head + 44, sizeof(void *), 4u);
}

void lnv_gpu_pipeline_cache_head_(uint8_t *head, LnvGpuBackend backend, const LnvGpuPipelineCacheKey *key, const void *data, size_t size)
{
    memcpy(head, "LNPC", 4u);
    pc_put_(head + 4, PC_FORMAT_, 4u);
    pc_for_whom_(head, backend, key);
    pc_put_(head + 48, size, 8u);
    pc_put_(head + 56, lnv_crc32c(data, size), 4u);
    pc_put_(head + 60, lnv_crc32c(head, 60u), 4u);
}

LnvResult lnv_gpu_pipeline_cache_check_(const void *data, size_t size, LnvGpuBackend backend, const LnvGpuPipelineCacheKey *key,
                                        const char **out_why)
{
    const uint8_t *p = (const uint8_t *)data;
    uint8_t now[LNV_GPU_PIPELINE_CACHE_HEAD_];
    *out_why = "it is damaged";
    if (size < LNV_GPU_PIPELINE_CACHE_HEAD_ + PC_DRIVER_HEAD_ || size > LNV_GPU_PIPELINE_CACHE_MAX) return LNV_ERR_INVALID_DATA;
    if (memcmp(p, "LNPC", 4u) != 0 || pc_get_(p + 60, 4u) != lnv_crc32c(p, 60u)) return LNV_ERR_INVALID_DATA;
    if (pc_get_(p + 4, 4u) != PC_FORMAT_) {
        *out_why = "another version of Lunivect has made it";
        return LNV_ERR_UNSUPPORTED;
    }
    if (pc_get_(p + 48, 8u) != (uint64_t)(size - LNV_GPU_PIPELINE_CACHE_HEAD_) ||
        pc_get_(p + 56, 4u) != lnv_crc32c(p + LNV_GPU_PIPELINE_CACHE_HEAD_, size - LNV_GPU_PIPELINE_CACHE_HEAD_)) {
        return LNV_ERR_INVALID_DATA;
    }
    pc_for_whom_(now, backend, key);
    if (memcmp(p + 8, now + 8, 40u) != 0) {
        *out_why = "it is for another device, driver or version of Lunivect";
        return LNV_ERR_UNSUPPORTED;
    }
    if (backend == LNV_GPU_BACKEND_VULKAN) {      /* the head of the driver: its length, version one, and the same again */
        const uint8_t *d = p + LNV_GPU_PIPELINE_CACHE_HEAD_;
        if (pc_get_(d, 4u) != PC_DRIVER_HEAD_ || pc_get_(d + 4, 4u) != 1u || memcmp(d + 8, p + PC_KEY_AT_, 8u) != 0 ||
            memcmp(d + 16, key->uuid, sizeof(key->uuid)) != 0) {
            return LNV_ERR_INVALID_DATA;
        }
    }
    *out_why = NULL;
    return LNV_OK;
}

static LnvResult pc_enter_(const LnvGpuDevice *device, const char *fn)
{
    const LnvResult r = lnv_gpu_enter_(device, fn);
    if (r != LNV_OK) return r;
    if ((device->caps.features & LNV_GPU_FEAT_PIPELINE_CACHE) != 0u) return LNV_OK;
    return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: no LNV_GPU_FEAT_PIPELINE_CACHE", fn);
}

LnvResult lnv_gpu_device_pipeline_cache_save(LnvGpuDevice *device, void *buf, size_t cap, size_t *out_len)
{
    static const char fn[] = "lnv_gpu_device_pipeline_cache_save";
    LnvGpuPipelineCacheKey key;
    size_t size = 0u, got = 0u;
    LnvResult r;
    LNV_VERIFY_ARG(device != NULL && out_len != NULL && (buf != NULL || cap == 0u));
    *out_len = 0u;
    r = pc_enter_(device, fn);
    if (r != LNV_OK) return r;
    lnv_gpu_backend_begin_(device);
    r = device->be->pipeline_cache_get(device->be_self, NULL, 0u, &size);
    if (r != LNV_OK) return lnv_gpu_backend_result_(device, r, fn);
    if (size < PC_DRIVER_HEAD_) return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: this driver gives nothing to keep", fn);
    if (size > LNV_GPU_PIPELINE_CACHE_MAX - LNV_GPU_PIPELINE_CACHE_HEAD_) size = LNV_GPU_PIPELINE_CACHE_MAX - LNV_GPU_PIPELINE_CACHE_HEAD_;
    *out_len = LNV_GPU_PIPELINE_CACHE_HEAD_ + size;
    if (buf == NULL) return LNV_OK;
    if (cap < *out_len) return lnv_gpu_fail_(device, LNV_ERR_LIMIT_EXCEEDED, "%s: %zu bytes are needed, not %zu", fn, *out_len, cap);
    lnv_gpu_backend_begin_(device);
    r = device->be->pipeline_cache_get(device->be_self, (uint8_t *)buf + LNV_GPU_PIPELINE_CACHE_HEAD_, size, &got);
    if (r != LNV_OK) return lnv_gpu_backend_result_(device, r, fn);
    if (got < PC_DRIVER_HEAD_ || got > size) return lnv_gpu_fail_(device, LNV_ERR_UNSUPPORTED, "%s: this driver gives nothing to keep", fn);
    memset(&key, 0, sizeof(key));
    device->be->pipeline_cache_key(device->be_self, &key);
    lnv_gpu_pipeline_cache_head_((uint8_t *)buf, device->be->kind, &key, (const uint8_t *)buf + LNV_GPU_PIPELINE_CACHE_HEAD_, got);
    *out_len = LNV_GPU_PIPELINE_CACHE_HEAD_ + got;
    return LNV_OK;
}

LnvResult lnv_gpu_device_pipeline_cache_load(LnvGpuDevice *device, const void *data, size_t size)
{
    static const char fn[] = "lnv_gpu_device_pipeline_cache_load";
    LnvGpuPipelineCacheKey key;
    const char *why = NULL;
    LnvResult r;
    LNV_VERIFY_ARG(device != NULL && data != NULL);
    r = pc_enter_(device, fn);
    if (r != LNV_OK) return r;
    if (device->pipeline_made) return lnv_gpu_fail_(device, LNV_ERR_PRECONDITION, "%s: call it before the first pipeline is made", fn);
    memset(&key, 0, sizeof(key));
    device->be->pipeline_cache_key(device->be_self, &key);
    r = lnv_gpu_pipeline_cache_check_(data, size, device->be->kind, &key, &why);
    if (r != LNV_OK) return lnv_gpu_fail_(device, r, "%s: %s", fn, why);
    lnv_gpu_backend_begin_(device);
    r = device->be->pipeline_cache_set(device->be_self, (const uint8_t *)data + LNV_GPU_PIPELINE_CACHE_HEAD_, size - LNV_GPU_PIPELINE_CACHE_HEAD_);
    return r == LNV_OK ? LNV_OK : lnv_gpu_backend_result_(device, r, fn);
}
