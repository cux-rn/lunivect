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

#include "lunivect/core/time.h"

#include <SDL3/SDL.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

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

/* Each file is one item, and has to be there by now: macOS takes the address of a missing one for nothing. */
static NSArray<NSPasteboardItem *> *lnv_cocoao_file_items_(NSArray<NSURL *> *files)
{
    NSMutableArray<NSPasteboardItem *> *items = [NSMutableArray arrayWithCapacity:files.count];
    for (NSURL *u in files) {
        NSPasteboardItem *item = [[[NSPasteboardItem alloc] init] autorelease];
        (void)[item setString:u.absoluteString forType:NSPasteboardTypeFileURL];
        if (item != nil) [items addObject:item];
    }
    return items;
}

/* The items for an offer, autoreleased: the first has everything that is not a file, too. `giver` makes the content. nil: no memory. */
static NSArray<NSPasteboardItem *> *lnv_cocoao_items_(LnvClipOffer_ *o, NSArray<NSURL *> *files, LnvCocoaGiver_ *giver)
{
    NSMutableDictionary<NSString *, NSString *> *names = [NSMutableDictionary dictionary];
    NSMutableArray<NSPasteboardType> *types = [NSMutableArray array];          /* in the order of the application: the best one first */
    NSMutableArray<NSPasteboardItem *> *items = [NSMutableArray arrayWithArray:lnv_cocoao_file_items_(files)];
    uint32_t i;
    for (i = 0u; i < o->offer.type_count; ++i) {
        const char *canon = o->canon[i];
        const bool text = lnv_platform_mime_is_plain_utf8_(canon);
        NSString *uti[2] = {lnv_cocoa_clip_uti_for_mime_(canon, false), text ? lnv_cocoa_clip_uti_for_mime_("text/plain", true) : nil};
        NSString *name = [NSString stringWithUTF8String:canon];
        int k;
        if (lnv_clip_offer_is_files_(o, i) && o->files_result != LNV_OK) continue;
        for (k = 0; k < 2; ++k) {
            if (uti[k] == nil || name == nil || [names objectForKey:uti[k]] != nil) continue;
            [names setObject:name forKey:uti[k]];
            [types addObject:uti[k]];
        }
    }
    if (items.count == 0u) {
        NSPasteboardItem *item = [[[NSPasteboardItem alloc] init] autorelease];
        if (item == nil) return nil;
        [items addObject:item];
    }
    giver->names = [names copy];
    if (types.count > 0u) (void)[items.firstObject setDataProvider:giver forTypes:types];
    return items;
}

/* The files that an offer names, if they are all on this computer; nil: none. */
static NSArray<NSURL *> *lnv_cocoao_files_(LnvPlatform *p, LnvClipOffer_ *o, const struct LnvClipConv_ *conv)
{
    NSArray<NSURL *> *files = nil;
    LnvStrBuf list;
    uint32_t i = 0u;
    while (i < o->offer.type_count && !lnv_clip_offer_is_files_(o, i)) ++i;
    if (i == o->offer.type_count) return nil;
    lnv_strbuf_init(&list, p->allocator);
    if (lnv_clip_offer_provide_(p, o, i, &list) == LNV_OK) files = lnv_cocoa_board_files_(p, conv, list.data, list.len);
    lnv_strbuf_destroy(&list);
    return files;
}

/* ==== The clipboard ================================================================================================ */

typedef struct LnvCocoaBoardOffer_ {
    LnvPlatform *p;
    LnvClipOffer_ *o;
    LnvCocoaGiver_ *giver;
    NSInteger change;                  /* of the clipboard, since this lies on it */
    int64_t looked_ns;                 /* when it was still there */
    size_t made;                       /* bytes, while everything is made at once */
    bool all;                          /* that is now */
    NSData *text;                      /* then: it goes by two names, and is made once */
} LnvCocoaBoardOffer_;

static LnvCocoaBoardOffer_ *g_lnv_cocoao_;                 /* there is one clipboard; NULL: nothing of this process is on it that is not made yet */

