/*
 * Lunivect Platform - native macOS Cocoa multi-format MIME clipboard (RFC-0026 §3, KI-404).
 * SPDX-License-Identifier: MIT
 *
 * Compiled with -fno-objc-arc (manual reference counting) and weak-linked against
 * UniformTypeIdentifiers (-weak_framework UniformTypeIdentifiers). Both writes and reads share
 * one MIME -> UTI mapping (`typeWithTag:tagClass:UTTagClassMIMEType conformingToType:nil`,
 * matching SDL's `UTTypeCreatePreferredIdentifierForTag(..., NULL)` so custom dynamic UTIs match
 * across processes and SDL applications). When native pasteboard lookup finds no match, the
 * caller falls back to SDL3 (preserving Finder file-URL -> `text/uri-list` synthesis).
 */
#include "platform_internal.h"

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#if defined(__APPLE__) && defined(TARGET_OS_OSX) && TARGET_OS_OSX

#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include <string.h>

/* Resolve a canonical MIME string to an autoreleased macOS UTI / NSPasteboardType.
 * Uses `typeWithTag:tagClass:conformingToType:nil` (no supertype constraint) so custom dynamic
 * UTIs match SDL3's `UTTypeCreatePreferredIdentifierForTag(kUTTagClassMIMEType, ..., NULL)`. */
NSString *lnv_cocoa_clip_uti_for_mime_(const char *canon, bool prefer_plain_text_uti)
{
    NSString *nsMime;
    if (canon == NULL || canon[0] == '\0') return nil;
    if (strcmp(canon, "text/plain") == 0) {
        if (prefer_plain_text_uti) {
            if (@available(macOS 11.0, *)) {
                return UTTypePlainText.identifier;
            }
            return @"public.plain-text";
        }
        return NSPasteboardTypeString;
    }
    if (lnv_platform_mime_is_plain_utf8_(canon)) {
        return NSPasteboardTypeString;
    }
    nsMime = [NSString stringWithUTF8String:canon];
    if (nsMime == nil) return nil;
    if (@available(macOS 11.0, *)) {
        UTType *ut = [UTType typeWithTag:nsMime tagClass:UTTagClassMIMEType conformingToType:nil];
        if (ut == nil) {
            ut = [UTType typeWithMIMEType:nsMime];
        }
        if (ut != nil && ut.identifier != nil) {
            return ut.identifier;
        }
    }
    return nsMime;
}

LnvResult lnv_cocoa_clipboard_set_data_(LnvPlatform *p, const LnvClipboardItem *items, uint32_t count)
{
    LnvResult result = LNV_OK;
    @autoreleasepool {
        NSPasteboard *pasteboard = [NSPasteboard generalPasteboard];
        NSPasteboardItem *newItem;
        bool has_plain_no_charset = false;
        bool has_plain_utf8 = false;
        uint32_t i;

        if (pasteboard == nil) {
            return lnv_platform_fail_(p, LNV_ERR_IO,
                                      "lnv_platform_clipboard_set_data: [NSPasteboard generalPasteboard] returned nil");
        }
        for (i = 0u; i < count; ++i) {
            char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
            if (lnv_platform_mime_canonicalize_(items[i].mime_type, canon, NULL)) {
                if (strcmp(canon, "text/plain") == 0) has_plain_no_charset = true;
                else if (lnv_platform_mime_is_plain_utf8_(canon)) has_plain_utf8 = true;
            }
        }

        newItem = [[NSPasteboardItem alloc] init];
        if (newItem == nil) {
            return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY,
                                      "lnv_platform_clipboard_set_data: failed to allocate NSPasteboardItem");
        }

        for (i = 0u; i < count; ++i) {
            char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
            NSString *uti;
            NSData *nsData;
            BOOL ok;

            (void)lnv_platform_mime_canonicalize_(items[i].mime_type, canon, NULL);
            uti = lnv_cocoa_clip_uti_for_mime_(canon, has_plain_utf8);
            if (uti == nil) {
                [newItem release];
                return lnv_platform_fail_(p, LNV_ERR_IO,
                                          "lnv_platform_clipboard_set_data: failed to map MIME '%s' to UTI",
                                          canon);
            }
            nsData = (items[i].size > 0u)
                         ? [NSData dataWithBytes:items[i].data length:(NSUInteger)items[i].size]
                         : [NSData data];
            if (nsData == nil) {
                [newItem release];
                return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY,
                                          "lnv_platform_clipboard_set_data: failed to allocate NSData");
            }
            ok = [newItem setData:nsData forType:uti];
            if (!ok) {
                [newItem release];
                return lnv_platform_fail_(p, LNV_ERR_IO,
                                          "lnv_platform_clipboard_set_data: NSPasteboardItem setData:forType: failed for '%s'",
                                          canon);
            }
            /* Publish both public.utf8-plain-text and public.plain-text when only one alias was given. */
            if (lnv_platform_mime_is_plain_utf8_(canon) &&
                !(strcmp(canon, "text/plain") == 0 && has_plain_utf8) &&
                !(strcmp(canon, "text/plain") != 0 && has_plain_no_charset)) {
                NSString *plainUti = lnv_cocoa_clip_uti_for_mime_("text/plain", true);
                if (plainUti != nil && ![plainUti isEqualToString:uti]) {
                    (void)[newItem setData:nsData forType:plainUti];
                }
            }
        }

        [pasteboard clearContents];
        if (![pasteboard writeObjects:@[newItem]]) {
            result = lnv_platform_fail_(p, LNV_ERR_IO,
                                        "lnv_platform_clipboard_set_data: NSPasteboard writeObjects: failed");
        }
        [newItem release];
    }
    return result;
}

