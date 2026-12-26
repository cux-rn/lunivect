/*
 * Lunivect Core - content that goes from one place to another: dragging and the clipboard (RFC-0040).
 * SPDX-License-Identifier: MIT
 *
 * Shared by Platform and UI, which do not depend on each other. An offer names the types that somebody can have and
 * makes the content when it is asked for. A drop input is a drag of the system over a window.
 * @stability experimental
 */
#ifndef LUNIVECT_CORE_TRANSFER_H
#define LUNIVECT_CORE_TRANSFER_H

#include "lunivect/core/event.h"
#include "lunivect/core/math.h"
#include "lunivect/core/text.h"

LNV_EXTERN_C_BEGIN

#define LNV_TRANSFER_MAX_TYPES    64u                    /* more types than this: the first 64 count */
#define LNV_TRANSFER_MAX_TYPE_LEN 128u                   /* bytes of a type name */
#define LNV_TRANSFER_MAX_BYTES    (64u * 1024u * 1024u)  /* one content */
#define LNV_TRANSFER_MAX_FILES    65536u                 /* files in one content */

/**
 * Content that is made when somebody asks for it. Used for dragging and for the clipboard.
 * `types` are MIME types, best first. Two have a meaning on every platform:
 *   "text/plain"    UTF-8 text
 *   "text/uri-list" files, as file: URLs separated by CRLF (RFC 2483)
 * `provide` appends the content of one type to `out`. It runs on the platform thread, possibly in the middle of an
 * event of the application: it may read application data, but not change the UI, the clipboard or a drag, and not
 * wait for the user. It may run several times or never, and long before anything is dropped: the Explorer asks for the
 * files as soon as the pointer comes over one of its windows. After a failure the receiver gets nothing for that type.
 * `make_files` (optional) is for programs that first have to make the files, such as those in an archive: `provide` may
 * give "text/uri-list" the names of files that are not there yet then. It runs under the same rules, at most once, when
 * the receiver is about to open them: when a drag was dropped somewhere and somebody has asked for the files, or after
 * `provide` when they are pasted. All of them have to be there when it returns. After a failure nothing was dropped or
 * pasted. Where a clipboard cannot ask later, that is right after they were copied.
 * `release` (optional) runs exactly once, when nobody can ask any more.
 * A function that takes an offer owns it after LNV_OK and calls `release` later; after an error it does not own it
 * and `release` does not run. The array `types` and its strings are copied.
 * @stability experimental
 */
typedef struct LnvDataOffer {
    uint32_t size;                     /* = sizeof(LnvDataOffer) */
    uint32_t type_count;               /* 1 .. LNV_TRANSFER_MAX_TYPES */
    const char *const *types;
    LnvResult (*provide)(void *user, const char *type, LnvStrBuf *out);
    void (*release)(void *user);
    void *user;
    LnvResult (*make_files)(void *user);   /* default NULL: the files are there; read only when `size` covers it */
} LnvDataOffer;

/**
 * Return an empty LnvDataOffer with `size = sizeof(LnvDataOffer)`.
 * @thread any-thread
 * @ownership None.
 * @return The offer by value.
 * @stability experimental
 */
LNV_INLINE LnvDataOffer lnv_data_offer_default(void)
{
    LnvDataOffer o;
    o.size = (uint32_t)sizeof(LnvDataOffer);
    o.type_count = 0u;
    o.types = NULL;
    o.provide = NULL;
    o.release = NULL;
    o.user = NULL;
    o.make_files = NULL;
    return o;
}

/** What happens to a drag of the system over a window. @stability experimental */
typedef uint32_t LnvDropPhase;
#define LNV_DROP_PHASE_OVER  0u        /* entered, moved, or the modifier keys changed */
#define LNV_DROP_PHASE_LEAVE 1u        /* left the window, or cancelled */
#define LNV_DROP_PHASE_DROP  2u        /* released, and the content is here (or has failed) */

/**
 * A drag of the system over a window. Pointers are valid during the call that gets it.
 * @stability experimental
 */
typedef struct LnvDropInput {
    uint32_t size;                     /* = sizeof(LnvDropInput) */
    LnvDropPhase phase;
    uint64_t window_id;
    LnvVec2 position;                  /* in the window, DIP */
    LnvKeyMods mods;
    LnvDragAction allowed;             /* by the source; COPY when the system does not tell. With `session`: to other programs,
                                        * lnv_ui_drop_input knows itself what its own windows may do */
    LnvDragAction proposed;            /* by the system, one of `allowed`; NONE: it does not tell */
    const char *const *types;          /* MIME types, best first */
    uint32_t type_count;
    void *session;                     /* what the program that receives it gave the system when it started this very
                                        * drag itself; NULL: the drag comes from another program */
    /* DROP: the content of the type that the last reply asked for */
    LnvResult result;                  /* not LNV_OK: it could not be fetched, there is no data */
    const char *type;                  /* one of `types`; not NULL when `result` is LNV_OK, unless `session` is set */
    const uint8_t *data;
    size_t data_size;
    const char *const *files;          /* "text/uri-list": the local files, checked, absolute UTF-8 paths */
    uint32_t file_count;
    uint32_t skipped;                  /* entries that are not local files, or whose name is not valid Unicode */
} LnvDropInput;

/**
 * Return an empty LnvDropInput (OVER, no types) with `size = sizeof(LnvDropInput)`.
 * @thread any-thread
 * @ownership None.
 * @return The input by value.
 * @stability experimental
 */
LNV_INLINE LnvDropInput lnv_drop_input_default(void)
{
    LnvDropInput in;
    in.size = (uint32_t)sizeof(LnvDropInput);
    in.phase = LNV_DROP_PHASE_OVER;
    in.window_id = 0u;
    in.position = lnv_vec2(0.0f, 0.0f);
    in.mods = 0u;
    in.allowed = LNV_DRAG_ACTION_COPY;
    in.proposed = LNV_DRAG_ACTION_NONE;
    in.types = NULL;
    in.type_count = 0u;
    in.session = NULL;
    in.result = LNV_OK;
    in.type = NULL;
    in.data = NULL;
    in.data_size = 0u;
    in.files = NULL;
    in.file_count = 0u;
    in.skipped = 0u;
    return in;
}

/**
 * The answer to an LnvDropInput.
 * OVER: `action` NONE refuses; `type` is an index into `types`, the content to fetch when it is released.
 * DROP: `action` is what was done with the content; NONE: nothing, which it always is when LnvDropInput.result is not LNV_OK.
 * @stability experimental
 */
typedef struct LnvDropReply {
    LnvDragAction action;
    uint32_t type;
} LnvDropReply;

/** Receives drags of the system. Answer in `out` before returning. @stability experimental */
typedef void (*LnvDropFn)(void *user, const LnvDropInput *in, LnvDropReply *out);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_TRANSFER_H */
