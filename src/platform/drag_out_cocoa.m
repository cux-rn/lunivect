/*
 * Lunivect Platform - native macOS Cocoa outgoing drag-and-drop (RFC-0026 §4.2).
 * SPDX-License-Identifier: MIT
 *
 * Compiled with -fno-objc-arc (manual reference counting) and weak-linked against
 * UniformTypeIdentifiers (-weak_framework UniformTypeIdentifiers). Uses
 * [NSView beginDraggingSessionWithItems:event:source:] and reuses the shared MIME -> UTI
 * mapper from clip_types_apple.m.
 *
 * Concurrency & lifetime protocol (RFC-0026 §4.2 #2):
 *   - Without an offer and a session, the ObjC objects hold ONLY a refcounted LnvDragShell_ * (never
 *     LnvPlatform * or LnvAllocator *), and the drag goes on after lnv_platform_start_drag has returned.
 *   - With one of them (RFC-0040 section 6.2, offer_cocoa.m) lnv_platform_start_drag waits for the end,
 *     and they hold the platform until then.
 *   - draggingSession:endedAtPoint:operation: writes completion into the mutex-protected pending
 *     slot and posts the SDL wake event; platform-thread consumes once in pump().
 *
 * Untested locally on macOS; validated via macOS CI and manual drag testing.
 */
#include "platform_internal.h"

#if defined(__APPLE__)
#  include <TargetConditionals.h>
#endif

#if defined(__APPLE__) && defined(TARGET_OS_OSX) && TARGET_OS_OSX

#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>
#include <SDL3/SDL.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "offer_cocoa.h"

static NSData *lnv_cocoa_drag_give_(void *user, const char *canon, NSString *uti)
{
    LnvDragShell_ *shell = (LnvDragShell_ *)user;
    uint8_t *bytes = NULL;
    size_t len = 0u;
    NSData *data;
    if (lnv_drag_shell_is_cancel_requested_(shell) || !lnv_drag_shell_copy_format_malloc_(shell, canon, &bytes, &len)) return nil;
    data = lnv_cocoa_board_out_(uti, bytes, len);
    free(bytes);
    return data;
}

static void lnv_cocoa_drag_let_go_(void *user) { lnv_drag_shell_release_((LnvDragShell_ *)user); }

static LnvDragAction lnv_cocoa_op_to_action_(NSDragOperation op)
{
    if ((op & NSDragOperationMove) != 0u) return LNV_DRAG_ACTION_MOVE;
    if ((op & NSDragOperationLink) != 0u) return LNV_DRAG_ACTION_LINK;
    if ((op & (NSDragOperationCopy | NSDragOperationGeneric)) != 0u) return LNV_DRAG_ACTION_COPY;
    return LNV_DRAG_ACTION_NONE;
}

static NSDragOperation lnv_cocoa_actions_to_ops_(LnvDragAction mask)
{
    NSDragOperation ops = NSDragOperationNone;
    if ((mask & LNV_DRAG_ACTION_COPY) != 0u) ops |= NSDragOperationCopy;
    if ((mask & LNV_DRAG_ACTION_MOVE) != 0u) ops |= NSDragOperationMove;
    if ((mask & LNV_DRAG_ACTION_LINK) != 0u) ops |= NSDragOperationLink;
    return ops;
}

@interface LnvCocoaDragSource_ : NSObject <NSDraggingSource> {
@private
    LnvDragShell_ *_shell;
    NSDragOperation _allowedOps;
    LnvCocoaGiver_ *_provider;
    NSDraggingSession *_session;
    NSInteger _srcWindowNumber;
    bool _hasUpEvent;
    NSEventType _upEventType;
    NSUInteger _btnMask;
    bool _selfRetained;
    bool _begun;
    bool _escWanted;
    NSEvent *_esc;                     /* from us, and perhaps still in the queue */
@public
    LnvPlatform *platform;             /* with an offer or a session, until the drag has ended; else NULL */
    LnvDragPayload_ *payload;          /* the same */
    LnvDragOutEventData end;
    bool released;                     /* the button has come up before the drag was given up; `end` says where */
    bool ended;
}
- (instancetype)initWithShell:(LnvDragShell_ *)shell
                   allowedOps:(NSDragOperation)allowedOps
                     provider:(LnvCocoaGiver_ *)provider
              srcWindowNumber:(NSInteger)srcWindowNumber
                   hasUpEvent:(bool)hasUpEvent
                  upEventType:(NSEventType)upEventType
                      btnMask:(NSUInteger)btnMask;
- (void)setActiveSession:(NSDraggingSession *)session;
- (void)markSelfRetained;
- (void)cancelVisualFeedback;
- (void)pressEsc;
@end

@implementation LnvCocoaDragSource_

- (instancetype)initWithShell:(LnvDragShell_ *)shell
                   allowedOps:(NSDragOperation)allowedOps
                     provider:(LnvCocoaGiver_ *)provider
              srcWindowNumber:(NSInteger)srcWindowNumber
                   hasUpEvent:(bool)hasUpEvent
                  upEventType:(NSEventType)upEventType
                      btnMask:(NSUInteger)btnMask
{
    self = [super init];
    if (self != nil) {
        _shell = shell;
        if (_shell != NULL) lnv_drag_shell_retain_(_shell);
        _allowedOps = allowedOps;
        _provider = [provider retain];
        _session = nil;
        _srcWindowNumber = srcWindowNumber;
        _hasUpEvent = hasUpEvent;
        _upEventType = upEventType;
        _btnMask = btnMask;
        _selfRetained = false;
    }
    return self;
}

