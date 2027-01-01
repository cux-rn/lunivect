/*
 * Lunivect Platform - macOS: drags of other programs over our windows (RFC-0040 section 6.3). Manual reference counting (ADR-0012).
 * SPDX-License-Identifier: MIT
 *
 * SDL's window class answers drags itself, and always with "copy". AppKit asks the deepest view at the pointer that is registered, and only
 * then the window: so a view without anything in it lies over the content, which no click ever reaches.
 *
 * AppKit calls on the main thread, while somebody looks for events. There is one mouse, so there is one drag at a time, and what is known
 * about it is in LnvPlatform.drop_in.
 *
 * The class is made when it is needed: one that is written down as a class is in every program that contains the library.
 */
#include "platform_internal.h"

#if defined(__APPLE__)
#  include <TargetConditionals.h>
#endif

#if defined(__APPLE__) && defined(LNV_PLATFORM_HAS_SDL3) && defined(TARGET_OS_OSX) && TARGET_OS_OSX

#include "clip_formats.h"
#include "drop_in.h"
#include "pasteboard_cocoa.h"

#import <objc/runtime.h>

#include <SDL3/SDL.h>
#include <stdio.h>
#include <string.h>

struct LnvDropIn_ {
    LnvDropFn fn;
    void *user;
    Class view_class;
    NSView *over;                      /* the drag is over this one; nil: there is none */
    bool busy;                         /* one of the functions below runs */
    bool files;                        /* it is a drag of files */
    LnvDragAction allowed;
    void *session;                     /* of lnv_platform_start_drag: it is a drag of our own */
    LnvCocoaTypes_ types;
};

static const char lnv_cocoai_window_[] = "lnv_window";     /* the instance variable: LnvPlatformWindow *, NULL when that is gone */

static LnvPlatformWindow *lnv_cocoai_window_of_(NSView *v)
{
    void *w = NULL;
    (void)object_getInstanceVariable(v, lnv_cocoai_window_, &w);
    return (LnvPlatformWindow *)w;
}

/* ==== Telling the application ====================================================================================== */

/* What the source, the system and the keys that are held leave. Files of another program cannot be moved: whoever gives them deletes them
 * then, and the application has nothing but their names (RFC-0040 section 6.3). */
static void lnv_cocoai_look_(LnvPlatform *p, id<NSDraggingInfo> info)
{
    struct LnvDropIn_ *d = p->drop_in;
    const NSDragOperation mask = info.draggingSourceOperationMask;
    if (d->session != NULL) {
        d->allowed = p->active_drag_payload != NULL ? p->active_drag_payload->allowed_actions : LNV_DRAG_ACTION_NONE;
        return;
    }
    d->allowed = LNV_DRAG_ACTION_NONE;
    if ((mask & (NSDragOperationCopy | NSDragOperationGeneric)) != 0u) d->allowed |= LNV_DRAG_ACTION_COPY;
    if ((mask & NSDragOperationMove) != 0u && !d->files) d->allowed |= LNV_DRAG_ACTION_MOVE;
    if ((mask & NSDragOperationLink) != 0u) d->allowed |= LNV_DRAG_ACTION_LINK;
}

static NSDragOperation lnv_cocoai_operation_(id<NSDraggingInfo> info, LnvDragAction action)
{
    const NSDragOperation mask = info.draggingSourceOperationMask;
    const NSDragOperation want = action == LNV_DRAG_ACTION_COPY ? NSDragOperationCopy
                                 : action == LNV_DRAG_ACTION_MOVE ? NSDragOperationMove
                                 : action == LNV_DRAG_ACTION_LINK ? NSDragOperationLink : NSDragOperationNone;
    if (want == NSDragOperationNone || (mask & want) != 0u) return want;
    return mask & NSDragOperationGeneric;                  /* anything else means to the system that nobody takes it */
}

