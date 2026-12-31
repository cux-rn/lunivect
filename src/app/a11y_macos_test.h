/*
 * Lunivect App - internal: a test hears the notifications that VoiceOver would (RFC-0059 §7).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_APP_A11Y_MACOS_TEST_H
#define LUNIVECT_APP_A11Y_MACOS_TEST_H

#if defined(__OBJC__)
#import <AppKit/AppKit.h>

typedef void (*LnvA11yMacPostFn_)(id of, NSString *what, NSDictionary *with);
/* NULL: to the system again. */
void lnv_a11y_mac_set_post_(LnvA11yMacPostFn_ fn);
#endif

#endif /* LUNIVECT_APP_A11Y_MACOS_TEST_H */
