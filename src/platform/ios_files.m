/*
 * Files on an iPhone or iPad (T7-IOS-01, RFC-0025 §7): the system's own browser, and what the user has chosen there. The right to a file is
 * in the NSURL object that UIKit has given, not in its text, so the objects stay as long as the platform; a bookmark carries it over to the
 * next run. What is written goes into a file of our own first and takes the place of the user's when it is closed.
 * Manual reference counting (ADR-0012).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"

#if defined(LNV_PLATFORM_HAS_IOS)

#include "../core/os_path.h"
#include "ios_parts.h"

#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define LNV_IOSF_TOKEN_ "lnvb:"                      /* a bookmark in Base64 follows */
#define LNV_IOSF_WAIT_S_ 1.0                         /* the longest that opening a file holds up the main thread */

static NSMutableDictionary *g_iosf_urls_;            /* text -> NSURL; guarded by the class below */
static NSMutableSet *g_iosf_fetched_;                /* the text of what is on its way from the cloud; the same */

/* A file that is being written, until it is closed. */
@interface LnvIosSaved_ : NSObject {
@public
    NSURL *url;
    NSString *temp;
    int fd;                                          /* of `temp`; the caller's */
}
@end

@implementation LnvIosSaved_
- (void)dealloc
{
    if (temp != nil) unlink(temp.fileSystemRepresentation);
    [temp release];
    [url release];
    [super dealloc];
}
@end

/* ---- What the user has chosen ----------------------------------------------------------------- */

static void lnv_iosf_keep_(NSURL *url, NSString *text)
{
    @synchronized([LnvIosSaved_ class]) {
        if (g_iosf_urls_ == nil) g_iosf_urls_ = [[NSMutableDictionary alloc] init];
        g_iosf_urls_[text] = url;
    }
}

void lnv_ios_files_end_(void)
{
    @synchronized([LnvIosSaved_ class]) {
        [g_iosf_urls_ release];
        g_iosf_urls_ = nil;
        [g_iosf_fetched_ release];
        g_iosf_fetched_ = nil;
    }
}

/* ---- What another program opens with this one -------------------------------------------------- */

static NSMutableArray<NSURL *> *g_iosf_opened_;      /* before there is a platform; the main thread's */
static int64_t g_iosf_opened_ns_;

void lnv_ios_files_opened_(LnvPlatform *p, NSArray<NSURL *> *urls, int64_t ns)
{
    const uint32_t n = (uint32_t)urls.count;
    const char **strings;
    uint32_t i = 2u;
    LnvEvent ev;
    if (n == 0u) return;
    if (p == NULL) {
        if (g_iosf_opened_ == nil) g_iosf_opened_ = [[NSMutableArray alloc] init];
        [g_iosf_opened_ addObjectsFromArray:urls];
        g_iosf_opened_ns_ = ns;
        return;
    }
    strings = (const char **)lnv_alloc_array(p->allocator, (size_t)n + 2u, sizeof(*strings), LNV_ALIGNOF(const char *));
    if (strings == NULL) {
        (void)lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "LNV_EVENT_OPEN_FILES: %u files", (unsigned)n);
        return;
    }
    strings[0] = "";                                 /* there is no folder to start from, and no token */
    strings[1] = "";
    @autoreleasepool {
        for (NSURL *url in urls) {
            NSString *text = url.absoluteString;
            if (url.fileURL) lnv_iosf_keep_(url, text);
            strings[i++] = text.UTF8String;
        }
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_OPEN_FILES;
        ev.timestamp_ns = ns;
        ev.u.open_files.count = n;
        (void)lnv_platform_queue_event_(p, &ev, strings, n + 2u);
    }
    lnv_free(p->allocator, (void *)strings, ((size_t)n + 2u) * sizeof(*strings), LNV_ALIGNOF(const char *));
}