- (void)dealloc
{
    _session = nil;
    [_esc release];
    [_provider release];
    _provider = nil;
    if (_shell != NULL) {
        lnv_drag_shell_release_(_shell);
        _shell = NULL;
    }
    [super dealloc];
}

- (void)setActiveSession:(NSDraggingSession *)session
{
    _session = session;
}

- (void)markSelfRetained
{
    if (!_selfRetained) {
        _selfRetained = true;
        [self retain];
    }
}

- (void)cancelVisualFeedback
{
    if (_session != nil) {
        _session.animatesToStartingPositionsOnCancelOrFail = NO;
    }
}

/* AppKit has no function that ends a drag. What the user would do does it: an Esc, which AppKit takes from our own queue while the button is
 * down. Before the drag has begun it would not look there, and the application would get the key. */
- (void)pressEsc
{
    if (!_begun) {
        _escWanted = true;
    } else if (_esc == nil && !released && !ended) {
        _esc = [[NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint modifierFlags:0
                                timestamp:[[NSProcessInfo processInfo] systemUptime] windowNumber:0 context:nil
                               characters:@"\033" charactersIgnoringModifiers:@"\033" isARepeat:NO keyCode:53] retain];
        if (_esc != nil) [NSApp postEvent:_esc atStart:YES];
    }
}

/* Nobody has wanted it: nobody is to get it now. */
- (void)takeEscBack
{
    NSEvent *first;
    if (_esc == nil) return;
    first = [NSApp nextEventMatchingMask:NSEventMaskKeyDown untilDate:[NSDate distantPast] inMode:NSDefaultRunLoopMode dequeue:NO];
    if (first != nil && first.keyCode == 53u && first.windowNumber == 0 && fabs(first.timestamp - _esc.timestamp) < 0.001) {
        (void)[NSApp nextEventMatchingMask:NSEventMaskKeyDown untilDate:[NSDate distantPast] inMode:NSDefaultRunLoopMode dequeue:YES];
    }
    [_esc release];
    _esc = nil;
}

- (void)draggingSession:(NSDraggingSession *)session willBeginAtPoint:(NSPoint)screenPoint
{
    (void)session;
    (void)screenPoint;
    _begun = true;
    if (_escWanted) [self pressEsc];
}

- (NSDragOperation)draggingSession:(NSDraggingSession *)session
sourceOperationMaskForDraggingContext:(NSDraggingContext)context
{
    (void)session;
    if (_shell == NULL || lnv_drag_shell_is_cancel_requested_(_shell)) {
        return NSDragOperationNone;
    }
    /* Our own windows know from the session what is allowed, and answer with what they really do; what is missing here they could not say. */
    if (platform != NULL && payload->session != NULL && context == NSDraggingContextWithinApplication) {
        return NSDragOperationCopy | NSDragOperationMove | NSDragOperationLink | NSDragOperationGeneric;
    }
    return _allowedOps;
}

/* Where the button came up. AppKit tells the source before whoever gets the drag. */
- (void)draggingSession:(NSDraggingSession *)session movedToPoint:(NSPoint)screenPoint
{
    NSWindow *there, *source;
    (void)screenPoint;
    if (released || (_btnMask != 0u && ([NSEvent pressedMouseButtons] & _btnMask) != 0u)) return;
    if (_shell == NULL || lnv_drag_shell_is_cancel_requested_(_shell)) return;
    released = true;
    there = lnv_cocoa_window_at_([NSEvent mouseLocation]);
    source = [NSApp windowWithWindowNumber:_srcWindowNumber];
    end.dropped = true;
    end.outside = there == nil;
    end.x = end.y = NAN;
    if (source != nil) {
        NSView *view = [source contentView];
        const NSPoint at = [view convertPoint:[source convertPointFromScreen:[NSEvent mouseLocation]] fromView:nil];
        end.x = (float)at.x;
        end.y = (float)([view isFlipped] ? at.y : [view bounds].size.height - at.y);
    }
    if (platform != NULL) payload->cocoa_new->released(platform, payload, there, session);
}

- (void)draggingSession:(NSDraggingSession *)session
           endedAtPoint:(NSPoint)screenPoint
              operation:(NSDragOperation)operation
{
    bool cancelled = (_shell != NULL && lnv_drag_shell_is_cancel_requested_(_shell));
    LnvDragAction action = cancelled ? LNV_DRAG_ACTION_NONE : lnv_cocoa_op_to_action_(operation);
    bool accepted = (!cancelled && action != LNV_DRAG_ACTION_NONE);
    uint32_t wake_type = 0u;

    (void)session;
    _session = nil;
    ended = true;
    [self takeEscBack];
    end.action = action;
    end.accepted = accepted;
    if (accepted) end.dropped = true;
    /* AppKit swallows mouse-up inside the drag session; synthesize the matching release on the
     * source window so SDL resets button state (stale release stays filtered by platform.c). */
    if (_srcWindowNumber > 0 && _hasUpEvent && _btnMask != 0u && NSApp != nil &&
        ([NSEvent pressedMouseButtons] & _btnMask) == 0u) {
        NSWindow *srcWin = [NSApp windowWithWindowNumber:_srcWindowNumber];
        if (srcWin != nil) {
            NSPoint locInWin = [srcWin convertPointFromScreen:screenPoint];
            NSEvent *upEv = [NSEvent mouseEventWithType:_upEventType
                                               location:locInWin
                                          modifierFlags:[NSEvent modifierFlags]
                                              timestamp:[[NSProcessInfo processInfo] systemUptime]
                                           windowNumber:_srcWindowNumber
                                                context:nil
                                            eventNumber:0
                                             clickCount:1
                                               pressure:0.0f];
            if (upEv != nil) {
                [srcWin postEvent:upEv atStart:NO];
            }
        }
    }
    if (platform == NULL && _shell != NULL &&
        lnv_drag_shell_set_pending_complete_(_shell, action, LNV_OK, accepted, &wake_type) &&
        wake_type != 0u) {
        SDL_Event wakeEv;
        SDL_zero(wakeEv);
        wakeEv.type = wake_type;
        (void)SDL_PushEvent(&wakeEv);
    }
    if (_selfRetained) {
        _selfRetained = false;
        [self autorelease];
    }
}

