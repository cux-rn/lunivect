/*
 * Lunivect - tests: the functions of files.h once more, with system calls that fail when they are told to.
 * SPDX-License-Identifier: MIT
 *
 * files_faults.c compiles src/core/files.c again, with other names for the functions and with its own versions of the system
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
    bool no_ids;            /* Windows: folders cannot be listed with ids, as on some network drives */
    const uint64_t *id;     /* Windows: the two halves of the id that every file has */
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

#endif