void lnv_ios_files_begin_(LnvPlatform *p)
{
    NSArray<NSURL *> *urls = g_iosf_opened_;
    g_iosf_opened_ = nil;
    if (urls != nil) lnv_ios_files_opened_(p, urls, g_iosf_opened_ns_);
    [urls release];
}

static LnvResult lnv_iosf_error_(NSError *error)
{
    NSError *under;
    if (error == nil) return LNV_ERR_IO;
    if ([error.domain isEqualToString:NSCocoaErrorDomain]) {
        switch (error.code) {
        case NSFileNoSuchFileError:
        case NSFileReadNoSuchFileError: return LNV_ERR_NOT_FOUND;
        case NSFileReadNoPermissionError:
        case NSFileWriteNoPermissionError:
        case NSFileWriteVolumeReadOnlyError: return LNV_ERR_ACCESS_DENIED;
        case NSFileWriteOutOfSpaceError: return LNV_ERR_NO_SPACE;
        case NSUserCancelledError: return LNV_ERR_BUSY;                      /* lnv_iosf_coordinate_ gave up */
        default: break;
        }
    }
    if ([error.domain isEqualToString:NSPOSIXErrorDomain]) return lnv_os_result_((uint32_t)error.code);
    under = error.userInfo[NSUnderlyingErrorKey];
    return [under isKindOfClass:[NSError class]] && under != error ? lnv_iosf_error_(under) : LNV_ERR_IO;
}

/* Autoreleased; nil: nothing the user has chosen, and *why. */
static NSURL *lnv_iosf_url_(LnvPlatform *p, const char *uri, const char *fn, bool *stale, LnvResult *why)
{
    const size_t mark = sizeof(LNV_IOSF_TOKEN_) - 1u;
    NSString *text = [NSString stringWithUTF8String:uri];
    NSURL *url = nil;
    NSError *error = nil;
    NSData *data;
    BOOL old = NO;
    *stale = false;
    @synchronized([LnvIosSaved_ class]) {
        url = [[g_iosf_urls_[text] retain] autorelease];
    }
    if (url != nil) return url;
    if (strncmp(uri, LNV_IOSF_TOKEN_, mark) != 0) {
        *why = lnv_platform_fail_(p, LNV_ERR_ACCESS_DENIED, "%s: only what the user has chosen, or lnv_platform_file_persist_uri has made of it", fn);
        return nil;
    }
    data = [[[NSData alloc] initWithBase64EncodedString:[text substringFromIndex:mark] options:0] autorelease];
    if (data.length != 0u) {
        url = [NSURL URLByResolvingBookmarkData:data options:NSURLBookmarkResolutionWithoutUI relativeToURL:nil bookmarkDataIsStale:&old error:&error];
    }
    if (url == nil) {
        *why = data.length == 0u ? LNV_ERR_INVALID_ARGUMENT : lnv_iosf_error_(error);
        if (*why == LNV_ERR_IO && [error.domain isEqualToString:NSCocoaErrorDomain]) *why = LNV_ERR_NOT_FOUND;        /* what a bookmark says of a file that is gone */
        (void)lnv_platform_fail_(p, *why, "%s: the bookmark does not lead to a file (%s %ld)", fn, error != nil ? error.domain.UTF8String : "no text of ours",
                                 (long)error.code);
        return nil;
    }
    *stale = old != NO;
    if (!old) lnv_iosf_keep_(url, text);
    return url;
}

/* ---- The cloud, and others who have the file open --------------------------------------------- */

static bool lnv_iosf_elsewhere_(NSURL *url)
{
    NSString *status = nil;
    struct stat st;
#if defined(SF_DATALESS)
    if (lstat(url.fileSystemRepresentation, &st) == 0 && (st.st_flags & SF_DATALESS) != 0u) return true;
#else
    LNV_UNUSED(st);
#endif
    return [url getResourceValue:&status forKey:NSURLUbiquitousItemDownloadingStatusKey error:NULL] && status != nil &&
           [status isEqualToString:NSURLUbiquitousItemDownloadingStatusNotDownloaded];
}

