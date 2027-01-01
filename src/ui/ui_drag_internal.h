/*
 * Lunivect UI - what ui_drag.c, ui_drop.c, ui_reorder.c, ui_drag_text.c and ui_drag_draw.c share (RFC-0040).
 * SPDX-License-Identifier: MIT
 *
 * Everything in the five files is reached through LnvUi.drag, so that a program without drag and drop does not contain it.
 * Names begin with lnv_uidrag_; tools/checks/check_drag_zero_link.py looks for them in programs that should have none.
 */
#ifndef LUNIVECT_SRC_UI_DRAG_INTERNAL_H
#define LUNIVECT_SRC_UI_DRAG_INTERNAL_H

#include "ui_internal.h"
#include "widgets/widget_common.h"
#include "lunivect/ui_drag.h"

/* The ranges of the rows that are dragged; they come right behind this. They do not change: a handler that has been given
 * them can move the rows meanwhile. For a tree the ids of the nodes come first, and each has a range: it, and what is below it. */
typedef struct LnvUiDragRanges_ {
    const LnvAllocator *alloc;
    uint32_t refs;
    uint32_t range_count;
    uint32_t count;              /* rows */
    uint64_t ids;                /* how many: `range_count`, or 0. 64 bits, so that they have their alignment */
} LnvUiDragRanges_;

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
    const char *const *types;    /* canonical names of the files, the offer and the text, in this order and each only once */
    const char *const *offer_types; /* original spelling for offer.provide when any differs from canonical; NULL otherwise */
    uint32_t type_count;
    bool has_files;              /* types[0] is for `files` */
    bool has_text;               /* the last one is for `text` */
    const char *text;
    size_t text_len;
    const char *const *files;
    uint32_t file_count;
    const char *local_type;
    void *local;
    LnvDragAction allowed;       /* to the windows of this program */
    LnvDragAction others;        /* to those who know nothing of it: other programs, and text controls that take its text. Without
                                  * LNV_UI_DRAG_MOVE_OUT they do not move it away */
    bool by_text;                /* the selection of the text control `source`, which deletes it itself */
    /* by_text, moved. If the source has grown by `put_len` since, it shows the same document as the target, and what is where follows. */
    size_t put_from, put_size;   /* where it was in the source when it was let go, and how long all of the text there was */
    uint64_t put_sum;            /* and a hash of that */
    LnvUi *put_ui;               /* the UI of the target, whose `took` this is; NULL: none, or it is gone */
    LnvNode put_node;
    size_t put_at, put_len;      /* where the target has it, and how much it has become */
    size_t put_all;              /* how long all of the text is there with it; 0: the control has not put it in itself */
    LnvDragItems items;          /* as it is now; events get a copy of it, see lnv_uidrag_lend_ */
    LnvUiDragRanges_ *ranges;    /* of `items`, or NULL */
    bool follows;                /* the rows of a built-in list, wherever they go */
    const struct LnvTreeModel *tree; /* they are nodes of it, and `items` has only their ids; NULL: a list */
    bool given;                  /* onDrop has them: from here on it is the application that knows where they are */
    bool by_key;                 /* moved by a key, a button or a screen reader: there is no pointer, and no onDragFinish */
    LnvVec keys;                 /* uint64_t: of the rows, to find them after LNV_LIST_CHANGE_RESET; empty: too many, or none. Of a tree:
                                  * all nodes that it began with. Of a TabView: the page */
    uint32_t shown;              /* badge: the number of things */
    /* A UI of this program has taken it from a drag of the system. */
    LnvDragAction dropped;
    bool dropped_on_source;
    bool files_made;             /* offer.make_files has run; it does so once */
    LnvResult files_result;      /* what it said */
    uint64_t out_id;             /* of the drag of the system; here, because the host writes it while it runs LnvUiDragHost.start */
    bool out_cancelled;          /* the host has been told */
} LnvUiDragPayload_;

#define LNV_UIDRAG_DWELL_NS_ (700LL * LNV_NS_PER_MS)
#define LNV_UIDRAG_OUT_AGAIN_NS_ (500LL * LNV_NS_PER_MS)

