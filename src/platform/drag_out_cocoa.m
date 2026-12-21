/*
 * Lunivect Platform - native macOS Cocoa outgoing drag-and-drop (RFC-0026 §4.2).
 * SPDX-License-Identifier: MIT
 *
 * Compiled with -fno-objc-arc (manual reference counting) and weak-linked against
 * UniformTypeIdentifiers (-weak_framework UniformTypeIdentifiers). Uses
 * [NSView beginDraggingSessionWithItems:event:source:] and reuses the shared MIME -> UTI
 * mapper from clipboard_cocoa.m.
 *
 * Concurrency & lifetime protocol (RFC-0026 §4.2 #2):
 *   - ObjC provider/source objects hold ONLY a refcounted LnvDragShell_ * (never LnvPlatform *
 *     or LnvAllocator *).
 *   - pasteboard:item:provideDataForType: copies requested bytes into an independent malloc
 *     buffer under lock via lnv_drag_shell_copy_format_malloc_, unlocks, wraps in NSData, and
 *     frees the malloc buffer immediately.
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

#include <stdlib.h>
#include <string.h>

@interface LnvCocoaDragProvider_ : NSObject <NSPasteboardItemDataProvider> {
@private
    LnvDragShell_ *_shell;
    NSDictionary<NSString *, NSString *> *_utiToMime;
}
- (instancetype)initWithShell:(LnvDragShell_ *)shell
                    utiToMime:(NSDictionary<NSString *, NSString *> *)utiToMime;
@end

@implementation LnvCocoaDragProvider_

- (instancetype)initWithShell:(LnvDragShell_ *)shell
                    utiToMime:(NSDictionary<NSString *, NSString *> *)utiToMime
{
    self = [super init];
    if (self != nil) {
        _shell = shell;
        if (_shell != NULL) lnv_drag_shell_retain_(_shell);
        _utiToMime = [utiToMime copy];
    }
    return self;
}

- (void)dealloc
{
    [_utiToMime release];
    _utiToMime = nil;
    if (_shell != NULL) {
        lnv_drag_shell_release_(_shell);
        _shell = NULL;
    }
    [super dealloc];
}

- (void)pasteboard:(NSPasteboard *)pasteboard
              item:(NSPasteboardItem *)item
provideDataForType:(NSPasteboardType)type
{
    NSString *mimeStr;
    const char *mimeUtf8;
    uint8_t *bytes = NULL;
    size_t len = 0u;
    NSData *nsData;

    (void)pasteboard;
    if (_shell == NULL || item == nil || type == nil) return;
    mimeStr = [_utiToMime objectForKey:type];
    if (mimeStr == nil) return;
    mimeUtf8 = [mimeStr UTF8String];
    if (mimeUtf8 == NULL) return;
    if (!lnv_drag_shell_copy_format_malloc_(_shell, mimeUtf8, &bytes, &len)) return;
    nsData = (len > 0u && bytes != NULL)
                 ? [NSData dataWithBytes:bytes length:(NSUInteger)len]
                 : [NSData data];
    free(bytes);
    if (nsData != nil) {
        (void)[item setData:nsData forType:type];
    }
}

- (void)pasteboardFinishedWithDataProvider:(NSPasteboard *)pasteboard
{
    (void)pasteboard;
}

@end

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
    LnvCocoaDragProvider_ *_provider;
    NSDraggingSession *_session;
    bool _selfRetained;
}
- (instancetype)initWithShell:(LnvDragShell_ *)shell
                   allowedOps:(NSDragOperation)allowedOps
                     provider:(LnvCocoaDragProvider_ *)provider;
- (void)setActiveSession:(NSDraggingSession *)session;
- (void)markSelfRetained;
- (void)cancelVisualFeedback;
@end

@implementation LnvCocoaDragSource_

- (instancetype)initWithShell:(LnvDragShell_ *)shell
                   allowedOps:(NSDragOperation)allowedOps
                     provider:(LnvCocoaDragProvider_ *)provider
{
    self = [super init];
    if (self != nil) {
        _shell = shell;
        if (_shell != NULL) lnv_drag_shell_retain_(_shell);
        _allowedOps = allowedOps;
        _provider = [provider retain];
        _session = nil;
        _selfRetained = false;
    }
    return self;
}

- (void)dealloc
{
    _session = nil;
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

- (NSDragOperation)draggingSession:(NSDraggingSession *)session
sourceOperationMaskForDraggingContext:(NSDraggingContext)context
{
    (void)session;
    (void)context;
    return _allowedOps;
}

- (void)draggingSession:(NSDraggingSession *)session
           endedAtPoint:(NSPoint)screenPoint
              operation:(NSDragOperation)operation
{
    LnvDragAction action = lnv_cocoa_op_to_action_(operation);
    bool accepted = (action != LNV_DRAG_ACTION_NONE);
    uint32_t wake_type = 0u;

    (void)session;
    (void)screenPoint;
    _session = nil;
    if (_shell != NULL &&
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

static NSImage *lnv_cocoa_build_preview_image_(LnvDragShell_ *shell,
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

    *outW = 1.0;
    *outH = 1.0;
    *outHx = 0.0;
    *outHy = 0.0;
    *outHasCustom = false;

    if (!lnv_drag_shell_copy_preview_malloc_(shell, &pw, &ph, &hx, &hy, &rgba, &bytes)) {
        img = [[NSImage alloc] initWithSize:NSMakeSize(1.0, 1.0)];
        return [img autorelease];
    }
    if (pw == 0u || ph == 0u || rgba == NULL) {
        free(rgba);
        img = [[NSImage alloc] initWithSize:NSMakeSize(1.0, 1.0)];
        return [img autorelease];
    }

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
        img = [[NSImage alloc] initWithSize:NSMakeSize(1.0, 1.0)];
        return [img autorelease];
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

    img = [[NSImage alloc] initWithSize:NSMakeSize((CGFloat)pw, (CGFloat)ph)];
    if (img == nil) {
        [rep release];
        img = [[NSImage alloc] initWithSize:NSMakeSize(1.0, 1.0)];
        return [img autorelease];
    }
    [img addRepresentation:rep];
    [rep release];
    *outW = (CGFloat)pw;
    *outH = (CGFloat)ph;
    *outHx = (CGFloat)hx;
    *outHy = (CGFloat)hy;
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
    return st;
}

void lnv_cocoa_drag_destroy_(LnvPlatform *p, void *state)
{
    LnvCocoaDragState_ *st = (LnvCocoaDragState_ *)state;
    if (st == NULL) return;
    @autoreleasepool {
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
        @autoreleasepool {
            lnv_cocoa_drag_clear_active_(st);
        }
        lnv_platform_drag_finish_(p, drag_id, action, res, accepted);
    }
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
    if (st == NULL || src == NULL || payload == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_start_drag: Cocoa drag state unavailable");
    }
    sdlWin = (SDL_Window *)lnv_sdl_window_handle_for_test_(src);
    if (sdlWin == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_start_drag: SDL window handle unavailable");
    }

    @autoreleasepool {
        SDL_PropertiesID props = SDL_GetWindowProperties(sdlWin);
        NSWindow *nsWin = (NSWindow *)SDL_GetPointerProperty(props, SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, NULL);
        NSView *view = (nsWin != nil) ? [nsWin contentView] : nil;
        NSEvent *triggerEv = (NSApp != nil) ? [NSApp currentEvent] : nil;
        LnvDragShell_ *shell;
        NSMutableArray<NSDraggingItem *> *dragItems;
        NSMutableArray<NSPasteboardType> *itemTypes;
        NSMutableDictionary<NSString *, NSString *> *utiToMime;
        char *mimeList = NULL;
        uint32_t mimeCount = 0u;
        char *filesBuf = NULL;
        uint32_t fileCount = 0u;
        LnvCocoaDragProvider_ *provider = nil;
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
        if (!lnv_cocoa_is_valid_press_event_(triggerEv)) {
            return lnv_platform_fail_(p, LNV_ERR_PRECONDITION,
                                      "lnv_platform_start_drag: requires an active mouse/tablet press or drag NSEvent");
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
                    NSURL *url = [NSURL fileURLWithPath:nsPath];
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
            provider = [[LnvCocoaDragProvider_ alloc] initWithShell:shell utiToMime:utiToMime];
            if (pbItem != nil && provider != nil && [pbItem setDataProvider:provider forTypes:itemTypes]) {
                NSDraggingItem *di = [[NSDraggingItem alloc] initWithPasteboardWriter:pbItem];
                if (di != nil) {
                    [dragItems addObject:di];
                    [di release];
                }
            }
            [pbItem release];
        }

        if ([dragItems count] == 0u) {
            [provider release];
            lnv_drag_shell_unbind_(shell);
            lnv_drag_shell_release_(shell);
            return lnv_platform_fail_(p, LNV_ERR_IO,
                                      "lnv_platform_start_drag: failed to construct Cocoa dragging items");
        }

        previewImg = lnv_cocoa_build_preview_image_(shell, &imgW, &imgH, &hx, &hy, &hasCustomPreview);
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
                 provider:provider];
        [provider release];
        if (source == nil) {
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
            lnv_platform_drag_emit_cancel_(p, src);
        }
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
        lnv_drag_shell_request_cancel_(st->active_shell);
        if (st->active_source != nil) {
            [st->active_source cancelVisualFeedback];
        }
        /* AppKit exposes no public NSDraggingSession -cancel selector; unbind & emit cancelled
         * completion immediately once. Any late endedAtPoint:operation: call is ignored by
         * lnv_drag_shell_set_pending_complete_. */
        (void)lnv_drag_shell_set_pending_complete_(st->active_shell, LNV_DRAG_ACTION_NONE,
                                                   LNV_OK, false, NULL);
        lnv_cocoa_drag_clear_active_(st);
    }
    lnv_platform_drag_finish_(p, drag_id, LNV_DRAG_ACTION_NONE, LNV_OK, false);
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