/* Begins to fetch it, once; the application asks again. */
static void lnv_iosf_fetch_(NSURL *url)
{
    NSString *text = url.absoluteString;
    @synchronized([LnvIosSaved_ class]) {
        if ([g_iosf_fetched_ containsObject:text]) return;
        if (g_iosf_fetched_ == nil) g_iosf_fetched_ = [[NSMutableSet alloc] init];
        [g_iosf_fetched_ addObject:text];
    }
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        @autoreleasepool {
            NSFileCoordinator *c = [[[NSFileCoordinator alloc] initWithFilePresenter:nil] autorelease];
            const BOOL scoped = [url startAccessingSecurityScopedResource];
            [c coordinateReadingItemAtURL:url options:NSFileCoordinatorReadingWithoutChanges error:NULL byAccessor:^(NSURL *now) { LNV_UNUSED(now); }];
            if (scoped) [url stopAccessingSecurityScopedResource];
            @synchronized([LnvIosSaved_ class]) {
                [g_iosf_fetched_ removeObject:text];
            }
        }
    });
}

/* `what` with the file to read, while nobody else writes it. On the main thread not for long: LNV_ERR_BUSY. */
static LnvResult lnv_iosf_read_(NSURL *url, LnvResult (^what)(const char *path))
{
    NSFileCoordinator *c;
    NSError *error = nil;
    __block LnvResult r = LNV_ERR_IO;
    __block bool ran = false;
    if ([NSThread isMainThread]) {
        if (lnv_iosf_elsewhere_(url)) {
            lnv_iosf_fetch_(url);
            return LNV_ERR_BUSY;
        }
    }
    c = [[[NSFileCoordinator alloc] initWithFilePresenter:nil] autorelease];
    if ([NSThread isMainThread]) {
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(LNV_IOSF_WAIT_S_ * 1e9)), dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            [c cancel];                              /* nothing if it is over */
        });
    }
    [c coordinateReadingItemAtURL:url options:NSFileCoordinatorReadingWithoutChanges error:&error byAccessor:^(NSURL *now) {
        ran = true;
        r = what(now.fileSystemRepresentation);
    }];
    return ran ? r : lnv_iosf_error_(error);
}

/* ---- Reading and writing ---------------------------------------------------------------------- */

static LnvResult lnv_iosf_open_(const char *path, int how, int *out)
{
    struct stat st;
    int fd;
    do {
        fd = open(path, how | O_CLOEXEC, 0600);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) return errno == EISDIR ? LNV_ERR_ACCESS_DENIED : lnv_os_result_((uint32_t)errno);
    if (fstat(fd, &st) != 0 || S_ISDIR(st.st_mode)) {
        close(fd);
        return LNV_ERR_ACCESS_DENIED;
    }
    *out = fd;
    return LNV_OK;
}

/* All of `from`, whatever its position, to the beginning of `to`; what was longer there goes. */
static LnvResult lnv_iosf_copy_(int from, int to)
{
    uint8_t buf[65536];
    struct stat a, b;
    off_t at = 0;
    if (fstat(from, &a) != 0 || fstat(to, &b) != 0) return LNV_ERR_IO;
    if (a.st_size > b.st_size) {                     /* no room: say so while the old text is still there */
        fstore_t more = {F_ALLOCATEALL, F_PEOFPOSMODE, 0, 0, 0};
        more.fst_length = a.st_size - b.st_size;
        if (fcntl(to, F_PREALLOCATE, &more) != 0 && errno == ENOSPC) return LNV_ERR_NO_SPACE;
    }
    for (;;) {
        ssize_t n = pread(from, buf, sizeof(buf), at);
        ssize_t done = 0;
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return LNV_ERR_IO;
        if (n == 0) break;
        while (done < n) {
            const ssize_t w = pwrite(to, buf + done, (size_t)(n - done), at + done);
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) return w < 0 && errno == ENOSPC ? LNV_ERR_NO_SPACE : LNV_ERR_IO;
            done += w;
        }
        at += n;
    }
    return ftruncate(to, at) == 0 && fsync(to) == 0 ? LNV_OK : LNV_ERR_IO;
}

