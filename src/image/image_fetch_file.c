/*
 * Lunivect Image - optional built-in file:// fetcher backed by lnv_fs_read_all (T5-OPUS-I, RFC-0034).
 * SPDX-License-Identifier: MIT
 *
 * Kept in its own translation unit so static links omit it (and any otherwise-unused FS code)
 * unless the application explicitly registers `lnv_image_fetch_file`.
 */
#include "lunivect/core/fs.h"
#include "lunivect/core/url.h"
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
    LnvStrBuf name;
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

    /* Not lnv_url_to_file_path: this is a name in `fs`, not a path of this computer. */
    lnv_strbuf_init(&name, allocator);
    r = lnv_url_decode(lnv_str_from_cstr(path), 0u, &name);
    if (r == LNV_OK) r = lnv_fs_read_all(fs, lnv_strbuf_cstr(&name), allocator, max_source_bytes, &raw, &sz);
    lnv_strbuf_destroy(&name);
    if (r != LNV_OK) return r;
    if (cancel_flag != NULL && lnv_atomic_load_u32(cancel_flag, LNV_ORDER_ACQUIRE) != 0u) {
        lnv_free(allocator, raw, sz + 1u, 1u);
        return LNV_ERR_CANCELLED;
    }
    if (sz == 0u) {
        lnv_free(allocator, raw, 1u, 1u);
        return LNV_ERR_INVALID_DATA;
    }
    /* lnv_fs_read_all allocates (sz + 1) bytes for a trailing NUL; copy into an exact-size buffer
     * so the provider frees the exact allocation size (tracking & sized allocators). */
    {
        uint8_t *exact = (uint8_t *)lnv_alloc(allocator, sz, 1u);
        if (exact == NULL) {
            lnv_free(allocator, raw, sz + 1u, 1u);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        memcpy(exact, raw, sz);
        lnv_free(allocator, raw, sz + 1u, 1u);
        *out_bytes = exact;
        *out_size = sz;
    }
    return LNV_OK;
}
