/*
 * Lunivect Image - optional built-in file:// fetcher backed by lnv_fs_read_all (T5-OPUS-I, RFC-0034).
 * SPDX-License-Identifier: MIT
 *
 * Kept in its own translation unit so static links omit it (and any otherwise-unused FS code)
 * unless the application explicitly registers `lnv_image_fetch_file`.
 */
#include "lunivect/core/fs.h"
#include "lunivect/image_provider.h"

#include <string.h>

LnvResult lnv_image_fetch_file(void *user,
                               const char *uri,
                               const LnvAtomicU32 *cancel_flag,
                               size_t max_source_bytes,
                               const LnvAllocator *allocator,
                               uint8_t **out_bytes,
                               size_t *out_size)
{
    const LnvFileSystem *fs = (const LnvFileSystem *)user;
    const char *path;
    void *raw = NULL;
    size_t sz = 0u;
    LnvResult r;

    if (out_bytes == NULL || out_size == NULL) return LNV_ERR_INVALID_ARGUMENT;
    *out_bytes = NULL;
    *out_size = 0u;
    if (fs == NULL || uri == NULL || allocator == NULL || max_source_bytes == 0u) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (cancel_flag != NULL && lnv_atomic_load_u32(cancel_flag, LNV_ORDER_ACQUIRE) != 0u) {
        return LNV_ERR_CANCELLED;
    }
    if (strncmp(uri, "file://", 7u) != 0) return LNV_ERR_INVALID_ARGUMENT;
    path = uri + 7u;
    /* Strip one leading slash on rooted virtual paths like "file:///cover.png". */
    if (path[0] == '/') path++;
    if (path[0] == '\0') return LNV_ERR_INVALID_ARGUMENT;

    r = lnv_fs_read_all(fs, path, allocator, max_source_bytes, &raw, &sz);
    if (r != LNV_OK) return r;
    if (cancel_flag != NULL && lnv_atomic_load_u32(cancel_flag, LNV_ORDER_ACQUIRE) != 0u) {
        lnv_free(allocator, raw, sz, 1u);
        return LNV_ERR_CANCELLED;
    }
    *out_bytes = (uint8_t *)raw;
    *out_size = sz;
    return LNV_OK;
}
