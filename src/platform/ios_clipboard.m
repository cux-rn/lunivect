/*
 * The clipboard of an iPhone or iPad (T7-IOS-01, RFC-0025 §9, RFC-0040 §7). iOS asks the user when a program reads what another one has
 * copied, and holds the thread that reads until they have answered; the content may also have to come from their Mac first. So nothing
 * here reads unless the application wants the content, and what only asks which types there are never does.
 * Manual reference counting (ADR-0012).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core.h"

#if defined(LNV_PLATFORM_HAS_IOS)

#include "ios_parts.h"
#include "clipboard_offer.h"
#include <string.h>

static NSInteger g_iosc_change_;       /* of the pasteboard, when the application heard of it last */

/* ---- Pictures --------------------------------------------------------------------------------- */

/* Our picture is a BMP everywhere, and here others copy PNG, JPEG or HEIC. Any thread. */
static NSData *lnv_iosc_bmp_of_(NSData *picture, LnvResult *why)
{
    NSMutableData *bmp = nil;
    UIImage *image = [UIImage imageWithData:picture];
    const double w = image != nil ? (double)CGImageGetWidth(image.CGImage) : 0.0, h = image != nil ? (double)CGImageGetHeight(image.CGImage) : 0.0;
    const bool turned = image != nil && (image.imageOrientation == UIImageOrientationLeft || image.imageOrientation == UIImageOrientationRight ||
                                         image.imageOrientation == UIImageOrientationLeftMirrored ||
                                         image.imageOrientation == UIImageOrientationRightMirrored);
    const size_t width = (size_t)(turned ? h : w), height = (size_t)(turned ? w : h);
    CGColorSpaceRef srgb;
    CGContextRef c;
    *why = LNV_ERR_INVALID_DATA;
    if (width == 0u || height == 0u) return nil;
    *why = LNV_ERR_LIMIT_EXCEEDED;
    if (width > 16384u || height > 16384u || width * height > ((size_t)LNV_CLIPBOARD_MAX_BYTES - LNV_BMP_HEADER_) / 4u) return nil;
    *why = LNV_ERR_OUT_OF_MEMORY;
    srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    c = CGBitmapContextCreate(NULL, width, height, 8u, width * 4u, srgb, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
    if (c != NULL) {
        uint8_t *px = (uint8_t *)CGBitmapContextGetData(c);
        size_t i;
        CGContextTranslateCTM(c, 0.0, (CGFloat)height);
        CGContextScaleCTM(c, 1.0, -1.0);           /* UIKit draws from the top */
        UIGraphicsPushContext(c);
        [image drawInRect:CGRectMake(0.0, 0.0, (CGFloat)width, (CGFloat)height)];      /* turned as the camera was held */
        UIGraphicsPopContext();
        for (i = 0u; i < width * height; ++i, px += 4) {
            const uint32_t a = px[3];
            uint32_t k;
            for (k = 0u; k < 3u && a != 0u && a != 255u; ++k) {
                const uint32_t v = (px[k] * 255u + a / 2u) / a;
                px[k] = (uint8_t)(v < 255u ? v : 255u);
            }
        }
        bmp = [NSMutableData dataWithLength:LNV_BMP_HEADER_ + width * height * 4u];
        if (bmp != nil) {
            lnv_bmp_write_((uint8_t *)bmp.mutableBytes, (uint32_t)width, (uint32_t)height, (const uint8_t *)CGBitmapContextGetData(c));
            *why = LNV_OK;
        }
        CGContextRelease(c);
    }
    CGColorSpaceRelease(srgb);
    return bmp;
}

/* What other programs want of the picture we copy. nil: it is no picture, or there is no memory. */
static NSData *lnv_iosc_png_of_(LnvPlatform *p, const uint8_t *bmp, size_t size)
{
    LnvClipboardImage image;
    CGColorSpaceRef srgb;
    CGDataProviderRef from;
    CGImageRef cg = NULL;
    NSData *png = nil;
    memset(&image, 0, sizeof(image));
    if (lnv_bmp_decode_(p, bmp, size, &image, "lnv_platform_clipboard_set_data") != LNV_OK) return nil;
    srgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    from = CGDataProviderCreateWithData(NULL, image.rgba8, (size_t)image.width * image.height * 4u, NULL);
    if (from != NULL) {
        cg = CGImageCreate(image.width, image.height, 8u, 32u, (size_t)image.width * 4u, srgb, (CGBitmapInfo)kCGImageAlphaLast, from, NULL, false,
                           kCGRenderingIntentDefault);
    }
    if (cg != NULL) png = UIImagePNGRepresentation([UIImage imageWithCGImage:cg]);
    CGImageRelease(cg);
    CGDataProviderRelease(from);
    CGColorSpaceRelease(srgb);
    lnv_platform_clipboard_free(p, image.rgba8);
    return png;
}

/* ---- Reading ---------------------------------------------------------------------------------- */

/* Which of the things that were copied together has the type; NSNotFound: none. Asks nobody. */
static NSUInteger lnv_iosc_item_with_(UIPasteboard *pb, NSString *type)
{
    NSUInteger i = 0u;
    for (NSArray<NSString *> *types in [pb pasteboardTypesForItemSet:nil]) {
        if ([types containsObject:type]) return i;
        ++i;
    }
    return NSNotFound;
}

/* May wait for the user. Any thread. `canon` is canonical. */
static LnvResult lnv_iosc_read_(const char *canon, NSData **out)
{
    UIPasteboard *pb = [UIPasteboard generalPasteboard];
    LnvResult r = LNV_OK;
    NSData *d = nil;
    if (lnv_platform_mime_is_plain_utf8_(canon)) {
        if (pb.hasStrings) d = [pb.string dataUsingEncoding:NSUTF8StringEncoding allowLossyConversion:YES];
    } else {
        NSString *type = lnv_cocoa_clip_uti_for_mime_(canon, false);
        const NSUInteger item = type != nil ? lnv_iosc_item_with_(pb, type) : NSNotFound;
        if (item != NSNotFound) {
            d = [pb dataForPasteboardType:type inItemSet:[NSIndexSet indexSetWithIndex:item]].firstObject;
        } else if (strcmp(canon, "image/bmp") == 0 && pb.hasImages) {
            for (NSString *of in @[@"public.png", @"public.jpeg", @"public.heic", @"public.tiff", @"com.compuserve.gif"]) {
                const NSUInteger at = lnv_iosc_item_with_(pb, of);
                NSData *picture = at != NSNotFound ? [pb dataForPasteboardType:of inItemSet:[NSIndexSet indexSetWithIndex:at]].firstObject : nil;
                if (picture == nil) continue;
                d = lnv_iosc_bmp_of_(picture, &r);
                break;
            }
        }
    }
    *out = d;
    if (r != LNV_OK) return r;
    if (d == nil) return LNV_ERR_NOT_FOUND;        /* or the user has said no: iOS does not tell which */
    return d.length > (NSUInteger)LNV_CLIPBOARD_MAX_BYTES ? LNV_ERR_LIMIT_EXCEEDED : LNV_OK;
}

static LnvResult lnv_iosc_failed_(LnvPlatform *p, LnvResult r)
{
    switch (r) {
    case LNV_ERR_LIMIT_EXCEEDED: return lnv_platform_fail_(p, r, "lnv_platform_clipboard_get_data: more than %u bytes", (unsigned)LNV_CLIPBOARD_MAX_BYTES);
    case LNV_ERR_INVALID_DATA: return lnv_platform_fail_(p, r, "lnv_platform_clipboard_get_data: %s", "a picture that cannot be read");
    case LNV_ERR_OUT_OF_MEMORY: return lnv_platform_fail_(p, r, "lnv_platform_clipboard_get_data: %s", "out of memory");
    default: return r;
    }
}

LnvResult lnv_ios_clipboard_get_data(LnvPlatform *p, const char *mime_type, uint8_t **out_data, size_t *out_size)
{
    LnvResult r;
    @autoreleasepool {
        char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
        NSData *d = nil;
        if (!lnv_platform_mime_canonicalize_(mime_type, canon, NULL)) return LNV_ERR_NOT_FOUND;
        r = lnv_iosc_read_(canon, &d);
        if (r != LNV_OK) return lnv_iosc_failed_(p, r);
        if (d.length != 0u) {
            uint8_t *to = (uint8_t *)lnv_platform_clip_alloc_(p, (size_t)d.length, 1u);
            if (to == NULL) return lnv_iosc_failed_(p, LNV_ERR_OUT_OF_MEMORY);
            memcpy(to, d.bytes, (size_t)d.length);
            *out_data = to;
            *out_size = (size_t)d.length;
        }
    }
    return LNV_OK;
}

LnvResult lnv_ios_clipboard_get_text(LnvPlatform *p, LnvStrBuf *out)
{
    LnvResult r;
    @autoreleasepool {
        NSData *d = nil;
        r = lnv_iosc_read_("text/plain", &d);
        if (r == LNV_ERR_NOT_FOUND) return LNV_OK;
        if (r == LNV_OK) r = lnv_strbuf_append(out, lnv_str_make((const char *)d.bytes, (size_t)d.length));
    }
    return r == LNV_OK ? r : lnv_platform_fail_(p, r, "lnv_platform_clipboard_get_text: %s", lnv_result_name(r));
}

/* ---- What there is, without reading it -------------------------------------------------------- */

bool lnv_ios_clipboard_has_format(LnvPlatform *p, const char *mime_type)
{
    UIPasteboard *pb = [UIPasteboard generalPasteboard];
    char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    NSString *type;
    LNV_UNUSED(p);
    if (!lnv_platform_mime_canonicalize_(mime_type, canon, NULL)) return false;
    if (lnv_platform_mime_is_plain_utf8_(canon)) return pb.hasStrings;
    type = lnv_cocoa_clip_uti_for_mime_(canon, false);
    return (type != nil && lnv_iosc_item_with_(pb, type) != NSNotFound) || (strcmp(canon, "image/bmp") == 0 && pb.hasImages);
}

LnvResult lnv_ios_clipboard_list_formats(LnvPlatform *p, LnvStrBuf *out_nul_separated, uint32_t *out_count)
{
    LnvResult r = LNV_OK;
    LnvClipListBuilder_ b;
    lnv_platform_clip_list_init_(&b, out_nul_separated);
    @autoreleasepool {
        UIPasteboard *pb = [UIPasteboard generalPasteboard];
        for (NSArray<NSString *> *types in [pb pasteboardTypesForItemSet:nil]) {
            if (r == LNV_OK) r = lnv_cocoa_clip_list_types_(&b, types);
        }
        if (r == LNV_OK && pb.hasImages) r = lnv_platform_clip_list_add_(&b, "image/bmp");         /* made from the others */
    }
    *out_count = b.count;
    return r == LNV_OK ? r : lnv_platform_fail_(p, r, "lnv_platform_clipboard_list_formats: %s", lnv_result_name(r));
}

/* ---- Writing ---------------------------------------------------------------------------------- */

LnvResult lnv_ios_clipboard_set_data(LnvPlatform *p, const LnvClipboardItem *items, uint32_t count)
{
    @autoreleasepool {
        NSMutableDictionary<NSString *, id> *all = [NSMutableDictionary dictionaryWithCapacity:count];
        const LnvClipboardItem *bmp = NULL;
        uint32_t i;
        for (i = 0u; i < count; ++i) {
            char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
            NSString *type;
            NSData *d;
            (void)lnv_platform_mime_canonicalize_(items[i].mime_type, canon, NULL);
            type = lnv_cocoa_clip_uti_for_mime_(canon, false);
            d = items[i].size != 0u ? [NSData dataWithBytes:items[i].data length:(NSUInteger)items[i].size] : [NSData data];
            if (type == nil || d == nil) return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_clipboard_set_data: out of memory");
            [all setObject:d forKey:type];
            if (strcmp(canon, "image/bmp") == 0) bmp = &items[i];
        }
        if (bmp != NULL && [all objectForKey:@"public.png"] == nil) {
            NSData *png = lnv_iosc_png_of_(p, (const uint8_t *)bmp->data, bmp->size);
            if (png != nil) [all setObject:png forKey:@"public.png"];
        }
        [[UIPasteboard generalPasteboard] setItems:@[all] options:@{}];
    }
    return LNV_OK;
}

LnvResult lnv_ios_clipboard_set_text(LnvPlatform *p, const char *utf8)
{
    LnvClipboardItem item;
    item.mime_type = "text/plain";
    item.data = (const uint8_t *)utf8;
    item.size = strlen(utf8);
    return lnv_ios_clipboard_set_data(p, &item, 1u);
}

LnvResult lnv_ios_clipboard_clear(LnvPlatform *p)
{
    LNV_UNUSED(p);
    [UIPasteboard generalPasteboard].items = @[];
    return LNV_OK;
}

/* ---- Reading without waiting ------------------------------------------------------------------ */

/* The queue may still hang on the user's answer when nobody wants it any more, so it keeps this, and not the platform. */
@interface LnvIosClipReader_ : NSObject {
@public
    dispatch_queue_t queue;
    NSMutableSet<NSNumber *> *wanted;
    NSMutableDictionary<NSNumber *, NSArray *> *done;       /* the result, the type, the content or NSNull */
}
@end
@implementation LnvIosClipReader_
- (instancetype)init
{
    self = [super init];
    if (self != nil) {
        queue = dispatch_queue_create("org.lunivect.clipboard", DISPATCH_QUEUE_SERIAL);
        wanted = [[NSMutableSet alloc] init];
        done = [[NSMutableDictionary alloc] init];
    }
    return self;
}
- (void)dealloc
{
    dispatch_release(queue);
    [wanted release];
    [done release];
    [super dealloc];
}
- (void)read:(NSNumber *)key type:(NSString *)type
{
    NSData *d = nil;
    LnvResult r = LNV_ERR_NOT_FOUND;
    BOOL still;
    @synchronized(self) { still = [wanted containsObject:key]; }
    if (!still) return;
    if (type.length != 0u) r = lnv_iosc_read_(type.UTF8String, &d);
    @synchronized(self) {
        if ([wanted containsObject:key]) {
            [done setObject:@[[NSNumber numberWithInt:(int)r], type, d != nil ? (id)d : (id)[NSNull null]] forKey:key];
        }
    }
    dispatch_async(dispatch_get_main_queue(), ^{ lnv_ios_kick_(); });
}
@end

static LnvIosClipReader_ *lnv_iosc_reader_(LnvClipReads_ *reads) { return (LnvIosClipReader_ *)(void *)reads->reader; }

LnvResult lnv_clip_aside_start_(LnvPlatform *p, LnvClipReads_ *reads, const LnvClipRead_ *read)
{
    LnvIosClipReader_ *reader = lnv_iosc_reader_(reads);
    char type[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    const size_t len = strlen(read->want);
    memcpy(type, read->want, len + 1u);
    if (reader == nil) {
        reader = [[LnvIosClipReader_ alloc] init];
        if (reader == nil) return LNV_ERR_OUT_OF_MEMORY;
        reads->reader = (struct LnvClipReader_ *)(void *)reader;
    }
    if (len >= 2u && type[len - 1u] == '*' && type[len - 2u] == '/' && !lnv_clip_first_of_(p, read->want, type)) type[0] = '\0';
    @autoreleasepool {
        NSNumber *key = [NSNumber numberWithUnsignedLongLong:read->id];
        NSString *name = [NSString stringWithUTF8String:type];
        @synchronized(reader) { [reader->wanted addObject:key]; }
        dispatch_async(reader->queue, ^{
            @autoreleasepool { [reader read:key type:name]; }
        });
    }
    return LNV_OK;
}

void lnv_clip_aside_forget_(LnvClipReads_ *reads, uint64_t id)
{
    LnvIosClipReader_ *reader = lnv_iosc_reader_(reads);
    NSNumber *key = [NSNumber numberWithUnsignedLongLong:id];
    @synchronized(reader) {
        [reader->wanted removeObject:key];
        [reader->done removeObjectForKey:key];
    }
}

void lnv_clip_aside_take_(LnvPlatform *p, LnvClipReads_ *reads)
{
    for (;;) {
        LnvIosClipReader_ *reader = lnv_iosc_reader_(reads);
        LnvClipRead_ *read = reads->first;
        NSArray *got = nil;
        @synchronized(reader) {
            for (; read != NULL && got == nil; read = got != nil ? read : read->next) {
                NSNumber *key = [NSNumber numberWithUnsignedLongLong:read->id];
                got = [[[reader->done objectForKey:key] retain] autorelease];
                if (got != nil) {
                    [reader->done removeObjectForKey:key];
                    [reader->wanted removeObject:key];
                }
            }
        }
        if (got == nil) return;
        {
            const LnvResult r = (LnvResult)[(NSNumber *)[got objectAtIndex:0u] intValue];
            const char *type = ((NSString *)[got objectAtIndex:1u]).UTF8String;
            id content = [got objectAtIndex:2u];
            NSData *d = [content isKindOfClass:[NSData class]] ? (NSData *)content : nil;
            const bool any = read->want[strlen(read->want) - 1u] == '*';
            lnv_clip_read_done_(p, read, r, any && lnv_platform_mime_is_plain_utf8_(type) ? "text/plain" : type, (const uint8_t *)d.bytes,
                                (size_t)d.length);          /* which may start another one */
        }
    }
}

void lnv_clip_aside_end_(LnvClipReads_ *reads)
{
    LnvIosClipReader_ *reader = lnv_iosc_reader_(reads);
    @synchronized(reader) {
        [reader->wanted removeAllObjects];
        [reader->done removeAllObjects];
    }
    reads->reader = NULL;
    [reader release];
}

/* ---- Changes ---------------------------------------------------------------------------------- */

void lnv_ios_clipboard_look_(bool first)
{
    const NSInteger now = [UIPasteboard generalPasteboard].changeCount;
    LnvPlatform *p;
    LnvEvent ev;
    if (now == g_iosc_change_ && !first) return;
    g_iosc_change_ = now;
    (void)lnv_ios_window_(&p);
    if (first || p == NULL) return;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_CLIPBOARD_CHANGED;
    ev.timestamp_ns = lnv_time_now_ns();
    (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
    lnv_ios_kick_();
}

#endif /* LNV_PLATFORM_HAS_IOS */
