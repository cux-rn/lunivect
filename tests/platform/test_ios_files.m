/*
 * Tests: saving over a file of the user's on iOS (T7-IOS-01, RFC-0025 §7), and files that another program opens with this one (RFC-0032 §3), with
 * real files in the folder for temporary ones. Runs in the simulator. Which step follows which is tested everywhere (mobile.save).
 * Manual reference counting (ADR-0012).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/platform.h"
#include "ios_parts.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static NSString *folder_new(void)
{
    NSString *path = [NSTemporaryDirectory() stringByAppendingPathComponent:[@"lnv-test-" stringByAppendingString:[NSUUID UUID].UUIDString]];
    return [[NSFileManager defaultManager] createDirectoryAtPath:path withIntermediateDirectories:NO attributes:nil error:NULL] ? path : nil;
}

static NSURL *file_new(NSString *folder, const char *text)
{
    NSURL *url = [NSURL fileURLWithPath:[folder stringByAppendingPathComponent:@"notes.txt"]];
    LNV_CHECK([[NSData dataWithBytes:text length:strlen(text)] writeToURL:url atomically:NO]);
    return url;
}

static bool file_is(NSURL *url, const char *text)
{
    NSData *now = [NSData dataWithContentsOfURL:url];
    return now != nil && now.length == strlen(text) && memcmp(now.bytes, text, now.length) == 0;
}

/* A descriptor that holds the text, and has no name. */
static int text_open(NSString *folder, const char *text)
{
    const char *path = [folder stringByAppendingPathComponent:@"new"].fileSystemRepresentation;
    const int fd = open(path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    unlink(path);
    if (write(fd, text, strlen(text)) == (ssize_t)strlen(text)) return fd;
    close(fd);
    return -1;
}

static ino_t number_of(NSURL *url)
{
    struct stat st;
    return stat(url.fileSystemRepresentation, &st) == 0 ? st.st_ino : 0;
}

static unsigned left_over(void)
{
    unsigned n = 0u;
    for (NSString *name in [[NSFileManager defaultManager] contentsOfDirectoryAtPath:NSTemporaryDirectory() error:NULL]) {
        if ([name hasPrefix:@"lnv-old-"]) n += 1u;
    }
    return n;
}

static char broken_path[1024];

static LnvResult not_here(void *put)
{
    LNV_UNUSED(put);
    return LNV_ERR_ACCESS_DENIED;
}

static LnvResult half_way(void *put)
{
    const int fd = open(broken_path, O_WRONLY | O_CLOEXEC);
    LNV_UNUSED(put);
    if (fd < 0) return LNV_ERR_NOT_FOUND;
    LNV_CHECK(write(fd, "XXXX", 4u) == 4);
    LNV_CHECK(ftruncate(fd, 4) == 0);
    close(fd);
    return LNV_ERR_NO_SPACE;
}

static const char OLD[] = "the old text, which is the longer one";

static void test_save_files(void)
{
    const LnvMobileSave_ no_replace = {not_here, NULL, NULL, NULL}, breaks = {not_here, NULL, half_way, NULL};
    const unsigned left = left_over();
    @autoreleasepool {
        NSString *folder = folder_new();
        NSURL *url, *again;
        NSData *mark;
        BOOL old = NO;
        ino_t number;
        int fd;
        LNV_REQUIRE(folder != nil);
        url = file_new(folder, OLD);
        fd = text_open(folder, "new");
        LNV_REQUIRE(fd >= 0);

        /* Another file takes its place, and who has remembered the first one gets there still. */
        mark = [url bookmarkDataWithOptions:NSURLBookmarkCreationMinimalBookmark includingResourceValuesForKeys:nil relativeToURL:nil error:NULL];
        LNV_CHECK(mark != nil);
        LNV_CHECK(chmod(url.fileSystemRepresentation, 0640) == 0);
        number = number_of(url);
        LNV_CHECK_OK(lnv_ios_files_save_(url, fd, NULL));
        LNV_CHECK(file_is(url, "new"));
        LNV_CHECK(number_of(url) != number);
        if (mark != nil) {
            struct stat st;
            again = [NSURL URLByResolvingBookmarkData:mark options:NSURLBookmarkResolutionWithoutUI relativeToURL:nil bookmarkDataIsStale:&old error:NULL];
            LNV_CHECK(again != nil && file_is(again, "new"));
            LNV_CHECK(stat(url.fileSystemRepresentation, &st) == 0 && (st.st_mode & 0777) == 0640);        /* what else is known of it stays */
        }

        /* It is not there any more. */
        LNV_CHECK(unlink(url.fileSystemRepresentation) == 0);
        LNV_CHECK_OK(lnv_ios_files_save_(url, fd, NULL));
        LNV_CHECK(file_is(url, "new"));

        /* Where nothing may take its place, it is written over. */
        url = file_new(folder, OLD);
        number = number_of(url);
        LNV_CHECK_OK(lnv_ios_files_save_(url, fd, &no_replace));
        LNV_CHECK(file_is(url, "new"));
        LNV_CHECK(number_of(url) == number);

        /* That breaks off: the old text, all of it. */
        url = file_new(folder, OLD);
        LNV_CHECK([url.path getFileSystemRepresentation:broken_path maxLength:sizeof(broken_path)]);
        LNV_CHECK_EQ_INT(lnv_ios_files_save_(url, fd, &breaks), LNV_ERR_NO_SPACE);
        LNV_CHECK(file_is(url, OLD));

        /* Nothing is left behind. */
        LNV_CHECK_EQ_U64(left_over(), left);
        LNV_CHECK_EQ_U64([[NSFileManager defaultManager] contentsOfDirectoryAtPath:folder error:NULL].count, 1u);
        close(fd);
        LNV_CHECK([[NSFileManager defaultManager] removeItemAtPath:folder error:NULL]);
    }
}

static bool next_opened(LnvPlatform *p, LnvEvent *ev)
{
    while (lnv_platform_poll_event(p, ev)) {
        if (ev->type == LNV_EVENT_OPEN_FILES) return true;
    }
    return false;
}

/* KI-2289: what UIKit says before there is a platform, as it does when the file starts the program, is the platform's first event of this kind;
 * afterwards it comes at once. The file can be read by the text of the event, and by no other. */
static void test_opened_files(void)
{
    @autoreleasepool {
        LnvPlatformDesc d = lnv_platform_desc_default();
        NSString *folder = folder_new();
        NSURL *url, *second, *web = [NSURL URLWithString:@"lunivect-test://open/7"];
        LnvContext *ctx = NULL;
        LnvPlatform *p = NULL;
        LnvFilePart_ part;
        LnvEvent ev;
        char got[32] = {0}, uri[1200];
        LNV_REQUIRE(folder != nil);
        url = file_new(folder, "from outside");
        second = [NSURL fileURLWithPath:[folder stringByAppendingPathComponent:@"caf\u00e9 2.txt"]];
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        d.backend = LNV_PLATFORM_BACKEND_HOST;

        lnv_ios_files_opened_(NULL, @[], 1);
        lnv_ios_files_opened_(NULL, @[url, web], 2);
        LNV_REQUIRE(lnv_platform_create(ctx, &d, &p) == LNV_OK);
        lnv_ios_files_begin_(p);
        LNV_REQUIRE(next_opened(p, &ev));
        LNV_CHECK_EQ_U64(ev.window_id, 0u);
        LNV_CHECK_EQ_INT(ev.timestamp_ns, 2);
        LNV_REQUIRE(ev.u.open_files.count == 2u);
        LNV_CHECK(ev.u.open_files.working_dir == NULL && ev.u.open_files.activation_token == NULL);
        LNV_CHECK(strcmp(ev.u.open_files.paths[0], url.absoluteString.UTF8String) == 0);
        LNV_CHECK(strcmp(ev.u.open_files.paths[1], "lunivect-test://open/7") == 0);
        (void)snprintf(uri, sizeof(uri), "%s", ev.u.open_files.paths[0]);
        LNV_CHECK(!next_opened(p, &ev));

        memset(&part, 0, sizeof(part));
        LNV_REQUIRE(lnv_ios_file_open(p, uri, LNV_PLATFORM_FILE_READ, &part) == LNV_OK);
        LNV_CHECK(read(part.fd, got, sizeof(got) - 1u) == 12 && strcmp(got, "from outside") == 0);
        close(part.fd);
        LNV_CHECK_EQ_INT(lnv_ios_file_open(p, second.absoluteString.UTF8String, LNV_PLATFORM_FILE_READ, &part), LNV_ERR_ACCESS_DENIED);
        LNV_CHECK_EQ_INT(lnv_ios_file_open(p, "lunivect-test://open/7", LNV_PLATFORM_FILE_READ, &part), LNV_ERR_ACCESS_DENIED);

        lnv_ios_files_opened_(p, @[second], 3);
        LNV_REQUIRE(next_opened(p, &ev));
        LNV_CHECK_EQ_INT(ev.timestamp_ns, 3);
        LNV_CHECK(ev.u.open_files.count == 1u && strcmp(ev.u.open_files.paths[0], second.absoluteString.UTF8String) == 0);
        lnv_ios_files_begin_(p);                   /* nothing is said twice */
        LNV_CHECK(!next_opened(p, &ev));

        lnv_ios_files_end_();
        lnv_platform_destroy(p);
        lnv_context_destroy(ctx);
        LNV_CHECK([[NSFileManager defaultManager] removeItemAtPath:folder error:NULL]);
    }
}

LNV_TEST_SUITE(ios_files) = {
    {"platform.file.ios_opened", test_opened_files},
    {"platform.file.ios_save", test_save_files},
};
LNV_TEST_SUITE_COUNT(ios_files);
