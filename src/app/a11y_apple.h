/*
 * Lunivect App - what a screen reader of iOS or macOS finds in a window (RFC-0059 §3). Internal.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_APP_A11Y_APPLE_H
#define LUNIVECT_APP_A11Y_APPLE_H

#include "lunivect/core.h"
#include "lunivect/ui.h"

LNV_EXTERN_C_BEGIN

/* What the bridge needs of the window that has it. */
typedef struct LnvA11yHost_ {
    void *user;
    void (*kick)(void *user);          /* something has been done with the UI from outside of a frame: look again */
    bool (*back)(void *user);          /* close what is on top, or go back; false: there is nothing to go back from */
} LnvA11yHost_;

/*
 * One for each window. It costs its own few bytes until somebody asks for the first time what there is in the window: only then does it
 * listen to the UI. All on the main thread. `view`: a UIView or an NSView, not retained; it is asked nothing after ..._destroy_.
 */
typedef struct LnvA11yApple_ LnvA11yApple_;

/* NULL: no memory, or the view cannot tell anybody. */
LnvA11yApple_ *lnv_a11y_apple_create_(LnvUi *ui, const LnvAllocator *allocator, void *view, const LnvA11yHost_ *host);
void lnv_a11y_apple_destroy_(LnvA11yApple_ *b);
/* Before the UI is updated: whoever asks from here on hears what there was. */
void lnv_a11y_apple_hold_(LnvA11yApple_ *b);
/* After it. Tells the reader what has happened. */
void lnv_a11y_apple_update_(LnvA11yApple_ *b, int64_t now_ns);
/* The program is in the background, or memory is short: all of it goes unless somebody listens, until it is asked again. */
void lnv_a11y_apple_rest_(LnvA11yApple_ *b);

LNV_EXTERN_C_END

#endif /* LUNIVECT_APP_A11Y_APPLE_H */