#define LNV_UIDRAG_LOCAL_ UINT32_MAX /* as the index of a type: local_type */
#define LNV_UIDRAG_NO_TYPE_ (UINT32_MAX - 1u) /* rows of a list that change places in it: `items` says it all */

#define LNV_UIDRAG_PREVIEW_MAX_ 256.0f /* DIP; also the largest picture for the system */

/* A control that has had onDragOver, and neither onDragLeave nor onDrop since. */
typedef struct LnvUiDropAsk_ {
    LnvNode node;
    LnvDropPlace place;          /* `key` of a place between tabs is the page that comes next; lnv_uidrag_told_ */
    LnvRect mark;                /* node-local; for LNV_DROP_CONTROL the whole control; between rows a line, which has no width or no
                                  * height, or the tab that is dragged: the control draws that itself */
    LnvVec2 at;                  /* the pointer, node-local */
    LnvKeyMods mods;
    LnvDragAction allowed;
    LnvDragAction proposed;
    uint32_t offered;            /* the type that was proposed */
    LnvDragAction action;        /* the answer; NONE: refused */
    uint32_t type;
    bool text;                   /* the text control inserts it itself, unless the application does something with it */
    size_t text_at;              /* text: where; `mark` is the caret there */
    bool own_mark;               /* the control draws the drag mark itself (e.g. TabView lifted tab); ui_drag_draw skips line */
    bool stops;                  /* refused for the parents as well */
    bool dwelt;
    int64_t since_ns;            /* the pointer has been at this place */
} LnvUiDropAsk_;

/* What onDrop has done. */
typedef struct LnvUiDropped_ {
    LnvDragAction action;        /* NONE: nothing, or there was no onDrop */
    bool on_source;
    uint32_t row;                /* rows that change places in their list: where the first of them goes (in a tree, among the children
                                  * of the same parent); else LNV_LIST_NO_INDEX */
} LnvUiDropped_;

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
    /* App: whether the user sees another window than that of `viewport` at `at`, which can lie outside of it. `*out_ours`: what is there
     * is one of this program; false as well if nobody knows. NULL: nobody knows at all. `user` is that of the host. */
    bool (*covered)(void *user, LnvViewportId viewport, LnvVec2 at, bool *out_ours);

    /* The drag that this UI has started. */
    LnvUiDragPayload_ *own;      /* NULL: none */
    LnvUiDragStage_ stage;
    uint32_t serial;             /* changes when a drag ends: a handler may have done that */
    LnvUiDragFlags flags;
    LnvViewportId viewport;
    uint64_t pointer_id;
    LnvPointerType pointer_type;
    LnvPointerButton button;     /* button that was down when the drag began (NONE -> LEFT/NONE) */
    LnvVec2 down;
    LnvVec2 at;                  /* the pointer */
    LnvNode long_press;          /* gets onLongPress if the finger is lifted without a move; id 0: nobody */
    LnvClickEventArgs press;
    LnvNode preview;             /* id 0: the source */
    LnvVec2 hotspot;             /* in the preview at its own size */
    /* The row that was pressed, from the press on, not only from the beginning of the drag: the nodes of a table show other
     * rows when some have come or gone. */
    LnvNode pressed_hit;         /* what was below the pointer; id 0: nobody has looked for its row */
    LnvNode pressed_list;
    uint32_t pressed_row;        /* of `pressed_list`, or LNV_LIST_NO_INDEX: none, or it has gone */
    uint64_t pressed_key;
    LnvVec parts;                /* LnvUiRowPart_: the picture of that row */
    LnvNode parts_of;            /* the list that has made them */
    LnvVec2 parts_size;
    bool parts_made;             /* or tried */
    uint32_t changes;            /* goes up when rows of any list have other numbers: a model may do that while it is asked */
    bool rows_lost;              /* none is left, or nobody knows where they are: the next update cancels the drag */
    uint32_t lift_to;            /* with head.lift_row: the others leave a gap in front of this tab */
    float lift_at;               /* and that one is here, along the bar */
    LnvUiTextCache_ count_text;
    bool want_prepare;
    bool no_out;                 /* the host could not start a drag of the system */
    int64_t out_again_ns;        /* it was busy: ask again then; 0: at any time, and also when there is no drag */
    bool inside;                 /* `at` is in the viewport */
    bool under;                  /* and another window lies over it there */
    bool outside;                /* the window at `at` is none of this program, as far as somebody knows */
    LnvDragFinishEventArgs end;  /* ENDING */
    LnvUiPointerTrack_ *preparing; /* onDragPrepare runs for this pointer */
    bool by_list;                /* the list starts the drag, not the application: of rows, or not at all */
    bool by_text;                /* the text control does */
    LnvUiDragPayload_ *took;     /* a reference: a text control here has it, and its source has not had its onDragFinish; NULL: none */
    LnvUiDragPayload_ *owed;     /* a reference: its source is here and has given the text away, but nobody has it; NULL: none */
    LnvNode text_press;          /* a text control whose selection is pressed, and does not know of it; id 0: none */
    LnvEvent text_down;          /* text_press: the press, and where it is in the control */
    LnvVec2 text_down_at;
    LnvKeyMods keys;             /* the modifier keys in the last event, normalized; also without a drag */
    bool tells_buttons;          /* the host fills LnvPointerEventData.buttons */
    bool closing;                /* the UI is being destroyed */

    bool dead;                   /* cancelled with the button still down: nobody gets the rest of this press */
    LnvViewportId dead_viewport;
    uint64_t dead_pointer;
    LnvPointerButton dead_button;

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
    LnvUiDropAsk_ *landing;      /* taken from `asks`, before its onDrop */
    LnvNode target;              /* has LNV_STATE_DROP_TARGET */
    bool look_again;             /* something else is below the pointer since the last layout */
    bool scrolling;
    LnvNode scroll_node;
    int64_t scroll_ns;
    double scroll_rest[2];       /* less than a pixel */
    LnvNode spring_node;         /* the drag rests on something of this control that opens */
    uint64_t spring_what;        /* 0: nothing */
    int64_t spring_ns;           /* since then; INT64_MAX: it has opened */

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
    uint32_t offered;
    LnvStrBuf buf;
} LnvUiDrag_;

