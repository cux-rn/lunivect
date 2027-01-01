/*
 * Lunivect Platform - the trash of macOS: -[NSFileManager trashItemAtURL:resultingItemURL:error:] (RFC-0039 section 8.2).
 * SPDX-License-Identifier: MIT
 *
 * C, with the functions of the Objective-C runtime, so that the module needs no compiler for Objective-C without SDL.
 */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#  define _DARWIN_C_SOURCE 1
#endif
#include "../core/os_path.h"
#include "folders_internal.h"

#include <CoreFoundation/CoreFoundation.h>
#include <errno.h>
#include <limits.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/param.h>
#include <sys/stat.h>
#include <unistd.h>

LNV_EXTERN_C_BEGIN
void *objc_autoreleasePoolPush(void);       /* what @autoreleasepool compiles to */
void objc_autoreleasePoolPop(void *pool);
LNV_EXTERN_C_END

typedef struct TrashDirId_ {
    dev_t dev;
    ino_t ino;
} TrashDirId_;

static void trash_add_dir_id_(TrashDirId_ *ids, size_t *count, size_t cap, const char *dir_path)
{
    struct stat st;
    size_t i;
    if (*count >= cap || dir_path == NULL || dir_path[0] == '\0') return;
    if (stat(dir_path, &st) != 0 || !S_ISDIR(st.st_mode)) return;
    for (i = 0u; i < *count; ++i) {
        if (ids[i].dev == st.st_dev && ids[i].ino == st.st_ino) return;
    }
    ids[*count].dev = st.st_dev;
    ids[*count].ino = st.st_ino;
    ++(*count);
}

static bool trash_id_matches_(const TrashDirId_ *ids, size_t count, dev_t dev, ino_t ino)
{
    size_t i;
    for (i = 0u; i < count; ++i) {
        if (ids[i].dev == dev && ids[i].ino == ino) return true;
    }
    return false;
}

/* Check device+inode against the actual Trash directories rather than matching "/.Trash/" substrings (KI-1239). */
static bool trash_is_in_trash_(const struct stat *item_st, const char *parent_real,
                               const TrashDirId_ *ids, size_t count)
{
    char walk[PATH_MAX];
    size_t len;
    if (count == 0u) return false;
    if (S_ISDIR(item_st->st_mode) && trash_id_matches_(ids, count, item_st->st_dev, item_st->st_ino)) {
        return true;
    }
    len = strlen(parent_real);
    if (len == 0u || len >= sizeof(walk)) return false;
    memcpy(walk, parent_real, len + 1u);
    for (;;) {
        struct stat cur;
        char *sep;
        if (stat(walk, &cur) == 0 && trash_id_matches_(ids, count, cur.st_dev, cur.st_ino)) {
            return true;
        }
        if (walk[0] == '/' && walk[1] == '\0') break;
        sep = strrchr(walk, '/');
        if (sep == NULL) break;
        if (sep == walk) walk[1] = '\0';
        else *sep = '\0';
    }
    return false;
}

static void trash_collect_known_dirs_(id fm, CFURLRef item_url, const char *parent_real,
                                      TrashDirId_ *ids, size_t *count, size_t cap)
{
    typedef CFURLRef (*TrashUrl)(id, SEL, unsigned long, unsigned long, CFURLRef, BOOL, CFErrorRef *);
    char buf[PATH_MAX];
    const char *home = getenv("HOME");
    struct passwd pw;
    struct passwd *pw_res = NULL;
    char pwbuf[1024];
    struct statfs sfs;

    /* Ask Foundation for the real Trash directory of `item_url`'s volume (NSTrashDirectory=102, NSUserDomainMask=1). */
    if (fm != NULL && item_url != NULL) {
        const CFURLRef turl = ((TrashUrl)objc_msgSend)(
            fm, sel_registerName("URLForDirectory:inDomain:appropriateForURL:create:error:"),
            102ul, 1ul, item_url, NO, NULL);
        if (turl != NULL &&
            CFURLGetFileSystemRepresentation(turl, true, (UInt8 *)buf, (CFIndex)sizeof(buf))) {
            trash_add_dir_id_(ids, count, cap, buf);
        }
    }
    if (getpwuid_r(getuid(), &pw, pwbuf, sizeof(pwbuf), &pw_res) == 0 && pw_res != NULL &&
        pw_res->pw_dir != NULL && pw_res->pw_dir[0] == '/') {
        const int wn = snprintf(buf, sizeof(buf), "%s/.Trash", pw_res->pw_dir);
        if (wn > 0 && (size_t)wn < sizeof(buf)) {
            trash_add_dir_id_(ids, count, cap, buf);
        }
    }
    if (home != NULL && home[0] == '/') {
        const int wn = snprintf(buf, sizeof(buf), "%s/.Trash", home);
        if (wn > 0 && (size_t)wn < sizeof(buf)) {
            trash_add_dir_id_(ids, count, cap, buf);
        }
    }
    if (statfs(parent_real, &sfs) == 0 && sfs.f_mntonname[0] == '/') {
        const char *mnt = (sfs.f_mntonname[1] == '\0') ? "" : sfs.f_mntonname;
        int wn = snprintf(buf, sizeof(buf), "%s/.Trashes", mnt);
        if (wn > 0 && (size_t)wn < sizeof(buf)) {
            trash_add_dir_id_(ids, count, cap, buf);
        }
        wn = snprintf(buf, sizeof(buf), "%s/.Trashes/%lu", mnt, (unsigned long)geteuid());
        if (wn > 0 && (size_t)wn < sizeof(buf)) {
            trash_add_dir_id_(ids, count, cap, buf);
        }
    }
}

