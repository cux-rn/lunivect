/*
 * Lunivect App - from the semantic tree to what a person listens to, one thing after the other (RFC-0059 §2). For the bridges to
 * VoiceOver and TalkBack, which read what they are given and nothing else; without a system, so that a desktop can test it. No program for
 * Windows or Linux has it. Everything on the thread of the UI. Internal.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_APP_A11Y_TREE_H
#define LUNIVECT_APP_A11Y_TREE_H

#include "a11y_name.h"

LNV_EXTERN_C_BEGIN

/* ==== One node ================================================================================ */

typedef struct LnvA11yNode_ {
    LnvSemanticId id;
    LnvSemanticRole role;                  /* a BUTTON also for what can be clicked and does not say what it is */
    const char *name, *value, *hint;       /* in the buffer, until it changes; "" = nothing. Never the text of a password */
    uint32_t states, actions;              /* LNV_SEM_STATE_*, LNV_SEM_ACTION_* */
    LnvSemanticFlags flags;
    LnvRect bounds;                        /* DIP in the window */
    uint32_t level;                        /* of a heading, 1 to 6, or how deep in a tree (a TREE_ITEM); 0 = neither */
    uint32_t place, places;                /* pos_in_set, set_size */
} LnvA11yNode_;

/* Appends the strings to `text`. LNV_ERR_NOT_FOUND or LNV_ERR_STALE_HANDLE: it is not there any more. */
LnvResult lnv_a11y_read_(const LnvUi *ui, LnvSemanticId id, LnvStrBuf *text, LnvA11yNode_ *out);

/* ==== Numbers ================================================================================= */

/*
 * A node keeps its number as long as it lives, and nothing else ever gets it: 20 bits for a place in the table, 11 for how often that has
 * been used. A place that has been used up stays empty. With each number the bridge can keep an object.
 */
typedef struct LnvA11yIds_ {
    const LnvAllocator *allocator;
    void (*drop)(void *object, void *user);        /* the node is gone: the object must not lead anywhere from now on */
    void *user;
    LnvVec slots;                                  /* LnvA11ySlot_ */
    uint32_t *table;                               /* 1 + slot; 0 = empty. A power of two, at least twice as many as live */
    uint32_t cap, live, parts;                     /* `parts`: live ones with a sub_id */
    uint32_t free_first, free_last;                /* 1 + slot: first in, first out */
    bool told;                                     /* that there are no more numbers */
} LnvA11yIds_;

void lnv_a11y_ids_init_(LnvA11yIds_ *t, const LnvAllocator *allocator, void (*drop)(void *object, void *user), void *user);
void lnv_a11y_ids_destroy_(LnvA11yIds_ *t);
uint32_t lnv_a11y_number_(LnvA11yIds_ *t, LnvSemanticId id);        /* 1 .. 0x7FFFFFFF; 0 = out of memory or of numbers */
uint32_t lnv_a11y_has_number_(const LnvA11yIds_ *t, LnvSemanticId id);     /* 0 = none yet */
LnvSemanticId lnv_a11y_id_(const LnvA11yIds_ *t, uint32_t number);  /* {0} = nobody has it any more */
void **lnv_a11y_object_(LnvA11yIds_ *t, uint32_t number);           /* NULL: nobody has it; good until the next number is given */
/* The node is gone, and all its parts if `id` is not one of them. */
void lnv_a11y_gone_(LnvA11yIds_ *t, LnvSemanticId id);

/* ==== The places where a reader stops ========================================================= */

typedef struct LnvA11yStop_ {
    LnvSemanticId id;
    uint32_t number;
    uint32_t place;                        /* in the list, from 1; 0 = in none */
    LnvSemanticId holder;                  /* the list, table or tree around it; {0} = none */
} LnvA11yStop_;

/* What has happened in an update, put together. */
typedef struct LnvA11yNews_ {
    bool screen;                           /* something else is there: a dialog, another page */
    bool layout;                           /* something has come, gone or moved */
    uint32_t to;                           /* with one of them: the cursor goes there; 0 = it stays */
    bool value, name, state;               /* of what the cursor is on */
} LnvA11yNews_;

#define LNV_A11Y_SCREENS_ 8u               /* dialogs on dialogs: so many remember where the cursor was */
#define LNV_A11Y_NAMES_ 32u                /* things whose name changes all the time, such as clocks */