static LnvDropInput lnv_cocoai_input_(const LnvPlatform *p, const LnvPlatformWindow *w, LnvDropPhase phase)
{
    const struct LnvDropIn_ *d = p->drop_in;
    LnvDropInput in = lnv_drop_input_default();
    in.phase = phase;
    in.window_id = w->id;
    in.allowed = d->allowed;
    in.types = d->types.names;
    in.type_count = d->types.count;
    in.session = d->session;
    return in;
}

static void lnv_cocoai_place_(NSView *v, id<NSDraggingInfo> info, LnvDropInput *in)
{
    const NSPoint at = [v convertPoint:info.draggingLocation fromView:nil];    /* the view counts from the top, in points: DIP */
    const NSEventModifierFlags keys = NSEvent.modifierFlags;
    in->position = lnv_vec2((float)at.x, (float)at.y);
    if ((keys & NSEventModifierFlagShift) != 0u) in->mods |= LNV_MOD_SHIFT;
    if ((keys & NSEventModifierFlagControl) != 0u) in->mods |= LNV_MOD_CTRL;
    if ((keys & NSEventModifierFlagOption) != 0u) in->mods |= LNV_MOD_ALT;
    if ((keys & NSEventModifierFlagCommand) != 0u) in->mods |= LNV_MOD_SUPER;
}

static LnvDropReply lnv_cocoai_tell_(LnvPlatform *p, const LnvDropInput *in)
{
    struct LnvDropIn_ *d = p->drop_in;
    LnvDragAction allowed = d->allowed;
    LnvDropReply reply;
    reply.action = LNV_DRAG_ACTION_NONE;
    reply.type = 0u;
    d->fn(d->user, in, &reply);
    if (d->session != NULL && reply.action == LNV_DRAG_ACTION_MOVE) allowed |= LNV_DRAG_ACTION_MOVE;   /* other programs may not */
    /* Whoever has got nothing cannot have moved it: that program would delete it. */
    if ((reply.action & allowed) != reply.action || (reply.action & (reply.action - 1u)) != 0u || reply.type >= d->types.count ||
        in->result != LNV_OK) {
        reply.action = LNV_DRAG_ACTION_NONE;
    }
    return reply;
}

/* The application may run now. NULL: it must not. */
static LnvPlatform *lnv_cocoai_begin_(NSView *v)
{
    LnvPlatformWindow *w = lnv_cocoai_window_of_(v);
    LnvPlatform *p = w != NULL ? w->platform : NULL;
    if (p == NULL || p->drop_in == NULL || p->drop_in->fn == NULL || p->drop_in->busy || w->deferred_destroy) return NULL;
    [v retain];
    p->drop_in->busy = true;
    lnv_platform_call_out_(p, true);
    return p;
}

static void lnv_cocoai_end_(LnvPlatform *p, NSView *v)
{
    lnv_platform_call_back_(p, true);
    p->drop_in->busy = false;
    [v release];
    /* What it has changed wants to be drawn. We are inside AppKit's own search for events, which goes on until there is one; a drag of our own
     * holds that up until it is over, and then there is the live callback. */
    if (p->in_drag_modal) lnv_platform_drag_frame_(p);
    else lnv_platform_wake(p);
}

static LnvDropReply lnv_cocoai_over_(LnvPlatform *p, NSView *v, id<NSDraggingInfo> info)
{
    const LnvPlatformWindow *w = lnv_cocoai_window_of_(v);
    LnvDropReply none;
    LnvDropInput in;
    none.action = LNV_DRAG_ACTION_NONE;
    none.type = 0u;
    if (p->drop_in->over != v || w == NULL || w->deferred_destroy) return none;
    lnv_cocoai_look_(p, info);
    if (p->drop_in->types.count == 0u || p->drop_in->allowed == LNV_DRAG_ACTION_NONE) return none;
    in = lnv_cocoai_input_(p, w, LNV_DROP_PHASE_OVER);
    lnv_cocoai_place_(v, info, &in);
    return lnv_cocoai_tell_(p, &in);
}

