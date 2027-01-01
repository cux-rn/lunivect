/*
 * Lunivect Platform - content for the clipboard and for a drag that is made when it is asked for, and reading without waiting
 * (RFC-0040 §6.2, §7).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_PLATFORM_CLIPBOARD_OFFER_H
#define LUNIVECT_PLATFORM_CLIPBOARD_OFFER_H

#include "platform_internal.h"

LNV_EXTERN_C_BEGIN

/* ---- What has been offered and has not been made yet --------------------------------------------------------------- */

/* Windows: one format that has been announced for a type. */
typedef struct LnvClipSlot_ {
    uint32_t format;
    uint8_t kind;                       /* LnvW32Kind_ */
    uint8_t type;                       /* index in offer.types */
    bool made;                          /* Windows has it, and does not ask again */
} LnvClipSlot_;

struct LnvClipOffer_ {
    LnvDataOffer offer;                 /* `types` are copies of what the application has written, without doubles */
    const char *what;                   /* "clipboard" or "drag", for the log */
    const char *const *canon;           /* the same types, canonical */
    LnvClipSlot_ *slots;                /* 2 * type_count */
    uint32_t slot_count;
    uint64_t empty;                     /* a bit for each type whose content has turned out to be nothing */
    bool files_made;                    /* make_files has run; it does so once */
    LnvResult files_result;             /* what it said */
    uint32_t busy;                      /* the application is making content: it is not released before that is done */
    bool lost;                          /* nobody can ask any more */
    size_t bytes;                       /* of this block */
};

/* A copy of the offer with the names, without those that mean the same as an earlier one. NULL: `out_r` says why, and it is in the log. */
LnvClipOffer_ *lnv_clip_offer_copy_(LnvPlatform *p, const LnvDataOffer *offer, const char *what, LnvResult *out_r, const char *fn);
/* The caller still owns what was offered. */
void lnv_clip_offer_free_(LnvPlatform *p, LnvClipOffer_ *o);
/* The content of a type; logs why there is none. `out` is empty after an error. */
LnvResult lnv_clip_offer_provide_(LnvPlatform *p, LnvClipOffer_ *o, uint32_t type, LnvStrBuf *out);
bool lnv_clip_offer_is_files_(const LnvClipOffer_ *o, uint32_t type);
/* Somebody is about to open the files that `provide` has named: LNV_OK if they are there. */
LnvResult lnv_clip_offer_files_(LnvPlatform *p, LnvClipOffer_ *o);
/* Both, for the clipboard: whoever gets the names opens the files. */
LnvResult lnv_clip_offer_paste_(LnvPlatform *p, LnvClipOffer_ *o, uint32_t type, LnvStrBuf *out);
/* Nobody can ask any more: releases it, or lets the one do that who is busy with it. */
void lnv_clip_offer_end_(LnvPlatform *p, LnvClipOffer_ *o);

/* ---- Reading ------------------------------------------------------------------------------------------------------ */

#define LNV_CLIP_MAX_READS_ 8u

typedef struct LnvClipRead_ {
    struct LnvClipRead_ *next;
    uint64_t id;
    LnvClipboardReadFn fn;
    void *user;
    bool cancelled;
    char want[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];   /* canonical; "image/" + "*" */
} LnvClipRead_;

struct LnvClipReads_ {
    LnvClipRead_ *first, *last;
    uint32_t count;
    uint64_t next_id;
    bool closing;
    struct LnvClipReader_ *reader;      /* where another thread reads: shared with it */
};

/* Takes the read out of the list and calls its function. */
void lnv_clip_read_done_(LnvPlatform *p, LnvClipRead_ *read, LnvResult result, const char *type, const uint8_t *data, size_t size);

#if defined(_WIN32)
LnvResult lnv_win32_clip_offer_put_(LnvPlatform *p, LnvClipOffer_ *o, const char *fn);
/* Makes the rest, and tries this often, each 5 ms, to open the clipboard. */
LnvResult lnv_win32_clip_offer_flush_(LnvPlatform *p, uint32_t tries, const char *fn);

#endif

#if defined(__APPLE__) && defined(LNV_PLATFORM_HAS_SDL3)
/* offer_cocoa.m. Reading stays on this thread there: NSPasteboard does not bear another one. */
#define LNV_CLIP_COCOA_ 1
LnvResult lnv_cocoa_clip_offer_put_(LnvPlatform *p, LnvClipOffer_ *o, const char *fn);
/* Makes what has not been made yet, as far as it can be, and releases the offer. */
void lnv_cocoa_clip_offer_flush_(LnvPlatform *p);
const struct LnvCocoaDragNew_ *lnv_cocoa_drag_new_(void);
#endif

#if defined(_WIN32) || defined(LNV_PLATFORM_HAS_IOS) || (defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3))
/* Reading asynchronously where the system can: Windows (clipboard_offer_win32.c), iOS (ios_clipboard.m), Linux X11 (clipboard_offer_x11.c). */
#define LNV_CLIP_ASIDE_ 1
LnvResult lnv_clip_aside_start_(LnvPlatform *p, LnvClipReads_ *reads, const LnvClipRead_ *read);
void lnv_clip_aside_forget_(LnvClipReads_ *reads, uint64_t id);
/* lnv_clip_read_done_ for each that is through. */
void lnv_clip_aside_take_(LnvPlatform *p, LnvClipReads_ *reads);
void lnv_clip_aside_end_(LnvClipReads_ *reads);
/* The first type on the clipboard that fits to "image/" + "*". */
bool lnv_clip_first_of_(LnvPlatform *p, const char *want, char type[LNV_CLIPBOARD_MAX_MIME_LEN + 1u]);
#endif

LNV_EXTERN_C_END

#endif /* LUNIVECT_PLATFORM_CLIPBOARD_OFFER_H */
