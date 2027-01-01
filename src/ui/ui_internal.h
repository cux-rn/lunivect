/*
 * Lunivect UI - internal structures and cross-TU helpers (T2-UI-01, RFC-0011).
 * SPDX-License-Identifier: MIT
 * Not installed. Only src/ui/ may include this file.
 */
#ifndef LUNIVECT_SRC_UI_INTERNAL_H
#define LUNIVECT_SRC_UI_INTERNAL_H

#include "lunivect/ui.h"
#include "ui_late.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

/* For the size: a function that is called from several places, and that takes no time worth counting. */
#if defined(_MSC_VER)
#define LNV_UI_NOINLINE_ __declspec(noinline)
#else
#define LNV_UI_NOINLINE_ __attribute__((noinline))
#endif

/* ==== Dirty Flags & Node Internal Flags ====================================================== */

#define LNV_UI_DIRTY_STYLE 0x01u
#define LNV_UI_DIRTY_MEASURE 0x02u
#define LNV_UI_DIRTY_ARRANGE 0x04u
#define LNV_UI_DIRTY_RENDER 0x08u
#define LNV_UI_DIRTY_SEMANTICS 0x10u
#define LNV_UI_DIRTY_INHERIT 0x20u
#define LNV_UI_DIRTY_SUBTREE_STYLE 0x40u
#define LNV_UI_DIRTY_ALL 0x7Fu
#define LNV_UI_DIRTY_MOT_MOVED 0x0100u /* pre-update bounds already captured by ui_motion.c this frame */

#define LNV_UI_INSETS_ASKERS_ 8u

#define LNV_UI_NODE_FLAG_ROOT 0x01u
#define LNV_UI_NODE_FLAG_DESTROYING 0x02u
#define LNV_UI_NODE_FLAG_SHARED_GRID 0x04u
#define LNV_UI_NODE_FLAG_HAS_PROP_SUB 0x08u
#define LNV_UI_NODE_FLAG_NONZERO_Z_CHILD 0x10u
#define LNV_UI_NODE_FLAG_HAS_BINDING 0x20u
#define LNV_UI_NODE_FLAG_POPUP_ROOT 0x40u
#define LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT 0x80u
#define LNV_UI_NODE_FLAG_INIT_FAILED 0x100u /* widget init failed: reclaim without calling fini */
#define LNV_UI_NODE_FLAG_VIEWPORT_ROOT 0x200u /* root node of an active secondary viewport (RFC-0023 §2.7.1) */
#define LNV_UI_NODE_FLAG_TEARDOWN 0x400u      /* node subtree is being torn down by lnv_node_destroy (KI-175) */
#define LNV_UI_NODE_FLAG_FRAME 0x1000u        /* only a frame around its child: a screen reader and Tab find that, and never this node */
#define LNV_UI_NODE_FLAG_PART 0x2000u         /* of the widget that is its parent, and no content of it: lnv_widget_append_internal */
#define LNV_UI_NODE_FLAG_NO_TAB 0x4000u       /* Tab does not stop on this node; unlike FRAME, a screen reader still sees it */
#define LNV_UI_NODE_FLAG_SEM_DESTROYED 0x8000u /* NODE_DESTROYED already emitted before subtree unlink/teardown */
#define LNV_UI_NODE_FLAG_TELL_STYLE 0x800u    /* its widget had no memory for a value of the styles: tell it all of them again */

#define LNV_HANDLE_TAG_UI_BINDING_ 0x3Bu

#define LNV_UI_BUILTIN_PROP_TABLE_SIZE 256u
#define LNV_UI_ANIM_SLOT_NONE UINT32_MAX
#define LNV_UI_MAX_ACTIVE_POINTERS 16u
#define LNV_UI_MAX_CRITICAL_EVENTS 256u

/* ==== Interned String Pool =================================================================== */

typedef struct LnvUiInternStr_ {
    uint64_t hash;
    char *data;          /* NUL-terminated UTF-8 owned by pool; NULL = empty/tombstone */
    uint32_t len;
    uint32_t refcount;
    uint8_t state;       /* 0 = empty, 1 = occupied, 2 = tombstone */
} LnvUiInternStr_;

typedef struct LnvUiStrPool_ {
    const LnvAllocator *alloc;
    LnvUiInternStr_ *entries;    /* slot 0 reserved for "" (never freed) */
    uint32_t *buckets;           /* open-addressed hash table: 0 = empty, UINT32_MAX = tombstone, else entry idx */
    uint32_t entry_count;
    uint32_t entry_cap;
    uint32_t free_entry_head;    /* 0 = none; else entry index (freelist stored in refcount) */
    uint32_t bucket_cap;         /* power of two */
    uint32_t bucket_used;
    size_t total_bytes;
} LnvUiStrPool_;

/* ==== letterSpacing and fontFeatures of a node (ui_text_ext.c, RFC-0038 §2.1, §2.2) ========== */

/* Few nodes have either, so a node holds only the number of an entry that all nodes with the same pair share. It is
 * inherited like the font: a child without a value of its own takes the number of its parent. */
#define LNV_UI_TEXT_EXT_NONE 0u          /* no spacing, no features: no entry */
#define LNV_UI_TEXT_EXT_LOST 0xFFFFu     /* no memory for an entry: whoever draws the text evaluates the properties */
#define LNV_UI_MAX_FONT_FEATURES 16u

typedef struct LnvUiTextExt_ {
    float letter_spacing;
    uint32_t features_str;       /* retained interned ID in ui->strings (0 = "") */
    uint32_t refcount;           /* 0: free */
    uint32_t key;                /* of this entry only, also after its number has gone to another pair */
    uint16_t next;               /* in the bucket or in the list of free entries; 0 = end */
    uint16_t feature_count;
    LnvFontFeature *features;    /* what features_str says; NULL if feature_count is 0 */
} LnvUiTextExt_;

typedef struct LnvUiTextExtTable_ {
    LnvUiTextExt_ *entries;      /* [0] is not used; NULL until the first value is set */
    uint16_t *buckets;           /* as many as entries (a power of two); 0 = empty */
    uint32_t cap;
    uint32_t count;              /* entries that are in use or free, with [0] */
    uint32_t last_key;
    uint32_t parses_for_test;
    uint16_t free_head;
} LnvUiTextExtTable_;

/* What a cached text layout remembers instead of the pair: no need to hold the entry. Never equal for LOST. */
#define LNV_UI_TEXT_KEY_NONE 0u
#define LNV_UI_TEXT_KEY_LOST UINT32_MAX

/* What a text layout needs; `features` may point into `own`. */
typedef struct LnvUiTextExtView_ {
    float letter_spacing;
    uint32_t feature_count;
    const LnvFontFeature *features;
    LnvFontFeature own[LNV_UI_MAX_FONT_FEATURES];
} LnvUiTextExtView_;

/* ==== Stored Property Value (Owned Deep Copy) ================================================ */

typedef struct LnvUiStoredTrack_ {
    LnvLength size;
    float min_size;
    float max_size;
    uint32_t shared_group_str;   /* 0 = NULL; else interned str id */
} LnvUiStoredTrack_;

typedef struct LnvUiStoredVal_ {
    LnvValueType type;
    union {
        bool b;
        int32_t i;
        float f;
        LnvLength length;
        LnvColor8 color;
        uint32_t str_id;         /* LNV_VALUE_STRING (interned; 0 = "") */
        uint32_t bits;           /* ENUM, FLAGS */
        LnvThickness thickness;
        LnvCornerRadii radii;
        LnvVec2 vec2;
        LnvMat3 transform;
        LnvRender2DImage image;
        LnvPaint brush;          /* its stops are of lnv_uival_copy_brush_ */
        struct {
            LnvColor color;
            LnvColor8 nearest;
        } wide;
        int64_t duration_ns;
        LnvEasing easing;
        LnvNode node;
        LnvCommand command;
        struct {
            LnvUiStoredTrack_ *items;
            LnvGridTrack *view;  /* materialized public view for zero-alloc lnv_node_get */
            uint32_t count;
        } tracks;
        struct {
            LnvUiShadow *items;  /* NULL if count is 0 */
            uint32_t count;
        } shadows;
        struct {
            LnvFilterOp *items;
            uint32_t count;
        } filters;
    } u;
} LnvUiStoredVal_;

/* ==== Property, Event & Widget Class Registries ============================================== */

typedef struct LnvUiPropEntry_ {
    LnvPropId id;
    uint32_t slot;
    char *name;
    LnvValueType type;
    LnvPropFlags flags;
    LnvWidgetClassId owner;
    LnvUiStoredVal_ default_val;
    char **value_names;
    const char **value_names_const;
    uint32_t value_name_count;
    float min_value;
    float max_value;
} LnvUiPropEntry_;

typedef struct LnvUiEventEntry_ {
    LnvUiEventType id;
    char *name;
    uint32_t routing;
} LnvUiEventEntry_;

typedef struct LnvUiClassPropDefault_ {
    LnvPropId prop_id;
    LnvUiStoredVal_ value;
} LnvUiClassPropDefault_;

/* What the core needs to know about a built-in container beyond its public callbacks. The widget hands it over when it
 * is registered, so the core does not name the widget and a program without it need not link it (KI-268). Holds for
 * this class and those that extend it, not for others derived from it. Every function may be NULL. */
struct LnvUiNode_;

/* Where a widget has its scrollbars; [0]: the one that moves the content along x. The coordinates are node-local. */
typedef struct LnvUiScrollBars_ {
    LnvRect area[2];            /* the bar is inside, at the bottom edge (x) or the right edge (y) */
    double  view[2];            /* how much of the content is visible, DIP */
    bool    shown[2];
    bool    from_end[2];        /* the thumb is at the far end while nothing is scrolled (right to left) */
    double  beyond[2];          /* the position is so far before the first one that the bar shows (< 0), or after the last one */
    bool    overlay;            /* over the content, only while it is used; else in room that the widget leaves */
    bool    always[2];          /* an overlay bar that does not go away */
    LnvCornerRadii outline;     /* of the widget: a track that reaches a corner is as round as that */
} LnvUiScrollBars_;

/* A scrollbar that the pointer holds. */
typedef struct LnvUiBarDrag_ {
    LnvNode  node;              /* id 0: none */
    uint64_t pointer_id;
    int      axis;
    int      page;              /* 0: the thumb is dragged; -1, 1: pages back or on for as long as the button is down */
    float    point;             /* of the pointer, on the axis */
    float    grip;              /* from the start of the thumb to where it was taken */
    int64_t  page_at_ns;        /* INT64_MIN: from the next step on */
} LnvUiBarDrag_;

/* How far the content of a scrolling widget can still go: DIP, x and y, never negative. */
typedef struct LnvUiScrollRange_ {
    double back[2];             /* towards the start */
    double forward[2];          /* towards the end */
    double start[2];            /* the start; a motion stops where start + back is a whole pixel. 0 but for a ScrollArea */
    bool   wants_goal;          /* in: the motion is for the row that the widget was last asked to show */
    bool   has_goal;            /* out: `goal` is how far that is now; positive = towards the end */
    bool   slants;              /* out: a finger moves it along both axes at the same time */
    bool   no_bounce;           /* out: stop at the ends with no overscroll rubber-banding */
    bool   from_right;          /* out: x begins at the right edge, `back[0]` is there: a table from right to left */
    double goal[2];
} LnvUiScrollRange_;

#define LNV_UITOUCH_X_ 1u
#define LNV_UITOUCH_Y_ 2u

typedef struct LnvUiTouchPart_ {
    LnvRect rect;               /* node-local; in: the whole box */
    uint32_t axes;              /* LNV_UITOUCH_X_ | _Y_: it follows a finger that goes this way; in: 0 */
} LnvUiTouchPart_;

/* What only a ScrollArea needs (widget_scroll_area.c). */
typedef struct LnvUiAreaHooks_ {
    /* No motion moves the widget any more, and no thumb is held. */
    void (*rests)(LnvUi *ui, LnvNode node);
    /* Scroll to show `rect` (node-local). Returns how far that is: nothing has been laid out again yet. */
    LnvVec2 (*show)(LnvUi *ui, LnvNode node, LnvRect rect, bool animate);
    /* Say how far it is scrolled, where the widget has not. */
    void (*semantic_info)(const LnvUi *ui, const struct LnvUiNode_ *n, LnvSemanticInfo *io_info);
    LnvResult (*semantic_scroll)(LnvUi *ui, LnvNode node, const LnvValue *arg);
    /* The rows in view as parts for a screen reader, for a class with `semantic_row` (RFC-0043 §17.1). Their numbers are below
     * LNV_SCROLL_PART_ID; the others belong to the class. */
    uint32_t (*row_parts)(const LnvUi *ui, const struct LnvUiNode_ *n, uint32_t *out_ids, uint32_t max);
    LnvResult (*row_info)(const LnvUi *ui, const struct LnvUiNode_ *n, uint32_t id, LnvSemanticInfo *io_info);
    LnvResult (*row_action)(LnvUi *ui, LnvNode node, uint32_t id, uint32_t action, const LnvValue *arg);
    /* `part`: what the class says, or 0. Returns that if it is in view, else the row that has the focus, or 0. */
    uint32_t (*row_focused)(const LnvUi *ui, LnvNode node, uint32_t part);
    uint32_t (*row_at)(const LnvUi *ui, const struct LnvUiNode_ *n, LnvVec2 local);    /* 0: none */
} LnvUiAreaHooks_;

struct LnvUiTextCache_;

/* What LnvUiClassHooks_.text_layout says about its layout. */
typedef struct LnvUiDrawnText_ {
    const char *text;
    size_t len;
    /* lnv_w_text_shift_rects_, if the lines are not drawn where the layout has them */
    void (*shift_rects)(const struct LnvUiTextCache_ *tc, float width, LnvRect *rects, uint32_t count);
    const struct LnvUiTextCache_ *tc;
} LnvUiDrawnText_;

typedef struct LnvUiClassHooks_ {
    bool clips_children;         /* children are drawn and hit inside the border box only */
    /* The part of the box that children are drawn and hit in, node-local; false: all of it. */
    bool (*child_area)(const LnvUi *ui, const struct LnvUiNode_ *n, LnvRect *out_area);
    /* Drawn over the children, inside the clip of the box. */
    void (*post_draw)(LnvUi *ui, const struct LnvUiNode_ *n, LnvCanvas *canvas, LnvRect bounds);
    /* The cursor over the widget's own parts; LNV_CURSOR_DEFAULT: use the `cursor` property. */
    LnvSystemCursor (*cursor)(const LnvUi *ui, const struct LnvUiNode_ *n);
    /* Both or neither: a widget that ui_scroll.c can move. */
    void (*scroll_range)(const LnvUi *ui, const struct LnvUiNode_ *n, LnvUiScrollRange_ *io_range);
    /* Move the content by delta[0] along x and delta[1] along y now and raise onScroll. Call lnv_uiscroll_moved_ before the
     * handlers run. */
    void (*scroll_by)(LnvUi *ui, LnvNode node, const double *delta);
    /* A motion for the row that the widget was asked to show (`wants_goal`) has come to its end. */
    void (*scroll_arrived)(LnvUi *ui, LnvNode node);
    /* Needs the two above. ui_scrollbar.c draws the bars over everything else and handles the pointer on them. */
    void (*scroll_bars)(const LnvUi *ui, const struct LnvUiNode_ *n, LnvUiScrollBars_ *out);
    /* The layout that is drawn at the origin of the content rectangle, and its text; NULL: accessibility takes the whole
     * box for the place of any part of the text. `out` is all zero before. */
    const LnvTextLayout *(*text_layout)(const LnvUi *ui, const struct LnvUiNode_ *n, LnvUiDrawnText_ *out);
    /* The user has typed something that the `text` property does not have yet. */
    bool (*text_pending)(const LnvUi *ui, const struct LnvUiNode_ *n);
    /* Whether a String property of the widget takes this text, for those that ask before they set it (a binding of a
     * layout); NULL: any text. property_changed refuses the same ones. */
    bool (*text_ok)(const LnvUi *ui, const struct LnvUiNode_ *n, LnvPropId prop, const char *text, size_t len);
    /* The widget has something that Escape takes back, so the popup that it is in stays open this time. The focused widget is
     * asked first, then those around it, up to the root of the popup. Only read here: after `true` the key is sent to the
     * focused widget and up from there like any other, and the widget that has said so deals with it in its `event`. */
    bool (*wants_escape)(const LnvUi *ui, const struct LnvUiNode_ *n);
    const LnvUiAreaHooks_ *area; /* NULL: not a ScrollArea */
    /* What text_pending asks about is final now, as if the user had left the widget. `over`: a drag has taken something out of it or put
     * it back; else one starts there. Runs handlers. */
    void (*text_commit)(LnvUi *ui, LnvNode node, bool over);
    /* What belongs to `draw` but has another place in the order: first with `over` false, below the children and in their clip, so that
     * the rows fade with what is on them; then with `over` true, above the children and outside of it, for the border. Not called for
     * a class with a `draw` of its own, which replaces all of it. */
    void (*draw_more)(const LnvUi *ui, const struct LnvUiNode_ *n, LnvCanvas *canvas, LnvRect bounds, bool over);
    /* The node has been destroyed, but is still drawn for as long as its exit takes (RFC-0046 §4.1). True: `fini` comes when
     * that is over, and until then nothing but what draws is called, which finds all it needs in the node and its state. So
     * whatever else the widget has in the UI (popups, listeners) ends here, and nothing of the application may be asked again.
     * False or NULL: `fini` is called right away and the widget draws no more, only its box and its children are seen. */
    bool (*leave)(const LnvWidgetSelf *self);
} LnvUiClassHooks_;

/* A widget whose children are seen in perspective (TiltView). */
typedef struct LnvUiProject_ {
    /* What leads from the children to the widget: (x, y, 1) to (x w, y w, w). False: they lie flat. */
    bool (*matrix)(const LnvUi *ui, const struct LnvUiNode_ *n, LnvMat3 *out);
    /* Pushes the one layer that they are drawn in. False: nothing has been pushed. */
    bool (*push)(LnvUi *ui, LnvCanvas *canvas, const struct LnvUiNode_ *n);
} LnvUiProject_;

/* Draws what is behind the content of a widget in place of `backdropFilter`, in the clip of its box. True: that has the `background` in it. */
typedef bool (*LnvUiGroundFn_)(LnvUi *ui, LnvCanvas *canvas, const struct LnvUiNode_ *n, LnvRect box);

/* How dates are written; the strings are behind it, in the same block (ui_date_style.c). */
typedef struct LnvUiDateStyle_ {
    size_t bytes;                /* of the block */
    LnvDateStyle style;
} LnvUiDateStyle_;

typedef struct LnvUiListRange_ {
    uint32_t start;              /* inclusive */
    uint32_t end;                /* inclusive */
} LnvUiListRange_;

#define LNV_W_TREE_LEAD_ 6.0f    /* in front of the arrow of a node of the first level */
#define LNV_W_TREE_ARROW_ 20.0f  /* the arrow, also where there is none */

/* A node of a TreeView that is in view, or would be if the view were high enough: a row. A node that is open comes right before what
 * is below it. */
typedef struct LnvWtvRow_ {
    uint64_t node_id;
    uint32_t depth;
    uint32_t pos_in_set; /* 1-based index among siblings under the same parent */
    uint32_t set_size;   /* total sibling count under the same parent */
    bool has_children;
    bool expanded;
} LnvWtvRow_;

/* What a built-in control with rows tells ui_reorder.c, for dragging rows and dropping between them (RFC-0040 §5). In a
 * grid every tile is a row, in reading order. Only ui_reorder.c refers to the tables of the controls, by the class: a program
 * without dragging contains nothing of what is in them, and the names are lnv_uidrag_ for the check of that. */
typedef struct LnvUiRows_ {
    const LnvListModel *model;   /* NULL: there are no rows */
    uint32_t count;
    uint32_t across;             /* rows beside each other: the columns of a grid, else 1 */
    uint32_t mode;               /* selectionMode: 0 none, 1 single, 2 multiple */
    uint32_t focused;            /* or LNV_LIST_NO_INDEX */
    bool grid;
    bool horizontal;             /* scrolls sideways: the rows, or the lines of a grid, follow each other to the right */
    float gap;                   /* between two that follow each other, DIP */
    LnvRect area;                /* where rows are seen, in the control */
    bool ahead;                  /* the model has changed, and the control has the old numbers or is just taking in the new ones: do not
                                  * ask the model for a row, and give nobody these numbers */
    const struct LnvTreeModel *tree; /* a tree: `model` is NULL, and rows are found again by the ids of their nodes, which stay */
    const LnvWtvRow_ *nodes;     /* of a tree, `count` */
    float indent;                /* of a tree, for each level */
    float sticky_top;            /* bottom edge (node-local DIP) of a stuck header; 0 when none (RFC-0050 §3.7) */
} LnvUiRows_;

typedef struct LnvUiRowPart_ {   /* of the picture of a row: a node that is not in the tree and shows it */
    LnvNode node;
    LnvRect rect;                /* in the picture */
    uint64_t tag;                /* for the control that has made it */
    bool centred;                /* no higher than it wants to be, in the middle of `rect` */
} LnvUiRowPart_;

