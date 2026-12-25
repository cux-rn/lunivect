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
#include <objc/message.h>
#include <objc/runtime.h>
#include <string.h>
#include <sys/stat.h>

LNV_EXTERN_C_BEGIN
void *objc_autoreleasePoolPush(void);       /* what @autoreleasepool compiles to */
void objc_autoreleasePoolPop(void *pool);
LNV_EXTERN_C_END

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
    struct stat st;
    CFErrorRef error = NULL;        /* autoreleased */
    CFURLRef url;
    void *pool;
    LnvResult r = lnv_os_path_(path, os);
    if (r != LNV_OK) return r;
    if (lstat(os, &st) != 0) return lnv_os_result_((uint32_t)errno);
    if (strstr(os, "/.Trash/") != NULL || strstr(os, "/.Trashes/") != NULL || manager == NULL) return LNV_ERR_UNSUPPORTED;
    url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)os, (CFIndex)strlen(os), S_ISDIR(st.st_mode));
    if (url == NULL) return LNV_ERR_OUT_OF_MEMORY;
    pool = objc_autoreleasePoolPush();
    r = ((Move)objc_msgSend)(((Get)objc_msgSend)(manager, sel_registerName("defaultManager")), sel_registerName("trashItemAtURL:resultingItemURL:error:"), url, NULL,
                             &error) != NO ? LNV_OK : trash_result_(error);
    objc_autoreleasePoolPop(pool);
    CFRelease(url);
    return r;
}