/* All of `from` to the file at `path`, which is made if there is none. */
static LnvResult lnv_iosf_copy_to_(int from, const char *path, int how)
{
    int to = -1;
    LnvResult r = lnv_iosf_open_(path, O_WRONLY | O_CREAT | how, &to);
    if (r != LNV_OK) return r;
    r = lnv_iosf_copy_(from, to);
    if (close(to) != 0 && errno != EINTR && r == LNV_OK) r = LNV_ERR_IO;
    return r;
}

/* One file on its way into the user's: the steps of lnv_mobile_save_. */
typedef struct LnvIosfPut_ {
    NSURL *to;
    int from;                                        /* the new text */
    char aside[1024];                                /* the old text while we write over it; "": there was none */
} LnvIosfPut_;

static LnvResult lnv_iosf_replace_(void *user)
{
    const LnvIosfPut_ *put = (const LnvIosfPut_ *)user;
    NSFileManager *files = [NSFileManager defaultManager];
    NSError *error = nil;
    NSURL *folder = [files URLForDirectory:NSItemReplacementDirectory inDomain:NSUserDomainMask appropriateForURL:put->to create:YES error:&error];
    NSURL *fresh, *astray = nil;
    struct stat st;
    LnvResult r;
    if (folder == nil) return lnv_iosf_error_(error);
    fresh = [folder URLByAppendingPathComponent:put->to.lastPathComponent];
    r = lnv_iosf_copy_to_(put->from, fresh.fileSystemRepresentation, O_EXCL);
    if (r == LNV_OK) {
        const BOOL done = lstat(put->to.fileSystemRepresentation, &st) == 0
            ? [files replaceItemAtURL:put->to withItemAtURL:fresh backupItemName:nil options:0 resultingItemURL:NULL error:&error]
            : [files moveItemAtURL:fresh toURL:put->to error:&error];
        if (!done) {
            r = lnv_iosf_error_(error);
            /* It can stop when the old file has already been moved out of the way: that is all there is of it. The documentation of
             * NSFileManager names the key, the headers have no constant for it. */
            astray = [error.userInfo objectForKey:@"NSFileOriginalItemLocationKey"];
            if (astray != nil && lstat(put->to.fileSystemRepresentation, &st) != 0) (void)[files moveItemAtURL:astray toURL:put->to error:NULL];
        }
    }
    if (astray != nil && lstat(put->to.fileSystemRepresentation, &st) != 0) {
        NSLog(@"Lunivect: a file could not be replaced, and its old text is in %@", astray.path);
        return r;
    }
    (void)[files removeItemAtURL:folder error:NULL];
    return r;
}

static LnvResult lnv_iosf_keep_old_(void *user)
{
    LnvIosfPut_ *put = (LnvIosfPut_ *)user;
    NSString *aside = [NSTemporaryDirectory() stringByAppendingPathComponent:[@"lnv-old-" stringByAppendingString:[NSUUID UUID].UUIDString]];
    int from = -1;
    LnvResult r = lnv_iosf_open_(put->to.fileSystemRepresentation, O_RDONLY, &from);
    if (r == LNV_ERR_NOT_FOUND) return LNV_OK;
    if (r != LNV_OK) return r;
    if (![aside getFileSystemRepresentation:put->aside maxLength:sizeof(put->aside)]) {
        put->aside[0] = '\0';
        r = LNV_ERR_LIMIT_EXCEEDED;
    } else {
        r = lnv_iosf_copy_to_(from, put->aside, O_EXCL);
    }
    close(from);
    return r;
}

static LnvResult lnv_iosf_write_(void *user)
{
    const LnvIosfPut_ *put = (const LnvIosfPut_ *)user;
    return lnv_iosf_copy_to_(put->from, put->to.fileSystemRepresentation, 0);
}