typedef struct LnvUiRowsHooks_ {
    void (*info)(const LnvUi *ui, const struct LnvUiNode_ *n, LnvUiRows_ *out);
    /* Appends LnvUiListRange_, in any order. The model may be asked. */
    LnvResult (*selected)(const LnvUi *ui, const struct LnvUiNode_ *n, LnvVec *out);
    bool (*is_selected)(const LnvUi *ui, const struct LnvUiNode_ *n, uint32_t row);
    /* The row at a point of the control, or the nearest one; `count` behind the last one. */
    uint32_t (*at)(const LnvUi *ui, const struct LnvUiNode_ *n, LnvVec2 point);
    /* The row that shows `node`, or LNV_LIST_NO_INDEX. */
    uint32_t (*of_node)(const LnvUi *ui, const struct LnvUiNode_ *n, LnvNode node);
    LnvRect (*rect)(const LnvUi *ui, const struct LnvUiNode_ *n, uint32_t row);
    void (*show)(LnvUi *ui, LnvNode list, uint32_t row);
    /* Appends the parts of a picture of `row` that is no wider than `width` if the row can be narrower, and tells its size.
     * Both run code of the application, with callback_depth raised by the caller. */
    LnvResult (*make)(LnvUi *ui, LnvNode list, uint32_t row, float width, LnvVec *out, LnvVec2 *out_size);
    void (*unmake)(LnvUi *ui, LnvNode list, const LnvUiRowPart_ *part);
    /* The rest can be NULL. At this point of `row` is a button of its own: pressing it does not begin a drag. */
    bool (*button)(const LnvUi *ui, const struct LnvUiNode_ *n, uint32_t row, LnvVec2 point);
    /* A tree reads its rows, if it knows that the model has others now, or (`again`) anyway. The model can do anything meanwhile. */
    void (*read)(LnvUi *ui, LnvNode list, bool again);
    /* What opens at this point when a drag rests there (RFC-0040 §4.3), not 0; 0: nothing. */
    uint64_t (*closed)(const LnvUi *ui, const struct LnvUiNode_ *n, LnvVec2 point);
    void (*open)(LnvUi *ui, LnvNode list, uint64_t what);
    /* The last two are for tabs, which are beside or above the pages that they show, and show themselves where they are dragged. */
    void (*moved)(LnvUi *ui, LnvNode list, uint32_t from, uint32_t to); /* a tab, and the next layout has not been yet */
    const LnvUiClassHooks_ *bar; /* what scrolls at its edges; NULL: these are no tabs */
} LnvUiRowsHooks_;

extern const LnvUiRowsHooks_ lnv_uidrag_rows_list_view_, lnv_uidrag_rows_table_view_, lnv_uidrag_rows_tree_view_,
    lnv_uidrag_rows_tab_view_;

/* Text for a text control, in one step of undo. */
typedef struct LnvUiEditPut_ {
    size_t lo, hi;               /* what it replaces (or, with `moves`, what is moved), in bytes */
    const char *text;
    size_t len;
    bool moves;                  /* moves [lo, hi) (`text`, `len` bytes) to post-delete offset `sel`: maxLength does not count */
    bool back;                   /* it had them until the last step, which was to take them out, and has them again now: as if neither of
                                  * the two had been. Also into a control that is read-only by now. lo == hi */
    size_t sel, sel_len;         /* moves: destination offset after removal and selected length; else all of `text` is selected */
} LnvUiEditPut_;

typedef bool (*LnvUiEventCb_)(const LnvWidgetSelf *self, LnvUiEvent *ev); /* LnvWidgetCallbacks.event */

/* What a text control tells ui_drag_text.c, for dragging selected text and dropping text into it (RFC-0040 §8.4). Offsets are
 * bytes. As with LnvUiRowsHooks_, only that file refers to the two tables. */
typedef struct LnvUiEditHooks_ {
    /* The length of the selection, and where it begins; 0: there is none, or an input method is composing in it. */
    size_t (*selected)(const LnvUi *ui, const struct LnvUiNode_ *n, size_t *out_lo);
    /* The highlight of these bytes that is in view, in the window. */
    LnvResult (*rects)(const LnvWidgetSelf *self, uint32_t sub, uint32_t lo, uint32_t hi, LnvRect *out, uint32_t max, uint32_t *out_total);
    /* The place between two characters that is nearest to `at`, and the caret there; no height: it is not to be seen. */
    size_t (*place)(LnvUi *ui, const struct LnvUiNode_ *n, LnvVec2 at, LnvRect *out_caret);
    /* Copies up to `len` bytes from `lo` on; how many there were. `out` NULL: only that. */
    size_t (*read)(const LnvUi *ui, const struct LnvUiNode_ *n, size_t lo, char *out, size_t len);
    /* As pasting does. Not LNV_OK: nothing has changed; with LnvUiEditPut_.back, only LNV_ERR_OUT_OF_MEMORY can be another one the next
     * time. Runs handlers. */
    LnvResult (*put)(LnvUi *ui, LnvNode node, const LnvUiEditPut_ *in);
    const LnvUiClassHooks_ *scroll; /* what scrolls at its edges while text is over it; NULL: as at any other time */
    bool single_line;            /* line breaks are left out */
} LnvUiEditHooks_;

extern const LnvUiEditHooks_ lnv_uidrag_edit_field_, lnv_uidrag_edit_area_;

/* widget_list_view.c: rows as ascending LnvUiListRange_ that do not touch. Puts them into that order. */
void lnv_w_list_ranges_sort_(LnvVec *ranges);
/* What INSERT, REMOVE or MOVE makes of them, if it fits the rows. true: some rows have gone. `tmp`: scratch. */
bool lnv_w_list_ranges_change_(LnvVec *ranges, LnvVec *tmp, const LnvListChange *c);
/* The number of a row after LNV_LIST_CHANGE_MOVE. */
uint32_t lnv_wlv_map_move_index_(uint32_t idx, uint32_t from, uint32_t cnt, uint32_t to);

/* Optional container-level semantic augmentation for direct realized children (e.g. TableView cells, KI-1075),
 * registered per class so unused widgets stay zero-linked. */
typedef struct LnvUiChildSemHooks_ {
    bool (*info)(const LnvUi *ui, const struct LnvUiNode_ *parent, LnvNode child, LnvSemanticInfo *io_info);
    LnvResult (*action)(LnvUi *ui, LnvNode parent, LnvNode child, uint32_t action, const LnvValue *arg);
} LnvUiChildSemHooks_;

typedef struct LnvUiClassEntry_ {
    LnvWidgetClassId id;
    uint32_t slot;
    char *name;
    uint32_t base_slot;          /* UINT32_MAX for Node */
    LnvWidgetClassId kind;       /* the built-in class that it is for the code of built-in ones: its own id, or that of the base that it
                                  * extends, directly or not, whose state is the first one in the node. See lnv_ui_kind_ */
    bool extends;                /* goes on where its base ends: LNV_WIDGET_CLASS_EXTENDS_BASE */
    uint8_t levels;              /* total inheritance depth including this class and Node */
    uint32_t own_cb;             /* LNV_UI_CB_(...) of the callbacks that it has filled in itself */
    LnvWidgetContent content;
    bool abstract_class;
    uint32_t states;
    uint32_t semantic_role;
    bool focusable;
    bool uses_builtin_strs;
    bool uses_date_style;        /* laid out again when lnv_ui_set_date_style is called */
    bool pinches;                /* a class of ours whose `event` takes a pinch */
    bool said_nameless;          /* debug builds have said once that a reader does not know what it is */
    LnvWidgetCallbacks resolved_cb;
    const LnvUiClassHooks_ *hooks;   /* NULL: none */
    /* The UI has other fonts, and the program can free those from before after the next lnv_ui_update; NULL: none. For a widget
     * that uses them while it is not measured: in another thread, or in a popup, which stays open when its anchor is collapsed
     * or taken out of the tree. Called for every node inside lnv_ui_set_fonts; it runs no handlers. */
    void (*fonts_changed)(LnvUi *ui, const struct LnvUiNode_ *n);
    /* What a finger can touch of the widget: the part that is nearest to `at` (local), and which drags the part follows. False:
     * the widget is only around other things. NULL: the whole box if the class has `event`, which follows no drag. */
    bool (*touch_part)(const LnvUi *ui, const struct LnvUiNode_ *n, LnvVec2 at, LnvUiTouchPart_ *out);
    const LnvUiProject_ *project;    /* NULL: the children lie flat in the widget */
    LnvUiGroundFn_ ground;           /* NULL: as every widget */
    const LnvUiChildSemHooks_ *child_sem; /* NULL: direct children need no parent-supplied grid/cell semantics */
    size_t state_size;           /* in the node: the states of what it extends and its own */
    size_t state_align;
    size_t own_state_at;         /* where its own begins */
    size_t own_state_size;       /* 0: it has none */
    void *user;                  /* LnvWidgetClassDesc.user */
    LnvUiEventType *own_events;  /* that it has declared, whoever was the first to do so */
    uint32_t own_event_count;
    LnvPropId *own_props;
    uint32_t own_prop_count;
    LnvPropId *attached_props;
    uint32_t attached_prop_count;
    struct LnvTheme *default_rules;  /* LnvWidgetClassDesc.default_rules: a theme with rules only; NULL: none */
    LnvUiClassPropDefault_ *prop_defaults;
    uint32_t prop_default_count;
    uint32_t prop_default_cap;
} LnvUiClassEntry_;

/* ==== Per-Node Compact Own Property Slot (LOCAL / BINDING only, RFC-0011 §4.3) =============== */

typedef struct LnvUiOwnPropSlot_ {
    LnvPropId prop_id;           /* sorted ascending in LnvUiNode_.own_props */
    uint8_t source;              /* LNV_SOURCE_LOCAL or LNV_SOURCE_BINDING */
    uint8_t pad_[3];
    uint32_t write_seq;          /* monotonic write sequence (later writer wins) */
    LnvUiStoredVal_ value;
} LnvUiOwnPropSlot_;

/* ==== Cached Resolved Style Set (Shared Immutable Entry Across Matching Nodes) =============== */

typedef struct LnvUiStylePropEntry_ {
    LnvPropId prop_id;           /* sorted ascending for binary search */
    uint32_t prop_slot;
    const LnvUiStoredVal_ *val;  /* borrowed from compiled theme; ZERO copy */
    LnvValueSource source;       /* STYLE_STATE, STYLE_CLASS, or STYLE_TYPE */
    int64_t transition_ns;
    LnvEasing transition_easing;
} LnvUiStylePropEntry_;

typedef struct LnvUiStyleSet_ {
    uint64_t key_hash;
    uint64_t theme_id;
    uint32_t registry_version;
    uint32_t class_slot;
    LnvStates states;
    uint32_t *class_str_ids;     /* sorted interned style class IDs */
    uint32_t class_str_count;
    LnvUiStylePropEntry_ *entries;
    uint32_t entry_count;
    uint32_t entry_cap;
    uint32_t ref_count;            /* number of live LnvUiNode_ pointing to this style set */
} LnvUiStyleSet_;

/* ==== Hot Fixed Caches on LnvUiNode_ (Layout & Inherited Typography, RFC-0011 §4.3) ========== */

#define LNV_UI_HOT_FLAG_ENABLED 0x01u
#define LNV_UI_HOT_FLAG_CLIP 0x02u
#define LNV_UI_HOT_FLAG_HIT_TEST 0x04u
#define LNV_UI_HOT_FLAG_MIRROR 0x08u
#define LNV_UI_HOT_FLAG_FILTER 0x10u     /* the lists that are in effect are not empty (ui_effects.c) */
#define LNV_UI_HOT_FLAG_SHADOW 0x20u
#define LNV_UI_HOT_FLAG_BACKDROP 0x40u
#define LNV_UI_HOT_FLAG_MOTION 0x80u     /* any motion property is non-default (ui_motion.c, RFC-0046) */

#define LNV_UI_STICKY_MODE_MASK_ 0x03u /* 0=none, 1=top, 2=bottom (RFC-0050) */
#define LNV_UI_STICKY_STUCK_     0x04u /* non-zero sticky shift currently applied (or stuck ListView header) */
#define LNV_UI_STICKY_IN_LIST_   0x08u /* tracked in ui->sticky_nodes */

typedef struct LnvUiHotLayout_ {
    LnvLength width;
    LnvLength height;
    LnvLength min_width;
    LnvLength min_height;
    LnvLength max_width;
    LnvLength max_height;
    LnvThickness margin;
    LnvThickness inset;          /* pre-summed max(0, padding) + max(0, borderThickness) */
    uint8_t h_align;
    uint8_t v_align;
    uint8_t visibility;
    uint8_t direction;           /* resolved LTR (1) / RTL (2) */
    uint8_t flags;               /* LNV_UI_HOT_FLAG_* */
    uint8_t sticky;              /* LNV_UI_STICKY_* (occupies former padding byte, zero size growth) */
    uint16_t text_ext;           /* retained LnvUiTextExt_ number; inherited (here because here is room) */
    int32_t z_index;             /* cached LNV_PROP_Z_INDEX for O(1) hit-test & draw */
} LnvUiHotLayout_;

#define LNV_UI_INHERIT_FLAG_BORDER_ 0x01u /* node has non-zero borderThickness; layout_cache.inset is scale-snapped */
#define LNV_UI_INHERIT_FLAG_MOVED_ 0x02u  /* translateX, translateY, rotate or scale has a value in some layer */
#define LNV_UI_INHERIT_FLAG_TARGET_ 0x04u /* a state machine knows it: it looks for another one when this one goes (here because here is room) */

typedef struct LnvUiHotInherited_ {
    LnvColor8 foreground;
    float font_size;
    uint32_t font_family_str;    /* retained interned ID in ui->strings (0 = "") */
    uint32_t lang_str;           /* retained interned ID in ui->strings (0 = "") */
    int16_t font_weight;
    uint8_t font_style;
    uint8_t flags_;              /* LNV_UI_INHERIT_FLAG_* (occupies former padding byte, zero size growth) */
} LnvUiHotInherited_;

#define LNV_UI_MOT_ACTIVE          0x01u /* node has an active motion entry in ui->motion */
#define LNV_UI_MOT_HAS_EXITS       0x02u /* node has destroyed/exiting children attached under it */
#define LNV_UI_MOT_IN_EXITS        0x04u /* node is the root of an exit in ui->motion */
#define LNV_UI_MOT_HIDDEN_BY_FLY   0x08u /* suppressed in place while a shared-element fly draws it on top */
#define LNV_UI_MOT_EXITING         0x10u /* destroyed node kept alive solely for exit drawing */
#define LNV_UI_MOT_EXIT_KEEP_STATE 0x20u /* destroyed-but-exiting built-in whose draw/state stays valid */
#define LNV_UI_MOT_WAS_VISIBLE     0x40u /* visible at end of previous update */
#define LNV_UI_MOT_REPARENTED      0x80u /* detached since previous update (origin for reparent move/fly) */
#define LNV_UI_MOT_WALKED          0x80u /* the same bit, inside end_layout when there are none of those left: has had its enter */

typedef struct LnvUiLayoutState_ {
    LnvConstraints last_constraints;
    LnvMeasureResult measured;
    uint8_t has_measured;
    uint8_t has_arranged; /* 0: not yet; else 1, and 2 as well if the start of the slot was on the right */
    uint8_t not_begun;           /* of the classes that the node has the states of, from its own down: `init` has not succeeded, so no
                                  * `fini` (here because here is room) */
    uint8_t motion_flags;        /* LNV_UI_MOT_* (ui_motion.c; occupies former padding byte, zero size growth) */
    LnvRect bounds;              /* parent-local border box (DIP, pixel-snapped) */
    LnvRect last_slot;           /* last slot_rect passed to arrange (for clean-subtree skip) */
} LnvUiLayoutState_;

/* ==== Node Record (Stored in LnvHandleTable, Target <= 320 B Fixed Footprint) ================ */

typedef struct LnvUiNode_ {
    LnvNode self_handle;
    LnvNode parent;
    LnvNode first_child;
    LnvNode last_child;
    LnvNode next_sibling;
    LnvNode prev_sibling;
    void *user;
    void *widget_state;          /* class->state_size bytes if > 0 */

    LnvWidgetClassId widget_id;
    uint32_t class_slot;
    uint32_t child_count;
    uint32_t name_str_id;        /* 0 = unnamed */
    LnvStates states;
    LnvStates styled_states;     /* states at last style evaluation (for transition detection) */
    uint32_t first_anim_slot;    /* head of intrusive animation slot list (LNV_UI_ANIM_SLOT_NONE = none) */
    uint16_t flags;              /* LNV_UI_NODE_FLAG_* */
    uint16_t dirty;              /* LNV_UI_DIRTY_* */
    uint16_t own_prop_count;     /* sparse local/binding array count */
    uint16_t own_prop_cap;
    uint16_t style_class_count;  /* sorted interned style class IDs */
    uint16_t style_class_cap;

    LnvUiOwnPropSlot_ *own_props;/* NULL until local/binding set on THIS node */
    LnvUiStyleSet_ *style_set;   /* refcounted handle into UI style-set cache (NULL until first style pass) */
    LnvTheme *theme;             /* retained subtree theme scope; NULL = inherit from parent/ui */
    uint32_t *style_classes;     /* NULL until lnv_node_add_class called; kept sorted ascending */
    LnvSubscription first_sub;   /* intrusive per-node event subscription list ({0} = none) */
    LnvSubscription first_bind;  /* intrusive per-node data-binding list ({0} = none) */

    LnvUiHotLayout_ layout_cache;
    LnvUiHotInherited_ inherit_cache;
    LnvUiLayoutState_ layout;
} LnvUiNode_;

/* ==== Animation Binding Slot (Reusable Pool Owns Animated Values, Zero Node Footprint) ======= */

/* The ends of an animation between two lists, with as many items on either side (ui_effects.c). The driver only
 * moves a number from 0 to 1. */
typedef struct LnvUiFxAnim_ {
    LnvUiStoredVal_ from, to;
} LnvUiFxAnim_;

/* An animation from or to a color outside of sRGB: `near8` is what is drawn at both ends where only sRGB can be. */
typedef struct LnvUiWideEnds_ {
    LnvColor at[2];
    LnvColor8 near8[2];
} LnvUiWideEnds_;

typedef struct LnvUiAnimSlot_ {
    bool active;                 /* currently ticking on LnvAnimDriver */
    bool holding;                /* finished with FILL_FORWARDS/BOTH; value retained until cancel/replace */
    bool over;                   /* has ended and shows nothing; only there for lnv_anim_play and lnv_anim_seek */
    bool has_val;                /* current_val holds a materialized animated value */
    bool auto_destroy;
    bool is_transition;          /* true for style transitions (never clobbers explicit lnv_node_animate) */
    LnvAnim anim;
    LnvNode node;
    LnvPropId prop_id;
    LnvValueType prop_type;
    LnvLengthUnit length_unit;   /* DP or PX when prop_type == LNV_VALUE_LENGTH */
    LnvAnimFillMode fill_mode;
    LnvUiStoredVal_ current_val; /* animated value lives here, NOT on LnvUiNode_ */
    LnvUiFxAnim_ *lists;         /* Shadows and Filters; current_val has its items from the start then */
    bool has_wide;
    LnvUiWideEnds_ wide;         /* if has_wide */
    LnvAnimCallbackFn user_on_complete;
    LnvAnimCallbackFn user_on_cancel;
    void *user_data;
    uint32_t next_node_slot;     /* intrusive singly-linked list of active/holding slots per node */
    uint8_t pending_op;          /* deferred read-only seek/finish/cancel/destroy op (KI-2066) */
    LnvAnimValue pending_av;     /* saved endpoint/sought value for pending_op */
} LnvUiAnimSlot_;

/* ==== Posted Task Entry ====================================================================== */

typedef struct LnvUiPostedTask_ {
    LnvUiTaskFn fn;
    void *user;
} LnvUiPostedTask_;

/* What a finger does (ui_touch.c, RFC-0025 §8); all 0 for a mouse or a pen. */
#define LNV_UI_TOUCH_SAMPLES 8u
#define LNV_UITOUCH_TOLD_ 0u        /* the controls hear of it as of any other pointer */
#define LNV_UITOUCH_WAITS_ 1u       /* it may be about to scroll: nobody has heard of POINTER_DOWN yet */
#define LNV_UITOUCH_PANS_ 2u        /* it moves the content of `pan` */
#define LNV_UITOUCH_SPENT_ 3u       /* it does nothing until it is lifted */
#define LNV_UITOUCH_BY_APP_ 1u
#define LNV_UITOUCH_BY_WIDGET_ 2u

typedef struct LnvUiTouchSample_ {
    int64_t time_ns;
    LnvVec2 at;
} LnvUiTouchSample_;

/* Where something was in the last moments, a finger or an input that a state machine follows; all 0 to begin with. */
typedef struct LnvUiSpeed_ {
    LnvUiTouchSample_ samples[LNV_UI_TOUCH_SAMPLES];
    uint32_t count;
} LnvUiSpeed_;

typedef struct LnvUiTouchTrack_ {
    uint8_t mode;               /* LNV_UITOUCH_* */
    uint8_t axis;               /* PANS: 0 x, 1 y, 2 both */
    uint8_t claimed;            /* a drag that nothing scrolls with: LNV_UITOUCH_BY_*, 0: nobody follows it */
    bool alone;                 /* no other finger has been down with it */
    bool caught;                /* the press has stopped content that was gliding, or what was pressed is gone: never a click */
    bool leaving;               /* the controls are hearing that it scrolls or pinches now: what they release is not theirs */
    LnvNode hit;                /* what it came down on */
    LnvNode pan;                /* PANS: what it scrolls; WAITS: what it has stopped */
    LnvNode dismissed;          /* WAITS: popup_dismiss_anchor for POINTER_DOWN */
    LnvVec2 shift;              /* from the finger to the small control beside it that is meant */
    float pressure;
    LnvUiSpeed_ speed;
} LnvUiTouchTrack_;

/* PINCH and ROTATE of two fingers, or of a touchpad. */
typedef struct LnvUiPinch_ {
    LnvNode target;             /* what both are on; id 0: there is none */
    LnvViewportId viewport;
    uint64_t ids[2];            /* the fingers */
    bool sure;                  /* somebody has asked for it: the fingers do nothing else */
    bool begun[2];              /* PINCH, ROTATE */
    bool refused[2];            /* PINCH, ROTATE already declined at BEGIN */
    uint32_t fingers;
    LnvVec2 center;
    float dist, angle;          /* between the fingers, when they were looked at last */
    float scale, turn;          /* since BEGIN */
} LnvUiPinch_;

typedef struct LnvUiPointerTrack_ {
    bool active;
    bool pressed;
    bool dragging;
    bool long_pressed;
    LnvViewportId viewport;
    uint64_t pointer_id;
    LnvPointerType pointer_type;
    LnvPointerButton button;
    uint32_t clicks;
    LnvKeyMods mods;
    LnvNode capture_node;
    LnvNode pressed_node;
    LnvVec2 down_pos;
    LnvVec2 last_pos;
    bool has_last_pos;
    bool held;                  /* captured by a widget or a handler since it is down */
    bool long_handled;          /* somebody has done something for the long press */
    int64_t down_time_ns;
    int64_t long_press_deadline_ns;
    LnvUiTouchTrack_ touch;
} LnvUiPointerTrack_;

/* What the rest of the UI asks of ui_drag.c. LnvUi has it only after lnv_ui_enable_drag_drop: a program that never calls
 * that is linked without ui_drag.c (RFC-0040 §12), so nothing else may call it directly. */