static void lnv_cocoai_leave_(LnvPlatform *p, NSView *v)
{
    const LnvPlatformWindow *w = lnv_cocoai_window_of_(v);
    LnvDropInput in;
    if (p->drop_in->over != v) return;
    p->drop_in->over = nil;
    if (w == NULL || w->deferred_destroy) return;          /* the application has closed it */
    in = lnv_cocoai_input_(p, w, LNV_DROP_PHASE_LEAVE);
    (void)lnv_cocoai_tell_(p, &in);
}

static LnvDragAction lnv_cocoai_drop_(LnvPlatform *p, NSView *v, id<NSDraggingInfo> info)
{
    struct LnvDropIn_ *d = p->drop_in;
    LnvDropReply reply = lnv_cocoai_over_(p, v, info);
    const LnvPlatformWindow *w = lnv_cocoai_window_of_(v);
    LnvDropInput in;
    LnvTransferFiles_ files;
    NSData *data = nil;
    if (reply.action == LNV_DRAG_ACTION_NONE || w == NULL || w->deferred_destroy) {
        lnv_cocoai_leave_(p, v);
        return LNV_DRAG_ACTION_NONE;
    }
    in = lnv_cocoai_input_(p, w, LNV_DROP_PHASE_DROP);
    lnv_cocoai_place_(v, info, &in);
    memset(&files, 0, sizeof(files));
    in.type = d->types.names[reply.type];
    if (d->session == NULL) in.result = lnv_cocoa_board_read_(info.draggingPasteboard, in.type, &data);
    if (in.result == LNV_OK && data != nil && strcmp(in.type, "text/uri-list") == 0) {
        in.result = p->clip_conv->list_decode(p->allocator, (const uint8_t *)data.bytes, (size_t)data.length, false, &files);
    }
    if (in.result != LNV_OK) {
        LNV_LOG_WARNF(p->ctx, "platform", "drop: '%s': the program that has it gives nothing that can be used (%s)", in.type, lnv_result_name(in.result));
    } else if (data != nil) {
        in.data = data.length > 0u ? (const uint8_t *)data.bytes : NULL;
        in.data_size = (size_t)data.length;
        if (in.data != NULL && strncmp(in.type, "text/", 5u) == 0) {       /* text ends at the first NUL, as everywhere */
            const void *nul = memchr(in.data, 0, in.data_size);
            if (nul != NULL) in.data_size = (size_t)((const uint8_t *)nul - in.data);
        }
        in.files = files.paths;
        in.file_count = files.count;
        in.skipped = files.skipped;
    }
    d->over = nil;
    w = lnv_cocoai_window_of_(v);
    if (w == NULL || w->deferred_destroy) reply.action = LNV_DRAG_ACTION_NONE;       /* closed while that program made the content */
    else reply = lnv_cocoai_tell_(p, &in);
    lnv_transfer_files_free_(p->allocator, &files);
    return reply.action;
}

/* ==== NSDraggingDestination ======================================================================================== */

static NSDragOperation lnv_cocoai_entered_m_(NSView *self, SEL cmd, id<NSDraggingInfo> info)
{
    LnvPlatform *p = lnv_cocoai_begin_(self);
    NSDragOperation op;
    struct LnvDropIn_ *d;
    (void)cmd;
    if (p == NULL) return NSDragOperationNone;
    d = p->drop_in;
    if (d->over != nil) lnv_cocoai_leave_(p, d->over);     /* the last one has not said good-bye */
    d->over = self;
    /* The source of another program is nil here. */
    d->session = info.draggingSource != nil && p->active_drag_payload != NULL ? p->active_drag_payload->session : NULL;
    lnv_cocoa_board_types_(p, info.draggingPasteboard, &d->types);
    d->files = d->types.count > 0u && strcmp(d->types.names[0], "text/uri-list") == 0;
    op = lnv_cocoai_operation_(info, lnv_cocoai_over_(p, self, info).action);
    lnv_cocoai_end_(p, self);
    return op;
}