@end

typedef struct LnvCocoaDragState_ {
    uint32_t wake_type;
    id event_monitor;
    NSMapTable *last_press_events;
    LnvDragShell_ *active_shell;
    LnvCocoaDragSource_ *active_source;
} LnvCocoaDragState_;

static bool lnv_cocoa_is_valid_press_event_(NSEvent *ev)
{
    NSEventType t;
    if (ev == nil) return false;
    t = [ev type];
    return t == NSEventTypeLeftMouseDown ||
           t == NSEventTypeLeftMouseDragged ||
           t == NSEventTypeRightMouseDown ||
           t == NSEventTypeRightMouseDragged ||
           t == NSEventTypeOtherMouseDown ||
           t == NSEventTypeOtherMouseDragged ||
           t == NSEventTypeTabletPoint;
}

static bool lnv_cocoa_is_mouse_up_event_(NSEvent *ev)
{
    NSEventType t;
    if (ev == nil) return false;
    t = [ev type];
    return t == NSEventTypeLeftMouseUp ||
           t == NSEventTypeRightMouseUp ||
           t == NSEventTypeOtherMouseUp;
}

static bool lnv_cocoa_event_button_pressed_(NSEvent *ev, bool *out_has_up,
                                            NSEventType *out_up_type,
                                            NSUInteger *out_btn_mask)
{
    NSEventType t;
    NSUInteger pressed;
    *out_has_up = false;
    *out_up_type = NSEventTypeLeftMouseUp;
    *out_btn_mask = 0u;
    if (ev == nil) return false;
    t = [ev type];
    pressed = [NSEvent pressedMouseButtons];
    if (t == NSEventTypeLeftMouseDown || t == NSEventTypeLeftMouseDragged) {
        *out_has_up = true;
        *out_up_type = NSEventTypeLeftMouseUp;
        *out_btn_mask = ((NSUInteger)1u) << 0u;
        return (pressed & *out_btn_mask) != 0u;
    }
    if (t == NSEventTypeRightMouseDown || t == NSEventTypeRightMouseDragged) {
        *out_has_up = true;
        *out_up_type = NSEventTypeRightMouseUp;
        *out_btn_mask = ((NSUInteger)1u) << 1u;
        return (pressed & *out_btn_mask) != 0u;
    }
    if (t == NSEventTypeOtherMouseDown || t == NSEventTypeOtherMouseDragged) {
        NSInteger bn = [ev buttonNumber];
        if (bn >= 0 && (size_t)bn < sizeof(NSUInteger) * 8u) {
            *out_has_up = true;
            *out_up_type = NSEventTypeOtherMouseUp;
            *out_btn_mask = ((NSUInteger)1u) << (NSUInteger)bn;
            return (pressed & *out_btn_mask) != 0u;
        }
        return false;
    }
    if (t == NSEventTypeTabletPoint) {
        return pressed != 0u;
    }
    return false;
}

static NSString *lnv_cocoa_build_text_snippet_(LnvDragShell_ *shell)
{
    char *textUtf8 = NULL;
    size_t textLen = 0u;
    NSString *raw;
    NSMutableString *clean;
    NSCharacterSet *ws;
    NSString *trimmed;
    NSUInteger count = 0u;
    NSUInteger pos = 0u;
    NSUInteger maxChars = 32u;

    if (!lnv_drag_shell_copy_text_malloc_(shell, &textUtf8, &textLen) ||
        textUtf8 == NULL || textLen == 0u) {
        free(textUtf8);
        return nil;
    }
    raw = [[NSString alloc] initWithBytes:textUtf8 length:(NSUInteger)textLen encoding:NSUTF8StringEncoding];
    free(textUtf8);
    if (raw == nil) return nil;
    clean = [raw mutableCopy];
    [raw release];
    if (clean == nil) return nil;
    [clean replaceOccurrencesOfString:@"\r" withString:@" " options:0 range:NSMakeRange(0u, [clean length])];
    [clean replaceOccurrencesOfString:@"\n" withString:@" " options:0 range:NSMakeRange(0u, [clean length])];
    [clean replaceOccurrencesOfString:@"\t" withString:@" " options:0 range:NSMakeRange(0u, [clean length])];
    ws = [NSCharacterSet whitespaceAndNewlineCharacterSet];
    trimmed = [clean stringByTrimmingCharactersInSet:ws];
    [clean release];
    if (trimmed == nil || [trimmed length] == 0u) return nil;
    while (pos < [trimmed length] && count < maxChars) {
        NSRange seq = [trimmed rangeOfComposedCharacterSequenceAtIndex:pos];
        pos = NSMaxRange(seq);
        count++;
    }
    if (pos < [trimmed length]) {
        return [[trimmed substringToIndex:pos] stringByAppendingString:@"\xE2\x80\xA6"];
    }
    return trimmed;
}

