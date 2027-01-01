/*
 * Lunivect Platform - macOS: content of the clipboard and of a drag that is made when somebody asks for it (RFC-0040 sections 6.2 and 7).
 * Manual reference counting (ADR-0012).
 * SPDX-License-Identifier: MIT
 *
 * Another program that asks waits until this thread looks for events, where AppKit calls us.
 */
#include "platform_internal.h"

#if defined(__APPLE__)
#  include <TargetConditionals.h>
#endif

#if defined(__APPLE__) && defined(LNV_PLATFORM_HAS_SDL3) && defined(TARGET_OS_OSX) && TARGET_OS_OSX

#include "offer_cocoa.h"

#include <SDL3/SDL.h>
#include <string.h>

typedef LnvResult (*LnvCocoaMakeFn_)(LnvPlatform *p, LnvClipOffer_ *o, uint32_t type, LnvStrBuf *out);

/* nil: there is none, and why is in the log. */
static NSData *lnv_cocoao_content_(LnvPlatform *p, LnvClipOffer_ *o, const char *canon, NSString *uti, LnvCocoaMakeFn_ make)
{
    NSData *data = nil;
    LnvStrBuf made;
    uint32_t i = 0u;
    while (i < o->offer.type_count && strcmp(o->canon[i], canon) != 0) ++i;
    if (i == o->offer.type_count || o->lost) return nil;
    lnv_strbuf_init(&made, p->allocator);
    if (make(p, o, i, &made) == LNV_OK) data = lnv_cocoa_board_out_(uti, made.data, made.len);
    lnv_strbuf_destroy(&made);
    return data;
}

/* The items for an offer, autoreleased: each file is one, and the first has everything else. The files have to be known now, because their
 * number is that of the items. `givers` has the one that makes the content, and gets one more for each other file if the files are not there
 * before somebody asks for them. nil: no memory. */
static NSArray<NSPasteboardItem *> *lnv_cocoao_items_(LnvPlatform *p, LnvClipOffer_ *o, const struct LnvClipConv_ *conv,
                                                      NSMutableArray<LnvCocoaGiver_ *> *givers, bool files_later)
{
    LnvCocoaGiver_ *giver = givers.firstObject;
    NSMutableDictionary<NSString *, NSString *> *names = [NSMutableDictionary dictionary];
    NSMutableArray<NSPasteboardType> *types = [NSMutableArray array];          /* in the order of the application: the best one first */
    NSMutableArray<NSPasteboardItem *> *items = [NSMutableArray array];
    NSArray<NSURL *> *files = nil;
    NSUInteger n;
    uint32_t i;
    for (i = 0u; i < o->offer.type_count; ++i) {
        const char *canon = o->canon[i];
        const bool text = lnv_platform_mime_is_plain_utf8_(canon);
        NSString *uti[2] = {lnv_cocoa_clip_uti_for_mime_(canon, false), text ? lnv_cocoa_clip_uti_for_mime_("text/plain", true) : nil};
        NSString *name = [NSString stringWithUTF8String:canon];
        int k;
        for (k = 0; k < 2; ++k) {
            if (uti[k] == nil || name == nil || [names objectForKey:uti[k]] != nil) continue;
            [names setObject:name forKey:uti[k]];
            [types addObject:uti[k]];
        }
        if (lnv_clip_offer_is_files_(o, i)) {
            LnvStrBuf list;
            lnv_strbuf_init(&list, p->allocator);
            if (lnv_clip_offer_provide_(p, o, i, &list) == LNV_OK) files = lnv_cocoa_board_files_(p, conv, list.data, list.len);
            lnv_strbuf_destroy(&list);
        }
    }
    for (n = 0u; n == 0u || n < files.count; ++n) {
        NSPasteboardItem *item = [[[NSPasteboardItem alloc] init] autorelease];
        NSString *url = n < files.count ? [files objectAtIndex:n].absoluteString : nil;
        if (item == nil) return nil;
        [items addObject:item];
        if (url == nil) continue;
        if (!files_later) {
            (void)[item setString:url forType:NSPasteboardTypeFileURL];
        } else if (n == 0u) {
            [names setObject:url forKey:NSPasteboardTypeFileURL];
            [types insertObject:NSPasteboardTypeFileURL atIndex:0u];
        } else {
            LnvCocoaGiver_ *g = [[[LnvCocoaGiver_ alloc] init] autorelease];
            if (g == nil) return nil;
            g->names = [@{NSPasteboardTypeFileURL : url} copy];
            g->give = giver->give;
            g->user = giver->user;
            [givers addObject:g];
            (void)[item setDataProvider:g forTypes:@[ NSPasteboardTypeFileURL ]];
        }
    }
    giver->names = [names copy];
    if (types.count > 0u) (void)[items.firstObject setDataProvider:giver forTypes:types];
    return items;
}

