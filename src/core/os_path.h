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

/* The rules for paths as text (file_path.c, url.c). The tests set this, to have both on every system. */
#if !defined(LNV_FILE_PATH_WINDOWS_)
#  if defined(LNV_PLATFORM_WINDOWS)
#    define LNV_FILE_PATH_WINDOWS_ 1
#  else
#    define LNV_FILE_PATH_WINDOWS_ 0
#  endif
#endif

#if defined(LNV_PLATFORM_WINDOWS)
typedef wchar_t LnvOsChar_;
#else
#  include <sys/types.h>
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

/* The current folder in the form of lnv_file_path_normalize; `out` has LNV_FS_MAX_PATH_BYTES + 1 bytes, no zero is added. */
LnvResult lnv_os_current_dir_(char *out, size_t *out_len);

/* GetLastError() or errno, for the functions of files.h. */
LnvResult lnv_os_result_(uint32_t error);

/*
 * If `path` is a symbolic link, where it leads in the end; nothing needs to be there. Otherwise the path itself. On Windows
 * the target begins with "\\?\", because its names are literal ("x." is not "x"). `out` has LNV_FS_MAX_PATH_BYTES + 1 bytes.
 * `to_os` makes the path for the system, with "\\?\" in front if it is one of a file, as lnv_os_path_ does; only for Windows.
 * *out_is_link, for a caller who does not want to touch such files, is also set after a failure. (files_save.c)
 */
typedef LnvResult (*LnvOsPathFn_)(const char *path, LnvOsChar_ *out);
LnvResult lnv_os_resolve_(const char *path, LnvOsPathFn_ to_os, char *out, bool *out_is_link);

#if defined(LNV_PLATFORM_WINDOWS)
/* Renames the open file (DELETE). GetLastError(), or 0. Can replace a folder that is empty, too. (files_ops.c) */
uint32_t lnv_os_rename_open_(void *file, const wchar_t *to, bool replace);

/*
 * Calls GetFinalPathNameByHandleW(file, out, cap, flags) and verifies the returned path by reopening it and
 * comparing file identity against `file`, retrying up to a bounded count on mismatch (KI-2055).
 * LNV_OK (*out_len < cap), LNV_ERR_LIMIT_EXCEEDED (*out_len >= cap, required chars incl. NUL),
 * LNV_ERR_BUSY (still mismatched after retries), or LNV_ERR_IO (unsupported, or the path may not be opened: GetLastError in
 * *out_win_err).
 * (files_save.c)
 */
LnvResult lnv_os_final_path_(void *file, wchar_t *out, uint32_t cap, uint32_t flags,
                             uint32_t *out_len, uint32_t *out_win_err);
#else
/* rename() that never replaces anything. errno, or 0. (files_ops.c) */
int lnv_os_rename_new_(const char *from, const char *to);
#endif

/* A name next to `target` that nobody else uses, in `out` (LNV_OS_TEMP_CHARS_ units): "<target>.tmp.<process>.<number>". The
 * name in front is shortened if that would be too long for a name. (files_save.c) */
#define LNV_OS_TEMP_CHARS_ (LNV_OS_PATH_CHARS_ + 40u)
void lnv_os_temp_name_(LnvOsChar_ *out, const LnvOsChar_ *target);

/*
 * Saving in two steps (files_save.c). The first writes a new file next to `target` and flushes it; `mode` are its
 * permissions if it does not replace a file (not used on Windows). Nothing is left after a failure, and then the second step
 * is not needed. The second gives the file its name, or deletes it if that fails or if `target` is NULL.
 * For a file that is not in the memory as a whole the first step is: open; write as often as necessary, which does nothing any
 * more after a failure; written, which says whether all of that has worked, and has to follow if open did.
 */