static NSImage *lnv_cocoa_build_default_image_(LnvDragShell_ *shell,
                                               NSString *firstFilePath,
                                               CGFloat *outW, CGFloat *outH,
                                               CGFloat *outHx, CGFloat *outHy)
{
    NSString *snippet;

    if (firstFilePath != nil && [firstFilePath length] > 0u) {
        NSImage *sysIcon = [[NSWorkspace sharedWorkspace] iconForFile:firstFilePath];
        if (sysIcon != nil) {
            NSImage *iconCopy = [sysIcon copy];
            if (iconCopy != nil) {
                NSSize iconSize = NSMakeSize(32.0, 32.0);
                [iconCopy setSize:iconSize];
                *outW = iconSize.width;
                *outH = iconSize.height;
                *outHx = iconSize.width * 0.5;
                *outHy = iconSize.height * 0.5;
                return [iconCopy autorelease];
            }
        }
    }

    snippet = lnv_cocoa_build_text_snippet_(shell);
    if (snippet != nil) {
        NSFont *font = [NSFont systemFontOfSize:13.0];
        NSMutableParagraphStyle *para = [[NSMutableParagraphStyle alloc] init];
        NSDictionary<NSAttributedStringKey, id> *attrs;
        NSSize textSize;
        CGFloat padX = 10.0;
        CGFloat padY = 5.0;
        CGFloat imgW;
        CGFloat imgH;
        NSImage *pill;

        [para setLineBreakMode:NSLineBreakByTruncatingTail];
        attrs = [NSDictionary dictionaryWithObjectsAndKeys:
                     font, NSFontAttributeName,
                     [NSColor labelColor], NSForegroundColorAttributeName,
                     para, NSParagraphStyleAttributeName,
                     nil];
        [para release];
        textSize = [snippet sizeWithAttributes:attrs];
        imgW = ceil(textSize.width) + padX * 2.0;
        if (imgW < 32.0) imgW = 32.0;
        if (imgW > 240.0) imgW = 240.0;
        imgH = ceil(textSize.height) + padY * 2.0;
        if (imgH < 24.0) imgH = 24.0;
        pill = [NSImage imageWithSize:NSMakeSize(imgW, imgH)
                              flipped:NO
                       drawingHandler:^BOOL(NSRect dstRect) {
                           NSRect box = NSInsetRect(dstRect, 0.5, 0.5);
                           NSBezierPath *path = [NSBezierPath bezierPathWithRoundedRect:box xRadius:6.0 yRadius:6.0];
                           NSRect textRect = NSMakeRect(padX, padY, dstRect.size.width - padX * 2.0,
                                                        dstRect.size.height - padY * 2.0);
                           [[NSColor colorWithCalibratedWhite:0.97 alpha:0.90] setFill];
                           [path fill];
                           [[NSColor colorWithCalibratedWhite:0.45 alpha:0.55] setStroke];
                           [path setLineWidth:1.0];
                           [path stroke];
                           [snippet drawInRect:textRect withAttributes:attrs];
                           return YES;
                       }];
        if (pill != nil) {
            *outW = imgW;
            *outH = imgH;
            *outHx = 12.0;
            *outHy = imgH * 0.5;
            return pill;
        }
    }

    {
        NSSize badgeSize = NSMakeSize(32.0, 32.0);
        NSImage *badge = [NSImage imageWithSize:badgeSize
                                        flipped:NO
                                 drawingHandler:^BOOL(NSRect dstRect) {
                                     NSRect box = NSInsetRect(dstRect, 1.5, 1.5);
                                     NSBezierPath *path =
                                         [NSBezierPath bezierPathWithRoundedRect:box xRadius:6.0 yRadius:6.0];
                                     [[NSColor colorWithCalibratedWhite:0.92 alpha:0.88] setFill];
                                     [path fill];
                                     [[NSColor colorWithCalibratedWhite:0.35 alpha:0.70] setStroke];
                                     [path setLineWidth:1.5];
                                     [path stroke];
                                     return YES;
                                 }];
        if (badge != nil) {
            *outW = badgeSize.width;
            *outH = badgeSize.height;
            *outHx = badgeSize.width * 0.5;
            *outHy = badgeSize.height * 0.5;
            return badge;
        }
    }
    *outW = 1.0;
    *outH = 1.0;
    *outHx = 0.0;
    *outHy = 0.0;
    return [[[NSImage alloc] initWithSize:NSMakeSize(1.0, 1.0)] autorelease];
}

