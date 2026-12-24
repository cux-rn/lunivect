/*
 * Lunivect - tests: the functions of files.h once more, with system calls that fail when they are told to.
 * SPDX-License-Identifier: MIT
 *
 * files_faults.c compiles src/core/files.c, files_ops.c and files_save.c again, with other names for the functions and with its own versions of the system
 * calls in it. They count what is open.
 */
#ifndef LUNIVECT_TESTS_FILES_FAULTS_H
#define LUNIVECT_TESTS_FILES_FAULTS_H

#if defined(FILES_FAULTS_RENAME_)
#  define lnv_fs_stat faulty_fs_stat
#  define lnv_dir_open faulty_dir_open
#  define lnv_dir_next faulty_dir_next
#  define lnv_dir_entry_info faulty_dir_entry_info
#  define lnv_dir_skipped faulty_dir_skipped
#  define lnv_dir_close faulty_dir_close
#  define lnv_fs_make_dir faulty_fs_make_dir
#  define lnv_fs_rename faulty_fs_rename
#  define lnv_fs_remove faulty_fs_remove
#  define lnv_fs_write_all faulty_fs_write_all
#  define lnv_fs_disk_space faulty_fs_disk_space
#  define lnv_fs_current_dir faulty_fs_current_dir
#  define lnv_os_rename_open_ faulty_os_rename_open_
#  define lnv_os_rename_new_ faulty_os_rename_new_
#  define lnv_os_resolve_ faulty_os_resolve_
#  define lnv_os_temp_name_ faulty_os_temp_name_
#  define lnv_file_save_begin_ faulty_file_save_begin_
#  define lnv_file_save_end_ faulty_file_save_end_
#endif

#include "lunivect/core/files.h"

typedef struct FilesFaults {
    int fail_at;            /* the call with this number fails; 0: none does */
    uint32_t error;         /* with this: GetLastError(), errno */
    int then_fail_at;       /* a second one, likewise */
    uint32_t then_error;
    int calls;              /* until now */
    void (*before)(int call, const char *name);     /* optional: is called before each one */
    int open;               /* handles, descriptors, streams */
    const char *failed;     /* the call that did */
    bool inherited;         /* POSIX: something was opened that programs started meanwhile would get, too */
    bool no_types;          /* POSIX: readdir does not know the types */
    bool old_ways;          /* Windows: no FileRenameInfoEx, no FileDispositionInfoEx; Linux: no renameat2 */
    bool no_links;          /* POSIX: the file system has no hard links */
    bool one_link;          /* POSIX: lstat says that every file has one name */
    bool short_writes;      /* at most three bytes at once */
    bool other_owner;       /* POSIX: fstat says that a file belongs to somebody else and to another group */
    bool other_user;        /* fstat() says that the file belongs to somebody else in the same group */
    bool no_chown;          /* POSIX: no file can be given to anybody */
    long owner, group;      /* POSIX: what fchown was asked for last */
    bool no_writes;         /* writing says that all is well, and writes nothing */
    size_t most_written;    /* in one call */
    bool not_through;       /* Windows: a file was opened for writing without FILE_FLAG_WRITE_THROUGH */
    bool unflushed;         /* something was written, and not flushed yet (flushing does nothing here) */
    bool folder_unflushed;  /* POSIX: a file got its name, and the folder was not flushed since */
    bool renamed_unflushed; /* a file got its name before that */
    int slept;              /* Windows: Sleep, which does not wait here */
    bool no_ids;            /* Windows: folders cannot be listed with ids, as on some network drives */
    const uint64_t *id;     /* Windows: the two halves of the id that every file has */
    const wchar_t *at, *really;     /* Windows: what seems to be at the first path is at the second one */
    bool no_final_paths;    /* Windows: GetFinalPathNameByHandleW does not work, as on some RAM disks */
    bool marks_work;        /* Windows: somebody handles the reparse points of files_mark */
    void *through;          /* Windows: the last handle that was opened to follow reparse points, as long as it is open */
} FilesFaults;

extern FilesFaults files_faults;
void files_faults_reset(int fail_at, uint32_t error);

LnvResult faulty_fs_stat(const char *path, LnvFsFlags flags, LnvFileInfo *info);
LnvResult faulty_dir_open(const LnvAllocator *allocator, const char *path, LnvFsFlags flags, LnvDir **out_dir);
LnvResult faulty_dir_next(LnvDir *dir, LnvDirEntry *entry);
LnvResult faulty_dir_entry_info(LnvDir *dir, LnvFileInfo *info);
uint64_t faulty_dir_skipped(const LnvDir *dir);
void faulty_dir_close(LnvDir *dir);
LnvResult faulty_fs_make_dir(const char *path, LnvFsFlags flags);
LnvResult faulty_fs_rename(const char *from, const char *to, LnvFsFlags flags);
LnvResult faulty_fs_remove(const char *path);
LnvResult faulty_fs_write_all(const char *path, const void *data, size_t size, LnvFsFlags flags);
LnvResult faulty_fs_disk_space(const char *path, uint64_t *out_available, uint64_t *out_total);
LnvResult faulty_fs_current_dir(LnvStrBuf *out);
#if !defined(_WIN32)
void faulty_os_temp_name_(char *out, const char *target);
#endif
#if defined(_WIN32)
LnvResult faulty_os_resolve_(const char *path, LnvResult (*to_os)(const char *path, wchar_t *out), char *out, bool *out_is_link);
#endif

#endif
