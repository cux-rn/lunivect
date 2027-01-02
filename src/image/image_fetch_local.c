/*
 * Lunivect Image - the optional fetcher for pictures anywhere on this computer. In a file of its own for the same reason as
 * lnv_image_fetch_file, and because a program that only shows its own pictures must not have it.
 * SPDX-License-Identifier: MIT
 */
#include "image_internal.h"

#include "lunivect/core/files.h"
#include "lunivect/core/fs.h"
#include "lunivect/core/url.h"
#include "lunivect/image_provider.h"

LnvResult lnv_image_fetch_local_file(void *user, const char *uri, const LnvAtomicU32 *cancel_flag, size_t max_source_bytes,
                                     const LnvAllocator *allocator, uint8_t **out_bytes, size_t *out_size)
{
    LnvStrBuf path;
    LnvFileInfo info = lnv_file_info_default();
    LnvResult r = lnv_img_fetch_begin_(uri, cancel_flag, max_source_bytes, allocator, out_bytes, out_size);
    LNV_UNUSED(user);
    if (r != LNV_OK) return r;
    lnv_strbuf_init(&path, allocator);
    r = lnv_url_to_file_path(lnv_str_from_cstr(uri), 0u, &path);
    /* To open a pipe or a terminal can take for ever, and the thread is one of two. */
    if (r == LNV_OK) r = lnv_fs_stat(lnv_strbuf_cstr(&path), LNV_FS_FOLLOW_LINKS, &info);
    if (r == LNV_OK && info.type != LNV_FILE_TYPE_FILE) r = info.type == LNV_FILE_TYPE_FOLDER ? LNV_ERR_NOT_FOUND : LNV_ERR_INVALID_ARGUMENT;
    if (r == LNV_OK) r = lnv_img_fetch_read_(lnv_native_file_system(), lnv_strbuf_cstr(&path), cancel_flag, max_source_bytes, allocator, out_bytes, out_size);
    lnv_strbuf_destroy(&path);
    return r;
}