static LnvResult lnv_iosf_restore_(void *user)
{
    LnvIosfPut_ *put = (LnvIosfPut_ *)user;
    const char *path = put->to.fileSystemRepresentation;
    int from = -1;
    LnvResult r;
    if (put->aside[0] == '\0') return unlink(path) == 0 || errno == ENOENT ? LNV_OK : LNV_ERR_IO;
    r = lnv_iosf_open_(put->aside, O_RDONLY, &from);
    if (r == LNV_OK) {
        r = lnv_iosf_copy_to_(from, path, 0);
        close(from);
    }
    if (r != LNV_OK) {                               /* what is left of the old text stays where it is */
        NSLog(@"Lunivect: a file could not be saved, and its old text is in %s", put->aside);
        put->aside[0] = '\0';
    }
    return r;
}

LnvResult lnv_ios_files_save_(NSURL *url, int from, const LnvMobileSave_ *steps)
{
    static const LnvMobileSave_ K = {lnv_iosf_replace_, lnv_iosf_keep_old_, lnv_iosf_write_, lnv_iosf_restore_};
    __block LnvMobileSave_ all = K;
    __block LnvResult r = LNV_ERR_IO;
    if (steps != NULL && steps->replace != NULL) all.replace = steps->replace;
    if (steps != NULL && steps->write != NULL) all.write = steps->write;
    @autoreleasepool {
        NSFileCoordinator *c = [[[NSFileCoordinator alloc] initWithFilePresenter:nil] autorelease];
        const BOOL scoped = [url startAccessingSecurityScopedResource];
        NSError *error = nil;
        __block bool ran = false;
        [c coordinateWritingItemAtURL:url options:NSFileCoordinatorWritingForReplacing error:&error byAccessor:^(NSURL *now) {
            LnvIosfPut_ put;
            memset(&put, 0, sizeof(put));
            put.to = now;
            put.from = from;
            ran = true;
            r = lnv_mobile_save_(&all, &put);
            if (put.aside[0] != '\0') unlink(put.aside);
        }];
        if (!ran) r = lnv_iosf_error_(error);
        if (scoped) [url stopAccessingSecurityScopedResource];
    }
    return r;
}

/* Closing: from any thread, and the platform can be gone. Programs like to save just as they go to the background, where the system would
 * stop us half way; so it is asked for the time. The task is only touched on the main thread. */
static LnvResult lnv_iosf_put_(void *state, bool good)
{
    LnvIosSaved_ *s = (LnvIosSaved_ *)state;
    LnvResult r = LNV_OK;
    @autoreleasepool {
        if (good) {
            UIApplication *app = [UIApplication sharedApplication];
            __block UIBackgroundTaskIdentifier task = UIBackgroundTaskInvalid;
            void (^over)(void) = ^{
                if (task == UIBackgroundTaskInvalid) return;
                [app endBackgroundTask:task];
                task = UIBackgroundTaskInvalid;
            };
            if (app != nil) task = [app beginBackgroundTaskWithName:@"save a file" expirationHandler:over];
            r = lnv_ios_files_save_(s->url, s->fd, NULL);
            if (task != UIBackgroundTaskInvalid) dispatch_async(dispatch_get_main_queue(), over);
        }
        [s release];
    }
    return r;
}

