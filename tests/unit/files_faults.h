/*
 * Lunivect - tests: the functions of files.h once more, with system calls that fail when they are told to.
 * SPDX-License-Identifier: MIT
 *
 * files_faults.c compiles src/core/files*.c again, with other names for the functions and with its own versions of the system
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
#  define lnv_fs_remove_tree faulty_fs_remove_tree
#  define lnv_fs_copy_file faulty_fs_copy_file
#  define lnv_fs_write_all faulty_fs_write_all
#  define lnv_fs_disk_space faulty_fs_disk_space
#  define lnv_fs_current_dir faulty_fs_current_dir
#  define lnv_os_rename_open_ faulty_os_rename_open_
#  define lnv_os_final_path_ faulty_os_final_path_
#  define lnv_os_rename_new_ faulty_os_rename_new_
#  define lnv_os_resolve_ faulty_os_resolve_
#  define lnv_os_temp_name_ faulty_os_temp_name_
#  define lnv_os_temp_open_ faulty_os_temp_open_
#  define lnv_os_flush_ faulty_os_flush_
#  define lnv_os_list_mode_ faulty_os_list_mode_
#  define lnv_os_least_mode_ faulty_os_least_mode_
#  define lnv_file_save_begin_ faulty_file_save_begin_
#  define lnv_file_save_open_ faulty_file_save_open_
#  define lnv_file_save_write_ faulty_file_save_write_
#  define lnv_file_save_written_ faulty_file_save_written_
#  define lnv_file_save_end_ faulty_file_save_end_
#endif

#include "lunivect/core/files.h"
#include "lunivect/core/thread.h"

#if !defined(FILES_FAULTS_RENAME_)
/* Never without the guard, not even by mistake. */
#  define lnv_fs_remove_tree faulty_fs_remove_tree
#endif

typedef struct FilesFaults {
    int fail_at;            /* the call with this number fails; 0: none does */
    uint32_t error;         /* with this: GetLastError(), errno */
    int then_fail_at;       /* a second one, likewise */
    uint32_t then_error;
    const char *fail_name;  /* besides these: from the `fail_nth` call of this name on `fail_many` of them (0: one) fail with `fail_error` */
    int fail_nth, fail_many;
    uint32_t fail_error;
    int calls;              /* until now */
    void (*before)(int call, const char *name);     /* optional: is called before each one */
    int open;               /* handles, descriptors, streams */
    const char *failed;     /* the call that did */
    bool inherited;         /* POSIX: something was opened that programs started meanwhile would get, too */
    int not_followed;       /* POSIX: openat found a link in the place of a folder */
    bool no_statx;          /* Linux: an old kernel */
    bool no_proc;           /* Linux: nothing in /proc can be opened */
    bool silent_statx;      /* Linux: a kernel that knows statx, but not the numbers of mounts */
    const char *proc_text[2];   /* Linux: not NULL: what is read from /proc, in turns, five characters at a time */
    bool folder_is_eperm;   /* unlinkat() says EPERM for a folder, as macOS does, not EISDIR */
    bool keeps_files;       /* unlinkat() deletes no file, and says EPERM */
    int cloned;             /* how many clones have been made */
    int by_statx, by_proc;  /* Linux: how often each of these has answered */
    bool no_types;          /* POSIX: readdir does not know the types */
    bool no_numbers;        /* POSIX: nor the numbers of the files */
    bool old_ways;          /* Windows: no FileRenameInfoEx, no FileDispositionInfoEx; Linux: no renameat2 */
    bool no_links;          /* POSIX: the file system has no hard links */
    bool one_link;          /* POSIX: lstat says that every file has one name */
    bool short_writes;      /* at most three bytes at once */
    bool half_writes;       /* POSIX: pwrite at most 20000 bytes */
    bool halfway;           /* Windows: if CopyFileExW is the call that fails, half of the file is there after it */
    bool clones;            /* Linux: the file system can clone a file; macOS: it is asked to */
    bool no_holes;          /* POSIX: it cannot say where a file has no data */
    int range;              /* Linux: copy_file_range 1: does not work here, 2: says that the file ends, 3: does so after one part */
    bool other_owner;       /* POSIX: fstat says that a file belongs to somebody else and to another group */
    bool other_user;        /* fstat() says that the file belongs to somebody else in the same group */
    bool other_group;       /* fstat() says that the file is in another group */
    bool no_chown;          /* POSIX: no file can be given to anybody */
    long owner, group;      /* POSIX: what fchown was asked for last */
    bool no_writes;         /* writing says that all is well, and writes nothing */
    size_t most_written;    /* in one call */
    bool not_through;       /* Windows: a file was opened for writing without FILE_FLAG_WRITE_THROUGH */
    bool unflushed;         /* something was written, and not flushed yet (flushing does nothing here) */
    uint64_t unflushed_streams[8];  /* Windows: which: a file has several, and flushing a handle is only for the one that is open */
    bool folder_unflushed;  /* POSIX: a file got its name, and the folder was not flushed since */
    bool renamed_unflushed; /* a file got its name before that */
    int slept;              /* Windows: Sleep, which does not wait here */
    bool no_ids;            /* Windows: folders cannot be listed with ids, as on some network drives */
    const uint64_t *id;     /* Windows: the two halves of the id that every file has */
    const wchar_t *name;    /* Windows: the first entry of a folder that is long enough has this name instead */
    const wchar_t *at, *really;     /* Windows: what seems to be at the first path is at the second one */
    bool no_final_paths;    /* Windows: GetFinalPathNameByHandleW does not work, as on some RAM disks */
    uint32_t final_path_need;   /* Windows: if > 0, GetFinalPathNameByHandleW returns this required length */
    uint32_t final_path_error;  /* Windows: LastError set alongside final_path_need */
    const wchar_t *final_path_bad; /* Windows: if not NULL, returned instead of the real path `final_path_bad_times` times */
    int final_path_bad_times;
    bool final_path_shut;          /* Windows: the path that the system has given may not be opened */
    int final_path_calls;
    bool marks_work;        /* Windows: somebody handles the reparse points of files_mark */
    void *through;          /* Windows: the last handle that was opened to follow reparse points, as long as it is open */
} FilesFaults;