/* Drag and drop has been turned on; else ui->drag is at most the head of a drag of a DockSpace (ui_tab_drag.c). */
static inline bool lnv_uidrag_is_on_(const LnvUi *ui) { return ui->drag != NULL && (const void *)ui->drag->guide != (const void *)ui->drag; }
static inline LnvUiDrag_ *lnv_uidrag_get_(const LnvUi *ui) { return (LnvUiDrag_ *)ui->drag; }

/* Nothing of `ui` runs, so that another UI can do something to it. */
static inline bool lnv_uidrag_is_quiet_(const LnvUi *ui)
{
    return ui->callback_depth == 0u && !ui->in_update && !ui->in_draw && ui->in_layout_depth == 0u && ui->read_only_depth == 0u;
}

/* ui_drag.c */
int64_t lnv_uidrag_now_(const LnvUi *ui);
void lnv_uidrag_payload_release_(LnvUiDragPayload_ *p);
/* The content of p->types[type]. While it is made, the UI that has started the drag can only be read. */
LnvResult lnv_uidrag_payload_get_(const LnvUiDragPayload_ *p, uint32_t type, LnvStrBuf *out);
/* The files that the offer has named are about to be opened. LNV_OK: they are there. */
LnvResult lnv_uidrag_make_files_(LnvUiDragPayload_ *p);
/* The arguments of an event about `p` have to live until its last handler is through, whatever that does. */
LnvDragItems lnv_uidrag_lend_(LnvUiDragPayload_ *p);
void lnv_uidrag_give_back_(LnvUiDragPayload_ *p, const LnvDragItems *lent);
/* The content of a drag of `source`, which takes `items` with it. */
LnvResult lnv_uidrag_payload_create_(LnvUi *ui, LnvNode source, const LnvDragItems *items, const LnvUiDragDesc *desc,
                                     LnvUiDragPayload_ **out);
