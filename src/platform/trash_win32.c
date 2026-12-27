/*
 * Lunivect Platform - the recycle bin of Windows (RFC-0039 section 8.2).
 * SPDX-License-Identifier: MIT
 *
 * ITransferSource::RecycleItem does this one step and returns an error if it cannot. IFileOperation is not used: a file that is
 * larger than the whole bin it deletes for good, reports success, and says nothing about it to the PreDeleteItem of its sink.
 */
#include "../core/os_path.h"
#include "folders_internal.h"

#include "lunivect/core/files.h"
#include "lunivect/core/text.h"
#include "lunivect/core/thread.h"

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <shlobj.h>
#include <sherrors.h>
#include <string.h>
#include <wchar.h>

#ifndef TRASH_CALL_
#  if defined(__cplusplus)
#    define TRASH_CALL_(object, method, ...) ((object)->method(__VA_ARGS__))
#  else
#    define TRASH_CALL_(object, method, ...) ((object)->lpVtbl->method((object), __VA_ARGS__))
#  endif
#endif
#if defined(__cplusplus)
#  define TRASH_RELEASE_(object) do { if ((object) != NULL) (void)(object)->Release(); } while (0)
#else
#  define TRASH_RELEASE_(object) do { if ((object) != NULL) (void)(object)->lpVtbl->Release(object); } while (0)
#endif

/* From ShlGuid.h and ShObjIdl_core.h, so that uuid.lib is not needed. */
static const GUID trash_bhid_transfer_ = {0xD5E346A1, 0xF753, 0x4932, {0xB4, 0x03, 0x45, 0x74, 0x80, 0x0E, 0x24, 0x98}};
static const GUID trash_iid_item_ = {0x43826D1E, 0xE718, 0x42EE, {0xBC, 0x55, 0xA1, 0xE2, 0x61, 0xC3, 0x7B, 0xFE}};
static const GUID trash_iid_source_ = {0x00ADB003, 0xBDE9, 0x45C6, {0x8E, 0x29, 0xD0, 0x9F, 0x93, 0x53, 0xE1, 0x08}};

typedef struct TrashJob_ {
    wchar_t *path;              /* as the shell takes it: without "\\?\" */
    LnvFileInfo info;
    LnvResult result;
} TrashJob_;

static LnvResult trash_result_(HRESULT hr)
{
    static const struct { HRESULT hr; LnvResult result; } rows[] = {
        {COPYENGINE_E_RECYCLE_SIZE_TOO_BIG, LNV_ERR_UNSUPPORTED},       {COPYENGINE_E_RECYCLE_PATH_TOO_LONG, LNV_ERR_UNSUPPORTED},
        {COPYENGINE_E_RECYCLE_BIN_NOT_FOUND, LNV_ERR_UNSUPPORTED},      {COPYENGINE_E_RECYCLE_FORCE_NUKE, LNV_ERR_UNSUPPORTED},
        {COPYENGINE_E_CANNOT_MOVE_FROM_RECYCLE_BIN, LNV_ERR_UNSUPPORTED}, {COPYENGINE_E_PATH_TOO_DEEP_SRC, LNV_ERR_UNSUPPORTED},
        {COPYENGINE_E_PATH_TOO_DEEP_DEST, LNV_ERR_UNSUPPORTED},         {COPYENGINE_E_ACCESS_DENIED_SRC, LNV_ERR_ACCESS_DENIED},
        {COPYENGINE_E_ACCESS_DENIED_DEST, LNV_ERR_ACCESS_DENIED},       {COPYENGINE_E_ACCESSDENIED_READONLY, LNV_ERR_ACCESS_DENIED},
        {COPYENGINE_E_REQUIRES_ELEVATION, LNV_ERR_ACCESS_DENIED},       {COPYENGINE_E_SHARING_VIOLATION_SRC, LNV_ERR_BUSY},
        {COPYENGINE_E_SHARING_VIOLATION_DEST, LNV_ERR_BUSY},            {COPYENGINE_E_PATH_NOT_FOUND_SRC, LNV_ERR_NOT_FOUND},
        {COPYENGINE_E_DISK_FULL, LNV_ERR_NO_SPACE},                     {COPYENGINE_E_DISK_FULL_CLEAN, LNV_ERR_NO_SPACE}};
    size_t i;
    if (HRESULT_FACILITY(hr) == FACILITY_WIN32) return lnv_os_result_((uint32_t)HRESULT_CODE(hr));
    for (i = 0u; i < LNV_ARRAY_COUNT(rows); ++i) {
        if (rows[i].hr == hr) return rows[i].result;
    }
    return LNV_ERR_IO;
}