static NSDragOperation lnv_cocoai_updated_m_(NSView *self, SEL cmd, id<NSDraggingInfo> info)
{
    LnvPlatform *p = lnv_cocoai_begin_(self);
    NSDragOperation op;
    (void)cmd;
    if (p == NULL) return NSDragOperationNone;
    op = lnv_cocoai_operation_(info, lnv_cocoai_over_(p, self, info).action);
    lnv_cocoai_end_(p, self);
    return op;
}

/* Left, given up, or over without a drop: AppKit has two ways to say so. */
static void lnv_cocoai_left_m_(NSView *self, SEL cmd, id<NSDraggingInfo> info)
{
    LnvPlatform *p = lnv_cocoai_begin_(self);
    (void)cmd;
    (void)info;
    if (p == NULL) return;
    lnv_cocoai_leave_(p, self);
    lnv_cocoai_end_(p, self);
}

static BOOL lnv_cocoai_perform_m_(NSView *self, SEL cmd, id<NSDraggingInfo> info)
{
    LnvPlatform *p = lnv_cocoai_begin_(self);
    LnvDragAction action;
    (void)cmd;
    if (p == NULL) return NO;
    action = lnv_cocoai_drop_(p, self, info);
    lnv_cocoai_end_(p, self);
    return action != LNV_DRAG_ACTION_NONE;
}

static NSView *lnv_cocoai_hit_m_(NSView *self, SEL cmd, NSPoint at)
{
    (void)self;
    (void)cmd;
    (void)at;
    return nil;
}

static BOOL lnv_cocoai_flipped_m_(NSView *self, SEL cmd)
{
    (void)self;
    (void)cmd;
    return YES;
}

/* ==== Windows ====================================================================================================== */

/* Another copy of Lunivect in this process has a class of its own. */
static Class lnv_cocoai_class_(void)
{
    static Class made;
    char name[48];
    const char *op = "Q@:@", *flag = OBJC_BOOL_IS_BOOL ? "B@:@" : "c@:@";
    Class c;
    if (made != Nil) return made;
    (void)snprintf(name, sizeof(name), "LnvDropView_%p", (const void *)&made);
    c = objc_allocateClassPair([NSView class], name, 0u);
    if (c == Nil) return Nil;
    (void)class_addIvar(c, lnv_cocoai_window_, sizeof(void *), 3u, "^v");
    (void)class_addMethod(c, @selector(draggingEntered:), (IMP)(void (*)(void))lnv_cocoai_entered_m_, op);
    (void)class_addMethod(c, @selector(draggingUpdated:), (IMP)(void (*)(void))lnv_cocoai_updated_m_, op);
    (void)class_addMethod(c, @selector(draggingExited:), (IMP)(void (*)(void))lnv_cocoai_left_m_, "v@:@");
    (void)class_addMethod(c, @selector(draggingEnded:), (IMP)(void (*)(void))lnv_cocoai_left_m_, "v@:@");
    (void)class_addMethod(c, @selector(performDragOperation:), (IMP)(void (*)(void))lnv_cocoai_perform_m_, flag);
    (void)class_addMethod(c, @selector(hitTest:), (IMP)(void (*)(void))lnv_cocoai_hit_m_, "@@:{CGPoint=dd}");
    (void)class_addMethod(c, @selector(isFlipped), (IMP)(void (*)(void))lnv_cocoai_flipped_m_, OBJC_BOOL_IS_BOOL ? "B@:" : "c@:");
    objc_registerClassPair(c);
    made = c;
    return c;
}

static NSView *lnv_cocoai_view_of_(const LnvPlatform *p, const LnvPlatformWindow *w)
{
    for (NSView *v in lnv_cocoa_nswindow_(w).contentView.subviews) {
        if ([v isMemberOfClass:p->drop_in->view_class]) return v;
    }
    return nil;
}