/* ==== The clipboard ================================================================================================ */

typedef struct LnvCocoaBoardOffer_ {
    LnvPlatform *p;
    LnvClipOffer_ *o;
    NSMutableArray<LnvCocoaGiver_ *> *givers;
    NSInteger change;                  /* of the clipboard, since this lies on it */
    size_t made;                       /* bytes, while everything is made at once */
    bool all;                          /* that is now */
    NSData *text;                      /* then: it goes by two names, and is made once */
} LnvCocoaBoardOffer_;

static LnvCocoaBoardOffer_ *g_lnv_cocoao_;                 /* there is one clipboard; NULL: nothing of this process is on it that is not made yet */

static void lnv_cocoao_free_(LnvCocoaBoardOffer_ *b)
{
    for (LnvCocoaGiver_ *g in b->givers) g->user = NULL;   /* AppKit can keep them for longer */
    [b->givers release];
    [b->text release];
    lnv_free(b->p->allocator, b, sizeof(*b), LNV_ALIGNOF(LnvCocoaBoardOffer_));
}

/* Nobody can ask any more. */
static void lnv_cocoao_end_(void *user)
{
    LnvCocoaBoardOffer_ *b = (LnvCocoaBoardOffer_ *)user;
    LnvPlatform *p = b->p;
    LnvClipOffer_ *o = b->o;
    if (g_lnv_cocoao_ == b) g_lnv_cocoao_ = NULL;
    lnv_cocoao_free_(b);
    lnv_clip_offer_end_(p, o);
}

static NSData *lnv_cocoao_give_(void *user, const char *canon, NSString *uti)
{
    LnvCocoaBoardOffer_ *b = (LnvCocoaBoardOffer_ *)user;
    LnvPlatform *p = b->p;
    NSData *data;
    if ([uti isEqualToString:NSPasteboardTypeFileURL]) {   /* `canon` is the URL of one file: whoever pastes it opens it */
        return lnv_clip_offer_files_(p, b->o) == LNV_OK ? [NSData dataWithBytes:canon length:strlen(canon)] : nil;
    }
    if (b->text != nil && lnv_platform_mime_is_plain_utf8_(canon)) return b->text;
    data = lnv_cocoao_content_(p, b->o, canon, uti, lnv_clip_offer_paste_);
    if (!b->all || data == nil) return data;
    if (data.length > LNV_TRANSFER_MAX_BYTES - b->made) {
        LNV_LOG_WARNF(p->ctx, "platform", "clipboard: '%s' is left out, there is more than 64 MiB", canon);
        return nil;
    }
    b->made += (size_t)data.length;
    if (lnv_platform_mime_is_plain_utf8_(canon)) b->text = [data retain];
    return data;
}

LnvResult lnv_cocoa_clip_offer_put_(LnvPlatform *p, LnvClipOffer_ *o, const char *fn)
{
    LnvResult r = LNV_OK;
    @autoreleasepool {
        NSPasteboard *pb = [NSPasteboard generalPasteboard];
        NSArray<NSPasteboardItem *> *items;
        LnvCocoaGiver_ *giver = [[[LnvCocoaGiver_ alloc] init] autorelease];
        LnvCocoaBoardOffer_ *b = (LnvCocoaBoardOffer_ *)lnv_alloc(p->allocator, sizeof(*b), LNV_ALIGNOF(LnvCocoaBoardOffer_));
        if (b == NULL || giver == nil) {
            lnv_free(p->allocator, b, sizeof(*b), LNV_ALIGNOF(LnvCocoaBoardOffer_));
            return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
        }
        memset(b, 0, sizeof(*b));
        b->p = p;
        b->o = o;
        b->givers = [[NSMutableArray alloc] initWithObjects:giver, nil];
        giver->give = lnv_cocoao_give_;
        giver->user = b;
        items = lnv_cocoao_items_(p, o, p->clip_conv, b->givers, o->offer.make_files != NULL);
        if (items == nil) {
            lnv_cocoao_free_(b);
            return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
        }
        [pb clearContents];
        if (g_lnv_cocoao_ != NULL) lnv_cocoao_end_(g_lnv_cocoao_);         /* AppKit says so later, or has done so just now */
        if (![pb writeObjects:items]) {
            lnv_cocoao_free_(b);
            r = lnv_platform_fail_(p, LNV_ERR_IO, "%s: the system does not take it", fn);
        } else {
            giver->finished = lnv_cocoao_end_;
            b->change = pb.changeCount;
            g_lnv_cocoao_ = b;
            p->clip_offer = o;
        }
    }
    return r;
}

