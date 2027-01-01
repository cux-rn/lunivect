/*
 * Lunivect Platform - what lies on a pasteboard of a Mac (RFC-0040 section 7.3). Manual reference counting (ADR-0012).
 * SPDX-License-Identifier: MIT
 */
#include "platform_internal.h"

#if defined(__APPLE__)
#  include <TargetConditionals.h>
#endif

#if defined(__APPLE__) && defined(TARGET_OS_OSX) && TARGET_OS_OSX

#include "clip_formats.h"
#include "pasteboard_cocoa.h"

#include <SDL3/SDL.h>
#include <math.h>
#include <string.h>

/* Programs take HTML without a word about its encoding for Latin-1. Browsers write exactly this before theirs, so it is what gets taken away
 * again: what comes from Lunivect arrives byte for byte. */
static const char lnv_cocoa_html_mark_[] = "<meta charset='utf-8'>";

@implementation LnvCocoaGiver_
- (void)dealloc
{
    if (let_go != NULL && user != NULL) let_go(user);
    [names release];
    [super dealloc];
}
- (void)pasteboard:(NSPasteboard *)pasteboard item:(NSPasteboardItem *)item provideDataForType:(NSPasteboardType)type
{
    NSString *mime;
    NSData *data;
    (void)pasteboard;
    if (![NSThread isMainThread]) {
        /* Something else in this process reads our content on a thread of its own: it waits, and the application hears of it where it always does. */
        dispatch_sync(dispatch_get_main_queue(), ^{ [self pasteboard:pasteboard item:item provideDataForType:type]; });
        return;
    }
    mime = [names objectForKey:type];
    if (mime == nil || user == NULL) return;
    data = give(user, mime.UTF8String, type);
    if (data != nil) (void)[item setData:data forType:type];
}
- (void)pasteboardFinishedWithDataProvider:(NSPasteboard *)pasteboard
{
    (void)pasteboard;
    if (user != NULL && finished != NULL) finished(user);
}
@end

void lnv_cocoa_board_types_(LnvPlatform *p, NSPasteboard *pb, LnvCocoaTypes_ *out)
{
    LnvClipListBuilder_ b;
    LnvStrBuf all;
    bool text = false;
    int round;
    out->count = 0u;
    lnv_strbuf_init(&all, p->allocator);
    lnv_platform_clip_list_init_(&b, &all);
    if (lnv_cocoa_clip_list_types_(&b, pb.types) == LNV_OK) {
        for (round = 0; round < 2; ++round) {              /* whoever takes the first that fits wants the files and not their names */
            size_t at = 0u;
            while (at < all.len && out->count < LNV_TRANSFER_MAX_TYPES) {
                const char *name = all.data + at;
                const size_t len = strlen(name);           /* the builder ends each with a NUL */
                at += len + 1u;
                if ((strcmp(name, "text/uri-list") == 0) != (round == 0)) continue;
                if (strncmp(name, "text/plain", 10u) == 0 && (name[10] == '\0' || name[10] == ';')) {
                    if (text) continue;
                    text = true;
                    name = "text/plain";
                }
                if (strlen(name) > LNV_TRANSFER_MAX_TYPE_LEN) continue;
                memcpy(out->text[out->count], name, strlen(name) + 1u);
                out->names[out->count] = out->text[out->count];
                out->count++;
            }
        }
    }
    lnv_strbuf_destroy(&all);
}

static NSData *lnv_cocoa_board_text_(NSPasteboard *pb)
{
    /* AppKit converts whatever text there is. */
    NSString *s = [pb stringForType:NSPasteboardTypeString];
    NSString *plain = lnv_cocoa_clip_uti_for_mime_("text/plain", true);
    if (s != nil) return [s dataUsingEncoding:NSUTF8StringEncoding allowLossyConversion:YES];
    for (NSPasteboardItem *item in pb.pasteboardItems) {   /* an empty one, or one that is only called text */
        NSData *raw = [item dataForType:NSPasteboardTypeString];
        if (raw == nil && plain != nil) raw = [item dataForType:plain];
        if (raw != nil) return raw;
    }
    return nil;
}

