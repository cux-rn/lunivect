/*
 * Lunivect UI - what ui_drag.c, ui_drop.c and ui_drag_draw.c share (RFC-0040).
 * SPDX-License-Identifier: MIT
 *
 * Everything in the three files is reached through LnvUi.drag, so that a program without drag and drop does not contain it.
 * Names begin with lnv_uidrag_; tools/checks/check_drag_zero_link.py looks for them in programs that should have none.
 */
#ifndef LUNIVECT_SRC_UI_DRAG_INTERNAL_H
#define LUNIVECT_SRC_UI_DRAG_INTERNAL_H

#include "ui_internal.h"
#include "widgets/widget_common.h"
#include "lunivect/ui_drag.h"

/* The content of a drag that a UI of this program has started. The UI has a reference until onDragFinish, the host has one
 * while a drag of the system runs. It is also the `session` that the host gives back in LnvDropInput. */
typedef struct LnvUiDragPayload_ {
    const LnvAllocator *alloc;
    size_t bytes;                /* this and the copies behind it */
    uint32_t refs;
    uint64_t thread_id;          /* only UIs of this thread may look at the rest */
    LnvUi *ui;                   /* NULL: the source gets or has had its onDragFinish, and `local` may be gone */
    LnvUi *over;                 /* the UI that it is over, which has a reference as well; NULL: none */
    LnvNode source;
    LnvDataOffer offer;          /* the application's; its `types` are not used */
    const char *const *types;    /* of the files, the offer and the text, in this order and each only once */
    uint32_t type_count;
    bool has_files;              /* types[0] is for `files` */
    bool has_text;               /* the last one is for `text` */
    const char *text;
    size_t text_len;
    const char *const *files;
    uint32_t file_count;
    const char *local_type;
    void *local;
    LnvDragItems items;
    /* A UI of this program has taken it from a drag of the system. */
    LnvDragAction dropped;
    bool dropped_on_source;
} LnvUiDragPayload_;

#define LNV_UIDRAG_DWELL_NS_ (700LL * LNV_NS_PER_MS)

#define LNV_UIDRAG_LOCAL_ UINT32_MAX /* as the index of a type: local_type */

/* A control that has had onDragOver, and neither onDragLeave nor onDrop since. */
typedef struct LnvUiDropAsk_ {
    LnvNode node;
    LnvDropPlace place;
    LnvRect mark;                /* node-local; for LNV_DROP_CONTROL the whole control */
    LnvVec2 at;                  /* the pointer, node-local */
    LnvKeyMods mods;
    LnvDragAction allowed;
    LnvDragAction proposed;
    uint32_t offered;            /* the type that was proposed */
    LnvDragAction action;        /* the answer; NONE: refused */
    uint32_t type;
    bool stops;                  /* refused for the parents as well */
    bool dwelt;
    int64_t since_ns;            /* the pointer has been at this place */
} LnvUiDropAsk_;

typedef enum LnvUiDragStage_ {
    LNV_UIDRAG_NONE_ = 0,
    LNV_UIDRAG_HELD_,            /* a finger has lifted it and has not moved yet */
    LNV_UIDRAG_INSIDE_,
    LNV_UIDRAG_WANT_OUT_,        /* has left the window; the host gets it when the update is over */
    LNV_UIDRAG_OUTSIDE_,         /* a drag of the system */
    LNV_UIDRAG_DROPPING_,        /* onDrop runs: too late to cancel */
    LNV_UIDRAG_ENDING_
} LnvUiDragStage_;

