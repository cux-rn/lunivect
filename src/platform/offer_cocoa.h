/*
 * Lunivect Platform - internal: macOS: content of the clipboard and of a drag that is made when somebody asks for it (RFC-0040 sections 6.2
 * and 7).
 * SPDX-License-Identifier: MIT
 * Not installed.
 */
#ifndef LUNIVECT_SRC_PLATFORM_OFFER_COCOA_H
#define LUNIVECT_SRC_PLATFORM_OFFER_COCOA_H

#include "clipboard_offer.h"
#include "pasteboard_cocoa.h"

LNV_EXTERN_C_BEGIN

/* What only a drag with an offer or a session needs. Behind pointers, so that only programs that call lnv_platform_start_drag contain it: what
 * drags is an Objective-C class, and those are in every program. */
typedef struct LnvCocoaDragNew_ {
    /* One item for each file, the first one with everything else, autoreleased. `out_giver` makes the content; its `user` becomes NULL when the
     * drag is over. nil: no memory. */
    NSArray<NSPasteboardItem *> *(*items)(LnvPlatform *p, LnvDragPayload_ *payload, LnvCocoaGiver_ **out_giver);
    /* The button has come up over `there` (nil: none of our windows), and nobody has the content yet: now the files are made. */
    void (*released)(LnvPlatform *p, LnvDragPayload_ *payload, NSWindow *there, NSDraggingSession *session);
    /* Returns when `*ended` is true. The windows are drawn meanwhile. */
    void (*run)(LnvPlatform *p, const bool *released, const bool *ended);
    /* The drag has ended, or has not begun after all. */
    void (*over)(void);
} LnvCocoaDragNew_;

LNV_EXTERN_C_END

#endif /* LUNIVECT_SRC_PLATFORM_OFFER_COCOA_H */