typedef struct LnvA11yTree_ {
    LnvUi *ui;
    LnvA11yIds_ ids;
    LnvVec stops, before;                  /* LnvA11yStop_, in the order of reading; as they are and as they were */
    LnvVec walk;                           /* LnvSemanticId: children that wait */
    bool stale;                            /* the stops have to be found again */
    bool failed;                           /* out of memory: there may be fewer than there should be */
    uint32_t pass;
    struct { LnvSemanticId id; uint32_t cursor; } screens[LNV_A11Y_SCREENS_];
    uint32_t screen_count;
    uint32_t cursor;                       /* what the reader is on; 0 = nothing of ours */
    uint64_t heard;                        /* a hash of the name that it had when the cursor came or it was told */
    LnvSemanticId named[LNV_A11Y_NAMES_];  /* they have changed their name since the stops were found, and still have one: another is no
                                            * reason to look for the stops again */
    uint32_t named_next;
    /* Since the last news: */
    bool value, name, state, focus;
    LnvSemanticId focused;
    LnvSemanticId renamed[LNV_A11Y_NAMES_];
    uint32_t renamed_count;
    int64_t told_ns;                       /* that a progress bar has moved */
    LnvStrBuf say;                         /* what is to be announced: one byte for how, the text, a zero */
    size_t said;
} LnvA11yTree_;

void lnv_a11y_tree_init_(LnvA11yTree_ *t, LnvUi *ui, const LnvAllocator *allocator, void (*drop)(void *object, void *user), void *user);
void lnv_a11y_tree_destroy_(LnvA11yTree_ *t);
/* An LnvSemanticObserverFn with the tree as `user`. It only takes notes: the UI is in the middle of an update. */
void lnv_a11y_observe_(LnvUi *ui, const LnvSemanticEvent *events, uint32_t count, void *user);

/* All of them, good until the next call of anything here but lnv_a11y_read_. */
const LnvA11yStop_ *lnv_a11y_stops_(LnvA11yTree_ *t, uint32_t *out_count);
bool lnv_a11y_is_stop_(const LnvA11yTree_ *t, uint32_t number);
/* After an update. False: there is nothing to tell. */
bool lnv_a11y_news_(LnvA11yTree_ *t, int64_t now_ns, LnvA11yNews_ *out);
/* As lnv_a11y_news_, where another object stands for the field that the system edits the text of (iOS). `typing`: it edits one. `was` is the
 * number of the field that the object stood for, 0 = none; *out_is is the one from now on. The two are one piece of news: a reader that is
 * told twice begins twice. */
bool lnv_a11y_news_edited_(LnvA11yTree_ *t, int64_t now_ns, bool typing, uint32_t was, uint32_t *out_is, LnvA11yNews_ *out);
/* The field that has the keys, if the reader stops at it; 0 = none. Of the stops as they were found last. */
uint32_t lnv_a11y_edited_(const LnvA11yTree_ *t);
/* What is to be said aloud, one after the other; NULL: no more. Good until the next update. */
const char *lnv_a11y_say_(LnvA11yTree_ *t, bool *out_now);
/* The cursor of the reader has come to it. Shows it, and in a list the rows behind it. */
void lnv_a11y_reached_(LnvA11yTree_ *t, uint32_t number);
/* Scroll what is around it by what can be seen of that, less a little: -1, 0 or 1. False: nothing there goes further that way. The page
 * it is on then, from 1, and how many there are. */
bool lnv_a11y_scroll_(LnvA11yTree_ *t, uint32_t number, int dx, int dy, uint32_t *out_page, uint32_t *out_pages);
/* The one at a place in the window, DIP; what is on top counts. 0: none. */
uint32_t lnv_a11y_at_(LnvA11yTree_ *t, LnvVec2 at);

/* What has changed in an update, where all of it is told (macOS, which does not say where its cursor is). Each once, and no more than there
 * is room for; but what has the keys and what the cursor was last known to be on push out another: a page full of numbers that move must not
 * hide the slider that somebody holds. */
#define LNV_A11Y_NOTES_ 16u
typedef struct LnvA11yNotes_ {
    struct { uint32_t number; LnvSemanticEventKind kind; } at[LNV_A11Y_NOTES_];
    uint32_t count;
} LnvA11yNotes_;

static inline void lnv_a11y_note_(LnvA11yNotes_ *n, uint32_t number, LnvSemanticEventKind kind, uint32_t focused, uint32_t cursor)
{
    uint32_t k;
    for (k = 0u; k < n->count; ++k) {
        if (n->at[k].number == number && n->at[k].kind == kind) return;
    }
    if (k == LNV_A11Y_NOTES_) {
        if (number != focused && number != cursor) return;
        while (k != 0u && (n->at[k - 1u].number == focused || n->at[k - 1u].number == cursor)) --k;
        if (k == 0u) return;
        k -= 1u;
    } else {
        n->count += 1u;
    }
    n->at[k].number = number;
    n->at[k].kind = kind;
}

LNV_EXTERN_C_END

#endif /* LUNIVECT_APP_A11Y_TREE_H */