static void lnv_cocoao_free_(LnvCocoaBoardOffer_ *b)
{
    b->giver->user = NULL;             /* AppKit can keep it for longer */
    [b->giver release];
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
    p->clip_offer_look = NULL;
    lnv_cocoao_free_(b);
    lnv_clip_offer_end_(p, o);
}

/* Whether it still lies there. AppKit tells us at once when this process has written something else. When another one has, it only finds out, and
 * tells us, when we ask for the number; so that ends the offer as a rule, and not what comes after it. */
static bool lnv_cocoao_lies_(const LnvCocoaBoardOffer_ *b)
{
    const NSInteger before = b->change, now = [NSPasteboard generalPasteboard].changeCount;
    return g_lnv_cocoao_ == b && now == before;
}

static void lnv_cocoao_look_(LnvPlatform *p)
{
    LnvCocoaBoardOffer_ *b = g_lnv_cocoao_;
    const int64_t now = lnv_time_now_ns();
    if (b == NULL || b->p != p || b->o->busy != 0u || now - b->looked_ns < LNV_NS_PER_SEC) return;
    b->looked_ns = now;
    @autoreleasepool {
        if (!lnv_cocoao_lies_(b) && g_lnv_cocoao_ == b) lnv_cocoao_end_(b);
    }
}

static NSData *lnv_cocoao_give_(void *user, const char *canon, NSString *uti)
{
    LnvCocoaBoardOffer_ *b = (LnvCocoaBoardOffer_ *)user;
    LnvPlatform *p = b->p;
    NSData *data;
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
        NSArray<NSURL *> *files = lnv_cocoao_files_(p, o, p->clip_conv);
        NSArray<NSPasteboardItem *> *items;
        LnvCocoaBoardOffer_ *b;
        if (files != nil && lnv_clip_offer_files_(p, o) != LNV_OK) {
            files = nil;
            if (o->offer.type_count == 1u) return lnv_platform_fail_(p, o->files_result, "%s: the files could not be made", fn);
        }
        b = (LnvCocoaBoardOffer_ *)lnv_alloc(p->allocator, sizeof(*b), LNV_ALIGNOF(LnvCocoaBoardOffer_));
        if (b == NULL) return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
        memset(b, 0, sizeof(*b));
        b->p = p;
        b->o = o;
        b->giver = [[LnvCocoaGiver_ alloc] init];
        if (b->giver == nil) {
            lnv_free(p->allocator, b, sizeof(*b), LNV_ALIGNOF(LnvCocoaBoardOffer_));
            return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
        }
        b->giver->give = lnv_cocoao_give_;
        b->giver->user = b;
        items = lnv_cocoao_items_(o, files, b->giver);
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
            b->giver->finished = lnv_cocoao_end_;
            b->change = pb.changeCount;
            g_lnv_cocoao_ = b;
            p->clip_offer = o;
            p->clip_offer_look = lnv_cocoao_look_;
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
                if (g_lnv_cocoao_ == b && lnv_cocoao_lies_(b)) (void)[item dataForType:type];
            }
        }
        if (g_lnv_cocoao_ == b) lnv_cocoao_end_(b);
    }
}

/* ==== A drag ======================================================================================================= */

/* Files that the application makes when they are dropped. The Finder and others want to see them as soon as the drag comes, so until then there
 * is an empty one in the place of each that is missing. There is one drag at a time; nil: none. */
static NSMutableArray<NSURL *> *g_lnv_cocoao_empty_;
typedef struct LnvCocoaPlaced_ {
    dev_t dev;
    ino_t ino;
} LnvCocoaPlaced_;
static NSMutableData *g_lnv_cocoao_placed_;                /* which file each of them is */