LnvResult lnv_ios_file_open(LnvPlatform *p, const char *uri, uint32_t flags, LnvFilePart_ *out)
{
    static const char fn[] = "lnv_platform_file_open_uri";
    LnvResult r = LNV_OK;
    @autoreleasepool {
        bool stale;
        NSURL *url = lnv_iosf_url_(p, uri, fn, &stale, &r);
        BOOL scoped;
        __block int fd = -1;
        if (url == nil) return r;
        scoped = [url startAccessingSecurityScopedResource];
        if ((flags & LNV_PLATFORM_FILE_WRITE) == 0u) {
            r = lnv_iosf_read_(url, ^LnvResult(const char *path) { return lnv_iosf_open_(path, O_RDONLY, &fd); });
        } else {
            LnvIosSaved_ *s = [[LnvIosSaved_ alloc] init];
            const char *path = url.fileSystemRepresentation;
            struct stat st;
            s->url = [url retain];
            s->temp = [[NSTemporaryDirectory() stringByAppendingPathComponent:[@"lnv-" stringByAppendingString:[NSUUID UUID].UUIDString]] retain];
            if (stat(path, &st) == 0 && (S_ISDIR(st.st_mode) || access(path, W_OK) != 0)) r = LNV_ERR_ACCESS_DENIED;        /* not only when it is closed */
            if (r == LNV_OK) r = lnv_iosf_open_(s->temp.fileSystemRepresentation, O_RDWR | O_CREAT | O_EXCL, &fd);
            if (r == LNV_OK && (flags & LNV_PLATFORM_FILE_TRUNCATE) == 0u) {
                r = lnv_iosf_read_(url, ^LnvResult(const char *old) {
                    int from = -1;
                    LnvResult got = lnv_iosf_open_(old, O_RDONLY, &from);
                    if (got == LNV_OK) {
                        got = lnv_iosf_copy_(from, fd);
                        close(from);
                    }
                    return got;
                });
            }
            if (r == LNV_OK) {
                s->fd = fd;
                out->close = lnv_iosf_put_;
                out->state = s;
            } else {
                if (fd >= 0) close(fd);
                [s release];
            }
        }
        if (scoped) [url stopAccessingSecurityScopedResource];
        if (r == LNV_OK) out->fd = fd;
        else (void)lnv_platform_fail_(p, r, "%s: %s", fn, lnv_result_name(r));
    }
    return r;
}

LnvResult lnv_ios_file_name(LnvPlatform *p, const char *uri, LnvStrBuf *out)
{
    LnvResult r = LNV_OK;
    @autoreleasepool {
        bool stale;
        NSURL *url = lnv_iosf_url_(p, uri, "lnv_platform_file_display_name", &stale, &r);
        NSString *name = nil;
        BOOL scoped;
        if (url == nil) return r;
        scoped = [url startAccessingSecurityScopedResource];
        (void)[url getResourceValue:&name forKey:NSURLLocalizedNameKey error:NULL];
        if (name.length == 0u) name = url.lastPathComponent;
        r = lnv_strbuf_append_cstr(out, name != nil ? name.UTF8String : "");
        if (scoped) [url stopAccessingSecurityScopedResource];
    }
    return r;
}

LnvResult lnv_ios_file_token(LnvPlatform *p, const char *uri, uint32_t flags, LnvStrBuf *out)
{
    static const char fn[] = "lnv_platform_file_persist_uri";
    LnvResult r = LNV_OK;
    LNV_UNUSED(flags);                               /* the right to write comes with the file */
    @autoreleasepool {
        bool stale;
        NSURL *url = lnv_iosf_url_(p, uri, fn, &stale, &r);
        NSError *error = nil;
        NSData *data;
        NSString *text;
        BOOL scoped;
        if (url == nil) return r;
        if (!stale && strncmp(uri, LNV_IOSF_TOKEN_, sizeof(LNV_IOSF_TOKEN_) - 1u) == 0) return lnv_strbuf_append_cstr(out, uri);
        scoped = [url startAccessingSecurityScopedResource];
        data = [url bookmarkDataWithOptions:NSURLBookmarkCreationMinimalBookmark includingResourceValuesForKeys:nil relativeToURL:nil error:&error];
        if (scoped) [url stopAccessingSecurityScopedResource];
        if (data == nil) {
            r = lnv_iosf_error_(error);
            return lnv_platform_fail_(p, r, "%s: no bookmark (%s %ld)", fn, error.domain.UTF8String, (long)error.code);
        }
        text = [@LNV_IOSF_TOKEN_ stringByAppendingString:[data base64EncodedStringWithOptions:0]];
        if (text.length > LNV_PLATFORM_MAX_URI_BYTES) return lnv_platform_fail_(p, LNV_ERR_LIMIT_EXCEEDED, "%s: a bookmark of %lu bytes", fn, (unsigned long)text.length);
        r = lnv_strbuf_append_cstr(out, text.UTF8String);
        if (r == LNV_OK) lnv_iosf_keep_(url, text);
    }
    return r;
}

