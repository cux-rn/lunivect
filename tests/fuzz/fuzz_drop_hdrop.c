/*
 * Fuzz target: DROPFILES, the files that another program puts on the clipboard or drags in (RFC-0040 §7.3, §14), and the heads of
 * bitmaps.
 * SPDX-License-Identifier: MIT
 */
#include "../../src/platform/clip_formats.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define FUZZ_HDROP_CHECK(c) \
    do {                    \
        if (!(c)) abort();  \
    } while (0)

static void fuzz_bitmap(const uint8_t *data, size_t size)
{
    uint32_t head = 0u;
    size_t prefix = 0u, pixels = 0u;
    const char *why = NULL;
    if (lnv_clip_dib_prefix_(data, size, &head, &prefix, &why) == LNV_OK) {
        FUZZ_HDROP_CHECK(head >= 40u && head <= prefix && prefix <= size);
    }
    FUZZ_HDROP_CHECK(why != NULL);
    if (lnv_clip_bmp_inspect_(data, size, &head, &prefix, &pixels, &why) == LNV_OK) {
        FUZZ_HDROP_CHECK(head >= 40u && head <= prefix && 14u + prefix <= pixels && pixels <= size);
    }
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    const LnvAllocator *alloc = lnv_default_allocator();
    LnvTransferFiles_ a, b;
    uint8_t *block;
    size_t need = 0u, wrote = 0u;
    uint32_t i;
    LnvResult r;
    if (size > 65536u) return 0;
    fuzz_bitmap(data, size);
    r = lnv_clip_files_decode_(alloc, data, size, &a);
    if (r != LNV_OK) {
        FUZZ_HDROP_CHECK(a.count == 0u && a.block == NULL);
        return 0;
    }
    FUZZ_HDROP_CHECK(a.count <= LNV_TRANSFER_MAX_FILES && (a.count > 0u) == (a.paths != NULL));
    for (i = 0u; i < a.count; ++i) {
        size_t len = strlen(a.paths[i]);
        FUZZ_HDROP_CHECK(len >= 3u && len <= LNV_TRANSFER_MAX_PATH_BYTES_);
        FUZZ_HDROP_CHECK(lnv_utf8_validate(a.paths[i], len, NULL) && lnv_transfer_is_abs_path_(a.paths[i], len));
        FUZZ_HDROP_CHECK(strncmp(a.paths[i], "\\\\?\\", 4u) != 0 && strncmp(a.paths[i], "\\\\.\\", 4u) != 0);
    }
    /* It can be written as a block and as a list of URLs, and is the same again. */
    FUZZ_HDROP_CHECK(lnv_transfer_encode_uri_list_(a.paths, a.count, SIZE_MAX / 2u, NULL, 0u, &need) == LNV_OK);
    FUZZ_HDROP_CHECK(lnv_clip_files_encode_(a.paths, a.count, NULL, 0u, &need) == LNV_OK);
    block = (uint8_t *)malloc(need);
    if (block != NULL) {
        FUZZ_HDROP_CHECK(lnv_clip_files_encode_(a.paths, a.count, block, need, &wrote) == LNV_OK && wrote == need);
        FUZZ_HDROP_CHECK(lnv_clip_files_decode_(alloc, block, need, &b) == LNV_OK);
        FUZZ_HDROP_CHECK(b.count == a.count && b.skipped == 0u);
        for (i = 0u; i < a.count; ++i) {
            size_t k, len = strlen(a.paths[i]);
            FUZZ_HDROP_CHECK(strlen(b.paths[i]) == len);
            for (k = 0u; k < len; ++k) FUZZ_HDROP_CHECK(b.paths[i][k] == (a.paths[i][k] == '/' ? '\\' : a.paths[i][k]));
        }
        lnv_transfer_files_free_(alloc, &b);
        free(block);
    }
    lnv_transfer_files_free_(alloc, &a);
    return 0;
}
