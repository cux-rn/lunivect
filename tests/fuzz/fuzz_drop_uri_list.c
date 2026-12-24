/*
 * Fuzz target: lists of files ("text/uri-list") that another program drags in or puts on the clipboard (RFC-0040 §14).
 * SPDX-License-Identifier: MIT
 */
#include "../../src/core/transfer_internal.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define FUZZ_URI_CHECK(c) \
    do {                  \
        if (!(c)) abort(); \
    } while (0)

static void fuzz_uri_list(const uint8_t *data, size_t size, bool own)
{
    const LnvAllocator *alloc = lnv_default_allocator();
    LnvTransferFiles_ a, b;
    char *text;
    size_t need = 0u, wrote = 0u;
    uint32_t i;
    LnvResult r;
    if (lnv_transfer_decode_uri_list_(alloc, data, size, own, &a) != LNV_OK) return;
    FUZZ_URI_CHECK(a.count <= LNV_TRANSFER_MAX_FILES && (a.count > 0u) == (a.paths != NULL));
    for (i = 0u; i < a.count; ++i) {
        size_t len = strlen(a.paths[i]);
        FUZZ_URI_CHECK(len > 0u && len <= LNV_TRANSFER_MAX_PATH_BYTES_);
        FUZZ_URI_CHECK(lnv_utf8_validate(a.paths[i], len, NULL) && lnv_transfer_is_abs_path_(a.paths[i], len));
    }
    /* What has been read can be written, but for names with control characters, and is read the same again. */
    r = lnv_transfer_encode_uri_list_(a.paths, a.count, SIZE_MAX / 2u, NULL, 0u, &need);
    if (r == LNV_OK) {
        text = (char *)malloc(need + 1u);
        if (text != NULL) {
            FUZZ_URI_CHECK(lnv_transfer_encode_uri_list_(a.paths, a.count, SIZE_MAX / 2u, text, need + 1u, &wrote) == LNV_OK);
            FUZZ_URI_CHECK(wrote == need && strlen(text) == need);
            FUZZ_URI_CHECK(lnv_transfer_decode_uri_list_(alloc, (const uint8_t *)text, wrote, own, &b) == LNV_OK);
            FUZZ_URI_CHECK(b.count == a.count && b.skipped == 0u);
            for (i = 0u; i < a.count; ++i) FUZZ_URI_CHECK(strcmp(a.paths[i], b.paths[i]) == 0);
            lnv_transfer_files_free_(alloc, &b);
            free(text);
        }
    } else {
        FUZZ_URI_CHECK(r == LNV_ERR_INVALID_ARGUMENT);
    }
    lnv_transfer_files_free_(alloc, &a);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size > 65536u) return 0;
    fuzz_uri_list(data, size, false);
    fuzz_uri_list(data, size, true);
    return 0;
}
