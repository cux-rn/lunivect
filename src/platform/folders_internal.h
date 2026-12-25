/*
 * Lunivect Platform - internal: what folders.c, trash_*.c and the Android backend share (RFC-0039 section 8).
 * SPDX-License-Identifier: MIT
 * Not installed.
 */
#ifndef LUNIVECT_SRC_PLATFORM_FOLDERS_INTERNAL_H
#define LUNIVECT_SRC_PLATFORM_FOLDERS_INTERNAL_H

#include "lunivect/folders.h"

LNV_EXTERN_C_BEGIN

/* 1 to 128 characters of [A-Za-z0-9._-]: the rule for every `app_id` (single_instance.c). `out_len` can be NULL. */
bool lnv_platform_is_app_id_(const char *app_id, size_t *out_len);

#if defined(LNV_PLATFORM_LINUX)
#define LNV_USER_DIRS_MAX_BYTES_ 65536u

/*
 * The value of XDG_<name>_DIR in the text of user-dirs.dirs, by the rules of xdg-user-dir-lookup.c: "$HOME/..." or "/..." in
 * quotes, '\' in front of a character stands for that character, the last line that is right counts. LNV_ERR_NOT_FOUND if there
 * is none; LNV_OK and "" if it is `home` itself, which means that the user wants no such folder. (folders.c)
 */
LnvResult lnv_user_dir_(LnvStr text, const char *name, LnvStr home, LnvStrBuf *out);
#endif

#if defined(LNV_PLATFORM_ANDROID)
LnvResult lnv_android_cache_dir_(LnvPlatform *platform, LnvStrBuf *out);      /* Context.getCacheDir() (backend_android.c) */
#endif

#if defined(LNV_PLATFORM_WINDOWS)
/* An interface or folder id as an argument: a reference in C++, a pointer in C. */
#  if defined(__cplusplus)
#    define LNV_COM_ID_(id) (id)
#  else
#    define LNV_COM_ID_(id) (&(id))
#  endif
#endif

/* lnv_move_to_trash, on Windows, macOS and Linux. The last part of `path` is a name, not "", "." or ".." (trash_*.c). */
LnvResult lnv_trash_(const char *path);

LNV_EXTERN_C_END

#endif /* LUNIVECT_SRC_PLATFORM_FOLDERS_INTERNAL_H */
