/*
 * Lunivect App - internal test hooks for Windows UIA bridge (T4-A11Y-01, RFC-0017).
 * SPDX-License-Identifier: MIT
 * Not installed. Only src/app and tests/app may include this file.
 */
#ifndef LUNIVECT_SRC_APP_A11Y_WIN32_INTERNAL_H
#define LUNIVECT_SRC_APP_A11Y_WIN32_INTERNAL_H

#include "lunivect/app.h"

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <uiautomationcore.h>

LNV_EXTERN_C_BEGIN

/* Obtain an AddRef'd root provider for in-process COM testing (caller must Release()). */
HRESULT lnv_a11y_win32_get_root_provider_for_test_(LnvA11yWin32Bridge *bridge,
                                                   IRawElementProviderFragmentRoot **out_root);
/* Override window DIP->pixel scale factor (<= 0 restores GetDpiForWindow/96). */
void lnv_a11y_win32_set_scale_override_for_test_(LnvA11yWin32Bridge *bridge, float scale);
/* Number of live provider COM objects currently tracked by this bridge. */
uint32_t lnv_a11y_win32_live_provider_count_for_test_(const LnvA11yWin32Bridge *bridge);
/* Call `fn` on the releasing thread whenever a node provider's count reaches zero, before the provider
 * is destroyed (NULL clears). `fn` may call into the bridge but must not use `dying` afterwards. */
void lnv_a11y_win32_set_release_hook_for_test_(LnvA11yWin32Bridge *bridge,
                                               void (*fn)(void *user, IRawElementProviderFragment *dying),
                                               void *user);

/* Call `fn` on the UI thread when a live-region event is about to be raised to UIA (NULL clears). */
void lnv_a11y_win32_set_notification_hook_for_test_(LnvA11yWin32Bridge *bridge,
                                                    void (*fn)(void *user, const char *announcement),
                                                    void *user);

/* Call `fn` on the UI thread when a focus-changed event is about to be raised to UIA (NULL clears). */
void lnv_a11y_win32_set_focus_event_hook_for_test_(LnvA11yWin32Bridge *bridge,
                                                   void (*fn)(void *user, LnvSemanticId target, bool is_root),
                                                   void *user);

LNV_EXTERN_C_END
#endif

#endif /* LUNIVECT_SRC_APP_A11Y_WIN32_INTERNAL_H */