/* The pointer that is down in `source`, else any; NULL: none. */
LnvUiPointerTrack_ *lnv_uidrag_pressed_(LnvUi *ui, LnvNode source);
/* The end of the drag that this UI has started; nobody is asked any more. */
void lnv_uidrag_tell_source_(LnvUi *ui, LnvUiDrag_ *d);

/* For App (app.c), after lnv_ui_enable_drag_drop with a host. */
LNV_EXTERN_C_BEGIN
void lnv_uidrag_set_covered_for_app_(LnvUi *ui, bool (*fn)(void *user, LnvViewportId viewport, LnvVec2 at, bool *out_ours));
LNV_EXTERN_C_END

/* ui_drop.c */
/* The pointer is over the UI, as far as controls are concerned. */
bool lnv_uidrag_is_over_(const LnvUi *ui, const LnvUiDrag_ *d);
bool lnv_uidrag_in_viewport_(const LnvUi *ui, LnvViewportId viewport, LnvVec2 pos);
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
/* What the control `node` has been asked; NULL: nothing, or it has had its onDragLeave. */
LnvUiDropAsk_ *lnv_uidrag_ask_of_(const LnvUiDrag_ *d, LnvNode node);
/* Tells everybody who has had onDragOver that it is over. Runs handlers. */
void lnv_uidrag_leave_(LnvUi *ui, LnvUiDrag_ *d);
/* onDragOver at the entry `index` of `asks`. Afterwards the drag may have ended or left. */
void lnv_uidrag_ask_(LnvUi *ui, LnvUiDrag_ *d, size_t index, LnvDragOverFlags flags);
/* onDrop at the target. `in`: where the content is if it comes from another program. Runs handlers. */
LnvUiDropped_ lnv_uidrag_deliver_(LnvUi *ui, LnvUiDrag_ *d, const LnvDropInput *in);
/* Whether dropping `p` at `ask` would leave rows or text in the place they already occupy. */
bool lnv_uidrag_drop_stays_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiDragPayload_ *p, const LnvUiDropAsk_ *ask);
/* Scrolls what is below the pointer if that is near an edge. Runs handlers. */
void lnv_uidrag_scroll_(LnvUi *ui, LnvUiDrag_ *d);

/* ui_reorder.c: the rows of ListView, TableView and TreeView, and the tabs of TabView */
const LnvUiRowsHooks_ *lnv_uidrag_rows_(const LnvUi *ui, const LnvUiNode_ *n);
/* `node` is a list whose model has changed, and that still has the old numbers: nobody knows which row is which. */
bool lnv_uidrag_is_behind_(const LnvUi *ui, LnvNode node);
/* false: the model has another number of rows and is still telling others of it, so that `node` is behind without knowing it. Asks the
 * model: anything can happen in that. */
bool lnv_uidrag_is_told_(LnvUi *ui, LnvNode node);
/* The lists take in what their models have told them, instead of with the next update, and so do those of the UI that `p` (or NULL) comes
 * from: from here on the rows have the numbers that handlers find in their models. Runs delegates, models and handlers. Afterwards a list
 * can still be behind: this is called from one of its own callbacks, or its model changes each time. */
void lnv_uidrag_take_in_(LnvUi *ui, LnvUiDragPayload_ *p);
/* The rows that a drag would take which begins on `hit` at `pos` of the viewport, from `node` or the nearest list around it
 * (`up`). `buf` (LnvListRange) has them as long as `out` is used. The row itself: `out_row`, or LNV_LIST_NO_INDEX. */
LnvResult lnv_uidrag_find_items_(const LnvUi *ui, LnvNode node, LnvNode hit, LnvVec2 pos, bool up, LnvVec *buf,
                                 LnvDragItems *out, uint32_t *out_row);