typedef struct LnvUiDrag_ {
    LnvUiDragHead_ head;         /* first */
    LnvUiDragHost host;
    bool has_host;

    /* The drag that this UI has started. */
    LnvUiDragPayload_ *own;      /* NULL: none */
    LnvUiDragStage_ stage;
    uint32_t serial;             /* changes when a drag ends: a handler may have done that */
    LnvUiDragFlags flags;
    LnvDragAction own_allowed;
    LnvViewportId viewport;
    uint64_t pointer_id;
    LnvPointerType pointer_type;
    LnvVec2 down;
    LnvVec2 at;                  /* the pointer */
    LnvNode long_press;          /* gets onLongPress if the finger is lifted without a move; id 0: nobody */
    LnvClickEventArgs press;
    LnvNode preview;             /* id 0: the source */
    LnvNode row;                 /* the source is a list that does not say what is dragged: the child that was pressed */
    LnvVec2 hotspot;             /* in the preview at its own size */
    uint32_t count;
    LnvUiTextCache_ count_text;
    bool want_prepare;
    bool no_out;                 /* the host could not start a drag of the system */
    uint64_t out_id;
    LnvDragFinishEventArgs end;  /* ENDING */
    LnvUiPointerTrack_ *preparing; /* onDragPrepare runs for this pointer */
    LnvKeyMods keys;             /* the modifier keys in the last event, normalized; also without a drag */
    bool tells_buttons;          /* the host fills LnvPointerEventData.buttons */
    bool closing;                /* the UI is being destroyed */

    bool dead;                   /* cancelled with the button still down: nobody gets the rest of this press */
    LnvViewportId dead_viewport;
    uint64_t dead_pointer;

    /* What is over this UI: its own drag while it is inside, or one of the system. */
    bool over;
    bool system;
    uint32_t over_serial;        /* changes when it has left */
    LnvUiDragPayload_ *content;  /* a reference; NULL: it comes from another program */
    LnvViewportId over_viewport;
    LnvVec2 pos;
    LnvKeyMods mods;             /* normalized */
    LnvDragAction allowed;
    LnvDragAction asked;         /* by the system; NONE: the modifier keys decide */
    const char *const *types;
    uint32_t type_count;
    uint32_t only;               /* DROP: the content is of this type; UINT32_MAX: any */
    LnvVec asks;                 /* LnvUiDropAsk_ */
    LnvNode target;              /* has LNV_STATE_DROP_TARGET */
    bool look_again;             /* something else is below the pointer since the last layout */
    bool scrolling;
    LnvNode scroll_node;
    int64_t scroll_ns;
    double scroll_rest[2];       /* less than a pixel */

    /* The types of another program. */
    LnvVec foreign_text;         /* char */
    const char *foreign[LNV_TRANSFER_MAX_TYPES];
    uint8_t foreign_index[LNV_TRANSFER_MAX_TYPES]; /* in LnvDropInput.types */
    LnvDragItems no_items;

    /* While onDragOver (1) or onDrop (2) runs. */
    uint8_t asking;
    LnvDragAction may;
    LnvDragAction answer;
    uint32_t answer_type;
    LnvStrBuf buf;
} LnvUiDrag_;

static inline LnvUiDrag_ *lnv_uidrag_get_(const LnvUi *ui) { return (LnvUiDrag_ *)ui->drag; }

/* ui_drag.c */
int64_t lnv_uidrag_now_(const LnvUi *ui);
void lnv_uidrag_payload_release_(LnvUiDragPayload_ *p);
/* The content of p->types[type]. While it is made, the UI that has started the drag can only be read. */
LnvResult lnv_uidrag_payload_get_(const LnvUiDragPayload_ *p, uint32_t type, LnvStrBuf *out);
bool lnv_uidrag_type_ok_(const char *type, bool mime);
/* The rows that a drag at `pos` of the viewport would take from `node` or the nearest list around it (`up`). */
LnvDragItems lnv_uidrag_find_items_(const LnvUi *ui, LnvNode node, LnvVec2 pos, bool up);

/* ui_drop.c */
bool lnv_uidrag_in_viewport_(const LnvUi *ui, LnvViewportId viewport, LnvVec2 pos);
/* `pos` of a viewport in the coordinates that lnv_uiev_vp_to_local_ wants for `n`. */
LnvVec2 lnv_uidrag_point_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 pos);
/* Which of `types` a control with `drop_types` gets: LNV_UIDRAG_LOCAL_ or an index. `only`: no other index than this,
 * UINT32_MAX: any. false: none. */
bool lnv_uidrag_match_(const char *drop_types, size_t len, const char *const *types, uint32_t type_count, uint32_t only,
                       const char *local_type, uint32_t *out_type);
/* `content` comes over the UI, and nothing else is there any more; the caller has set `pos` and `mods`. */
void lnv_uidrag_enter_(LnvUi *ui, LnvUiDrag_ *d, LnvUiDragPayload_ *content, LnvViewportId viewport, LnvDragAction allowed);
/* What is over the UI has no source any more (or none that says so), or was over a window that is closed. */
bool lnv_uidrag_is_gone_(const LnvUi *ui, const LnvUiDrag_ *d);
/* Asks the controls below the pointer, or (`ask` false) only says whether there is something to ask. Runs handlers. */
bool lnv_uidrag_look_(LnvUi *ui, LnvUiDrag_ *d, bool ask);
/* Tells everybody who has had onDragOver that it is over. Runs handlers. */
void lnv_uidrag_leave_(LnvUi *ui, LnvUiDrag_ *d);
/* onDrop at the target; what it has done. `in`: where the content is if it comes from another program. Runs handlers. */
LnvDragAction lnv_uidrag_deliver_(LnvUi *ui, LnvUiDrag_ *d, const LnvDropInput *in, bool *out_on_source);
/* Scrolls what is below the pointer if that is near an edge. Runs handlers. */
void lnv_uidrag_scroll_(LnvUi *ui, LnvUiDrag_ *d);

/* ui_drag_draw.c */
void lnv_uidrag_draw_(LnvUi *ui, LnvViewportId viewport, LnvCanvas *canvas);
/* Styles and layout of a preview that is not in the tree, and of the number of things. */
void lnv_uidrag_layout_preview_(LnvUi *ui, LnvUiDrag_ *d);
/* The insertion line at `mark` of a control of this size: all of it is in the control, also before the first row. */
LnvRect lnv_uidrag_line_(LnvRect mark, LnvVec2 size, float width, float scale);

#endif /* LUNIVECT_SRC_UI_DRAG_INTERNAL_H */
