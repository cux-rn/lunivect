/*
 * Lunivect UI - dragging things between controls, and what a drag of the system needs (RFC-0040 §3, §4, §6.5).
 * SPDX-License-Identifier: MIT
 *
 * A control that lists types in `dropTypes` is a target and gets onDragOver, onDragLeave and onDrop. A control whose
 * handler of onDragPrepare calls lnv_ui_start_drag is a source and gets onDragFinish. The target only adds the content,
 * and the source only deletes the original, when `remove_source` says so; then the same handlers work between two
 * controls, two windows and two programs.
 * TextField and TextArea do both by themselves: the user drags selected text out of them and drops text into them, unless
 * their property textDrag is false. The handlers of the application still come first.
 * Nothing of this happens before lnv_ui_enable_drag_drop or lnv_app_enable_drag_drop.
 * @stability experimental
 */
#ifndef LUNIVECT_UI_DRAG_H
#define LUNIVECT_UI_DRAG_H

#include "lunivect/core/transfer.h"
#include "lunivect/ui.h"

#include <math.h>
#include <string.h>

LNV_EXTERN_C_BEGIN

/* ==== Limits ================================================================================= */

#define LNV_UI_MAX_DROP_TYPES 32u          /* entries of `dropTypes` */
#define LNV_UI_MAX_DROP_TYPES_BYTES 2048u  /* the whole of `dropTypes` */

/* ==== The source ============================================================================= */

typedef uint32_t LnvUiDragFlags;
#define LNV_UI_DRAG_STAY_INSIDE 0x1u       /* never leaves this LnvUi: no drag of the system */
#define LNV_UI_DRAG_NO_PREVIEW  0x2u       /* no picture at the pointer; the cursor says whether it can be dropped */
#define LNV_UI_DRAG_MOVE_OUT    0x4u       /* other programs may move it away, too, if `allowed` has MOVE; see lnv_ui_start_drag */

/** Rows [first, first + count) of a list. @stability experimental */
typedef struct LnvListRange {
    uint32_t first;
    uint32_t count;
} LnvListRange;

/**
 * The rows that are dragged. A list fills `ranges` (ascending, not touching), a TabView too: the one tab, whose number is the
 * child index of its page. A tree fills `ids`, from top to bottom and without nodes that are below another one of them: a node
 * goes with everything below it. The rows have the numbers that they have in the model when the event begins; if a handler
 * changes the model, controls around it still get these. In onDragFinish of a tree they are the nodes that were dropped, also if
 * they are in a closed node or not in the tree any more. Borrowed for the duration of the event or callback.
 * @stability experimental
 */
struct LnvDragItems {
    LnvUi *ui;                             /* with `list`: where they come from; NULL: no rows are dragged */
    LnvNode list;
    uint32_t count;                        /* rows or ids in total */
    uint32_t range_count;
    const LnvListRange *ranges;
    const uint64_t *ids;                   /* `count` ids, or NULL */
};

/** What is dragged. Every pointer except `local` is copied. @stability experimental */
typedef struct LnvUiDragDesc {
    uint32_t size;                         /* = sizeof(LnvUiDragDesc) */
    LnvUiDragFlags flags;
    LnvDragAction allowed;                 /* default COPY | MOVE; other programs may not MOVE without LNV_UI_DRAG_MOVE_OUT */
    const char *local_type;                /* a name for `local`, such as "app/track"; targets list it in dropTypes */
    void *local;                           /* given to targets of this program; must live until onDragFinish */
    const char *text;                      /* UTF-8 text, or NULL */
    const char *const *files;              /* absolute UTF-8 paths, or NULL */
    uint32_t file_count;
    const LnvDataOffer *offer;             /* more types, made on demand; or NULL */
    LnvNode preview;                       /* what the picture shows: a control, or a node that is not in the tree and
                                            * that stays yours; zero: the source itself. It is shown as it is laid out,
                                            * without its own transform or those around it. */
    LnvVec2 hotspot;                       /* the pointer in the preview, DIP; NAN: where the source was pressed */
    uint32_t count;                        /* > 1 shows a badge with the number; 0: the number of dragged rows */
} LnvUiDragDesc;