/* The innermost list around `hit` whose rows the user can move, if it has one there; id 0: none. */
LnvNode lnv_uidrag_reorder_list_(LnvUi *ui, LnvNode hit, LnvVec2 pos);
/* `p` are rows of `n`, and they change places in it when they are dropped there. */
bool lnv_uidrag_is_reorder_(const LnvUi *ui, const LnvUiDragPayload_ *p, const LnvUiNode_ *n);
/* Fills in the key of a place in the list `n`. `place` belongs to an entry of `asks`, or to `landing`, and may change. */
void lnv_uidrag_place_key_(LnvUi *ui, const LnvUiNode_ *n, LnvDropPlace *place);
/* The model of the tree `node`; NULL: it is no tree, or has none. */
const struct LnvTreeModel *lnv_uidrag_tree_of_(const LnvUi *ui, LnvNode node);
/* What is dragged is also at `pos` of the viewport, where `child` of its list or tree is. */
bool lnv_uidrag_shares_(const LnvUi *ui, const LnvUiDragPayload_ *p, LnvVec2 pos, LnvNode child);
/* `row` of the list `n` is one of those in `p`. */
bool lnv_uidrag_has_row_(const LnvUi *ui, const LnvUiDragPayload_ *p, const LnvUiNode_ *n, uint32_t row);
/* The row of `n` that is at `at` (in the control), or that `hit` belongs to. */
uint32_t lnv_uidrag_row_at_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiRowsHooks_ *hooks, LnvNode hit, LnvVec2 at);
/* The place for a drop at `at`. false: not between these rows, or on them. */
bool lnv_uidrag_rows_place_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiRowsHooks_ *hooks, const LnvUiDragPayload_ *p,
                            LnvVec2 at, LnvDropPlace *out, LnvRect *out_mark, bool *out_own_mark);
/* Whether all rows, which are some of `n`, would be where they are. */
bool lnv_uidrag_stays_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiDragPayload_ *p, const LnvDropPlace *place);
void lnv_uidrag_set_ranges_(LnvUiDragPayload_ *p, LnvUiDragRanges_ *ranges);
void lnv_uidrag_release_ranges_(LnvUiDragRanges_ *ranges); /* or NULL */
/* What `items` of the control `n` have; NULL: neither ranges nor nodes of a tree. */
LnvResult lnv_uidrag_make_ranges_(const LnvUi *ui, const LnvUiNode_ *n, const LnvDragItems *items, LnvUiDragRanges_ **out);
/* What opens when a drag rests on it: the nearest around the pointer. Opening runs code of the application. */
void lnv_uidrag_spring_(LnvUi *ui, LnvUiDrag_ *d);
/* Where the picture of `row` is in the control. */
LnvVec2 lnv_uidrag_origin_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiRowsHooks_ *hooks, uint32_t row);
/* The control shows itself where a tab is that is dragged now. */
void lnv_uidrag_lift_(LnvUi *ui, LnvUiDrag_ *d);
/* `place` in the tree `n` is one of the nodes in `p`, or below one: that can become so when the model changes. */
bool lnv_uidrag_is_into_itself_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiDragPayload_ *p, const LnvDropPlace *place);
/* A place in `n` as handlers hear of it. */
LnvDropPlace lnv_uidrag_told_(const LnvUi *ui, const LnvUiNode_ *n, const LnvDropPlace *place);
void lnv_uidrag_begin_rows_(LnvUi *ui, LnvUiDrag_ *d, uint32_t row);
void lnv_uidrag_hook_pressed_(LnvUi *ui, const LnvUiPointerTrack_ *tr);
bool lnv_uidrag_hook_has_row_(const LnvUi *ui, uint32_t row);
void lnv_uidrag_hook_changed_(LnvUi *ui, LnvNode list, const LnvListChange *change);
void lnv_uidrag_hook_unmake_(LnvUi *ui, LnvNode list);
void lnv_uidrag_hook_nodes_(LnvUi *ui, LnvNode parent);
LnvResult lnv_uidrag_hook_move_(LnvUi *ui, LnvNode list, uint32_t row, int32_t steps, bool lines);
bool lnv_uidrag_hook_key_(LnvUi *ui, const LnvUiNode_ *n, LnvKey key);
LnvVec2 lnv_uidrag_hook_shift_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t row);
/* The picture of the row that was pressed. Both run code of the application. */
void lnv_uidrag_make_parts_(LnvUi *ui, LnvUiDrag_ *d);
void lnv_uidrag_unmake_parts_(LnvUi *ui, LnvUiDrag_ *d);
/* Tells users of a screen reader: `text` is LNV_UI_STR_*. */
void lnv_uidrag_say_(LnvUi *ui, LnvNode node, uint32_t text, uint32_t a, uint32_t b);
/* The number of the first row of `p`, which are some of `n`, when they are dropped at `place` between rows. */
uint32_t lnv_uidrag_new_row_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiDragPayload_ *p, const LnvDropPlace *place);
/* The rows of `list` have been dropped, the first one at `row` if the application has done what it was told: says so, and shows the first
 * one, or the `last`. */
