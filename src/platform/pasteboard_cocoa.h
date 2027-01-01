/*
 * Lunivect Platform - internal: what lies on a pasteboard of a Mac, that of the clipboard or that of a drag, under the names that an
 * application knows (RFC-0040 section 7.3).
 * SPDX-License-Identifier: MIT
 * Not installed. Everything here is for the main thread: NSPasteboard changes its own list of types behind the back of whoever reads it on
 * another one (RFC-0040 section 16.2).
 */
#ifndef LUNIVECT_SRC_PLATFORM_PASTEBOARD_COCOA_H
#define LUNIVECT_SRC_PLATFORM_PASTEBOARD_COCOA_H

#include "platform_internal.h"

#import <AppKit/AppKit.h>

LNV_EXTERN_C_BEGIN

/* Lies on everything that Lunivect drags. A window is only asked about a drag that has a type which the window has named, or which the
 * system knows and the window has named the family of: a type that only an application has made up is neither. */
#define LNV_COCOA_DRAG_MARK_ @"org.lunivect.drag"

typedef struct LnvCocoaTypes_ {
    uint32_t count;
    const char *names[LNV_TRANSFER_MAX_TYPES];
    char text[LNV_TRANSFER_MAX_TYPES][LNV_TRANSFER_MAX_TYPE_LEN + 1u];
} LnvCocoaTypes_;

/* What a receiver can ask for: files as "text/uri-list" first, every kind of text as "text/plain". Empty when there is no memory. */
void lnv_cocoa_board_types_(LnvPlatform *p, NSPasteboard *pb, LnvCocoaTypes_ *out);

/* The content of a canonical type, autoreleased: text and HTML as UTF-8, files as the list of their URLs. LNV_ERR_NOT_FOUND: there is none;
 * LNV_ERR_LIMIT_EXCEEDED: more than LNV_TRANSFER_MAX_BYTES. */
LnvResult lnv_cocoa_board_read_(NSPasteboard *pb, const char *canon, NSData **out);

/* The same content as other programs want it under this name, autoreleased; nil: no memory. */
NSData *lnv_cocoa_board_out_(NSString *uti, const void *data, size_t size);

/* The files of a text/uri-list, autoreleased; nil: something else is in it, so that it can only be passed on as it is. */
NSArray<NSURL *> *lnv_cocoa_board_files_(const LnvPlatform *p, const struct LnvClipConv_ *conv, const void *list, size_t size);

/* The window of this program that a click at a place of the screen would reach; nil: that of another program lies there, or none. */
NSWindow *lnv_cocoa_window_at_(NSPoint screen);
NSWindow *lnv_cocoa_nswindow_(const LnvPlatformWindow *w);

LNV_EXTERN_C_END

/* Makes content when somebody asks for it. The pasteboard can keep it for longer than what is behind it lives: `user` is NULL then. */
typedef NSData *(*LnvCocoaGiveFn_)(void *user, const char *canon, NSString *uti);
@interface LnvCocoaGiver_ : NSObject <NSPasteboardItemDataProvider> {
@public
    LnvCocoaGiveFn_ give;
    void (*finished)(void *user);      /* nobody can ask any more; may be NULL */
    void (*let_go)(void *user);        /* this object ends; may be NULL */
    void *user;
    NSDictionary<NSString *, NSString *> *names;      /* what the system calls a type, and its MIME type */
}
@end

#endif /* LUNIVECT_SRC_PLATFORM_PASTEBOARD_COCOA_H */
