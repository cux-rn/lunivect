/*
 * Lunivect Platform - well-known folders (RFC-0039 section 8.1).
 * SPDX-License-Identifier: MIT
 */
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_XOPEN_SOURCE)
#  define _XOPEN_SOURCE 700
#elif defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#  define _DARWIN_C_SOURCE 1
#endif
#include "../core/os_path.h"
#include "folders_internal.h"
#include "platform_internal.h"

#include "lunivect/core/file_path.h"
#include "lunivect/core/fs.h"
#include "lunivect/core/memory.h"
#include "lunivect/platform_android.h"

#include <stdlib.h>
#include <string.h>

#if defined(LNV_PLATFORM_WINDOWS)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <objbase.h>
#  include <shlobj.h>
#else
#  include <unistd.h>
#endif
#if defined(LNV_PLATFORM_APPLE)
#  include <limits.h>
#  include <mach-o/dyld.h>
#  include <sysdir.h>
#endif

/* folder_find_ writes where the folder is: absolute, but in any spelling; for CONFIG, DATA and CACHE the one that the folder of the
 * application goes into. */

#if defined(LNV_PLATFORM_WINDOWS)

/* KNOWNFOLDERID (KnownFolders.h), so that uuid.lib is not needed. */
static const GUID folder_ids_[] = {
    {0x3EB685DB, 0x65F9, 0x4CF6, {0xA0, 0x3A, 0xE3, 0xEF, 0x65, 0x72, 0x9F, 0x3D}},     /* RoamingAppData */
    {0xF1B32785, 0x6FBA, 0x4FCF, {0x9D, 0x55, 0x7B, 0x8E, 0x7F, 0x15, 0x70, 0x91}},     /* LocalAppData */
    {0xF1B32785, 0x6FBA, 0x4FCF, {0x9D, 0x55, 0x7B, 0x8E, 0x7F, 0x15, 0x70, 0x91}},
    {0, 0, 0, {0}},                                                                     /* TEMP */
    {0x5E6C858F, 0x0E22, 0x4760, {0x9A, 0xFE, 0xEA, 0x33, 0x17, 0xB6, 0x71, 0x73}},     /* Profile */
    {0xB4BFCC3A, 0xDB2C, 0x424C, {0xB0, 0x29, 0x7F, 0xE9, 0x9A, 0x87, 0xC6, 0x41}},     /* Desktop */
    {0xFDD39AD0, 0x238F, 0x46AF, {0xAD, 0xB4, 0x6C, 0x85, 0x48, 0x03, 0x69, 0xC7}},     /* Documents */
    {0x374DE290, 0x123F, 0x4565, {0x91, 0x64, 0x39, 0xC4, 0x92, 0x5E, 0x46, 0x7B}},     /* Downloads */
    {0x4BD8D571, 0x6D19, 0x48D3, {0xBE, 0x97, 0x42, 0x22, 0x20, 0x08, 0x0E, 0x43}},     /* Music */
    {0x33E28130, 0x4E1E, 0x4676, {0x83, 0x5A, 0x98, 0x39, 0x5C, 0x3B, 0xC3, 0xBB}},     /* Pictures */
    {0x18989B1D, 0x99B5, 0x455B, {0x84, 0x1C, 0xAB, 0x7C, 0x74, 0xE4, 0xDD, 0xFC}}      /* Videos */
};

typedef DWORD(WINAPI *FolderTempFn_)(DWORD, LPWSTR);

static LnvResult folder_add_wide_(LnvStrBuf *out, const wchar_t *text, size_t units)
{
    char utf8[LNV_FS_MAX_PATH_BYTES + 1u];
    size_t n = 0u;
    const LnvResult r = lnv_utf16_to_utf8((const uint16_t *)text, units, utf8, sizeof(utf8), &n);
    return r == LNV_OK ? lnv_strbuf_append(out, lnv_str_make(utf8, n)) : r;
}

