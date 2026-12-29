/*
 * Lunivect iOS entry point (RFC-0025 §3.1.2, T7-IOS-01). In Lunivect::App.
 * SPDX-License-Identifier: MIT
 *
 * iOS starts a program with `UIApplicationMain`, which has the main thread from then on and never returns it. So there is no loop to
 * write: `lnv_ios_main` starts UIKit, asks for the application once there is a window, and looks at it whenever the display wants a frame.
 * A program for all systems has both:
 *
 *     static LnvResult make(void *user, LnvApp **out_app) { ... lnv_app_create ... lnv_window_create ... }
 *
 *     int main(int argc, char **argv)
 *     {
 *     #if defined(LNV_PLATFORM_IOS)
 *         return lnv_ios_main(argc, argv, make, NULL, NULL) == LNV_OK ? 0 : 1;
 *     #else
 *         LnvApp *app = NULL;
 *         if (make(NULL, &app) != LNV_OK) return 1;
 *         lnv_app_run(app);
 *         lnv_app_destroy(app);
 *         return 0;
 *     #endif
 *     }
 *
 * What the Info.plist needs is in docs/guides/08-ios.md; examples/device-test has a complete one.
 */
#ifndef LUNIVECT_PLATFORM_IOS_H
#define LUNIVECT_PLATFORM_IOS_H

#include "lunivect/core.h"
#include "lunivect/app.h"

LNV_EXTERN_C_BEGIN

/**
 * Create the context, the application and its window, and give the application back.
 *
 * Called once, on the main thread, when the program comes to the front for the first time: the window then has its size, and the GPU may be
 * used. A program that the system starts in the background gets this call later, or never.
 * @return LNV_OK with `*out_app` set. Anything else ends the process with exit code 1, after the reason has been logged: there is
 *         nothing that could be shown.
 * @stability experimental
 */
typedef LnvResult (*LnvIosInitFn)(void *user, LnvApp **out_app);

/**
 * Destroy what `LnvIosInitFn` has made, `app` included. Called once, before the process ends. An application that the user leaves is not
 * ended but put into the background, and iOS may end it there without another word: save when LNV_EVENT_WILL_ENTER_BACKGROUND comes, not
 * here.
 * @stability experimental
 */
typedef void (*LnvIosShutdownFn)(void *user, LnvApp *app);

/**
 * Start UIKit (`UIApplicationMain`), call `init_fn`, and drive `lnv_app_poll` from the display's callback without ever blocking the run
 * loop. While nothing changes the callback is stopped, and in the background nothing is called and nothing is given to the GPU.
 *
 * `lnv_app_quit`, and closing the last window, call `shutdown_fn` and end the process with exit code 0. Apple wants applications not to
 * do that by themselves; it is there for tools and tests. `lnv_app_run` returns LNV_ERR_UNSUPPORTED on iOS.
 *
 * @param shutdown_fn NULL: the application is destroyed with lnv_app_destroy.
 * @param user Passed to both functions.
 * @thread main-thread (becomes the owner thread for LnvContext / LnvPlatform / LnvApp)
 * @ownership `init_fn` creates `*out_app`; `shutdown_fn` (or default cleanup) destroys it.
 * @return Does not return on iOS once UIApplicationMain starts. LNV_ERR_INVALID_ARGUMENT (`init_fn` is NULL), LNV_ERR_WRONG_THREAD (not
 *         the main thread), LNV_ERR_BUSY (called twice), LNV_ERR_UNSUPPORTED on all other systems.
 * @stability experimental
 */
LNV_API LnvResult lnv_ios_main(int argc, char **argv, LnvIosInitFn init_fn, LnvIosShutdownFn shutdown_fn, void *user);

LNV_EXTERN_C_END

#endif /* LUNIVECT_PLATFORM_IOS_H */