static LnvResult lnv_cocoa_clip_copy_nsdata_(LnvPlatform *p, NSData *nsData, uint8_t **out_data, size_t *out_size)
{
    size_t len = (size_t)[nsData length];
    uint8_t *buf;
    if (len > (size_t)LNV_CLIPBOARD_MAX_BYTES) {
        return lnv_platform_fail_(p, LNV_ERR_LIMIT_EXCEEDED,
                                  "lnv_platform_clipboard_get_data: payload (%zu bytes) exceeds %u byte limit",
                                  len, (unsigned)LNV_CLIPBOARD_MAX_BYTES);
    }
    if (len == 0u) {
        *out_data = NULL;
        *out_size = 0u;
        return LNV_OK;
    }
    buf = (uint8_t *)lnv_platform_clip_alloc_(p, len, 1u);
    if (buf == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_clipboard_get_data: out of memory");
    }
    [nsData getBytes:buf length:(NSUInteger)len];
    *out_data = buf;
    *out_size = len;
    return LNV_OK;
}

LnvResult lnv_cocoa_clipboard_get_data_(LnvPlatform *p, const char *mime_type, uint8_t **out_data, size_t *out_size,
                                        bool *out_found)
{
    LnvResult result = LNV_ERR_NOT_FOUND;
    *out_found = false;
    *out_data = NULL;
    *out_size = 0u;
    @autoreleasepool {
        char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
        NSPasteboard *pasteboard = [NSPasteboard generalPasteboard];
        if (pasteboard == nil || !lnv_platform_mime_canonicalize_(mime_type, canon, NULL)) {
            return LNV_ERR_NOT_FOUND;
        }
        if (lnv_platform_mime_is_plain_utf8_(canon)) {
            /* Use stringForType:NSPasteboardTypeString so AppKit handles UTF-16/UTF-8 conversion. */
            NSString *str = [pasteboard stringForType:NSPasteboardTypeString];
            if (str != nil) {
                NSData *utf8Data = [str dataUsingEncoding:NSUTF8StringEncoding];
                *out_found = true;
                if (utf8Data == nil) {
                    return lnv_platform_fail_(p, LNV_ERR_IO,
                                              "lnv_platform_clipboard_get_data: UTF-8 encoding failed");
                }
                return lnv_cocoa_clip_copy_nsdata_(p, utf8Data, out_data, out_size);
            }
            /* Fallback: check raw item data for empty/plain-text pasteboard entries. */
            {
                NSString *plainUti = lnv_cocoa_clip_uti_for_mime_("text/plain", true);
                NSArray<NSPasteboardItem *> *pbItems = [pasteboard pasteboardItems];
                for (NSPasteboardItem *item in pbItems) {
                    NSData *raw = [item dataForType:NSPasteboardTypeString];
                    if (raw == nil && plainUti != nil) raw = [item dataForType:plainUti];
                    if (raw != nil) {
                        *out_found = true;
                        return lnv_cocoa_clip_copy_nsdata_(p, raw, out_data, out_size);
                    }
                }
            }
            return LNV_ERR_NOT_FOUND;
        }

        {
            NSString *uti = lnv_cocoa_clip_uti_for_mime_(canon, false);
            NSArray<NSPasteboardItem *> *pbItems;
            if (uti == nil) return LNV_ERR_NOT_FOUND;
            pbItems = [pasteboard pasteboardItems];
            for (NSPasteboardItem *item in pbItems) {
                NSData *itemData = [item dataForType:uti];
                if (itemData == nil) {
                    NSString *avail = [item availableTypeFromArray:@[uti]];
                    if (avail != nil) itemData = [item dataForType:avail];
                }
                if (itemData != nil) {
                    *out_found = true;
                    return lnv_cocoa_clip_copy_nsdata_(p, itemData, out_data, out_size);
                }
            }
        }
    }
    return result;
}