/**
 * Return a default-initialized LnvUiDragDesc (COPY | MOVE, no content, the source as the preview).
 * @thread any-thread
 * @ownership None.
 * @return The descriptor by value.
 * @stability experimental
 */
LNV_INLINE LnvUiDragDesc lnv_ui_drag_desc_default(void)
{
    LnvUiDragDesc d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(LnvUiDragDesc);
    d.allowed = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE;
    d.hotspot.x = NAN;
    d.hotspot.y = NAN;
    return d;
}

/**
 * Start dragging. Call it in a handler of onDragPrepare, onDragStart or onLongPress, while the pointer is still down.
 * The pressed control gets POINTER_CANCEL (and onDragEnd after an onDragStart), and the drag has the pointer from then
 * on. `source` gets onDragFinish exactly once, whatever happens, also if it is destroyed. It has to live as long as the
 * drag, which ends with it: for a row of a list that reuses its controls take the list as `source` (LnvUiEvent.current of
 * its own onDragPrepare), and put what is to be deleted into `local`.
 * A drag ends when the pointer button that was down when it started is released (pressing or releasing another button
 * does not end it), and is cancelled by Escape, by POINTER_CANCEL, when the window loses the focus, when the source is
 * destroyed, and by lnv_ui_cancel_drag.
 * Nothing is dropped into itself: controls inside of what is dragged are not asked, as if they were not there. What is
 * dragged is `preview` if that is in the tree, inside `source` or around it, and the dragged rows if `source` is a list, a
 * tree or a table; without either it is all of `source`, so a board that starts the drags of its cards sets `preview` to
 * the card. `source` itself can still be a target, and then `remove_source` is false.
 * Without text, files and offer the content can still go to other windows of this program, unless
 * LNV_UI_DRAG_STAY_INSIDE is set.
 * Windows of this program may do all that `allowed` has. Other programs may only copy or link, so that nothing disappears because
 * somebody has dragged it to the desktop: `remove_source` is false for them. LNV_UI_DRAG_MOVE_OUT lets them move it, too. Set it where
 * users expect that, for selected text in an editor or the files in a file manager; then Explorer moves files that are dropped into a
 * folder of the same drive, and a text editor takes text away. If `allowed` is only MOVE, other programs get nothing without the flag.
 * The same holds for a TextField or TextArea of this program that inserts `text` itself: that is a name of what is dragged, and what is
 * dragged stays where it is.
 * @thread owner-thread
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_STALE_HANDLE (also if `source` is just being destroyed),
 *         LNV_ERR_PRECONDITION (not enabled, no pointer is down, the UI can only be read now, or it is being destroyed),
 *         LNV_ERR_BUSY (a drag is running, or `source` is a list that has not taken in a change of its model yet, so that nobody
 *         knows the numbers of its rows: called from a delegate or a model), LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OVERFLOW,
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
 * @ownership Copies `desc`; takes over `desc->offer` on LNV_OK; borrows `desc->local` until onDragFinish.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_start_drag(LnvUi *ui, LnvNode source, const LnvUiDragDesc *desc);

/**
 * Cancel the drag that `ui` has started. Does nothing when there is none, or when it has already been dropped.
 * @thread owner-thread
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (the UI can only be read now), LNV_ERR_WRONG_THREAD.
 * @ownership None.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_cancel_drag(LnvUi *ui);

/**
 * args of onDragPrepare, which bubbles up from the pressed control when the pointer has moved far enough, or when a
 * finger has rested. LnvUiEvent.position is where it was pressed. If nobody starts a drag, the usual gesture events
 * follow. A control that uses the movement itself sets `handled`; then no container around it is asked.
 * @stability experimental
 */
typedef struct LnvDragPrepareEventArgs {
    uint32_t size;
    LnvPointerType pointer;                /* touch: the finger has rested; onLongPress follows if nobody starts */
    const LnvDragItems *items;             /* never NULL: the rows a list would drag; items->ui is NULL elsewhere */
} LnvDragPrepareEventArgs;