/* ---- The browser ------------------------------------------------------------------------------ */

@interface LnvIosPicker_ : NSObject <UIDocumentPickerDelegate, UIAdaptivePresentationControllerDelegate> {
@public
    LnvPlatform *platform;
    uint64_t request;
    UIDocumentPickerViewController *picker;
    NSString *folder;                                /* SAVE: ours, with the empty file */
}
@end

static LnvIosPicker_ *g_iosf_picker_;                /* one at a time */

static void lnv_iosf_done_(NSArray<NSURL *> *urls)
{
    LnvIosPicker_ *d = g_iosf_picker_;
    const char **paths = NULL;
    uint32_t n = 0u;
    LnvEvent ev;
    if (d == nil) return;
    g_iosf_picker_ = nil;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_FILE_DIALOG;
    ev.timestamp_ns = lnv_time_now_ns();
    ev.u.dialog.request_id = d->request;
    ev.u.dialog.filter = -1;
    ev.u.dialog.result = LNV_OK;
    if (urls.count != 0u) {
        paths = (const char **)calloc(urls.count, sizeof(*paths));
        if (paths == NULL) ev.u.dialog.result = LNV_ERR_OUT_OF_MEMORY;
        for (NSURL *url in urls) {
            NSString *text = url.absoluteString;
            if (paths == NULL || text == nil) continue;
            lnv_iosf_keep_(url, text);
            paths[n] = text.UTF8String;              /* as long as the text, which the table has */
            n += 1u;
        }
        if (n != 0u) ev.u.dialog.flags = LNV_FILE_DIALOG_FLAG_OPAQUE_URI;
    }
    (void)lnv_platform_queue_event_(d->platform, &ev, n != 0u ? paths : NULL, n);
    free(paths);
    if (d->folder != nil) (void)[[NSFileManager defaultManager] removeItemAtPath:d->folder error:NULL];
    d->picker.delegate = nil;
    [d->picker release];
    [d->folder release];
    [d autorelease];                                 /* it may be the one that calls */
    lnv_ios_kick_();
}

@implementation LnvIosPicker_
- (void)documentPicker:(UIDocumentPickerViewController *)controller didPickDocumentsAtURLs:(NSArray<NSURL *> *)urls
{
    if (controller == picker) lnv_iosf_done_(urls);
}
- (void)documentPickerWasCancelled:(UIDocumentPickerViewController *)controller
{
    if (controller == picker) lnv_iosf_done_(nil);
}
/* Swiped away, which not every version calls cancelled. */
- (void)presentationControllerDidDismiss:(UIPresentationController *)controller
{
    if (controller.presentedViewController == picker) lnv_iosf_done_(nil);
}
@end

void lnv_ios_files_close_(void)
{
    LnvIosPicker_ *d = g_iosf_picker_;
    if (d == nil) return;
    [d->picker dismissViewControllerAnimated:NO completion:nil];
    lnv_iosf_done_(nil);
}

static NSArray<UTType *> *lnv_iosf_types_(const LnvFileDialogDesc *desc)
{
    NSMutableArray<UTType *> *types = [NSMutableArray array];
    uint32_t i;
    for (i = 0; i < desc->filter_count; ++i) {
        const char *rest = desc->filters[i].pattern;
        LnvStr ending;
        while (lnv_mobile_ending_(&rest, &ending)) {
            NSString *s = [[[NSString alloc] initWithBytes:ending.ptr length:ending.len encoding:NSUTF8StringEncoding] autorelease];
            UTType *type = s != nil ? [UTType typeWithFilenameExtension:s] : nil;
            if ([s isEqualToString:@"*"]) return @[UTTypeData];
            if (type != nil && ![types containsObject:type]) [types addObject:type];
        }
    }
    return types.count != 0u ? types : @[UTTypeData];
}