typedef struct LnvUiDragHooks_ {
    /* true: the event belongs to the drag, the controls do not get it. */
    bool (*event)(LnvUi *ui, LnvViewportId viewport, const LnvEvent *ev);
    /* `tr` has been pressed on `tr->pressed_node`, and nobody has heard of it yet. */
    void (*pressed)(LnvUi *ui, const LnvUiPointerTrack_ *tr);
    /* The pressed pointer wants to drag: raise onDragPrepare. true: there is nothing left to do for this press. */
    bool (*prepare)(LnvUi *ui, LnvUiPointerTrack_ *tr, int64_t now_ns);
    void (*step)(LnvUi *ui);                             /* after the events of an update, before styles and layout */
    void (*updated)(LnvUi *ui);                          /* the update is over; may destroy nodes */
    bool (*needs_frame)(const LnvUi *ui, int64_t *io_deadline_ns);
    void (*node_leaving)(LnvUi *ui, LnvNode node);       /* it is about to be destroyed; may destroy it, or others */
    void (*draw)(LnvUi *ui, LnvViewportId viewport, LnvCanvas *canvas);
    void (*destroy)(LnvUi *ui);
    /* Of LnvUiDragHead_.rows_of: whether it is one of those that are dragged. */
    bool (*has_row)(const LnvUi *ui, uint32_t row);
    /* `list` has taken in a change of its model, or NULL: it has another model now. Runs no handlers. */
    void (*rows_changed)(LnvUi *ui, LnvNode list, const LnvListChange *change);
    /* The nodes of a tree or the pages of a TabView are others now, or in other places; any other `parent`: nothing. Runs no handlers. */
    void (*nodes_changed)(LnvUi *ui, LnvNode parent);
    /* `list` is about to get another delegate. */
    void (*rows_unmake)(LnvUi *ui, LnvNode list);
    /* Moves rows of `list` as a drop would, with its handlers: the selected ones, or only `row` if that is not one of them;
     * LNV_LIST_NO_INDEX: the selected ones. `lines`: by lines of a grid. */
    LnvResult (*move_rows)(LnvUi *ui, LnvNode list, uint32_t row, int32_t steps, bool lines);
    bool (*key)(LnvUi *ui, const struct LnvUiNode_ *n, LnvKey key); /* Alt and this arrow; false: it is not for these rows */
    LnvVec2 (*tab_shift)(const LnvUi *ui, const struct LnvUiNode_ *n, uint32_t row); /* how far from its place a tab is drawn */
    /* `self` is about to get `ev` with its callback `event`; true: it does not get it. A press on the selection of a text control may
     * become a drag of that: the control does not hear of it before it is clear that nobody drags. Then `event` is called with the
     * press, as if it came only now. */
    bool (*text_event)(const LnvWidgetSelf *self, LnvUiEventCb_ event, LnvUiEvent *ev);
} LnvUiDragHooks_;

/* What the rest of the UI asks of widget_zoom_area.c. LnvUi has it only after lnv_scroll_area_set_zoom_content, as with
 * LnvUiDragHooks_: a program without content that can be zoomed is linked without all of that (RFC-0043 §18.1). */
struct LnvUiAreaState_;
struct LnvUiAreaSpan_;
typedef struct LnvUiZoomHooks_ {
    /* true: the event is one of those that move the content; the controls do not get it. */
    bool (*event)(LnvUi *ui, LnvViewportId viewport, const LnvEvent *ev);
    /* A button has been pressed over `hit`. true: to move the content, and nobody else hears of it. */
    bool (*press)(LnvUi *ui, LnvViewportId viewport, LnvNode hit, const LnvEvent *ev);
    /* What moves with `tr` if nobody up to there wants to drag something (LNV_ZOOM_LEFT_DRAG); id 0: nothing. */
    LnvNode (*waits)(const LnvUi *ui, const struct LnvUiPointerTrack_ *tr);
    /* `tr` has gone too far for a click. 0: nothing waits for that here. Else those below the pointer, up to what moves with it
     * (LNV_ZOOM_LEFT_DRAG), have been asked with LNV_UI_EVENT_DRAG_START and `da`; 1: one of them wants it, 2: the content moves now. */
    uint32_t (*drag)(LnvUi *ui, struct LnvUiPointerTrack_ *tr, const LnvEvent *ev, const LnvDragEventArgs *da);
    void (*step)(LnvUi *ui);                             /* after the motions of ui_scroll.c; runs handlers */
    void (*check)(LnvUi *ui);                            /* the styles are done: what is moved may be disabled by now */
    bool (*needs_frame)(const LnvUi *ui);
    LnvSystemCursor (*cursor)(const LnvUi *ui, LnvNode at, bool held); /* LNV_CURSOR_DEFAULT: that of `at` */
    bool (*pinches)(const LnvUi *ui, const struct LnvUiNode_ *n);      /* two fingers zoom it */
    /* For widget_scroll_area.c, of a node that has LnvUiAreaState_.zoom: */
    /* What the class has not handled. true: this is all that is done about it here, and event->handled says if others get it. */
    bool (*area_event)(LnvUi *ui, LnvNode node, LnvUiEvent *event);
    /* `io` is how far the content could go along axis `a` if it had the ends of a text: this makes other ones of them. `all`, `view`:
     * how large the content and the view are. */
    void (*ends)(const struct LnvUiAreaState_ *st, int a, double all, double view, struct LnvUiAreaSpan_ *io);
    void (*stop)(LnvUi *ui, LnvNode node);               /* a command scrolls: it stays as large as it is now */
    void (*fini)(LnvUi *ui, struct LnvUiAreaState_ *st);
    void (*destroy)(LnvUi *ui);
} LnvUiZoomHooks_;

typedef struct LnvUiZoomHead_ {
    const LnvUiZoomHooks_ *hooks;
} LnvUiZoomHead_;

typedef struct LnvUiDragHead_ {                          /* the part of LnvUiDrag_ that others may look at */
    const LnvUiDragHooks_ *hooks;
    bool has_pointer;                                    /* a drag has taken the pointer away from the controls */
    float source_opacity;                                /* of a node with LNV_STATE_DRAGGED */
    uint32_t taken;                                      /* how many pointers the drags have taken so far */
    uint32_t unheard;                                    /* while onDrop runs: see lnv_ui_drop_unheard_ */
    LnvNode rows_of;                                     /* a built-in list whose rows are dragged; id 0: none */
    uint32_t lift_row;                                   /* the one that `rows_of`, a TabView, shows where it is dragged, or
                                                          * LNV_LIST_NO_INDEX */
    struct LnvUiGuide_ *guide;                           /* a drag of ui_tab_drag.c, which `hooks` belong to meanwhile, or NULL */
} LnvUiDragHead_;

/* What the rest of the UI asks of ui_motion.c. LnvUi has it only after lnv_ui_enable_motion: a program that never
 * calls that is linked without ui_motion.c (RFC-0046 §9), so nothing else may call ui_motion.c directly. */
typedef struct LnvUiPopupEntry_ LnvUiPopupEntry_;

/* RFC-0047 row-motion flags shared between ListView/TreeView and ui_motion.c. */
#define LNV_MOT_OPEN_HORIZ   0x01u
#define LNV_MOT_OPEN_KEYS    0x02u
#define LNV_MOT_OPEN_RESET   0x04u

#define LNV_MOT_ROW_KEPT     0x01u /* after: same node stayed bound to this item (not pooled/created) */
#define LNV_MOT_ROW_NEW      0x02u /* after: newly inserted / expanded row */
#define LNV_MOT_ROW_MOVED    0x04u /* after: explicitly moved by MOVE change (draw above sibling rows) */
#define LNV_MOT_ROW_HAS_KIDS 0x08u /* TreeView exit: draw expand chevron */
#define LNV_MOT_ROW_EXPANDED 0x10u /* TreeView exit: chevron is expanded */
#define LNV_MOT_ROW_AFTER    0x80u /* row_put: post-layout row (else pre-change row) */
#define LNV_MOT_EXIT_RESET   0x01u /* row_exit: from RESET (cancel if key survives) */

typedef struct LnvUiMotRowExitInfo_ {
    float dx, y, h;     /* as drawn: how far it is moved to the side, where its top is, how high it is */
    float opacity;      /* current exit fade alpha (1.0 if fade not set) */
    uint8_t depth;
    uint8_t flags;      /* LNV_MOT_ROW_HAS_KIDS | LNV_MOT_ROW_EXPANDED */
} LnvUiMotRowExitInfo_;

typedef struct LnvUiMotionHooks_ {
    void (*destroy)(LnvUi *ui);
    void (*finish)(LnvUi *ui);
    bool (*needs_frame)(const LnvUi *ui, int64_t *io_deadline_ns);
    void (*begin_update)(LnvUi *ui);
    void (*on_arrange)(LnvUi *ui, struct LnvUiNode_ *n, LnvRect prev_bounds, bool was_arranged);
    void (*end_layout)(LnvUi *ui);
    void (*on_visibility)(LnvUi *ui, struct LnvUiNode_ *n, uint8_t old_vis, uint8_t new_vis);
    void (*on_side)(LnvUi *ui, struct LnvUiNode_ *n, bool shown); /* the same without a motion: a side of a card that turns over */
    bool (*on_node_destroy)(LnvUi *ui, LnvNode node, LnvNode old_parent, LnvViewportId vp,
                            LnvRect local_bounds, LnvRect win_bounds, bool was_visible);
    void (*on_node_reclaim)(LnvUi *ui, struct LnvUiNode_ *n);
    /* Around taking everything but the picture from the root of an exit. Before (`done` false): false if that has been done already.
     * After: false if the exit has ended in the meantime, because a handler or `fini` has asked for that. */
    bool (*on_exit_strip)(LnvUi *ui, struct LnvUiNode_ *n, bool done);
    void (*on_node_detach)(LnvUi *ui, struct LnvUiNode_ *n, LnvNode old_parent, LnvViewportId old_vp, LnvRect win_bounds);
    void (*forget)(LnvUi *ui, LnvNode node); /* it is in its place at once */
    void (*on_popup_open)(LnvUi *ui, LnvNode content, LnvViewportId vp);
    void (*on_popup_close)(LnvUi *ui, const LnvUiPopupEntry_ *pe, struct LnvUiNode_ *cn);
    void (*on_viewport_destroy)(LnvUi *ui, LnvViewportId vp);
    bool (*draw_node)(LnvUi *ui, LnvCanvas *canvas, const struct LnvUiNode_ *n,
                      LnvRect *io_box, float *io_opacity, uint32_t *io_pushes);
    void (*draw_exiting_children)(LnvUi *ui, LnvCanvas *canvas, const struct LnvUiNode_ *parent);
    void (*draw_viewport_exits)(LnvUi *ui, LnvViewportId viewport, LnvCanvas *canvas, float vp_w, float vp_h);
    void (*draw_viewport_flies)(LnvUi *ui, LnvViewportId viewport, LnvCanvas *canvas);
    void (*on_viewport_drawn)(LnvUi *ui, LnvViewportId viewport);
    /* RFC-0047: virtualized row enter, exit, move, scroll shift, drop suppression, and drawn-rect queries. */
    bool (*rows_open)(LnvUi *ui, LnvNode list, LnvRect view, uint32_t flags);
    void (*row_put)(LnvUi *ui, LnvNode list, LnvNode row, uint64_t key, uint32_t index, uint32_t flags);
    bool (*row_exit)(LnvUi *ui, LnvNode list, LnvNode row, uint64_t key, uint32_t flags);
    void (*rows_end)(LnvUi *ui, LnvNode list, LnvRect view, uint32_t cols, float dx, float dy);
    void (*rows_mark)(LnvUi *ui, LnvNode list, uint32_t op, const void *a, uint32_t a_cnt, const void *b, uint32_t b_cnt);
    LnvRect (*drawn_rect)(const LnvUi *ui, const struct LnvUiNode_ *n, float *out_opacity);
    void (*draw_top_children)(LnvUi *ui, LnvCanvas *canvas, const struct LnvUiNode_ *parent);
    bool (*next_row_exit)(const LnvUi *ui, const struct LnvUiNode_ *parent, size_t *io_cursor,
                          LnvUiMotRowExitInfo_ *out);
    /* How it is drawn now, if it moves (LNV_UI_MOT_ACTIVE): in `io_box` instead of its bounds, with `out_around` around that. */
    void (*pose)(const LnvUi *ui, const struct LnvUiNode_ *n, LnvRect *io_box, LnvMat3 *out_around);
    /* The same for the children of `parent` that are leaving, one after the other; NULL: no more. In between, lnv_ui_get_node_ finds
     * what is in them, as while they are drawn, so nobody may stop before the end. */
    const struct LnvUiNode_ *(*next_exit)(LnvUi *ui, const struct LnvUiNode_ *parent, size_t *io_cursor, LnvRect *out_box, LnvMat3 *out_around);
} LnvUiMotionHooks_;

typedef struct LnvUiMotionHead_ {
    const LnvUiMotionHooks_ *hooks;
    bool draw_exiting;               /* true ONLY while drawing a destroyed-but-exiting subtree (lnv_ui_get_node_) */
    bool has_vp_exits;               /* true while any closed popup is exiting */
    bool has_flies;                  /* true while any shared-element fly is active */
    bool has_unanchored;             /* true while any motion awaits its first drawn frame */
    bool has_top_rows;               /* true while any MOVE row is drawn above sibling rows (RFC-0047) */
    bool allow_row_exit;             /* true ONLY inside ui_motion.c row_exit -> lnv_node_destroy */
    LnvNode draw_override_node;      /* live/destroyed exit root drawn via ui_motion.c */
    LnvNode draw_top_node;           /* single MOVE row currently being drawn in top pass */
    LnvRect draw_override_box;
} LnvUiMotionHead_;

/* State machines (ui_machine.c, RFC-0058). A value of theirs is a slot that hangs at the end of the animation slots of its node, with this
 * bit in its number, so that whoever looks for an animation stops there. */
#define LNV_UI_MACHINE_SLOT_ 0x80000000u

struct LnvUiMachineBridge_;          /* ui_machine_layout.h */
struct LnvUiInspectMachine_;

typedef struct LnvUiMachineHooks_ {
    void (*destroy)(LnvUi *ui);
    LnvResult (*step)(LnvUi *ui);
    bool (*needs_frame)(const LnvUi *ui, int64_t *io_deadline_ns);
    void (*finish)(LnvUi *ui);
    const LnvUiStoredVal_ *(*value)(const LnvUi *ui, uint32_t slot, LnvPropId prop); /* `slot`: the first of the node */
    void (*states)(LnvUi *ui, const struct LnvUiNode_ *n);                           /* n->states has changed */
    void (*node_gone)(LnvUi *ui, struct LnvUiNode_ *n);     /* it is being destroyed; what it shows stays until it has left */
    void (*node_release)(LnvUi *ui, struct LnvUiNode_ *n);  /* now nobody draws it any more */
    /* The style below a machine has changed and wants to go from what is shown to its new value. True: the machine sees to it. */
    bool (*restyle)(LnvUi *ui, struct LnvUiNode_ *n, const LnvUiPropEntry_ *pe, int64_t duration_ns, const LnvEasing *easing);
    bool (*inspect)(const LnvUi *ui, LnvNode node, uint32_t index, struct LnvUiInspectMachine_ *out);   /* ui_inspect_bridge.h */
} LnvUiMachineHooks_;

typedef struct LnvUiMachineHead_ {
    const LnvUiMachineHooks_ *hooks;
    const struct LnvUiMachineBridge_ *bridge;
    bool find;                       /* nodes have been added or named: targets that were not there may be now */
    bool gone;                       /* a node with LNV_UI_INHERIT_FLAG_TARGET_ has been destroyed */
} LnvUiMachineHead_;

typedef struct LnvUiQueuedEvent_ {
    LnvEvent ev;
    LnvViewportId viewport;
    uint32_t str_offset;
    uint32_t str_len;
    bool has_str;
    bool native_text_session;   /* true when enqueued via LnvApp/Platform native boundary (KI-182) */
    bool queued_vp_had_focus;   /* true when focused_node belonged to `viewport` at enqueue time */
    uint64_t ime_session_gen;   /* snapshot of LnvUi::ime_session_gen at enqueue time */
    LnvNode expected_focus;     /* snapshot of LnvUi::focused_node at enqueue time */
    LnvCommand menu_command;    /* APP_MENU_ACTIVATED from LnvApp: what the edit role falls back to */
} LnvUiQueuedEvent_;

typedef struct LnvUiTimerEntry_ {
    LnvNode node;
    int64_t deadline_ns;
    uint32_t id;                 /* of lnv_widget_set_timer; 0: lnv_widget_request_timer */
    bool defer;                  /* added or updated while firing timers: waits for the next frame (KI-1264) */
} LnvUiTimerEntry_;

typedef struct LnvUiPropChange_ {
    LnvNode node;
    LnvPropId prop_id;
    LnvUiStoredVal_ old_val;
} LnvUiPropChange_;

typedef struct LnvUiZChild_ {
    LnvNode node;
    int64_t z_key;               /* (int64_t)z_index * 2 + (stuck ? 1 : 0) (RFC-0050 §2.4) */
    uint32_t doc_order;
} LnvUiZChild_;

typedef struct LnvUiStickyEntry_ {
    LnvNode node;
    LnvNode scroll_view;         /* whose edge it is at now; {0}: it is where layout has put it */
    float base_y;                /* bounds.y without that */
    float by;                    /* for lnv_uisticky_place_ */
    bool here;
} LnvUiStickyEntry_;

typedef struct LnvUiPopupEntry_ {
    LnvNode content;
    LnvNode anchor;
    LnvViewportId viewport;
    LnvPopupPlacement placement;
    LnvVec2 offset;
    uint32_t flags;
    LnvNode prev_focus;
    LnvNode outer_focus;                /* pre-popup focus outside all popups at open time (KI-355) */
    LnvVec2 open_pointer_pos;
    bool has_open_pointer_pos;
    bool center_in_viewport;
    float last_layout_scale;
    LnvRect anchor_at;                  /* where the anchor was seen in the last layout */
} LnvUiPopupEntry_;

typedef struct LnvUiCanvasDrawEntry_ {
    LnvNode node;
    LnvUiCanvasDrawFn fn;
    void *user;
} LnvUiCanvasDrawEntry_;

typedef struct LnvUiSemEv_ {
    LnvSemanticEventKind kind;
    LnvViewportId viewport;
    LnvSemanticId id;
    LnvSemanticId parent_id;
    uint32_t old_states;
    uint32_t new_states;
    LnvLiveRegion live_region;
    uint32_t str_offset; /* offset in sem_str_buf; UINT32_MAX = NULL */
    uint32_t str_len;
} LnvUiSemEv_;

typedef struct LnvUiViewport_ {
    bool active;
    LnvViewportId id;
    LnvNode root;
    LnvUiViewportMetrics metrics;
    float last_nonzero_w;
    float last_nonzero_h;
    bool has_effective_pos;
    float last_pos_x;           /* RFC-0026 virtual desktop X (reported solely by LnvApp) */
    float last_pos_y;           /* RFC-0026 virtual desktop Y (reported solely by LnvApp) */
    float units;                /* of the desktop in a DIP; 0: nobody knows, or the window is not to be seen */
    float last_layout_scale;
    uint32_t dirty;
    LnvNode last_focused;
    uint64_t host_win_id;
    bool has_host_win;
    bool ime_active;
    bool ime_wanted;
    bool window_focused;
    LnvNode ime_node;
    LnvRect ime_caret_local;
} LnvUiViewport_;

typedef struct LnvUiViewportStaged_ {
    bool active;
    LnvViewportId id;
    LnvNode root;
    LnvUiViewportMetrics metrics;
    LnvRect hint_rect;
    uint64_t host_win_id;
    bool has_host_win;
    uint32_t commit_slot;        /* pre-assigned viewports[] slot verified during pre-commit (KI-403) */
} LnvUiViewportStaged_;

typedef struct LnvUiViewportDetached_ {
    LnvViewportId id;
    LnvNode root;
    uint64_t host_win_id;
    bool has_host_win;
    bool was_active;
    bool was_ime;
    bool focus_was_in_vp;
    bool hovered_was_in_vp;
} LnvUiViewportDetached_;

/* ==== What the core asks single built-in widgets ============================================= */

/* A widget sets its table when it is registered, and the core calls nothing of it in any other way: so a program without the widget does not
 * have its code (KI-2278, `ui.unused_widgets`). NULL until then, and then there is no node of its class. */
typedef struct LnvUiTextEditHooks_ { /* TextField, TextArea */
    void (*replace)(LnvUi *ui, LnvNode node, const LnvEvent *ev);   /* LNV_EVENT_TEXT_REPLACE */
    void (*resync_ime)(LnvUi *ui, LnvNode node);
} LnvUiTextEditHooks_;

typedef struct LnvUiListHooks_ {     /* ListView */
    void (*flush_models)(LnvUi *ui);
    /* Takes in what the models have told, and nothing else, until no list is behind; gives up if one never is up to date. */
    void (*catch_up)(LnvUi *ui);
    bool (*needs_frame)(const LnvUi *ui);
    bool (*row_info)(const LnvUi *ui, const LnvUiNode_ *list, LnvNode row, LnvSemanticInfo *io_info);
    LnvResult (*row_action)(LnvUi *ui, LnvNode list, LnvNode row, uint32_t action, const LnvValue *arg);
} LnvUiListHooks_;

typedef struct LnvUiTabHooks_ {      /* TabView */
    void (*child_removed)(LnvUi *ui, LnvUiNode_ *tab_node, uint32_t removed_index, LnvNode removed_page);
    void (*child_inserted)(LnvUi *ui, LnvNode tab_view, LnvNode child);
    /* `page`, a child of the TabView, goes in front of the child `before`, or to the end. The page in view stays in view, and nothing in
     * it hears of this. Only when all pages are in their places does selectedIndex follow, once. */
    LnvResult (*move_page)(LnvUi *ui, LnvNode tab_view, LnvNode page, LnvNode before);
    LnvResult (*set_value)(LnvUi *ui, LnvNode tab_node, const LnvValue *arg);   /* LNV_SEM_ACTION_SET_VALUE */
} LnvUiTabHooks_;