static NSImage *lnv_cocoa_build_preview_image_(LnvDragShell_ *shell,
                                               NSString *firstFilePath,
                                               CGFloat backingScale,
                                               CGFloat *outW, CGFloat *outH,
                                               CGFloat *outHx, CGFloat *outHy,
                                               bool *outHasCustom)
{
    uint32_t pw = 0u, ph = 0u;
    int32_t hx = 0, hy = 0;
    uint8_t *rgba = NULL;
    size_t bytes = 0u;
    NSBitmapImageRep *rep;
    unsigned char *dst;
    NSImage *img;
    size_t px_count;
    size_t idx;
    CGFloat effScale = (backingScale > 0.0) ? backingScale : 1.0;
    CGFloat logicalW;
    CGFloat logicalH;
    CGFloat clampedHx;
    CGFloat clampedHy;

    *outHasCustom = false;
    if (!lnv_drag_shell_copy_preview_malloc_(shell, &pw, &ph, &hx, &hy, &rgba, &bytes) ||
        pw == 0u || ph == 0u || rgba == NULL) {
        free(rgba);
        *outHasCustom = true;
        return lnv_cocoa_build_default_image_(shell, firstFilePath, outW, outH, outHx, outHy);
    }

    logicalW = (CGFloat)pw / effScale;
    logicalH = (CGFloat)ph / effScale;
    rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
                                                  pixelsWide:(NSInteger)pw
                                                  pixelsHigh:(NSInteger)ph
                                               bitsPerSample:8
                                             samplesPerPixel:4
                                                    hasAlpha:YES
                                                    isPlanar:NO
                                              colorSpaceName:NSCalibratedRGBColorSpace
                                                 bytesPerRow:(NSInteger)((size_t)pw * 4u)
                                                bitsPerPixel:32];
    if (rep == nil) {
        free(rgba);
        *outHasCustom = true;
        return lnv_cocoa_build_default_image_(shell, firstFilePath, outW, outH, outHx, outHy);
    }
    dst = [rep bitmapData];
    px_count = (size_t)pw * (size_t)ph;
    if (dst != NULL && bytes >= px_count * 4u) {
        /* Premultiply straight-alpha RGBA8 for standard AppKit bitmapData layout. */
        for (idx = 0u; idx < px_count; ++idx) {
            uint32_t r = (uint32_t)rgba[idx * 4u + 0u];
            uint32_t g = (uint32_t)rgba[idx * 4u + 1u];
            uint32_t b = (uint32_t)rgba[idx * 4u + 2u];
            uint32_t a = (uint32_t)rgba[idx * 4u + 3u];
            dst[idx * 4u + 0u] = (unsigned char)((r * a + 127u) / 255u);
            dst[idx * 4u + 1u] = (unsigned char)((g * a + 127u) / 255u);
            dst[idx * 4u + 2u] = (unsigned char)((b * a + 127u) / 255u);
            dst[idx * 4u + 3u] = (unsigned char)a;
        }
    }
    free(rgba);
    [rep setSize:NSMakeSize(logicalW, logicalH)];

    img = [[NSImage alloc] initWithSize:NSMakeSize(logicalW, logicalH)];
    if (img == nil) {
        [rep release];
        *outHasCustom = true;
        return lnv_cocoa_build_default_image_(shell, firstFilePath, outW, outH, outHx, outHy);
    }
    [img addRepresentation:rep];
    [rep release];

    /* Hotspot arrives in DIP (points); clamp to [0, max(0, logicalSize - 1)] like Win32. */
    clampedHx = (CGFloat)hx;
    clampedHy = (CGFloat)hy;
    if (clampedHx < 0.0) clampedHx = 0.0;
    if (logicalW >= 1.0 && clampedHx > logicalW - 1.0) clampedHx = logicalW - 1.0;
    if (logicalW < 1.0) clampedHx = 0.0;
    if (clampedHy < 0.0) clampedHy = 0.0;
    if (logicalH >= 1.0 && clampedHy > logicalH - 1.0) clampedHy = logicalH - 1.0;
    if (logicalH < 1.0) clampedHy = 0.0;

    *outW = logicalW;
    *outH = logicalH;
    *outHx = clampedHx;
    *outHy = clampedHy;
    *outHasCustom = true;
    return [img autorelease];
}

static void lnv_cocoa_drag_clear_active_(LnvCocoaDragState_ *st)
{
    if (st == NULL) return;
    if (st->active_shell != NULL) {
        lnv_drag_shell_unbind_(st->active_shell);
        lnv_drag_shell_release_(st->active_shell);
        st->active_shell = NULL;
    }
    if (st->active_source != nil) {
        [st->active_source setActiveSession:nil];
        [st->active_source release];
        st->active_source = nil;
    }
}

void *lnv_cocoa_drag_init_(LnvPlatform *p, uint32_t wake_type)
{
    LnvCocoaDragState_ *st;
    if (p == NULL) return NULL;
    st = (LnvCocoaDragState_ *)lnv_alloc(p->allocator, sizeof(LnvCocoaDragState_),
                                         LNV_ALIGNOF(LnvCocoaDragState_));
    if (st == NULL) return NULL;
    memset(st, 0, sizeof(*st));
    st->wake_type = wake_type;
    @autoreleasepool {
        NSMapTable *pressEvents = [[NSMapTable weakToStrongObjectsMapTable] retain];
        NSEventMask mask = NSEventMaskLeftMouseDown | NSEventMaskLeftMouseDragged |
                           NSEventMaskLeftMouseUp | NSEventMaskRightMouseDown |
                           NSEventMaskRightMouseDragged | NSEventMaskRightMouseUp |
                           NSEventMaskOtherMouseDown | NSEventMaskOtherMouseDragged |
                           NSEventMaskOtherMouseUp | NSEventMaskTabletPoint;
        st->last_press_events = pressEvents;
        if (pressEvents != nil) {
            /* Capture only the NSMapTable (retained by the block copy), never st. */
            st->event_monitor = [NSEvent addLocalMonitorForEventsMatchingMask:mask
                                                                      handler:^NSEvent *(NSEvent *ev) {
                                                                          NSWindow *w = (ev != nil) ? [ev window] : nil;
                                                                          if (w != nil) {
                                                                              if (lnv_cocoa_is_mouse_up_event_(ev)) {
                                                                                  [pressEvents removeObjectForKey:w];
                                                                              } else if (lnv_cocoa_is_valid_press_event_(ev)) {
                                                                                  [pressEvents setObject:ev forKey:w];
                                                                              }
                                                                          }
                                                                          return ev;
                                                                      }];
        }
    }
    return st;
}