/* The shell reads "a." and "a " as "a", and would take that file. */
static LnvResult trash_is_same_(const TrashJob_ *job, const wchar_t *found)
{
    char path[LNV_FS_MAX_PATH_BYTES + 1u];
    LnvFileInfo info = lnv_file_info_default();
    size_t n = 0u;
    if (lnv_utf16_to_utf8((const uint16_t *)found, wcslen(found), path, LNV_FS_MAX_PATH_BYTES, &n) != LNV_OK) return LNV_ERR_UNSUPPORTED;
    path[n] = '\0';
    if (lnv_fs_stat(path, 0u, &info) != LNV_OK || (info.attributes & job->info.attributes & LNV_FILE_ATTR_HAS_ID) == 0u) return LNV_ERR_UNSUPPORTED;
    return info.id.volume == job->info.id.volume && info.id.file[0] == job->info.id.file[0] && info.id.file[1] == job->info.id.file[1] ? LNV_OK
                                                                                                                                      : LNV_ERR_UNSUPPORTED;
}

static LnvResult trash_recycle_(const TrashJob_ *job)
{
    IShellItem *item = NULL, *folder = NULL, *got = NULL;
    ITransferSource *source = NULL;
    wchar_t *found = NULL;
    HRESULT hr = SHCreateItemFromParsingName(job->path, NULL, LNV_COM_ID_(trash_iid_item_), (void **)&item);
    LnvResult r = LNV_OK;
    if (SUCCEEDED(hr)) hr = TRASH_CALL_(item, GetDisplayName, SIGDN_FILESYSPATH, &found);
    if (SUCCEEDED(hr)) r = trash_is_same_(job, found);
    if (SUCCEEDED(hr) && r == LNV_OK) hr = TRASH_CALL_(item, GetParent, &folder);
    if (SUCCEEDED(hr) && r == LNV_OK) hr = TRASH_CALL_(folder, BindToHandler, NULL, LNV_COM_ID_(trash_bhid_transfer_), LNV_COM_ID_(trash_iid_source_), (void **)&source);
    if (FAILED(hr)) {
        r = hr == E_OUTOFMEMORY ? LNV_ERR_OUT_OF_MEMORY : LNV_ERR_UNSUPPORTED;      /* the file is there, but the shell has no way to it */
    } else if (r == LNV_OK) {
        hr = TRASH_CALL_(source, RecycleItem, item, NULL, TSF_DELETE_RECYCLE_IF_POSSIBLE, &got);
        r = FAILED(hr) ? trash_result_(hr) : got != NULL ? LNV_OK : LNV_ERR_IO;     /* where it is now: without that, it is in no bin */
    }
    CoTaskMemFree(found);
    TRASH_RELEASE_(got);
    TRASH_RELEASE_(source);
    TRASH_RELEASE_(folder);
    TRASH_RELEASE_(item);
    return r;
}

/* The shell needs a thread that is a single-threaded apartment; that of the caller can be anything. */
static void trash_thread_(void *user)
{
    TrashJob_ *const job = (TrashJob_ *)user;
    HRESULT hr;
    (void)SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX, NULL);       /* no "There is no disk in the drive" */
    hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    job->result = hr == E_OUTOFMEMORY ? LNV_ERR_OUT_OF_MEMORY : LNV_ERR_IO;
    if (FAILED(hr)) return;
    job->result = trash_recycle_(job);
    CoUninitialize();
}

static bool trash_is_set_(HKEY root, const wchar_t *key, const wchar_t *name)
{
    DWORD value = 0u, size = (DWORD)sizeof(value);
    return RegGetValueW(root, key, name, RRF_RT_REG_DWORD, NULL, &value, &size) == ERROR_SUCCESS && value != 0u;
}