/** args of onDragFinish. @stability experimental */
typedef struct LnvDragFinishEventArgs {
    uint32_t size;
    LnvDragAction action;                  /* what the target did; NONE: nobody took it, or it was cancelled */
    bool remove_source;                    /* the content is in its new place now: delete the original. False for text that the
                                            * user has dragged out of a TextField or TextArea: that has deleted it already */
    bool cancelled;                        /* by the user, the program, or because the pointer was lost. X11, Wayland and macOS
                                            * do not tell if nobody wanted it outside of this program: that is true, too */
    bool external;                         /* another program took it */
    bool outside;                          /* released outside of every window of this program, and nobody took it */
    LnvVec2 position;                      /* where it was released, in the viewport of the source; NAN = unknown */
    LnvResult result;                      /* LNV_OK, or why the drag of the system failed */
    const LnvDragItems *items;             /* never NULL, as in onDragPrepare; no rows if they are gone, or if the model changes
                                            * so often that nobody knows their numbers */
    const char *local_type;
    void *local;                           /* may be freed after the handler */
} LnvDragFinishEventArgs;

/* ==== The target ============================================================================= */

/** Where in a control something is dropped. @stability experimental */
typedef uint32_t LnvDropWhere;
#define LNV_DROP_CONTROL 0u                /* the control as a whole; also a list without rows, and with dropPlaces = "on"
                                            * the space behind the last row or tile */
#define LNV_DROP_BEFORE  1u                /* between rows: in front of row `index`; index == row count: at the end, also in
                                            * the space behind the last row or tile */
#define LNV_DROP_ON      2u                /* on row `index` */

/** @stability experimental */
struct LnvDropPlace {
    LnvDropWhere where;
    uint32_t index;                        /* row, or tab; in a tree the position among the children of `parent`, before anything
                                            * is moved: also with LNV_DROP_ON, where it goes below `key` and not to that position */
    uint64_t key;                          /* key or id of that row, which can be one of those that are dragged; 0 when there
                                            * is none, and in a TabView */
    uint64_t parent;                       /* in a tree the id of the parent, LNV_TREE_ROOT_ID at the top level */
};

typedef uint32_t LnvDragOverFlags;
#define LNV_DRAG_OVER_ENTERED 0x1u         /* the first event for this target */
#define LNV_DRAG_OVER_DWELL   0x2u         /* the pointer has stayed at this place for 700 ms; once per place */

/**
 * args of onDragOver, which a control with a matching `dropTypes` gets when the drag enters or moves, when the modifier
 * keys change, and when something else is below the pointer after scrolling. After it either onDragLeave or onDrop follows.
 * A target that the pointer has left gets onDragLeave before the next one is asked. When a control inside a target takes
 * over, it has to be asked first: its onDragOver comes before the onDragLeave of the outer one.
 * @stability experimental
 */
typedef struct LnvDragOverEventArgs {
    uint32_t size;
    LnvDragOverFlags flags;
    LnvDragAction allowed;                 /* what the source and dropActions both allow */
    LnvDragAction proposed;                /* one of them: from the modifier keys, else the default */
    LnvKeyMods mods;
    LnvDropPlace place;
    const char *type;                      /* the type that will be delivered: the first match in dropTypes. "" for rows that
                                            * change places in their own list (canReorder): there is no type, see
                                            * items->list. */
    const char *const *types;              /* everything on offer, without local_type */
    uint32_t type_count;
    bool external;                         /* comes from another program */
    const LnvDragItems *items;             /* never NULL; items->ui is NULL unless rows of a list are dragged */
    const char *local_type;                /* NULL when it comes from another program */
    void *local;
} LnvDragOverEventArgs;

/** args of onDrop. All pointers are valid during the event. @stability experimental */
typedef struct LnvDropEventArgs {
    uint32_t size;
    LnvResult result;                      /* not LNV_OK: the content could not be fetched, there is no data */
    LnvDragAction action;
    LnvKeyMods mods;
    LnvDropPlace place;
    const char *type;                      /* as in onDragOver; "": rows change places in their own list, without data and
                                            * files: see items->list */
    const uint8_t *data;                   /* the content; NULL for `local_type` */
    size_t data_size;
    const char *const *files;              /* "text/uri-list": the local files in it, absolute UTF-8 paths */
    uint32_t file_count;
    uint32_t skipped;                      /* entries that are not local files, or whose name is not valid Unicode. If
                                            * that is not 0, a move is answered as a copy, so that the source keeps its
                                            * originals. Whoever has all it needs says so with
                                            * lnv_ui_drop_accept(ui, LNV_DRAG_ACTION_MOVE, NULL). */
    bool external;                         /* untrusted: comes from another program */
    const LnvDragItems *items;             /* never NULL, as in onDragOver */
    const char *local_type;
    void *local;
} LnvDropEventArgs;