void lnv_cocoa_drag_destroy_(LnvPlatform *p, void *state)
{
    LnvCocoaDragState_ *st = (LnvCocoaDragState_ *)state;
    if (st == NULL) return;
    @autoreleasepool {
        if (st->event_monitor != nil) {
            [NSEvent removeMonitor:st->event_monitor];
            st->event_monitor = nil;
        }
        if (st->last_press_events != nil) {
            [st->last_press_events removeAllObjects];
            [st->last_press_events release];
            st->last_press_events = nil;
        }
        if (st->active_source != nil) {
            [st->active_source cancelVisualFeedback];
        }
        lnv_cocoa_drag_clear_active_(st);
    }
    lnv_free(p->allocator, st, sizeof(LnvCocoaDragState_), LNV_ALIGNOF(LnvCocoaDragState_));
}

void lnv_cocoa_drag_pump_(LnvPlatform *p, void *state)
{
    LnvCocoaDragState_ *st = (LnvCocoaDragState_ *)state;
    uint64_t drag_id = 0ull;
    LnvDragAction action = LNV_DRAG_ACTION_NONE;
    LnvResult res = LNV_OK;
    bool accepted = false;
    if (st == NULL || st->active_shell == NULL) return;
    if (lnv_drag_shell_take_pending_complete_(st->active_shell, &drag_id, &action, &res, &accepted)) {
        LnvDragOutEventData end;
        memset(&end, 0, sizeof(end));
        if (st->active_source != nil) end = st->active_source->end;
        end.drag_id = drag_id;
        end.action = action;
        end.result = res;
        end.accepted = accepted;
        lnv_platform_drag_settle_(p->active_drag_payload, &end);
        @autoreleasepool {
            lnv_cocoa_drag_clear_active_(st);
        }
        lnv_platform_drag_end_(p, &end);
    }
}

/* With an offer or a session: until the button is released, as on Windows. */
static void lnv_cocoa_drag_wait_(LnvPlatform *p, LnvCocoaDragState_ *st, LnvPlatformWindow *src, uint64_t drag_id, LnvDragPayload_ *payload)
{
    LnvCocoaDragSource_ *source = [st->active_source retain];
    LnvDragOutEventData end;
    p->in_drag_modal = true;
    p->drag_frame_ns = 0;
    lnv_platform_drag_emit_cancel_(p, src);
    payload->cocoa_new->run(p, &source->ended);
    p->in_drag_modal = false;
    end = source->end;
    end.drag_id = drag_id;
    if (payload->offer != NULL && payload->offer->files_result != LNV_OK) {
        memset(&end, 0, sizeof(end));
        end.drag_id = drag_id;
        end.result = payload->offer->files_result;         /* as if nothing was dropped */
    }
    lnv_platform_drag_settle_(payload, &end);
    source->platform = NULL;
    source->payload = NULL;
    [source release];
    lnv_cocoa_drag_clear_active_(st);
    lnv_platform_drag_end_(p, &end);
}

/* The drag is over, or has not begun. In the first case the payload is gone, so this takes only the functions that were in it. */
static void lnv_cocoa_offered_end_(const LnvCocoaDragNew_ *more, LnvCocoaGiver_ *offered)
{
    if (offered == nil) return;
    offered->user = NULL;              /* the system can keep it until the next drag */
    more->over();
}

static bool lnv_cocoa_add_type_mapping_(NSMutableArray<NSPasteboardType> *types,
                                        NSMutableDictionary<NSString *, NSString *> *utiToMime,
                                        NSString *uti,
                                        const char *mime)
{
    NSString *nsMime;
    if (uti == nil || mime == NULL || mime[0] == '\0') return false;
    if ([utiToMime objectForKey:uti] != nil) return true;
    nsMime = [NSString stringWithUTF8String:mime];
    if (nsMime == nil) return false;
    [utiToMime setObject:nsMime forKey:uti];
    [types addObject:uti];
    return true;
}

