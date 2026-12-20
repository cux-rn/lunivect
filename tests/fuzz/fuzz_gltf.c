/*
 * Lunivect libFuzzer target: glTF 2.0 (.gltf/.glb) parser & validator (T6-S3D-01, T5-QA-02).
 * SPDX-License-Identifier: MIT
 *
 * Uses LnvTrackingAllocator (enforces sized frees, zero leaks, and memory budget) plus an
 * in-memory sandboxed LnvFileSystem to exercise external .bin buffers and image URIs.
 */
#include "lunivect/ext/model_import.h"
#include "lunivect/core/fs.h"
#include "lunivect/core/memory.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif
extern LnvResult lnv_mi_fuzz_validate_gltf_fs_(const void *data, size_t byte_len,
                                               const LnvFileSystem *external_fs, const char *base_dir,
                                               const LnvAllocator *alloc);
#ifdef __cplusplus
}
#endif

typedef struct MiFuzzMemFile_ {
    const uint8_t *data;
    size_t len;
    size_t pos;
    bool open;
} MiFuzzMemFile_;

typedef struct MiFuzzMemFs_ {
    const uint8_t *bin_data;
    size_t bin_len;
    const uint8_t *img_data;
    size_t img_len;
    MiFuzzMemFile_ slots[4];
} MiFuzzMemFs_;

static LnvResult mff_open_read_(void *user, const char *path, LnvFile **out_file)
{
    MiFuzzMemFs_ *mfs = (MiFuzzMemFs_ *)user;
    const uint8_t *bytes = NULL;
    size_t len = 0u;
    size_t i;
    if (mfs == NULL || path == NULL || out_file == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (strcmp(path, "buf.bin") == 0) {
        bytes = mfs->bin_data;
        len = mfs->bin_len;
    } else if (strcmp(path, "tex.png") == 0) {
        bytes = mfs->img_data;
        len = mfs->img_len;
    } else {
        return LNV_ERR_NOT_FOUND;
    }
    for (i = 0u; i < 4u; ++i) {
        if (!mfs->slots[i].open) {
            mfs->slots[i].data = bytes;
            mfs->slots[i].len = len;
            mfs->slots[i].pos = 0u;
            mfs->slots[i].open = true;
            *out_file = (LnvFile *)&mfs->slots[i];
            return LNV_OK;
        }
    }
    return LNV_ERR_LIMIT_EXCEEDED;
}

static LnvResult mff_read_(void *user, LnvFile *file, void *buf, size_t len, size_t *out_read)
{
    MiFuzzMemFile_ *f = (MiFuzzMemFile_ *)file;
    size_t rem, n;
    (void)user;
    if (f == NULL || !f->open || out_read == NULL) return LNV_ERR_INVALID_ARGUMENT;
    rem = (f->pos < f->len) ? (f->len - f->pos) : 0u;
    n = (len < rem) ? len : rem;
    if (n > 0u && buf != NULL) memcpy(buf, f->data + f->pos, n);
    f->pos += n;
    *out_read = n;
    return LNV_OK;
}

static LnvResult mff_file_size_(void *user, LnvFile *file, uint64_t *out_size)
{
    MiFuzzMemFile_ *f = (MiFuzzMemFile_ *)file;
    (void)user;
    if (f == NULL || !f->open || out_size == NULL) return LNV_ERR_INVALID_ARGUMENT;
    *out_size = (uint64_t)f->len;
    return LNV_OK;
}

static void mff_close_(void *user, LnvFile *file)
{
    MiFuzzMemFile_ *f = (MiFuzzMemFile_ *)file;
    (void)user;
    if (f != NULL) f->open = false;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    LnvTrackingAllocator tracker;
    MiFuzzMemFs_ mfs;
    LnvFileSystem fs;
    const uint8_t *main_data = data;
    size_t main_len = size;
    const LnvFileSystem *use_fs = NULL;

    if (data == NULL || size == 0u || size > 4u * 1024u * 1024u) return 0;

    memset(&mfs, 0, sizeof(mfs));
    memset(&fs, 0, sizeof(fs));
    /* Multi-file mode: first byte == 0xFE splits input into [main.gltf | buf.bin | tex.png]. */
    if (size >= 6u && data[0] == 0xFEu) {
        size_t gltf_len = (size_t)data[1] | ((size_t)data[2] << 8u);
        size_t bin_len = (size_t)data[3] | ((size_t)data[4] << 8u);
        size_t hdr = 5u;
        if (gltf_len <= size - hdr && bin_len <= size - hdr - gltf_len) {
            main_data = data + hdr;
            main_len = gltf_len;
            mfs.bin_data = main_data + gltf_len;
            mfs.bin_len = bin_len;
            mfs.img_data = mfs.bin_data + bin_len;
            mfs.img_len = size - hdr - gltf_len - bin_len;
            fs.open_read = mff_open_read_;
            fs.read = mff_read_;
            fs.file_size = mff_file_size_;
            fs.close = mff_close_;
            fs.user = &mfs;
            use_fs = &fs;
        }
    }

    if (lnv_tracking_allocator_init(&tracker, lnv_default_allocator()) != LNV_OK) return 0;
    (void)lnv_mi_fuzz_validate_gltf_fs_(main_data, main_len, use_fs, "", &tracker.iface);
    {
        LnvAllocStats st;
        lnv_tracking_allocator_stats(&tracker, &st);
        if (st.live_count != 0u || st.live_bytes != 0u) abort();
    }
    lnv_tracking_allocator_destroy(&tracker);
    return 0;
}