typedef struct LnvUiBarHooks_ {      /* ToolBar, StatusBar */
    bool (*tooltip)(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 win_pt, uint64_t *out_sub_key, const char **out_text, LnvRect *out_anchor_rect);
    bool (*has_focus_stop)(const LnvUi *ui, const LnvUiNode_ *n);               /* ToolBar */
} LnvUiBarHooks_;

typedef struct LnvUiMenuBarHooks_ {  /* MenuBar */
    void (*window_blurred)(LnvUi *ui, LnvViewportId viewport);
    void (*key_consumed)(LnvUi *ui, LnvKeyMods mods);
} LnvUiMenuBarHooks_;

typedef struct LnvUiKindHooks_ {
    const LnvUiTextEditHooks_ *text_field, *text_area;
    const LnvUiListHooks_ *list_view;
    const LnvUiTabHooks_ *tab_view;
    const LnvUiBarHooks_ *tool_bar, *status_bar;
    const LnvUiMenuBarHooks_ *menu_bar;
    void (*split_flush_resize)(LnvUi *ui);                                      /* SplitView */
} LnvUiKindHooks_;

/* ==== LnvUi Object =========================================================================== */

struct LnvUi {
    struct LnvUi *self_mut;      /* points to self; avoids const-cast in widget hit_test callback */
    LnvContext *ctx;
    const LnvAllocator *alloc;
    LnvRender2D *render2d;
    LnvTextEngine *text;
    LnvFontCollection *fonts;    /* retained; NULL = system fonts (RFC-0011 §2) */
    uint32_t fonts_version;      /* bumped on lnv_ui_set_fonts to invalidate text caches */
    LnvTheme *theme;
    LnvUiHostServices host;
    bool has_host;

    uint32_t handle_salt;        /* 24-bit non-zero per-UI salt from lnv_context_next_id */
    LnvHandleTable nodes;        /* payload: LnvUiNode_, tag: LNV_HANDLE_TAG_UI_NODE */
    LnvNode root;

    LnvUiStrPool_ strings;
    LnvUiTextExtTable_ text_exts;
    uint32_t text_layouts_for_test; /* made by lnv_w_text_cache_measure_ */

    /* Registries */
    LnvVec classes;              /* LnvUiClassEntry_ * (individually allocated so pointers stay stable across growth) */
    LnvVec props;                /* LnvUiPropEntry_ * (individually allocated so pointers stay stable across growth) */
    LnvVec inheritable_props;    /* uint32_t prop_slots with LNV_PROP_INHERITS */
    LnvVec events;               /* LnvUiEventEntry_ */
    uint32_t builtin_prop_slots[LNV_UI_BUILTIN_PROP_TABLE_SIZE]; /* O(1) lookup for built-in prop IDs */
    uint32_t next_custom_widget_id;
    uint32_t next_custom_prop_id;
    uint32_t next_custom_event_id;
    uint32_t custom_widget_count;
    uint32_t registry_version;   /* bumped on widget/property registration; invalidates compiled themes */
    uint32_t default_rules;      /* of all classes together (LnvUiClassEntry_.default_rules) */
    uint32_t write_seq;          /* monotonic sequence for local vs binding precedence */

    /* Pointer-stable compiled themes, resolved style-set cache & reusable scratch */
    LnvVec compiled_themes;      /* LnvUiCompiledTheme_ * (pointer-stable) */
    LnvVec style_sets;           /* LnvUiStyleSet_ * (pointer-stable) */
    uint32_t *style_set_buckets; /* open-addressing hash index (0 = empty, else idx + 1) */
    uint32_t style_set_bucket_cap;
    LnvVec style_scratch;        /* LnvUiStyleAccum_ (only used on style-set cache miss) */
    LnvVec style_diff_scratch;   /* LnvUiStyleDiff_ (reused across style swaps, 0 allocs) */
    LnvVec style_diff_lists;     /* room for the lists that a diff has to keep, in units of LnvFilterOp */
    uint32_t subtree_theme_node_count; /* live nodes with non-NULL n->theme */
    bool style_gc_needed;        /* set on theme/subtree-theme/registry changes or stale set unref */

    /* Frame & dirty state */
    LnvUiFrameInfo frame;
    bool has_frame;
    bool less_motion;         /* what the animation driver said in the last lnv_ui_update */
    bool in_update;
    bool in_draw;
    uint32_t read_only_depth;    /* lnv_ui_begin_read_only_ */
    struct LnvUiLate_ *late;     /* what lnv_ui_update has to do (ui_late.h); the newest is the first */
    struct LnvUiLate_ *late_now; /* what it is doing, in the order in which it came */
    float font_scale;            /* lnv_ui_set_font_scale; the font_size of every inherit_cache has it */
    bool reduced_transparency;   /* lnv_ui_set_reduced_transparency */
    bool window_ground;          /* lnv_ui_set_window_ground */
    bool has_wide;               /* there has been a COLOR_WIDE: a Text looks whether its color is one */
    uint8_t mirror_depth;        /* this many MirrorViews are drawing what they show */
    struct LnvUiMirrorViewState_ *mirrors; /* all of them (widget_mirror_view.c) */
    void (*mirrors_check)(LnvUi *ui);      /* after a layout, if there has been one */
    LnvNode mirror_shows;        /* the source of the MirrorView that is being drawn, the innermost one */
    const struct LnvUiPrepareHooks_ *prepare; /* NULL: no class can have `prepare`, and the program is without ui_prepare.c */
    LnvVec prepared;             /* LnvUiPrepared_: the nodes whose class has `prepare` (ui_prepare.c) */
    LnvUiLate_ prepare_late;     /* some have not been in view for a while */
    LnvNode draw_plain;          /* lnv_uidraw_node_rec_ draws this one at (0, 0), without its transform, opacity and motion */
    uint8_t fx_logged;           /* LNV_UIFX_LOGGED_*: said once per UI (ui_effects.c) */
    bool clip_logged;            /* said once per UI: no layer is left for a clip (lnv_uidraw_push_clip_) */
    bool style_cycle_logged;     /* said once per UI: the styles do not settle (lnv_ui_update_styles_) */
    bool reorder_logged;         /* said once per UI: canReorder without drag and drop (lnv_uiev_can_reorder_) */
    /* Re-entrancy rules (RFC-0011 §2; T5-QA-01). User and widget code may call back into the UI and destroy
       nodes, cancel bindings, or grow internal arrays. Therefore:
       1. Every call into user or widget code runs with callback_depth raised. While it is > 0, lnv_node_destroy
          only marks the subtree DESTROYING and queues it in deferred_destroys; memory stays where it is.
       2. After such a call (or after calling a public API that may run one), raw pointers are not trusted:
          look the object up again by handle (lnv_ui_get_node_, lnv_uibind_get_, anim slot index) and stop
          if it is gone. Code that cannot re-check every pointer it holds raises callback_depth around the
          whole region instead, then looks its objects up again once at the end.
       3. lnv_ui_flush_deferred_destroys_ only runs where no caller can hold raw pointers: at the end of public
          functions and in the top-level loops of lnv_ui_update and event dispatch, never in internal helpers.
       4. A public function of a widget, and what a model calls in it, is enclosed in lnv_ui_begin_call_ and
          lnv_ui_end_call_ if it uses the state of the widget after something that may run code of the application.
          That is more than delegates, models and events: hiding a row sets a property, and the row may be a widget of
          the application. The state then stays until the end, but not what it points to, as the application can call
          functions of the same widget: arrays are taken out of the state before they are given up, and looked up
          again after such a call. */
    uint32_t callback_depth;     /* LNV_UI_ASKING_ and more: also in a callback that a screen reader asks something */
    uint32_t no_destroy_depth;   /* host callbacks that may update/draw the UI (e.g. LnvUiDragHost.start) but not destroy it */
    uint32_t tree_dirty;         /* union of dirty flags across tree */

    /* Layout pass state & reusable scratch buffers (zero steady-state allocs) */
    uint32_t in_layout_depth;
    uint8_t layout_phase;        /* 0 = none, 1 = measure, 2 = arrange */
    LnvNode layout_active_node;
    LnvVec2 layout_parent_origin;/* viewport origin of active arrange parent */
    uint32_t layout_arrange;     /* which call of an `arrange` callback runs, counted; 0: none */
    uint32_t layout_arranges;    /* how many there have been */
    LnvVec layout_shared_groups; /* LnvUiSharedTrackGroup_ (Grid shared_group sync) */
    LnvVec layout_flex_scratch;  /* monotonic LnvUiFlexItem_ scratch stack (mark/rewind) */
    LnvVec layout_grid_tracks;   /* monotonic LnvUiGridTrackCalc_ scratch stack (mark/rewind) */
    LnvVec layout_grid_cells;    /* monotonic LnvUiGridCell_ scratch stack (mark/rewind) */
    LnvResult layout_error;      /* sticky error (e.g. OOM) propagated out of lnv_uilay_run_ */
    LnvResult prop_refused;      /* set by property_changed of a widget that cannot take the value: lnv_node_set and
                                    lnv_node_clear undo it; the styles tell it once more if there was no memory */
    LnvResult style_refused;     /* LNV_ERR_OUT_OF_MEMORY of such a widget in this round of the styles */
    bool layout_shared_grew;     /* set during pass 1 if any shared track group increased */
    bool layout_shared_dirty;    /* set when a Grid with shared_group tracks was dirtied */
    float layout_last_scale;     /* last content_scale used for main viewport layout measure cache */
    LnvViewportId layout_active_viewport;
    LnvNode layout_active_root;
    float layout_active_scale;   /* content_scale of the viewport currently being measured/arranged */
    LnvViewportId draw_active_viewport;
    LnvNode draw_active_root;
    float draw_active_scale;     /* content_scale of the viewport currently being drawn */

    /* Secondary viewports (RFC-0023 §2.7.1) */
    LnvUiViewport_ viewports[LNV_UI_MAX_VIEWPORTS];
    LnvNode pending_vp_roots[LNV_UI_MAX_VIEWPORTS * 2u];
    LnvViewportId pending_vp_ids[LNV_UI_MAX_VIEWPORTS * 2u];
    uint32_t viewport_count;
    uint32_t pending_vp_count;
    uint64_t next_viewport_id;
    LnvViewportId active_viewport;
    LnvNode main_last_focused;
    bool main_ime_active;
    bool main_ime_wanted;
    bool main_window_focused;
    LnvVec2 main_pos;            /* as LnvUiViewport_.last_pos_x and so on */
    float main_units;
    /* The user closes another window. DockSpace sets this with its first panel, so that a program without one is linked without it. */
    void (*close_window)(LnvUi *ui, LnvViewportId viewport);
    LnvNode main_ime_node;
    LnvRect main_ime_caret_local;
    LnvRect ime_caret_told;      /* the last one that a window was told */
    uint64_t ime_session_gen;    /* bumped on focus/viewport/IME-close transitions (KI-182) */
    uint64_t focus_edit_version; /* bumped on focus/text-edit-target changes (RFC-0026 §7.1) */
    uint32_t menu_bar_seq;       /* bumped when a MenuBar is created or rebound: LnvApp looks at it then */
    bool ui_destroying;
    LnvViewportId in_event_viewport;
    bool has_in_event_viewport;

    /* Deferred destroys during re-entrant callbacks */
    LnvVec deferred_destroys;    /* LnvNode */
    bool deferred_overflow;      /* a deferred destroy could not be queued (OOM): the flush scans for it */
    LnvVec old_themes;           /* LnvTheme *: taken away in a callback, released by the flush */
    LnvVec widget_node_scratch;  /* monotonic LnvNode scratch stack for widgets (e.g. RadioButton groups) */

    /* Thread-safe posted tasks (lnv_ui_post) */
    LnvMutex post_mutex;
    LnvAtomicU32 post_count;     /* lock-free mirror of post_queue.count for lnv_ui_needs_frame */
    LnvVec post_queue;           /* LnvUiPostedTask_ */
    LnvVec post_drain;           /* owner-thread scratch buffer reused across updates */

    /* Animation driver & reusable binding slots */
    LnvAnimDriver *anim_driver;
    LnvVec anim_slots;           /* LnvUiAnimSlot_ */
    LnvUiLate_ anim_late;        /* handles were destroyed where the UI only reads */
    uint32_t active_anim_count;

    /* Scrolling on its way (ui_scroll.c) */
    LnvVec scroll_motions;       /* LnvUiScrollMotion_ */
    LnvNode scroll_mover;        /* the widget that the step is moving, until it has moved */
    uint32_t scroll_write_depth; /* > 0: scrollOffset is written by the widget itself */
    bool scroll_in_step;
    LnvVec bar_fades;            /* LnvUiBarFade_ */
    LnvUiBarDrag_ bar_drag;
    LnvNode bar_hover;           /* the widget with the pointer on one of its scrollbars */
    int bar_hover_axis;

    /* Events, subscriptions, commands, timers, focus & gestures (RFC-0011 §7) */
    LnvHandleTable subs;         /* payload: LnvUiSubEntry_, tag: LNV_HANDLE_TAG_UI_SUBSCRIPTION */
    LnvHandleTable commands;     /* payload: LnvUiCmdEntry_, tag: LNV_HANDLE_TAG_UI_COMMAND */
    uint64_t *cmd_name_buckets;  /* lazy command-name hash buckets (raw handle heads; NULL until first command, KI-352) */
    uint32_t cmd_name_bucket_cap;
    uint32_t cmd_live_count;
    LnvVec ev_queue;             /* LnvUiQueuedEvent_ */
    LnvVec ev_drain;             /* LnvUiQueuedEvent_ (reused) */
    LnvVec ev_critical;          /* LnvUiQueuedEvent_ (UP/CANCEL preserved on queue overflow) */
    LnvVec ev_str_buf;           /* char (copied UTF-8 strings for ev_queue) */
    LnvVec ev_str_drain;         /* char (reused for ev_drain) */
    uint64_t ev_dropped_count;
    bool ev_overflow_warned;
    LnvVec ev_dispatch_scratch;  /* monotonic LnvSubscription snapshot stack (zero steady-state allocs) */
    LnvVec ev_zorder_scratch;    /* monotonic LnvUiZChild_ scratch stack shared by hit-test & draw */
    LnvVec ev_focus_scratch;     /* reusable LnvUiFocusCand_ scratch */
    LnvVec ev_prop_changes;      /* LnvUiPropChange_ deferred until after layout in lnv_ui_update */
    LnvVec ev_prop_drain;        /* reused drain buffer for re-entrancy-safe PROPERTY_CHANGED flush */
    uint32_t *ev_prop_buckets;   /* open-addressing hash index into ev_prop_changes (0 = empty, else idx + 1) */
    uint32_t ev_prop_bucket_cap;
    bool ev_prop_lost;           /* no memory for a PROPERTY_CHANGED: the next update says so */
    LnvResult ev_dispatch_error; /* sticky OOM error during handler snapshot */
    LnvVec timers;               /* LnvUiTimerEntry_ */
    bool firing_timers;          /* true inside lnv_uiev_fire_timers_ timer pass (KI-1264) */
    LnvNode focused_node;
    LnvNode hovered_node;
    LnvSystemCursor active_cursor;
    bool has_active_cursor;
    /* What was under the pointer when the cursor was decided last, and what that is good for: this place of the pointer. */
    bool cursor_stale;           /* something can have moved since: to be looked for again */
    LnvNode cursor_at;           /* what was found */
    LnvVec2 last_pointer_pos;
    bool has_last_pointer_pos;
    LnvViewportId last_pointer_viewport;
    bool pointer_inside;         /* a mouse or a pen is in that window, even if hovered_node is none: a popup that was there has been closed,
                                  * or there was nothing. Not after the window has lost the focus, or a drag was cancelled */
    LnvUiPointerTrack_ pointers[LNV_UI_MAX_ACTIVE_POINTERS];
    LnvUiPinch_ pinch[2];        /* of the touch screen, of a touchpad */
    LnvUiDragHead_ *drag;        /* NULL: lnv_ui_enable_drag_drop has not been called */
    LnvUiZoomHead_ *zoom;        /* NULL: lnv_scroll_area_set_zoom_content has not been called */
    LnvUiMotionHead_ *motion;    /* NULL: lnv_ui_enable_motion has not been called (RFC-0046) */
    LnvUiMachineHead_ *machines; /* NULL: neither lnv_layout_enable_machines nor lnv_node_set_machine has been called (RFC-0058) */
    bool motion_props_used;      /* any non-default motion property was observed on this UI */
    bool motion_logged;          /* said once per UI: motion property used without lnv_ui_enable_motion */

    /* Data bindings (RFC-0011 §9) */
    LnvHandleTable bindings;     /* payload: LnvUiBindEntry_, tag: LNV_HANDLE_TAG_UI_BINDING_ */
    LnvVec dirty_bindings;       /* LnvSubscription */
    bool bind_overflow;          /* a dirty binding could not be queued (OOM): the next flush pulls all */
    bool bind_flushing;          /* lnv_uibind_flush_ runs, which must not begin again in a handler */
    uint32_t bind_retry_count;   /* two-way bindings waiting to retry an OOM write-back (KI-2165) */
    uint32_t bind_retry_gen;     /* monotonic flush generation so a retry runs at most once per update */
    LnvNode binding_apply_node; /* property a binding is writing right now; only its own echo is not written back */
    LnvPropId binding_apply_prop;
    LnvNode bind_init_node;      /* property whose new binding is doing its initial pull before replacing the old one */
    LnvPropId bind_init_prop;
    bool bind_init_cancelled;    /* lnv_node_clear ran for bind_init_(node,prop) during initial pull */

    /* Same-surface overlay popups (RFC-0011 §10) */
    LnvVec popups;               /* LnvUiPopupEntry_ (open order, bottom -> top) */
    LnvNode popup_dismiss_anchor;/* anchor of light-dismiss popup closed during current POINTER_DOWN */

    /* Built-in hover Tooltip popup state (LNV_PROP_TOOL_TIP, T2-UI-02, RFC-0028 §3 sub-items) */
    LnvNode tooltip_node;        /* lazily created reusable LNV_WIDGET_TOOLTIP */
    LnvNode tooltip_target;      /* hovered node owning non-empty LNV_PROP_TOOL_TIP or sub-item tooltip */
    uint64_t tooltip_sub_key;    /* non-zero for ToolBar/StatusBar virtual sub-item tooltips */
    LnvRect tooltip_anchor_rect; /* local rect inside tooltip_target when tooltip_has_sub_rect */
    bool tooltip_has_sub_rect;
    int64_t tooltip_deadline_ns; /* INT64_MAX when no hover tooltip pending */
    bool tooltip_open;
    LnvNode tooltip_suppressed_node; /* clicked target whose tooltip stays suppressed until pointer moves off */
    uint64_t tooltip_suppressed_sub;

    /* Sparse Canvas widget draw callbacks (lnv_ui_canvas_set_draw, RFC-0011 §6) */
    LnvVec canvas_draws;         /* LnvUiCanvasDrawEntry_ */

    LnvUiKindHooks_ kind;        /* what the registered widgets have set */

    /* Phase 3 extended widget trackers & monotonic scratch (RFC-0014) */
    LnvVec list_views;           /* LnvNode (live ListView instances for model-change flush) */
    LnvVec sticky_nodes;         /* LnvUiStickyEntry_ (nodes with sticky != none, RFC-0050) */
    bool has_split_resized;      /* at least one SplitView owes a RESIZE event after the next layout (KI-321) */
    LnvVec split_scratch;        /* monotonic scratch stack for SplitView layout & drag */

    /* Named declarative event handler table (RFC-0015 §5.2) */
    void *named_handlers;        /* LnvUiNamedHandler_ * open-addressing hash table */
    uint32_t named_handler_cap;
    uint32_t named_handler_count;
    uint32_t named_handler_used; /* live + tombstones */

    /* Incremental semantic change observer & zero-steady-state-alloc queue (RFC-0017 §3, RFC-0023 §2.7.1) */
    LnvSemanticObserverFn sem_observer;
    LnvSemanticObserverV2Fn sem_observer_v2;
    void *sem_observer_user;
    LnvVec sem_events;           /* LnvUiSemEv_ (pending non-destroyed events, capped at 4096) */
    LnvVec sem_destroyed;        /* LnvUiSemEv_ (NODE_DESTROYED events preserved on overflow) */
    LnvVec sem_drain;            /* LnvSemanticEvent (reused materialized batch for v1 callback) */
    LnvVec sem_drain_v2;         /* LnvSemanticEventV2 (reused materialized batch for v2 callback) */
    LnvVec sem_str_buf;          /* char (announcement strings for pending queue) */
    LnvVec sem_str_drain;        /* char (reused announcement buffer during callback) */
    uint32_t *sem_dedup_buckets; /* open-addressing hash index into sem_events (0 = empty, else idx + 1) */
    uint32_t sem_dedup_cap;
    bool sem_overflowed;         /* collapsed to root STRUCTURE_CHANGED when hitting 4096 */
    bool sem_focus_pending;      /* explicit focus event recorded this frame */
    bool sem_any_hidden;         /* KI-2149: true once any node, class default, or style rule sets accessibleHidden != none */
    LnvSemanticId sem_last_focus;/* last observed semantic focus */

    /* Built-in UI string override table (RFC-0023 §8.3) */
#define LNV_UI_BUILTIN_STR_COUNT_ 40u
    char *string_overrides[LNV_UI_BUILTIN_STR_COUNT_];
    size_t string_override_caps[LNV_UI_BUILTIN_STR_COUNT_];

    LnvResult (*date_now_for_test)(LnvDateTime *out_now); /* NULL: lnv_date_time_now */
    /* How the date controls write dates (ui_date_style.c, RFC-0041 §5); NULL: lnv_date_style_default(). */
    LnvUiDateStyle_ *date_style;
    LnvUiDateStyle_ *date_style_next;   /* only between the two steps of setting it */

    /* Optional lazy LNV_PROP_TEXT materializer & stale flag registered by TextArea (RFC-0023 §2.1 / §11, 33#19).
     * Avoids per-keystroke whole-document copies and keeps linker dead-stripping intact. */
    LnvResult (*text_area_read_prop_text)(const LnvUi *ui, const LnvUiNode_ *n, LnvValue *out_value);
    bool (*text_area_prop_text_stale)(const LnvUi *ui, const LnvUiNode_ *n);
    /* Text (0) & RichText (1) selection access hooks for lnv_ui_text_{get,set,copy}_selection (RFC-0045 §5). */
    bool (*text_sel_access[2])(LnvUi *ui_mut, const LnvUi *ui, LnvNode node, bool ensure_sel, void **out_sel, void *out_view,
                               LnvResult *out_err);

