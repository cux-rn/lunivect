/*
 * Lunivect Platform - tests: files that the Finder opens with this program (RFC-0032 section 2.1, KI-1097).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

#include "lunivect/core/files.h"
#include "lunivect/core/time.h"
#include "lunivect/platform.h"

#import <AppKit/AppKit.h>

#include <spawn.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

/* What the Finder sends to a program that runs already. */
static void send_open(NSArray<NSString *> *paths, NSString *address)
{
    NSAppleEventDescriptor *me = [NSAppleEventDescriptor currentProcessDescriptor], *list = [NSAppleEventDescriptor listDescriptor], *e;
    e = [NSAppleEventDescriptor appleEventWithEventClass:address != nil ? kInternetEventClass : kCoreEventClass
                                                 eventID:address != nil ? kAEGetURL : kAEOpenDocuments
                                        targetDescriptor:me
                                                returnID:kAutoGenerateReturnID
                                           transactionID:kAnyTransactionID];
    for (NSString *path in paths) [list insertDescriptor:[NSAppleEventDescriptor descriptorWithFileURL:[NSURL fileURLWithPath:path]] atIndex:0];
    [e setParamDescriptor:address != nil ? [NSAppleEventDescriptor descriptorWithString:address] : list forKeyword:keyDirectObject];
    (void)[e sendEventWithOptions:NSAppleEventSendNoReply timeout:5.0 error:NULL];
}

/* The next one, or none for half a second. Nothing may come as a drag as well. */
static bool next_open(LnvPlatform *p, LnvEvent *out)
{
    const int64_t end = lnv_time_now_ns() + 500 * LNV_NS_PER_MS;
    while (lnv_time_now_ns() < end) {
        @autoreleasepool {
            if (!lnv_platform_wait_event(p, 10 * LNV_NS_PER_MS, out)) continue;
        }
        LNV_CHECK(out->type != LNV_EVENT_DROP_BEGIN && out->type != LNV_EVENT_DROP_FILE && out->type != LNV_EVENT_DROP_COMPLETE);
        if (out->type == LNV_EVENT_OPEN_FILES) return true;
    }
    return false;
}

static void test_open_running(void)
{
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformWindowDesc d = lnv_platform_window_desc_default();
    LnvPlatformWindow *w = NULL;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvEvent e;
    int round;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_SDL3;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    for (round = 0; round < 2; ++round) {                   /* without a window, and with one */
        @autoreleasepool {
            send_open(@[ @"/tmp/lnv a.txt", @"/tmp/lnv \u4e2d.txt", @"/tmp" ], nil);
        }
        LNV_REQUIRE(next_open(p, &e));
        LNV_CHECK(e.window_id == 0u && e.timestamp_ns != 0 && e.u.open_files.count == 3u && !e.u.open_files.from_second_instance);
        LNV_CHECK(e.u.open_files.working_dir == NULL && e.u.open_files.activation_token == NULL);
        if (e.u.open_files.count == 3u) {
            LNV_CHECK(strcmp(e.u.open_files.paths[0], "/tmp") == 0 || strcmp(e.u.open_files.paths[2], "/tmp") == 0);
            LNV_CHECK(strcmp(e.u.open_files.paths[1], "/tmp/lnv \xE4\xB8\xAD.txt") == 0);
        }
        LNV_CHECK(!next_open(p, &e));
        @autoreleasepool { send_open(nil, @"lnv-test://a?b=%20c"); }
        LNV_REQUIRE(next_open(p, &e));
        LNV_CHECK(e.u.open_files.count == 1u && strcmp(e.u.open_files.paths[0], "lnv-test://a?b=%20c") == 0);
        if (w == NULL) LNV_REQUIRE(lnv_platform_window_create(p, &d, &w) == LNV_OK);
    }
    @autoreleasepool { send_open(@[ @"/tmp/lnv a.txt" ], nil); }              /* and nobody asks */
    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
}

/* The program is started for two files, and asks for its first event only a while later. */
static void test_open_start(void)
{
    char *const argv[] = {(char *)(uintptr_t) "/usr/bin/open", (char *)(uintptr_t) "-n", (char *)(uintptr_t) "-W", (char *)(uintptr_t) "-a",
                          (char *)(uintptr_t)LNV_TEST_MAC_OPENER, (char *)(uintptr_t) "/tmp/lnv-open-1.txt", (char *)(uintptr_t) "/tmp/lnv-open-2.txt", NULL};
    NSString *said;
    pid_t pid = 0;
    int status = 0;
    (void)unlink("/tmp/lnv-opened.txt");
    LNV_CHECK_OK(lnv_fs_write_all("/tmp/lnv-open-1.txt", "1", 1u, LNV_FS_REPLACE));
    LNV_CHECK_OK(lnv_fs_write_all("/tmp/lnv-open-2.txt", "2", 1u, LNV_FS_REPLACE));
    LNV_REQUIRE(posix_spawn(&pid, argv[0], NULL, NULL, argv, environ) == 0);
    (void)waitpid(pid, &status, 0);
    LNV_CHECK_EQ_INT(status, 0);
    said = [NSString stringWithContentsOfFile:@"/tmp/lnv-opened.txt" encoding:NSUTF8StringEncoding error:NULL];
    said = [said stringByReplacingOccurrencesOfString:@"/private/tmp/" withString:@"/tmp/"];       /* /tmp is a link, and `open` follows it */
    if (![said isEqualToString:@"event 2\n/tmp/lnv-open-1.txt\n/tmp/lnv-open-2.txt\n"]) {
        lnv_test_failf(__FILE__, __LINE__, "it has got: %s", said != nil ? [said stringByReplacingOccurrencesOfString:@"\n" withString:@"; "].UTF8String : "nothing");
    }
    (void)unlink("/tmp/lnv-open-1.txt");
    (void)unlink("/tmp/lnv-open-2.txt");
    (void)unlink("/tmp/lnv-opened.txt");
}

LNV_TEST_SUITE(open_cocoa) = {
    {"conformance.platform.cocoa.open_running", test_open_running},
    {"conformance.platform.cocoa.open_start", test_open_start},
};
LNV_TEST_SUITE_COUNT(open_cocoa);
