/*
 * Lunivect Platform - unsupported platform stub for LnvFsWatch (Android / iOS / Web).
 * SPDX-License-Identifier: MIT
 */
#include "fs_watch_internal.h"

#if !defined(LNV_PLATFORM_WINDOWS) && !defined(LNV_PLATFORM_LINUX) && !defined(LNV_PLATFORM_MACOS)

bool lnv_fsw_be_supported_(void)
{
    return false;
}

LnvResult lnv_fsw_be_init_(LnvFsWatch *w)
{
    LNV_UNUSED(w);
    return LNV_ERR_UNSUPPORTED;
}

void lnv_fsw_be_destroy_(LnvFsWatch *w)
{
    LNV_UNUSED(w);
}

LnvResult lnv_fsw_be_canonicalize_dir_(LnvFsWatch *w, const char *path_utf8,
                                       char **out_canon, size_t *out_canon_alloc)
{
    LNV_UNUSED(w);
    LNV_UNUSED(path_utf8);
    if (out_canon != NULL) *out_canon = NULL;
    if (out_canon_alloc != NULL) *out_canon_alloc = 0u;
    return LNV_ERR_UNSUPPORTED;
}

LnvResult lnv_fsw_be_add_(LnvFsWatch *w, LnvFswRoot_ *root)
{
    LNV_UNUSED(w);
    LNV_UNUSED(root);
    return LNV_ERR_UNSUPPORTED;
}

void lnv_fsw_be_remove_(LnvFsWatch *w, LnvFswRoot_ *root)
{
    LNV_UNUSED(w);
    LNV_UNUSED(root);
}

void lnv_fsw_be_kick_(LnvFsWatch *w)
{
    LNV_UNUSED(w);
}

#endif
