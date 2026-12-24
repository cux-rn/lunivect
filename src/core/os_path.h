/*
 * Lunivect - internal: paths as the operating system takes them, and its errors as LnvResult (RFC-0039 sections 4.2, 9.1).
 * SPDX-License-Identifier: MIT
 * Not installed. Every file that is opened by its UTF-8 path goes through here.
 *
 * Two ways, because the functions that existed before RFC-0039 must go on meaning what they mean:
 *   lnv_os_path_          for lunivect/core/files.h: names are literal, unclear paths are refused.
 *   lnv_os_path_system_   the same file that Windows finds for the text ("a." is "a", "NUL" is a device), at any length.
 */
#ifndef LUNIVECT_SRC_CORE_OS_PATH_H
#define LUNIVECT_SRC_CORE_OS_PATH_H

#include "lunivect/core/file_path.h"
#include "lunivect/core/files.h"

#if defined(LNV_PLATFORM_WINDOWS)
typedef wchar_t LnvOsChar_;
#else
typedef char LnvOsChar_;
#endif

/* Room for a path of LNV_FS_MAX_PATH_BYTES with "\\?\UNC\" in front. UTF-16 never has more units than UTF-8 has bytes. */
#define LNV_OS_PATH_CHARS_ (LNV_FS_MAX_PATH_BYTES + 8u)

/*
 * The path for the system, without a separator at the end, in `out` (LNV_OS_PATH_CHARS_ units).
 * lnv_os_new_path_: for something that is made, so the last name must not be one that Windows reserves or cuts ("NUL", "a.").
 * LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_LIMIT_EXCEEDED, or an error of the current folder.
 */
LnvResult lnv_os_path_(const char *path, LnvOsChar_ *out);
LnvResult lnv_os_new_path_(const char *path, LnvOsChar_ *out);

/* GetLastError() or errno, for the functions of files.h. */
LnvResult lnv_os_result_(uint32_t error);

/* "NUL", "con.txt", "COM1"... (fs.c) */
bool lnv_fs_is_device_name_(const char *name, size_t len);

/*
 * lnv_file_path_normalize into `out`, which has room for path.len bytes ("" for "."), without checking the text (file_path.c).
 * `literal`: accept names that end with '.' or ' ' behind "\\?\", for a caller that takes them literally in every path.
 * *out_root: length of the root there: 0, 1 ("/"), 3 ("C:/") or more ("//server/share").
 */
LnvResult lnv_file_path_write_(LnvStr path, bool literal, char *out, size_t *out_root, size_t *out_len);

#if defined(LNV_PLATFORM_WINDOWS)
typedef struct LnvOsPath_ {
    wchar_t *text;                      /* with a zero at the end; `room`, or an allocation */
    size_t len;
    size_t bytes;                       /* of the allocation, or 0 */
    const LnvAllocator *allocator;
    wchar_t room[LNV_OS_PATH_CHARS_];
} LnvOsPath_;

/*
 * The text itself if the system takes it, that is, up to 259 characters. Otherwise, and if `always`, the path the system
 * would find, with "\\?\" in front; `always` also removes the separators at the end. If that has more than about
 * LNV_FS_MAX_PATH_BYTES characters: LNV_ERR_LIMIT_EXCEEDED if `always`, else the text without a prefix, for the system to judge.
 * Allocates nothing for paths of up to LNV_FS_MAX_PATH_BYTES.
 * LNV_OK, LNV_ERR_INVALID_ARGUMENT (not UTF-8; `always`: no path), LNV_ERR_LIMIT_EXCEEDED (also: more than 32766 characters),
 * LNV_ERR_OUT_OF_MEMORY. Do not copy `*out`; release it
 * with lnv_os_path_free_, also after a failure.
 */
LnvResult lnv_os_path_system_(const LnvAllocator *allocator, const char *path, bool always, LnvOsPath_ *out);
void lnv_os_path_free_(LnvOsPath_ *path);
#endif

#endif /* LUNIVECT_SRC_CORE_OS_PATH_H */