LnvResult lnv_cocoa_start_drag_(LnvPlatform *p, void *state, LnvPlatformWindow *src, uint64_t drag_id,
                                LnvDragPayload_ *payload, bool *out_is_sync)
{
    LnvCocoaDragState_ *st = (LnvCocoaDragState_ *)state;
    SDL_Window *sdlWin;
    LnvResult rc = LNV_OK;

    if (out_is_sync != NULL) *out_is_sync = false;
    if (st == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_start_drag: Cocoa drag state unavailable");
    }
    if (src == NULL || payload == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT,
                                  "lnv_platform_start_drag: missing source window or payload");
    }
    sdlWin = (SDL_Window *)lnv_sdl_window_handle_(src);
    if (sdlWin == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_start_drag: SDL window handle unavailable");
    }

    @autoreleasepool {
        SDL_PropertiesID props = SDL_GetWindowProperties(sdlWin);
        NSWindow *nsWin = (NSWindow *)SDL_GetPointerProperty(props, SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, NULL);
        NSView *view = (nsWin != nil) ? [nsWin contentView] : nil;
        NSEvent *triggerEv = (st->last_press_events != nil && nsWin != nil)
                                 ? [st->last_press_events objectForKey:nsWin]
                                 : nil;
        bool hasUpEvent = false;
        NSEventType upEventType = NSEventTypeLeftMouseUp;
        NSUInteger btnMask = 0u;
        CGFloat backingScale;
        NSString *firstFilePath = nil;
        LnvDragShell_ *shell;
        NSMutableArray<NSDraggingItem *> *dragItems;
        NSMutableArray<NSPasteboardType> *itemTypes;
        NSMutableDictionary<NSString *, NSString *> *utiToMime;
        char *mimeList = NULL;
        uint32_t mimeCount = 0u;
        char *filesBuf = NULL;
        uint32_t fileCount = 0u;
        LnvCocoaGiver_ *provider = nil;
        LnvCocoaGiver_ *offered = nil;     /* lives as long as the pool */
        const LnvCocoaDragNew_ *more = payload->cocoa_new;
        LnvCocoaDragSource_ *source = nil;
        NSImage *previewImg;
        CGFloat imgW = 1.0, imgH = 1.0, hx = 0.0, hy = 0.0;
        bool hasCustomPreview = false;
        NSPoint locInWin, locInView;
        NSRect dragFrame;
        NSDraggingSession *session;

        if (nsWin == nil || view == nil) {
            return lnv_platform_fail_(p, LNV_ERR_IO,
                                      "lnv_platform_start_drag: Cocoa NSWindow or contentView unavailable");
        }
        if (triggerEv == nil || [triggerEv window] != nsWin ||
            !lnv_cocoa_is_valid_press_event_(triggerEv) ||
            !lnv_cocoa_event_button_pressed_(triggerEv, &hasUpEvent, &upEventType, &btnMask)) {
            return lnv_platform_fail_(p, LNV_ERR_PRECONDITION,
                                      "lnv_platform_start_drag: requires an active pressed mouse/tablet NSEvent on the source window");
        }

        backingScale = [nsWin backingScaleFactor];
        if (backingScale <= 0.0) {
            backingScale = (src->scale > 0.0f) ? (CGFloat)src->scale : 1.0;
        }

        shell = lnv_drag_shell_create_(drag_id, payload, st->wake_type);
        if (shell == NULL) {
            return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_start_drag: out of memory");
        }

        dragItems = [NSMutableArray array];
        itemTypes = [NSMutableArray array];
        utiToMime = [NSMutableDictionary dictionary];

        /* 1. File URLs as native NSURL dragging items (Finder / Cocoa apps). */
        if (lnv_drag_shell_copy_files_malloc_(shell, &filesBuf, &fileCount) && filesBuf != NULL) {
            size_t off = 0u;
            uint32_t fi;
            for (fi = 0u; fi < fileCount; ++fi) {
                const char *fp = filesBuf + off;
                size_t flen = strlen(fp);
                NSString *nsPath = [NSString stringWithUTF8String:fp];
                off += flen + 1u;
                if (nsPath != nil) {
                    NSURL *url;
                    if (firstFilePath == nil) firstFilePath = nsPath;
                    url = [NSURL fileURLWithPath:nsPath];
                    if (url != nil) {
                        NSDraggingItem *di = [[NSDraggingItem alloc] initWithPasteboardWriter:url];
                        if (di != nil) {
                            [dragItems addObject:di];
                            [di release];
                        }
                    }
                }
            }
            free(filesBuf);
        }

        /* 2. Text & custom MIME items served lazily from OS-heap LnvDragShell_. */
        if (lnv_drag_shell_copy_mime_list_malloc_(shell, &mimeList, &mimeCount) && mimeList != NULL) {
            size_t off = 0u;
            uint32_t mi;
            for (mi = 0u; mi < mimeCount; ++mi) {
                const char *m = mimeList + off;
                size_t mlen = strlen(m);
                off += mlen + 1u;
                if (fileCount > 0u && strcmp(m, "text/uri-list") == 0) {
                    /* Native NSURL items already advertise file URLs. */
                    continue;
                }
                if (lnv_platform_mime_is_plain_utf8_(m)) {
                    NSString *strUti = lnv_cocoa_clip_uti_for_mime_("text/plain;charset=utf-8", false);
                    NSString *plainUti = lnv_cocoa_clip_uti_for_mime_("text/plain", true);
                    (void)lnv_cocoa_add_type_mapping_(itemTypes, utiToMime, strUti, m);
                    if (plainUti != nil && ![plainUti isEqualToString:strUti]) {
                        (void)lnv_cocoa_add_type_mapping_(itemTypes, utiToMime, plainUti, m);
                    }
                } else {
                    NSString *uti = lnv_cocoa_clip_uti_for_mime_(m, false);
                    (void)lnv_cocoa_add_type_mapping_(itemTypes, utiToMime, uti, m);
                }
            }
            free(mimeList);
        }

        if ([itemTypes count] > 0u) {
            NSPasteboardItem *pbItem = [[NSPasteboardItem alloc] init];
            provider = [[LnvCocoaGiver_ alloc] init];
            if (provider != nil) {
                provider->give = lnv_cocoa_drag_give_;
                provider->let_go = lnv_cocoa_drag_let_go_;
                provider->user = shell;
                provider->names = [utiToMime copy];
                lnv_drag_shell_retain_(shell);
            }
            if (pbItem != nil && provider != nil && [pbItem setDataProvider:provider forTypes:itemTypes]) {
                (void)[pbItem setData:[NSData data] forType:LNV_COCOA_DRAG_MARK_];
                NSDraggingItem *di = [[NSDraggingItem alloc] initWithPasteboardWriter:pbItem];
                if (di != nil) {
                    [dragItems addObject:di];
                    [di release];
                }
            }
            [pbItem release];
        }

        /* 3. An offer; what came before it has precedence for the same type. */
        if (payload->offer != NULL) {
            for (NSPasteboardItem *item in payload->cocoa_new->items(p, payload, &offered)) {
                NSDraggingItem *di = [[[NSDraggingItem alloc] initWithPasteboardWriter:item] autorelease];
                if (di != nil) [dragItems addObject:di];
            }
        }

        if ([dragItems count] == 0u) {
            lnv_cocoa_offered_end_(more, offered);
            [provider release];
            lnv_drag_shell_unbind_(shell);
            lnv_drag_shell_release_(shell);
            return lnv_platform_fail_(p, LNV_ERR_IO,
                                      "lnv_platform_start_drag: failed to construct Cocoa dragging items");
        }

        previewImg = lnv_cocoa_build_preview_image_(shell, firstFilePath, backingScale,
                                                    &imgW, &imgH, &hx, &hy, &hasCustomPreview);
        locInWin = [triggerEv locationInWindow];
        locInView = [view convertPoint:locInWin fromView:nil];
        if ([view isFlipped]) {
            dragFrame = NSMakeRect(locInView.x - hx, locInView.y - hy, imgW, imgH);
        } else {
            dragFrame = NSMakeRect(locInView.x - hx, locInView.y - (imgH - hy), imgW, imgH);
        }

        for (NSUInteger idx = 0u; idx < [dragItems count]; ++idx) {
            NSDraggingItem *di = [dragItems objectAtIndex:idx];
            if (idx == 0u && hasCustomPreview && previewImg != nil) {
                NSImage *capturedImg = previewImg;
                CGFloat capturedW = imgW;
                CGFloat capturedH = imgH;
                di.draggingFrame = dragFrame;
                di.imageComponentsProvider = ^NSArray<NSDraggingImageComponent *> *(void) {
                    NSDraggingImageComponent *comp =
                        [NSDraggingImageComponent draggingImageComponentWithKey:NSDraggingImageComponentIconKey];
                    comp.contents = capturedImg;
                    comp.frame = NSMakeRect(0.0, 0.0, capturedW, capturedH);
                    return @[comp];
                };
            } else {
                [di setDraggingFrame:dragFrame contents:(idx == 0u ? previewImg : nil)];
            }
        }

        source = [[LnvCocoaDragSource_ alloc]
            initWithShell:shell
               allowedOps:lnv_cocoa_actions_to_ops_(lnv_drag_shell_allowed_actions_(shell))
                 provider:provider
          srcWindowNumber:[nsWin windowNumber]
               hasUpEvent:hasUpEvent
              upEventType:upEventType
                  btnMask:btnMask];
        [provider release];
        if (source == nil) {
            lnv_cocoa_offered_end_(more, offered);
            lnv_drag_shell_unbind_(shell);
            lnv_drag_shell_release_(shell);
            return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_start_drag: out of memory");
        }

        session = [view beginDraggingSessionWithItems:dragItems event:triggerEv source:source];
        if (session == nil) {
            [source release];
            lnv_drag_shell_unbind_(shell);
            lnv_drag_shell_release_(shell);
            rc = lnv_platform_fail_(p, LNV_ERR_IO,
                                    "lnv_platform_start_drag: beginDraggingSessionWithItems returned nil");
        } else {
            [source setActiveSession:session];
            /* Keep source + provider alive until AppKit invokes endedAtPoint:operation:, even if
             * cancel_drag or lnv_platform_destroy unbinds shell->payload early. */
            [source markSelfRetained];
            st->active_shell = shell;
            st->active_source = source;
            if (payload->cocoa_new != NULL) {
                source->platform = p;
                source->payload = payload;
                lnv_cocoa_drag_wait_(p, st, src, drag_id, payload);
                if (out_is_sync != NULL) *out_is_sync = true;
            } else {
                lnv_platform_drag_emit_cancel_(p, src);
            }
        }
        lnv_cocoa_offered_end_(more, offered);
    }
    return rc;
}