/* An empty file with the name that the user sees first. */
static LnvResult lnv_iosf_blank_(LnvPlatform *p, const LnvFileDialogDesc *desc, LnvIosPicker_ *d, NSURL **out)
{
    NSString *folder = [NSTemporaryDirectory() stringByAppendingPathComponent:[@"lnv-save-" stringByAppendingString:[NSUUID UUID].UUIDString]];
    NSString *path;
    LnvStrBuf name;
    LnvResult r;
    int fd = -1;
    lnv_strbuf_init(&name, p->allocator);
    r = lnv_mobile_save_name_(desc->default_location, desc->filters, desc->filter_count, &name);
    path = r == LNV_OK ? [NSString stringWithUTF8String:lnv_strbuf_cstr(&name)] : nil;
    lnv_strbuf_destroy(&name);
    if (r != LNV_OK) return r;
    if (path == nil) return LNV_ERR_INVALID_ARGUMENT;
    path = [folder stringByAppendingPathComponent:path];
    if (![[NSFileManager defaultManager] createDirectoryAtPath:folder withIntermediateDirectories:YES attributes:nil error:NULL]) return LNV_ERR_IO;
    d->folder = [folder retain];
    r = lnv_iosf_open_(path.fileSystemRepresentation, O_WRONLY | O_CREAT | O_EXCL, &fd);
    if (fd >= 0) close(fd);
    *out = [NSURL fileURLWithPath:path isDirectory:NO];
    return r;
}

LnvResult lnv_ios_show_file_dialog(LnvPlatform *p, const LnvFileDialogDesc *desc)
{
    static const char fn[] = "lnv_platform_show_file_dialog";
    UIViewController *over = lnv_ios_controller_();
    UIDocumentPickerViewController *picker = nil;
    LnvIosPicker_ *d;
    LnvResult r = LNV_OK;
    if (desc->kind == LNV_FILE_DIALOG_FOLDER) return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "%s: no folders on iOS", fn);
    if (g_iosf_picker_ != nil) return lnv_platform_fail_(p, LNV_ERR_BUSY, "%s: there is one already", fn);
    while (over.presentedViewController != nil && !over.presentedViewController.isBeingDismissed) over = over.presentedViewController;
    if (over.view.window == nil) return lnv_platform_fail_(p, LNV_ERR_IO, "%s: no window on the screen", fn);
    d = [[LnvIosPicker_ alloc] init];
    d->platform = p;
    d->request = desc->request_id;
    @autoreleasepool {
        if (desc->kind == LNV_FILE_DIALOG_SAVE) {
            NSURL *blank = nil;
            r = lnv_iosf_blank_(p, desc, d, &blank);
            if (r == LNV_OK) picker = [[UIDocumentPickerViewController alloc] initForExportingURLs:@[blank] asCopy:YES];
        } else {
            picker = [[UIDocumentPickerViewController alloc] initForOpeningContentTypes:lnv_iosf_types_(desc) asCopy:NO];
            picker.allowsMultipleSelection = desc->allow_many;
        }
    }
    if (picker == nil) {
        if (d->folder != nil) (void)[[NSFileManager defaultManager] removeItemAtPath:d->folder error:NULL];
        [d->folder release];
        [d release];
        return lnv_platform_fail_(p, r != LNV_OK ? r : LNV_ERR_IO, "%s: %s", fn, lnv_result_name(r));
    }
    d->picker = picker;
    picker.delegate = d;
    picker.shouldShowFileExtensions = YES;
    g_iosf_picker_ = d;
    [over presentViewController:picker animated:YES completion:nil];
    picker.presentationController.delegate = d;
    return LNV_OK;
}

#endif /* LNV_PLATFORM_HAS_IOS */