static LnvResult lnv_cocoai_window_on_(LnvPlatform *p, LnvPlatformWindow *w)
{
    NSView *content = lnv_cocoa_nswindow_(w).contentView;
    NSView *v;
    if (content == nil || lnv_cocoai_view_of_(p, w) != nil) return LNV_OK;
    v = [[p->drop_in->view_class alloc] initWithFrame:content.bounds];
    if (v == nil) return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "drop: out of memory");
    v.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    (void)object_setInstanceVariable(v, lnv_cocoai_window_, w);
    /* "public.data" is the family of nearly everything that the system knows. */
    [v registerForDraggedTypes:@[ @"public.data", @"public.url", NSPasteboardTypeString, NSPasteboardTypeFileURL, LNV_COCOA_DRAG_MARK_ ]];
    [content addSubview:v];
    [v release];
    return LNV_OK;
}

static void lnv_cocoai_window_off_(LnvPlatform *p, const LnvPlatformWindow *w)
{
    NSView *v = lnv_cocoai_view_of_(p, w);
    if (v == nil) return;
    if (p->drop_in->over == v) p->drop_in->over = nil;
    (void)object_setInstanceVariable(v, lnv_cocoai_window_, NULL);         /* AppKit can hold it for a while */
    [v unregisterDraggedTypes];
    [v removeFromSuperview];
}

static LnvResult lnv_cocoai_drop_window_(LnvPlatform *p, LnvPlatformWindow *w, bool on)
{
    LnvResult r = LNV_OK;
    @autoreleasepool {
        if (w != NULL) {
            if (on) r = lnv_cocoai_window_on_(p, w);
            else lnv_cocoai_window_off_(p, w);
        } else {
            for (w = p->windows; w != NULL; w = w->next) lnv_cocoai_window_off_(p, w);
            lnv_free(p->allocator, p->drop_in, sizeof(struct LnvDropIn_), LNV_ALIGNOF(struct LnvDropIn_));
            p->drop_in = NULL;
            p->drop_window = NULL;
            SDL_SetEventEnabled(SDL_EVENT_DROP_FILE, true);
            SDL_SetEventEnabled(SDL_EVENT_DROP_TEXT, true);
        }
    }
    return r;
}

LnvResult lnv_cocoa_set_drop_handler_(LnvPlatform *p, LnvDropFn fn, void *user, const char *name)
{
    LnvPlatformWindow *w;
    LnvResult r = LNV_OK;
    if (fn == NULL) return p->drop_in != NULL ? lnv_cocoai_drop_window_(p, NULL, false) : LNV_OK;
    if (p->drop_in == NULL) {
        const Class view_class = lnv_cocoai_class_();
        if (view_class != Nil) p->drop_in = (struct LnvDropIn_ *)lnv_alloc(p->allocator, sizeof(struct LnvDropIn_), LNV_ALIGNOF(struct LnvDropIn_));
        if (p->drop_in == NULL) return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", name);
        memset(p->drop_in, 0, sizeof(struct LnvDropIn_));
        p->drop_in->fn = fn;
        p->drop_in->user = user;
        p->drop_in->view_class = view_class;
        p->clip_conv = lnv_clip_conv_();
        p->drop_window = lnv_cocoai_drop_window_;
        SDL_SetEventEnabled(SDL_EVENT_DROP_FILE, false);   /* where our view ends, nobody else is to take it */
        SDL_SetEventEnabled(SDL_EVENT_DROP_TEXT, false);
        for (w = p->windows; w != NULL && r == LNV_OK; w = w->next) r = lnv_cocoai_drop_window_(p, w, true);
        if (r != LNV_OK) {
            (void)lnv_cocoai_drop_window_(p, NULL, false);
            return r;
        }
    }
    p->drop_in->fn = fn;
    p->drop_in->user = user;
    return LNV_OK;
}

#endif /* __APPLE__ && LNV_PLATFORM_HAS_SDL3 && TARGET_OS_OSX */