    /* Safe-area, system-gesture & soft-keyboard insets + IME avoidance (RFC-0025 §4.3, §5.4). */
    LnvUiSafeInsets safe_insets;
    LnvNode insets_askers[LNV_UI_INSETS_ASKERS_];   /* widgets that have asked for them while they were laid out, since the last change */
    uint32_t insets_asker_count;                    /* more than there is room for: anybody may have */
    LnvSafeAreaMode safe_area_mode;
    float ime_pan_y;             /* <= 0 vertical pan for root when no ScrollView ancestor handles IME */
    LnvNode ime_scroll_node;     /* ScrollView carrying temporary IME bottom padding */
    bool ime_yield;              /* a finger has scrolled since: the caret below the keyboard stays there until it moves */
    LnvNode ime_seen_node;       /* the caret that was kept above the keyboard last */
    LnvRect ime_seen_caret;
    float ime_seen_bottom;
    float ime_scroll_pad_bottom; /* temporary bottom padding added to ime_scroll_node */
    LnvTextInputConfig main_ime_cfg; /* latest extended IME config (caret_dip in local DIP) */
    bool has_main_ime_cfg;
    bool main_ime_has_mirror;    /* true when active main session uses mirror/TEXT_REPLACE protocol */

    /* RFC-0028 T5-WB-01: command listeners, internal listeners, custom icon registry, keymap & two-chord state */
    LnvVec cmd_listeners;          /* LnvUiCmdListenerEntry_ (app-facing, capped at 64) */
    LnvVec internal_cmd_listeners; /* LnvUiCmdListenerEntry_ (built-in widgets, uncapped) */
    uint64_t next_cmd_listener_id;
    uint64_t next_internal_cmd_listener_id;
    uint64_t next_cmd_reg_seq;
    uint64_t cmd_version;          /* bumped on every command or keybinding mutation */
    uint32_t cmd_listener_dispatch_depth;
    uint32_t internal_cmd_listener_dispatch_depth;
    void *icon_registry;         /* opaque LnvUiIconRegistry_ owned by ui_icons.c */
    void *keymap_state;          /* opaque LnvUiKeymapState_ owned by ui_keymap.c */
    struct LnvUiTabSwitch_ *tab_switch; /* NULL unless Ctrl+Tab MRU switcher is active */
    uint32_t chord_timeout_ms;   /* [200, 10000], default 1500 */
    bool chord_pending;
    LnvShortcut chord_first;     /* active first stroke when chord_pending == true */
    int64_t chord_deadline_ns;   /* INT64_MAX when idle */
    bool ime_composing;
    uint64_t ime_composing_gen;
    LnvNode ime_composing_node;
    bool suppress_text_active;
    LnvKey suppress_text_key;
    int64_t suppress_text_time_ns;
    bool suppress_repeat_key_active;
    LnvKey suppress_repeat_key;
    bool icons_dirty_gpu;
    bool icons_need_rescan;
    uint64_t icons_last_dev_gen;
    bool cur_altgr_produces_text;
    bool last_input_was_keyboard; /* true after KEY_DOWN, false after POINTER_DOWN (KI-331) */
    LnvNode last_focused_node; /* previous focus captured before updating focused_node (RFC-0028) */
};

/* ==== Generated Built-in Widget & Theme Tables =============================================== */
#ifndef LNV_META_CLASS_DESC_DEFINED_
#define LNV_META_CLASS_DESC_DEFINED_
/* The beginning of LnvWidgetClassDesc, up to `flags`: what the built-in widgets need. */
typedef struct LnvMetaClassDesc_ {
    uint32_t size;
    const char *name;
    const char *base;
    LnvWidgetContent content;
    const LnvPropertyDesc *properties;
    uint32_t property_count;
    const LnvEventDesc *events;
    uint32_t event_count;
    uint32_t states;
    uint32_t semantic_role;
    bool focusable;
    const LnvWidgetCallbacks *callbacks;
    size_t state_size, state_align;
} LnvMetaClassDesc_;
#endif
#if !defined(LNV_UNITY_UI)
extern const LnvMetaClassDesc_ lnv_meta_widget_node_;
extern const LnvMetaClassDesc_ lnv_meta_widget_control_;
extern const LnvMetaClassDesc_ lnv_meta_widget_root_;
extern const LnvMetaClassDesc_ lnv_meta_widget_row_;
extern const LnvMetaClassDesc_ lnv_meta_widget_column_;
extern const LnvMetaClassDesc_ lnv_meta_widget_grid_;
extern const LnvMetaClassDesc_ lnv_meta_widget_stack_;
extern const LnvMetaClassDesc_ lnv_meta_widget_absolute_;
extern const LnvMetaClassDesc_ lnv_meta_widget_dock_;
extern const LnvMetaClassDesc_ lnv_meta_widget_scroll_area_;
extern const LnvMetaClassDesc_ lnv_meta_widget_scroll_view_;
extern const LnvMetaClassDesc_ lnv_meta_widget_panel_;
extern const LnvMetaClassDesc_ lnv_meta_widget_window_;
extern const LnvMetaClassDesc_ lnv_meta_widget_text_;
extern const LnvMetaClassDesc_ lnv_meta_widget_icon_;
extern const LnvMetaClassDesc_ lnv_meta_widget_button_;
extern const LnvMetaClassDesc_ lnv_meta_widget_image_;
extern const LnvMetaClassDesc_ lnv_meta_widget_canvas_;
extern const LnvMetaClassDesc_ lnv_meta_widget_check_box_;
extern const LnvMetaClassDesc_ lnv_meta_widget_radio_button_;
extern const LnvMetaClassDesc_ lnv_meta_widget_switch_;
extern const LnvMetaClassDesc_ lnv_meta_widget_progress_bar_;
extern const LnvMetaClassDesc_ lnv_meta_widget_slider_;
extern const LnvMetaClassDesc_ lnv_meta_widget_tooltip_;
extern const LnvMetaClassDesc_ lnv_meta_widget_text_field_;
extern const LnvMetaClassDesc_ lnv_meta_widget_text_area_;
extern const LnvMetaClassDesc_ lnv_meta_widget_combo_box_;
extern const LnvMetaClassDesc_ lnv_meta_widget_toast_;
extern const LnvMetaClassDesc_ lnv_meta_widget_spin_box_;
extern const LnvMetaClassDesc_ lnv_meta_widget_rich_text_;
extern const LnvMetaClassDesc_ lnv_meta_widget_effect_text_;
extern const LnvMetaClassDesc_ lnv_meta_widget_animated_image_;
extern const LnvMetaClassDesc_ lnv_meta_widget_particle_view_;
extern const LnvMetaClassDesc_ lnv_meta_widget_tilt_view_;
extern const LnvMetaClassDesc_ lnv_meta_widget_glass_view_;
extern const LnvMetaClassDesc_ lnv_meta_widget_viewport3d_; /* registered by Ext::Viewport3D */
extern const LnvMetaClassDesc_ lnv_meta_widget_mirror_view_;
extern const LnvMetaClassDesc_ lnv_meta_widget_tree_view_;
extern const LnvMetaClassDesc_ lnv_meta_widget_table_view_;
extern const LnvMetaClassDesc_ lnv_meta_widget_property_grid_;
extern const LnvMetaClassDesc_ lnv_meta_widget_dock_space_;
extern const LnvMetaClassDesc_ lnv_meta_widget_tool_bar_;
extern const LnvMetaClassDesc_ lnv_meta_widget_command_palette_;
extern const LnvMetaClassDesc_ lnv_meta_widget_menu_bar_;
extern const LnvMetaClassDesc_ lnv_meta_widget_calendar_;
extern const LnvMetaClassDesc_ lnv_meta_widget_date_time_picker_;
extern const LnvMetaClassDesc_ lnv_meta_widget_color_picker_;
extern const LnvMetaClassDesc_ lnv_meta_widget_color_well_;
extern const LnvMetaClassDesc_ lnv_meta_widget_font_picker_;

/* Internal fuzzy matcher hook for unit tests (T5-WB-04, RFC-0028 §5.1). */
typedef struct LnvWcpSpan_ {
    uint32_t start;
    uint32_t len;
} LnvWcpSpan_;
typedef struct LnvWcpMatchResult_ {
    bool matched;
    bool label_tier;
    int32_t score;
    uint32_t contig_hits;
    uint32_t boundary_hits;
    uint32_t first_pos;
    uint32_t span_count;
    LnvWcpSpan_ spans[32];
} LnvWcpMatchResult_;
void lnv_wcp_fuzzy_match_cmd_(const char *query, size_t query_len,
                              const char *label, const char *name, const char *category,
                              LnvWcpMatchResult_ *out);
extern const LnvMetaClassDesc_ lnv_meta_widget_status_bar_;
extern const LnvMetaClassDesc_ lnv_meta_widget_list_view_;
extern const LnvMetaClassDesc_ lnv_meta_widget_split_view_;
extern const LnvMetaClassDesc_ lnv_meta_widget_menu_;
extern const LnvMetaClassDesc_ lnv_meta_widget_menu_item_;
extern const LnvMetaClassDesc_ lnv_meta_widget_menu_separator_;
extern const LnvMetaClassDesc_ lnv_meta_widget_dialog_;
extern const LnvMetaClassDesc_ lnv_meta_widget_tab_view_;
extern const LnvMetaClassDesc_ lnv_meta_widget_video_view_;

#ifndef LNV_META_BUILTIN_THEME_DEFINED_
#define LNV_META_BUILTIN_THEME_DEFINED_
typedef struct LnvMetaBuiltinTheme_ {
    LnvBuiltinTheme id;
    const char *name;
    const LnvThemeToken *tokens;
    uint32_t token_count;
    const LnvThemeToken *density_tokens[3];
    uint32_t density_token_counts[3];
    const LnvStyleRule *rules;
    uint32_t rule_count;
} LnvMetaBuiltinTheme_;
#endif

extern const LnvMetaBuiltinTheme_ lnv_meta_builtin_themes_[];
extern const uint32_t lnv_meta_builtin_theme_count_;

#ifndef LNV_META_EVENT_DEFINED_
#define LNV_META_EVENT_DEFINED_
typedef struct LnvMetaEvent_ {
    const char *name;
    LnvUiEventType id;
    uint32_t routing;
} LnvMetaEvent_;
#endif

extern const LnvMetaEvent_ lnv_meta_events_[];   /* every event in metadata/widgets */
extern const uint32_t lnv_meta_event_count_;
#endif

/* Cross-module internal helpers from Lunivect::Render2D (same UI -> Render2D edge). */
extern LnvGpuDevice *lnv_r2d_device_(const LnvRender2D *r);
extern void lnv_r2d_canvas_filter_box_(LnvCanvas *c, LnvRect box);   /* what LNV_FILTER_CUSTOM takes for the box of the next layer */
extern uint32_t lnv_r2d_canvas_layer_depth_(const LnvCanvas *c);   /* of LNV_CANVAS_MAX_LAYER_DEPTH; clips count too */
/* false: no layer was left, and the clip is the box around it */
extern bool lnv_r2d_canvas_push_clip_or_box_(LnvCanvas *c, LnvRect rect, LnvCornerRadii radii);
/* Whether something in `rect` can be seen: false if it is outside of the clip, which is taken as the box around it. */
extern bool lnv_r2d_canvas_shows_(const LnvCanvas *c, LnvRect rect);
extern void lnv_r2d_canvas_ink_(LnvCanvas *c, const LnvPaint *ink);   /* text is drawn with it, whatever its color; NULL: no longer */
extern bool lnv_particles_has_homes_(const LnvParticles *p);
extern bool lnv_particles_settle_(LnvParticles *p);                 /* what is seen of them when there is to be less motion */
extern void lnv_r2d_draw_text_decorations_(LnvCanvas *canvas, const LnvTextLayout *layout, LnvVec2 origin, LnvColor8 color,
                                           float (*line_dx)(const void *user, uint32_t line), const void *user);
extern bool lnv_r2d_has_filters_(void);                            /* false: built with LNV_RENDER2D_FILTERS=OFF */
extern LnvResult lnv_r2d_filter_check_(LnvRender2D *r, const LnvFilterOp *ops, uint32_t count, uint32_t *out_index,
                                       const char **out_why);

/* ==== Internal Helpers Across src/ui/ ======================================================== */

/* ui_tree.c */
LnvResult lnv_ui_fail_(const LnvUi *ui, LnvResult r, const char *fmt, ...) LNV_PRINTF_FORMAT(3, 4);
LnvResult lnv_ui_enter_(const LnvUi *ui, const char *fn);
uint64_t lnv_ui_encode_handle_(const LnvUi *ui, uint64_t raw_handle);
uint64_t lnv_ui_decode_handle_(const LnvUi *ui, uint64_t pub_handle);
LnvUiNode_ *lnv_ui_get_node_(const LnvUi *ui, LnvNode handle);
LnvMeasureResult lnv_stack_measure_(const LnvWidgetSelf *self, LnvConstraints c);   /* the callbacks of Stack */
LnvMeasureResult lnv_stack_measure_first_(const LnvWidgetSelf *self, LnvConstraints c, uint32_t most);   /* of so many children */
void lnv_stack_arrange_(const LnvWidgetSelf *self, LnvRect r);
void lnv_ui_mark_node_dirty_(LnvUi *ui, LnvUiNode_ *n, uint32_t dirty_bits);
void lnv_ui_mark_node_dirty_handle_(LnvUi *ui, LnvNode handle, uint32_t dirty_bits);
/* For a widget that shows only some of its children, such as the page of a tab: LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT. The motions
 * of a child begin with it as with its `visibility`. */
void lnv_ui_show_child_(LnvUi *ui, LnvUiNode_ *child, bool show);
void lnv_ui_flush_deferred_destroys_(LnvUi *ui);
void lnv_uitree_finish_exit_rec_(LnvUi *ui, LnvNode handle);
/* For classes that need no other hook: a table with `fn` alone. */
#define LNV_UI_LEAVE_HOOKS_(fn) \
    {false, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, fn}
bool lnv_ui_leaves_as_it_is_(const LnvWidgetSelf *self); /* `leave` of a widget that has nothing but its state */
extern const LnvUiClassHooks_ lnv_hooks_leave_;
/* Re-entrancy rule 4. Begin fails without a UI or on another thread, and then there is no end. End returns `r`; the second
 * one returns LNV_ERR_STALE_HANDLE in place of LNV_OK if `widget` is gone. */
LnvResult lnv_ui_begin_call_(const LnvUi *ui);
LnvResult lnv_ui_end_call_(const LnvUi *ui, LnvResult r);
LnvResult lnv_ui_end_widget_call_(const LnvUi *ui, LnvNode widget, LnvResult r);
/* lnv_node_insert_before for the function `fn`. `part`: the child is not content (LNV_UI_NODE_FLAG_PART). */
LnvResult lnv_uitree_insert_(LnvUi *ui, LnvNode parent, LnvNode child, LnvNode before, bool part, const char *fn);
LnvResult lnv_uitree_attach_internal_(LnvUi *ui, LnvNode parent, LnvNode child);
void lnv_uitree_detach_internal_(LnvUi *ui, LnvNode child);
/* `child` goes from its parent to another one that is attached as well, as the last child there. No callback runs, nothing fails, and
 * whoever has the focus or the pointer in it keeps it: for a control that shows the same content in another window of its own. The
 * caller has asked lnv_uitree_may_rehang_ before (`secondary`: the parent is, or will be, in a window other than the main one). */
void lnv_uitree_rehang_(LnvUi *ui, LnvNode child, LnvNode parent);
LnvResult lnv_uitree_may_rehang_(const LnvUi *ui, LnvNode child, LnvNode parent, bool secondary);
void lnv_uitree_move_child_before_(LnvUi *ui, LnvNode parent, LnvNode child, LnvNode before);

/* Secondary viewports (RFC-0023 §2.7.1; internal creation/destruction paired with DockSpace/tests) */
LnvResult lnv_ui_viewport_create_(LnvUi *ui, LnvNode root_node, const char *title_utf8, LnvRect placement_hint,
                                  const LnvUiViewportMetrics *initial_metrics, LnvViewportId *out_viewport);
void lnv_ui_viewport_set_title_(LnvUi *ui, LnvViewportId viewport, const char *title_utf8);
LnvResult lnv_ui_viewport_destroy_(LnvUi *ui, LnvViewportId viewport, bool notify_host);
LnvResult lnv_ui_viewport_stage_create_(LnvUi *ui, LnvNode root_node, bool allow_existing_vp_root,
                                        uint32_t retiring_slots, const char *title_utf8, LnvRect placement_hint,
                                        LnvUiViewportStaged_ *out_staged);
void lnv_ui_viewport_stage_abort_(LnvUi *ui, LnvUiViewportStaged_ *staged);
bool lnv_ui_viewport_stage_can_commit_(const LnvUi *ui, const LnvUiViewportStaged_ *staged,
                                       bool allow_existing_vp_root,
                                       const LnvViewportId *retiring_vps, uint32_t retiring_count);
bool lnv_ui_viewport_detach_no_callbacks_(LnvUi *ui, LnvViewportId viewport, LnvUiViewportDetached_ *out_detached);
void lnv_ui_viewport_stage_commit_(LnvUi *ui, LnvUiViewportStaged_ *staged);
void lnv_ui_viewport_finalize_detached_(LnvUi *ui, const LnvUiViewportDetached_ *detached, bool notify_host);
LNV_EXTERN_C_BEGIN
bool lnv_ui_is_in_callback_for_app_(const LnvUi *ui);
const char *lnv_ui_get_builtin_str_(const LnvUi *ui, LnvUiStringId id);      /* the words of the application, or the built-in ones */
void lnv_ui_hold_for_app_(LnvUi *ui, bool on);
void lnv_ui_out_of_view_(LnvUi *ui, LnvViewportId viewport); /* nobody can see the window of the viewport, such as a minimized one */
bool lnv_ui_has_open_popup_for_app_(const LnvUi *ui);
bool lnv_uisem_has_parts_for_app_(const LnvUi *ui, LnvNode node);     /* that it draws itself, for a screen reader (RFC-0059) */
bool lnv_uisem_can_cover_for_app_(const LnvUi *ui, LnvNode node);     /* a dialog or a menu, or its class could say that it is one */
bool lnv_ui_close_top_popup_for_app_(LnvUi *ui);
void lnv_ui_viewport_set_position_(LnvUi *ui, LnvViewportId viewport, float desktop_x, float desktop_y, float units);
LnvResult lnv_ui_push_native_event_viewport_for_app_(LnvUi *ui, LnvViewportId viewport, const LnvEvent *event);
LnvResult lnv_ui_push_edit_role_for_app_(LnvUi *ui, LnvViewportId viewport, const LnvEvent *event, LnvCommand command);
/* There are some that lnv_ui_update has not looked at yet. */
bool lnv_ui_has_events_for_app_(const LnvUi *ui);
bool lnv_uiev_find_any_command_(const LnvUi *ui, const char *name, LnvCommand *out_command);
LnvResult lnv_uiev_collect_commands_by_name_(const LnvUi *ui, const char *name, LnvVec *out_handles);
uint64_t lnv_ui_focus_edit_version_for_app_(const LnvUi *ui);
/* Who gets Copy, Paste and the like of a menu while `node` has the focus. */
#define LNV_UI_EDIT_COMMAND 0u /* only the command of the item */
#define LNV_UI_EDIT_TEXT    1u /* a text control: it, whatever state the command is in */
#define LNV_UI_EDIT_ASK     2u /* a widget of the application with `event` of its own: it is asked before the command runs */
uint32_t lnv_ui_edit_target_for_app_(const LnvUi *ui, LnvNode node);
/* Select from byte `from` to `to` in any text that can be selected; SIZE_MAX: its end. In a field that has the focus the keyboard comes
 * back if somebody has put it away. */
bool lnv_ui_text_select_for_app_(LnvUi *ui, LnvNode node, size_t from, size_t to);
LNV_EXTERN_C_END
LnvUiViewport_ *lnv_ui_viewport_find_(LnvUi *ui, LnvViewportId viewport);
const LnvUiViewport_ *lnv_ui_viewport_find_const_(const LnvUi *ui, LnvViewportId viewport);
LnvViewportId lnv_ui_node_viewport_(const LnvUi *ui, LnvNode node);
/* `node` or something around it is just being destroyed (or gone): what begins here has nothing left in a moment. */
bool lnv_ui_node_in_teardown_(const LnvUi *ui, LnvNode node);
LnvNode lnv_ui_viewport_root_(const LnvUi *ui, LnvViewportId viewport);
bool lnv_ui_viewport_exists_(const LnvUi *ui, LnvViewportId viewport);
float lnv_ui_effective_content_scale_(const LnvUi *ui, LnvNode node);
void lnv_ui_viewport_set_ime_state_(LnvUi *ui, LnvViewportId viewport, bool enabled, LnvRect caret_dip);
void lnv_ui_viewport_set_ime_state_ex_(LnvUi *ui, LnvViewportId viewport, const LnvTextInputConfig *cfg);
void lnv_ui_viewport_record_focus_(LnvUi *ui, LnvNode focused_node);
void lnv_uiev_resync_active_ime_rect_(LnvUi *ui, bool if_moved);   /* tells the window where the caret is seen */

/* ui_value.c */
LnvResult lnv_uival_pool_init_(LnvUiStrPool_ *pool, const LnvAllocator *alloc);
void lnv_uival_pool_destroy_(LnvUiStrPool_ *pool);
LnvResult lnv_uival_intern_(LnvUiStrPool_ *pool, const char *s, size_t len, uint32_t *out_id);
void lnv_uival_str_retain_(LnvUiStrPool_ *pool, uint32_t id);
void lnv_uival_str_release_(LnvUiStrPool_ *pool, uint32_t id);
const char *lnv_uival_str_cstr_(const LnvUiStrPool_ *pool, uint32_t id, size_t *out_len);
char *lnv_uival_strdup_(const LnvAllocator *alloc, const char *s, size_t len);
void lnv_uival_strfree_(const LnvAllocator *alloc, char *s);

