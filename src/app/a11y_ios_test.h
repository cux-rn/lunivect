/*
 * Lunivect App - internal: a test hears the notifications that VoiceOver would, as there is none in the simulator (RFC-0059 §7).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_APP_A11Y_IOS_TEST_H
#define LUNIVECT_APP_A11Y_IOS_TEST_H

#if defined(__OBJC__)
#import <UIKit/UIKit.h>

typedef void (*LnvA11yIosPostFn_)(UIAccessibilityNotifications what, id with);
/* NULL: to the system again. */
void lnv_a11y_ios_set_post_(LnvA11yIosPostFn_ fn);

/* The view that UIKit edits a text in, nil: none. */
typedef UIView *(*LnvA11yIosTypingFn_)(void);
/* NULL: the one of the platform again. */
void lnv_a11y_ios_set_typing_(LnvA11yIosTypingFn_ fn);
#endif

#endif /* LUNIVECT_APP_A11Y_IOS_TEST_H */