/* Whoever reads a type makes it: once it is there it stays, also when the program has ended. */
void lnv_cocoa_clip_offer_flush_(LnvPlatform *p)
{
    LnvCocoaBoardOffer_ *b = g_lnv_cocoao_;
    if (b == NULL || b->p != p) return;
    @autoreleasepool {
        b->all = true;
        for (NSPasteboardItem *item in [NSPasteboard generalPasteboard].pasteboardItems) {
            for (NSPasteboardType type in item.types) {
                if ([NSPasteboard generalPasteboard].changeCount == b->change) (void)[item dataForType:type];
            }
        }
        if (g_lnv_cocoao_ == b) lnv_cocoao_end_(b);
    }
}

/* ==== A drag ======================================================================================================= */

/* `user` is the platform: there is one drag at a time. */
static NSData *lnv_cocoao_drag_give_(void *user, const char *canon, NSString *uti)
{
    LnvPlatform *p = (LnvPlatform *)user;
    LnvClipOffer_ *o = p->active_drag_payload != NULL ? p->active_drag_payload->offer : NULL;
    return o != NULL ? lnv_cocoao_content_(p, o, canon, uti, lnv_clip_offer_provide_) : nil;
}

static NSArray<NSPasteboardItem *> *lnv_cocoao_drag_items_(LnvPlatform *p, LnvDragPayload_ *payload, LnvCocoaGiver_ **out_giver)
{
    LnvCocoaGiver_ *giver = [[[LnvCocoaGiver_ alloc] init] autorelease];
    NSArray<NSPasteboardItem *> *items;
    if (giver == nil) return nil;
    giver->give = lnv_cocoao_drag_give_;
    giver->user = p;
    *out_giver = giver;
    /* The system asks for the names of the files as soon as the drag leaves the window, whoever gets it: they are written at once. */
    items = lnv_cocoao_items_(p, payload->offer, payload->conv, [NSMutableArray arrayWithObject:giver], false);
    (void)[items.firstObject setData:[NSData data] forType:LNV_COCOA_DRAG_MARK_];
    return items;
}

static void lnv_cocoao_released_(LnvPlatform *p, LnvDragPayload_ *payload, NSWindow *there, NSDraggingSession *session)
{
    LnvClipOffer_ *o = payload->offer;
    if (o == NULL || o->offer.make_files == NULL || (there != nil && payload->session != NULL)) return;   /* our own UI sees to it itself */
    /* Whoever takes the drag opens the files next. The system does not tell whether anybody does. */
    if (lnv_clip_offer_files_(p, o) != LNV_OK) (void)[session.draggingPasteboard clearContents];
}

static void lnv_cocoao_run_(LnvPlatform *p, const bool *ended)
{
    /* The first search for events only comes back when the button is released; timers go on. */
    NSTimer *frames = [NSTimer timerWithTimeInterval:0.008 repeats:YES block:^(NSTimer *t) {
        (void)t;
        lnv_platform_drag_frame_(p);
    }];
    [[NSRunLoop currentRunLoop] addTimer:frames forMode:NSRunLoopCommonModes];
    while (!*ended) {
        @autoreleasepool {
            SDL_PumpEvents();
            if (!*ended) (void)[[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.004]];
        }
    }
    [frames invalidate];
}

const LnvCocoaDragNew_ *lnv_cocoa_drag_new_(void)
{
    static const LnvCocoaDragNew_ table = {lnv_cocoao_drag_items_, lnv_cocoao_released_, lnv_cocoao_run_};
    return &table;
}

#endif /* __APPLE__ && LNV_PLATFORM_HAS_SDL3 && TARGET_OS_OSX */