LnvResult lnv_uival_validate_(const LnvUi *ui, const LnvUiPropEntry_ *prop, const LnvValue *val);
/* Fails with `r`, which lnv_uival_validate_ has returned for `v`, and says why. `what`: "lnv_node_set: the value". */
LnvResult lnv_uival_refuse_(const LnvUi *ui, LnvResult r, const char *what, const LnvUiPropEntry_ *p, const LnvValue *v);
LnvResult lnv_uival_copy_in_(LnvUi *ui, const LnvValue *src, LnvUiStoredVal_ *dst);
void lnv_uival_free_(LnvUi *ui, LnvUiStoredVal_ *v);
void lnv_uival_materialize_(const LnvUi *ui, const LnvUiStoredVal_ *src, LnvValue *dst);
bool lnv_uival_equals_(const LnvUiStoredVal_ *a, const LnvUiStoredVal_ *b);
bool lnv_uival_pub_equals_(const LnvValue *a, const LnvValue *b);
/* A brush with stops of its own, for lnv_uival_free_brush_. `src` is one that lnv_uival_validate_ or _raw_ accepts. */
LnvResult lnv_uival_copy_brush_(const LnvAllocator *alloc, const LnvPaint *src, LnvPaint *dst);
void lnv_uival_free_brush_(const LnvAllocator *alloc, LnvPaint *brush);
/* COLOR, COLOR_WIDE or a BRUSH of one color, as sRGB; `other` for anything else. Controls draw with this. */
LnvColor8 lnv_uival_color8_(const LnvValue *v, LnvColor8 other);
/* A COLOR_WIDE as the BRUSH that lnv_paint_wide gives. Any other value stays. */
void lnv_uival_wide_to_brush_(LnvValue *v);
bool lnv_uival_to_anim_(const LnvValue *src, LnvAnimValue *out_anim, LnvLengthUnit *out_unit);
void lnv_uival_from_anim_(LnvValueType prop_type, LnvLengthUnit unit, const LnvAnimValue *src, LnvValue *dst);
bool lnv_uival_utf8_valid_(const char *s, size_t len);
LnvResult lnv_uival_validate_raw_(const LnvValue *val);

/* A copy of a value that needs no LnvUi: themes and state machines keep theirs so (ui_theme.c). LNV_ERR_INVALID_ARGUMENT: it is not one. */
typedef struct LnvThemeOwnedVal_ {
    LnvValue val;
    char *str_buf;
    size_t str_cap;
    const LnvGradientStop *stops;   /* those of val.u.brush, if they are its own */
    LnvGridTrack *tracks;
    char **track_groups;
    uint32_t track_count;
    void *list;                  /* LnvUiShadow or LnvFilterOp, val.u.*.count of them */
    size_t list_bytes;
} LnvThemeOwnedVal_;
LnvResult lnv_theme_val_copy_(const LnvAllocator *alloc, const LnvValue *src, LnvThemeOwnedVal_ *dst);
void lnv_theme_val_free_(const LnvAllocator *alloc, LnvThemeOwnedVal_ *ov);

/* ui_effects.c */
LnvResult lnv_uifx_validate_(const LnvUi *ui, const LnvValue *val);   /* SHADOWS or FILTERS; `ui` may be NULL */
bool lnv_uifx_equals_(const LnvValue *a, const LnvValue *b);          /* two lists of the same type */
/* Prepare an animation between two lists; `out_val` gets the buffer that every step writes to, so that a frame
 * allocates nothing. LNV_ERR_UNSUPPORTED: there is nothing in between, the end applies at once. */
LnvResult lnv_uifx_anim_create_(LnvUi *ui, const LnvValue *from, const LnvValue *to, LnvUiFxAnim_ **out,
                                LnvUiStoredVal_ *out_val);
void lnv_uifx_anim_free_(LnvUi *ui, LnvUiFxAnim_ *fx);   /* NULL is fine */
void lnv_uifx_anim_step_(const LnvUiFxAnim_ *fx, float t, LnvUiStoredVal_ *val);
/* Draw what the hot flags of `n` announce. The node's transform is on the canvas, `box` is its border box. */
/* Around all that the visible children of `n` draw, in its coordinates as if they lay flat. False: nothing. */
bool lnv_uifx_children_box_(const LnvUi *ui, const LnvUiNode_ *n, LnvRect *out);
/* False: a texture in the filters `v` has been destroyed since they were set. Said once in the log. */
bool lnv_uifx_textures_there_(LnvUi *ui, const LnvValue *v);
bool lnv_uifx_push_filter_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *n, float opacity);   /* true: a layer to pop */
void lnv_uifx_draw_shadows_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *n, LnvRect box, LnvCornerRadii radii, bool inset);
/* For a card that a widget draws by itself, without a node of its own: what the tokens of the theme say. `shadow` and
 * `material` may be NULL. */
void lnv_uifx_draw_card_ground_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *n, const char *shadow, const char *material,
                                LnvRect box, LnvCornerRadii radii);
void lnv_uifx_draw_backdrop_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *n, LnvRect box, LnvCornerRadii radii);
void lnv_uifx_opaque_ground_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *n, LnvRect box, LnvCornerRadii radii);   /* where there is to be no glass */

/* ui_draw.c */
/* From the coordinates of `n` to its parent's; false: only a move by the origin of its bounds. */
/* What turns or moves the node itself, about `out_origin` (a share of its size): translateX, translateY, rotate, scale, and `transform`
 * inside of these. False: nothing, and the two are not set. (ui_props.c) */
bool lnv_uiprop_own_xform_(const LnvUi *ui, const LnvUiNode_ *n, LnvMat3 *out_m, LnvVec2 *out_origin);
bool lnv_uidraw_node_xform_(const LnvUi *ui, const LnvUiNode_ *n, LnvMat3 *out_xf);
/* ui_prepare.c: `prepare` of the widgets. None of the built-in ones has it, so only what registers a class of its own, or one that
 * does, calls lnv_ui_prepare_use_ and brings the file into the program. */
typedef struct LnvUiPrepareHooks_ {
    LnvResult (*add)(LnvUi *ui, LnvNode node);   /* a node that is being created */
    void (*before_draw)(LnvUi *ui, LnvViewportId viewport, LnvNode root, float w, float h, float scale);
    void (*out_of_view)(LnvUi *ui, LnvViewportId viewport);
} LnvUiPrepareHooks_;
void lnv_ui_prepare_use_(LnvUi *ui);
bool lnv_uidraw_node_xform_at_(const LnvUi *ui, const LnvUiNode_ *n, LnvRect box, LnvMat3 *out_xf);   /* if it lay in `box` */
/* Always one clip to pop. A round clip, or any in a rotated subtree, takes a layer inside of another such clip. If the
 * canvas has none left, the clip is the upright box around it, which is said once per UI: everything in src/ui clips with
 * these, or a deep tree would lose the whole frame (KI-2012). */
void lnv_uidraw_push_clip_(LnvUi *ui, LnvCanvas *canvas, LnvRect rect, LnvCornerRadii radii);
void lnv_uidraw_push_clip_rect_(LnvUi *ui, LnvCanvas *canvas, LnvRect rect);
/* The filled part of a bar with round ends: the first (`right`: the last) `len` DIP of `track`, with ends of `radius`. */
void lnv_uidraw_bar_part_(LnvUi *ui, LnvCanvas *canvas, LnvRect track, float radius, bool right, float len, const LnvPaint *paint);
/* The paint of a colour or a brush; false: nothing to be seen. */
bool lnv_uidraw_value_to_paint_(const LnvValue *v, LnvPaint *out_paint);
/* borderThickness, snapped to whole physical pixels (matching Render2D LNV_STROKE_INSIDE), and 0 for what is negative. */
float lnv_uilay_snap_border_(float bw, float scale);
LnvThickness lnv_uilay_border_(const LnvUi *ui, const LnvUiNode_ *n);
/* Clip the content of `n` to `rect`, with the fade that its edgeFade asks for. Ends with lnv_canvas_pop. */
void lnv_uidraw_push_view_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *n, LnvRect rect);
/* `n` with everything in it, at the place that its parent gives it. */
void lnv_uidraw_node_rec_(LnvUi *ui, LnvCanvas *canvas, const LnvUiNode_ *n);

/* ui_registry.c */
LnvResult lnv_uireg_init_(LnvUi *ui);
void lnv_uireg_destroy_(LnvUi *ui);
/* The tables of callbacks of the built-in widgets end where the rest is empty: `size` says how much there is. The members are
 * those of LnvWidgetCallbacks up to there (compared in ui_registry.c). */
typedef struct LnvUiCallbacksShort_ {
    uint32_t size;
    LnvResult (*init)(const LnvWidgetSelf *self);
    void (*fini)(const LnvWidgetSelf *self);
    LnvMeasureResult (*measure)(const LnvWidgetSelf *self, LnvConstraints constraints);
    void (*arrange)(const LnvWidgetSelf *self, LnvRect content_rect);
    void (*draw)(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds);
    bool (*event)(const LnvWidgetSelf *self, LnvUiEvent *event);
    void (*semantics)(const LnvWidgetSelf *self, LnvSemantics *out);
    void (*property_changed)(const LnvWidgetSelf *self, LnvPropId prop);
    bool (*hit_test)(const LnvWidgetSelf *self, LnvVec2 local_point);
} LnvUiCallbacksShort_;

typedef struct LnvUiCallbacksSem_ { /* with the parts of the semantics that are not about text */
    uint32_t size;
    LnvResult (*init)(const LnvWidgetSelf *self);
    void (*fini)(const LnvWidgetSelf *self);
    LnvMeasureResult (*measure)(const LnvWidgetSelf *self, LnvConstraints constraints);
    void (*arrange)(const LnvWidgetSelf *self, LnvRect content_rect);
    void (*draw)(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds);
    bool (*event)(const LnvWidgetSelf *self, LnvUiEvent *event);
    void (*semantics)(const LnvWidgetSelf *self, LnvSemantics *out);
    void (*property_changed)(const LnvWidgetSelf *self, LnvPropId prop);
    bool (*hit_test)(const LnvWidgetSelf *self, LnvVec2 local_point);
    uint32_t (*semantic_virtual_children)(const LnvWidgetSelf *self, uint32_t *out_sub_ids, uint32_t max);
    LnvResult (*semantic_info)(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info);
    LnvResult (*semantic_action)(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t action, const LnvValue *arg);
    uint32_t (*semantic_focused_sub_id)(const LnvWidgetSelf *self);
    uint32_t (*semantic_hit_test_sub_id)(const LnvWidgetSelf *self, LnvVec2 local_point);
} LnvUiCallbacksSem_;

#define LNV_UI_MAX_CLASS_LEVELS 64u /* max inheritance depth including Node; matches base-class walk guards */

/* What a callback counts in LnvUi.callback_depth if it may only say how things are. */
#define LNV_UI_ASKING_ 0x10000u

/* The bit of a callback in LnvUiClassEntry_.own_cb. From `init` on there are only pointers to functions. */
#define LNV_UI_CB_(member) \
    (1u << ((offsetof(LnvWidgetCallbacks, member) - offsetof(LnvWidgetCallbacks, init)) / sizeof(void (*)(void))))

/* `callbacks`: LnvWidgetCallbacks or one of the two above. */
LnvResult lnv_uireg_register_builtin_class_(LnvUi *ui, const LnvMetaClassDesc_ *meta_desc,
                                            const void *callbacks, size_t state_size, size_t state_align);
void lnv_uireg_set_hooks_(LnvUi *ui, LnvWidgetClassId id, const LnvUiClassHooks_ *hooks);
/* What the functions of the groups do: `fn` is the name of the one that was called. Registered already is no error. */
LnvResult lnv_uireg_register_group_(LnvUi *ui, LnvResult (*const *fns)(LnvUi *), uint32_t count, const char *fn);
void lnv_uireg_set_fonts_changed_(LnvUi *ui, LnvWidgetClassId id, void (*fonts_changed)(LnvUi *ui, const LnvUiNode_ *n));
void lnv_uireg_set_project_(LnvUi *ui, LnvWidgetClassId id, const LnvUiProject_ *project);
void lnv_uireg_set_ground_(LnvUi *ui, LnvWidgetClassId id, LnvUiGroundFn_ ground);
void lnv_uireg_set_touch_part_(LnvUi *ui, LnvWidgetClassId id,
                               bool (*touch_part)(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 at, LnvUiTouchPart_ *out));
void lnv_uireg_set_child_sem_(LnvUi *ui, LnvWidgetClassId id, const LnvUiChildSemHooks_ *child_sem);
void lnv_uireg_set_pinches_(LnvUi *ui, LnvWidgetClassId id);
/* For touch_part: a widget that is only around other things; one that follows a finger sideways. */
bool lnv_uitouch_no_part_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 at, LnvUiTouchPart_ *out);
bool lnv_uitouch_part_x_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 at, LnvUiTouchPart_ *out);
/* `rect` is nearer to `at` than what *out has so far (*io_found: it has something). */
void lnv_uitouch_nearer_(LnvRect rect, uint32_t axes, LnvVec2 at, bool *io_found, LnvUiTouchPart_ *out);
const LnvUiClassEntry_ *lnv_uireg_class_by_id_(const LnvUi *ui, LnvWidgetClassId id);
/* What built-in code knows `n` by: LnvUiClassEntry_.kind, 0 for NULL. `n->widget_state` is that of LNV_WIDGET_X if and only if this is
 * LNV_WIDGET_X. It is also LNV_WIDGET_X for a class that extends it, while `n->widget_id` is only that of the class itself, and a class
 * can be derived from X without extending it. */
LnvWidgetClassId lnv_ui_kind_(const LnvUi *ui, const LnvUiNode_ *n);
/* `n->widget_state` if it is that of the built-in class `id`, else NULL. */
void *lnv_ui_builtin_state_(const LnvUi *ui, const LnvUiNode_ *n, LnvWidgetClassId id);
/* The class that `cls`, which has `extends`, goes on from. There is one: classes are never removed. */
const LnvUiClassEntry_ *lnv_ui_extended_(const LnvUi *ui, const LnvUiClassEntry_ *cls);
/* `cls` or the class that it extends that has the callback LNV_UI_CB_(...) of cls->resolved_cb. */
const LnvUiClassEntry_ *lnv_ui_level_(const LnvUi *ui, const LnvUiClassEntry_ *cls, uint32_t callback);
/* The state in `n` that belongs to `cls`, which its class is or extends; NULL: that has none. */
void *lnv_ui_state_(const LnvUiNode_ *n, const LnvUiClassEntry_ *cls);
/* To call the callback LNV_UI_CB_(...) of cls->resolved_cb with: the state is that of the class that the callback is from. For `init`,
 * `fini`, `event` and `property_changed`, which each class has for itself, the class of the node is not enough. */
void lnv_ui_self_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiClassEntry_ *cls, uint32_t callback, LnvWidgetSelf *out);
const LnvUiClassEntry_ *lnv_uireg_class_by_slot_(const LnvUi *ui, uint32_t slot);
const LnvUiClassEntry_ *lnv_uireg_class_by_name_(const LnvUi *ui, const char *name);
bool lnv_uireg_class_is_a_(const LnvUi *ui, uint32_t derived_slot, uint32_t base_slot);
const LnvUiPropEntry_ *lnv_uireg_prop_by_id_(const LnvUi *ui, LnvPropId id);
const LnvUiPropEntry_ *lnv_uireg_prop_by_slot_(const LnvUi *ui, uint32_t slot);
const LnvUiPropEntry_ *lnv_uireg_prop_by_name_(const LnvUi *ui, const char *name);
const LnvUiEventEntry_ *lnv_uireg_event_by_id_(const LnvUi *ui, LnvUiEventType id);
bool lnv_uireg_class_has_prop_(const LnvUi *ui, uint32_t class_slot, LnvPropId prop_id);
bool lnv_uireg_class_has_attached_(const LnvUi *ui, uint32_t class_slot, LnvPropId prop_id);

/* ui_props.c */
/* The error of the function `fn` for a property that `n` does not have. */
LnvResult lnv_uiprop_not_here_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId prop, const char *fn);
void lnv_uiprop_node_init_(LnvUi *ui, LnvUiNode_ *n);
void lnv_uiprop_node_destroy_(LnvUi *ui, LnvUiNode_ *n);
const LnvUiStylePropEntry_ *lnv_uistyle_set_find_(const LnvUiStyleSet_ *ss, LnvPropId prop_id);
bool lnv_uiprop_has_own_(const LnvUiNode_ *n, LnvPropId prop_id);
bool lnv_uiprop_is_applicable_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiPropEntry_ *prop);
LnvValueSource lnv_uiprop_eval_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiPropEntry_ *prop, LnvValue *out_value);
/* Below what animations and state machines do to `n` itself; an inherited value is that of the ancestors as they are shown. */
LnvValueSource lnv_uiprop_eval_below_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiPropEntry_ *prop, LnvValue *out_value);
LnvValueSource lnv_uiprop_eval_base_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiPropEntry_ *prop,
                                     LnvValue *out_value);
LnvResult lnv_uiprop_set_own_(LnvUi *ui, LnvUiNode_ *n, const LnvUiPropEntry_ *prop, LnvValueSource layer,
                              const LnvValue *val, bool notify_widget);
/* Fails only if the widget refuses what applies then: the value stays, as a local one. */
LnvResult lnv_uiprop_clear_own_(LnvUi *ui, LnvUiNode_ *n, const LnvUiPropEntry_ *prop, bool notify_widget);
/* Only what lnv_uiprop_notify_change_ marks for the next frame; the widget is not told. */
void lnv_uiprop_mark_changed_(LnvUi *ui, LnvUiNode_ *n, const LnvUiPropEntry_ *prop);
/* Marks `n` dirty and calls property_changed. Returns false if the callback destroyed `n` (stop using it). */
bool lnv_uiprop_notify_change_(LnvUi *ui, LnvUiNode_ *n, const LnvUiPropEntry_ *prop);
/* The same for the style pass, which goes on to the children itself: no other round for what they inherit. If the widget
 * has no memory for the value, another one is needed, and `ui->style_refused` is set. */
bool lnv_uiprop_notify_styled_(LnvUi *ui, LnvUiNode_ *n, const LnvUiPropEntry_ *prop);
void lnv_uiprop_refresh_hot_prop_(LnvUi *ui, LnvUiNode_ *n, const LnvUiPropEntry_ *prop);
void lnv_uiprop_refresh_borders_for_scale_(LnvUi *ui);
void lnv_uiprop_refresh_node_caches_(LnvUi *ui, LnvUiNode_ *n, const LnvUiNode_ *parent);
LnvResult lnv_uiprop_reconcile_inherited_(LnvUi *ui);

/* ui_anim.c */
LnvResult lnv_uianim_init_(LnvUi *ui);
void lnv_uianim_destroy_(LnvUi *ui);
void lnv_uianim_cancel_for_node_(LnvUi *ui, LnvNode node);
const LnvUiStoredVal_ *lnv_uianim_find_val_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId prop_id, LnvValueSource *out_source);
/* lnv_node_animate has this property: a transition or a state machine must not show anything. */
bool lnv_uianim_type_matches_(LnvValueType prop_type, LnvAnimValueType anim_type);
bool lnv_uianim_has_explicit_anim_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId prop_id);
/* The value that is there goes, for the event about it: before it is replaced, and an animation may free it. */
void lnv_uianim_record_(LnvUi *ui, const LnvUiNode_ *n, const LnvUiPropEntry_ *pe);
bool lnv_uianim_wide_ends_(const LnvValue *from, const LnvValue *to, const LnvAnimValue *av_from, const LnvAnimValue *av_to, LnvUiWideEnds_ *out);
void lnv_uianim_widen_(const LnvUiWideEnds_ *wide, LnvColor c, LnvValue *val);
void lnv_uianim_start_transition_(LnvUi *ui, LnvUiNode_ *n, const LnvUiPropEntry_ *pe,
                                  const LnvValue *from_val, const LnvValue *to_val,
                                  int64_t duration_ns, LnvEasing easing);
void lnv_uianim_cancel_transition_(LnvUi *ui, LnvNode node, LnvPropId prop_id);
void lnv_uianim_cancel_prop_(LnvUi *ui, LnvNode node, LnvPropId prop_id);
LnvResult lnv_uianim_step_(LnvUi *ui);
bool lnv_uianim_needs_frame_(const LnvUi *ui, int64_t *out_deadline_ns);

/* ui_theme.c */
LnvResult lnv_uistyle_init_(LnvUi *ui);
void lnv_uistyle_destroy_(LnvUi *ui);
void lnv_uistyle_free_node_(LnvUi *ui, LnvUiNode_ *n);
void lnv_uistyle_mark_subtree_dirty_(LnvUi *ui, LnvNode root);
void lnv_uistyle_mark_all_dirty_(LnvUi *ui);
LnvResult lnv_uistyle_reconcile_(LnvUi *ui);
/* The styles of a row that is made or filled during layout, if they are to be worked out. property_changed may change nodes
 * in here, as the functions that make the rows may; what it destroys goes later. Without memory `ui->layout_error` is set. */
LnvResult lnv_uistyle_reconcile_node_ext_(LnvUi *ui, LnvNode node);
/* The styles of a node without a parent, which inherits from `from`. */
LnvResult lnv_uistyle_reconcile_root_(LnvUi *ui, LnvNode node, LnvNode from);
#define LNV_UI_STYLE_ROUNDS_ 8u /* as many as for bindings */
const LnvTheme *lnv_uistyle_effective_theme_ext_(const LnvUi *ui, const LnvUiNode_ *n);
LnvTheme *lnv_ui_effective_theme_(const LnvUi *ui, LnvNode node);
void lnv_uistyle_gc_(LnvUi *ui);
LnvContext *lnv_theme_context_(const LnvTheme *theme);
/* The default rules of a class: only rules, and a setter keeps its value besides its token. */
LnvResult lnv_theme_create_rules_(LnvContext *ctx, const LnvStyleRule *rules, uint32_t count, LnvTheme **out_theme);
uint64_t lnv_theme_id_(const LnvTheme *theme);

/* ui_layout.c */
LnvResult lnv_uilay_init_(LnvUi *ui);
void lnv_uilay_destroy_(LnvUi *ui);
LnvResult lnv_uilay_run_(LnvUi *ui);
/* `node` could not make one of its rows. Without memory the update says so, and the next one arranges `node` again; any other
 * error is an answer of the application, and stays. */