extern FilesFaults files_faults;
void files_faults_reset(int fail_at, uint32_t error);

/*
 * The guard. lnv_fs_remove_tree with a mistake in it could delete anything, so before every call here that makes, changes,
 * renames or deletes something, or opens it for that, the system is asked by an open handle where that really is; the text of a
 * path says nothing about it. If it is not inside a folder that was allowed, the process ends at once, with FILES_GUARD_EXIT,
 * and the call is not made. After files_faults_reset, too, and even if the call was to fail.
 * After files_folder_begin the new folder is allowed and nothing else, after files_folder_end nothing.
 */
#define FILES_GUARD_EXIT 97
/* Only this folder from now on; NULL: none. It has to be there, and to be, or to be in, a folder of files_folder_begin. */
void files_guard_only(const char *folder);
/* One more folder. */
void files_guard_also(const char *folder);
/* Optional: is held while the guard asks where something is. GetFinalPathNameByHandleW puts its answer together from several
 * questions, and says nonsense if a folder gets another name meanwhile. A thread that renames folders takes it, too. */
extern LnvMutex *files_guard_lock;
/* Every kind of call that the guard looks at, made with `path` as what it changes; false: it did not work. `spare` is an existing
 * file to work with, in a folder that is allowed. */
#if defined(_WIN32)
#  define FILES_GUARD_KINDS 20
#  define FILES_GUARD_FOLLOWS 0x2209u       /* these (bits) go through a link at the end of the path */
#  define FILES_GUARD_MAKES 0x208u          /* these of them also make what is not there */
#  define FILES_GUARD_MAKES_DIR -1           /* mkdir of "<path>_d" */
#  define FILES_GUARD_SAVES 14              /* lnv_fs_write_all, which says no to a folder before it changes anything */
#  define FILES_GUARD_BY_HANDLE 15          /* from here on they get `path` opened behind the back of the guard */
#else
#  define FILES_GUARD_KINDS 27
#  define FILES_GUARD_FOLLOWS 0x800Du
#  define FILES_GUARD_MAKES 0x4u
#  define FILES_GUARD_MAKES_DIR 11
#  define FILES_GUARD_SAVES 16
#  define FILES_GUARD_BY_HANDLE 17
#endif
bool files_guard_try(int kind, const char *path, const char *spare);

LnvResult faulty_fs_stat(const char *path, LnvFsFlags flags, LnvFileInfo *info);
LnvResult faulty_dir_open(const LnvAllocator *allocator, const char *path, LnvFsFlags flags, LnvDir **out_dir);
LnvResult faulty_dir_next(LnvDir *dir, LnvDirEntry *entry);
LnvResult faulty_dir_entry_info(LnvDir *dir, LnvFileInfo *info);
uint64_t faulty_dir_skipped(const LnvDir *dir);
void faulty_dir_close(LnvDir *dir);
LnvResult faulty_fs_make_dir(const char *path, LnvFsFlags flags);
LnvResult faulty_fs_rename(const char *from, const char *to, LnvFsFlags flags);
LnvResult faulty_fs_remove(const char *path);
LnvResult faulty_fs_remove_tree(const char *path, LnvFsProgressFn progress, void *user);
LnvResult faulty_fs_copy_file(const char *from, const char *to, const LnvFileCopyDesc *desc);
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