LnvResult lnv_cocoa_cancel_drag_(LnvPlatform *p, void *state, uint64_t drag_id)
{
    LnvCocoaDragState_ *st = (LnvCocoaDragState_ *)state;
    LNV_UNUSED(p);
    if (st == NULL || st->active_shell == NULL || lnv_drag_shell_drag_id_(st->active_shell) != drag_id) {
        return LNV_ERR_NOT_FOUND;
    }
    @autoreleasepool {
        /* AppKit exposes no public NSDraggingSession -cancel selector. Mark cancel requested so
         * sourceOperationMaskForDraggingContext returns NSDragOperationNone (preventing Finder or
         * targets from moving/copying files), unbind payload so late data queries return empty,
         * and keep wake_type + active_drag_id alive until endedAtPoint:operation: finishes. */
        if (!lnv_drag_shell_is_cancel_requested_(st->active_shell)) [st->active_source pressEsc];
        lnv_drag_shell_request_cancel_(st->active_shell);
        if (st->active_source != nil) {
            [st->active_source cancelVisualFeedback];
        }
        lnv_drag_shell_unbind_payload_only_(st->active_shell);
    }
    return LNV_OK;
}

void lnv_cocoa_cleanup_drag_(LnvPlatform *p, void *state, uint64_t drag_id)
{
    LnvCocoaDragState_ *st = (LnvCocoaDragState_ *)state;
    LNV_UNUSED(p);
    LNV_UNUSED(drag_id);
    if (st == NULL) return;
    @autoreleasepool {
        if (st->active_shell != NULL) {
            lnv_drag_shell_request_cancel_(st->active_shell);
        }
        if (st->active_source != nil) {
            [st->active_source cancelVisualFeedback];
        }
        lnv_cocoa_drag_clear_active_(st);
    }
}

#endif /* __APPLE__ && TARGET_OS_OSX */