void lnv_uilay_failed_(LnvUi *ui, LnvNode node, LnvResult r);
void lnv_uilay_root_left_(LnvUi *ui); /* a popup or a window of its own is no longer part of the layout */
void lnv_uilay_invalidate_all_measure_ext_(LnvUi *ui);
void lnv_uilay_invalidate_subtree_measure_ext_(LnvUi *ui, LnvNode node);
LnvMeasureResult lnv_uilay_measure_node_ext_(LnvUi *ui, LnvUiNode_ *n, LnvConstraints outer_c);
/* `percent_of`: the room that percentages are of. It is what the node was measured with, not the size that came out of that. */
void lnv_uilay_arrange_node_ext_(LnvUi *ui, LnvUiNode_ *n, LnvRect slot_rect, LnvVec2 percent_of);
/* lnv_widget_arrange_child. `percent_of`: the room that percentages in the size of the child are of, where `rect` has been made
 * as large as the child already. `stretch_is_center`: hAlign and vAlign = stretch put the child in the middle, at its own size. */
void lnv_uilay_arrange_child_(const LnvWidgetSelf *self, LnvNode child, LnvRect rect, LnvVec2 percent_of, bool stretch_is_center);
LNV_UI_NOINLINE_ float lnv_uilay_child_baseline_(const LnvUi *ui, const LnvUiNode_ *cn, float slot_h,
                                                 float child_measured_h, float child_baseline, bool center_if_smaller);
void lnv_ui_apply_ime_avoidance_(LnvUi *ui);
LnvResult lnv_ui_check_mutable_(const LnvUi *ui, const char *fn);
/* ui_custom.c: the same, and refuses in a callback that a screen reader asks something as well. `arranged` may do it nevertheless
 * while it is arranged itself; id 0: nobody. */
LnvResult lnv_ui_check_not_asking_(const LnvUi *ui, const char *fn, LnvNode arranged);

/* ui_scroll.c (RFC-0037 §3) */
void lnv_uiscroll_init_(LnvUi *ui);
void lnv_uiscroll_destroy_(LnvUi *ui);
/* The wheel event `wheel` (NULL: a click beside the thumb) moves the content by `delta` DIP (positive = towards the end),
 * with the next step. False if it is going to the end of its range already: then the event is for the view around it. */
bool lnv_uiscroll_add_(LnvUi *ui, LnvNode node, LnvVec2 delta, const LnvEvent *wheel);
/* Send the content (`dx`, `dy`) DIP from where it is, smoothly. False if that is not possible: move it at once.
 * `has_goal`: LnvUiScrollRange_.goal says in each step how far there is still to go. */
bool lnv_uiscroll_to_(LnvUi *ui, LnvNode node, double dx, double dy, bool has_goal);
void lnv_uiscroll_stop_(LnvUi *ui, LnvNode node);
/* For a ScrollArea only. halt: nothing moves axis `a` any more; true: something still moves the other one. follow:
 * asks scroll_range for a goal once, in the next step, also with reduced motion; false: out of memory. rested: tells the widget if
 * nothing moves it. */
bool lnv_uiscroll_halt_(LnvUi *ui, LnvNode node, int a);
bool lnv_uiscroll_follow_(LnvUi *ui, LnvNode node);
void lnv_uiscroll_rested_(LnvUi *ui, LnvNode node);
/* A finger has the content (RFC-0025 §8.3) and has moved it by `delta` DIP since it was asked last; what moved the content
 * before, stops. False: out of memory. */
bool lnv_uiscroll_hold_(LnvUi *ui, LnvNode node, LnvVec2 delta);
/* The finger has let go of it at `speed` DIP per second; nothing if there is no motion. */
void lnv_uiscroll_let_go_(LnvUi *ui, LnvNode node, LnvVec2 speed);
bool lnv_uiscroll_glides_(LnvUi *ui, LnvNode node); /* since a finger has let go of it */
/* How far the content is shown beyond its end, DIP in whole pixels; negative = before its start. scrollOffset stays in its
 * range, so the widget has to take this off where it lays out and draws the content. */
LnvVec2 lnv_uiscroll_over_(const LnvUi *ui, LnvNode node);
/* A widget has moved its content, and not just to correct it: ends the motion unless it was the motion that did it. */
void lnv_uiscroll_moved_(LnvUi *ui, LnvNode node);
/* How a widget writes its own scrollOffset, also during layout. False if that failed: nothing has moved. */
bool lnv_uiscroll_write_(LnvUi *ui, LnvNode node, LnvVec2 offset);
/* scrollOffset is about to be set: from outside, that ends the motion. */
void lnv_uiscroll_on_set_(LnvUi *ui, const LnvUiNode_ *n, const LnvUiPropEntry_ *pe, const LnvValue *val);
void lnv_uiscroll_step_(LnvUi *ui);
bool lnv_uiscroll_needs_frame_(const LnvUi *ui);
/* How far the motion of `node` still has to go along `axis`; 0 without one. */
double lnv_uiscroll_left_(LnvUi *ui, LnvNode node, int axis);
/* contentInsets of a scrolling widget (RFC-0037 §5), never negative. At offset 0 the content begins below the top one, at
 * the largest offset it ends above the bottom one; so `offset` is what is at the inner edge of the start inset. */
LnvThickness lnv_uiscroll_insets_(const LnvUi *ui, const LnvUiNode_ *n);
/* What `insets` leave of `area`. They may be larger than it: then the size is 0, and the place is still where the content
 * begins at offset 0. */
LnvRect lnv_uiscroll_inside_(LnvRect area, LnvThickness insets);
/* The largest offset of `content` DIP in a view of `view` DIP, of which `insets` are covered. */
double lnv_uiscroll_max_(double content, double insets, double view);
/* The offset nearest to `pos` at which [top, bottom] is in the `avail` DIP between the insets, or fills them. */
double lnv_uiscroll_nearest_(double pos, double top, double bottom, double avail);
/* The size that a notch of the wheel must not go beyond. */
LnvVec2 lnv_uiscroll_wheel_view_(const LnvUi *ui, const LnvUiNode_ *n);
/* How far the content fades at each edge now (edgeFade, RFC-0029 §5.4); all 0: not at all. */
LnvInsets lnv_uiscroll_edge_fade_(const LnvUi *ui, const LnvUiNode_ *n);

/* ui_text_ext.c (RFC-0038 §2.1, §2.2) */
/* `out` has room for LNV_UI_MAX_FONT_FEATURES. False: not a valid value, and `out` is undefined. */
bool lnv_uitext_parse_features_(const char *text, size_t len, LnvFontFeature *out, uint32_t *out_count);
/* A reference to the entry for the pair, LNV_UI_TEXT_EXT_NONE if there is nothing to say, or LNV_UI_TEXT_EXT_LOST. */
uint16_t lnv_uitext_ext_acquire_(LnvUi *ui, float letter_spacing, uint32_t features_str);
void lnv_uitext_ext_retain_(LnvUi *ui, uint16_t ext);
void lnv_uitext_ext_release_(LnvUi *ui, uint16_t ext);
/* PROPERTY_CHANGED for whichever of the two is not as it was in `prev_ext`, which the caller still holds. */
void lnv_uitext_ext_record_changes_(LnvUi *ui, const LnvUiNode_ *n, uint16_t prev_ext);
uint32_t lnv_uitext_key_(const LnvUi *ui, const LnvUiNode_ *n);
/* Whether a layout made under `cached` is still right for a node whose key is `now`. */
bool lnv_uitext_key_hit_(uint32_t cached, uint32_t now);
void lnv_uitext_ext_view_(const LnvUi *ui, const LnvUiNode_ *n, LnvUiTextExtView_ *out);
float lnv_uitext_letter_spacing_(const LnvUi *ui, const LnvUiNode_ *n);
void lnv_uitext_ext_table_destroy_(LnvUi *ui);

/* ui_scrollbar.c (RFC-0037 §4) */
void lnv_uisb_init_(LnvUi *ui);
void lnv_uisb_destroy_(LnvUi *ui);
/* For widgets: whether their bars are overlay bars, and whether there is a bar. */
bool lnv_uisb_overlay_(const LnvUi *ui, const LnvUiNode_ *n, bool by_default);
bool lnv_uisb_wanted_(const LnvUi *ui, const LnvUiNode_ *n, bool overflows);
bool lnv_uisb_hit_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 pt);
bool lnv_uisb_hovers_(const LnvUi *ui, LnvNode node);
void lnv_uisb_use_(LnvUi *ui, LnvNode node);              /* show the overlay bars of this widget for a while */
void lnv_uisb_pointer_over_(LnvUi *ui, LnvNode hit);
bool lnv_uisb_holds_(const LnvUi *ui, uint64_t pointer_id); /* a bar is dragged with it */
void lnv_uisb_end_drag_(LnvUi *ui);                         /* only while one is */
bool lnv_uisb_event_(LnvUi *ui, const LnvUiNode_ *n, const LnvUiEvent *ev); /* true: not for the widget */
void lnv_uisb_draw_(const LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas);
void lnv_uisb_step_(LnvUi *ui);
bool lnv_uisb_needs_frame_(const LnvUi *ui, int64_t *io_deadline_ns);

/* ui_touch.c: how fast something is moved. Samples that are less than 14 ms apart replace each other; the speed is that of the last
 * 100 ms before the last sample, per second. */
void lnv_uispeed_add_(LnvUiSpeed_ *t, int64_t time_ns, LnvVec2 at);
LnvVec2 lnv_uispeed_now_(const LnvUiSpeed_ *t);
/* ui_touch.c (RFC-0025 §8): fingers only. After each of these but `find` handlers may have run: look the pointer up again. */
/* A finger comes down on *io_hit, or beside a small control, which then takes the place of it and *io_pt. Stops what glides
 * there: *out_held. Returns LNV_UITOUCH_TOLD_, _WAITS_ or _SPENT_. */
uint32_t lnv_uitouch_land_(LnvUi *ui, LnvViewportId viewport, uint64_t id, LnvNode *io_hit, LnvVec2 *io_pt, LnvNode *out_held);
/* The rest of that, once `tr` says where it is down. */
void lnv_uitouch_begin_(LnvUi *ui, LnvUiPointerTrack_ *tr, uint32_t mode, LnvNode hit, LnvNode held, LnvVec2 shift, bool on_bar);
/* POINTER_DOWN, if it was kept back until now. False: the press is over. */
bool lnv_uitouch_tell_(LnvUi *ui, LnvUiPointerTrack_ *tr);
/* True: there is nothing left to do for the event. */
bool lnv_uitouch_move_(LnvUi *ui, LnvUiPointerTrack_ *tr, const LnvEvent *ev);
/* The same. *ev may move; out_swipe->direction is not LNV_SWIPE_NONE if a SWIPE comes after everything else. */
bool lnv_uitouch_up_(LnvUi *ui, LnvViewportId viewport, LnvEvent *ev, LnvSwipeEventArgs *out_swipe);
/* For widgets, in LONG_PRESS: from here on the drag of this finger is theirs. */
void lnv_uitouch_keep_(LnvUi *ui, uint64_t id);
void lnv_uitouch_drop_(LnvUi *ui, LnvUiTouchTrack_ *t); /* no longer moves anything; runs no handlers */
void lnv_uitouch_pinch_(LnvUi *ui, int64_t time_ns);    /* all fingers are where they are now: what does that make? */
void lnv_uitouch_end_pair_(LnvUi *ui, LnvGesturePhase phase, int64_t time_ns);
bool lnv_uitouch_in_pair_(const LnvUi *ui, const LnvUiPointerTrack_ *tr);
void lnv_uitouch_gesture_(LnvUi *ui, LnvViewportId viewport, const LnvEvent *ev); /* LNV_EVENT_GESTURE_* */
void lnv_uitouch_cancel_(LnvUi *ui, LnvViewportId viewport, int64_t time_ns);     /* PINCH and ROTATE in this window */
void lnv_uitouch_node_left_(LnvUi *ui, LnvNode node, LnvNode old_parent);         /* runs no handlers */

/* ui_events.c */
LnvResult lnv_uiev_init_(LnvUi *ui);
LnvUiPointerTrack_ *lnv_uiev_find_pointer_(LnvUi *ui, LnvViewportId viewport, uint64_t pointer_id, bool create);
/* The focus for a press on `hit`; `keep`: it stays where it is. */
void lnv_uiev_focus_pressed_(LnvUi *ui, LnvViewportId viewport, LnvNode hit, bool keep);
void lnv_uiev_clear_pressed_from_(LnvUi *ui, LnvNode start_leaf);
void lnv_uiev_clear_pressed_until_(LnvUi *ui, LnvNode leaf, LnvNode stop_inclusive);
bool lnv_uiev_inv_transform_pt_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 parent_pt, LnvVec2 *out_local);
/* A point of `n` as its children count. False: none of them can be there. */
bool lnv_uiev_to_children_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiClassEntry_ *cls, LnvVec2 local, LnvVec2 *out);
/* `r` is in or near `n` as lnv_node_window_bounds counts, which knows of no transforms. The box around where it is seen. */
LnvRect lnv_uiev_seen_box_(const LnvUi *ui, const LnvUiNode_ *n, LnvRect r);
/* A point of the window as lnv_ui_semantic_hit_test gets it, without ime_pan_y, in the coordinates of `node`. */
LnvVec2 lnv_uiev_window_to_local_(const LnvUi *ui, const LnvUiNode_ *node, LnvVec2 pt);
/* Whether there is a handler of lnv_node_on at `n` for one of `types` (bits). `late`: also those of lnv_uiev_may_wait_. */
bool lnv_uiev_hears_(const LnvUi *ui, const LnvUiNode_ *n, uint64_t types, bool late);
/* A handler of ours for POINTER_DOWN that has the time to wait until it is clear that the finger does not scroll. */
void lnv_uiev_may_wait_(LnvUi *ui, LnvSubscription sub);
void lnv_uiev_destroy_(LnvUi *ui);
void lnv_uiev_on_node_destroy_(LnvUi *ui, LnvUiNode_ *n);
void lnv_uiev_on_node_detach_(LnvUi *ui, LnvUiNode_ *n, LnvNode old_parent);
void lnv_uiev_fire_timers_(LnvUi *ui);
void lnv_uiev_pointer_at_(LnvUi *ui, LnvViewportId viewport, const LnvPointerEventData *pe); /* it has moved there, or gone down */
void lnv_uiev_refresh_cursor_(LnvUi *ui);
bool lnv_uiev_has_captured_(const LnvUi *ui, LnvNode node, uint64_t pointer_id);
void lnv_uiev_process_queue_(LnvUi *ui);
/* The soft keyboard has edited the text, and the control has not heard of it yet. */
bool lnv_uiev_keyboard_waits_(const LnvUi *ui);
/* How far a wheel event moves the content, in DIP; positive = towards the end. `viewport` (0 = unknown) limits what one
 * event of a notched wheel can do. */
LnvVec2 lnv_uiev_wheel_delta_(const LnvEvent *ev, LnvVec2 viewport);
/* Scrolls the first ScrollView from `start` up, before `end` (id 0: to the root), that can go further. */
bool lnv_uiev_try_wheel_scroll_(LnvUi *ui, LnvNode start, LnvNode end, const LnvEvent *ev);
void lnv_uiev_validate_focus_after_reconcile_(LnvUi *ui);
void lnv_uiev_record_prop_change_(LnvUi *ui, LnvNode node, LnvPropId prop_id, const LnvValue *old_val);
void lnv_uiev_flush_prop_changes_(LnvUi *ui);
bool lnv_uiev_needs_frame_(const LnvUi *ui, int64_t *out_deadline_ns);
bool lnv_uiev_is_command_disabled_(const LnvUi *ui, LnvCommand cmd);
/* Its command cannot be used, so neither can the control. */
bool lnv_uistyle_command_disabled_(const LnvUi *ui, const LnvUiNode_ *n);
bool lnv_uiev_command_info_(const LnvUi *ui, LnvCommand cmd, const char **out_label, bool *out_enabled);
const char *lnv_wmenu_item_displayed_shortcut_(const LnvUi *ui, LnvNode item);
void lnv_wmenu_set_mnemonics_(LnvUi *ui, LnvNode menu, uint8_t mode, bool from_keyboard);
LnvResult lnv_uiev_exec_command_(LnvUi *ui, LnvCommand cmd, LnvNode source);
LnvNode lnv_uiev_hit_test_node_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 parent_pt);
LnvNode lnv_uiev_hit_test_viewport_(const LnvUi *ui, LnvViewportId viewport, LnvVec2 point);
LNV_INLINE int64_t lnv_ui_child_z_key_(const LnvUiNode_ *cn)
{
    return (int64_t)cn->layout_cache.z_index * 2 + (((cn->layout_cache.sticky & LNV_UI_STICKY_STUCK_) != 0u) ? 1 : 0);
}

const LnvUiNode_ *lnv_uiev_next_zchild_(const LnvUi *ui, const LnvUiNode_ *parent, bool descending,
                                        bool has_prev, int64_t prev_z, uint32_t prev_doc,
                                        int64_t *out_z, uint32_t *out_doc);
/* Sticky (ui_sticky.c, RFC-0050 §2). */
void lnv_uisticky_set_mode_(LnvUi *ui, LnvUiNode_ *n, uint32_t mode);
void lnv_uisticky_release_(LnvUi *ui, LnvUiNode_ *n);   /* back to where layout has put it; also the mark of a header of a ListView */
void lnv_uisticky_forget_(LnvUi *ui, LnvUiNode_ *n);    /* it goes, and stays where it is while it does */
float lnv_uisticky_shift_(const LnvUi *ui, const LnvUiNode_ *n);
LnvRect lnv_uisticky_base_bounds_(const LnvUi *ui, const LnvUiNode_ *n);   /* its bounds without the shift */
/* After `sv` has placed its content: `top` and `bottom` of what can be seen, in `sv`. */
void lnv_uisticky_place_(LnvUi *ui, const LnvUiNode_ *sv, float top, float bottom, bool scrolls);
void lnv_uisticky_check_(LnvUi *ui);                    /* after layout and motions: who is not in that ScrollView any more, or hidden */
/* How far down `sv` has to be scrolled, which is at `now` and was at `laid` in the last layout, for `target` to be in `view` and not
 * under what is stuck there. `io_box`: where it is in `sv`, and then where it will be. */
float lnv_uisticky_reveal_(const LnvUi *ui, const LnvUiNode_ *sv, const LnvUiNode_ *target, LnvRect view, LnvRect *io_box, float laid, float now,
                           float most);
void lnv_lay_node_insets_(const LnvUi *ui, const LnvUiNode_ *n, LnvThickness *out_inset);
float lnv_lay_snap_edge_(float dip, float scale);
LnvNode lnv_uiev_find_first_focusable_in_viewport_(LnvUi *ui, LnvViewportId viewport);
LnvNode lnv_uiev_first_focusable_in_(LnvUi *ui, LnvNode top);   /* `top` or something in it; {0}: nothing */
bool lnv_uiev_is_ancestor_ext_(const LnvUi *ui, LnvNode ancestor, LnvNode node);
bool lnv_uiev_node_is_focusable_ext_(const LnvUi *ui, LnvNode node);
bool lnv_uiev_node_is_interactable_(const LnvUi *ui, const LnvUiNode_ *n); /* in the tree, visible, not disabled */
/* The class of `node` and those that it extends hear of an event, up to the one that handles it. */
bool lnv_uiev_ask_class_(LnvUi *ui, LnvNode node, LnvUiEvent *ev);
bool lnv_uiev_dispatch_ext_(LnvUi *ui, LnvNode target, LnvUiEventType type, uint32_t routing, const void *args);
/* The same with a point of the viewport for LnvUiEvent.position, and with the event of the platform behind it. */
bool lnv_uiev_dispatch_internal_(LnvUi *ui, LnvNode target, LnvUiEventType type, uint32_t routing, int64_t timestamp_ns,
                                 bool has_vp_pt, LnvVec2 vp_pt, const LnvEvent *input_ev, const void *args);
/* The same, but it bubbles no further up than to `last`; id 0: to the root. */
bool lnv_uiev_dispatch_up_to_(LnvUi *ui, LnvNode target, LnvNode last, LnvUiEventType type, uint32_t routing,
                              int64_t timestamp_ns, bool has_vp_pt, LnvVec2 vp_pt, const LnvEvent *input_ev, const void *args);
/* From the viewport to `node`, including the shift for the on-screen keyboard (ime_pan_y) on the main tree. */
LnvVec2 lnv_uiev_vp_to_local_(const LnvUi *ui, const LnvUiNode_ *node, LnvVec2 vp_pt);
void lnv_uiev_set_managed_state_(LnvUi *ui, LnvUiNode_ *n, LnvStates bits, bool on);
void lnv_uiev_update_hover_(LnvUi *ui, LnvNode new_hit, int64_t ts_ns, LnvVec2 vp_pt, const LnvEvent *in_ev);
void lnv_uiev_clear_pointer_(LnvUi *ui, LnvUiPointerTrack_ *pt);
void lnv_uiev_set_cursor_(LnvUi *ui, LnvSystemCursor cursor);
/* Whether the user can move rows of `n`: `canReorder` is on, and drag and drop as well; without that it says so once. */
bool lnv_uiev_can_reorder_(LnvUi *ui, const LnvUiNode_ *n);
/* Alt and an arrow move the selected rows, if the user can move them. false: the key is for something else. */
bool lnv_uiev_reorder_key_(LnvUi *ui, const LnvUiNode_ *n, const LnvKeyEventData *key);
/* LNV_SEM_ACTION_MOVE_BACKWARD or _FORWARD for `row`. */
LnvResult lnv_uiev_reorder_action_(LnvUi *ui, const LnvUiNode_ *n, uint32_t row, uint32_t action);
/* `row` of a built-in list is one of those that are being dragged. */
static inline bool lnv_uiev_row_dragged_(const LnvUi *ui, LnvNode list, uint32_t row)
{
    return ui->drag != NULL && ui->drag->rows_of.id == list.id && ui->drag->hooks->has_row(ui, row);
}
float lnv_uiev_drag_threshold_(const LnvUi *ui, LnvPointerType ptype);
/* The handlers of lnv_node_on that a direct event reaches at `node`: those for the way down (LNV_HANDLER_PREVIEW) never run
 * for one, and the callbacks of its class do not count. */