static LnvResult folder_find_(LnvPlatform *platform, LnvFolder folder, LnvStrBuf *out)
{
    LnvResult r;
    LNV_UNUSED(platform);
    if (folder == LNV_FOLDER_TEMP || folder == LNV_FOLDER_PROGRAM) {
        wchar_t text[LNV_OS_PATH_CHARS_];
        DWORD n;
        if (folder == LNV_FOLDER_TEMP) {
            /* Windows 11. Another folder for services than GetTempPathW, one that other users cannot write to. */
            const FolderTempFn_ get = (FolderTempFn_)(void *)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetTempPath2W");
            n = get != NULL ? get(LNV_OS_PATH_CHARS_, text) : GetTempPathW(LNV_OS_PATH_CHARS_, text);
        } else {
            n = GetModuleFileNameW(NULL, text, LNV_OS_PATH_CHARS_);
        }
        if (n == 0u) return LNV_ERR_IO;
        if (n >= LNV_OS_PATH_CHARS_) return LNV_ERR_LIMIT_EXCEEDED;
        r = folder_add_wide_(out, text, n);
        return r == LNV_OK && folder == LNV_FOLDER_PROGRAM ? lnv_strbuf_append_cstr(out, "/..") : r;
    } else {
        wchar_t *text = NULL;
        const HRESULT hr = SHGetKnownFolderPath(LNV_COM_ID_(folder_ids_[folder - 1u]), KF_FLAG_DONT_VERIFY, NULL, &text);
        r = hr == E_OUTOFMEMORY ? LNV_ERR_OUT_OF_MEMORY : LNV_ERR_NOT_FOUND;
        if (SUCCEEDED(hr)) r = folder_add_wide_(out, text, wcslen(text));
        CoTaskMemFree(text);        /* also after a failure */
        return r;
    }
}

#elif defined(LNV_PLATFORM_ANDROID)

