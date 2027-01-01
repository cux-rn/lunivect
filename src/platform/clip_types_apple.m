/*
 * Lunivect Platform - MIME types and the names that macOS and iOS have for them, for the clipboard and for a drag (KI-404, T7-IOS-01).
 * Manual reference counting (ADR-0012).
 * SPDX-License-Identifier: MIT
 */
#include "platform_internal.h"

#if defined(__APPLE__)
#  include <TargetConditionals.h>

#import <Foundation/Foundation.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#include <string.h>

#define LNV_UTF8_TEXT_ @"public.utf8-plain-text"     /* NSPasteboardTypeString */

/* Resolve a canonical MIME string to an autoreleased macOS UTI / NSPasteboardType.
 * Uses `typeWithTag:tagClass:conformingToType:nil` (no supertype constraint) so custom dynamic
 * UTIs match SDL3's `UTTypeCreatePreferredIdentifierForTag(kUTTagClassMIMEType, ..., NULL)`. */
NSString *lnv_cocoa_clip_uti_for_mime_(const char *canon, bool prefer_plain_text_uti)
{
    NSString *nsMime;
    if (canon == NULL || canon[0] == '\0') return nil;
    if (strcmp(canon, "text/plain") == 0) {
        if (prefer_plain_text_uti) {
            if (@available(macOS 11.0, iOS 14.0, *)) {
                return UTTypePlainText.identifier;
            }
            return @"public.plain-text";
        }
        return LNV_UTF8_TEXT_;
    }
    if (lnv_platform_mime_is_plain_utf8_(canon)) {
        return LNV_UTF8_TEXT_;
    }
    nsMime = [NSString stringWithUTF8String:canon];
    if (nsMime == nil) return nil;
    if (@available(macOS 11.0, iOS 14.0, *)) {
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

LnvResult lnv_cocoa_clip_list_types_(LnvClipListBuilder_ *b, NSArray<NSString *> *types)
{
    LnvResult result = LNV_OK;
    for (NSString *type in types) {
        if ([type isEqualToString:LNV_UTF8_TEXT_]) {
            result = lnv_platform_clip_list_add_(b, "text/plain;charset=utf-8");
            if (result == LNV_OK) result = lnv_platform_clip_list_add_(b, "text/plain");
#if TARGET_OS_OSX
        } else if ([type isEqualToString:@"public.file-url"]) {      /* which the system has no MIME type for */
            result = lnv_platform_clip_list_add_(b, "text/uri-list");
#endif
        } else {
            const char *typeUtf8 = [type UTF8String];
            if (@available(macOS 11.0, iOS 14.0, *)) {
                UTType *ut = [UTType typeWithIdentifier:type];
                NSString *mime = (ut != nil) ? [ut preferredMIMEType] : nil;
                if (mime != nil) {
                    const char *mimeUtf8 = [mime UTF8String];
                    if (mimeUtf8 != NULL) {
                        result = lnv_platform_clip_list_add_(b, mimeUtf8);
                        if (result == LNV_OK && strcmp(mimeUtf8, "text/plain") == 0) {
                            result = lnv_platform_clip_list_add_(b, "text/plain;charset=utf-8");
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
                    result = lnv_platform_clip_list_add_(b, fb);
                    if (result == LNV_OK && strcmp(fb, "text/plain;charset=utf-8") == 0) {
                        result = lnv_platform_clip_list_add_(b, "text/plain");
                    }
                }
            }
            if (result == LNV_OK && typeUtf8 != NULL && strchr(typeUtf8, '/') != NULL) {
                result = lnv_platform_clip_list_add_(b, typeUtf8);
            }
        }
        if (result != LNV_OK) return result;
    }
    return LNV_OK;
}

#endif /* __APPLE__ */