/**
 * Decide in a handler of onDragOver or onDrop.
 * onDragOver: take the drop with `action` (one of `allowed`) and ask for `type` (NULL = as proposed), or refuse it with
 * LNV_DRAG_ACTION_NONE. After a refusal the parents are asked, unless the handler also sets `handled`. Without a call
 * the proposed action and type are accepted. The answer holds until the next onDragOver.
 * onDrop: LNV_DRAG_ACTION_NONE says that nothing was taken after all; the source then keeps the original. Without a call
 * the answer is the action of the event, except for a move of files of which some were skipped (LnvDropEventArgs). A control
 * without a handler of onDrop never takes anything. `type` has to be NULL, the content is there already.
 * @thread owner-thread
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (an action or type that is not on offer), LNV_ERR_PRECONDITION (outside of
 *         those two events), LNV_ERR_WRONG_THREAD.
 * @ownership Copies `type`.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_drop_accept(LnvUi *ui, LnvDragAction action, const char *type);

/* ==== Rows that change places ================================================================ */

/**
 * Move rows of an array the way a drop asks for, and report every step so that lists keep selection and position.
 * `to_index` counts rows before the move, as LnvDropPlace does. With more than 16 ranges the array is rebuilt in
 * one go and reported as LNV_LIST_CHANGE_RESET.
 * `changed` is called when the array is as the report says, and must not change the array or its size itself. Pass on to the
 * lists what they have subscribed with.
 * @thread any-thread (the thread that owns the model)
 * @return LNV_OK (also when nothing changes), LNV_ERR_INVALID_ARGUMENT (ranges not ascending or outside `count`),
 *         LNV_ERR_OUT_OF_MEMORY (nothing was moved), LNV_ERR_OVERFLOW.
 * @ownership Borrows all arguments; `allocator` NULL = default, used for a temporary copy.
 * @stability experimental
 */
LNV_API LnvResult lnv_list_move_items(void *items, size_t item_size, uint32_t count, const LnvListRange *ranges, uint32_t range_count,
                                      uint32_t to_index, LnvListModelChangedFn changed, void *changed_user,
                                      const LnvAllocator *allocator);

/**
 * Move the selected rows by `steps` places (negative: up), exactly as a drop would: the list gets onDragOver and onDrop. For
 * buttons and menu items "move up / move down", which users who cannot drag need. In a list with selectionMode "none" it
 * moves the row that has the focus. Rows that are not next to each other come together first. Afterwards the rows are in view.
 * In a TreeView the nodes move among their siblings, with everything below them; those of different parents come together
 * first, where the first one is, or the last one if they go down. In a TabView it is the tab of the page in view.
 * @thread owner-thread
 * @return LNV_OK (also at the end, where nothing moves, and without a row to move), LNV_ERR_INVALID_ARGUMENT (also for a class
 *         that is derived from one of these controls: canReorder does nothing there), LNV_ERR_STALE_HANDLE (also if the
 *         application destroyed `list` in something that this called),
 *         LNV_ERR_PRECONDITION (canReorder is off, drag and drop is not enabled, or the UI can only be read now),
 *         LNV_ERR_BUSY (a drag is running, or the list has not taken in a change of its model yet: called from a delegate or a
 *         model), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `ui`.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_move_selected(LnvUi *ui, LnvNode list, int32_t steps);

/* ==== Turning it on, and the connection to the system ======================================== */

/**
 * What the system can do for a drag; LnvApp or an embedding host has it. All functions run on the owner thread.
 * @stability experimental
 */
