/*
 * Lunivect App - what a screen reader of iOS, macOS or Android finds in a window (RFC-0059 §3). Internal.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_APP_A11Y_BRIDGE_H
#define LUNIVECT_APP_A11Y_BRIDGE_H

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
 * listen to the UI. All on the thread of the UI. `view`: a UIView or an NSView, not retained; it is asked nothing after ..._destroy_. On
 * Android the LnvPlatform, whose window it is.
 */
typedef struct LnvA11yBridge_ LnvA11yBridge_;

/* NULL: no memory, or the view cannot tell anybody. */
LnvA11yBridge_ *lnv_a11y_bridge_create_(LnvUi *ui, const LnvAllocator *allocator, void *view, const LnvA11yHost_ *host);
void lnv_a11y_bridge_destroy_(LnvA11yBridge_ *b);
/* Before the UI is updated: whoever asks from here on hears what there was. */
void lnv_a11y_bridge_hold_(LnvA11yBridge_ *b);
/* After it. Tells the reader what has happened. `scale`: pixels for one DIP. */
void lnv_a11y_bridge_update_(LnvA11yBridge_ *b, int64_t now_ns, float scale);
/* The program is in the background, or memory is short: all of it goes unless somebody listens, until it is asked again. */
void lnv_a11y_bridge_rest_(LnvA11yBridge_ *b);

LNV_EXTERN_C_END

#endif /* LUNIVECT_APP_A11Y_BRIDGE_H */