void lnv_uidrag_moved_rows_(LnvUi *ui, LnvNode list, const LnvUiDragPayload_ *p, uint32_t row, bool last);
void lnv_uidrag_mot_dropped_(LnvUi *ui, LnvNode list, const LnvUiDragPayload_ *p, uint32_t row, uint32_t things);

/* ui_drag_text.c: text controls (RFC-0040 §8.4) */
bool lnv_uidrag_hook_text_event_(const LnvWidgetSelf *self, LnvUiEventCb_ event, LnvUiEvent *ev);
/* The text control whose selection `tr` holds; id 0: none. */
LnvNode lnv_uidrag_held_text_(LnvUi *ui, const LnvUiPointerTrack_ *tr);
/* A drag of the selected text of `node`, if there is enough memory. */
void lnv_uidrag_start_text_(LnvUi *ui, LnvUiDrag_ *d, LnvNode node);
/* What `n` itself can do with text of `p` (NULL: of another program), of `allowed`; NONE: it takes none. */
LnvDragAction lnv_uidrag_text_may_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiDragPayload_ *p, LnvDragAction allowed);
/* Fills in `text_at` and `mark` of `e`, which is for `n`. */
void lnv_uidrag_text_place_(LnvUi *ui, const LnvUiNode_ *n, const LnvUiDragPayload_ *p, LnvUiDropAsk_ *e);
/* The text goes back to where it comes from. */
bool lnv_uidrag_text_stays_(const LnvUi *ui, const LnvUiDragPayload_ *p, const LnvUiDropAsk_ *e);
/* Inserts what `a` has, and selects it. Returns what has been done with it: moving only if nothing of it is lost. Runs handlers. */
LnvDragAction lnv_uidrag_text_drop_(LnvUi *ui, LnvUiDragPayload_ *p, const LnvUiDropAsk_ *e, const LnvDropEventArgs *a,
                                    LnvDragAction action);
/* The text of `p` is somewhere else now: its source deletes it, if it is still what is selected there. false: it has not. Runs handlers. */
bool lnv_uidrag_text_gone_(LnvUi *ui, LnvUiDragPayload_ *p);
/* `d->owed` goes back to its place in the source, as if it had never been taken out. Runs handlers. */
void lnv_uidrag_text_back_(LnvUi *ui, LnvUiDrag_ *d);
/* Nobody asks the UI of `d` any more what has become of the text that it has got. */
void lnv_uidrag_untake_(LnvUiDrag_ *d);
/* What scrolls at the edges of `n` while something is over it; NULL: whatever does at other times. */
const LnvUiClassHooks_ *lnv_uidrag_text_scroll_(const LnvUi *ui, const LnvUiNode_ *n);

/* ui_drag_draw.c */
void lnv_uidrag_draw_(LnvUi *ui, LnvViewportId viewport, LnvCanvas *canvas);
/* Styles and layout of a preview that is not in the tree, and of the number of things. */
void lnv_uidrag_layout_preview_(LnvUi *ui, LnvUiDrag_ *d);
/* The insertion line at `mark` of a control of this size: all of it is in the control, also before the first row. */
LnvRect lnv_uidrag_line_(LnvRect mark, LnvVec2 size, float width, float scale);

#endif /* LUNIVECT_SRC_UI_DRAG_INTERNAL_H */