typedef struct LnvFileSave_ {
    LnvOsChar_ temp[LNV_OS_TEMP_CHARS_];
#if defined(LNV_PLATFORM_WINDOWS)
    void *file;                         /* DELETE and FILE_WRITE_ATTRIBUTES, and FILE_FLAG_WRITE_THROUGH if the name is to be flushed */
#else
    int file;                           /* in the first step */
#endif
    uint32_t error;                     /* the first one of write */
    bool flush;                         /* the name, too, in the second step (not used there on Windows) */
} LnvFileSave_;

LnvResult lnv_file_save_begin_(LnvFileSave_ *save, const LnvOsChar_ *target, const void *data, size_t size, unsigned mode);
LnvResult lnv_file_save_open_(LnvFileSave_ *save, const LnvOsChar_ *target, unsigned mode);
void lnv_file_save_write_(LnvFileSave_ *save, const void *data, size_t size);
LnvResult lnv_file_save_written_(LnvFileSave_ *save);
LnvResult lnv_file_save_end_(LnvFileSave_ *save, const LnvOsChar_ *target, bool replace);

#if !defined(LNV_PLATFORM_WINDOWS)
/* A new file with such a name, opened for writing; -1 and errno if there is none. (files_save.c) */
int lnv_os_temp_open_(char *temp, const char *target, mode_t mode);

/* These permissions, but the group and everybody get only what both have, and `may` allows (the lowest three bits). For a file that
 * is in another group than before: the members of the old one are everybody now. */
mode_t lnv_os_least_mode_(mode_t mode, unsigned may);
/* Puts what was written on the disk. 0, or -1 and errno. (files_save.c) */
int lnv_os_flush_(int fd);

#  if defined(__linux__)
#    define LNV_OS_LIST_ "system.posix_acl_access"
#    define LNV_OS_LIST_BYTES_ 4092u        /* 511 entries; ext4 has room for fewer */
/*
 * What a file without this access list may have of `mode`, that of the file with the list. The permissions of the group in there
 * are not what the group may, but the most that anybody in the list may; so the group and everybody get what all of them may.
 * `size` and `error` (errno) are from getxattr: if there is a list that could not be read, only the owner is left. (files_save.c)
 */
mode_t lnv_os_list_mode_(const unsigned char *list, ssize_t size, int error, mode_t mode);
#  endif
#endif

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

/* lnv_os_path_system_ with `always`, for lnv_os_resolve_. Elsewhere than on Windows the same as lnv_os_path_. */
LnvResult lnv_os_system_path_(const char *path, LnvOsChar_ *out);

#endif /* LUNIVECT_SRC_CORE_OS_PATH_H */

/* Optional Windows ntdll types and lookup shared by files_tree.c and fs.c (include after os.h with LNV_OS_PATH_NT_). */
#if defined(LNV_PLATFORM_WINDOWS) && defined(LNV_OS_PATH_NT_) && !defined(LUNIVECT_SRC_CORE_OS_PATH_NT_H)
#  define LUNIVECT_SRC_CORE_OS_PATH_NT_H
#  include <winternl.h>
typedef NTSTATUS (NTAPI *LnvOsNtCreateFn_)(HANDLE *, ACCESS_MASK, OBJECT_ATTRIBUTES *, IO_STATUS_BLOCK *,
                                           LARGE_INTEGER *, ULONG, ULONG, ULONG, ULONG, void *, ULONG);
typedef ULONG (NTAPI *LnvOsNtErrorFn_)(NTSTATUS);
#  define LNV_OS_LOAD_NT_(out_create, out_error)                                                                 \
       do {                                                                                                      \
           HMODULE lnv_nt_mod_ = GetModuleHandleW(L"ntdll.dll");                                                 \
           *(out_create) = lnv_nt_mod_ != NULL ? (LnvOsNtCreateFn_)(void *)GetProcAddress(lnv_nt_mod_, "NtCreateFile") : NULL; \
           *(out_error) = lnv_nt_mod_ != NULL ? (LnvOsNtErrorFn_)(void *)GetProcAddress(lnv_nt_mod_, "RtlNtStatusToDosError") : NULL; \
       } while (0)
#endif