/* What is there already stays as it is. */
static void lnv_cocoao_empty_(NSArray<NSURL *> *files)
{
    g_lnv_cocoao_empty_ = [[NSMutableArray alloc] init];
    g_lnv_cocoao_placed_ = [[NSMutableData alloc] init];
    for (NSURL *u in files) {
        const char *path = u.fileSystemRepresentation;
        LnvCocoaPlaced_ placed;
        struct stat st;
        int fd = -1;
        bool known;
        if (u.hasDirectoryPath) {
            if (mkdir(path, 0700) != 0) continue;
            known = lstat(path, &st) == 0;
        } else {
            fd = open(path, O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC, 0600);
            if (fd < 0) continue;
            known = fstat(fd, &st) == 0;
            (void)close(fd);
        }
        if (!known) continue;          /* then it stays: better one too many than one that is not ours */
        memset(&placed, 0, sizeof(placed));
        placed.dev = st.st_dev;
        placed.ino = st.st_ino;
        [g_lnv_cocoao_placed_ appendBytes:&placed length:sizeof(placed)];
        [g_lnv_cocoao_empty_ addObject:u];
    }
}

/* Only the very file that was put there, and only while nothing is in it: the application may not have waited for `make_files`. */
static void lnv_cocoao_over_(void)
{
    const LnvCocoaPlaced_ *placed = (const LnvCocoaPlaced_ *)g_lnv_cocoao_placed_.bytes;
    for (NSURL *u in g_lnv_cocoao_empty_) {
        const char *path = u.fileSystemRepresentation;
        const LnvCocoaPlaced_ was = *placed++;
        struct stat st;
        if (lstat(path, &st) != 0 || st.st_dev != was.dev || st.st_ino != was.ino) continue;
        if (S_ISDIR(st.st_mode)) (void)rmdir(path);        /* only an empty one goes */
        else if (S_ISREG(st.st_mode) && st.st_size == 0) (void)unlink(path);
    }
    [g_lnv_cocoao_empty_ release];
    [g_lnv_cocoao_placed_ release];
    g_lnv_cocoao_empty_ = nil;
    g_lnv_cocoao_placed_ = nil;
}

/* `user` is the platform. */
static NSData *lnv_cocoao_drag_give_(void *user, const char *canon, NSString *uti)
{
    LnvPlatform *p = (LnvPlatform *)user;
    LnvClipOffer_ *o = p->active_drag_payload != NULL ? p->active_drag_payload->offer : NULL;
    return o != NULL ? lnv_cocoao_content_(p, o, canon, uti, lnv_clip_offer_provide_) : nil;
}

static NSArray<NSPasteboardItem *> *lnv_cocoao_drag_items_(LnvPlatform *p, LnvDragPayload_ *payload, LnvCocoaGiver_ **out_giver)
{
    LnvCocoaGiver_ *giver = [[[LnvCocoaGiver_ alloc] init] autorelease];
    NSArray<NSURL *> *files;
    NSArray<NSPasteboardItem *> *items;
    if (giver == nil) return nil;
    giver->give = lnv_cocoao_drag_give_;
    giver->user = p;
    *out_giver = giver;
    files = lnv_cocoao_files_(p, payload->offer, payload->conv);
    if (files != nil && payload->offer->offer.make_files != NULL) lnv_cocoao_empty_(files);
    items = lnv_cocoao_items_(payload->offer, files, giver);
    (void)[items.firstObject setData:[NSData data] forType:LNV_COCOA_DRAG_MARK_];
    return items;
}

static void lnv_cocoao_released_(LnvPlatform *p, LnvDragPayload_ *payload, NSWindow *there, NSDraggingSession *session)
{
    if (g_lnv_cocoao_empty_ == nil) return;
    lnv_cocoao_over_();                                    /* the application finds the place as it knows it */
    if (there != nil && payload->session != NULL) return;  /* our own UI has them made itself */
    /* Whoever takes the drag opens the files next. The system does not tell whether anybody does. */
    if (lnv_clip_offer_files_(p, payload->offer) != LNV_OK) (void)[session.draggingPasteboard clearContents];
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
    static const LnvCocoaDragNew_ table = {lnv_cocoao_drag_items_, lnv_cocoao_released_, lnv_cocoao_run_, lnv_cocoao_over_};
    return &table;
}

#endif /* __APPLE__ && LNV_PLATFORM_HAS_SDL3 && TARGET_OS_OSX */