/* Each item of a pasteboard is one file. */
static LnvResult lnv_cocoa_board_list_(NSPasteboard *pb, NSData **out)
{
    NSMutableString *list = [NSMutableString string];
    for (NSPasteboardItem *item in pb.pasteboardItems) {
        NSString *s = [item stringForType:NSPasteboardTypeFileURL];
        NSURL *u = s != nil ? [NSURL URLWithString:s] : nil;
        if (s == nil) continue;
        if (u.isFileReferenceURL && u.filePathURL != nil) s = u.filePathURL.absoluteString;   /* the Finder passes the number of a file */
        [list appendString:s];
        [list appendString:@"\r\n"];
        if (list.length > LNV_TRANSFER_MAX_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    }
    if (list.length > 0u) *out = [list dataUsingEncoding:NSUTF8StringEncoding];
    return LNV_OK;
}

static NSData *lnv_cocoa_html_in_(NSData *d)
{
    const uint8_t *b = (const uint8_t *)d.bytes;
    const NSUInteger mark = sizeof(lnv_cocoa_html_mark_) - 1u;
    if (d.length >= 2u && ((b[0] == 0xFFu && b[1] == 0xFEu) || (b[0] == 0xFEu && b[1] == 0xFFu))) {
        NSString *s = [[[NSString alloc] initWithData:d encoding:NSUTF16StringEncoding] autorelease];
        return s != nil ? [s dataUsingEncoding:NSUTF8StringEncoding allowLossyConversion:YES] : d;
    }
    if (d.length >= mark && memcmp(b, lnv_cocoa_html_mark_, mark) == 0) return [d subdataWithRange:NSMakeRange(mark, d.length - mark)];
    return d;
}

LnvResult lnv_cocoa_board_read_(NSPasteboard *pb, const char *canon, NSData **out)
{
    LnvResult r = LNV_OK;
    *out = nil;
    if (lnv_platform_mime_is_plain_utf8_(canon)) {
        *out = lnv_cocoa_board_text_(pb);
    } else {
        NSString *uti = lnv_cocoa_clip_uti_for_mime_(canon, false);
        if (strcmp(canon, "text/uri-list") == 0) r = lnv_cocoa_board_list_(pb, out);
        if (r == LNV_OK && *out == nil && uti != nil) {
            for (NSPasteboardItem *item in pb.pasteboardItems) {
                *out = [item dataForType:uti];
                if (*out != nil) break;
            }
        }
        if (*out != nil && strcmp(canon, "text/html") == 0) *out = lnv_cocoa_html_in_(*out);
    }
    if (r == LNV_OK && *out == nil) r = LNV_ERR_NOT_FOUND;
    if (r == LNV_OK && (*out).length > LNV_TRANSFER_MAX_BYTES) r = LNV_ERR_LIMIT_EXCEEDED;
    if (r != LNV_OK) *out = nil;
    return r;
}

NSData *lnv_cocoa_board_out_(NSString *uti, const void *data, size_t size)
{
    if ([uti isEqualToString:NSPasteboardTypeHTML]) {
        NSMutableData *d = [NSMutableData dataWithCapacity:size + sizeof(lnv_cocoa_html_mark_)];
        [d appendBytes:lnv_cocoa_html_mark_ length:sizeof(lnv_cocoa_html_mark_) - 1u];
        if (size > 0u) [d appendBytes:data length:size];
        return d;
    }
    return size > 0u ? [NSData dataWithBytes:data length:size] : [NSData data];
}

NSArray<NSURL *> *lnv_cocoa_board_files_(const LnvPlatform *p, const struct LnvClipConv_ *conv, const void *list, size_t size)
{
    NSMutableArray<NSURL *> *urls = nil;
    LnvTransferFiles_ files;
    uint32_t i;
    memset(&files, 0, sizeof(files));
    if (conv == NULL || conv->list_decode(p->allocator, (const uint8_t *)list, size, true, &files) != LNV_OK) return nil;
    if (files.count > 0u && files.skipped == 0u) {
        urls = [NSMutableArray arrayWithCapacity:files.count];
        for (i = 0u; i < files.count; ++i) {
            NSString *path = [NSString stringWithUTF8String:files.paths[i]];
            /* Told whether it is a folder, it does not go and look: the files need not be there yet. */
            if (path != nil) [urls addObject:[NSURL fileURLWithPath:path isDirectory:[path hasSuffix:@"/"]]];
        }
    }
    lnv_transfer_files_free_(p->allocator, &files);
    return urls;
}

NSWindow *lnv_cocoa_nswindow_(const LnvPlatformWindow *w)
{
    SDL_Window *win = w != NULL ? (SDL_Window *)lnv_sdl_window_handle_for_test_(w) : NULL;
    return win != NULL ? (NSWindow *)SDL_GetPointerProperty(SDL_GetWindowProperties(win), SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, NULL) : nil;
}

NSWindow *lnv_cocoa_window_at_(NSPoint screen)
{
    const NSInteger number = [NSWindow windowNumberAtPoint:screen belowWindowWithWindowNumber:0];
    return number > 0 ? [NSApp windowWithWindowNumber:number] : nil;
}

bool lnv_cocoa_window_covered_(const LnvPlatformWindow *w, LnvVec2 at, bool *out_ours)
{
    bool other = false;
    *out_ours = false;
    if (w == NULL || !isfinite(at.x) || !isfinite(at.y)) return false;
    @autoreleasepool {
        NSWindow *own = lnv_cocoa_nswindow_(w), *there;
        NSView *view = own.contentView;
        NSPoint pt = NSMakePoint((CGFloat)at.x, (CGFloat)at.y);
        if (view == nil) return false;
        if (!view.isFlipped) pt.y = view.bounds.size.height - pt.y;
        there = lnv_cocoa_window_at_([own convertPointToScreen:[view convertPoint:pt toView:nil]]);
        *out_ours = there != nil;
        other = there != own;
    }
    return other;
}

#endif /* __APPLE__ && TARGET_OS_OSX */
