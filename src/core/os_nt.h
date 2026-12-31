/*
 * Lunivect - internal: how files_tree.c and fs.c open one name in a folder that is open already.
 * SPDX-License-Identifier: MIT
 * Not installed. Not in os_path.h, because few need <winternl.h>; and a file of its own, because the single-file build takes each
 * header only once.
 */
#ifndef LUNIVECT_SRC_CORE_OS_NT_H
#define LUNIVECT_SRC_CORE_OS_NT_H

#include "os.h"

#if defined(LNV_PLATFORM_WINDOWS)
#include <winternl.h>

typedef NTSTATUS (NTAPI *LnvOsNtCreateFn_)(HANDLE *, ACCESS_MASK, OBJECT_ATTRIBUTES *, IO_STATUS_BLOCK *, LARGE_INTEGER *, ULONG,
                                           ULONG, ULONG, ULONG, void *, ULONG);
typedef ULONG (NTAPI *LnvOsNtErrorFn_)(NTSTATUS);

/* NtCreateFile and RtlNtStatusToDosError, or NULL. A macro: the tests put something of their own in the place of these calls. */
#define LNV_OS_LOAD_NT_(out_create, out_error)                                                                                      \
    do {                                                                                                                            \
        HMODULE lnv_nt_mod_ = GetModuleHandleW(L"ntdll.dll");                                                                       \
        *(out_create) = lnv_nt_mod_ != NULL ? (LnvOsNtCreateFn_)(void *)GetProcAddress(lnv_nt_mod_, "NtCreateFile") : NULL;         \
        *(out_error) = lnv_nt_mod_ != NULL ? (LnvOsNtErrorFn_)(void *)GetProcAddress(lnv_nt_mod_, "RtlNtStatusToDosError") : NULL;  \
    } while (0)
#endif

#endif /* LUNIVECT_SRC_CORE_OS_NT_H */
