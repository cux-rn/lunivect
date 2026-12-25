/*
 * Lunivect Platform - the trash: what is the same everywhere, and systems without one (RFC-0039 section 8.2).
 * SPDX-License-Identifier: MIT
 */
#include "folders_internal.h"

#include "lunivect/core/file_path.h"

LnvResult lnv_move_to_trash(const char *path)
{
    LnvStr name;
    LNV_VERIFY_ARG(path != NULL);
    /* "", a root, the current folder, and one that is above something. */
    name = lnv_file_path_name(lnv_str_from_cstr(path));
    if (name.len == 0u || lnv_str_eq(name, LNV_STR(".")) || lnv_str_eq(name, LNV_STR(".."))) return LNV_ERR_INVALID_ARGUMENT;
#if defined(LNV_PLATFORM_WINDOWS) || defined(LNV_PLATFORM_LINUX) || defined(LNV_PLATFORM_MACOS)
    return lnv_trash_(path);
#else
    return LNV_ERR_UNSUPPORTED;
#endif
}