bool lnv_cocoa_clipboard_has_format_(LnvPlatform *p, const char *mime_type)
{
    bool found = false;
    LNV_UNUSED(p);
    @autoreleasepool {
        char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
        NSPasteboard *pasteboard = [NSPasteboard generalPasteboard];
        if (pasteboard == nil || !lnv_platform_mime_canonicalize_(mime_type, canon, NULL)) {
            return false;
        }
        if (lnv_platform_mime_is_plain_utf8_(canon)) {
            NSString *plainUti = lnv_cocoa_clip_uti_for_mime_("text/plain", true);
            NSArray<NSPasteboardType> *candidates =
                (plainUti != nil) ? @[NSPasteboardTypeString, plainUti] : @[NSPasteboardTypeString];
            if ([pasteboard availableTypeFromArray:candidates] != nil ||
                [pasteboard canReadItemWithDataConformingToTypes:@[NSPasteboardTypeString]]) {
                found = true;
            }
            return found;
        }
        {
            NSString *uti = lnv_cocoa_clip_uti_for_mime_(canon, false);
            NSArray<NSPasteboardItem *> *pbItems;
            if (uti == nil) return false;
            pbItems = [pasteboard pasteboardItems];
            for (NSPasteboardItem *item in pbItems) {
                if ([[item types] containsObject:uti]) {
                    return true;
                }
            }
            if ([pasteboard canReadItemWithDataConformingToTypes:@[uti]]) {
                found = true;
            }
        }
    }
    return found;
}

LnvResult lnv_cocoa_clipboard_list_formats_(LnvPlatform *p, LnvStrBuf *out_nul_separated, uint32_t *out_count)
{
    LnvResult result = LNV_OK;
    *out_count = 0u;
    @autoreleasepool {
        NSPasteboard *pasteboard = [NSPasteboard generalPasteboard];
        LnvClipListBuilder_ b;
        NSArray<NSPasteboardItem *> *pbItems;
        if (pasteboard == nil) {
            return lnv_platform_fail_(p, LNV_ERR_IO,
                                      "lnv_platform_clipboard_list_formats: [NSPasteboard generalPasteboard] returned nil");
        }
        lnv_platform_clip_list_init_(&b, out_nul_separated);
        pbItems = [pasteboard pasteboardItems];
        for (NSPasteboardItem *item in pbItems) {
            NSArray<NSPasteboardType> *types = [item types];
            for (NSPasteboardType type in types) {
                if ([type isEqualToString:NSPasteboardTypeString]) {
                    result = lnv_platform_clip_list_add_(&b, "text/plain;charset=utf-8");
                    if (result == LNV_OK) result = lnv_platform_clip_list_add_(&b, "text/plain");
                } else {
                    const char *typeUtf8 = [type UTF8String];
                    if (@available(macOS 11.0, *)) {
                        UTType *ut = [UTType typeWithIdentifier:type];
                        NSString *mime = (ut != nil) ? [ut preferredMIMEType] : nil;
                        if (mime != nil) {
                            const char *mimeUtf8 = [mime UTF8String];
                            if (mimeUtf8 != NULL) {
                                result = lnv_platform_clip_list_add_(&b, mimeUtf8);
                                if (result == LNV_OK && strcmp(mimeUtf8, "text/plain") == 0) {
                                    result = lnv_platform_clip_list_add_(&b, "text/plain;charset=utf-8");
                                }
                            }
                        }
                    } else if (typeUtf8 != NULL) {
                        /* Fallback UTI -> MIME mapping for macOS 10.x (41#18). */
                        const char *fb = NULL;
                        if ([type isEqualToString:@"public.html"]) fb = "text/html";
                        else if ([type isEqualToString:@"public.rtf"]) fb = "text/rtf";
                        else if ([type isEqualToString:@"public.png"]) fb = "image/png";
                        else if ([type isEqualToString:@"public.jpeg"]) fb = "image/jpeg";
                        else if ([type isEqualToString:@"com.microsoft.bmp"]) fb = "image/bmp";
                        else if ([type isEqualToString:@"public.file-url"]) fb = "text/uri-list";
                        else if ([type isEqualToString:@"public.utf8-plain-text"]) fb = "text/plain;charset=utf-8";
                        if (fb != NULL) {
                            result = lnv_platform_clip_list_add_(&b, fb);
                            if (result == LNV_OK && strcmp(fb, "text/plain;charset=utf-8") == 0) {
                                result = lnv_platform_clip_list_add_(&b, "text/plain");
                            }
                        }
                    }
                    if (result == LNV_OK && typeUtf8 != NULL && strchr(typeUtf8, '/') != NULL) {
                        result = lnv_platform_clip_list_add_(&b, typeUtf8);
                    }
                }
                if (result != LNV_OK) {
                    return lnv_platform_fail_(p, result, "lnv_platform_clipboard_list_formats: out of memory");
                }
            }
        }
        *out_count = b.count;
    }
    return result;
}

LnvResult lnv_cocoa_clipboard_clear_(LnvPlatform *p)
{
    @autoreleasepool {
        NSPasteboard *pasteboard = [NSPasteboard generalPasteboard];
        if (pasteboard == nil) {
            return lnv_platform_fail_(p, LNV_ERR_IO,
                                      "lnv_platform_clipboard_clear: [NSPasteboard generalPasteboard] returned nil");
        }
        [pasteboard clearContents];
    }
    return LNV_OK;
}

#endif /* __APPLE__ && TARGET_OS_OSX */