/*
 * Has the user, or the administrator, turned the recycle bin off for the volume of this file, or is the volume removable? Then
 * Explorer deletes for good. What RecycleItem does has been seen on Windows Server 2025 only (an error), so it is not tried.
 * True also if the volume is not known, as on a network drive.
 */
static bool trash_is_off_(const wchar_t *os)
{
    static const wchar_t policies[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Policies\\Explorer";
    static const wchar_t volumes[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\BitBucket\\Volume\\";
    static const wchar_t head[] = L"\\\\?\\Volume";
    const size_t head_len = LNV_ARRAY_COUNT(head) - 1u, key_len = LNV_ARRAY_COUNT(volumes) - 1u;
    wchar_t path[LNV_OS_PATH_CHARS_ + 60u], vol[LNV_ARRAY_COUNT(head) + 39u], key[LNV_ARRAY_COUNT(volumes) + 38u];
    size_t n = wcslen(os);
    HANDLE folder;
    DWORD got;
    while (n > 0u && os[n - 1u] != L'\\') --n;      /* a link to another volume is on the one of its folder */
    memcpy(path, os, n * sizeof(wchar_t));
    path[n] = 0;
    folder = CreateFileW(path, 0u, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (folder == INVALID_HANDLE_VALUE) return true;
    got = GetFinalPathNameByHandleW(folder, path, (DWORD)LNV_ARRAY_COUNT(path), VOLUME_NAME_GUID);
    (void)CloseHandle(folder);
    if (got < head_len + 38u || got >= LNV_ARRAY_COUNT(path) || wmemcmp(path, head, head_len) != 0) return true;
    /* Check the file's real volume (resolving mount points) before touching the shell: removable drives have no recycle bin. */
    memcpy(vol, path, (head_len + 38u) * sizeof(wchar_t));
    vol[head_len + 38u] = L'\\';
    vol[head_len + 39u] = 0;
    if (GetDriveTypeW(vol) == DRIVE_REMOVABLE) return true;
    memcpy(key, volumes, key_len * sizeof(wchar_t));
    memcpy(key + key_len, path + head_len, 38u * sizeof(wchar_t));      /* "{01234567-0123-0123-0123-0123456789ab}" */
    key[key_len + 38u] = 0;
    return trash_is_set_(HKEY_CURRENT_USER, key, L"NukeOnDelete") || trash_is_set_(HKEY_CURRENT_USER, policies, L"NoRecycleFiles") ||
           trash_is_set_(HKEY_LOCAL_MACHINE, policies, L"NoRecycleFiles");
}

/* The shell reads "a." and "a " as "a". trash_is_same_ does not see it if both are names of one file. */
static bool trash_is_cut_(const wchar_t *os)
{
    size_t i;
    for (i = 1u; os[i - 1u] != 0; ++i) {
        if ((os[i] == L'\\' || os[i] == 0) && (os[i - 1u] == L'.' || os[i - 1u] == L' ')) return true;
    }
    return false;
}

LnvResult lnv_trash_(const char *path)
{
    wchar_t os[LNV_OS_PATH_CHARS_];
    TrashJob_ job;
    LnvThread *thread = NULL;
    LnvResult r = lnv_os_path_(path, os);
    job.info = lnv_file_info_default();
    if (r == LNV_OK) r = lnv_fs_stat(path, 0u, &job.info);
    if (r != LNV_OK) return r;
    if (trash_is_cut_(os) || trash_is_off_(os)) return LNV_ERR_UNSUPPORTED;
    job.path = os;
    if (wcsncmp(os, L"\\\\?\\UNC\\", 8u) == 0) {
        os[6] = L'\\';          /* "\\server\share\a" */
        job.path = os + 6;
    } else if (wcsncmp(os, L"\\\\?\\", 4u) == 0) {
        job.path = os + 4;
    }
    job.result = LNV_ERR_IO;
    r = lnv_thread_create(NULL, trash_thread_, &job, "lnv trash", &thread);
    if (r != LNV_OK) return r == LNV_ERR_OUT_OF_MEMORY ? r : LNV_ERR_IO;
    lnv_thread_join(thread);
    return job.result;
}