static LnvResult folder_find_(LnvPlatform *platform, LnvFolder folder, LnvStrBuf *out)
{
    char text[LNV_FS_MAX_PATH_BYTES + 1u];
    LnvResult r;
    if (folder > LNV_FOLDER_TEMP) return LNV_ERR_UNSUPPORTED;
    if (platform == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (folder >= LNV_FOLDER_CACHE) return lnv_android_cache_dir_(platform, out);
    r = lnv_platform_android_app_data_dir(platform, text, sizeof(text), NULL);
    return r == LNV_OK ? lnv_strbuf_append_cstr(out, text) : r;
}

#elif defined(LNV_PLATFORM_LINUX) || defined(LNV_PLATFORM_APPLE)

/* The variable if it is an absolute path: the XDG specification wants others to be ignored. Otherwise "". */
static LnvStr folder_variable_(const char *name)
{
    const char *const value = getenv(name);
    return lnv_str_from_cstr(value != NULL && value[0] == '/' ? value : "");
}

/* `behind` in the home of the user. */
static LnvResult folder_in_home_(const char *behind, LnvStrBuf *out)
{
    const LnvStr home = folder_variable_("HOME");
    const LnvResult r = home.len > 0u ? lnv_strbuf_append(out, home) : LNV_ERR_NOT_FOUND;
    return r == LNV_OK ? lnv_strbuf_append_cstr(out, behind) : r;
}

#  if defined(LNV_PLATFORM_LINUX)

static size_t folder_skip_blanks_(LnvStr line, size_t at)
{
    while (at < line.len && (line.ptr[at] == ' ' || line.ptr[at] == '\t')) ++at;
    return at;
}

/* Is `text` in the line at *at? Then goes on behind it. */
static bool folder_takes_(LnvStr line, size_t *at, const char *text)
{
    const size_t n = strlen(text);
    if (line.len - *at < n || memcmp(line.ptr + *at, text, n) != 0) return false;
    *at += n;
    return true;
}

LnvResult lnv_user_dir_(LnvStr text, const char *name, LnvStr home, LnvStrBuf *out)
{
    LnvResult r = LNV_OK;
    bool found = false;
    size_t len;
    lnv_strbuf_clear(out);
    while (text.len > 0u && r == LNV_OK) {
        const char *const end = (const char *)memchr(text.ptr, '\n', text.len);
        const LnvStr line = lnv_str_make(text.ptr, end != NULL ? (size_t)(end - text.ptr) : text.len);
        size_t at = folder_skip_blanks_(line, 0u);
        const size_t next = line.len + (end != NULL ? 1u : 0u);
        size_t scan;
        bool in_home = false, home_only = false;
        text = lnv_str_make(text.ptr + next, text.len - next);
        if (!folder_takes_(line, &at, "XDG_") || !folder_takes_(line, &at, name) || !folder_takes_(line, &at, "_DIR")) continue;
        at = folder_skip_blanks_(line, at);
        if (!folder_takes_(line, &at, "=")) continue;
        at = folder_skip_blanks_(line, at);
        if (!folder_takes_(line, &at, "\"")) continue;
        if (folder_takes_(line, &at, "$HOME")) {
            if (at < line.len && line.ptr[at] == '/') {
                in_home = true;
                ++at;
            } else if (at < line.len && line.ptr[at] == '"') {
                in_home = true;
                home_only = true;
            } else {
                continue;
            }
        } else if (at == line.len || line.ptr[at] != '/') {
            continue;
        }
        /* Require a closing quote before discarding an earlier valid line. */
        scan = at;
        while (scan < line.len && line.ptr[scan] != '"') {
            if (line.ptr[scan] == '\\') {
                if (scan + 1u >= line.len) {
                    scan = line.len;
                    break;
                }
                scan += 2u;
            } else {
                ++scan;
            }
        }
        if (scan >= line.len) continue;
        lnv_strbuf_clear(out);
        if (in_home) r = lnv_strbuf_append(out, home);
        if (in_home && !home_only && r == LNV_OK) r = lnv_strbuf_append_char(out, '/');
        for (; r == LNV_OK && at < scan; ++at) {
            if (line.ptr[at] == '\\' && at + 1u < scan) ++at;
            r = lnv_strbuf_append_char(out, line.ptr[at]);
        }
        if (r == LNV_OK) found = true;
    }
    if (r == LNV_OK && !found) return LNV_ERR_NOT_FOUND;
    for (len = out->len; len > 0u && lnv_strbuf_cstr(out)[len - 1u] == '/'; --len) {}
    while (home.len > 0u && home.ptr[home.len - 1u] == '/') --home.len;
    if (r != LNV_OK || (len == home.len && memcmp(lnv_strbuf_cstr(out), home.ptr, len) == 0)) lnv_strbuf_clear(out);
    return r;
}

static LnvResult folder_of_user_(LnvFolder folder, LnvStrBuf *out)
{
    static const char names[][10] = {"DESKTOP", "DOCUMENTS", "DOWNLOAD", "MUSIC", "PICTURES", "VIDEOS"};
    const LnvStr home = folder_variable_("HOME"), config = folder_variable_("XDG_CONFIG_HOME");
    void *data = NULL;
    size_t size = 0u;
    LnvResult r;
    if (home.len == 0u) return LNV_ERR_NOT_FOUND;
    r = config.len > 0u ? lnv_strbuf_append(out, config) : folder_in_home_("/.config", out);
    if (r == LNV_OK) r = lnv_strbuf_append_cstr(out, "/user-dirs.dirs");
    if (r != LNV_OK) return r;
    r = lnv_fs_read_all(lnv_native_file_system(), lnv_strbuf_cstr(out), out->allocator, LNV_USER_DIRS_MAX_BYTES_, &data, &size);
    if (r == LNV_ERR_OUT_OF_MEMORY) return r;
    if (r == LNV_OK) {
        const LnvStr text = lnv_str_make((const char *)data, size);
        r = lnv_user_dir_(text, names[folder - LNV_FOLDER_DESKTOP], home, out);
        lnv_free(out->allocator, data, size + 1u, 1u);
        if (r != LNV_ERR_NOT_FOUND) return r == LNV_OK && out->len == 0u ? LNV_ERR_NOT_FOUND : r;
    }
    lnv_strbuf_clear(out);
    return folder == LNV_FOLDER_DESKTOP ? folder_in_home_("/Desktop", out) : LNV_ERR_NOT_FOUND;
}

static LnvResult folder_find_(LnvPlatform *platform, LnvFolder folder, LnvStrBuf *out)
{
    static const char *const rows[4][2] = {
        {"XDG_CONFIG_HOME", "/.config"}, {"XDG_DATA_HOME", "/.local/share"}, {"XDG_CACHE_HOME", "/.cache"}, {"TMPDIR", "/tmp"}};
    LNV_UNUSED(platform);
    if (folder <= LNV_FOLDER_TEMP) {
        const LnvStr value = folder_variable_(rows[folder - 1u][0]);
        if (value.len > 0u) return lnv_strbuf_append(out, value);
        return folder == LNV_FOLDER_TEMP ? lnv_strbuf_append_cstr(out, rows[3][1]) : folder_in_home_(rows[folder - 1u][1], out);
    }
    if (folder == LNV_FOLDER_HOME) return folder_in_home_("", out);
    if (folder == LNV_FOLDER_PROGRAM) {
        char text[LNV_FS_MAX_PATH_BYTES + 2u];
        const ssize_t n = readlink("/proc/self/exe", text, sizeof(text));
        LnvResult r;
        if (n <= 0) return LNV_ERR_IO;
        if ((size_t)n == sizeof(text)) return LNV_ERR_LIMIT_EXCEEDED;
        r = lnv_strbuf_append(out, lnv_str_make(text, (size_t)n));      /* " (deleted)" at the end does not matter */
        return r == LNV_OK ? lnv_strbuf_append_cstr(out, "/..") : r;
    }
    return folder_of_user_(folder, out);
}

#  else

static LnvResult folder_find_(LnvPlatform *platform, LnvFolder folder, LnvStrBuf *out)
{
    static const sysdir_search_path_directory_t ids[] = {
        SYSDIR_DIRECTORY_APPLICATION_SUPPORT, SYSDIR_DIRECTORY_APPLICATION_SUPPORT, SYSDIR_DIRECTORY_CACHES, SYSDIR_DIRECTORY_CACHES,
        SYSDIR_DIRECTORY_CACHES, SYSDIR_DIRECTORY_DESKTOP, SYSDIR_DIRECTORY_DOCUMENT, SYSDIR_DIRECTORY_DOWNLOADS,
        SYSDIR_DIRECTORY_MUSIC, SYSDIR_DIRECTORY_PICTURES, SYSDIR_DIRECTORY_MOVIES};
    char text[PATH_MAX], real[PATH_MAX];
    sysdir_search_path_enumeration_state state;
    LNV_UNUSED(platform);
#    if defined(LNV_PLATFORM_IOS)
    /* The folders of an application are all in its container; it has none of the other ones of a user. */
    if (folder == LNV_FOLDER_DESKTOP || (folder >= LNV_FOLDER_DOWNLOADS && folder <= LNV_FOLDER_VIDEOS)) return LNV_ERR_UNSUPPORTED;
    if (folder == LNV_FOLDER_TEMP) {
        const LnvStr value = folder_variable_("TMPDIR");
        return value.len > 0u ? lnv_strbuf_append(out, value) : folder_in_home_("/tmp", out);
    }
#    endif
    if (folder == LNV_FOLDER_TEMP) {
        const size_t n = confstr(_CS_DARWIN_USER_TEMP_DIR, text, sizeof(text));
        return n == 0u ? LNV_ERR_IO : n > sizeof(text) ? LNV_ERR_LIMIT_EXCEEDED : lnv_strbuf_append_cstr(out, text);
    }
    if (folder == LNV_FOLDER_HOME) return folder_in_home_("", out);
    if (folder == LNV_FOLDER_PROGRAM) {
        static const char in_bundle[] = ".app/Contents/MacOS/";
        const size_t n = sizeof(in_bundle) - 1u;
        uint32_t size = (uint32_t)sizeof(text);
        size_t len;
        LnvResult r;
        if (_NSGetExecutablePath(text, &size) != 0) return LNV_ERR_LIMIT_EXCEEDED;
        if (realpath(text, real) == NULL) return LNV_ERR_IO;            /* it can be a link, and have ".." in it */
        len = (size_t)(strrchr(real, '/') - real) + 1u;
        r = lnv_strbuf_append(out, lnv_str_make(real, len));
        return r == LNV_OK && len > n && memcmp(real + len - n, in_bundle, n) == 0 ? lnv_strbuf_append_cstr(out, "../Resources") : r;
    }
    state = sysdir_start_search_path_enumeration(ids[folder - 1u], SYSDIR_DOMAIN_MASK_USER);
    if (sysdir_get_next_search_path_enumeration(state, text) == 0) return LNV_ERR_NOT_FOUND;
    return text[0] == '~' ? folder_in_home_(text + 1, out) : lnv_strbuf_append_cstr(out, text);
}

#  endif

#else

static LnvResult folder_find_(LnvPlatform *platform, LnvFolder folder, LnvStrBuf *out)
{
    LNV_UNUSED(platform);
    LNV_UNUSED(folder);
    LNV_UNUSED(out);
    return LNV_ERR_UNSUPPORTED;
}

#endif

/* What works as a name on every system. */
static bool folder_is_name_(const char *app_id)
{
    size_t len = 0u;
    return lnv_platform_is_app_id_(app_id, &len) && app_id[len - 1u] != '.' && !lnv_fs_is_device_name_(app_id, len);
}

LnvResult lnv_folder_path(LnvPlatform *platform, LnvFolder folder, const char *app_id, LnvStrBuf *out)
{
    char text[LNV_FS_MAX_PATH_BYTES + 1u];
    LnvResult r;
    LNV_VERIFY_ARG(out != NULL);
    lnv_strbuf_clear(out);
    if (folder == 0u || folder > LNV_FOLDER_PROGRAM || (folder <= LNV_FOLDER_CACHE && !folder_is_name_(app_id))) return LNV_ERR_INVALID_ARGUMENT;
    r = folder_find_(platform, folder, out);
#if !defined(LNV_PLATFORM_ANDROID)
    if (folder <= LNV_FOLDER_CACHE) {
        if (r == LNV_OK) r = lnv_strbuf_append_char(out, '/');
        if (r == LNV_OK) r = lnv_strbuf_append_cstr(out, app_id);
#  if defined(LNV_PLATFORM_WINDOWS)
        if (r == LNV_OK && folder != LNV_FOLDER_CONFIG) r = lnv_strbuf_append_cstr(out, folder == LNV_FOLDER_DATA ? "/data" : "/cache");
#  endif
    }
#endif
    if (r == LNV_OK && out->len > LNV_FS_MAX_PATH_BYTES) r = LNV_ERR_LIMIT_EXCEEDED;
    if (r == LNV_OK) {
        const LnvStr found = lnv_str_make(text, out->len);
        memcpy(text, lnv_strbuf_cstr(out), found.len);
        r = lnv_file_path_normalize(found, out);
        if (r == LNV_ERR_INVALID_ARGUMENT) r = LNV_ERR_INVALID_DATA;
    }
    if (r != LNV_OK) lnv_strbuf_clear(out);
    return r;
}
