/*
 * Lunivect - tests: the settings store once more, for what happens between two of its steps when a file is saved.
 * SPDX-License-Identifier: MIT
 */
#if (defined(__linux__) || defined(__ANDROID__)) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#elif defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#  define _DARWIN_C_SOURCE 1
#endif
#define lnv_settings_create faulty_settings_create
#define lnv_settings_destroy faulty_settings_destroy
#define lnv_settings_set_bool faulty_settings_set_bool
#define lnv_settings_set_i64 faulty_settings_set_i64
#define lnv_settings_set_f64 faulty_settings_set_f64
#define lnv_settings_set_string faulty_settings_set_string
#define lnv_settings_set_string_array faulty_settings_set_string_array
#define lnv_settings_unset faulty_settings_unset
#define lnv_settings_clear_layer faulty_settings_clear_layer
#define lnv_settings_get_type faulty_settings_get_type
#define lnv_settings_get_bool faulty_settings_get_bool
#define lnv_settings_get_i64 faulty_settings_get_i64
#define lnv_settings_get_f64 faulty_settings_get_f64
#define lnv_settings_get_string faulty_settings_get_string
#define lnv_settings_get_string_array_count faulty_settings_get_string_array_count
#define lnv_settings_get_string_array_item faulty_settings_get_string_array_item
#define lnv_settings_load_json faulty_settings_load_json
#define lnv_settings_save_json faulty_settings_save_json
#define lnv_settings_load_file faulty_settings_load_file
#define lnv_settings_save_file faulty_settings_save_file
#define lnv_settings_add_listener faulty_settings_add_listener
#define lnv_settings_remove_listener faulty_settings_remove_listener
#include "settings_faults.h"

#include "../../src/core/os_path.h"

#include <errno.h>
#include <time.h>
#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#else
#  include <fcntl.h>
#  include <sys/stat.h>
#  include <unistd.h>
#endif

SettingsFaults settings_faults;

static time_t faulty_time_(time_t *out)
{
    const time_t now = settings_faults.now != 0 ? (time_t)settings_faults.now : time(NULL);
    if (out != NULL) *out = now;
    return now;
}

static LnvResult faulty_save_begin_(LnvFileSave_ *save, const LnvOsChar_ *target, const void *data, size_t size, unsigned mode)
{
    LnvResult r = lnv_file_save_begin_(save, target, data, size, mode);
    if (r == LNV_OK) {
        ++settings_faults.save_begins;
        if (settings_faults.after_save_begin != NULL) settings_faults.after_save_begin(settings_faults.save_begins);
    }
    return r;
}

static LnvResult faulty_last_step_(LnvFileSave_ *save, const LnvOsChar_ *target, bool replace)
{
    if (target == NULL) return lnv_file_save_end_(save, NULL, false);
    if (settings_faults.before_last_step != NULL) settings_faults.before_last_step();
    if (!settings_faults.last_step_fails) return lnv_file_save_end_(save, target, replace);
    (void)lnv_file_save_end_(save, NULL, false);
    return LNV_ERR_IO;
}

#if defined(_WIN32)
static BOOL faulty_move_(const WCHAR *from, const WCHAR *to, DWORD flags)
{
    ++settings_faults.moves;
    if (!settings_faults.no_moves) return MoveFileExW(from, to, flags);
    SetLastError(ERROR_WRITE_FAULT);
    return FALSE;
}
#  define MoveFileExW(from, to, flags) faulty_move_(from, to, flags)

static HANDLE faulty_open_(const WCHAR *path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD how, DWORD flags, HANDLE like)
{
    ++settings_faults.opens;
    if (settings_faults.good_opens > 0 || settings_faults.no_opens <= 0) {
        if (settings_faults.good_opens > 0) --settings_faults.good_opens;
        return CreateFileW(path, access, share, sa, how, flags, like);
    }
    --settings_faults.no_opens;
    SetLastError(settings_faults.no_open_error);
    return INVALID_HANDLE_VALUE;
}
#  define CreateFileW(path, access, share, sa, how, flags, like) faulty_open_(path, access, share, sa, how, flags, like)

static BOOL faulty_read_win_(HANDLE h, LPVOID buf, DWORD len, LPDWORD out_rd, LPOVERLAPPED ov)
{
    BOOL ok = ReadFile(h, buf, len, out_rd, ov);
    if (ok && out_rd != NULL) settings_faults.bytes_read += (size_t)*out_rd;
    return ok;
}
#  define ReadFile(h, buf, len, out_rd, ov) faulty_read_win_(h, buf, len, out_rd, ov)

static BOOL faulty_info_(HANDLE h, BY_HANDLE_FILE_INFORMATION *out)
{
    const BOOL ok = GetFileInformationByHandle(h, out);
    if (ok && settings_faults.new_numbers) out->nFileIndexLow = ++settings_faults.numbers;
    return ok;
}
#  define GetFileInformationByHandle(h, out) faulty_info_(h, out)

static BOOL faulty_info_ex_(HANDLE h, FILE_INFO_BY_HANDLE_CLASS what, void *out, DWORD size)
{
    if (!settings_faults.new_numbers || what != FileIdInfo) return GetFileInformationByHandleEx(h, what, out, size);
    SetLastError(ERROR_INVALID_PARAMETER);
    return FALSE;
}
#  define GetFileInformationByHandleEx(h, what, out, size) faulty_info_ex_(h, what, out, size)
#else
static int faulty_move_(const char *from, const char *to)
{
    ++settings_faults.moves;
    return settings_faults.no_moves ? EIO : lnv_os_rename_new_(from, to);
}
#  define lnv_os_rename_new_ faulty_move_

static int faulty_open_posix_(const char *path, int flags)
{
    ++settings_faults.opens;
    if ((flags & (O_NONBLOCK | O_NOCTTY)) != (O_NONBLOCK | O_NOCTTY)) {
        ++settings_faults.open_missing_flags;
    }
    if (settings_faults.before_open != NULL) {
        settings_faults.before_open(path, settings_faults.opens);
    }
    return open(path, flags);
}
#  define open(path, flags) faulty_open_posix_(path, flags)

static ssize_t faulty_read_posix_(int fd, void *buf, size_t len)
{
    ssize_t n = read(fd, buf, len);
    if (n > 0) settings_faults.bytes_read += (size_t)n;
    return n;
}
#  define read(fd, buf, len) faulty_read_posix_(fd, buf, len)

static int faulty_number_(int result, struct stat *out)
{
    if (result == 0 && settings_faults.new_numbers) out->st_ino = (ino_t)++settings_faults.numbers;
    return result;
}
#  define stat(path, out) faulty_number_(stat(path, out), out)
#  define fstat(fd, out) faulty_number_(fstat(fd, out), out)
#endif

#define time(out) faulty_time_(out)
#define lnv_file_save_begin_ faulty_save_begin_
#define lnv_file_save_end_ faulty_last_step_

#include "../../src/core/settings.c"

bool faulty_settings_vp_depth_clamped(void)
{
    StVerProbe_ vp;
    st_vp_init_(&vp);
    vp.bom_active = false;
    vp.depth = UINT32_MAX;
    vp.st = ST_VP_SKIP_VAL_;
    st_vp_feed_(&vp, "[{", 2u);
    if (vp.depth != UINT32_MAX || vp.st != ST_VP_STOP_) return false;
    st_vp_init_(&vp);
    vp.bom_active = false;
    vp.depth = UINT32_MAX;
    vp.st = ST_VP_VAL_START_;
    st_vp_feed_(&vp, "{", 1u);
    return vp.depth == UINT32_MAX && vp.st == ST_VP_STOP_;
}