static LnvResult trash_result_(CFErrorRef error)
{
    /* FoundationErrors.h: NSFileNoSuchFileError and so on. */
    static const struct { CFIndex code; LnvResult result; } rows[] = {
        {3328, LNV_ERR_UNSUPPORTED},  {4, LNV_ERR_NOT_FOUND},       {260, LNV_ERR_NOT_FOUND}, {257, LNV_ERR_ACCESS_DENIED},
        {513, LNV_ERR_ACCESS_DENIED}, {642, LNV_ERR_ACCESS_DENIED}, {255, LNV_ERR_BUSY},      {640, LNV_ERR_NO_SPACE}};
    LnvResult r = LNV_ERR_IO;
    CFDictionaryRef info;
    size_t i;
    if (error == NULL) return LNV_ERR_IO;
    if (CFEqual(CFErrorGetDomain(error), kCFErrorDomainPOSIX)) return lnv_os_result_((uint32_t)CFErrorGetCode(error));
    if (!CFEqual(CFErrorGetDomain(error), CFSTR("NSCocoaErrorDomain"))) return LNV_ERR_IO;
    for (i = 0u; i < LNV_ARRAY_COUNT(rows); ++i) {
        if (rows[i].code == CFErrorGetCode(error)) return rows[i].result;
    }
    info = CFErrorCopyUserInfo(error);
    if (info != NULL) {
        const CFErrorRef cause = (CFErrorRef)(uintptr_t)CFDictionaryGetValue(info, kCFErrorUnderlyingErrorKey);
        if (cause != NULL && CFGetTypeID(cause) == CFErrorGetTypeID() && CFEqual(CFErrorGetDomain(cause), kCFErrorDomainPOSIX)) {
            r = lnv_os_result_((uint32_t)CFErrorGetCode(cause));
        }
        CFRelease(info);
    }
    return r;
}

LnvResult lnv_trash_(const char *path)
{
    typedef id (*Get)(Class, SEL);
    typedef BOOL (*Move)(id, SEL, CFURLRef, CFURLRef *, CFErrorRef *);
    const Class manager = objc_getClass("NSFileManager");
    char os[LNV_OS_PATH_CHARS_];
    char parent_buf[LNV_OS_PATH_CHARS_];
    char parent_real[PATH_MAX];
    char canonical[LNV_OS_PATH_CHARS_];
    const char *slash, *leaf;
    size_t plen, llen;
    struct stat st;
    CFErrorRef error = NULL;        /* autoreleased */
    CFURLRef url;
    void *pool;
    LnvResult r = lnv_os_path_(path, os);
    if (r != LNV_OK) return r;
    if (manager == NULL) return LNV_ERR_UNSUPPORTED;

    /* Canonicalize the parent directory while keeping the leaf unresolved so symlinks themselves are trashed. */
    slash = strrchr(os, '/');
    if (slash == NULL) {
        parent_buf[0] = '.';
        parent_buf[1] = '\0';
        leaf = os;
    } else if (slash == os) {
        parent_buf[0] = '/';
        parent_buf[1] = '\0';
        leaf = slash + 1;
    } else {
        size_t pbytes = (size_t)(slash - os);
        memcpy(parent_buf, os, pbytes);
        parent_buf[pbytes] = '\0';
        leaf = slash + 1;
    }
    if (realpath(parent_buf, parent_real) == NULL) return lnv_os_result_((uint32_t)errno);
    plen = (parent_real[0] == '/' && parent_real[1] == '\0') ? 0u : strlen(parent_real);
    llen = strlen(leaf);
    if (plen + 1u + llen >= sizeof(canonical)) return LNV_ERR_LIMIT_EXCEEDED;
    if (plen > 0u) memcpy(canonical, parent_real, plen);
    canonical[plen] = '/';
    memcpy(canonical + plen + 1u, leaf, llen + 1u);

    if (lstat(canonical, &st) != 0) return lnv_os_result_((uint32_t)errno);
    url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)canonical, (CFIndex)strlen(canonical), S_ISDIR(st.st_mode));
    if (url == NULL) return LNV_ERR_OUT_OF_MEMORY;
    pool = objc_autoreleasePoolPush();
    {
        const id fm = ((Get)objc_msgSend)(manager, sel_registerName("defaultManager"));
        TrashDirId_ trash_ids[6];
        size_t trash_count = 0u;
        trash_collect_known_dirs_(fm, url, parent_real, trash_ids, &trash_count, LNV_ARRAY_COUNT(trash_ids));
        if (trash_is_in_trash_(&st, parent_real, trash_ids, trash_count)) {
            r = LNV_ERR_UNSUPPORTED;
        } else {
            r = ((Move)objc_msgSend)(fm, sel_registerName("trashItemAtURL:resultingItemURL:error:"), url, NULL,
                                     &error) != NO ? LNV_OK : trash_result_(error);
        }
    }
    objc_autoreleasePoolPop(pool);
    CFRelease(url);
    return r;
}
