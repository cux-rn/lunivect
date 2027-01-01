/*
 * Fuzz target: the file with what the driver has made of the pipelines, before the driver sees it (RFC-0060 section 4).
 * SPDX-License-Identifier: MIT
 *
 * The input is checked as it is, and once more with both checksums put right, so that the checks behind them are reached.
 * Invariants checked (abort on violation): only the three results that there are; a reason with every failure and none without one;
 * what passes has the size that it says, and the head of this driver twice.
 */
#include "../../src/gpu/common/gpu_internal.h"

#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#define FZ_HEAD LNV_GPU_PIPELINE_CACHE_HEAD_

static void fz_check_(const uint8_t *file, size_t size, const LnvGpuPipelineCacheKey *key)
{
    uint32_t b;
    for (b = LNV_GPU_BACKEND_D3D11; b <= LNV_GPU_BACKEND_VULKAN; ++b) {
        const char *why = NULL;
        const LnvResult r = lnv_gpu_pipeline_cache_check_(file, size, (LnvGpuBackend)b, key, &why);
        if (r != LNV_OK && r != LNV_ERR_INVALID_DATA && r != LNV_ERR_UNSUPPORTED) abort();
        if ((r == LNV_OK) != (why == NULL)) abort();
        if (r != LNV_OK) continue;
        if (size < FZ_HEAD + 32u || size > LNV_GPU_PIPELINE_CACHE_MAX || memcmp(file + 24, key->uuid, 16u) != 0) abort();
        if (b == LNV_GPU_BACKEND_VULKAN && memcmp(file + FZ_HEAD + 16u, key->uuid, 16u) != 0) abort();
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    LnvGpuPipelineCacheKey key;
    uint8_t *file;
    memset(&key, 0, sizeof(key));
    fz_check_(data, size, &key);
    if (size < FZ_HEAD || size > 65536u) return 0;
    file = (uint8_t *)malloc(size);
    if (file == NULL) return 0;
    memcpy(file, data, size);
    /* as if it had been made here: the driver is the one that the input says */
    memcpy(&key.vendor_id, file + 12, 4u);
    memcpy(&key.device_id, file + 16, 4u);
    memcpy(key.uuid, file + 24, 16u);
    lnv_gpu_pipeline_cache_head_(file, (file[8] & 1u) != 0u ? LNV_GPU_BACKEND_VULKAN : LNV_GPU_BACKEND_D3D11, &key, file + FZ_HEAD, size - FZ_HEAD);
    fz_check_(file, size, &key);
    file[data[0] % FZ_HEAD] ^= data[1];       /* and one byte of the head is something else */
    {
        const uint32_t sum = lnv_crc32c(file, 60u);
        file[60] = (uint8_t)sum;
        file[61] = (uint8_t)(sum >> 8);
        file[62] = (uint8_t)(sum >> 16);
        file[63] = (uint8_t)(sum >> 24);
    }
    fz_check_(file, size, &key);
    free(file);
    return 0;
}
