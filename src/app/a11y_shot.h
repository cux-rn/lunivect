/*
 * Lunivect App - a window for a reader that asks on another thread than that of the UI (RFC-0059 §3, Android): everything it can ask for in
 * one block that nobody writes to any more once it is given away. No system in here, so the tests run on the desktop. Internal.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_APP_A11Y_SHOT_H
#define LUNIVECT_APP_A11Y_SHOT_H

#include "a11y_tree.h"

LNV_EXTERN_C_BEGIN

/* ==== The block =============================================================================== */

/*
 * The head, `count` nodes, the texts; 32 bits each, as this machine has them. org.lunivect.app.LnvAccessibility reads the same: what is
 * changed here is changed there. A text is given by where it is in the block, 0 for none: its size in bytes, then UTF-8.
 *
 * A node is a place where the reader stops, or something around such places that it has to know of: a list, what scrolls, a dialog. What is
 * neither is not there; what is in it belongs to the next thing around it.
 */
#define LNV_A11Y_SHOT_FORMAT_ 1u

typedef struct LnvA11yShotHead_ {
    uint32_t format, count;
    uint32_t words[4];                     /* what the system has no words for: "Move up", "Move down", "Link", "Tab" */
} LnvA11yShotHead_;

typedef struct LnvA11yShotNode_ {
    uint32_t number;
    int32_t up;                            /* the one around it, which comes before it; -1 = none */
    uint32_t kind;                         /* LNV_A11Y_IS_* */
    uint32_t flags;                        /* LNV_A11Y_CAN_* and so on */
    int32_t left, top, right, bottom;      /* pixels of the window: what can be seen of it, or if nothing can, where it would be */
    uint32_t name, value, hint;
    int32_t from, to;                      /* what is selected of `value`, in UTF-16; -1 = nothing is known */
    uint32_t place, places;                /* in the list; of a list: how many there are in `places` */
    float low, high, now;                  /* with LNV_A11Y_HAS_RANGE_ */
    int32_t scroll, scroll_most;           /* pixels, along the way that it scrolls */
} LnvA11yShotNode_;

/* What it is called on Android; in the order of LnvAccessibility.KINDS. */
#define LNV_A11Y_IS_THING_ 0u
#define LNV_A11Y_IS_TEXT_ 1u
#define LNV_A11Y_IS_IMAGE_ 2u
#define LNV_A11Y_IS_BUTTON_ 3u
#define LNV_A11Y_IS_CHECK_BOX_ 4u
#define LNV_A11Y_IS_RADIO_ 5u
#define LNV_A11Y_IS_SWITCH_ 6u
#define LNV_A11Y_IS_SLIDER_ 7u
#define LNV_A11Y_IS_PROGRESS_ 8u
#define LNV_A11Y_IS_EDIT_ 9u
#define LNV_A11Y_IS_CHOICE_ 10u            /* a box that opens a list */
#define LNV_A11Y_IS_LIST_ 11u
#define LNV_A11Y_IS_SCROLL_ 12u
#define LNV_A11Y_IS_SCROLL_ACROSS_ 13u
#define LNV_A11Y_IS_TABS_ 14u
#define LNV_A11Y_IS_DIALOG_ 15u
#define LNV_A11Y_IS_LINK_ 16u
#define LNV_A11Y_IS_TAB_ 17u

#define LNV_A11Y_SEEN_ 0x1u                /* at least a part of it */
#define LNV_A11Y_STOP_ 0x2u
#define LNV_A11Y_CAN_CLICK_ 0x4u
#define LNV_A11Y_CHECKABLE_ 0x8u
#define LNV_A11Y_CHECKED_ 0x10u
#define LNV_A11Y_MIXED_ 0x20u
#define LNV_A11Y_SELECTED_ 0x40u
#define LNV_A11Y_DISABLED_ 0x80u
#define LNV_A11Y_CAN_FOCUS_ 0x100u
#define LNV_A11Y_FOCUSED_ 0x200u
#define LNV_A11Y_CAN_WRITE_ 0x400u
#define LNV_A11Y_PASSWORD_ 0x800u
#define LNV_A11Y_LINES_ 0x1000u            /* a text of several lines */
#define LNV_A11Y_HEADING_ 0x2000u
#define LNV_A11Y_CAN_FORWARD_ 0x4000u      /* scroll down or to the right */
#define LNV_A11Y_CAN_BACK_ 0x8000u
#define LNV_A11Y_ACROSS_ 0x10000u          /* it only scrolls to the side */
#define LNV_A11Y_CAN_OPEN_ 0x20000u
#define LNV_A11Y_CAN_SHUT_ 0x40000u
#define LNV_A11Y_CAN_MORE_ 0x80000u
#define LNV_A11Y_CAN_LESS_ 0x100000u
#define LNV_A11Y_CAN_UP_ 0x200000u         /* another place in the list */
#define LNV_A11Y_CAN_DOWN_ 0x400000u
#define LNV_A11Y_CAN_SHOW_ 0x800000u
#define LNV_A11Y_CAN_SET_ 0x1000000u       /* its number */
#define LNV_A11Y_HAS_RANGE_ 0x2000000u
#define LNV_A11Y_INVALID_ 0x4000000u
#define LNV_A11Y_TREE_ 0x8000000u          /* a list whose rows have rows */
#define LNV_A11Y_MULTI_ 0x10000000u        /* several of its rows can be selected */

