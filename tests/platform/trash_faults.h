/*
 * Lunivect - tests: lnv_move_to_trash once more, with system calls that fail when they are told to, and with a guard.
 * SPDX-License-Identifier: MIT
 *
 * trash_faults.c compiles src/platform/trash_*.c again under other names. Every call that makes, renames or deletes something is
 * stopped, and the process with it, if the path is not in the folder that the test has begun last (files_folder_now).
 */
#ifndef LUNIVECT_TESTS_TRASH_FAULTS_H
#define LUNIVECT_TESTS_TRASH_FAULTS_H

#include "files_fixture.h"

#include "lunivect/folders.h"

#define TRASH_GUARD_EXIT 77

typedef struct TrashFaults {
    int fail_at;            /* the call with this number fails with `error` (errno, HRESULT; 0: write and RecycleItem say that all is well, and do nothing); 0: none does */
    uint32_t error;
    int calls;
    const char *failed;     /* the call that did */
    void (*before)(int call, const char *name);
    int open;               /* descriptors */
    /* Linux */
    const char *volume;     /* what is below this path is on another volume; nothing can be renamed across */
    bool flatpak;           /* /.flatpak-info is there */
    unsigned short_names;   /* 0, or how many bytes a name can have */
    bool others;            /* the folders of the trash belong to somebody else */
    bool shared_other;      /* only the shared /.Trash folder belongs to another non-root user */
    bool shared_root;       /* the shared /.Trash folder belongs to root (uid 0) */
    bool no_modes;          /* everybody can write everywhere on `volume`, as on NTFS that is mounted without permissions */
    bool rename_moved;      /* rename moves the file anyway, then returns EIO (NFS-style failure) */
    bool in_jail;           /* the root is the folder of the test */
    int portal_timeout_ms;  /* 0 = default (5000 ms), > 0 = override portal D-Bus timeout in tests */
    /* Windows */
    int off;                /* 1: the user has turned the recycle bin off, 2: a policy for the user, 3: for the computer; -1: whatever is set, it is not looked at */
    bool removable;         /* GetDriveTypeW reports DRIVE_REMOVABLE */
    wchar_t drive_root[64]; /* last root path passed to GetDriveTypeW */
} TrashFaults;
extern TrashFaults trash_faults;

void trash_faults_reset(int fail_at, uint32_t error);
LnvResult faulty_trash(const char *path);       /* lnv_move_to_trash */

#endif
