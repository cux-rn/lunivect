/*
 * The device-test on iOS and on macOS, where both do the same: see device.h. Manual reference counting, as in src/platform (ADR-0012).
 * SPDX-License-Identifier: MIT
 */
#include "device.h"
#include "report.h"

#import <Foundation/Foundation.h>
#import <MediaPlayer/MediaPlayer.h>

#include <execinfo.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* ==== When it crashes ========================================================================= */

static int g_dt_fd = -1;
static intptr_t g_dt_slide;

static void dt_put(const char *text) { (void)!write(g_dt_fd, text, strlen(text)); }

static void dt_put_hex(uintptr_t v)
{
    char text[20];
    uint32_t i = sizeof(text) - 1u;
    text[i] = '\0';
    do {
        text[--i] = "0123456789abcdef"[v & 15u];
        v >>= 4u;
    } while (v != 0u);
    dt_put(" 0x");
    dt_put(text + i);
}

/* Only write(): the program is broken. The addresses are as in the file of the program: `atos -o device-test.dSYM <address>` names them. */
static void dt_on_signal(int number)
{
    void *at[40];
    char digits[3];
    int i, n;
    digits[0] = (char)('0' + number / 10 % 10);
    digits[1] = (char)('0' + number % 10);
    digits[2] = '\0';
    dt_put("\n崩溃：信号 ");
    dt_put(digits);
    n = backtrace(at, 40);
    for (i = 0; i < n; ++i) dt_put_hex((uintptr_t)at[i] - (uintptr_t)g_dt_slide);
    dt_put("\n");
    (void)raise(number);                                     /* the handler is gone (SA_RESETHAND): now it ends, and the system writes its own report */
}

static void dt_on_exception(NSException *e)
{
    char reason[512];
    dt_put("\n崩溃：");
    dt_put(e.name.UTF8String != NULL ? e.name.UTF8String : "?");
    dt_put("：");
    (void)snprintf(reason, sizeof(reason), "%s", e.reason.UTF8String != NULL ? e.reason.UTF8String : "?");
    dt_report_clean(reason);                                 /* it can have the path of a file in it */
    dt_put(reason);
    for (NSNumber *n in e.callStackReturnAddresses) dt_put_hex((uintptr_t)n.unsignedLongLongValue - (uintptr_t)g_dt_slide);
    dt_put("\n");
}

void dt_device_catch_crashes(const char *path)
{
    static const int numbers[] = {SIGSEGV, SIGBUS, SIGILL, SIGABRT, SIGTRAP, SIGFPE, SIGSYS};
    static unsigned char other_stack[64u * 1024u];           /* the own one may be what is full */
    stack_t st;
    struct sigaction a;
    size_t i;
    g_dt_fd = open(path, O_WRONLY | O_APPEND | O_CLOEXEC);
    if (g_dt_fd < 0) return;
    g_dt_slide = _dyld_get_image_vmaddr_slide(0);
    memset(&st, 0, sizeof(st));
    st.ss_sp = other_stack;
    st.ss_size = sizeof(other_stack);
    (void)sigaltstack(&st, NULL);
    memset(&a, 0, sizeof(a));
    a.sa_handler = dt_on_signal;
    a.sa_flags = (int)SA_RESETHAND | SA_ONSTACK;
    (void)sigemptyset(&a.sa_mask);
    for (i = 0u; i < sizeof(numbers) / sizeof(numbers[0]); ++i) (void)sigaction(numbers[i], &a, NULL);
    NSSetUncaughtExceptionHandler(dt_on_exception);
}

/* ==== What the system says is playing ========================================================== */

LnvResult dt_device_playing(LnvStrBuf *out_title, bool *moves)
{
    NSDictionary *now = [MPNowPlayingInfoCenter defaultCenter].nowPlayingInfo;
    NSString *title = [now objectForKey:MPMediaItemPropertyTitle];
    *moves = [[now objectForKey:MPNowPlayingInfoPropertyPlaybackRate] doubleValue] > 0.0;
    return title != nil ? lnv_strbuf_append_cstr(out_title, title.UTF8String) : LNV_ERR_NOT_FOUND;
}