/* ==== When there is another one =============================================================== */

/* What the system is to be told. */
#define LNV_A11Y_TELL_BLOCK_ 0x1u          /* `block` is another one */
#define LNV_A11Y_TELL_TREE_ 0x2u           /* what the service remembers of the window is old */
#define LNV_A11Y_TELL_SCREEN_ 0x4u         /* something else is there: a dialog, another page */
#define LNV_A11Y_TELL_FOCUS_ 0x8u          /* the cursor goes to `to` */
#define LNV_A11Y_TELL_NAME_ 0x10u          /* these three: of what the cursor is on, `to` */
#define LNV_A11Y_TELL_VALUE_ 0x20u
#define LNV_A11Y_TELL_STATE_ 0x40u

typedef struct LnvA11yTell_ {
    uint32_t what;                         /* 0 = nothing */
    uint32_t to;
    int64_t again_ns;                      /* something waits: look again after so long, also if nothing happens; 0 = nothing does */
} LnvA11yTell_;

typedef struct LnvA11yShots_ {
    LnvUi *ui;
    const LnvAllocator *allocator;
    bool on;                               /* somebody listens. If not, there is no tree, no observer and no block */
    bool soon;                             /* the service has done something: it does not wait to see what came of it */
    bool words_owed, place_owed;           /* the last block had something that the service was not told of */
    LnvA11yTree_ tree;
    LnvStrBuf block;
    LnvVec walk;                           /* LnvSemanticId: children that wait */
    uint64_t shape, words, place;          /* of the last block: what there is, what is said of it, where it is */
    int64_t made_ns, told_ns;
    uint32_t count;                        /* how many blocks there have been, ever */
} LnvA11yShots_;

void lnv_a11y_shots_init_(LnvA11yShots_ *s, LnvUi *ui, const LnvAllocator *allocator);
void lnv_a11y_shots_destroy_(LnvA11yShots_ *s);
/* A service has come, or the last one has gone. */
void lnv_a11y_shots_on_(LnvA11yShots_ *s, bool on);
/* After an update of the UI. `scale`: pixels for one DIP. At most ten blocks in a second, unless somebody waits for one. */
void lnv_a11y_shots_update_(LnvA11yShots_ *s, int64_t now_ns, float scale, LnvA11yTell_ *out);

/* ==== What the service wants ================================================================== */

#define LNV_A11Y_DO_CLICK_ 1               /* on a field: write there */
#define LNV_A11Y_DO_FOCUS_ 2
#define LNV_A11Y_DO_BLUR_ 3
#define LNV_A11Y_DO_ON_ 4                  /* the cursor of the reader has come to it */
#define LNV_A11Y_DO_OFF_ 5
#define LNV_A11Y_DO_SCROLL_ 6              /* from: 1 to the right, -1 to the left; to: 1 down, -1 up; both 0 and `number`: the way it has */
#define LNV_A11Y_DO_MORE_ 7
#define LNV_A11Y_DO_LESS_ 8
#define LNV_A11Y_DO_OPEN_ 9
#define LNV_A11Y_DO_SHUT_ 10
#define LNV_A11Y_DO_UP_ 11
#define LNV_A11Y_DO_DOWN_ 12
#define LNV_A11Y_DO_SHOW_ 13
#define LNV_A11Y_DO_WRITE_ 14              /* `text` instead of what is there */
#define LNV_A11Y_DO_MARK_ 15               /* select from `from` to `to`, UTF-16 */
#define LNV_A11Y_DO_SET_ 16                /* the number */

typedef struct LnvA11yAsk_ {
    uint32_t number;
    int32_t what;                          /* LNV_A11Y_DO_* */
    int32_t from, to;
    float value;
    const char *text;                      /* UTF-8, borrowed */
    size_t text_len;
} LnvA11yAsk_;

/* False: it is gone, or cannot do that. On the thread of the UI, not in an update but for its tasks. */
bool lnv_a11y_shots_do_(LnvA11yShots_ *s, const LnvA11yAsk_ *ask);

LNV_EXTERN_C_END

#endif /* LUNIVECT_APP_A11Y_SHOT_H */