typedef struct LnvUiDragHost {
    uint32_t size;                         /* = sizeof(LnvUiDragHost) */
    void *user;
    /* A drag has begun that may leave the window: get its picture ready with lnv_ui_draw_drag_image. Optional. */
    void (*prepare)(void *user, LnvViewportId viewport);
    /* The pointer has left the window: go on as a drag of the system. Called at the end of lnv_ui_update. On LNV_OK the
     * host takes over `offer`, gives `session` back in LnvDropInput when the drag comes over a window of this program,
     * and reports the end with lnv_ui_drag_out_finished after `start` has returned. `allowed` is for other programs: over a
     * window of this one the UI can answer LNV_DRAG_ACTION_MOVE although that is not in it; tell the system one that is.
     * `start` may update and draw the UI and call lnv_ui_drop_input before it returns, as Windows wants it, but not destroy the
     * UI. After an error it owns nothing, and the drag goes on inside; after LNV_ERR_BUSY (another program drags something) it is
     * called again half a second later if the pointer is still outside. It writes `out_drag_id` as soon as there is a number:
     * `cancel` can come before `start` returns.
     * The content is in the memory of the context of this UI, which has to outlive the last `offer.release`. Another UI
     * that the drag is over lets go of it when the drag ends; if it is inside an update or a handler then, with its next
     * update. */
    LnvResult (*start)(void *user, LnvViewportId viewport, const LnvDataOffer *offer, LnvDragAction allowed,
                       void *session, uint64_t *out_drag_id);
    /* End the drag. Optional. lnv_ui_drag_out_finished may still be called for it. */
    void (*cancel)(void *user, uint64_t drag_id);
} LnvUiDragHost;

/**
 * Return an empty LnvUiDragHost with `size = sizeof(LnvUiDragHost)`.
 * @thread any-thread
 * @ownership None.
 * @return The table by value.
 * @stability experimental
 */
LNV_INLINE LnvUiDragHost lnv_ui_drag_host_default(void)
{
    LnvUiDragHost h;
    memset(&h, 0, sizeof(h));
    h.size = (uint32_t)sizeof(LnvUiDragHost);
    return h;
}

/**
 * Turn on drag and drop inside `ui`; with `host` also to other windows and programs. Programs that never call this or
 * lnv_app_enable_drag_drop do not contain the code.
 * @thread owner-thread
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_ALREADY_EXISTS, LNV_ERR_PRECONDITION (the UI can only be read now),
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
 * @ownership Copies `host` (may be NULL); borrows `host->user` until the UI is destroyed.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_enable_drag_drop(LnvUi *ui, const LnvUiDragHost *host);

/**
 * Give the UI a drag of the system over one of its viewports. `in->position` is relative to the viewport. The answer is
 * in `out` when the function returns. Handlers of the targets run inside the call.
 * Each UI that a drag has been over has to get LNV_DROP_PHASE_LEAVE or _DROP before the drag goes to another UI. If it
 * refuses that because it is inside an update or a handler, give it again afterwards.
 * @thread owner-thread (not inside lnv_ui_update, lnv_ui_draw or a handler)
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND (viewport), LNV_ERR_LIMIT_EXCEEDED,
 *         LNV_ERR_PRECONDITION (not enabled, or called inside an update), LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD.
 *         `out` is NONE after an error.
 * @ownership Borrows `in`; writes `out`.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_drop_input(LnvUi *ui, LnvViewportId viewport, const LnvDropInput *in, LnvDropReply *out);

/**
 * Tell the UI how the drag ended that LnvUiDragHost.start began. The source gets onDragFinish.
 * @thread owner-thread
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND (no such drag), LNV_ERR_PRECONDITION (the UI can only be
 *         read now), LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `end`.
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_drag_out_finished(LnvUi *ui, const LnvDragOutEventData *end);

/**
 * Draw the picture of the running drag with its top left corner at the origin: the preview, with the number of things
 * if there are several. `canvas` NULL only measures. It is at most 256 x 256 DIP.
 * @thread owner-thread
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_NOT_FOUND (no drag, or no picture), LNV_ERR_PRECONDITION (inside a
 *         drawing or a layout), LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `canvas`; writes `out_size` and `out_hotspot` in DIP (either may be NULL).
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_draw_drag_image(LnvUi *ui, LnvCanvas *canvas, LnvVec2 *out_size, LnvVec2 *out_hotspot);

LNV_EXTERN_C_END

#endif /* LUNIVECT_UI_DRAG_H */