uint32_t lnv_uiev_count_handlers_(const LnvUi *ui, LnvNode node, LnvUiEventType type);
/* A handler of onDrop that a layout has put there has found nobody to call: it does not count as one that took the drop. */
void lnv_ui_drop_unheard_(LnvUi *ui);
bool lnv_ui_dispatch_named_handler_(LnvUi *ui, const char *name, LnvUiEvent *event);
LnvKeyMods lnv_uiev_normalize_mods_(LnvKeyMods mods);
const char *lnv_uiev_key_name_(LnvKey key, char tmp[16]);
void lnv_uiev_notify_cmd_change_(LnvUi *ui, LnvCommand cmd, uint32_t flags);
LNV_EXTERN_C_BEGIN
typedef void (*LnvUiInternalCmdListenerFn_)(LnvUi *ui, LnvCommand cmd, uint32_t changed, void *user);
LnvResult lnv_uiev_add_internal_cmd_listener_(LnvUi *ui, LnvUiInternalCmdListenerFn_ fn, void *user,
                                              uint64_t *out_id);
void lnv_uiev_remove_internal_cmd_listener_(LnvUi *ui, uint64_t id);
LNV_EXTERN_C_END

/* widgets/widget_tool_bar.c & widget_status_bar.c (RFC-0028 §3 internal hooks) */
LnvNode lnv_w_tool_bar_effective_scope_(const LnvUi *ui, LnvNode start_focus);
void lnv_w_menu_bar_edit_role_(LnvUi *ui, uint32_t role, LnvCommand command);
/* Runs the choices of the native menu that wait in the event queue, but not Copy, Paste and the like: of a window whose queue does not
 * move on, because it is hidden or minimized or there is no graphics device. */
LNV_EXTERN_C_BEGIN
void lnv_ui_run_choices_for_app_(LnvUi *ui);
LNV_EXTERN_C_END

typedef struct LnvUiCmdSnap_ {
    LnvCommand handle;
    LnvNode scope;
    const char *name;
    LnvShortcut default_first;
    LnvShortcut default_second;
    bool enabled;
} LnvUiCmdSnap_;

/* Collect live commands for keymap index rebuild / conflict queries (ui_keymap.c). */
LnvResult lnv_uiev_snapshot_commands_(const LnvUi *ui, LnvVec *out_snaps);
/* Check if `name` is valid UTF-8, length in [min_len, max_len], and contains no ASCII control chars (<0x20, 0x7F). */
bool lnv_uiev_clean_str_ok_(const char *s, size_t min_len, size_t max_len);

/* ui_icons.c (RFC-0028 §1.4) */
void lnv_ui_icons_init_(LnvUi *ui);
void lnv_ui_icons_destroy_(LnvUi *ui);
bool lnv_ui_icon_is_builtin_(const char *name);
void lnv_ui_icon_mark_needed_(LnvUi *ui, const char *name);
void lnv_ui_icons_prepare_render_(LnvUi *ui);
void lnv_ui_icon_draw_(LnvUi *ui, LnvCanvas *canvas, const char *name, LnvRect box, LnvColor8 color);

/* ui_keymap.c (RFC-0028 §4) */
#define LNV_KEYMAP_RESOLVE_NONE    0u
#define LNV_KEYMAP_RESOLVE_COMMAND 1u
#define LNV_KEYMAP_RESOLVE_PREFIX  2u

LnvResult lnv_ui_keymap_init_(LnvUi *ui);
void lnv_ui_keymap_destroy_(LnvUi *ui);
void lnv_ui_keymap_mark_dirty_(LnvUi *ui);
bool lnv_ui_keymap_is_dirty_(const LnvUi *ui);
LNV_EXTERN_C_BEGIN
uint64_t lnv_ui_keymap_gen_(const LnvUi *ui);
/* The nodes from `focus` to the root that have commands of their own, as one number: where it is the same, all commands and keys are. */
uint64_t lnv_ui_command_place_(const LnvUi *ui, LnvNode focus);
uint32_t lnv_ui_keymap_resolve_first_stroke_(LnvUi *ui, LnvNode focus, LnvKey key, LnvKeyMods mods,
                                             LnvCommand *out_command);
LNV_EXTERN_C_END
bool lnv_ui_keymap_on_key_down_(LnvUi *ui, const LnvEvent *ev, bool altgr_produces_text);
void lnv_ui_keymap_on_key_up_(LnvUi *ui, LnvKey key);
void lnv_ui_keymap_cancel_pending_(LnvUi *ui, uint32_t reason);
void lnv_ui_keymap_flush_timeout_(LnvUi *ui, int64_t now_ns);
bool lnv_ui_keymap_is_pure_modifier_(LnvKey key, uint32_t scancode);

/* ui_binding.c */
LnvResult lnv_uibind_init_(LnvUi *ui);
void lnv_uibind_destroy_(LnvUi *ui);
/* LNV_ERR_OUT_OF_MEMORY: some properties have their old value until the next. The caller sets `bind_flushing` meanwhile. */
LnvResult lnv_uibind_flush_(LnvUi *ui);
bool lnv_uibind_is_dirty_(const LnvUi *ui, LnvNode node, LnvPropId prop_id);
bool lnv_uibind_needs_frame_(const LnvUi *ui);
bool lnv_uibind_unsubscribe_(LnvUi *ui, LnvSubscription sub);
void lnv_uibind_on_prop_cleared_(LnvUi *ui, LnvNode node, LnvPropId prop_id);
void lnv_uibind_on_prop_set_(LnvUi *ui, LnvNode node, LnvPropId prop_id, const LnvValue *val);
void lnv_uibind_mark_write_retry_(LnvUi *ui, LnvNode node, LnvPropId prop_id);
bool lnv_uibind_has_two_way_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId prop_id);
/* Asks the model of the binding of LNV_PROP_TEXT of `n`, or else of the ComboBox that `n` is the field of, how long its text is now, whether it
 * has told the UI of a change or not. If that is not `*io_len`, what it was the last time (SIZE_MAX: there was none), the property gets
 * the text. false: it could not. Runs code of the application. */
bool lnv_uibind_follow_text_(LnvUi *ui, const LnvUiNode_ *n, size_t *io_len);
void lnv_uibind_on_node_destroy_(LnvUi *ui, LnvUiNode_ *n);

/* ui_popup.c */
LnvResult lnv_uipop_init_(LnvUi *ui);
void lnv_uipop_destroy_(LnvUi *ui);
LnvNode lnv_uipop_inherit_parent_(const LnvUi *ui, LnvNode popup_root);
/* Walk outward through enclosing open popups to the pre-popup focus outside all popups (KI-355). */
LnvNode lnv_uipop_outer_focus_(const LnvUi *ui, LnvNode focus);
void lnv_uipop_mark_children_dirty_(LnvUi *ui, LnvNode inherit_parent);
void lnv_uipop_layout_all_(LnvUi *ui);
void lnv_uipop_layout_alone_(LnvUi *ui);         /* with everything else in its place, outside of lnv_uilay_run_ */
bool lnv_uipop_anchors_moved_(const LnvUi *ui);   /* one of them is seen somewhere else than in the last layout */
/* The x of LnvPopupDesc::offset that puts a popup below or above `part` of the anchor `n`: both begin at the same leading edge. */
static inline float lnv_uipop_leading_(const LnvUiNode_ *n, LnvRect part)
{
    return n != NULL && n->layout_cache.direction == 2u ? n->layout.bounds.w - (part.x + part.w) : part.x;
}
void lnv_uipop_close_light_dismiss_for_viewport_(LnvUi *ui, LnvViewportId viewport);
LnvNode lnv_uipop_hit_test_(const LnvUi *ui, LnvViewportId viewport, LnvVec2 pt, bool *out_blocked_below);
LnvNode lnv_uipop_top_modal_(const LnvUi *ui, LnvViewportId viewport);
bool lnv_uipop_on_pointer_down_(LnvUi *ui, LnvViewportId viewport, LnvVec2 pt);
bool lnv_uipop_on_escape_(LnvUi *ui, LnvViewportId viewport);
bool lnv_uipop_close_top_for_back_(LnvUi *ui, LnvViewportId viewport);
void lnv_uipop_on_node_destroy_(LnvUi *ui, LnvUiNode_ *n);
void lnv_uipop_close_for_viewport_(LnvUi *ui, LnvViewportId viewport);
void lnv_uipop_close_hidden_anchors_(LnvUi *ui);
void lnv_uipop_close_disabled_anchors_(LnvUi *ui);
void lnv_uiev_on_viewport_destroy_(LnvUi *ui, LnvViewportId viewport);
void lnv_uiev_clear_pointers_for_viewport_(LnvUi *ui, LnvViewportId viewport);
void lnv_uiev_clear_hover_after_viewport_detach_(LnvUi *ui);
bool lnv_uipop_is_open_(const LnvUi *ui, LnvNode content);
LnvResult lnv_uipop_open_custom_(LnvUi *ui, const LnvPopupDesc *desc, bool has_point, LnvVec2 point,
                                 bool center_in_viewport);
void lnv_uipop_close_with_reason_(LnvUi *ui, LnvNode content, LnvPopupCloseReason reason);

/* widgets/widget_text_field.c & widget_text_area.c (RFC-0025 §5.2) */
bool lnv_wtf_select_(LnvUi *ui, LnvNode node, size_t from, size_t to);   /* bytes; no such widget: false */
bool lnv_wta_select_(LnvUi *ui, LnvNode node, size_t from, size_t to);
void lnv_wtf_move_caret_to_end_(LnvUi *ui, LnvNode node);

/* widgets/widget_media.c */
void lnv_wm_canvas_invoke_draw_(LnvUi *ui, const LnvUiNode_ *n, LnvCanvas *canvas, LnvRect bounds);
void lnv_wm_canvas_on_node_destroy_(LnvUi *ui, LnvNode handle);

/* ui_semantics.c (RFC-0017 §2-§3) */
LnvResult lnv_uisem_init_(LnvUi *ui);
void lnv_uisem_destroy_(LnvUi *ui);
void lnv_uisem_flush_(LnvUi *ui);
bool lnv_uisem_needs_frame_(const LnvUi *ui);
bool lnv_uisem_is_state_prop_(LnvPropId prop_id);
bool lnv_uisem_capture_states_(LnvUi *ui, LnvNode node, uint32_t *out_states);
void lnv_uisem_notify_state_from_old_(LnvUi *ui, LnvNode node, bool had_old, uint32_t old_states);
void lnv_uisem_notify_focus_(LnvUi *ui);
void lnv_uisem_notify_value_(LnvUi *ui, LnvSemanticId id);
void lnv_uisem_notify_state_(LnvUi *ui, LnvSemanticId id, uint32_t old_states, uint32_t new_states);
void lnv_uisem_notify_name_(LnvUi *ui, LnvSemanticId id);
void lnv_uisem_notify_structure_(LnvUi *ui, LnvNode parent);
bool lnv_uisem_child_had_hidden_focus_(const LnvUi *ui, LnvNode parent, LnvNode child);
void lnv_uisem_notify_structure_forced_(LnvUi *ui, LnvNode parent);
void lnv_uisem_notify_parts_structure_(LnvUi *ui, LnvNode node);
#define LNV_UI_MAX_ROW_NAME_ 512u    /* bytes; after that no more words are begun */
LnvResult lnv_uisem_words_in_(const LnvUi *ui, LnvNode top, LnvStrBuf *out);
void lnv_uisem_notify_use_(LnvUi *ui, LnvNode node);    /* it can have the focus now, or hears of clicks, or no more */
void lnv_uisem_notify_states_(LnvUi *ui, LnvSemanticId id, uint32_t changed);
/* After the focus has moved: a hidden node (accessibleHidden) is there for a screen reader while it has it. */
void lnv_uisem_focus_moved_(LnvUi *ui, LnvNode from, LnvNode to);
void lnv_uisem_notify_text_sel_(LnvUi *ui, LnvNode node);
void lnv_uisem_notify_live_(LnvUi *ui, LnvSemanticId id, LnvLiveRegion politeness, const char *text, size_t len);
void lnv_uisem_notify_node_destroyed_(LnvUi *ui, const LnvUiNode_ *n, LnvNode old_parent);
void lnv_uisem_on_prop_changed_(LnvUi *ui, LnvNode node, LnvPropId prop_id, bool had_old_states,
                                uint32_t old_states);

/* ui_tab_switch.c (T5-WB-06, RFC-0028 §8.3–8.4): shared MRU Ctrl+Tab switcher */
typedef struct LnvUiTabSwitchItem_ {
    uint64_t    key;
    const char *title;
    size_t      title_len;
    const char *icon_name;
    bool        pinned;
    bool        dirty;
} LnvUiTabSwitchItem_;

typedef struct LnvUiTabSwitchOps_ {
    LnvResult (*collect)(const LnvUi *ui, const LnvUiNode_ *n, LnvVec *out_keys, uint64_t *out_active_key);
    bool      (*describe)(const LnvUi *ui, const LnvUiNode_ *n, uint64_t key, LnvUiTabSwitchItem_ *out);
    void      (*activate)(LnvUi *ui, LnvNode widget, uint64_t key);
    LnvVec   *(*mru_vec)(const LnvUi *ui, LnvUiNode_ *n, bool *out_is_mru);
} LnvUiTabSwitchOps_;

void lnv_uitsw_mru_touch_(const LnvUi *ui, LnvUiNode_ *n, const LnvUiTabSwitchOps_ *ops, uint64_t key);
void lnv_uitsw_mru_remove_(LnvVec *mru, uint64_t key);
void lnv_uitsw_mru_reset_mode_(LnvUi *ui, LnvNode widget, LnvVec *mru, bool to_mru, uint64_t active_key);
bool lnv_uitsw_begin_(LnvUi *ui, LnvNode widget, const LnvUiTabSwitchOps_ *ops, int step, int64_t event_ts_ns);
bool lnv_uitsw_event_(LnvUi *ui, LnvViewportId viewport, const LnvEvent *ev);
void lnv_uitsw_step_(LnvUi *ui);
void lnv_uitsw_check_(LnvUi *ui);
void lnv_uitsw_cancel_(LnvUi *ui);
void lnv_uitsw_node_leaving_(LnvUi *ui, LnvNode node);
void lnv_uitsw_item_removed_(LnvUi *ui, LnvNode widget, uint64_t key);
bool lnv_uitsw_needs_frame_(const LnvUi *ui, int64_t *io_deadline_ns);
void lnv_uitsw_draw_(LnvUi *ui, LnvViewportId viewport, LnvCanvas *canvas);

typedef struct LnvUiTabSwitchTestState_ {
    bool active;
    bool shown;
    uint32_t count;
    uint32_t selected;
    uint32_t scroll_top;
    LnvRect popup_rect;
} LnvUiTabSwitchTestState_;
bool lnv_uitsw_state_for_test_(const LnvUi *ui, LnvUiTabSwitchTestState_ *out);

/* widgets/widget_tab_view.c (RFC-0014 §7) */
uint32_t lnv_w_tab_view_visual_to_page_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t vis_idx);
uint32_t lnv_w_tab_view_page_to_visual_(const LnvUi *ui, const LnvUiNode_ *n, uint32_t page_idx);
uint32_t lnv_w_tab_view_pinned_count_(const LnvUi *ui, const LnvUiNode_ *n);
bool lnv_wtab_drawn_rect_for_test_(const LnvUi *ui, LnvNode tab_view, uint32_t index, LnvRect *out_rect);
/* What a Text draws. Returns whether fitMode has a say in it. */
typedef struct LnvUiTextShown_ {
    float font_size;
    uint32_t lines;
    bool fits;
    const LnvTextLayout *layout;
} LnvUiTextShown_;
bool lnv_wb_text_shown_(const LnvUi *ui, LnvNode node, LnvUiTextShown_ *out);
/* The FontPicker works as where there are no threads, for `budget_ns` in a frame; before its list is opened. */
void lnv_wfont_no_threads_for_test_(LnvUi *ui, LnvNode node, int64_t budget_ns);
/* True: the preview is made. `*out_layout` (borrowed) stays as it is if there is none. */
bool lnv_wfont_preview_for_test_(const LnvUi *ui, LnvNode node, const char *family, const LnvTextLayout **out_layout);
uint32_t lnv_wfont_pending_for_test_(const LnvUi *ui, LnvNode node);
uint32_t lnv_wfont_places_for_test_(const LnvUi *ui, LnvNode node);   /* for previews, also the free ones */
float lnv_wb_text_line_x_for_test_(const LnvUi *ui, LnvNode node, uint32_t line); /* in the content box of the Text */
bool lnv_wtab_tab_rects_for_test_(const LnvUi *ui, LnvNode tab_view, uint32_t index,
                                  LnvRect *out_icon_rect, LnvRect *out_close_rect);

/* widgets/widget_video_view.c (RFC-0019 §6.1) */
typedef void (*LnvUiDrawYuvFn_)(LnvCanvas *canvas, const LnvGpuYuvFrame *frame, LnvRect dst, LnvColor8 tint, LnvCanvasSampling sampling);
/* lnv_video_view_set_frame, which is in its own file, passes lnv_canvas_draw_yuv: programs with this widget that never show a frame are
   linked without the shaders for video. */
LnvResult lnv_wvv_set_frame_(LnvUi *ui, LnvNode node, const LnvGpuYuvFrame *frame, uint32_t display_width, uint32_t display_height,
                             LnvUiDrawYuvFn_ draw);
LnvRect lnv_wvv_compute_fit_rect_(LnvRect cr, float nat_w, float nat_h, uint32_t fit);

/* Whether an input method has a text in this TextField that is not part of its `text` yet */
bool lnv_uitf_is_composing_(const LnvUi *ui, LnvNode node);

/* widgets/widget_text_area.c (internal test/fuzz hooks, T5-UI-05) */
LnvResult lnv_text_area_set_undo_budget_for_test_(LnvUi *ui, LnvNode node, size_t max_bytes);
LnvResult lnv_text_area_verify_for_test_(const LnvUi *ui, LnvNode node);
uint32_t lnv_text_area_shape_count_for_test_(const LnvUi *ui, LnvNode node);
uint32_t lnv_text_area_sem_rect_iters_for_test_(const LnvUi *ui, LnvNode node);
size_t lnv_text_area_preedit_for_test_(const LnvUi *ui, LnvNode node, char *buf, size_t cap, int32_t *out_cursor);
size_t lnv_text_field_preedit_for_test_(const LnvUi *ui, LnvNode node, char *buf, size_t cap, int32_t *out_cursor);
bool lnv_wcb_row_v_align_for_test_(const LnvUi *ui, LnvNode cb, uint32_t *out_v_align);
bool lnv_wpg_active_editor_for_test_(const LnvUi *ui, LnvNode pg, uint32_t *out_prop_id, uint32_t *out_editor_row);

/* widgets/widget_dock_space.c (internal test/fuzz invariant verifier + floating close hook, T5-UI-07) */
LnvResult lnv_dock_space_verify_for_test_(const LnvUi *ui, LnvNode dock);
uint64_t lnv_wds_state_gen_for_test_(const LnvUi *ui, LnvNode dock);
int32_t lnv_wds_dragging_splitter_for_test_(const LnvUi *ui, LnvNode dock);

/* Drawn rect and opacity of a live child under ui_motion.c; returns arranged bounds and 1.0 when motion is off (RFC-0047). */
LNV_INLINE LnvRect lnv_uimotion_drawn_rect_(const LnvUi *ui, const LnvUiNode_ *n, float *out_opacity)
{
    if (out_opacity != NULL) *out_opacity = 1.0f;
    if (ui->motion != NULL && (n->layout.motion_flags & LNV_UI_MOT_ACTIVE) != 0u) {
        return ui->motion->hooks->drawn_rect(ui, n, out_opacity);
    }
    return n->layout.bounds;
}
/* Append that text to `out`, with `a` for {0} and `b` for {1}. */
LnvResult lnv_ui_append_builtin_str_(const LnvUi *ui, LnvUiStringId id, uint32_t a, uint32_t b, LnvStrBuf *out);

/* Around a function of the application that only gives something to read, such as the text of a row. The caller is in the
 * middle of its work, so nothing in the UI may change until the function returns: as during layout and draw, whatever would
 * change it is refused. The caller need not look anything up again afterwards. */
static inline void lnv_ui_begin_read_only_(LnvUi *ui)
{
    ui->callback_depth++; /* no lnv_ui_update and no lnv_ui_destroy either */
    ui->read_only_depth++;
}

static inline void lnv_ui_end_read_only_(LnvUi *ui)
{
    ui->read_only_depth--;
    ui->callback_depth--;
}

static inline bool lnv_ui_is_read_only_(const LnvUi *ui)
{
    return ui->in_layout_depth > 0u || ui->in_draw || ui->read_only_depth > 0u;
}

/* Saturating signed int64 addition for nanosecond deadlines (prevents UB/negative wrap near INT64_MAX). */
static inline int64_t lnv_ui_deadline_add_(int64_t base, int64_t delta)
{
    if (delta > 0 && base > INT64_MAX - delta) return INT64_MAX;
    if (delta < 0 && base < INT64_MIN - delta) return INT64_MIN;
    return base + delta;
}

/* Test-only PropertyGrid hover tooltip inspection helper (KI-179) & T5-UI-08 Part 5 focus/cache helpers. */
bool lnv_wpg_hover_tip_for_test_(LnvUi *ui, LnvNode pg, int32_t *out_hovered_row,
                                 bool *out_name_truncated, bool *out_tip_truncated, uint32_t *out_tip_lines);
uint8_t lnv_wtv_last_focus_ring_mode_for_test_(const LnvUi *ui, LnvNode node);
void lnv_wtv_set_max_rows_for_test_(LnvUi *ui, LnvNode node, uint32_t max_rows); /* instead of LNV_TREE_MAX_VISIBLE_ROWS */
uint8_t lnv_wtb_last_focus_ring_mode_for_test_(const LnvUi *ui, LnvNode node);
uint8_t lnv_wpg_last_focus_ring_mode_for_test_(const LnvUi *ui, LnvNode node);
uint32_t lnv_wpg_auto_measure_runs_for_test_(const LnvUi *ui, LnvNode node);
void lnv_wpg_format_value_for_test_(const LnvValue *v, char *buf, size_t cap);


#endif /* LUNIVECT_SRC_UI_INTERNAL_H */
